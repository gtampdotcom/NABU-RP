/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ1E30.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1E30 SASI HDD Interface
//                  This file contains setup and driver for the Sharp MZ-1E30 SASI hard disk interface
//                  board for the MZ-2500/2800. Pairs with the reusable SASI controller (SASI.c).
//
//                  I/O ports:
//                    0xA4 : SASI data R/W (commands, data, status, messages)
//                    0xA5 : SASI control (W: SEL/RST/DMA/INT) / status (R: REQ/ACK/BSY/MSG/C_D/I_O)
//                    0xA8 : ROM upper address latch (W only, D6-D0 = A14-A8)
//                    0xA9 : ROM data read (R only, addr bus A7-A0 = lower byte)
//
//                  The board carries a 32KB IPL ROM that is accessed via ports 0xA8/0xA9
//                  (not mapped into Z80 address space). The SASI bus connects to up to 4
//                  target disk drives via ports 0xA4/0xA5.
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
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
#include "drivers/Sharp/SASI.h"
#include "drivers/Sharp/MZ1E30.h"
#include "debug.h"

t_MZ1E30 *mz1e30Ctrl;  // Control structure for the MZ-1E30 SASI Interface.

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-1E30 SASI HDD Interface Board for the MZ-2500/2800.
// Description: A SASI hard disk interface board with IPL ROM for SASI disk access.
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support an MZ-1E30 SASI Interface.
uint8_t MZ1E30_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // First instance, allocate memory.
    if (mz1e30Ctrl == NULL)
    {
        mz1e30Ctrl = (t_MZ1E30 *) calloc(1, sizeof(t_MZ1E30));
        if (!mz1e30Ctrl)
        {
            return (0);
        }
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    mz1e30Ctrl->isPhysical = config->isPhysical;

    // Initialize the SASI controller.
    if (!sasiInit(&mz1e30Ctrl->sasi, &cpu->requestQueue, &cpu->responseQueue))
    {
        free(mz1e30Ctrl);
        mz1e30Ctrl = NULL;
        return (0);
    }

    // Load ROM from flash if a ROM file is configured.
    // The ROM is accessed via I/O ports 0xA8/0xA9 (not mapped into Z80 address space),
    // so we load it into a private buffer using Z80CPU_ReadROM from flash storage.
    if (config->romCount > 0 && config->romConfig[0].romFile != NULL && cpu->appConfig != NULL)
    {
        mz1e30Ctrl->rom = (uint8_t *) calloc(1, SASI_ROM_SIZE);
        if (mz1e30Ctrl->rom)
        {
            mz1e30Ctrl->romName = strdup(config->romConfig[0].romFile);
            uint32_t romBytes = Z80CPU_ReadROM(cpu->appConfig, mz1e30Ctrl->romName,
                                               NULL, NULL, NULL,
                                               mz1e30Ctrl->rom, SASI_ROM_SIZE, 0);
            if (romBytes > 0)
            {
                mz1e30Ctrl->sasi.romData = mz1e30Ctrl->rom;
                mz1e30Ctrl->sasi.romSize = romBytes;
                debugf("MZ1E30:ROM loaded %u bytes from flash\r\n", romBytes);
            }
            else
            {
                debugf("MZ1E30:ROM '%s' not found in flash\r\n", mz1e30Ctrl->romName);
                free(mz1e30Ctrl->rom);
                mz1e30Ctrl->rom = NULL;
            }
        }
    }

    // Configure disk targets — no RAM allocation needed.
    // Sectors are read/written on demand via ESP32 SD card IPC.
    // Disk filenames come from ifParam[] entries (up to MAX_MZ1E30_DISK_TARGETS).
    for (int idx = 0; idx < MAX_MZ1E30_DISK_TARGETS; idx++)
    {
        mz1e30Ctrl->diskName[idx] = NULL;

        if (idx < config->ifParamCount && config->ifParam[idx].file != NULL)
        {
            mz1e30Ctrl->diskName[idx] = strdup(config->ifParam[idx].file);
            sasiSetTarget(&mz1e30Ctrl->sasi, idx, mz1e30Ctrl->diskName[idx], SASI_STD_DISK_SIZE);
        }
    }

    // Install I/O handlers.
    // Physical mode: SASI ports pass through to real hardware, only ROM is virtualised if configured.
    // Virtual mode: Both SASI and ROM are handled by our emulation.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;

        // SASI data and control ports (0xA4-0xA5).
        if (!config->isPhysical && (port == 0xA4 || port == 0xA5))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1E30_IO_SASI;

        // ROM ports (0xA8-0xA9) — always virtualised if ROM is loaded.
        if (mz1e30Ctrl->rom && (port == 0xA8 || port == 0xA9))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1E30_IO_ROM;
    }

    result = 1;
    mz1e30Ctrl->diskctl = MZ1E30_HD_FILE_NOT_LOADED;

    // Register debug shell hooks.
