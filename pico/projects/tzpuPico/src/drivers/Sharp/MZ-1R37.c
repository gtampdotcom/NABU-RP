/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R37.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R37 640K EMM
//                  This file contains setup and driver to emulate the MZ-1R37 640KB Expanded Memory
//                  Manager board.
//
//                  Unlike the PIO-3034, this board has NO auto-increment. All addressing is done
//                  through the Z80 B register (port address MSB) combined with data byte:
//
//                  To write byte X to EMM address 0xABCDE:
//                    LD BC, 0x0AAC       ; B=0x0A (addr[19:16]), C=0xAC (port)
//                    LD A, 0xBC          ; A=0xBC (addr[15:8])
//                    OUT (C), A          ; Latch addr[19:8] = 0x0ABC
//                    LD BC, 0xDEAD       ; B=0xDE (addr[7:0]), C=0xAD (port)
//                    LD A, X             ; A=data byte
//                    OUT (C), A          ; Write X to address 0xABCDE
//
//                  Persistence: dirty pages (512 bytes each) are tracked via a bitmap.
//                  After writes quiesce (2s timeout), dirty pages are flushed to SD one
//                  per poll cycle via MSG_WRITE_SECTOR — no 640KB bulk writes.
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write.
//                  Jun 2026 v1.1 - Dirty-page tracking, incremental sector write-back.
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
#include "drivers/Sharp/MZ-1R37.h"
#include "debug.h"

t_MZ1R37 *mz1r37Ctrl;  // Control structure for the MZ-1R37 EMM board.

// -----------------------------------------------------------------------------------------------
// Dirty page helpers
// -----------------------------------------------------------------------------------------------

static inline void dirtyPageSet(uint32_t fullAddr)
{
    uint32_t page = fullAddr / MZ1R37_PAGE_SIZE;
    mz1r37Ctrl->dirtyMap[page >> 3] |= (1u << (page & 7));
    mz1r37Ctrl->hasDirtyPages = true;
    mz1r37Ctrl->lastWriteTime = get_absolute_time();
}

static inline void dirtyPageClear(uint32_t page)
{
    mz1r37Ctrl->dirtyMap[page >> 3] &= ~(1u << (page & 7));
}

static inline bool dirtyPageTest(uint32_t page)
{
    return (mz1r37Ctrl->dirtyMap[page >> 3] & (1u << (page & 7))) != 0;
}

// -----------------------------------------------------------------------------------------------
// Inter-core response processing
// -----------------------------------------------------------------------------------------------

static void MZ1R37_ProcessResponses(void)
{
    t_CoreMsg msg;

    while (queue_try_remove(mz1r37Ctrl->responseQueue, &msg))
    {
        if (msg.context != mz1r37Ctrl)
        {
            queue_try_add(mz1r37Ctrl->responseQueue, &msg);
            break;
        }

        switch (msg.type)
        {
        case MSG_LOAD_COMPLETE:
            mz1r37Ctrl->loadPending = false;
            if (msg.response.success)
                debugf("MZ-1R37: Backing file loaded (%u bytes)\r\n", msg.response.size);
            break;

        case MSG_WRITE_COMPLETE:
            if (mz1r37Ctrl->sectorWritePending && msg.requestId == mz1r37Ctrl->pendingWriteId)
                mz1r37Ctrl->sectorWritePending = false;
            break;

        default:
            break;
        }
    }
}

// -----------------------------------------------------------------------------------------------
// Flush one dirty page to SD card. Called from PollCB, one page per cycle.
// Returns true if a page was flushed (or is in flight).
// -----------------------------------------------------------------------------------------------

static bool MZ1R37_FlushNextDirtyPage(void)
{
    if (!mz1r37Ctrl->ramfileName || !mz1r37Ctrl->requestQueue)
        return false;

    // Don't queue another if one is still in flight.
    if (mz1r37Ctrl->sectorWritePending)
        return true;

    // Scan from last position to find the next dirty page.
    for (int i = 0; i < MZ1R37_PAGE_COUNT; i++)
    {
        int page = (mz1r37Ctrl->flushScanPos + i) % MZ1R37_PAGE_COUNT;
        if (dirtyPageTest(page))
        {
            uint32_t offset = page * MZ1R37_PAGE_SIZE;

            t_CoreMsg msg;
            memset(&msg, 0, sizeof(msg));
            msg.type = MSG_WRITE_SECTOR;
            msg.context = mz1r37Ctrl;
            msg.requestId = mz1r37Ctrl->nextRequestId++;
            strncpy(msg.sectorOp.filename, mz1r37Ctrl->ramfileName, MAX_IC_FILENAME_LEN - 1);
            msg.sectorOp.offset = offset;
            msg.sectorOp.size = MZ1R37_PAGE_SIZE;
            msg.sectorOp.buffer = mz1r37Ctrl->ram + offset;

            if (queue_try_add(mz1r37Ctrl->requestQueue, &msg))
            {
                mz1r37Ctrl->pendingWriteId = msg.requestId;
                mz1r37Ctrl->sectorWritePending = true;
                dirtyPageClear(page);
                mz1r37Ctrl->flushScanPos = (page + 1) % MZ1R37_PAGE_COUNT;
                return true;
            }
            return false;  // Queue full, try next poll.
        }
    }

    // No dirty pages found — flush complete.
    mz1r37Ctrl->hasDirtyPages = false;
    mz1r37Ctrl->flushScanPos = 0;
    return false;
}

