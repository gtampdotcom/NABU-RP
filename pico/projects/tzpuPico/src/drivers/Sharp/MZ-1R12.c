/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R12.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R12 32K RAMFILE
//                  This file contains setup and driver to mimic a MZ-1R12 32K RAMFILE with persistance.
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
#include "drivers/Sharp/MZ-1R12.h"

t_MZ1R12 *mz1r12Ctrl;  // Array of control structures, 1 per MZ-1R12 instance.
uint8_t mz1r12Count;   // Number of MZ-1R12 boards in the system.

// Forward declaration — defined below but called earlier from MZ1R12_PollCB().
int MZ1R12_ProcessQueueResponses(t_Z80CPU *cpu, int boardNo);

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-1R12 S-RAM Board
// Description: A 32K Battery Backed RAM board.
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support a persistent RAM MZ-1R12 interface.
uint8_t MZ1R12_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // Interface logic only for virtual device. Physical device doesnt need configuration.
    if (config->isPhysical)
        return (0);

    // First instance, allocate memory.
    if (mz1r12Ctrl == NULL)
    {
        mz1r12Ctrl = (t_MZ1R12 *) calloc(MAX_MZ1R12_BOARDS, sizeof(t_MZ1R12));
        if (!mz1r12Ctrl)
        {
            debugf("Failed to allocate memory for MZ-1R12 boards\r\n");
            return (0);
        }
    }

    // Max boards reached?
    if (mz1r12Count == MAX_MZ1R12_BOARDS)
    {
        debugf("Request exceeds maximum number of MZ-1R12 boards (%d)\r\n", mz1r12Count);
        return (0);
    }

    // Allocate memory for the MZ-1R12 32K Ram File board.
    mz1r12Ctrl[mz1r12Count].sramBoardMem = (uint8_t *) calloc(1, MZ1R12_RAM_SIZE);
    if (mz1r12Ctrl[mz1r12Count].sramBoardMem == NULL)
    {
        debugf("Failed to allocate memory for MZ-1R12 board (%d)\r\n", mz1r12Count);
        return (0);
    }

    // Setup initial reset address.
    mz1r12Ctrl[mz1r12Count].sramBoardAddr = 0x0000;

    // Is this a system board? Ensure there is only one. A system board is determined by the ROM being on the board.
    if (config->romCount != 0 && mz1r12Ctrl[mz1r12Count].systemBoard)
    {
        return (0);
    }
    if (config->romCount != 0 && !mz1r12Ctrl[mz1r12Count].systemBoard)
    {
        mz1r12Ctrl[mz1r12Count].systemBoard = true;
    }

    // Search for remapping. Should only be one record but if more, take the last.
    mz1r12Ctrl[mz1r12Count].ioStartAddr = 0xf8;
    for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
    {
        // Ignore srcAddr, always assume it is 0xF8, start of the MZ-1R12 registers which are being remapped to the
        // destination. Ignore the size and width as the width is always 3.
        mz1r12Ctrl[mz1r12Count].ioStartAddr = config->ioMap[remapIdx].dstAddr;
    }
    // Install I/O handlers.
    uint8_t regStart = mz1r12Ctrl[mz1r12Count].ioStartAddr;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        // 0xF8 - MZ-1R12 S-Ram Set High Address (W) or Reset (R)
        // 0xF9 - MZ-1R12 S-Ram Set Low Address (W) or Read Data (R)
        // 0xFA - MZ-1R12 S-Ram Write Date (W).
        if ((idx & 0x00ff) == regStart)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R12_IO_Reg1;
        if ((idx & 0x00ff) == (regStart + 1))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R12_IO_Reg2;
        if ((idx & 0x00ff) == (regStart + 2))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) MZ1R12_IO_Reg3;
    }

    // See if backup RAM file is present. No file then pesistance is disabled.
    //
    // A non-zero ifParamCount does NOT mean a "file" key was given - a param entry may carry only a
    // port or an ip, and the JSON parser leaves .file NULL for an empty or absent "file".  Persistence
    // needs an actual name, so anything else takes the no-file path below rather than reaching
    // strdup(NULL) (and then strncpy() from NULL).
    if (config->ifParamCount && config->ifParam[0].file != NULL)
    {
        mz1r12Ctrl[mz1r12Count].ramfileName = strdup(config->ifParam[0].file);
        mz1r12Ctrl[mz1r12Count].ramfilectl = RAMFILE_NOT_LOADED;

        // Queue up request to load ramfile conents from backup file on SD Card.
        mz1r12Ctrl[mz1r12Count].pendingWriteId = 0;
        mz1r12Ctrl[mz1r12Count].nextRequestId = 1;
        mz1r12Ctrl[mz1r12Count].loadPending = true;
        t_CoreMsg msg = {.type = MSG_LOAD_RAMFILE, .context = &mz1r12Ctrl[mz1r12Count], .requestId = 0};
        strncpy(msg.fileOp.filename, mz1r12Ctrl[mz1r12Count].ramfileName, MAX_IC_FILENAME_LEN - 1);
        msg.fileOp.buffer = mz1r12Ctrl[mz1r12Count].sramBoardMem;
        msg.fileOp.size = MZ1R12_RAM_SIZE;
        queue_try_add(&cpu->requestQueue, &msg);
    }
    else
    {
        mz1r12Ctrl[mz1r12Count].ramfileName = NULL;
        mz1r12Ctrl[mz1r12Count].ramfilectl = RAMFILE_NO_FILE;
    }

    // Board active.
    mz1r12Count++;
    return (result);
}

