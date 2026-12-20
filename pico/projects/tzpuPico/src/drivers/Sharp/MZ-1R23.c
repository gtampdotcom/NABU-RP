/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R23.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R23 Kanji ROM / MZ-1R24 Dictionary ROM Board
//                  This file contains setup and driver to emulate the MZ-1R23 Kanji ROM board and
//                  the MZ-1R24 Dictionary ROM board. The two boards share the same I/O interface
//                  (B8h control, B9h address/data) and can coexist — the KANJI bit in the control
//                  register selects which ROM is active.
//
//                  ROM files are loaded from the ESP32 SD card at init time. The JSON config
//                  specifies filenames via ifParam entries:
//                    params[0].file = kanji ROM filename (e.g. "MZ-1R23.ROM")
//                    params[1].file = dictionary ROM filename (optional, e.g. "MZ-1R24.ROM")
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
#include "drivers/Sharp/MZ-1R23.h"
#include "debug.h"

t_MZ1R23 *mz1r23Ctrl;  // Control structure for the MZ-1R23/MZ-1R24 board.

// Reverse bits in a byte (for ENDIAN mode).
static inline uint8_t reverseBits(uint8_t b)
{
    b = (uint8_t)(((b & 0xF0) >> 4) | ((b & 0x0F) << 4));
    b = (uint8_t)(((b & 0xCC) >> 2) | ((b & 0x33) << 2));
    b = (uint8_t)(((b & 0xAA) >> 1) | ((b & 0x55) << 1));
    return b;
}

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-1R23 Kanji ROM Board / MZ-1R24 Dictionary ROM Board
// Description: Read-only ROM boards accessed via I/O ports B8h (control) and B9h (address/data).
//              Kanji ROM provides 16x16 JIS kanji bitmaps (32 bytes per character).
//              Dictionary ROM provides up to 4 × 64KB banks of data.
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support an MZ-1R23/MZ-1R24 interface.
uint8_t MZ1R23_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // Interface logic only for virtual device. Physical device doesnt need configuration.
    if (config->isPhysical)
        return (0);

    // Only one instance allowed.
    if (mz1r23Ctrl != NULL)
        return (0);

    // Allocate control structure.
    mz1r23Ctrl = (t_MZ1R23 *) calloc(1, sizeof(t_MZ1R23));
    if (!mz1r23Ctrl)
    {
        debugf("MZ-1R23: Failed to allocate control structure\r\n");
        return (0);
    }

    // Initialise state.
    mz1r23Ctrl->ctrlReg = MZ1R23_CTRL_KANJI;  // Default to Kanji mode.
    mz1r23Ctrl->readAddr = 0;

    // Load ROM files from SD card if specified in the configuration.
    // params[0] = kanji ROM file, params[1] = dictionary ROM file (optional).
    for (int paramIdx = 0; paramIdx < config->ifParamCount && paramIdx < 2; paramIdx++)
    {
        if (config->ifParam[paramIdx].file == NULL || config->ifParam[paramIdx].file[0] == '\0')
            continue;

        if (paramIdx == 0)
        {
            // Kanji ROM.
            mz1r23Ctrl->kanjiRom = (uint8_t *) calloc(1, MZ1R23_KANJI_ROM_MAX);
            if (mz1r23Ctrl->kanjiRom == NULL)
            {
                debugf("MZ-1R23: Failed to allocate kanji ROM buffer (%d bytes)\r\n", MZ1R23_KANJI_ROM_MAX);
                continue;
            }
            mz1r23Ctrl->kanjiRomSize = MZ1R23_KANJI_ROM_MAX;
            mz1r23Ctrl->kanjiFileName = strdup(config->ifParam[paramIdx].file);
            mz1r23Ctrl->kanjiLoadCtl = MZ1R23_NOT_LOADED;
            mz1r23Ctrl->kanjiLoadPending = true;

            // Queue inter-core load request.
            t_CoreMsg msg = {.type = MSG_LOAD_RAMFILE, .context = mz1r23Ctrl, .requestId = 0};
            strncpy(msg.fileOp.filename, mz1r23Ctrl->kanjiFileName, MAX_IC_FILENAME_LEN - 1);
            msg.fileOp.buffer = mz1r23Ctrl->kanjiRom;
            msg.fileOp.size = MZ1R23_KANJI_ROM_MAX;
            queue_try_add(&cpu->requestQueue, &msg);

            debugf("MZ-1R23: Queued kanji ROM load: %s\r\n", mz1r23Ctrl->kanjiFileName);
        }
        else
        {
            // Dictionary ROM.
            mz1r23Ctrl->dictRom = (uint8_t *) calloc(1, MZ1R23_DICT_ROM_MAX);
            if (mz1r23Ctrl->dictRom == NULL)
            {
                debugf("MZ-1R24: Failed to allocate dictionary ROM buffer (%d bytes)\r\n", MZ1R23_DICT_ROM_MAX);
                continue;
            }
            mz1r23Ctrl->dictRomSize = MZ1R23_DICT_ROM_MAX;
            mz1r23Ctrl->dictFileName = strdup(config->ifParam[paramIdx].file);
            mz1r23Ctrl->dictLoadCtl = MZ1R23_NOT_LOADED;
            mz1r23Ctrl->dictLoadPending = true;

            // Queue inter-core load request.
            t_CoreMsg msg = {.type = MSG_LOAD_RAMFILE, .context = mz1r23Ctrl, .requestId = 1};
            strncpy(msg.fileOp.filename, mz1r23Ctrl->dictFileName, MAX_IC_FILENAME_LEN - 1);
            msg.fileOp.buffer = mz1r23Ctrl->dictRom;
            msg.fileOp.size = MZ1R23_DICT_ROM_MAX;
            queue_try_add(&cpu->requestQueue, &msg);

            debugf("MZ-1R24: Queued dictionary ROM load: %s\r\n", mz1r23Ctrl->dictFileName);
        }
    }

    // Determine the I/O base port. Defaults to 0xB8 (the authentic MZ-1R23 base); an optional ioMap
    // entry in the config relocates the two registers to any base (dstAddr) for use on a custom board.
    uint8_t base = MZ1R23_DEFAULT_BASE;
    for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
    {
        base = (uint8_t) config->ioMap[remapIdx].dstAddr;
    }

    // Install I/O handlers.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        // base+0 — Control register (write only)   (0xB8 by default).
        if ((idx & 0x00ff) == base)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R23_IO_Ctrl;
        // base+1 — Address write / Data read       (0xB9 by default).
        if ((idx & 0x00ff) == (uint8_t)(base + 1))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R23_IO_Data;
    }

    debugf("MZ-1R23: Initialised (kanji=%s, dict=%s)\r\n",
           mz1r23Ctrl->kanjiFileName ? mz1r23Ctrl->kanjiFileName : "none",
           mz1r23Ctrl->dictFileName ? mz1r23Ctrl->dictFileName : "none");

    result = 1;
    return (result);
}