// -----------------------------------------------------------------------------------------------
// Public API
// -----------------------------------------------------------------------------------------------

uint8_t MZ1R37_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    uint8_t result = 0;

    if (config->isPhysical)
        return (0);

    if (mz1r37Ctrl != NULL)
        return (0);

    mz1r37Ctrl = (t_MZ1R37 *) calloc(1, sizeof(t_MZ1R37));
    if (!mz1r37Ctrl)
        return (0);

    mz1r37Ctrl->ram = (uint8_t *) calloc(1, MZ1R37_RAM_SIZE);
    if (mz1r37Ctrl->ram == NULL)
    {
        debugf("MZ-1R37: Failed to allocate %d bytes RAM\r\n", MZ1R37_RAM_SIZE);
        free(mz1r37Ctrl);
        mz1r37Ctrl = NULL;
        return (0);
    }

    mz1r37Ctrl->requestQueue = &cpu->requestQueue;
    mz1r37Ctrl->responseQueue = &cpu->responseQueue;
    mz1r37Ctrl->nextRequestId = 1;

    // Determine I/O base address from ioMap config (default 0xAC).
    mz1r37Ctrl->ioBase = MZ1R37_DEFAULT_BASE;
    for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
    {
        mz1r37Ctrl->ioBase = (uint8_t)config->ioMap[remapIdx].dstAddr;
    }
    mz1r37Ctrl->addrLatch = 0;

    // Load backing file if configured.
    if (config->ifParamCount > 0 && config->ifParam[0].file != NULL)
    {
        mz1r37Ctrl->ramfileName = strdup(config->ifParam[0].file);
        mz1r37Ctrl->loadPending = true;

        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = MSG_LOAD_RAMFILE;
        msg.context = mz1r37Ctrl;
        msg.requestId = mz1r37Ctrl->nextRequestId++;
        strncpy(msg.fileOp.filename, mz1r37Ctrl->ramfileName, MAX_IC_FILENAME_LEN - 1);
        msg.fileOp.buffer = mz1r37Ctrl->ram;
        msg.fileOp.size = MZ1R37_RAM_SIZE;
        queue_try_add(mz1r37Ctrl->requestQueue, &msg);
    }

    // Install I/O handlers.
    uint8_t base = mz1r37Ctrl->ioBase;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;
        if (port == base)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R37_IO_AddrLatch;
        else if (port == (uint8_t)(base + 1))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R37_IO_Data;
    }

    debugf("MZ-1R37: Initialised, base=0x%02X, RAM=%dKB, file=%s\r\n",
           base, MZ1R37_RAM_SIZE / 1024,
           mz1r37Ctrl->ramfileName ? mz1r37Ctrl->ramfileName : "(none)");

    result = 1;
    return (result);
}

uint8_t MZ1R37_Reset(t_Z80CPU *cpu)
{
    (void)cpu;
    if (mz1r37Ctrl)
        mz1r37Ctrl->addrLatch = 0;
    return (0);
}

uint8_t __func_in_RAM(MZ1R37_PollCB)(t_Z80CPU *cpu)
{
    (void)cpu;

    if (!mz1r37Ctrl)
        return (0);

    // Process any pending responses (load or sector write completions).
    if (mz1r37Ctrl->loadPending || mz1r37Ctrl->sectorWritePending)
        MZ1R37_ProcessResponses();

    // Flush dirty pages after writes have quiesced.
    if (mz1r37Ctrl->hasDirtyPages)
    {

        int64_t elapsed = absolute_time_diff_us(mz1r37Ctrl->lastWriteTime, get_absolute_time());
        if (elapsed >= MZ1R37_WRITE_QUIESCE_US)
        {
            MZ1R37_FlushNextDirtyPage();
        }
    }

    return (0);
}

uint8_t MZ1R37_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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
// Port Base+0 (default ACh) — Address latch (write only).
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ1R37_IO_AddrLatch)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;

    if (read)
        return 0xFF;

    if (mz1r37Ctrl)
    {
        uint8_t addrHi = (uint8_t)((addr >> 8) & 0x0F);
        mz1r37Ctrl->addrLatch = ((uint32_t)addrHi << 16) | ((uint32_t)data << 8);
    }

    return 0;
}

// -----------------------------------------------------------------------
// Port Base+1 (default ADh) — Data read/write.
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ1R37_IO_Data)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;

    if (mz1r37Ctrl == NULL)
        return 0xFF;

    uint32_t fullAddr = (mz1r37Ctrl->addrLatch & 0xFFF00) | (uint32_t)((addr >> 8) & 0xFF);

    if (read)
    {
        if (fullAddr < MZ1R37_RAM_SIZE)
            return mz1r37Ctrl->ram[fullAddr];
        return 0xFF;
    }
    else
    {
        if (fullAddr < MZ1R37_RAM_SIZE)
        {
            mz1r37Ctrl->ram[fullAddr] = data;
            dirtyPageSet(fullAddr);
        }
        return 0;
    }
}
