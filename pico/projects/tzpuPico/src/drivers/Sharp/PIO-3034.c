/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            PIO-3034.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - PIO-3034 320K EMM (IO DATA)
//                  This file contains setup and driver to emulate the PIO-3034 320KB Expanded Memory
//                  Manager board by IO DATA.
//
//                  The board provides 320KB of RAM accessed via a 19-bit address counter and a data
//                  port with auto-increment. The I/O base address is selectable via DIP switch on
//                  real hardware; here it is configured via ioMap in the JSON config:
//                    "ioMap": [{"srcAddr": 0, "dstAddr": <base>, "size": 4}]
//                  Default base is 0x00 (as used by HuBASIC).
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write.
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
#include "drivers/Sharp/PIO-3034.h"
#include "debug.h"

t_PIO3034 *pio3034Ctrl;  // Control structure for the PIO-3034 EMM board.

// -----------------------------------------------------------------------------------------------
// Interface: IO DATA PIO-3034 320K EMM
// Description: 320KB expanded memory board with 19-bit address counter and auto-increment data
//              port. Base I/O address is configurable (default 0x00).
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support a PIO-3034 EMM interface.
uint8_t PIO3034_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // Interface logic only for virtual device. Physical device doesnt need configuration.
    if (config->isPhysical)
        return (0);

    // Only one instance allowed.
    if (pio3034Ctrl != NULL)
        return (0);

    // Allocate control structure.
    pio3034Ctrl = (t_PIO3034 *) calloc(1, sizeof(t_PIO3034));
    if (!pio3034Ctrl)
    {
        debugf("PIO-3034: Failed to allocate control structure\r\n");
        return (0);
    }

    // Allocate 320KB RAM.
    pio3034Ctrl->ram = (uint8_t *) calloc(1, PIO3034_RAM_SIZE);
    if (pio3034Ctrl->ram == NULL)
    {
        debugf("PIO-3034: Failed to allocate %d bytes RAM\r\n", PIO3034_RAM_SIZE);
        free(pio3034Ctrl);
        pio3034Ctrl = NULL;
        return (0);
    }

    // Determine I/O base address from ioMap config (default 0x00).
    pio3034Ctrl->ioBase = PIO3034_DEFAULT_BASE;
    for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
    {
        pio3034Ctrl->ioBase = (uint8_t)config->ioMap[remapIdx].dstAddr;
    }
    pio3034Ctrl->addr = 0;

    // Install I/O handlers at the configured base address.
    uint8_t base = pio3034Ctrl->ioBase;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;
        if (port == base)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) PIO3034_IO_AddrLo;
        else if (port == (uint8_t)(base + 1))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) PIO3034_IO_AddrMid;
        else if (port == (uint8_t)(base + 2))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) PIO3034_IO_AddrHi;
        else if (port == (uint8_t)(base + 3))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) PIO3034_IO_Data;
    }

    debugf("PIO-3034: Initialised, base=0x%02X, RAM=%dKB\r\n", base, PIO3034_RAM_SIZE / 1024);

    result = 1;
    return (result);
}

// Reset handler.
uint8_t PIO3034_Reset(t_Z80CPU *cpu)
{
    (void)cpu;

    if (pio3034Ctrl)
    {
        pio3034Ctrl->addr = 0;
    }

    return (0);
}

// Poll handler — nothing to do for a static RAM board.
uint8_t __func_in_RAM(PIO3034_PollCB)(t_Z80CPU *cpu)
{
    (void)cpu;
    return (0);
}

// Task processor — no external tasks currently handled.
uint8_t PIO3034_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void)cpu;
    (void)param;
    uint8_t result = 0;

    switch (task)
    {
    default:
        result = 1;
        break;
    }

    return (result);
}

// -----------------------------------------------------------------------
// I/O handler for Base+0 — Address counter bits [7:0] (write only).
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(PIO3034_IO_AddrLo)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;

    if (pio3034Ctrl)
    {
        pio3034Ctrl->addr = (pio3034Ctrl->addr & 0x7FF00) | (uint32_t)data;
    }

    return 0;
}

// -----------------------------------------------------------------------
// I/O handler for Base+1 — Address counter bits [15:8] (write only).
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(PIO3034_IO_AddrMid)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;

    if (pio3034Ctrl)
    {
        pio3034Ctrl->addr = (pio3034Ctrl->addr & 0x700FF) | ((uint32_t)data << 8);
    }

    return 0;
}

// -----------------------------------------------------------------------
// I/O handler for Base+2 — Address counter bits [18:16] (write only).
// Only bits 0-2 are significant (19-bit address space).
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(PIO3034_IO_AddrHi)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;

    if (pio3034Ctrl)
    {
        pio3034Ctrl->addr = (pio3034Ctrl->addr & 0x0FFFF) | (((uint32_t)data & 0x07) << 16);
    }

    return 0;
}

// -----------------------------------------------------------------------
// I/O handler for Base+3 — Data read/write with address auto-increment.
// Reads from addresses >= 320KB (0x50000) return 0xFF (unpopulated).
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(PIO3034_IO_Data)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (pio3034Ctrl == NULL)
        return 0xFF;

    if (read)
    {
        uint8_t result = 0xFF;

        if (pio3034Ctrl->addr < PIO3034_RAM_SIZE)
        {
            result = pio3034Ctrl->ram[pio3034Ctrl->addr];
        }

        pio3034Ctrl->addr = (pio3034Ctrl->addr + 1) & PIO3034_ADDR_MASK;
        return result;
    }
    else
    {
        if (pio3034Ctrl->addr < PIO3034_RAM_SIZE)
        {
            pio3034Ctrl->ram[pio3034Ctrl->addr] = data;
        }

        pio3034Ctrl->addr = (pio3034Ctrl->addr + 1) & PIO3034_ADDR_MASK;
        return 0;
    }
}
