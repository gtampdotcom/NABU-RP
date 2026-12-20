/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            PIO-3034.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - PIO-3034 320K EMM (IO DATA)
//                  This file contains setup and driver to emulate the PIO-3034 320KB Expanded Memory
//                  Manager board by IO DATA.
//
//                  I/O ports (base address selectable via DIP switch, default 00h):
//                    Base+0 (W): Address counter bits [7:0]
//                    Base+1 (W): Address counter bits [15:8]
//                    Base+2 (W): Address counter bits [18:16]
//                    Base+3 (R): Data read, address counter auto-increment
//                    Base+3 (W): Data write, address counter auto-increment
//
//                  19-bit address space (512KB), 320KB physically populated.
//                  Addresses above 320KB (0x50000) return 0xFF on read.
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

#ifndef PIO3034_H
#define PIO3034_H

// Constants.
#define PIO3034_RAM_SIZE        327680    // 320KB = 320 × 1024 bytes.
#define PIO3034_ADDR_MASK       0x7FFFF   // 19-bit address space (512KB).
#define PIO3034_DEFAULT_BASE    0x00      // Default I/O base address.
#define PIO3034_PORT_COUNT      4         // Number of consecutive I/O ports used.

// Struct for the PIO-3034 EMM board state.
typedef struct
{
    uint8_t *ram;                          // 320KB RAM buffer.
    uint32_t addr;                         // 19-bit address counter.
    uint8_t ioBase;                        // I/O base address (DIP-switch selectable).
} t_PIO3034;

// Public prototypes.
uint8_t PIO3034_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t PIO3034_Reset(t_Z80CPU *cpu);
uint8_t PIO3034_PollCB(t_Z80CPU *cpu);
uint8_t PIO3034_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t PIO3034_IO_AddrLo(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t PIO3034_IO_AddrMid(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t PIO3034_IO_AddrHi(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t PIO3034_IO_Data(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // PIO3034_H
