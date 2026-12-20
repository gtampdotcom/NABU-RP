/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80K.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-80K
//                  Setup and drivers to mimic a Sharp MZ-80K/C/1200 machine internally to increase
//                  speed through use of internal RAM and to provide virtual expansion drivers
//                  (MZ-80FD / MZ-80FIO floppy disk interface using the Toshiba T3444M FDC).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2026 v1.0 - Initial write based on the MZ-80A driver (no MEMSW).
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

#ifndef MZ80K_H
#define MZ80K_H

#include "drivers/Sharp/MZ.h"

// Constants.
#define MZ80K_MEMBANK_0       0         // Primary RAM bank.

// Private prototypes.
void    MZ80K_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void    MZ80K_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ80K_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80K_IO_MEMSW(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80K_IO_MEMSWR(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80K_fetchOpcode(void *context, uint16_t address);
uint8_t MZ80K_fetchByte(void *context, uint16_t address);
uint8_t MZ80K_readByte(void *context, uint16_t address);
void    MZ80K_writeByte(void *context, uint16_t address, uint8_t value);
uint8_t MZ80K_Reset(t_Z80CPU *cpu);
uint8_t MZ80K_PollCB(t_Z80CPU *cpu);
uint8_t MZ80K_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ80K_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ80K_H
