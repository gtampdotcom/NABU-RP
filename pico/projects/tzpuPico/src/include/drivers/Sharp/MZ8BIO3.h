/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ8BIO3.h
// Created:         Jul 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-8BIO3 dual RS-232C serial interface card.
//                  The MZ-8BIO3 (and the register-compatible MZ-1E24) is a dual-channel RS-232C card
//                  built around a Zilog Z80 SIO/0 at Z80 I/O ports B0-B3H. This driver emulates the
//                  SIO in software (see Z80SIO.c) and bridges its two channels to two USB CDC serial
//                  ports (channel A -> CDC 2, channel B -> CDC 3), so a host terminal/program can talk
//                  to the Sharp over USB as if a real RS-232C card were fitted.
//
//                  The shared SIOCard_* implementation here is reused by the MZ-1E24 driver
//                  (MZ1E24.c); only the Init entry point differs (BI vs ST connector mode, which is
//                  cosmetic over USB). Only one such card may be active at a time (both decode B0-B3H).
//
// Credits:         MZ-8BIO3/MZ-1E24 service manuals; Z80SIO.c register model.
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

#ifndef MZ8BIO3_H
#define MZ8BIO3_H

#include "Z80CPU.h"

// Connector mode (cosmetic over USB — the register model is identical for both).
#define SIOCARD_MODE_BI      0     // MZ-8BIO3 / MZ-1E24 "BI" mode.
#define SIOCARD_MODE_ST      1     // MZ-1E24 "ST" (Sharp standard RS-232C) mode.

#define SIOCARD_DEFAULT_PORT 0xB0  // Default Z80 I/O base port (B0=data A, B1=ctrl A, B2=data B, B3=ctrl B).

// Shared implementation (used by both the MZ-8BIO3 and MZ-1E24 entry points).
uint8_t SIOCard_Init(t_Z80CPU *cpu, t_drvIFConfig *config, uint8_t mode);
uint8_t SIOCard_Reset(t_Z80CPU *cpu);
uint8_t SIOCard_PollCB(t_Z80CPU *cpu);
uint8_t SIOCard_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t SIOCard_IO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
void    SIOCard_usbPump(int cdcItf);

// MZ-8BIO3 entry points (BI mode).
uint8_t MZ8BIO3_Init(t_Z80CPU *cpu, t_drvIFConfig *config);

#endif  // MZ8BIO3_H
