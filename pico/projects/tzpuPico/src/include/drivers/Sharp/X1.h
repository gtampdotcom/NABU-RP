/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            X1.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp X1 / X1 Turbo machine driver.
//                  Machine (persona) driver for the Sharp X1 family. The picoZ80 runs the X1 in PHYSICAL
//                  mode (the real X1 hardware provides memory, video, keyboard and sub-CPU); this driver
//                  registers the machine and its interface cards (built-in FDC, CMT).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write. Physical-passthrough machine + virtual FDC interface card.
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

#ifndef X1_H
#define X1_H

#include "drivers/Sharp/MZ.h"

// Constants.
#define X1_MEMBANK_0          0         // Primary PSRAM bank for the X1 (physical passthrough / native layout).

// Public prototypes. X1_Init matches t_VirtualFunc (validation + configuration modes).
uint8_t X1_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);
uint8_t X1_Reset(t_Z80CPU *cpu);
uint8_t X1_PollCB(t_Z80CPU *cpu);
uint8_t X1_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

#endif  // X1_H
