/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ2000.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-2000
//                  This file contains setup and drivers to mimic a Sharp MZ-2000 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  Based on the MZ80A driver but adapted for the MZ-2000 memory map and peripherals.
//
//                  MZ-2000 I/O map (I/O port space, not memory-mapped):
//                    0xD8-0xDE : MB8866 FDC
//                    0xE0-0xE3 : 8255 PPI  (cassette, BST/NST memory mode)
//                    0xE4-0xE7 : 8253 PIT  (timers)
//                    0xE8-0xEB : Z80 PIO   (keyboard, VRAM paging)
//                    0xF4-0xF7 : Colour CRT / Graphics VRAM bank select
//
//                  MZ-2000 memory map:
//                    Boot (BST): 0x0000-0x7FFF = IPL ROM, 0x8000-0xFFFF = RAM
//                    Normal (NST): 0x0000-0xFFFF = RAM (0x8000 content swapped to 0x0000)
//                    VRAM (PIO A7=1): 0xD000-0xD7FF = Character VRAM (A6=1)
//                                     0xC000-0xFFFF = Graphics VRAM (A6=0, bank via port 0xF7)
//
//                  HARDWARE COMPATIBILITY - MZ-2500 in MZ-2000 mode:
//                    VIRTUAL mode is designed for and validated on a REAL MZ-2000 and MUST NOT be used on an MZ-2500
//                    running in MZ-2000 mode. The MZ-2500 has a different IPL ROM (its reset vector at 0x0000 starts
//                    with C3 xx xx (JP), NOT the MZ-2000's 18 04 (JR START)) and a different BST/NST boot sequence.
//                    The virtual driver detects boot mode by reading the MZ-2000 IPL-ROM signature (18 04) at physical
//                    0x0000 and pulses 8255 PC3 to force BST on an IPL reset; on an MZ-2500 that signature is never
//                    present and the PC3 pulse does not drive its gate array, so an IPL reset falls through to NST and
//                    the machine will not re-boot. Use PHYSICAL mode on an MZ-2500 - there the MZ-2500's own gate array
//                    handles all BST/NST/mapping and the driver only passes through, which works correctly.
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ80A driver.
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

#ifndef MZ2000_H
#define MZ2000_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"

// Constants.
#define MZ2000_MEMBANK_0       0         // Primary RAM bank (IPL ROM + RAM in boot, swapped RAM in normal).
#define MZ2000_MEMBANK_1       1         // Secondary RAM bank (0x8000-0xFFFF in normal mode).

// Private prototypes.
void MZ2000_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void MZ2000_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ2000_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2000_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2000_IO_PPI(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2000_IO_PIO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2000_PollCB(t_Z80CPU *cpu);
uint8_t MZ2000_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ2000_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ2000_H