#ifdef INCLUDE_DBGSH
    extern void sasiTraceDump(void);
    extern bool sasiDbgEnabled;
    cpu->dbgHooks.fdcName         = "SASI";
    cpu->dbgHooks.fdcTraceDump    = sasiTraceDump;
    cpu->dbgHooks.fdcTraceEnabled = &sasiDbgEnabled;
#endif

    debugf("MZ1E30:INIT phys=%d rom=%s disks=%d\r\n",
           config->isPhysical,
           mz1e30Ctrl->romName ? mz1e30Ctrl->romName : "(none)",
           config->ifParamCount);

    return (result);
}

// Reset handler for the MZ-1E30 SASI Interface.
uint8_t MZ1E30_Reset(t_Z80CPU *cpu)
{
    if (mz1e30Ctrl)
    {
        sasiReset(&mz1e30Ctrl->sasi);
    }
    return (0);
}

// Poll handler for the MZ-1E30 SASI Interface.
uint8_t __func_in_RAM(MZ1E30_PollCB)(t_Z80CPU *cpu)
{
    if (mz1e30Ctrl)
    {
        sasiProcessResponses(&mz1e30Ctrl->sasi);
    }
    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ1E30_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    uint8_t result = 0;

    switch (task)
    {
    case HARD_DISK_CHANGE:
    {
        int diskNo = atoi(strtok(param, ","));
        char *fileName = strtok(NULL, ",");
        if (fileName != NULL && mz1e30Ctrl)
        {
            sasiChangeDisk(&mz1e30Ctrl->sasi, diskNo, fileName);
        }
        break;
    }

    case FLOPPY_DISK_CHANGE:
    case QUICK_DISK_CHANGE:
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

// I/O Handler for SASI ports 0xA4 (data) and 0xA5 (control/status).
uint8_t __func_in_RAM(MZ1E30_IO_SASI)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = 0;
    uint8_t port = addr & 0xFF;

    if (port == 0xA4)
    {
        if (read)
            result = sasiReadData(&mz1e30Ctrl->sasi);
        else
            sasiWriteData(&mz1e30Ctrl->sasi, data);
    }
    else if (port == 0xA5)
    {
        if (read)
            result = sasiReadStatus(&mz1e30Ctrl->sasi);
        else
            sasiWriteControl(&mz1e30Ctrl->sasi, data);
    }

    return (result);
}

// I/O Handler for ROM ports 0xA8 (address latch) and 0xA9 (data read).
uint8_t __func_in_RAM(MZ1E30_IO_ROM)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = 0;
    uint8_t port = addr & 0xFF;

    if (port == 0xA8)
    {
        if (!read)
        {
            // Write: latch ROM upper address from data bus bits 6-0.
            // Hardware also latches addr bus A11:A10 (B register bits 3:2) for ROM chip select.
            // Both must be 0 to select this ROM board. In virtual mode we always accept.
            sasiWriteRomAddr(&mz1e30Ctrl->sasi, data);
        }
        // Read from 0xA8 is invalid — return 0xFF.
        else
        {
            result = 0xFF;
        }
    }
    else if (port == 0xA9)
    {
        if (read)
        {
            // Read: ROM data. Lower address comes from Z80 address bus A15-A8
            // (B register during INDR/INI). Hardware decodes A15-A8 as ROM A7-A0.
            result = sasiReadRomData(&mz1e30Ctrl->sasi, (addr >> 8) & 0xFF);
        }
        // Write to 0xA9 is invalid — ignore.
    }

    return (result);
}
