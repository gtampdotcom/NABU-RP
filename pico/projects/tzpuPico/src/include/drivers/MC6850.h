/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MC6850.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Motorola MC6850 / 68B50 ACIA emulation.
//                  Two addresses: control (write) / status (read) and transmit / receive data. The
//                  simplest and one of the most widely used serial parts in Z80 designs.
//
//                  Free of any CPU or USB dependency - characters move through two byte rings and the
//                  interrupt line is an abstract level, so the model can be reused and tested alone.
// Credits:         Motorola MC6850 ACIA data sheet.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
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

#ifndef MC6850_H
#define MC6850_H

#include <stdint.h>
#include <stdbool.h>
#include "drivers/ByteRing.h"

// Status register bits.
#define ACIA_SR_RDRF        0x01   // Receive data register full.
#define ACIA_SR_TDRE        0x02   // Transmit data register empty.
#define ACIA_SR_DCD         0x04   // Data carrier detect (active high in the register).
#define ACIA_SR_CTS         0x08   // Clear to send.
#define ACIA_SR_FE          0x10   // Framing error.
#define ACIA_SR_OVRN        0x20   // Receiver overrun.
#define ACIA_SR_PE          0x40   // Parity error.
#define ACIA_SR_IRQ         0x80   // Interrupt request.

// Control register fields.
#define ACIA_CR_CLKDIV      0x03   // Counter divide select; 11 = master reset.
#define ACIA_CR_WORDSEL     0x1C   // Word select (bits/parity/stop).
#define ACIA_CR_TXCTL       0x60   // Transmit control, including RTS and break.
#define ACIA_CR_RXINT       0x80   // Receive interrupt enable.

typedef struct
{
    uint8_t        control;        // Last control word written.
    uint8_t        status;         // Status register.
    uint8_t        rxData;         // Receive data register.
    bool           rxFull;
    bool           overrun;

    bool           dcd;            // Modem inputs, driven from the interlink.
    bool           cts;

    t_byteRing     txRing;         // Z80 -> host.
    t_byteRing     rxRing;         // Host -> Z80.

    volatile bool *intLine;        // Abstract /IRQ output (may be NULL).
} t_MC6850;

void    MC6850_init(t_MC6850 *acia, volatile bool *intLine);
void    MC6850_reset(t_MC6850 *acia);

// offset 0 = control (write) / status (read), offset 1 = data.
uint8_t MC6850_read(t_MC6850 *acia, uint8_t offset);
void    MC6850_write(t_MC6850 *acia, uint8_t offset, uint8_t data);

// Host side, called from the USB service.
bool    MC6850_rxPush(t_MC6850 *acia, uint8_t byte);
bool    MC6850_txPop(t_MC6850 *acia, uint8_t *byte);
bool    MC6850_rxHasSpace(t_MC6850 *acia);
void    MC6850_setModem(t_MC6850 *acia, bool dcd, bool cts);
void    MC6850_update(t_MC6850 *acia);

#endif  // MC6850_H
