/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1E19.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1E19 QD Drive Controller
//                  This file contains setup and driver to mimic a MZ-1E19 QD Drive Controller
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2025 v1.0 - Initial write.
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
#include "drivers/Sharp/QDDrive.h"
#include "drivers/Sharp/MZ-1E19.h"
#include "drivers/Sharp/RFS.h"
#include "debug.h"

extern t_RFSCtrl *rfsCtrl;
t_MZ1E19 *mz1e19Ctrl;                      // Control structure for the MZ-1E19 ROMless QD Interface.
static bool mz1e19PostResetTrace = false;  // Armed by MZ1E19_Reset, consumed by MZ1E19_PollCB.
static bool mz1e19Real = false;            // Runtime deck mode: true = REAL physical QD passthrough (web GUI toggle).

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-1E19 QD Interface Board.
// Description: A generic ROMless QD Drive interface to allow use of the Sharp QD drive on most
//              Sharp MZ series machines which have embedded firmware.
// -----------------------------------------------------------------------------------------------

// Install (or remove) the virtual QD's SIO I/O-port handlers (0xF4-0xF7). Removing sets the entries back
// to NULL, which makes Z80CPU_read/writeIO fall through to the physical bus - the REAL QD SIO decodes them.
static void mz1e19_installIOHooks(t_Z80CPU *cpu, bool install)
{
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if ((idx & 0xff) >= 0xf4 && (idx & 0xff) < 0xf8)
            // REAL mode installs the paced physical passthrough (see QD_IO_RealPaced) rather than a
            // NULL fallthrough - the real SIO needs its inter-access recovery gap enforced.
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ1E19_IO_QD : (t_MemoryFunc) QD_IO_RealPaced;
    }
}

// Switch the QD unit between VIRTUAL (emulated SIO/drive over SD images) and REAL (physical passthrough to
// a real QD deck, e.g. the MZ-1500's internal drive) at runtime - the web GUI QD-menu toggle. The virtual
// drive is parked via qdReset (motor/SIO/position cleared, disk image + loaded status preserved).
static void mz1e19_setDeckMode(t_Z80CPU *cpu, bool real)
{
    if (mz1e19Ctrl == NULL || mz1e19Real == real)
        return;
    mz1e19Real = real;
    cpu->qdReal = real;
    mz1e19_installIOHooks(cpu, !real);
    qdReset(&mz1e19Ctrl->qd);
    debugf("MZ1E19: deck mode -> %s\r\n", real ? "REAL" : "VIRTUAL");
}

// Method to initialise the CPU state to support a ROM-Less QD MZ-1E19 interface.
uint8_t MZ1E19_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // The interface initialises its virtual machinery in BOTH configurations (QD image buffers are small,
    // unlike the floppy's multi-MB heap). A physical-configured interface simply starts in REAL deck mode:
    // the SIO ports are left unhooked so the real QD hardware decodes them, but the drive count is still
    // reported so the web GUI QD menu + Virtual/Real toggle appear and the unit can be flipped at runtime.
    mz1e19Real = config->isPhysical;

    // First instance, allocate memory.
    if (mz1e19Ctrl == NULL)
    {
        mz1e19Ctrl = (t_MZ1E19 *) calloc(1, sizeof(t_MZ1E19));
        if (!mz1e19Ctrl)
        {
            return (0);
        }
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    // Get size of a quick disk image.
    int diskSize = qdGetDiskSize(&mz1e19Ctrl->qd, MZ_700);
    if (diskSize > 0)
    {
        // Allocate space for the quick disk images.
        mz1e19Ctrl->disk = (uint8_t *) calloc(MAX_MZ1E19_DISK_DRIVES, diskSize);
    }
    if (mz1e19Ctrl->disk != NULL)
    {
        // Go through the config parameters to obtain any predefined quick disk file names.
        for (int idx = 0; idx < MAX_MZ1E19_DISK_DRIVES; idx++)
        {
            if (idx < config->ifParamCount)
            {
                // Index the entry for THIS drive - ifParam is an array, and ifParam->file is only ever
                // entry 0, so every drive was given drive 0's image.  The key is also optional: a param
                // entry may carry only a port or an ip, and the JSON parser leaves .file NULL for an
                // empty or absent "file", so it cannot be handed to strdup unchecked.
                const char *imageName = config->ifParam[idx].file;
                mz1e19Ctrl->diskName[idx] = (imageName != NULL) ? strdup(imageName) : NULL;
                mz1e19Ctrl->diskctl = MZ1E19_QD_FILE_NOT_LOADED;
            }
            else
            {
                mz1e19Ctrl->diskName[idx] = NULL;
                mz1e19Ctrl->diskctl = MZ1E19_QD_NO_FILE;
            }
        }
        if (qdInit(&mz1e19Ctrl->qd, &cpu->requestQueue, &cpu->responseQueue, mz1e19Ctrl->diskName[0], mz1e19Ctrl->disk, diskSize, MZ_700))
        {
            result = 1;

            // Install I/O handlers (see mz1e19_installIOHooks for the SIO port map) - only when starting
            // VIRTUAL; a physical-configured interface leaves the ports to the real hardware until toggled.
            mz1e19_installIOHooks(cpu, !mz1e19Real);
            cpu->qdReal = mz1e19Real;
        }
    }

    // Any errors allocating the disk images then we cant activate the interface, free memory and exit.
    if (!result)
    {
        if (mz1e19Ctrl->disk != NULL)
            free(mz1e19Ctrl->disk);
        if (mz1e19Ctrl != NULL)
            free(mz1e19Ctrl);
        mz1e19Ctrl = NULL;
    }
    else
    {
        // Report QD drive count to the host (ESP32 INF) for the web GUI QD menu - in BOTH deck modes, so the
        // menu (with its Virtual/Real toggle) is available; in REAL mode the image slots stage the virtual
        // disk for the next switch to virtual.
        cpu->quickDiskDriveCount = MAX_MZ1E19_DISK_DRIVES;

        // Register QD debug shell hooks.
#ifdef INCLUDE_DBGSH
        extern void QDDrive_dumpLog(void);
        extern bool qdDbgEnabled;
        cpu->dbgHooks.qdName         = "QD";
        cpu->dbgHooks.qdTraceDump    = QDDrive_dumpLog;
        cpu->dbgHooks.qdTraceEnabled = &qdDbgEnabled;
#endif
    }
    return (result);
}

