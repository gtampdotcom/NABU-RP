/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R18.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R18 64K RAM Board
//                  This file contains setup and driver to mimic an MZ-1R18 RAM Board.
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
#include "drivers/Sharp/MZ-1R18.h"

t_MZ1R18 *mz1r18Ctrl;  // Control structure for the MZ-1R18 ram file board.

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-1R18 RAM FILE BOARD
// Description: A 64K RAM board indirectly addressable through I/O operations.
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support a RAM Disk MZ-1R18 interface.
uint8_t MZ1R18_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // Interface logic only for virtual device. Physical device doesnt need configuration.
    if (config->isPhysical)
        return (0);

    // First instance, allocate memory.
    if (mz1r18Ctrl == NULL)
    {
        mz1r18Ctrl = (t_MZ1R18 *) calloc(1, sizeof(t_MZ1R18));
        if (!mz1r18Ctrl)
        {
            return (0);
        }
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    // Allocate memory for the MZ-1R18 64K Ram File board.
    mz1r18Ctrl->ramFileMem = (uint32_t *) calloc(1, 65536);
    if (mz1r18Ctrl->ramFileMem != NULL)
    {
        mz1r18Ctrl->ramFileAddr = 0x0000;

        // Determine the I/O base port. Defaults to 0xEA (the authentic MZ-1R18 base); an optional
        // ioMap entry in the config relocates the two registers to any base (dstAddr) for use on a
        // custom board where 0xEA/0xEB are already occupied.
        uint8_t base = MZ1R18_DEFAULT_BASE;
        for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
        {
            base = (uint8_t) config->ioMap[remapIdx].dstAddr;
        }

        // Install I/O handlers.
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            // base+0 - MZ-1R18 Ram File Data Register    (0xEA by default).
            // base+1 - MZ-1R18 Ram File Control Register (0xEB by default).
            if ((idx & 0x00ff) == base)
                cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R18_DataReg;
            if ((idx & 0x00ff) == (uint8_t)(base + 1))
                cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R18_CtrlReg;
        }
    }

    return (result);
}

// Reset handler for the MZ1R18 Ram File Board.
uint8_t MZ1R18_Reset(t_Z80CPU *cpu)
{
    // Locals.

    return (0);
}

// Poll handler for the MZ1R18 Ram File Board.
//uint8_t MZ1R18_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ1R18_PollCB)(t_Z80CPU *cpu)
{
    // Locals.

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ1R18_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Process according to requested task.
    switch (task)
    {
    case FLOPPY_DISK_CHANGE:
        break;

    case QUICK_DISK_CHANGE:
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

// MZ-1R18 Ram File Data Register Handler.
// 0xEA - MZ-1R18 Ram File Data Register.
uint8_t __func_in_RAM(MZ1R18_DataReg)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Fetch data and auto increment address.
    if (read)
    {
        result = mz1r18Ctrl->ramFileMem[mz1r18Ctrl->ramFileAddr];
    }
    else
    {
        mz1r18Ctrl->ramFileMem[mz1r18Ctrl->ramFileAddr] = data;
    }
    mz1r18Ctrl->ramFileAddr++;
    return (result);
}

// MZ-1R18 Ram File Control Register Handler.
// 0xEB - MZ-1R18 Ram File Control Register.
uint8_t __func_in_RAM(MZ1R18_CtrlReg)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t ctrl = 0;

    if (read)
    {
        // No action for read on control register.
        ;
    }
    else
    {
        // Upper 8 bits of the address are set by the OUT (C),A where B = Upper Addr, lower 8 bits are in data.
        mz1r18Ctrl->ramFileAddr = (addr & 0xff00) | data;
    }

    return (ctrl);
}
