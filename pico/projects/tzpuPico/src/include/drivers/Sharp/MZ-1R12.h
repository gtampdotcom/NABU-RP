/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R12.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R12 32K RAMFILE with persistence.
//                  This file contains setup and driver to mimic an MZ-1R12 32 RAMFILE with persistence.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the z80 struct.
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

#ifndef MZ1R12_H
#define MZ1R12_H

// Constants.
#define MAX_MZ1R12_BOARDS 4              // Maximum number of MZ1R12 boards in the system.
#define MZ1R12_RAM_SIZE 32768            // RAM size on an MZ1R12 board.
#define MZ1R12_WRITE_TIMER_TIMEOUT 2000  // Number of microseconds from a write request to it being actioned.

enum t_MZ1R12RamFileCtrl
{
    RAMFILE_NO_FILE = 0,     // No file defined as disk image.
    RAMFILE_NOT_LOADED = 1,  // File has not been loaded into RAM.
};

// Struct for the MZ-1R12 S-RAM board instance.
typedef struct
{
    uint8_t *sramBoardMem;                // 32K Battery Backed S-RAM memory.
    uint16_t sramBoardAddr;               // Address pointer of the MZ-1R12 32K S-RAM board memory.
    bool systemBoard;                     // Is this a system board, ie. ROM enabled?
    uint8_t ioStartAddr;                  // Starting address of the I/O registers.
    char *ramfileName;                    // Filename of the RAM backup on the ESP32 SD card.
    enum t_MZ1R12RamFileCtrl ramfilectl;  // RAM backup file control.
    bool loadPending;                     // True if disk image load is pending
    uint32_t pendingWriteId;              // Request ID for current pending write
    bool writePending;                    // True if write to SD is pending
    uint32_t nextRequestId;               // Monotonic request ID
    absolute_time_t lastWriteTime;        // Time of last write to ramboard, used to flush to SD.
} t_MZ1R12;

// Public prototypes.
uint8_t MZ1R12_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ1R12_Reset(t_Z80CPU *cpu);
uint8_t MZ1R12_PollCB(t_Z80CPU *cpu);
uint8_t MZ1R12_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1R12_IO_Reg1(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1R12_IO_Reg2(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1R12_IO_Reg3(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ1R12_H