// Reset handler for the MZ1R12 S-RAM Board.
uint8_t MZ1R12_Reset(t_Z80CPU *cpu)
{
    // Locals.

    return (0);
}

// Poll handler for the MZ1R12 S-RAM Board.
//uint8_t MZ1R12_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ1R12_PollCB)(t_Z80CPU *cpu)
{
    // Drain any pending MZ-1R12 responses from the shared intercore queue.
    // Guard avoids calling flash-resident SDK queue functions when idle.
    if (mz1r12Ctrl)
    {
        for (int i = 0; i < mz1r12Count; i++)
        {
            if (mz1r12Ctrl[i].loadPending || mz1r12Ctrl[i].writePending)
            {
                MZ1R12_ProcessQueueResponses(cpu, i);
                break;
            }
        }
    }

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ1R12_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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

    case RAMFILE_CHANGE:
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

// Method to process interqueue responses.
int MZ1R12_ProcessQueueResponses(t_Z80CPU *cpu, int boardNo)
{
    int processedCount = 0;

    // Parameter checking.
    if (cpu == NULL || boardNo < 0 || boardNo > MAX_MZ1R12_BOARDS)
        return (-1);

    // Loop until all messages relevant to us have been exhausted.
    while (true)
    {
        t_CoreMsg response;
        // See if a response is available, exit if none.
        if (!queue_try_remove(&cpu->responseQueue, &response))
        {
            break;
        }

        // If the response is not for us, push it back to the queue.
        if (response.context != (void *) &mz1r12Ctrl[boardNo])
        {
            queue_add_blocking(&cpu->responseQueue, &response);
            break;
        }

        // Process known messages.
        switch (response.type)
        {
        case MSG_LOAD_COMPLETE:
            mz1r12Ctrl[boardNo].loadPending = false;
            // Failure indicates there is no backing image for the RAMFILE, so ignore, we operate without one.
            if (!response.response.success)
                ;
            break;

        case MSG_WRITE_OP_SCHEDULED:
            mz1r12Ctrl[boardNo].writePending = false;

            // Nothing to do if the write fails, we carry on using the ram image and hope the next write succeeds
            // otherwise the RAMFILE wont be persisted.
            if (!response.response.success)
                ;
            break;

        default:
            break;
        }
        processedCount++;
    }
    return processedCount;
}

// MZ-1R12 S-Ram Register Handler.
// 0xF8 - MZ-1R12 S-Ram Set High Address (W) or Reset (R)
uint8_t __func_in_RAM(MZ1R12_IO_Reg1)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Locate board based on addrress.
    int boardNo;
    for (boardNo = 0; boardNo < mz1r12Count; boardNo++)
    {
        if ((addr & 0xff) >= mz1r12Ctrl[boardNo].ioStartAddr && (addr & 0xff) <= (mz1r12Ctrl[boardNo].ioStartAddr + 3))
            break;
    }
    // Unrecognised address, exit.
    if (boardNo >= mz1r12Count)
        return (result);

    // Process any interqueue responses to update state as necessary.
    MZ1R12_ProcessQueueResponses(cpu, boardNo);

    // Reset address to 0000.
    if (read)
    {
        mz1r12Ctrl[boardNo].sramBoardAddr = 0x0000;
    }
    else
    {
        // Set MSB of address.
        mz1r12Ctrl[boardNo].sramBoardAddr = (data << 8);
    }
    return (result);
}

