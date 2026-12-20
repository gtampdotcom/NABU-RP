/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            I8251.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Intel 8251 / 8251A USART emulation.
//                  See I8251.h for a description and the source reference.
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

#include <string.h>
#include "pico/stdlib.h"
#include "drivers/I8251.h"

// Mode instruction: the low two bits are the baud rate factor.  00 selects synchronous operation, in
// which case one or two sync characters follow (bit 7 selects single sync character).
#define MODE_IS_SYNC(m)     (((m) & 0x03) == 0)
#define MODE_SINGLE_SYNC(m) (((m) & 0x80) != 0)

void I8251_init(t_I8251 *u, volatile bool *intLine)
{
    memset(u, 0, sizeof(t_I8251));
    u->intLine = intLine;
    u->dsr     = true;             // Idle asserted so an unwired design still works.
    u->cts     = true;
    I8251_reset(u);
}

void I8251_reset(t_I8251 *u)
{
    u->mode    = 0;
    u->command = 0;
    u->expect  = I8251_EXPECT_MODE;
    u->rxFull  = false;
    u->overrun = false;
    u->rxData  = 0;
    byteRingReset(&u->txRing);
    byteRingReset(&u->rxRing);
    I8251_update(u);
}

void __not_in_flash_func(I8251_update)(t_I8251 *u)
{
    uint8_t st = 0;
    bool    rxRdy, txRdy;

    rxRdy = (u->command & I8251_CMD_RXEN) &&
            (u->rxFull || !byteRingEmpty(&u->rxRing));
    txRdy = (u->command & I8251_CMD_TXEN) && byteRingHasSpace(&u->txRing);

    if (rxRdy)                        st |= I8251_ST_RXRDY;
    if (txRdy)                        st |= I8251_ST_TXRDY;
    if (byteRingEmpty(&u->txRing))    st |= I8251_ST_TXEMPTY;
    if (u->overrun)                   st |= I8251_ST_OE;
    if (u->dsr)                       st |= I8251_ST_DSR;

    u->status = st;

    // The 8251 brings RxRDY and TxRDY out as separate pins; the device wrapper ORs them onto one
    // interrupt line, which is how most designs wire it.
    if (u->intLine)
        *u->intLine = (rxRdy || txRdy);
}

uint8_t __not_in_flash_func(I8251_read)(t_I8251 *u, uint8_t offset)
{
    if (offset & 1)
    {
        I8251_update(u);
        return (u->status);
    }

    if (!u->rxFull)
    {
        uint8_t b;
        if (byteRingPop(&u->rxRing, &b))
            u->rxData = b;
    }
    u->rxFull = false;
    I8251_update(u);
    return (u->rxData);
}

void __not_in_flash_func(I8251_write)(t_I8251 *u, uint8_t offset, uint8_t data)
{
    if ((offset & 1) == 0)
    {
        // Data register.  Characters are only sent when the transmitter is enabled.
        if (u->command & I8251_CMD_TXEN)
            byteRingPush(&u->txRing, data);
        I8251_update(u);
        return;
    }

    // Control port - what the byte means depends on where the mode/command sequence has got to.
    switch (u->expect)
    {
    case I8251_EXPECT_MODE:
        u->mode = data;
        if (MODE_IS_SYNC(data))
            u->expect = MODE_SINGLE_SYNC(data) ? I8251_EXPECT_SYNC1 : I8251_EXPECT_SYNC1;
        else
            u->expect = I8251_EXPECT_COMMAND;
        break;

    case I8251_EXPECT_SYNC1:
        u->sync1  = data;
        u->expect = MODE_SINGLE_SYNC(u->mode) ? I8251_EXPECT_COMMAND : I8251_EXPECT_SYNC2;
        break;

    case I8251_EXPECT_SYNC2:
        u->sync2  = data;
        u->expect = I8251_EXPECT_COMMAND;
        break;

    default:
        u->command = data;

        if (data & I8251_CMD_ER)
            u->overrun = false;                    // Error reset.

        if (data & I8251_CMD_IR)
        {
            // Internal reset: the next control write is a mode instruction again.
            u->command = 0;
            u->expect  = I8251_EXPECT_MODE;
            byteRingReset(&u->txRing);
            u->rxFull  = false;
        }
        break;
    }
    I8251_update(u);
}

// ---------------------------------------------------------------------------------------------------
// Host side.
// ---------------------------------------------------------------------------------------------------
bool __not_in_flash_func(I8251_rxPush)(t_I8251 *u, uint8_t byte)
{
    bool ok = byteRingPush(&u->rxRing, byte);
    if (!ok)
        u->overrun = true;
    I8251_update(u);
    return (ok);
}

bool __not_in_flash_func(I8251_txPop)(t_I8251 *u, uint8_t *byte)
{
    bool ok = byteRingPop(&u->txRing, byte);
    if (ok)
        I8251_update(u);
    return (ok);
}

bool I8251_rxHasSpace(t_I8251 *u)
{
    return (byteRingHasSpace(&u->rxRing));
}

void I8251_setModem(t_I8251 *u, bool dsr, bool cts)
{
    u->dsr = dsr;
    u->cts = cts;
    I8251_update(u);
}
