/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80CTC.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Zilog Z80 CTC (Z8430) counter/timer emulation.
//                  See Z80CTC.h for a full description and the source references.
// Credits:         Zilog Z80 CTC User Manual UM008101.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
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

#include <string.h>
#include "pico/stdlib.h"
#include "drivers/Z80CTC.h"

// Effective time constant: an all-zero time constant word means 256.
#define TC_VALUE(c)     ((c)->timeConstant == 0 ? 256 : (int)(c)->timeConstant)
#define PRESCALE(c)     (((c)->control & CTC_CW_PRESCALE256) ? 256 : 16)

static void ctcUpdateInt(t_Z80CTC *ctc);

// ---------------------------------------------------------------------------------------------------
// Lifecycle.
// ---------------------------------------------------------------------------------------------------
void Z80CTC_init(t_Z80CTC *ctc, const t_ctcHooks *hooks, void *hookCtx)
{
    memset(ctc, 0, sizeof(t_Z80CTC));
    ctc->hooks   = hooks;
    ctc->hookCtx = hookCtx;
    ctc->intChannel = -1;
    Z80CTC_reset(ctc);
}

// The /RESET input stops all channels counting and resets the interrupt enable bit in EVERY channel
// control register.  The vector register is not cleared by a channel reset, but a hardware reset leaves
// the chip undefined until programmed, so it is cleared here.
void Z80CTC_reset(t_Z80CTC *ctc)
{
    for (int idx = 0; idx < CTC_CHANNELS; idx++)
    {
        t_ctcChannel *c = &ctc->ch[idx];
        c->control        &= ~CTC_CW_INT_ENABLE;
        c->running         = false;
        c->armedForTrigger = false;
        c->waitingTC       = false;
        c->tcLoaded        = false;
        c->prescale        = 0;
        c->intPending      = false;
    }
    ctc->inService  = false;
    ctc->intChannel = -1;
    ctcUpdateInt(ctc);
}

// ---------------------------------------------------------------------------------------------------
// Interrupts.  The vector's D2:D1 are supplied by the CTC itself and identify the requesting channel.
// ---------------------------------------------------------------------------------------------------
static void ctcUpdateInt(t_Z80CTC *ctc)
{
    int8_t  pending = -1;
    uint8_t vector;

    // Channel 0 is the highest priority.
    for (int idx = 0; idx < CTC_CHANNELS; idx++)
    {
        if (ctc->ch[idx].intPending)
        {
            pending = (int8_t)idx;
            break;
        }
    }

    ctc->intChannel = pending;
    vector = (uint8_t)((ctc->vectorBase & 0xF8) | ((pending < 0 ? 0 : pending) << 1));

    if (ctc->hooks && ctc->hooks->intChanged)
        ctc->hooks->intChanged(ctc->hookCtx, (pending >= 0) && !ctc->inService, vector);
}

uint8_t Z80CTC_intAck(t_Z80CTC *ctc)
{
    uint8_t vector = (uint8_t)((ctc->vectorBase & 0xF8) |
                               ((ctc->intChannel < 0 ? 0 : ctc->intChannel) << 1));

    if (ctc->intChannel >= 0)
    {
        ctc->ch[ctc->intChannel].intPending = false;
        ctc->inService = true;
        ctcUpdateInt(ctc);
    }
    return (vector);
}

void Z80CTC_intReti(t_Z80CTC *ctc)
{
    if (ctc->inService)
    {
        ctc->inService = false;
        ctcUpdateInt(ctc);
    }
}

