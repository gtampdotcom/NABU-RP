// -----------------------------------------------------------------------
// Name:            PIT8253.c
// Created:         April 2026
// Author(s):       Philip Smart
// Description:     Comprehensive Intel 8253 Programmable Interval Timer emulation.
//
//                  Supports all 6 counter modes:
//                    Mode 0: Interrupt on Terminal Count
//                    Mode 1: Hardware Retriggerable One-Shot
//                    Mode 2: Rate Generator
//                    Mode 3: Square Wave Generator
//                    Mode 4: Software Triggered Strobe
//                    Mode 5: Hardware Triggered Strobe
//
//                  Supports BCD/binary counting, counter latch, LSB/MSB/LSB-then-MSB
//                  read/load modes, and proper output pin state tracking.
//
//                  This module is standalone — each driver allocates its own t_PIT8253
//                  context so multiple instances (e.g. MZ-700 and MZ-80A) can coexist.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         April 2026 - Extracted from MZ700.c / MZ80A.c into
//                  standalone reusable module.
// -----------------------------------------------------------------------
// This source file is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
// -----------------------------------------------------------------------

#include <string.h>
#include "pico/stdlib.h"
#include "drivers/PIT8253.h"

// -----------------------------------------------------------------------
// Internal helpers
// -----------------------------------------------------------------------

// Decrement a 16-bit value by 1 in BCD mode (4-digit BCD: 0000-9999).
static uint16_t __not_in_flash_func(pitBcdDecrement)(uint16_t val)
{
    uint16_t d0 = (val) & 0xF;
    uint16_t d1 = (val >> 4) & 0xF;
    uint16_t d2 = (val >> 8) & 0xF;
    uint16_t d3 = (val >> 12) & 0xF;
    uint16_t bin = d0 + d1 * 10 + d2 * 100 + d3 * 1000;
    if (bin == 0)
        bin = 10000;  // Wrap: 0 → 10000 (BCD 0000 → 9999 after decrement).
    bin--;
    d0 = bin % 10;
    d1 = (bin / 10) % 10;
    d2 = (bin / 100) % 10;
    d3 = (bin / 1000) % 10;
    return (uint16_t)(d0 | (d1 << 4) | (d2 << 8) | (d3 << 12));
}

// Get the effective count value for terminal count detection.
// A programmed count of 0 means 0x10000 (65536) in binary or 10000 in BCD.
static uint32_t __not_in_flash_func(pitEffectiveCount)(t_PIT8253Counter *ctr)
{
    if (ctr->reload == 0)
        return ctr->bcd ? 10000 : 0x10000;
    return ctr->reload;
}

