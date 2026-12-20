/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1E14.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1E14 QD Drive Controller
//                  This file contains setup and driver to mimic a Sharp MZ-1E14 QD Drive Controller.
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
#include "drivers/Sharp/MZ-1E14.h"

t_MZ1E14 *mz1e14Ctrl;          // Control structure for the MZ-1E14 QD Interface.
static int qdDiagAccessCount;  // Diagnostic: count first few QD I/O accesses after reset.
static bool mz1e14Real = false; // Runtime deck mode: true = REAL physical QD passthrough (web GUI toggle).

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-1E14 QD Interface Board for the MZ-700.
// Description: A QD Drive interface including driver ROM to allow use of the Sharp QD drive.
// -----------------------------------------------------------------------------------------------

// Install (or remove) the virtual QD's SIO I/O-port handlers. Removing sets the entries back to NULL,
// which makes Z80CPU_read/writeIO fall through to the physical bus - i.e. the REAL QD SIO decodes them.
// SIO        0xF4 SIO Data A
//            0xF5 SIO Control A
//            0xF6 SIO Data B
//            0xF7 SIO Control B
static void mz1e14_installIOHooks(t_Z80CPU *cpu, bool install)
{
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if ((idx & 0xff) >= 0xf4 && (idx & 0xff) < 0xf8)
            // REAL mode installs the paced physical passthrough (see QD_IO_RealPaced) rather than a
            // NULL fallthrough - the real SIO needs its inter-access recovery gap enforced.
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ1E14_IO_QD : (t_MemoryFunc) QD_IO_RealPaced;
    }
}

// Switch the QD unit between VIRTUAL (emulated SIO/drive over SD images) and REAL (physical passthrough to
// a real MZ-1F11 deck) at runtime - the web GUI QD-menu toggle. The virtual drive is parked via qdReset
// (motor/SIO/position state cleared, disk image + loaded status preserved) for a clean switch-back.
static void mz1e14_setDeckMode(t_Z80CPU *cpu, bool real)
{
    if (mz1e14Ctrl == NULL || mz1e14Real == real)
        return;
    mz1e14Real = real;
    cpu->qdReal = real;
    mz1e14_installIOHooks(cpu, !real);
    qdReset(&mz1e14Ctrl->qd);
    debugf("MZ1E14: deck mode -> %s\r\n", real ? "REAL" : "VIRTUAL");
}

