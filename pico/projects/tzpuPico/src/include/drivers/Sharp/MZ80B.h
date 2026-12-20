/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80B.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-80B
//                  This file contains setup and drivers to mimic a Sharp MZ-80B machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  Based on the MZ2000 driver but adapted for the MZ-80B memory map and peripherals.
//
//                  MZ-80B I/O map (I/O port space, not memory-mapped):
//                    0xE0-0xE3 : 8255 PPI  (cassette, BST/NST memory mode, LEDs, display reverse)
//                    0xE4-0xE7 : 8253 PIT  (timers, 31.25 kHz clock)
//                    0xE8-0xEB : Z80 PIO   (keyboard, VRAM paging)
//                    0xF4      : Graphic VRAM page select (GRPH I / GRPH II input/output control)
//
//                  MZ-80B memory map:
//                    Boot (BST): 0x0000-0x07FF = IPL ROM (2K), 0x8000-0xFFFF = RAM(I) (32K)
//                    Normal (NST): 0x0000-0x7FFF = RAM(I), 0x8000-0xFFFF = RAM(II) (optional)
//                    VRAM (PIO A7=1): 0xD000-0xDFFF = Character VRAM, 0xE000-0xFFFF = Graphics VRAM
//                    VRAM (PIO A6=1): 0x5000-0x5FFF = Character VRAM, 0x6000-0x7FFF = Graphics VRAM
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ2000 driver.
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

#ifndef MZ80B_H
#define MZ80B_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"

// Constants.
#define MZ80B_MEMBANK_0       0         // Primary RAM bank (IPL ROM + RAM in boot, swapped RAM in normal).
#define MZ80B_MEMBANK_1       1         // Secondary RAM bank (0x8000-0xFFFF in normal mode).

// Private prototypes.
void MZ80B_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void MZ80B_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ80B_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80B_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80B_IO_PPI(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80B_IO_PIO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80B_PollCB(t_Z80CPU *cpu);
uint8_t MZ80B_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ80B_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ80B_H