// Update a single counter based on elapsed wall-clock time.
static void __not_in_flash_func(pitUpdateCounter)(t_PIT8253 *pit, int ch)
{
    t_PIT8253Counter *ctr = &pit->counter[ch];

    if (!ctr->counting)
        return;

    // Gate must be high for counting in modes 0, 2, 3, 4 (modes 1, 5 are edge-triggered,
    // but gate is assumed high, so they also count).
    if (!ctr->gate && (ctr->mode == 0 || ctr->mode == 2 || ctr->mode == 3 || ctr->mode == 4))
        return;

    absolute_time_t now = get_absolute_time();
    int64_t elapsedUs = absolute_time_diff_us(ctr->lastUpdate, now);
    if (elapsedUs <= 0)
        return;

    // Calculate clock ticks elapsed.
    uint32_t ticks = (uint32_t)((elapsedUs * (int64_t)pit->clockHz) / 1000000);
    if (ticks == 0)
        return;

    ctr->lastUpdate = now;

    if (ctr->bcd)
    {
        // BCD counting — decrement one tick at a time (slow but correct for BCD).
        // Limit to prevent excessive CPU usage if many ticks elapsed.
        if (ticks > 20000)
            ticks = 20000;
        for (uint32_t t = 0; t < ticks; t++)
        {
            ctr->count = pitBcdDecrement(ctr->count);
            if (ctr->count == 0)
            {
                switch (ctr->mode)
                {
                case 0:  // Interrupt on TC — output goes HIGH, counter keeps counting (wraps).
                    ctr->output = true;
                    break;
                case 1:  // One-shot — output goes HIGH at TC.
                    ctr->output = true;
                    ctr->counting = false;
                    return;
                case 2:  // Rate generator — reload, output pulse LOW for 1 tick then HIGH.
                    ctr->count = ctr->reload ? ctr->reload : 0x9999;
                    ctr->output = true;
                    break;
                case 3:  // Square wave — toggle output at half count.
                    ctr->count = ctr->reload ? ctr->reload : 0x9999;
                    ctr->output = !ctr->output;
                    break;
                case 4:  // SW strobe — output LOW for 1 tick at TC, then HIGH.
                    ctr->output = false;
                    ctr->counting = false;
                    return;
                case 5:  // HW strobe — same as mode 4 but hardware triggered.
                    ctr->output = false;
                    ctr->counting = false;
                    return;
                }
            }
        }
        return;
    }

    // Binary counting.
    uint32_t c = ctr->count;

    switch (ctr->mode)
    {
    case 0:  // Interrupt on Terminal Count.
        // Counter counts down from loaded value. Output goes HIGH when count reaches 0.
        // Counter continues to count (wraps through 0xFFFF).
        if (ticks >= c)
        {
            ctr->output = true;
            uint32_t rem = ticks - c;
            ctr->count = (uint16_t)(0x10000 - (rem % 0x10000));
            if (ctr->count == 0x10000)
                ctr->count = 0;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
        }
        break;

    case 1:  // Hardware Retriggerable One-Shot.
        // Output goes LOW on gate trigger, HIGH at terminal count.
        if (ticks >= c)
        {
            ctr->output = true;
            ctr->count = 0;
            ctr->counting = false;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
        }
        break;

    case 2:  // Rate Generator.
        // Counts down from N to 1. Output is HIGH for N-1, goes LOW for 1 tick, then reloads.
        {
            uint32_t rl = pitEffectiveCount(ctr);
            if (ticks >= c)
            {
                uint32_t rem = ticks - c;
                ctr->count = (uint16_t)(rl - (rem % rl));
                if (ctr->count == 0)
                    ctr->count = (uint16_t)rl;
                ctr->output = true;  // Output is HIGH except for 1 tick at TC.
            }
            else
            {
                ctr->count = (uint16_t)(c - ticks);
                ctr->output = (ctr->count != 1);  // Output LOW for 1 clock before reload.
            }
        }
        break;

    case 3:  // Square Wave Generator.
        // Output toggles at half the count value. Effective period = reload value.
        {
            uint32_t rl = pitEffectiveCount(ctr);
            uint32_t halfPeriod = rl / 2;
            if (halfPeriod == 0)
                halfPeriod = 1;

            uint32_t totalTicks;
            if (ticks >= c)
                totalTicks = ticks - c;
            else
            {
                ctr->count = (uint16_t)(c - ticks);
                break;
            }
            // Number of half-period toggles.
            uint32_t toggles = 1 + (totalTicks / halfPeriod);
            if (toggles & 1)
                ctr->output = !ctr->output;
            uint32_t rem = totalTicks % halfPeriod;
            ctr->count = (uint16_t)(halfPeriod - rem);
            if (ctr->count == 0)
                ctr->count = (uint16_t)halfPeriod;
        }
        break;

    case 4:  // Software Triggered Strobe.
        // Counts down from loaded value. Output goes LOW for 1 tick at TC, then HIGH.
        if (ticks >= c)
        {
            ctr->output = true;
            ctr->count = 0;
            ctr->counting = false;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
            ctr->output = true;
        }
        break;

    case 5:  // Hardware Triggered Strobe.
        // Same as mode 4 but requires gate rising edge to start.
        if (ticks >= c)
        {
            ctr->output = true;
            ctr->count = 0;
            ctr->counting = false;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
            ctr->output = true;
        }
        break;
    }
}

// -----------------------------------------------------------------------
// Public API
// -----------------------------------------------------------------------

void PIT8253_init(t_PIT8253 *pit, uint32_t clockHz)
{
    memset(pit, 0, sizeof(t_PIT8253));
    pit->clockHz = clockHz;
    pit->initialized = false;
}

void PIT8253_reset(t_PIT8253 *pit)
{
    pit->initialized = false;
}

