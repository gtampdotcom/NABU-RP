/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCPrinter.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual parallel printer on the BBC's User VIA port A: the MOS
//                  printer driver (*FX 5,1) writes each byte to ORA with a CA2 strobe and sends the
//                  next from the CA1 (ACK) interrupt. The card captures the bytes, acknowledges them,
//                  spools each print job to a file on the SD card and can forward it to a network
//                  printer's raw port. The BBC-B persona's BBC-PRN interface; shares the User VIA
//                  window with the virtual MMFS card (port B / shift register) when both are on.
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
#ifndef BBCPRINTER_H
#define BBCPRINTER_H

// Configuration (from the persona's "if" entry) - before BBCPrinter_Init. dir = spool folder on the SD
// card (default prn/BBC, must exist), idleS = seconds without a byte that end a job (default 3),
// splitFf = a form feed also ends the job, forward = "" or "raw://a.b.c.d:port" (a network printer's
// raw / JetDirect port, 9100 usually): each finished job is streamed there as well.
void    BBCPrinter_SetConfig(uint8_t enable, const char *dir, uint16_t idleS, uint8_t splitFf, const char *forward);
void    BBCPrinter_Init(t_M6502CPU *cpu);        // the User VIA overlay (after the MMFS card's, which it chains to).
void    BBCPrinter_Remap(t_M6502CPU *cpu);       // reinstall the FUNC entries (the host window was rebuilt).
void    BBCPrinter_FastTick(t_M6502CPU *cpu);    // sub-ms service: the ACK after a byte (RAM-resident).
void    BBCPrinter_Poll(t_M6502CPU *cpu);        // reporting (Core 1, every ~250 ms).
void    BBCPrinter_Core0Service(void);           // Core 0 main loop: the spooler and the network forward.
void    BBCPrinter_HostReset(t_M6502CPU *cpu);   // /RES: VIA flags cleared; an open job is kept.
uint8_t BBCPrinter_Enabled(void);
void    BBCPrinter_SetReal(t_M6502CPU *cpu, uint8_t real);   // 1 = the port is the host's own (a real printer), 0 = virtual.
uint8_t BBCPrinter_Real(void);
void    BBCPrinter_Flush(void);                   // end the open job now (web GUI / debug shell).
uint32_t BBCPrinter_Jobs(void);                   // jobs spooled since boot (INF).
void    BBCPrinter_DbgStatus(void);

#endif // BBCPRINTER_H
