/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCCMT.h
// Created:         Sept 2026
// Author(s):       Philip Smart
// Description:     Virtual cassette (UEF tape) interface for the BBC persona - public API.
//                  See BBCCMT.c for the design.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Sept 2026 v1.0 - Initial write.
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
#ifndef BBCCMT_H
#define BBCCMT_H

// Config capture (called during JSON parse, before init).
void BBCCMT_SetConfig(uint8_t enable, const char *tapeFile, uint32_t speed);
void BBCCMT_SetConfigSlot(uint8_t slot, const char *tapeFile);

// Lifecycle - called by BBCModelB (the owning persona driver).
void BBCCMT_Init(t_M6502CPU *cpu);     // build the virtual ACIA/SERPROC map + queue the tape load.
void BBCCMT_Remap(t_M6502CPU *cpu);    // reinstall the FUNC entries (after a TST restore rebuilt $FE00-$FEFF).
void BBCCMT_Poll(t_M6502CPU *cpu);     // tape load completion, record areas, event reporting - call from the driver poll.
void BBCCMT_Core0Service(void);        // Core 0 main loop: the tape file read into an arena pool region sized to it.
void BBCCMT_FastTick(t_M6502CPU *cpu); // sub-ms pacing (RAM-resident) - chained from the persona's fast tick.

// dbgsh 'bbc tape' forensics.
void BBCCMT_DbgStatus(void);
void BBCCMT_DbgRewind(void);
void BBCCMT_DbgSelect(t_M6502CPU *cpu, int slot);
void BBCCMT_DbgAttach(t_M6502CPU *cpu, int on);
void BBCCMT_DbgTrace(int on);
uint8_t BBCCMT_Enabled(void);
// The cassette model's ACIA / Serial ULA handlers, for a driver layered in front of them (the RS423 port).
uint8_t *BBCCMT_AciaAccess(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t *BBCCMT_SerProcAccess(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data);

// Web GUI deck integration.
void BBCCMT_GetQueueString(char *buf, size_t len);
void BBCCMT_QueueChange(t_M6502CPU *cpu, const char *param);

#endif // BBCCMT_H