uint8_t __not_in_flash_func(PIT8253_IO)(t_PIT8253 *pit, bool read, uint8_t port, uint8_t data)
{
    if (!pit->initialized)
    {
        for (int i = 0; i < PIT8253_NUM_COUNTERS; i++)
        {
            memset(&pit->counter[i], 0, sizeof(t_PIT8253Counter));
            pit->counter[i].gate = true;
            pit->counter[i].output = true;  // Output starts HIGH for most modes.
            pit->counter[i].readLsbNext = true;
            pit->counter[i].writeLsbNext = true;
            pit->counter[i].rlMode = 3;  // Default LSB then MSB.
            pit->counter[i].lastUpdate = get_absolute_time();
        }
        pit->initialized = true;
    }

    // Control register (port 3, write only — reads return 0xFF).
    if (port == 3)
    {
        if (!read)
        {
            uint8_t ch = (data >> 6) & 0x03;
            uint8_t rl = (data >> 4) & 0x03;

            if (ch == 3)
            {
                // Read-back command (8254 only, not 8253). Ignore silently.
                return 0xFF;
            }

            if (rl == 0)
            {
                // Counter Latch Command — snapshot current counter value.
                if (!pit->counter[ch].latched)
                {
                    pitUpdateCounter(pit, ch);
                    pit->counter[ch].latchVal = pit->counter[ch].count;
                    pit->counter[ch].latched = true;
                    pit->counter[ch].readLsbNext = true;
                }
            }
            else
            {
                // Control Word — configure counter mode.
                pit->counter[ch].rlMode = rl;
                pit->counter[ch].mode = (data >> 1) & 0x07;
                pit->counter[ch].bcd = (data & 0x01) != 0;
                pit->counter[ch].readLsbNext = true;
                pit->counter[ch].writeLsbNext = true;
                pit->counter[ch].latched = false;
                pit->counter[ch].nullCount = true;
                pit->counter[ch].counting = false;

                // Set initial output state per mode.
                switch (pit->counter[ch].mode)
                {
                case 0:
                    pit->counter[ch].output = false;  // Mode 0: output starts LOW.
                    break;
                default:
                    pit->counter[ch].output = true;   // Modes 1-5: output starts HIGH.
                    break;
                }
            }
        }
        return 0xFF;
    }

    // Counter data ports (0-2).
    if (port >= PIT8253_NUM_COUNTERS)
        return 0xFF;

    t_PIT8253Counter *ctr = &pit->counter[port];

    if (read)
    {
        // Read counter value. If latched, return latched value; otherwise return live count.
        uint16_t val;
        if (ctr->latched)
            val = ctr->latchVal;
        else
        {
            pitUpdateCounter(pit, port);
            val = ctr->count;
        }

        uint8_t result;
        switch (ctr->rlMode)
        {
        case 1:  // LSB only.
            result = (uint8_t)(val & 0xFF);
            ctr->latched = false;
            break;
        case 2:  // MSB only.
            result = (uint8_t)((val >> 8) & 0xFF);
            ctr->latched = false;
            break;
        case 3:  // LSB then MSB.
            if (ctr->readLsbNext)
            {
                ctr->readLsbNext = false;
                result = (uint8_t)(val & 0xFF);
            }
            else
            {
                ctr->readLsbNext = true;
                result = (uint8_t)((val >> 8) & 0xFF);
                ctr->latched = false;  // Both bytes read — release latch.
            }
            break;
        default:
            result = (uint8_t)(val & 0xFF);
            ctr->latched = false;
            break;
        }
        return result;
    }
    else
    {
        // Write counter reload value.
        switch (ctr->rlMode)
        {
        case 1:  // LSB only.
            ctr->reload = (ctr->reload & 0xFF00) | data;
            ctr->count = ctr->reload;
            ctr->counting = true;
            ctr->nullCount = false;
            ctr->lastUpdate = get_absolute_time();
            break;
        case 2:  // MSB only.
            ctr->reload = (ctr->reload & 0x00FF) | ((uint16_t)data << 8);
            ctr->count = ctr->reload;
            ctr->counting = true;
            ctr->nullCount = false;
            ctr->lastUpdate = get_absolute_time();
            break;
        case 3:  // LSB then MSB.
            if (ctr->writeLsbNext)
            {
                ctr->reload = (ctr->reload & 0xFF00) | data;
                ctr->writeLsbNext = false;
            }
            else
            {
                ctr->reload = (ctr->reload & 0x00FF) | ((uint16_t)data << 8);
                ctr->count = ctr->reload;
                ctr->counting = true;
                ctr->nullCount = false;
                ctr->lastUpdate = get_absolute_time();
                ctr->writeLsbNext = true;
            }
            break;
        }
        return 0;
    }
}

