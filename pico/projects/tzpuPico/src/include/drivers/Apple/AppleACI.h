/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            AppleACI.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     6502 CPU DRIVER - Apple I virtual ACI (Apple Cassette Interface).
//                  A virtual ACI card at $C000-$C0FF with tape images on the SD card: plays WAV and
//                  BIN images into the card's tape input and records the card's output to WAV + BIN.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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

#ifndef APPLEACI_H
#define APPLEACI_H

#include "M6502CPU.h"

#define APPLEACI_QUEUE_MAX     6       // Tape carousel slots.
#define APPLEACI_LEADER_DEF    1.0f    // Default minimum leader (seconds) played before each record.

void     AppleACI_SetConfig(uint8_t enable, float leaderSec);
void     AppleACI_SetConfigSlot(uint8_t slot, const char *tapeFile);
void     AppleACI_SetProm(const char *romFile);
uint8_t  AppleACI_Enabled(void);
void     AppleACI_Init(t_M6502CPU *cpu);
void     AppleACI_Reset(void);
uint8_t  AppleACI_Poll(t_M6502CPU *cpu);

void     AppleACI_DbgStatus(void);
void     AppleACI_DbgSelect(int slot);
void     AppleACI_DbgRewind(void);

void     AppleACI_GetQueueString(char *buf, size_t len);
void     AppleACI_QueueChange(t_M6502CPU *cpu, const char *param);

#endif  // APPLEACI_H