// Reset handler for the MZ1E19 ROM-Less QD MZ-1E19 interface.
uint8_t MZ1E19_Reset(t_Z80CPU *cpu)
{
    // Full QD state reset — clears all SIO registers, motor, position, hunt, operation mode.
    // Preserves disk image buffer, filename, inter-core queues, and diskLoaded status.
    debugf("MZ1E19_RST: loaded=%d pos=%d ended=%d\r\n",
           mz1e19Ctrl->qd.diskLoaded, mz1e19Ctrl->qd.currentPosition, mz1e19Ctrl->qd.trackEnded);
    qdReset(&mz1e19Ctrl->qd);
    mz1e19PostResetTrace = true;

    return (0);
}

// Read a byte from Z80 address space (for diagnostics — no side effects on FUNC/memioPtr).
// Uses _membankPtr[block] like the real Z80 fetch path, NOT memPtr[addr].
static uint8_t __func_in_RAM(MZ1E19_peekZ80)(t_Z80CPU *cpu, uint16_t addr)
{
    uint8_t block = addr / MEMORY_BLOCK_SIZE;
    uint32_t membankptr = cpu->_membankPtr[block];
    uint32_t RAMaddr = (membankptr & 0x7fffff);
    uint16_t blockaddr = (addr & (MEMORY_BLOCK_SIZE - 1));
    uint8_t memType = membankptr >> 24;

    // Follow PTR indirection (same as Z80CPU_readMem PTR case).
    if (memType == MEMBANK_TYPE_PTR)
    {
        membankptr = cpu->_z80PSRAM->memPtr[addr];
        RAMaddr = (membankptr & 0x7fffff);
        memType = membankptr >> 24;
    }

    if (memType == MEMBANK_TYPE_RAM || memType == MEMBANK_TYPE_ROM || memType == MEMBANK_TYPE_VRAM)
        return cpu->_z80PSRAM->RAM[RAMaddr + blockaddr];
    return 0xFF;  // PHYSICAL or FUNC — can't peek without bus cycle
}

