/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80FIO.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-80FD / MZ-80FIO Floppy Disk Interface
//                  Driver to mimic the MZ-80FIO floppy disk interface used on the MZ-80K/C/1200.
//                  Unlike the MZ-80A (WD1773), the MZ-80FD uses the Toshiba T3444M FDC.
//
//                  I/O port map (Sharp MZ-80FIO):
//                    0xF8  WR : sector register (bit7 = side select)         RD : drive/motor/tnd latch (A8-A15)
//                    0xF9  WR : track register  (bit7 = timer flag)          RD : status DRDY/CRDY/RQM
//                    0xFA  WR : command register (high nibble)               RD : result code ((status&0x0F)<<4)
//                    0xFB  WR : data register                                RD : data register
//                  Driver ROM (FDIF.ROM) occupies 0xF000-0xF3FF.
//
// Credits:         Port mapping cross-referenced against Takeda Toshiya's mz80fio.cpp (CSCP, GPL)
//                  and the FDIF.ROM disassembly.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2026 v1.0 - Initial write based on MZ80AFI.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and#or modify
// it under the terms of the GNU General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/T3444M.h"
#include "drivers/Sharp/MZ80FIO.h"

t_MZ80FIO *mz80fioCtrl;                  // Control structure for the MZ-80FIO Floppy Disk Interface.
static bool mz80fioIsPhysical = false;   // True when the MZ-80FIO interface is physical (real hardware FDC).

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-80FD / MZ-80FIO Floppy Disk Interface Board.
// Description: A Floppy Drive interface including the FDIF.ROM driver ROM to allow use of Floppy
//              Disk Drives on the MZ-80K/C/1200. Uses the Toshiba T3444M FDC.
// -----------------------------------------------------------------------------------------------

// Install (or remove) the virtual FDC's I/O handler on ports 0xF8-0xFB. The handler must be present at
// every high-byte variant of these ports because the FDIF.ROM latches the drive/motor/tnd select on
// A8-A15 during an IN to 0xF8 (e.g. IN H,(C) with C=0xF8, B=select bits). Removing sets the entries back
// to NULL so Z80CPU_read/writeIO falls through to the real T3444M on the bus.
static void mz80fio_installIOHooks(t_Z80CPU *cpu, bool install)
{
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xff;
        if (port >= 0xF8 && port <= 0xFB)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ80FIO_IO_Port : NULL;
    }
}

// Switch the FDC between VIRTUAL (emulated T3444M over SD disk images) and REAL (physical passthrough to a
// real MZ-80FIO card) at runtime - the web GUI Floppy-menu toggle. The emulated controller keeps its disk
// images for switching back; the T3444M search state is cleared so a half-issued command can't resume.
static void mz80fio_setDeckMode(t_Z80CPU *cpu, bool real)
{
    if (mz80fioCtrl == NULL || mz80fioIsPhysical == real)
        return;
    mz80fioIsPhysical = real;
    cpu->floppyReal = real;
    mz80fio_installIOHooks(cpu, !real);
    mz80fioCtrl->fdc.nowSearch = false;   // Abort any in-flight command search.
    debugf("MZ80FIO: deck mode -> %s\r\n", real ? "REAL" : "VIRTUAL");
}

// Method to initialise the CPU state to support an MZ-80FIO Floppy Disk Interface.
uint8_t MZ80FIO_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // The interface initialises its virtual machinery in BOTH configurations so the web GUI Floppy menu +
    // Virtual/Real toggle are available either way. A physical-configured interface simply starts in REAL
    // deck mode: ports 0xF8-0xFB are left unhooked so the real T3444M drives the bus until toggled.
    mz80fioIsPhysical = config->isPhysical;

    // First instance, allocate memory.
    if (mz80fioCtrl == NULL)
    {
        mz80fioCtrl = (t_MZ80FIO *) calloc(1, sizeof(t_MZ80FIO));
        if (!mz80fioCtrl)
        {
            return (0);
        }
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    // Get raw disk image size for buffer sizing. Extended .DSK files carry Track-Info headers and
    // are larger than the raw geometry, so allocate 50% headroom — one slot per drive.
    int diskSize = t3444m_getDiskSize(&mz80fioCtrl->fdc, MZ_80K);
    int bufSize  = diskSize + diskSize / 2;
    if (bufSize > 0)
    {
        mz80fioCtrl->disk = (uint8_t *) calloc(MAX_MZ80FIO_DISK_DRIVES, bufSize);
    }
    if (mz80fioCtrl->disk != NULL)
    {
        // Pick up any predefined disk image filenames from the interface parameters (one per drive).
        for (int idx = 0; idx < MAX_MZ80FIO_DISK_DRIVES; idx++)
        {
            if (idx < config->ifParamCount && config->ifParam[idx].file != NULL && config->ifParam[idx].file[0] != '\0')
            {
                mz80fioCtrl->diskName[idx] = strdup(config->ifParam[idx].file);
                mz80fioCtrl->diskctl = MZ80FIO_FDC_FILE_NOT_LOADED;
            }
            else
            {
                mz80fioCtrl->diskName[idx] = NULL;
            }
        }

        // Initialise the T3444M with all four drives; each populated drive loads its image async.
        if (t3444m_init(&mz80fioCtrl->fdc, &cpu->requestQueue, &cpu->responseQueue,
                        mz80fioCtrl->diskName, MAX_MZ80FIO_DISK_DRIVES, mz80fioCtrl->disk, bufSize, MZ_80K))
        {
            result = 1;

            // Report drive count to the host (ESP32 INF) so the web GUI shows the right slots.
            cpu->floppyDriveCount = MAX_MZ80FIO_DISK_DRIVES;

            // Install the FDC I/O handler on ports 0xF8-0xFB (see mz80fio_installIOHooks) - only when
            // starting VIRTUAL; a physical-configured interface leaves the ports to the real T3444M.
            mz80fio_installIOHooks(cpu, !mz80fioIsPhysical);
            cpu->floppyReal = mz80fioIsPhysical;

            // Register FDC debug shell hooks. The T3444M shares the WD1773 trace-enable flag and
            // emits its own "T3444M:" traces via debugf when enabled ("fdctrace on" in the dbgsh).
#ifdef INCLUDE_DBGSH
            extern void WD1773_dumpLog(void);
            extern bool fdcDbgEnabled;
            cpu->dbgHooks.fdcName         = "T3444M";
            cpu->dbgHooks.fdcTraceDump    = WD1773_dumpLog;
            cpu->dbgHooks.fdcTraceEnabled = &fdcDbgEnabled;
#endif
        }
    }

    // On any allocation failure, free and disable the interface.
    if (!result)
    {
        if (mz80fioCtrl != NULL)
        {
            if (mz80fioCtrl->disk != NULL)
                free(mz80fioCtrl->disk);
            free(mz80fioCtrl);
            mz80fioCtrl = NULL;
        }
    }

    return (result);
}

