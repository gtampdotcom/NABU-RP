/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ1E24.h
// Created:         Jul 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-1E24 dual RS-232C serial interface card.
//                  The MZ-1E24 is register-compatible with the MZ-8BIO3 (its "BI" mode is documented as
//                  MZ-8BIO3 compatible; "ST" mode only rewires the DE-9 connector). Both are built
//                  around a Z80 SIO at ports B0-B3H, so this driver reuses the shared SIOCard_*
//                  implementation in MZ8BIO3.c and only supplies its own Init entry point (ST mode).
//
// Credits:         MZ-1E24 service manual (RS-232C interface for MZ-80B/700/800).
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jul 2026 v1.0 - Initial write.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify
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

#ifndef MZ1E24_H
#define MZ1E24_H

#include "Z80CPU.h"
#include "drivers/Sharp/MZ8BIO3.h"   // Shared SIOCard_* implementation.

// MZ-1E24 entry point (ST mode). Reset/Poll/Task are the shared SIOCard_* handlers.
uint8_t MZ1E24_Init(t_Z80CPU *cpu, t_drvIFConfig *config);

#endif  // MZ1E24_H
