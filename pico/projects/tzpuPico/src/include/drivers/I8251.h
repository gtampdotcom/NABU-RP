/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            I8251.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Intel 8251 / 8251A USART emulation.
//                  Two addresses: data, and control/status. The 8251 has no register pointer - after a
//                  reset the first control write is the MODE instruction and every later one is a
//                  COMMAND instruction, until a command with the internal reset bit set returns it to
//                  expecting a mode. In synchronous mode one or two sync characters follow the mode.
//
//                  Free of any CPU or USB dependency; characters move through two byte rings.
// Credits:         Intel 8251A USART data sheet.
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

#ifndef I8251_H
#define I8251_H

#include <stdint.h>
#include <stdbool.h>
#include "drivers/ByteRing.h"

// Status register bits.
#define I8251_ST_TXRDY      0x01   // Transmitter ready for another character.
#define I8251_ST_RXRDY      0x02   // Character available.
#define I8251_ST_TXEMPTY    0x04   // Transmitter completely drained.
#define I8251_ST_PE         0x08   // Parity error.
#define I8251_ST_OE         0x10   // Overrun error.
#define I8251_ST_FE         0x20   // Framing error.
#define I8251_ST_SYNDET     0x40   // Sync detect / break detect.
#define I8251_ST_DSR        0x80   // Data set ready input.

// Command instruction bits.
#define I8251_CMD_TXEN      0x01   // Transmit enable.
#define I8251_CMD_DTR       0x02
#define I8251_CMD_RXEN      0x04   // Receive enable.
#define I8251_CMD_SBRK      0x08   // Send break.
#define I8251_CMD_ER        0x10   // Error reset.
#define I8251_CMD_RTS       0x20
#define I8251_CMD_IR        0x40   // Internal reset - the next control write is a mode instruction.
#define I8251_CMD_EH        0x80   // Enter hunt mode (synchronous only).

// What the next write to the control port means.
enum { I8251_EXPECT_MODE = 0, I8251_EXPECT_SYNC1, I8251_EXPECT_SYNC2, I8251_EXPECT_COMMAND };

typedef struct
{
    uint8_t        mode;           // Mode instruction.
    uint8_t        command;        // Last command instruction.
    uint8_t        status;
    uint8_t        sync1, sync2;   // Synchronous mode sync characters.
    uint8_t        expect;         // I8251_EXPECT_*.

    uint8_t        rxData;
    bool           rxFull;
    bool           overrun;

    bool           dsr;            // Modem inputs, driven from the interlink.
    bool           cts;

    t_byteRing     txRing;         // Z80 -> host.
    t_byteRing     rxRing;         // Host -> Z80.

    volatile bool *intLine;        // Abstract RxRDY/TxRDY interrupt output (may be NULL).
} t_I8251;

void    I8251_init(t_I8251 *u, volatile bool *intLine);
void    I8251_reset(t_I8251 *u);

// offset 0 = data, offset 1 = control (write) / status (read).
uint8_t I8251_read(t_I8251 *u, uint8_t offset);
void    I8251_write(t_I8251 *u, uint8_t offset, uint8_t data);

bool    I8251_rxPush(t_I8251 *u, uint8_t byte);
bool    I8251_txPop(t_I8251 *u, uint8_t *byte);
bool    I8251_rxHasSpace(t_I8251 *u);
void    I8251_setModem(t_I8251 *u, bool dsr, bool cts);
void    I8251_update(t_I8251 *u);

#endif  // I8251_H
