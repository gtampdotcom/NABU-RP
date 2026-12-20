/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Centronics.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Centronics parallel printer port.
//                  See Centronics.h for a description.
// Credits:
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
#include "drivers/Centronics.h"

static void centLatch(t_Centronics *c)
{
    if (byteRingPush(&c->out, c->data))
    {
        c->bytesSent++;
        c->ackPending = true;
        if (c->intLine && c->intOnAck)
            *c->intLine = true;
    }
    // If the queue is full the byte is not taken; BUSY stays asserted and the guest should retry,
    // which is exactly how a real printer holds the host off.
}

void Centronics_init(t_Centronics *c, uint8_t strobeMode, volatile bool *intLine)
{
    memset(c, 0, sizeof(t_Centronics));
    c->strobeMode = strobeMode;
    c->intLine    = intLine;
    Centronics_reset(c);
}

void Centronics_reset(t_Centronics *c)
{
    c->data        = 0;
    c->control     = 0;
    c->strobeLevel = false;
    c->ackPending  = false;
    byteRingReset(&c->out);
    if (c->intLine)
        *c->intLine = false;
}

uint8_t __not_in_flash_func(Centronics_read)(t_Centronics *c, uint8_t offset)
{
    uint8_t st;

    if ((offset & 1) == 0)
        return (c->data);                      // Reading back the data latch.

    // Status.  BUSY reflects whether another byte can be taken; SELECT and ERROR report a healthy
    // printer, since the far end is a USB channel rather than a mechanism which can jam.
    st = CENT_ST_SELECT | CENT_ST_ERROR;
    if (!byteRingHasSpace(&c->out))
        st |= CENT_ST_BUSY;
    if (c->ackPending)
    {
        st |= CENT_ST_ACK;
        c->ackPending = false;                 // One shot - cleared once seen.
        if (c->intLine && c->intOnAck)
            *c->intLine = false;
    }
    return (st);
}

void __not_in_flash_func(Centronics_write)(t_Centronics *c, uint8_t offset, uint8_t data)
{
    if ((offset & 1) == 0)
    {
        c->data = data;
        if (c->strobeMode == CENT_STROBE_AUTO)
            centLatch(c);
        return;
    }

    // Control register.  The strobe is edge sensitive; a design which pulses it low then high, or
    // high then low, hands the byte over on the transition into the active state.
    {
        bool strobeNow = (data & CENT_CT_STROBE) != 0;

        if (c->strobeMode == CENT_STROBE_CONTROL && strobeNow != c->strobeLevel)
        {
            if (strobeNow)
                centLatch(c);
        }
        c->strobeLevel = strobeNow;
        c->control     = data;

        if (data & CENT_CT_INIT)
            byteRingReset(&c->out);            // INIT flushes anything queued.
    }
}

bool __not_in_flash_func(Centronics_pop)(t_Centronics *c, uint8_t *byte)
{
    return (byteRingPop(&c->out, byte));
}

bool Centronics_hasData(t_Centronics *c)
{
    return (!byteRingEmpty(&c->out));
}