// ---------------------------------------------------------------------------------------------------
// Output pin, gate and tick support.
//
// The counters are evaluated lazily - pitUpdateCounter() brings one up to date whenever the CPU
// touches it.  That is enough for software which polls the chip, but an OUT pin wired to something
// else needs transitions to be emitted as they happen, which is what PIT8253_tick() is for.
// ---------------------------------------------------------------------------------------------------

void PIT8253_setOutputCallback(t_PIT8253 *pit, t_PITOutputCallback cb, void *ctx)
{
    pit->outputCallback = cb;
    pit->callbackCtx    = ctx;
}

// GATE semantics differ per mode (Intel 8253 data sheet, table of gate functions):
//   mode 0  - low suspends counting, high resumes.
//   mode 1  - rising edge triggers; the level has no other effect.
//   mode 2  - low forces OUT high and reloads on the next rising edge; high enables counting.
//   mode 3  - as mode 2.
//   mode 4  - low suspends counting, high resumes.
//   mode 5  - rising edge triggers.
void PIT8253_setGate(t_PIT8253 *pit, int counter, bool level)
{
    t_PIT8253Counter *ctr;
    bool              rising;

    if (counter < 0 || counter >= PIT8253_NUM_COUNTERS)
        return;

    ctr    = &pit->counter[counter];
    rising = (!ctr->gate && level);

    // Bring the counter up to date under the OLD gate level before changing it.
    pitUpdateCounter(pit, counter);

    ctr->gate = level;

    switch (ctr->mode)
    {
    case 1:
    case 5:
        if (rising)
        {
            ctr->count    = ctr->reload;
            ctr->counting = true;
            ctr->output   = (ctr->mode == 1) ? false : true;
            ctr->lastUpdate = get_absolute_time();
        }
        break;

    case 2:
    case 3:
        if (!level)
        {
            ctr->output   = true;             // Gate low forces OUT high.
            ctr->counting = false;
        }
        else if (rising)
        {
            ctr->count      = ctr->reload;    // Reload on the rising edge.
            ctr->counting   = true;
            ctr->lastUpdate = get_absolute_time();
        }
        break;

    default:                                  // Modes 0 and 4 - the level simply gates counting.
        if (level)
            ctr->lastUpdate = get_absolute_time();
        break;
    }
}

// Advance every counter to the present and report any OUT change.
void __not_in_flash_func(PIT8253_tick)(t_PIT8253 *pit)
{
    for (int ch = 0; ch < PIT8253_NUM_COUNTERS; ch++)
    {
        bool before = pit->counter[ch].output;

        pitUpdateCounter(pit, ch);

        if (pit->counter[ch].output != before && pit->outputCallback != NULL)
            pit->outputCallback(ch, pit->counter[ch].output, pit->callbackCtx);
    }
}

// Time until the soonest terminal count across all running counters.
uint32_t __not_in_flash_func(PIT8253_usToNextEvent)(t_PIT8253 *pit)
{
    uint32_t soonest = 0;

    if (pit->clockHz == 0)
        return (0);

    for (int ch = 0; ch < PIT8253_NUM_COUNTERS; ch++)
    {
        t_PIT8253Counter *ctr = &pit->counter[ch];
        uint32_t          ticks;
        uint32_t          us;

        if (!ctr->counting || !ctr->gate)
            continue;

        // Mode 3 toggles at half count, so its next edge is twice as frequent.
        ticks = (ctr->count == 0) ? 65536u : (uint32_t)ctr->count;
        if (ctr->mode == 3)
            ticks = (ticks + 1u) / 2u;

        us = (uint32_t)(((uint64_t)ticks * 1000000ULL) / (uint64_t)pit->clockHz);
        if (us == 0)
            us = 1;

        if (soonest == 0 || us < soonest)
            soonest = us;
    }
    return (soonest);
}