// Method to initialise the CPU state to support a ROM-Less QD MZ-1E14 interface.
uint8_t MZ1E14_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // The interface initialises its virtual machinery in BOTH configurations (QD image buffers are small,
    // unlike the floppy's multi-MB heap). A physical-configured interface (real QD hardware is well proven
    // on the MZ-700 + MZ-1F11 and the MZ-1500's internal QD) simply starts in REAL deck mode: the SIO ports
    // are left unhooked so the real QD decodes them, but the drive count is still reported so the web GUI
    // QD menu + Virtual/Real toggle appear and the unit can be flipped at runtime.
    mz1e14Real = config->isPhysical;

    // First instance, allocate memory.
    if (mz1e14Ctrl == NULL)
    {
        mz1e14Ctrl = (t_MZ1E14 *) calloc(1, sizeof(t_MZ1E14));
        if (!mz1e14Ctrl)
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
    int diskSize = qdGetDiskSize(&mz1e14Ctrl->qd, MZ_700);
    if (diskSize > 0)
    {
        // Allocate space for the quick disk images.
        mz1e14Ctrl->disk = (uint8_t *) calloc(MAX_MZ1E14_DISK_DRIVES, diskSize);
    }
    if (mz1e14Ctrl->disk != NULL)
    {
        // Go through the config parameters to obtain any predefined quick disk file names.
        for (int idx = 0; idx < MAX_MZ1E14_DISK_DRIVES; idx++)
        {
            if (idx < config->ifParamCount)
            {
                // Index the entry for THIS drive - ifParam is an array, and ifParam->file is only ever
                // entry 0, so every drive was given drive 0's image.  The key is also optional: a param
                // entry may carry only a port or an ip, and the JSON parser leaves .file NULL for an
                // empty or absent "file", so it cannot be handed to strdup unchecked.
                const char *imageName = config->ifParam[idx].file;
                mz1e14Ctrl->diskName[idx] = (imageName != NULL) ? strdup(imageName) : NULL;
                mz1e14Ctrl->diskctl = MZ1E14_QD_FILE_NOT_LOADED;
            }
            else
            {
                mz1e14Ctrl->diskName[idx] = NULL;
                mz1e14Ctrl->diskctl = MZ1E14_QD_NO_FILE;
            }
        }
        if (qdInit(&mz1e14Ctrl->qd, &cpu->requestQueue, &cpu->responseQueue, mz1e14Ctrl->diskName[0], mz1e14Ctrl->disk, diskSize, MZ_700))
        {
            result = 1;

            // Install I/O handlers (see mz1e14_installIOHooks for the SIO port map) - only when starting
            // VIRTUAL; a physical-configured interface leaves the ports to the real hardware until toggled.
            mz1e14_installIOHooks(cpu, !mz1e14Real);
            cpu->qdReal = mz1e14Real;
        }
    }

    // Any errors allocating the disk images then we cant activate the interface, free memory and exit.
    if (!result)
    {
        if (mz1e14Ctrl->disk != NULL)
            free(mz1e14Ctrl->disk);
        if (mz1e14Ctrl != NULL)
            free(mz1e14Ctrl);
        mz1e14Ctrl = NULL;
    }
    else
    {
        // Report QD drive count to the host (ESP32 INF) for the web GUI QD menu - in BOTH deck modes, so the
        // menu (with its Virtual/Real toggle) is available; in REAL mode the image slot stages the virtual
        // disk for the next switch to virtual.
        cpu->quickDiskDriveCount = MAX_MZ1E14_DISK_DRIVES;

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

// Reset handler for the MZ1E14 ROM-Less QD MZ-1E14 interface.
uint8_t MZ1E14_Reset(t_Z80CPU *cpu)
{
    // Full QD state reset — clears all SIO registers, motor, position, hunt, operation mode.
    // Preserves disk image buffer, filename, inter-core queues, and diskLoaded status.
    debugf("MZ1E14_RST: loaded=%d img=%p ctl=%d pos=%d ended=%d\r\n",
           mz1e14Ctrl->qd.diskLoaded, mz1e14Ctrl->qd.diskImage, mz1e14Ctrl->diskctl,
           mz1e14Ctrl->qd.currentPosition, mz1e14Ctrl->qd.trackEnded);
    qdReset(&mz1e14Ctrl->qd);

    // Reset diagnostic counter so QD I/O access logging triggers again after reset.
    qdDiagAccessCount = 0;

    return (0);
}

// Poll handler for the MZ1E14 ROM-Less QD MZ-1E14 interface.
//uint8_t MZ1E14_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ1E14_PollCB)(t_Z80CPU *cpu)
{
    // Locals.

    // Process all responses from issued tasks to core 0.
    qdProcessResponses(&mz1e14Ctrl->qd);

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ1E14_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Process according to requested task.
    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real deck toggle ("Q:<0|1>"; 'F' params are for the FDC).
        if (param && param[0] == 'Q' && param[1] == ':')
            mz1e14_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
        break;

    case QUICK_DISK_CHANGE:
        int diskNo = atoi(strtok(param, ","));
        char *fileName = strtok(NULL, ",");
        // NULL/empty path -> EJECT the QD (web GUI QD-menu Eject); qdChangeDisk("") unmounts without a load.
        qdChangeDisk(&mz1e14Ctrl->qd, fileName ? fileName : "", diskNo);
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

// I/O Handler for the Quick Disk SIO registers.
uint8_t __func_in_RAM(MZ1E14_IO_QD)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Log the first few QD I/O accesses after reset to confirm the Z80 is reaching the QD SIO.
    if (qdDiagAccessCount < 5)
    {
        debugf("QD_IO: %s port=%02x data=%02x cnt=%d\r\n", read ? "RD" : "WR", addr & 0x03, data, qdDiagAccessCount);
        qdDiagAccessCount++;
    }

    if (read)
    {
        result = qdRead(&mz1e14Ctrl->qd, addr & 0x03);
    }
    else
    {
        qdWrite(&mz1e14Ctrl->qd, addr & 0x03, data);
    }

    return (result);
}