// Reset handler for the MZ-80FIO Floppy Disk Interface.
uint8_t MZ80FIO_Reset(t_Z80CPU *cpu)
{
    if (mz80fioCtrl)
    {
        mz80fioCtrl->fdc.status    = T3444M_STA_FDC_READY | T3444M_STA_SUCCESS;
        mz80fioCtrl->fdc.rqm       = false;
        mz80fioCtrl->fdc.nowSearch = false;
        mz80fioCtrl->fdc.index     = 0;
        mz80fioCtrl->fdc.tnd       = true;
        mz80fioCtrl->fdc.motorOn   = false;
    }
    return (0);
}

// Poll handler — drain any pending T3444M responses from the shared inter-core queue.
uint8_t __func_in_RAM(MZ80FIO_PollCB)(t_Z80CPU *cpu)
{
    if (mz80fioCtrl)
    {
        bool pending = false;
        for (int d = 0; d < MAX_MZ80FIO_DISK_DRIVES; d++)
        {
            if (mz80fioCtrl->fdc.drive[d].opState.loadPending || mz80fioCtrl->fdc.drive[d].opState.writePending)
            {
                pending = true;
                break;
            }
        }
        if (pending)
            t3444m_processResponses(&mz80fioCtrl->fdc);
    }
    return (0);
}

// Task processor — handle external disk-change requests.
uint8_t MZ80FIO_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real deck toggle ("F:<0|1>"; 'Q' params are for the QD interface).
        if (param && param[0] == 'F' && param[1] == ':')
            mz80fio_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
        if (mz80fioCtrl)
        {
            int   diskNo   = atoi(strtok(param, ","));
            char *fileName = strtok(NULL, ",");
            // NULL/empty path -> EJECT drive diskNo (web GUI Floppy-menu Eject); t3444m_changeDisk("") unmounts
            // via wd1773_changeDisk so the FDC reports no disk.
            t3444m_changeDisk(&mz80fioCtrl->fdc, fileName ? fileName : "", diskNo);
        }
        break;

    case QUICK_DISK_CHANGE:
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

// Unified I/O handler for the MZ-80FIO ports 0xF8-0xFB.
uint8_t __func_in_RAM(MZ80FIO_IO_Port)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0xff;

    if (mz80fioCtrl == NULL)
        return (read ? 0xFF : 0);

    t_T3444M *fdc = &mz80fioCtrl->fdc;

    if (read)
    {
        switch (port)
        {
        case 0xF8:
            // IN to 0xF8 latches the drive/motor/tnd select from A8-A15; the data value is ignored.
            t3444m_selectF8(fdc, addr);
            return (0xFF);
        case 0xF9:
            return t3444m_readStatusF9(fdc);
        case 0xFA:
            return t3444m_readResultFA(fdc);
        case 0xFB:
            return t3444m_readData(fdc);
        }
        return (0xFF);
    }
    else
    {
        switch (port)
        {
        case 0xF8:
            t3444m_writeSector(fdc, data);
            break;
        case 0xF9:
            t3444m_writeTrack(fdc, data);
            break;
        case 0xFA:
            t3444m_writeCommand(fdc, data >> 4);
            break;
        case 0xFB:
            t3444m_writeData(fdc, data);
            break;
        }
        return (0);
    }
}
