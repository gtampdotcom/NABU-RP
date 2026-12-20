/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ2500.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-2500 (Super MZ)
//                  This file contains setup and drivers to mimic a Sharp MZ-2500 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//
//                  MZ-2500 I/O map (key ports):
//                    0x80-0x8F : Graphic palette (16 entries, IGRB + priority)
//                    0xB4-0xB5 : Memory mapping registers (8-page MMU)
//                    0xBC-0xBF : Graphics controller (G-CRTC, 25 internal registers)
//                    0xC6-0xC7 : Interrupt controller (VBLANK, timer, printer, RTC)
//                    0xC8-0xC9 : OPN YM2203 (FM+PSG sound, GPIO for system control)
//                    0xCC      : RTC RP5C15
//                    0xCD      : SIO baud rate / address select
//                    0xCE      : Dictionary ROM bank switching
//                    0xCF      : PCG / Kanji ROM bank switching
//                    0xD8-0xDE : MB8876 FDC (3.5" 640KB drives)
//                    0xE0-0xE3 : 8255 PPI (cassette/voice, BST/NST)
//                    0xE4-0xE7 : 8253 PIT (31.25 kHz clock)
//                    0xE8-0xEB : Z80B PIO (keyboard, compat VRAM)
//                    0xEF      : Joystick (2 Atari-compatible ports)
//                    0xF0-0xF3 : 8253 gate pulse
//                    0xF4-0xF7 : CRT controller (expanded, compat mode select)
//                    0xFE-0xFF : Printer
//
//                  MZ-2500 memory banking (ports B4h/B5h):
//                    8 x 8K pages, each independently mapped to any memory block.
//                    Boot (BST): Pages 0-3 = IPL ROM, Pages 4-7 = RAM
//                    Normal (NST): All pages = RAM (software-controlled banking)
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ2000/MZ80B drivers.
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

#ifndef MZ2500_H
#define MZ2500_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"

// PSRAM bank constants.
#define MZ2500_MEMBANK_MAIN0    0         // Main RAM 0-63K (MB 00h-07h).
#define MZ2500_MEMBANK_MAIN1    1         // Main RAM 64-127K (MB 08h-0Fh).
#define MZ2500_MEMBANK_IPL      2         // IPL ROM 32K (MB 34h-37h).
#define MZ2500_MEMBANK_EXT0     3         // Extended RAM 0-63K (MB 10h-17h, MZ-1R26).
#define MZ2500_MEMBANK_EXT1     4         // Extended RAM 64-127K (MB 18h-1Fh, MZ-1R26).

// MMU constants.
#define MZ2500_MMU_PAGES        8         // 8 x 8K pages in 64K address space.
#define MZ2500_MMU_PAGE_SIZE    0x2000    // 8K per page.
#define MZ2500_MMU_BLOCKS_PER_PAGE 16     // 8192 / 512 = 16 membankPtr entries per MMU page.

// Memory block ranges (as written to port B5h).
#define MZ2500_MB_MAIN_START    0x00      // Main RAM: 00h-0Fh (128K).
#define MZ2500_MB_MAIN_END      0x0F
#define MZ2500_MB_EXT_START     0x10      // Extended RAM: 10h-1Fh (MZ-1R26, 128K).
#define MZ2500_MB_EXT_END       0x1F
#define MZ2500_MB_GVRAM_START   0x20      // Standard GVRAM: 20h-27h (64K, B/R/G/I planes).
#define MZ2500_MB_GVRAM_END     0x27
#define MZ2500_MB_GVRAME_START  0x28      // Extended GVRAM: 28h-2Fh (MZ-1R27, 64K).
#define MZ2500_MB_GVRAME_END    0x2F
#define MZ2500_MB_RMW_START     0x30      // GVRAM Read-Modify-Write: 30h-33h.
#define MZ2500_MB_RMW_END       0x33
#define MZ2500_MB_IPL_START     0x34      // IPL ROM: 34h-37h (32K).
#define MZ2500_MB_IPL_END       0x37
#define MZ2500_MB_TVRAM         0x38      // Text VRAM: 38h (8K).
#define MZ2500_MB_KANJI_PCG     0x39      // Kanji ROM / PCG: 39h (banked via CFh).
#define MZ2500_MB_DICT          0x3A      // Dictionary ROM: 3Ah (banked via CEh).
#define MZ2500_MB_COMMROM_START 0x3C      // Communication ROM: 3Ch-3Fh.
#define MZ2500_MB_COMMROM_END   0x3F

// Compatibility mode constants (from CRT register 0Fh MOD bits).
#define MZ2500_MODE_NATIVE      0x00      // MZ-2500 native mode.
#define MZ2500_MODE_MZ2000      0x01      // MZ-2000 compatibility mode.
#define MZ2500_MODE_MZ80B       0x02      // MZ-80B compatibility mode.
#define MZ2500_MODE_FIXED       0x03      // Fixed MZ-2500 mode.

// Private prototypes.
void MZ2500_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void MZ2500_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ2500_IO_WT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_MMU(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_PPI(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_PIO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_CRT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_IntCtrl(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_IO_OPN(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2500_PollCB(t_Z80CPU *cpu);
uint8_t MZ2500_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ2500_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

// Driver override callbacks — set in MZ2500_Init on cpu->_Z80.reti / cpu->_Z80.fetch / cpu->_Z80.inta.
uint8_t MZ2500_fetchByte(void *context, uint16_t address);
uint8_t MZ2500_readIntAck(void *context, uint16_t address);
void MZ2500_retiHandler(void *context);

// Debug trace — dump MMU/IO event ring buffer.
void MZ2500_dumpTrace(void);


#endif  // MZ2500_H
