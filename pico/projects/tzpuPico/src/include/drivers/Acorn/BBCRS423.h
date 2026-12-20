/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCRS423.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual RS423 serial port: the 6850 ACIA ($FE08) and Serial ULA
//                  ($FE10) in their RS423 role (ULA bit 6), carried to a USB CDC port on the pico or a
//                  TCP connection through the ESP32, paced at the selected baud. Layered over the
//                  cassette driver's ACIA/ULA model, which keeps the cassette role. The BBC-B persona's
//                  BBC-RS423 interface.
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
#ifndef BBCRS423_H
#define BBCRS423_H

// Configuration (from the persona's "if" entry) - before BBCRS423_Init. transport = "usb" (the pico's
// third USB serial port), "tcp://:port" (listen for one terminal), "tcp://a.b.c.d:port" (connect out,
// the null modem to a telnet host); pace = 1 delivers and accepts bytes at the selected baud rate
// (period transfer software times on it), 0 = as fast as the ACIA is read.
void    BBCRS423_SetConfig(uint8_t enable, const char *transport, uint8_t pace);
void    BBCRS423_Init(t_M6502CPU *cpu);        // the ACIA/ULA overlay (after the cassette's, which it chains to), the rings.
void    BBCRS423_Remap(t_M6502CPU *cpu);       // reinstall the FUNC entries (the host window was rebuilt).
void    BBCRS423_FastTick(t_M6502CPU *cpu);    // sub-ms service: byte pacing in and out (RAM-resident).
void    BBCRS423_Core0Service(void);           // Core 0 main loop: the TCP transport.
void    BBCRS423_Poll(t_M6502CPU *cpu);        // reporting.
void    BBCRS423_HostReset(t_M6502CPU *cpu);   // /RES: the ACIA is reset; the connection is kept.
uint8_t BBCRS423_Enabled(void);
void    BBCRS423_DbgStatus(void);
void    BBCRS423_DbgTrace(int on);           // ACIA/ULA access trace with the 6502 PC, printed by the poll.

#endif // BBCRS423_H
