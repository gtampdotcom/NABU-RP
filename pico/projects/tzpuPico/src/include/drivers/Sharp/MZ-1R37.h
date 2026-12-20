/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R37.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R37 640K EMM
//                  This file contains setup and driver to emulate the MZ-1R37 640KB Expanded Memory
//                  Manager board.
//
//                  I/O ports (no auto-increment — all addressing via OUT (C),A / IN A,(C)):
//                    ACh (W): Address latch — sets address[19:8].
//                             Bits from OUT (C),A:  B register = address[19:16] (upper nibble)
//                                                   A register = address[15:8]  (mid byte)
//                    ADh (W): Data write — address[7:0] from B register, data from A register.
//                    ADh (R): Data read  — address[7:0] from B register, data returned in A register.
//
//                  20-bit address space (1MB), 640KB physically populated.
//                  Addresses above 640KB (0xA0000) return 0xFF on read.
//
//                  Note from I/O map: "There is no automatic address increment."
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

#ifndef MZ1R37_H
#define MZ1R37_H

// Constants.
#define MZ1R37_RAM_SIZE             655360    // 640KB = 640 x 1024 bytes.
#define MZ1R37_ADDR_MASK            0xFFFFF   // 20-bit address space (1MB).
#define MZ1R37_DEFAULT_BASE         0xAC      // Default I/O base address.
#define MZ1R37_PORT_COUNT           2         // Number of consecutive I/O ports used.
#define MZ1R37_PAGE_SIZE            512       // Dirty tracking granularity (matches SD sector size).
#define MZ1R37_PAGE_COUNT           (MZ1R37_RAM_SIZE / MZ1R37_PAGE_SIZE)  // 1280 pages.
#define MZ1R37_DIRTY_MAP_SIZE       ((MZ1R37_PAGE_COUNT + 7) / 8)         // 160 bytes bitmap.
#define MZ1R37_WRITE_QUIESCE_US     2000000   // 2 seconds after last write before flushing dirty pages.

// Struct for the MZ-1R37 EMM board state.
typedef struct
{
    uint8_t  *ram;                            // 640KB RAM buffer.
    uint32_t  addrLatch;                      // Latched address bits [19:8] (from port ACh write).
    uint8_t   ioBase;                         // I/O base address.
    char     *ramfileName;                    // Backing file on ESP32 SD card (NULL = no persistence).
    queue_t  *requestQueue;                   // Inter-core request queue (to Core 0).
    queue_t  *responseQueue;                  // Inter-core response queue (from Core 0).
    bool      loadPending;                    // Backing file load in progress.
    bool      sectorWritePending;             // A single sector write is in flight.
    uint32_t  pendingWriteId;                 // Request ID for pending sector write.
    uint32_t  nextRequestId;                  // Monotonic request ID counter.
    uint8_t   dirtyMap[MZ1R37_DIRTY_MAP_SIZE]; // Bitmap: 1 bit per 512-byte page.
    bool      hasDirtyPages;                  // Quick flag: at least one dirty page exists.
    absolute_time_t lastWriteTime;            // Time of last Z80 write (for quiesce detection).
    int       flushScanPos;                   // Current position in dirty map scan.
} t_MZ1R37;

// Public prototypes.
uint8_t MZ1R37_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ1R37_Reset(t_Z80CPU *cpu);
uint8_t MZ1R37_PollCB(t_Z80CPU *cpu);
uint8_t MZ1R37_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1R37_IO_AddrLatch(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1R37_IO_Data(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ1R37_H
