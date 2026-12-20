/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCNet.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual Econet interface for the BBC persona - public API. See BBCNet.c for the design.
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
#ifndef BBCNET_H
#define BBCNET_H

#define BBCNET_MAX_HOSTS 8

// Config capture (JSON parse, before init). station 0 = take the low byte of our IP address once the
// network is up (classic AUN addressing); net 0 = the local network. aunPort = our UDP port (32768).
void BBCNet_SetConfig(uint8_t enable, uint8_t station, uint8_t net, uint16_t aunPort, uint8_t clock);
// The fileserver (default station 254) and any other explicit station -> IP:port mappings. Stations
// without an entry are reached at <our subnet>.<station>:<aunPort> (the AUN convention).
void BBCNet_SetServer(uint8_t station, uint8_t net, uint32_t ip, uint16_t port);
void BBCNet_AddHost(uint8_t station, uint8_t net, uint32_t ip, uint16_t port);

// Lifecycle - called by BBCModelB (the owning persona driver).
void BBCNet_Init(t_M6502CPU *cpu);      // overlay $FEA0-$FEBF (ADLC) and $FE18-$FE1F (station ID).
void BBCNet_Remap(t_M6502CPU *cpu);
void BBCNet_FastTick(t_M6502CPU *cpu);  // Core 1: ADLC byte pacing, 4-way handshake, frame rings (RAM-resident).
void BBCNet_Poll(t_M6502CPU *cpu);      // Core 0 reporting.
void BBCNet_HostReset(t_M6502CPU *cpu); // /RES: the ADLC is on the host's reset line.
void BBCNet_Core0Service(void);         // Core 0 main loop: UDP socket, send/receive of AUN datagrams.
uint8_t BBCNet_Enabled(void);
uint8_t BBCNet_Station(void);           // configured/derived station (0 = not yet known).
void    BBCNet_CmosEconet(uint8_t *cmosEconetBytes);   // Master CMOS bytes 0-4: station, FS station/net, PS station/net.

// dbgsh 'bbc net' forensics.
// Device mode: the same Econet/AUN engine behind a catalogue device (devices.c "MC6854") on any 6502
// board. No register window is overlaid (the device framework decodes the four registers wherever the
// user placed them), the chip's IRQ becomes a netlist pin through irqHook(ctx, asserted), and the BBC
// station links are not installed. Call after BBCNet_SetConfig/SetServer, before BBCNet_Init.
void    BBCNet_DeviceAttach(void (*irqHook)(void *ctx, bool asserted), void *ctx);
uint8_t BBCNet_DeviceAccess(t_M6502CPU *cpu, bool read, uint8_t reg, uint8_t data);   // reg = 0..3.
uint8_t BBCNet_DeviceMode(void);
void BBCNet_DbgStatus(void);
void BBCNet_DbgTrace(int on);
void BBCNet_DbgTraceDump(void);                    // status + the last ~300 ADLC / 48 NET-IO trace entries (the rings always record).
void BBCNet_DbgLink(uint32_t lagMs, uint32_t lossPct);   // debug: socket poll interval override (ms, 0 = normal) + random datagram loss (%).
void BBCNet_DbgStall(uint32_t us, uint32_t every);   // sim only: pause the CPU thread <us> every <every> slice ticks (the board's Core 1 stalls).
void BBCNet_DbgTick(uint32_t minUs);     // 0 = every fast tick; else process at most once per minUs (reproduces the board's ~1ms tick in the sim).

#endif // BBCNET_H
