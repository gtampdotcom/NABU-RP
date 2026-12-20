/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCTeletext.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual Acorn Teletext adapter on the BBC 1 MHz bus (FRED
//                  $FC10-$FC13): the status/control latch, row counter and 16 x 64 row buffer the
//                  Acorn Teletext ROM (ATS / TFS) reads after each field interrupt. The broadcast is a
//                  capture file on the SD card or a teletext packet server over TCP, one source per
//                  channel. The BBC-B persona's BBC-TTX interface.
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
#ifndef BBCTELETEXT_H
#define BBCTELETEXT_H

#define BBCTTX_CHANNELS   4

// Configuration (from the persona's "if" entry) - before BBCTeletext_Init. Each channel (the control
// latch's bits 0-1) has a source: an SD path (a .t42 raw packet stream - 42-byte packets, 16 per
// field - or a BeebEm-style capture of 860-byte fields, told apart by the .t42 extension), or
// "tcp://a.b.c.d:port" (a teletext packet server: frames of two fields of 16 x 42 bytes, the kind
// BeebEm connects to on 19761 + channel). NULL / "" = no signal on that channel.
void    BBCTeletext_SetConfig(uint8_t enable);
void    BBCTeletext_SetChannel(uint8_t channel, const char *source);
void    BBCTeletext_Init(t_M6502CPU *cpu);         // the FUNC entries, the field ring from the PSRAM arena.
void    BBCTeletext_Remap(t_M6502CPU *cpu);        // reinstall the FUNC entries (the host window was rebuilt).
void    BBCTeletext_FastTick(t_M6502CPU *cpu);     // sub-ms service: the 50 Hz field machine (RAM-resident).
void    BBCTeletext_Poll(t_M6502CPU *cpu);         // reporting (Core 1, every ~250 ms).
void    BBCTeletext_Core0Service(void);            // Core 0 main loop: the selected channel's file reader or TCP client.
void    BBCTeletext_HostReset(t_M6502CPU *cpu);    // /RES: the latch and the pointers cleared.
uint8_t BBCTeletext_Enabled(void);
void    BBCTeletext_ChangeChannel(uint8_t channel, const char *source);   // web GUI: a new source for a channel ("" = none). Core 0.
void    BBCTeletext_DbgStatus(void);

#endif // BBCTELETEXT_H
