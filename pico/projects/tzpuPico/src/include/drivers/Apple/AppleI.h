/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            AppleI.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     6502 CPU DRIVER - Apple I (Apple-1) persona, public interface.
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

#ifndef APPLEI_H
#define APPLEI_H

#include "M6502CPU.h"

// Terminal modes ("terminal" in the driver's JSON object).
#define APPLEI_TERM_PHYSICAL   0       // The machine's own PIA, keyboard and video terminal. Default.
#define APPLEI_TERM_VIRTUAL    1       // A virtual PIA bridged to a USB serial port; the real PIA is never touched.
#define APPLEI_TERM_MIRROR     2       // Both: the real keyboard and display keep working, USB serial joins them.

#define APPLEI_USB_DEFAULT     2       // USB serial port A (CDC 2). Ports 2-4 are the bridged ones.

// Config parse (M6502CPU_configDriversFromJSON), applied before Init.
void     AppleI_SetTerminal(uint8_t mode);
void     AppleI_SetUsb(int itf);

// Machine tuning: the Apple I's map for the bus engine. Applied at config parse time, before the
// driver object's own keys, so every value is a default the config can override.
void     AppleI_Tuning(t_M6502CPU *cpu);

// Persona entry point, reached through M6502CPU_getVirtualFunc("AppleI").
uint8_t *AppleI_Init(t_M6502CPU *cpu, t_drvROMConfig *config);

// Diagnostics (dbgsh / reports): keys delivered, characters displayed, characters discarded.
void     AppleI_Stats(uint32_t *keys, uint32_t *chars, uint32_t *drops);

#endif  // APPLEI_H
