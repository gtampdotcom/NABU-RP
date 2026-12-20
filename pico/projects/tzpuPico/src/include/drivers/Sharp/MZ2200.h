/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ2200.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-2200
//                  This file contains setup and drivers to mimic a Sharp MZ-2200 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  Based on the MZ80A driver but adapted for the MZ-2200 memory map and peripherals.
//
//                  MZ-2200 I/O map (I/O port space, not memory-mapped):
//                    0xD8-0xDE : MB8866 FDC
//                    0xE0-0xE3 : 8255 PPI  (cassette, BST/NST memory mode)
//                    0xE4-0xE7 : 8253 PIT  (timers)
//                    0xE8-0xEB : Z80 PIO   (keyboard, VRAM paging)
//                    0xF4-0xF7 : Colour CRT / Graphics VRAM bank select
//
//                  MZ-2200 memory map:
//                    Boot (BST): 0x0000-0x7FFF = IPL ROM, 0x8000-0xFFFF = RAM
//                    Normal (NST): 0x0000-0xFFFF = RAM (0x8000 content swapped to 0x0000)
//                    VRAM (PIO A7=1): 0xD000-0xD7FF = Character VRAM (A6=1)
//                                     0xC000-0xFFFF = Graphics VRAM (A6=0, bank via port 0xF7)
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

#ifndef MZ2200_H
#define MZ2200_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"

// Constants.
#define MZ2200_MEMBANK_0       0         // Primary RAM bank (IPL ROM + RAM in boot, swapped RAM in normal).
#define MZ2200_MEMBANK_1       1         // Secondary RAM bank (0x8000-0xFFFF in normal mode).

// Private prototypes.
void MZ2200_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void MZ2200_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ2200_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2200_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2200_IO_PPI(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2200_IO_PIO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ2200_PollCB(t_Z80CPU *cpu);
uint8_t MZ2200_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ2200_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ2200_H