// ---------------------------------------------------------------------------------------------------
// Zero count: pulse ZC/TO (channels 0-2 only - channel 3 has no such pin), reload the down counter from
// the time constant register with no interruption to the count sequence, and interrupt if enabled.
// ---------------------------------------------------------------------------------------------------
static void ctcZeroCount(t_Z80CTC *ctc, uint8_t idx)
{
    t_ctcChannel *c = &ctc->ch[idx];

    c->counter = (uint8_t)(TC_VALUE(c) & 0xff);

    if (idx < 3 && ctc->hooks && ctc->hooks->zcto)
        ctc->hooks->zcto(ctc->hookCtx, idx);

    if (c->control & CTC_CW_INT_ENABLE)
    {
        c->intPending = true;
        ctcUpdateInt(ctc);
    }
}

// Decrement a channel's down counter by one, handling the zero-count reload.
static inline void ctcDecrement(t_Z80CTC *ctc, uint8_t idx)
{
    t_ctcChannel *c = &ctc->ch[idx];

    if (c->counter == 0)
        c->counter = (uint8_t)(TC_VALUE(c) & 0xff);

    c->counter--;
    if (c->counter == 0)
        ctcZeroCount(ctc, idx);
}

// ---------------------------------------------------------------------------------------------------
// Port write.  Either a channel control word, a time constant, or (channel 0 only) the vector.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80CTC_write)(t_Z80CTC *ctc, uint8_t channel, uint8_t data)
{
    t_ctcChannel *c = &ctc->ch[channel & 3];

    // A time constant expected for this channel takes precedence over any decode.
    if (c->waitingTC)
    {
        c->waitingTC    = false;
        c->timeConstant = data;
        c->tcLoaded     = true;

        // If a channel already in operation is reloaded, the current period completes first - so the
        // down counter is left alone and only picks the new constant up at the next zero count.
        if (!c->running)
            c->counter = (uint8_t)(TC_VALUE(c) & 0xff);

        c->prescale = 0;

        if (c->control & CTC_CW_TIMETRIG)
        {
            // Timer starts on the CLK/TRG edge following the time constant load.
            c->armedForTrigger = true;
            c->running         = false;
        }
        else
        {
            // Automatic: counting begins with the machine cycle following the one that loaded the
            // time constant.
            c->running         = true;
            c->armedForTrigger = false;
        }
        return;
    }

    if (data & CTC_CW_CONTROL)
    {
        // ---- Channel control word. --------------------------------------------------------------
        c->control = data;

        if (data & CTC_CW_RESET)
        {
            // Software reset stops the channel.  This is not a stored condition - the control register
            // bits are unchanged, and if D2 is also set the channel resumes when the constant arrives.
            c->running         = false;
            c->armedForTrigger = false;
            c->prescale        = 0;
        }

        if (data & CTC_CW_TC_FOLLOWS)
        {
            c->waitingTC = true;
        }
        else if (!(data & CTC_CW_RESET))
        {
            // An update to a channel already in operation.  A channel will not run without a valid
            // time constant.
            if (c->tcLoaded)
            {
                if (data & CTC_CW_TIMETRIG)
                    c->armedForTrigger = true;
                else if ((data & CTC_CW_COUNTER) == 0)
                    c->running = true;
            }
        }

        if ((data & CTC_CW_COUNTER) && c->tcLoaded && !(data & CTC_CW_RESET))
            c->running = true;                 // Counter mode runs on CLK/TRG edges.

        // Disabling interrupts clears any pending request from this channel.
        if (!(data & CTC_CW_INT_ENABLE) && c->intPending)
        {
            c->intPending = false;
            ctcUpdateInt(ctc);
        }
        return;
    }

    // ---- Interrupt vector (D0 = 0).  Written through channel 0. ---------------------------------
    ctc->vectorBase = (uint8_t)(data & 0xF8);
}

