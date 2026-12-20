// -----------------------------------------------------------------------
// Name:            PIT8253.h
// Created:         April 2026
// Author(s):       Philip Smart
// Description:     Intel 8253 Programmable Interval Timer emulation.
//                  Standalone module usable by any Sharp MZ series driver.
//                  Supports all 6 counter modes, BCD/binary counting,
//                  counter latching, and LSB/MSB/LSB-then-MSB read/load modes.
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

#ifndef PIT8253_H
#define PIT8253_H

#include <stdint.h>
#include <stdbool.h>
#include "pico/time.h"

#define PIT8253_NUM_COUNTERS  3

// Individual counter state.
typedef struct
{
    uint16_t        count;           // Current counter value (CE = Counting Element).
    uint16_t        reload;          // Reload value (CR = Count Register, written by CPU).
    uint16_t        latchVal;        // Latched counter value for reading.
    bool            latched;         // True if counter value has been latched (counter latch cmd).
    uint8_t         mode;            // Counter mode (0-5).
    uint8_t         rlMode;          // Read/Load mode: 1=LSB only, 2=MSB only, 3=LSB then MSB.
    bool            bcd;             // True = BCD counting, false = binary.
    bool            readLsbNext;     // For RL mode 3 reads: true = next read byte is LSB.
    bool            writeLsbNext;    // For RL mode 3 writes: true = next write byte is LSB.
    bool            gate;            // Gate input state (active high for modes 0,2,3,4; edge for 1,5).
    bool            output;          // Output pin state.
    bool            counting;        // Counter has been loaded and is actively counting.
    bool            nullCount;       // True while new count written but not yet loaded into CE.
    bool            reloadPending;   // For modes 2/3: reload pending on next terminal count.
    absolute_time_t lastUpdate;      // Last time counter was updated.
} t_PIT8253Counter;

// Called whenever a counter's OUT pin changes level, so the output can drive a real wire.
typedef void (*t_PITOutputCallback)(int counter, bool level, void *ctx);

// PIT context — one instance per driver.
typedef struct
{
    t_PIT8253Counter counter[PIT8253_NUM_COUNTERS];
    uint32_t         clockHz;        // Clock input frequency (e.g., 895000 for MZ-700/MZ-80A).
    bool             initialized;

    t_PITOutputCallback outputCallback;  // OUT pin change notification (NULL = not wired).
    void               *callbackCtx;
} t_PIT8253;

// Initialise a PIT context.  Call once at driver init time.
// clockHz = input clock frequency in Hz (typically 895000 for Sharp MZ series).
void PIT8253_init(t_PIT8253 *pit, uint32_t clockHz);

// Reset a PIT context.  Forces re-initialisation on next I/O access.
void PIT8253_reset(t_PIT8253 *pit);

// I/O handler.  addr bits 1:0 select the port (0-2 = counter data, 3 = control).
// read = true for IN, false for OUT.  data = byte written (ignored on read).
// Returns the byte read (or 0 for writes).
uint8_t PIT8253_IO(t_PIT8253 *pit, bool read, uint8_t port, uint8_t data);

// Register a callback fired whenever any counter's OUT pin changes level.  Without this the output
// state is still tracked, but nothing outside the chip can see a transition.
void PIT8253_setOutputCallback(t_PIT8253 *pit, t_PITOutputCallback cb, void *ctx);

// Drive a counter's GATE input.  The 8253 treats GATE differently per mode: modes 0, 2, 3 and 4 use
// the level (low suspends counting), while modes 1 and 5 are triggered by the rising edge.
void PIT8253_setGate(t_PIT8253 *pit, int counter, bool level);

// Bring every counter up to date with the passage of real time and emit any OUT changes.  Counting is
// otherwise evaluated lazily on access, which is enough for a CPU polling the chip but not enough for
// an OUT pin wired to something else.
void PIT8253_tick(t_PIT8253 *pit);

// Microseconds until the soonest OUT transition, so a periodic tick can schedule itself instead of
// polling at a fixed rate.  0 = nothing is counting.
uint32_t PIT8253_usToNextEvent(t_PIT8253 *pit);

#endif // PIT8253_H
