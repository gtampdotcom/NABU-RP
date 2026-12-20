/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Open.h
// Created:         Jul 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Open (generic/experimenter) persona.
//                  A vanilla Z80 personality with no machine-specific hardware. Its purpose is to let a
//                  user experimenting with their own Z80 board, or running an unknown machine, attach the
//                  machine-agnostic virtual interface cards (memory cards, parallel/serial I/O, a virtual
//                  FDC, LAN) which appear purely as I/O ports or memory-mapped regions. Only interfaces
//                  that need no persona-specific support are offered.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jul 2026 v1.0 - Initial write.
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

#ifndef OPEN_H
#define OPEN_H

#include "drivers/Sharp/MZ.h"

// Constants.
#define OPEN_MEMBANK_0        0        // Primary RAM bank (the Open persona is single-bank).

// Private prototypes.
void    Open_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t Open_Reset(t_Z80CPU *cpu);
uint8_t Open_PollCB(t_Z80CPU *cpu);
uint8_t Open_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t Open_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // OPEN_H
