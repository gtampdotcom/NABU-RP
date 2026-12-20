/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80A.h
// Created:         Apr 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ80A
//                  This file contains setup and drivers to mimic a Sharp MZ-80A machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Apr 2026 v1.0 - Initial write based on MZ700 driver.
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

#ifndef MZ80A_H
#define MZ80A_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"

// Constants.
#define MZ80A_MEMBANK_0       0         // Primary RAM bank.
#define MZ80A_MEMBANK_1       1         // RAM bank to use for paging in RAM.

// Private prototypes.
void MZ80A_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void MZ80A_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ80A_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80A_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80A_IO_MEMSW(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80A_IO_MEMSWR(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80A_PollCB(t_Z80CPU *cpu);
uint8_t MZ80A_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ80A_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ80A_H
