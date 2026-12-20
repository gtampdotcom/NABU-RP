/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R23.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R23 Kanji ROM / MZ-1R24 Dictionary ROM Board
//                  This file contains setup and driver to emulate the MZ-1R23 Kanji ROM board and
//                  the MZ-1R24 Dictionary ROM board.
//
//                  I/O ports:
//                    B8h (W): Control register
//                      Bit 7: KANJI — 1=Kanji ROM, 0=Dictionary ROM
//                      Bit 6: ENDIAN — 0=Bit7 left/Bit0 right, 1=Bit0 left/Bit7 right
//                      Bits 0-1: BANK — Dictionary ROM bank select (00-11)
//
//                    B9h (W): Address set via OUT (C),A — upper byte from B register (A15-A8),
//                             lower byte from A register (D7-D0).
//                      Kanji mode: sets kanji pattern number; internal byte address = pattern * 32.
//                      Dict mode: sets raw byte address within selected bank.
//
//                    B9h (R): Data read with auto-increment.
//                      Kanji: pattern bytes in order upper-left, lower-left, upper-right, lower-right
//                      (four 8x8 quadrants of a 16x16 character, 8 bytes per quadrant = 32 bytes total).
//
//                  Kanji pattern number = (JisH - 0x21 - ((JisH > 0x30) ? 0x08 : 0x00)) * 94
//                                       + (JisL - 0x21)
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

#ifndef MZ1R23_H
#define MZ1R23_H

// Constants.
#define MZ1R23_DEFAULT_BASE      0xB8      // Default I/O base port (base+0 = Control, base+1 = Address/Data).
#define MZ1R23_KANJI_ROM_MAX     131072    // 128KB kanji ROM (4 × HN61256 32KB, ~4096 JIS patterns).
#define MZ1R23_DICT_ROM_MAX      262144    // 256KB dictionary ROM (8 × HN61256 32KB = 4 × 64KB banks).
#define MZ1R23_DICT_BANK_SIZE    65536     // 64KB per dictionary bank.
#define MZ1R23_PATTERN_SIZE      32        // 32 bytes per 16x16 kanji pattern (4 quadrants × 8 bytes).

// Control register (B8h) bit definitions.
#define MZ1R23_CTRL_KANJI        0x80      // Bit 7: 1=Kanji ROM, 0=Dictionary ROM.
#define MZ1R23_CTRL_ENDIAN       0x40      // Bit 6: 1=Bit-reversed byte order.
#define MZ1R23_CTRL_BANK_MASK    0x03      // Bits 0-1: Dictionary ROM bank select.

// Load state.
enum t_MZ1R23LoadCtrl
{
    MZ1R23_NO_FILE = 0,                    // No file specified.
    MZ1R23_NOT_LOADED = 1,                 // File specified but not yet loaded.
    MZ1R23_LOADED = 2                      // ROM loaded and ready.
};

// Struct for the MZ-1R23/MZ-1R24 board state.
typedef struct
{
    // Control registers.
    uint8_t ctrlReg;                       // B8h control register value.
    uint32_t readAddr;                     // Current byte-level read address (auto-increments on read).

    // Kanji ROM.
    uint8_t *kanjiRom;                     // Kanji ROM data buffer.
    uint32_t kanjiRomSize;                 // Actual size of loaded kanji ROM.
    char *kanjiFileName;                   // Filename on SD card.
    enum t_MZ1R23LoadCtrl kanjiLoadCtl;    // Load state.
    bool kanjiLoadPending;                 // True while inter-core load is in progress.

    // Dictionary ROM (optional).
    uint8_t *dictRom;                      // Dictionary ROM data buffer (NULL if not present).
    uint32_t dictRomSize;                  // Actual size of loaded dictionary ROM.
    char *dictFileName;                    // Filename on SD card.
    enum t_MZ1R23LoadCtrl dictLoadCtl;     // Load state.
    bool dictLoadPending;                  // True while inter-core load is in progress.
} t_MZ1R23;

// Public prototypes.
uint8_t MZ1R23_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ1R23_Reset(t_Z80CPU *cpu);
uint8_t MZ1R23_PollCB(t_Z80CPU *cpu);
uint8_t MZ1R23_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1R23_IO_Ctrl(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1R23_IO_Data(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
int MZ1R23_ProcessQueueResponses(t_Z80CPU *cpu);

#endif  // MZ1R23_H
