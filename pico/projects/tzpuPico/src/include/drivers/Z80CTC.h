/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80CTC.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Zilog Z80 CTC (Z8430) counter/timer emulation.
//                  Four independent channels, each with a channel control register, a time constant
//                  register, a prescaler (timer mode) and an 8 bit down counter, plus a chip wide
//                  interrupt vector written through channel 0.
//
//                  The model carries no CPU or config dependency; the ZC/TO outputs and the interrupt
//                  line are driven through callbacks so it can be reused and unit tested standalone.
//
//                  Counting is advanced by an externally supplied elapsed time, so the free running
//                  work can be done on Core 0 (see VIRTUAL_Z80DMA_DESIGN.md section 5.7) while the
//                  register handlers stay on Core 1 where the Z80 needs them.
// Credits:         Zilog Z80 CTC User Manual UM008101, channel control register p24, programming p28.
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

#ifndef Z80CTC_H
#define Z80CTC_H

#include <stdint.h>
#include <stdbool.h>

#define CTC_CHANNELS        4

// Channel control word bits (D0 = 1 identifies a control word).
#define CTC_CW_CONTROL      0x01   // D0: 1 = control word, 0 = interrupt vector.
#define CTC_CW_RESET        0x02   // D1: 1 = software reset.
#define CTC_CW_TC_FOLLOWS   0x04   // D2: 1 = a time constant follows.
#define CTC_CW_TIMETRIG     0x08   // D3: 1 = CLK/TRG pulse starts the timer, 0 = automatic.
#define CTC_CW_RISING       0x10   // D4: 1 = rising edge, 0 = falling edge.
#define CTC_CW_PRESCALE256  0x20   // D5: 1 = 256, 0 = 16 (timer mode only).
#define CTC_CW_COUNTER      0x40   // D6: 1 = counter mode, 0 = timer mode.
#define CTC_CW_INT_ENABLE   0x80   // D7: 1 = interrupt on zero count.

typedef struct
{
    uint8_t  control;              // Channel control register.
    uint8_t  timeConstant;         // Time constant register (0 means 256).
    uint8_t  counter;              // Down counter, readable by the CPU.
    uint16_t prescale;             // Prescaler accumulator (timer mode).
    bool     tcLoaded;             // A valid time constant has been programmed.
    bool     waitingTC;            // Next write to this channel is the time constant.
    bool     running;              // Counting.
    bool     armedForTrigger;      // D3 set: waiting for a CLK/TRG edge to start.
    bool     trgLevel;             // Last seen CLK/TRG level, for edge detection.
    bool     intPending;
} t_ctcChannel;

// Callbacks.  zcto() pulses a channel's ZC/TO output (channels 0-2 only); intChanged() drives /INT.
typedef struct
{
    void (*zcto)(void *ctx, uint8_t channel);
    void (*intChanged)(void *ctx, bool asserted, uint8_t vector);
} t_ctcHooks;

typedef struct
{
    t_ctcChannel     ch[CTC_CHANNELS];
    uint8_t          vectorBase;        // D7-D3 supplied by the user; D2:D1 supplied by the chip.
    bool             inService;
    int8_t           intChannel;        // Channel whose interrupt is pending/in service, -1 = none.
    const t_ctcHooks *hooks;
    void            *hookCtx;
} t_Z80CTC;

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void    Z80CTC_init(t_Z80CTC *ctc, const t_ctcHooks *hooks, void *hookCtx);
void    Z80CTC_reset(t_Z80CTC *ctc);

// Z80 port access.  'channel' is the low two address bits of the decode.
uint8_t Z80CTC_read(t_Z80CTC *ctc, uint8_t channel);
uint8_t Z80CTC_peek(t_Z80CTC *ctc, uint8_t channel, uint32_t phiCycles);   // Read-only projection.
void    Z80CTC_write(t_Z80CTC *ctc, uint8_t channel, uint8_t data);

// CLK/TRG input level change (counter mode counts edges, timer mode may trigger on one).
void    Z80CTC_clkTrg(t_Z80CTC *ctc, uint8_t channel, bool level);

// Advance the timers by 'phiCycles' system clock periods.  Called from the Core 0 tick.
void    Z80CTC_advance(t_Z80CTC *ctc, uint32_t phiCycles);

// Whole periods, in system clock cycles, until the next zero count on any running timer channel.
// 0 means nothing is due (no timer channel running), which lets the tick sleep.
uint32_t Z80CTC_cyclesToNextEvent(t_Z80CTC *ctc);

// Interrupt daisy chain hooks.
uint8_t Z80CTC_intAck(t_Z80CTC *ctc);
void    Z80CTC_intReti(t_Z80CTC *ctc);

#endif  // Z80CTC_H
