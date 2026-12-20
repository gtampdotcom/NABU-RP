/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Centronics.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Centronics parallel printer port.
//                  Not a specific chip - almost every Z80 design builds this from a latch and a couple
//                  of status lines, so the model is of the interface rather than of any one part.
//
//                  Bytes handed to the port are queued and drained by the host side, which sends them
//                  to a USB serial channel dedicated to the printer, and optionally to a spool file on
//                  the SD card. BUSY is asserted whenever the queue cannot take another byte, which is
//                  what makes the guest's printer driver wait rather than lose characters.
// Credits:         Centronics/IEEE 1284 compatibility mode signalling.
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

#ifndef CENTRONICS_H
#define CENTRONICS_H

#include <stdint.h>
#include <stdbool.h>
#include "drivers/ByteRing.h"

// Status register bits, in the arrangement most Z80 designs use.
#define CENT_ST_BUSY        0x01   // Printer busy (1 = cannot accept a byte).
#define CENT_ST_ACK         0x02   // Acknowledge pulse (1 = byte taken).
#define CENT_ST_PE          0x04   // Paper end.
#define CENT_ST_SELECT      0x08   // Printer selected/online.
#define CENT_ST_ERROR       0x10   // Printer error (1 = no error).

// Control register bits.
#define CENT_CT_STROBE      0x01   // Data strobe - the transition latches the byte.
#define CENT_CT_AUTOFEED    0x02
#define CENT_CT_INIT        0x04
#define CENT_CT_SELECTIN    0x08

// When a byte is considered handed to the printer.
enum { CENT_STROBE_CONTROL = 0,    // On the strobe bit of the control register.
       CENT_STROBE_AUTO    = 1 };  // On the data register write itself.

typedef struct
{
    uint8_t     data;              // Data latch.
    uint8_t     control;           // Control latch.
    bool        strobeLevel;       // Last strobe level, for edge detection.
    uint8_t     strobeMode;        // CENT_STROBE_*.
    bool        ackPending;        // One-shot ACK, cleared on the next status read.
    uint32_t    bytesSent;         // Diagnostics.

    t_byteRing  out;               // Z80 -> host.

    volatile bool *intLine;        // Optional interrupt on acknowledge.
    bool        intOnAck;
} t_Centronics;

void    Centronics_init(t_Centronics *c, uint8_t strobeMode, volatile bool *intLine);
void    Centronics_reset(t_Centronics *c);

uint8_t Centronics_read(t_Centronics *c, uint8_t offset);
void    Centronics_write(t_Centronics *c, uint8_t offset, uint8_t data);

// Host side, called from the USB service.
bool    Centronics_pop(t_Centronics *c, uint8_t *byte);
bool    Centronics_hasData(t_Centronics *c);

#endif  // CENTRONICS_H
