/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Open6502.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     6502 CPU DRIVER - Open6502 (generic/experimenter) persona, public interface.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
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

#ifndef OPEN6502_H
#define OPEN6502_H

#include "M6502CPU.h"

// Persona entry point, reached through M6502CPU_getVirtualFunc("Open6502"). Loads any driver-level
// ROM images the persona's configuration names and leaves the memory map as the JSON defined it.
uint8_t *Open6502_Init(t_M6502CPU *cpu, t_drvROMConfig *config);

#endif  // OPEN6502_H