// Reset handler.
uint8_t MZ1R23_Reset(t_Z80CPU *cpu)
{
    (void)cpu;

    if (mz1r23Ctrl)
    {
        mz1r23Ctrl->ctrlReg = MZ1R23_CTRL_KANJI;
        mz1r23Ctrl->readAddr = 0;
    }

    return (0);
}

// Poll handler — drain any pending inter-core load responses.
uint8_t __func_in_RAM(MZ1R23_PollCB)(t_Z80CPU *cpu)
{
    if (mz1r23Ctrl && (mz1r23Ctrl->kanjiLoadPending || mz1r23Ctrl->dictLoadPending))
    {
        MZ1R23_ProcessQueueResponses(cpu);
    }

    return (0);
}

// Process inter-core queue responses for pending ROM loads.
int MZ1R23_ProcessQueueResponses(t_Z80CPU *cpu)
{
    int processedCount = 0;

    if (cpu == NULL || mz1r23Ctrl == NULL)
        return (-1);

    while (true)
    {
        t_CoreMsg response;
        if (!queue_try_remove(&cpu->responseQueue, &response))
            break;

        // If the response is not for us, push it back.
        if (response.context != (void *) mz1r23Ctrl)
        {
            queue_add_blocking(&cpu->responseQueue, &response);
            break;
        }

        switch (response.type)
        {
        case MSG_LOAD_COMPLETE:
            if (response.requestId == 0)
            {
                // Kanji ROM load complete.
                mz1r23Ctrl->kanjiLoadPending = false;
                if (response.response.success)
                {
                    mz1r23Ctrl->kanjiLoadCtl = MZ1R23_LOADED;
                    debugf("MZ-1R23: Kanji ROM loaded (%d bytes)\r\n", (int)response.response.size);
                    if (response.response.size < mz1r23Ctrl->kanjiRomSize)
                        mz1r23Ctrl->kanjiRomSize = response.response.size;
                }
                else
                {
                    debugf("MZ-1R23: Kanji ROM load FAILED\r\n");
                }
            }
            else if (response.requestId == 1)
            {
                // Dictionary ROM load complete.
                mz1r23Ctrl->dictLoadPending = false;
                if (response.response.success)
                {
                    mz1r23Ctrl->dictLoadCtl = MZ1R23_LOADED;
                    debugf("MZ-1R24: Dictionary ROM loaded (%d bytes)\r\n", (int)response.response.size);
                    if (response.response.size < mz1r23Ctrl->dictRomSize)
                        mz1r23Ctrl->dictRomSize = response.response.size;
                }
                else
                {
                    debugf("MZ-1R24: Dictionary ROM load FAILED\r\n");
                }
            }
            break;

        default:
            break;
        }
        processedCount++;
    }
    return processedCount;
}

