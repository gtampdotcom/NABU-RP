/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCJim.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - JIM paged expansion RAM on the BBC 1 MHz bus (the Pi1MHz
//                  convention): page registers $FCFD-$FCFF select the 256-byte page of a PSRAM
//                  region visible at $FD00-$FDFF; optional byte mode at $FC00-$FC03. The BBC-B
//                  persona's BBC-JIMRAM interface.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
// Public License for more details.
//
// You should have received a copy of the GNU General Public License along with this program. If not,
// see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#ifndef BBCJIM_H
#define BBCJIM_H

// Configuration (from the persona's "if" entry) - before BBCJim_Init. sizeKB 64-2048 (power of two
// rounding is not required: addresses wrap at the size), initFile = SD path loaded into the RAM at
// boot (Pi1MHz's JIM_Init.bin and the like, optional), byteMode = also decode $FC00-$FC03.
void    BBCJim_SetConfig(uint8_t enable, uint32_t sizeKB, const char *initFile, uint8_t byteMode);
void    BBCJim_Init(t_M6502CPU *cpu);        // PSRAM from the arena, the FUNC entries.
void    BBCJim_Remap(t_M6502CPU *cpu);       // reinstall the FUNC entries (the host window was rebuilt).
void    BBCJim_Poll(t_M6502CPU *cpu);        // reporting.
void    BBCJim_Core0Service(void);           // Core 0 main loop: the init-file load once the SD link is up.
void    BBCJim_HostReset(t_M6502CPU *cpu);   // /RES: page registers cleared (the RAM content is kept).
uint8_t BBCJim_Enabled(void);
void    BBCJim_DbgStatus(void);

#endif // BBCJIM_H