// ---------------------------------------------------------------------------------------------------
// Project the down counter forward by phiCycles WITHOUT touching any state.  The counter is only
// really advanced by the Core 0 tick, which sleeps until the next zero count - so between events the
// stored value is stale, and a Z80 reading the port would see the reload value (0 for a 256 constant)
// on almost every read.  This is deliberately read-only: the port read happens on the Z80 core while
// the tick runs on Core 0, and mutating shared counter state from both would race.
uint8_t __not_in_flash_func(Z80CTC_peek)(t_Z80CTC *ctc, uint8_t channel, uint32_t phiCycles)
{
    t_ctcChannel *c = &ctc->ch[channel & 3];
    uint32_t      p, steps, period;
    int32_t       cur;

    // Counter mode is clocked by CLK/TRG, not by the host clock, so there is nothing to project.
    if (!c->running || (c->control & CTC_CW_COUNTER) || !c->tcLoaded)
        return (c->counter);

    p      = (uint32_t)PRESCALE(c);
    period = (uint32_t)(TC_VALUE(c) & 0xff);
    if (period == 0)
        period = 256;                                   // A time constant of 256 is written as 0.

    steps = (c->prescale + phiCycles) / p;
    cur   = (int32_t)c->counter - (int32_t)(steps % period);
    if (cur < 0)
        cur += (int32_t)period;

    return ((uint8_t)cur);
}

// Port read: the current contents of the down counter.
// ---------------------------------------------------------------------------------------------------
uint8_t __not_in_flash_func(Z80CTC_read)(t_Z80CTC *ctc, uint8_t channel)
{
    return (ctc->ch[channel & 3].counter);
}

// ---------------------------------------------------------------------------------------------------
// CLK/TRG input.  In counter mode the selected edge decrements the counter; in timer mode with D3 set
// it starts the timer.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80CTC_clkTrg)(t_Z80CTC *ctc, uint8_t channel, bool level)
{
    t_ctcChannel *c      = &ctc->ch[channel & 3];
    bool          rising = (!c->trgLevel && level);
    bool          wanted = (c->control & CTC_CW_RISING) ? rising : (c->trgLevel && !level);

    c->trgLevel = level;

    if (!wanted || !c->tcLoaded)
        return;

    if (c->control & CTC_CW_COUNTER)
    {
        if (c->running)
            ctcDecrement(ctc, channel & 3);
    }
    else if (c->armedForTrigger)
    {
        c->armedForTrigger = false;
        c->running         = true;
        c->prescale        = 0;
    }
}

// ---------------------------------------------------------------------------------------------------
// Advance every running timer channel by the given number of system clock periods.
// Counter mode channels are untouched - they only move on CLK/TRG edges.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80CTC_advance)(t_Z80CTC *ctc, uint32_t phiCycles)
{
    for (uint8_t idx = 0; idx < CTC_CHANNELS; idx++)
    {
        t_ctcChannel *c = &ctc->ch[idx];
        uint32_t      remaining;
        uint16_t      p;

        if (!c->running || (c->control & CTC_CW_COUNTER) || !c->tcLoaded)
            continue;

        p         = (uint16_t)PRESCALE(c);
        remaining = phiCycles + c->prescale;

        while (remaining >= p)
        {
            remaining -= p;
            ctcDecrement(ctc, idx);
        }
        c->prescale = (uint16_t)remaining;
    }
}

// ---------------------------------------------------------------------------------------------------
// System clock periods until the soonest zero count, so the Core 0 tick can schedule its next wakeup
// instead of running at a fixed rate.  0 = nothing due.
// ---------------------------------------------------------------------------------------------------
uint32_t __not_in_flash_func(Z80CTC_cyclesToNextEvent)(t_Z80CTC *ctc)
{
    uint32_t soonest = 0;

    for (uint8_t idx = 0; idx < CTC_CHANNELS; idx++)
    {
        t_ctcChannel *c = &ctc->ch[idx];
        uint32_t      p, due;

        if (!c->running || (c->control & CTC_CW_COUNTER) || !c->tcLoaded)
            continue;

        p   = (uint32_t)PRESCALE(c);
        due = ((uint32_t)(c->counter == 0 ? 256 : c->counter) * p) - c->prescale;

        if (soonest == 0 || due < soonest)
            soonest = due;
    }
    return (soonest);
}