// MZ-1R12 S-Ram Register Handler.
// 0xF9 - MZ-1R12 S-Ram Set Low Address (W) or Read Data (R)
uint8_t __func_in_RAM(MZ1R12_IO_Reg2)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Locate board based on addrress.
    int boardNo;
    for (boardNo = 0; boardNo < mz1r12Count; boardNo++)
    {
        if ((addr & 0xff) >= mz1r12Ctrl[boardNo].ioStartAddr && (addr & 0xff) <= (mz1r12Ctrl[boardNo].ioStartAddr + 3))
            break;
    }
    // Unrecognised address, exit.
    if (boardNo >= mz1r12Count)
        return (result);

    // Process any interqueue responses to update state as necessary.
    MZ1R12_ProcessQueueResponses(cpu, boardNo);

    // Read = return data at current address.
    if (read)
    {
        result = mz1r12Ctrl[boardNo].sramBoardMem[mz1r12Ctrl[boardNo].sramBoardAddr];

        // Auto increment address on read.
        mz1r12Ctrl[boardNo].sramBoardAddr++;
    }
    else
    {
        // Set LSB of address.
        mz1r12Ctrl[boardNo].sramBoardAddr = (mz1r12Ctrl[boardNo].sramBoardAddr & 0xff00) | data;
    }
    return (result);
}

// MZ-1R12 S-Ram Register Handler.
// 0xFA - MZ-1R12 S-Ram Write Date (W).
uint8_t __func_in_RAM(MZ1R12_IO_Reg3)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Locate board based on address.
    int boardNo;
    for (boardNo = 0; boardNo < mz1r12Count; boardNo++)
    {
        if ((addr & 0xff) >= mz1r12Ctrl[boardNo].ioStartAddr && (addr & 0xff) <= (mz1r12Ctrl[boardNo].ioStartAddr + 3))
            break;
    }
    // Unrecognised address, exit.
    if (boardNo >= mz1r12Count)
        return (result);

    // Process any interqueue responses to update state as necessary.
    MZ1R12_ProcessQueueResponses(cpu, boardNo);

    // Read = not implemented.
    if (!read)
    {
        // Write = write data to current address.
        mz1r12Ctrl[boardNo].sramBoardMem[mz1r12Ctrl[boardNo].sramBoardAddr] = data;

        // Auto increment address on write.
        mz1r12Ctrl[boardNo].sramBoardAddr++;

        // Send a message to set or reset a timer which forces a write of the RAMFILE buffer to SD card.
        // Each write sends a reset and if no reset has occurred in a period of time, the Core0 process writes the
        // RAMFILE to SD card.
        mz1r12Ctrl[boardNo].pendingWriteId = mz1r12Ctrl[boardNo].nextRequestId++;
        mz1r12Ctrl[boardNo].writePending = true;

        t_CoreMsg msg = {.type = MSG_WRITE_FILE_SCHEDULED, .context = &mz1r12Ctrl[boardNo], .requestId = mz1r12Ctrl[boardNo].pendingWriteId};
        strncpy(msg.fileOp.filename, mz1r12Ctrl[boardNo].ramfileName, MAX_IC_FILENAME_LEN - 1);
        msg.fileOp.timeout = MZ1R12_WRITE_TIMER_TIMEOUT;
        msg.fileOp.buffer = mz1r12Ctrl[boardNo].sramBoardMem;
        msg.fileOp.size = MZ1R12_RAM_SIZE;
        queue_try_add(&cpu->requestQueue, &msg);
    }
    return (result);
}