// Task processor — no external tasks currently handled.
uint8_t MZ1R23_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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
// I/O handler for B8h — Control register (write only).
//   Bit 7: KANJI (1=Kanji ROM, 0=Dictionary ROM)
//   Bit 6: ENDIAN (1=bit-reversed byte order)
//   Bits 0-1: BANK (dictionary ROM bank, 00-11)
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ1R23_IO_Ctrl)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;  // Write-only register.

    if (mz1r23Ctrl)
    {
        mz1r23Ctrl->ctrlReg = data;
        mz1r23Ctrl->readAddr = 0;  // Changing mode resets the read address.
    }

    return 0;
}

// -----------------------------------------------------------------------
// I/O handler for B9h — Address write / Data read.
//
// Write (via OUT (C),A):
//   The Z80 B register provides A15-A8 (upper address byte) in the port
//   address MSB, and the A register provides D7-D0 (lower byte) as data.
//   - Kanji mode: the 16-bit value is the kanji pattern number.
//     Internal read address is set to patternNumber × 32.
//   - Dictionary mode: the 16-bit value is a raw byte address within
//     the selected bank.
//
// Read:
//   Returns the byte at the current read address, then auto-increments.
//   In Kanji mode, the 32 bytes of a character are read in order:
//   upper-left (8), lower-left (8), upper-right (8), lower-right (8).
//   If ENDIAN bit is set, each byte is bit-reversed before returning.
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ1R23_IO_Data)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;

    if (mz1r23Ctrl == NULL)
        return 0xFF;

    if (read)
    {
        // Data read with auto-increment.
        uint8_t result = 0xFF;

        if (mz1r23Ctrl->ctrlReg & MZ1R23_CTRL_KANJI)
        {
            // Kanji ROM read.
            if (mz1r23Ctrl->kanjiRom && mz1r23Ctrl->readAddr < mz1r23Ctrl->kanjiRomSize)
            {
                result = mz1r23Ctrl->kanjiRom[mz1r23Ctrl->readAddr];
            }
        }
        else
        {
            // Dictionary ROM read.
            uint8_t bank = mz1r23Ctrl->ctrlReg & MZ1R23_CTRL_BANK_MASK;
            uint32_t dictAddr = (uint32_t)bank * MZ1R23_DICT_BANK_SIZE + mz1r23Ctrl->readAddr;
            if (mz1r23Ctrl->dictRom && dictAddr < mz1r23Ctrl->dictRomSize)
            {
                result = mz1r23Ctrl->dictRom[dictAddr];
            }
        }

        // Apply ENDIAN bit-reversal if set.
        if (mz1r23Ctrl->ctrlReg & MZ1R23_CTRL_ENDIAN)
        {
            result = reverseBits(result);
        }

        mz1r23Ctrl->readAddr++;
        return result;
    }
    else
    {
        // Address write via OUT (C),A.
        // Upper address byte comes from B register (port address MSB).
        // Lower address byte comes from A register (data).
        uint16_t addrVal = (uint16_t)((addr >> 8) & 0xFF) << 8 | data;

        if (mz1r23Ctrl->ctrlReg & MZ1R23_CTRL_KANJI)
        {
            // Kanji mode: addrVal is the pattern number.
            // Internal byte address = pattern number × 32.
            mz1r23Ctrl->readAddr = (uint32_t)addrVal * MZ1R23_PATTERN_SIZE;
        }
        else
        {
            // Dictionary mode: addrVal is a raw byte address within the bank.
            mz1r23Ctrl->readAddr = addrVal;
        }
        return 0;
    }
}