// Dump Z80 state for diagnostics — critical info first to survive serial truncation.
static void MZ1E19_dumpContext(t_Z80CPU *cpu, const char *tag)
{
    uint16_t sp = Z80_SP(cpu->_Z80);

    // Line 1: Most critical — bank, interrupt return addr (SP+8/+9 for TIMIN), interrupt vector at 0x1038.
    // TIMIN pushes AF/BC/DE/HL, so SP+8 = interrupt return address (where Z80 was when interrupted).
    debugf("%s: bk=%02X retAdr=%02X%02X iv=%02X%02X%02X iff1=%d\r\n",
           tag,
           rfsCtrl ? rfsCtrl->regBank2 : 0xFF,
           MZ1E19_peekZ80(cpu, sp + 9), MZ1E19_peekZ80(cpu, sp + 8),
           MZ1E19_peekZ80(cpu, 0x1038), MZ1E19_peekZ80(cpu, 0x1039), MZ1E19_peekZ80(cpu, 0x103A),
           cpu->_Z80.iff1);

    // Line 2: Registers and stack (less critical, may get truncated).
    debugf("%s2: AF=%04X BC=%04X DE=%04X HL=%04X SP=%04X stk=%04X,%04X,%04X,%04X,%04X\r\n",
           tag,
           Z80_AF(cpu->_Z80), Z80_BC(cpu->_Z80), Z80_DE(cpu->_Z80), Z80_HL(cpu->_Z80), sp,
           (uint16_t)(MZ1E19_peekZ80(cpu, sp + 1) << 8) | MZ1E19_peekZ80(cpu, sp),
           (uint16_t)(MZ1E19_peekZ80(cpu, sp + 3) << 8) | MZ1E19_peekZ80(cpu, sp + 2),
           (uint16_t)(MZ1E19_peekZ80(cpu, sp + 5) << 8) | MZ1E19_peekZ80(cpu, sp + 4),
           (uint16_t)(MZ1E19_peekZ80(cpu, sp + 7) << 8) | MZ1E19_peekZ80(cpu, sp + 6),
           (uint16_t)(MZ1E19_peekZ80(cpu, sp + 9) << 8) | MZ1E19_peekZ80(cpu, sp + 8));
}

// Poll handler for the MZ1E19 ROM-Less QD MZ-1E19 interface.
//uint8_t MZ1E19_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ1E19_PollCB)(t_Z80CPU *cpu)
{
    // Locals.
    static uint32_t stallPollCount = 0;
    static uint8_t lastPostEndBlk = 0;
    static uint32_t postResetPollCount = 0;
    (void)postResetPollCount;

    // Process all responses from issued tasks to core 0.
    qdProcessResponses(&mz1e19Ctrl->qd);

    // Post-reset trace disabled to keep debug buffer clear for stall dump.
    if (mz1e19PostResetTrace && mz1e19Ctrl->qd.motorOn)
    {
        mz1e19PostResetTrace = false;
        postResetPollCount = 0;
    }

    // Stall detector: if postEndBlkDiag is non-zero, unchanged, and motor still on,
    // the Z80 is stuck after END_BLK. Log the Z80 PC to identify where.
    // Only check when motor is on — after data block END_BLK, motor turns off quickly.
    if (mz1e19Ctrl->qd.postEndBlkDiag > 0 && mz1e19Ctrl->qd.motorOn && mz1e19Ctrl->qd.postEndBlkDiag == lastPostEndBlk)
    {
        stallPollCount++;
        if (stallPollCount == 1000)
        {
            uint16_t pc = Z80_PC(cpu->_Z80);
            uint32_t membankptr = cpu->_membankPtr[pc / MEMORY_BLOCK_SIZE];
            uint8_t memType = membankptr >> 24;
            // Single line: bk,iff1,PC,memType,4 bytes at PC
            debugf("S:%02X,%d,%04X,t%02X,%02X%02X%02X%02X\r\n",
                   rfsCtrl ? rfsCtrl->regBank2 : 0xFF,
                   cpu->_Z80.iff1, pc, memType,
                   MZ1E19_peekZ80(cpu, pc), MZ1E19_peekZ80(cpu, pc + 1),
                   MZ1E19_peekZ80(cpu, pc + 2), MZ1E19_peekZ80(cpu, pc + 3));
            mz1e19Ctrl->qd.postEndBlkDiag = 0;
            stallPollCount = 0;
        }
    }
    else
    {
        lastPostEndBlk = mz1e19Ctrl->qd.postEndBlkDiag;
        stallPollCount = 0;
    }

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ1E19_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Process according to requested task.
    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real deck toggle ("Q:<0|1>"; 'F' params are for the FDC).
        if (param && param[0] == 'Q' && param[1] == ':')
            mz1e19_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
        break;

    case QUICK_DISK_CHANGE:
        int diskNo = atoi(strtok(param, ","));
        char *fileName = strtok(NULL, ",");
        // NULL/empty path -> EJECT the QD (web GUI QD-menu Eject); qdChangeDisk("") unmounts without a load.
        qdChangeDisk(&mz1e19Ctrl->qd, fileName ? fileName : "", diskNo);
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

// I/O Handler for the Quick Disk SIO registers.
uint8_t __func_in_RAM(MZ1E19_IO_QD)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;
    uint8_t prevPostEnd = mz1e19Ctrl->qd.postEndBlkDiag;
    (void)prevPostEnd;

    if (read)
    {
        result = qdRead(&mz1e19Ctrl->qd, addr & 0x03);
    }
    else
    {
        qdWrite(&mz1e19Ctrl->qd, addr & 0x03, data);
    }

    // ENDBLK logging disabled to keep debug buffer clear for stall dump.

    return (result);
}
