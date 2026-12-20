/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80PIO.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Zilog Z80 PIO (Z8420) parallel I/O emulation.
//                  See Z80PIO.h for a full description and the source references.
// Credits:         Zilog Z80 PIO User Manual UM008101.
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
#include "drivers/Z80PIO.h"

static void pioUpdateInt(t_Z80PIO *pio);
static void pioPublish(t_Z80PIO *pio, uint8_t port);

// ---------------------------------------------------------------------------------------------------
// Lines this port currently drives.  Mode 0 drives all, mode 1 none, mode 2 (port A) drives only while
// the strobe is active, mode 3 drives the lines whose I/O select bit is 0.
// ---------------------------------------------------------------------------------------------------
uint8_t __not_in_flash_func(Z80PIO_outputMask)(t_Z80PIO *pio, uint8_t port)
{
    t_pioPort *p = &pio->port[port & 1];

    switch (p->mode)
    {
    case PIO_MODE_OUTPUT:  return (0xFF);
    case PIO_MODE_INPUT:   return (0x00);
    case PIO_MODE_BIDIR:   return (p->strobe ? 0x00 : 0xFF);   // /ASTB active low gates the output.
    case PIO_MODE_CONTROL: return ((uint8_t)~p->ioSelect);
    default:               return (0x00);
    }
}

// ---------------------------------------------------------------------------------------------------
// Lifecycle.  The reset state is specified as a numbered list in UM008101:
//   1. Both port mask registers are reset to inhibit all port data bits.
//   2. Port data lines go high impedance and both Ready lines go inactive (low).  MODE 1 is selected.
//   3. The vector address registers are NOT reset.
//   4. Both port interrupt enable flip-flops are reset.
//   5. Both port output registers are reset.
// The PIO is then held in reset until it receives a control word.
// ---------------------------------------------------------------------------------------------------
void Z80PIO_init(t_Z80PIO *pio, const t_pioHooks *hooks, void *hookCtx)
{
    memset(pio, 0, sizeof(t_Z80PIO));
    pio->hooks   = hooks;
    pio->hookCtx = hookCtx;
    pio->intPort = -1;
    Z80PIO_reset(pio);
}

void Z80PIO_reset(t_Z80PIO *pio)
{
    for (int idx = 0; idx < 2; idx++)
    {
        t_pioPort *p = &pio->port[idx];

        p->intMask    = 0xFF;              // Inhibit every bit.
        p->mode       = PIO_MODE_INPUT;    // Mode 1.
        p->outReg     = 0x00;
        p->intCtrl   &= (uint8_t)~0x80;    // Interrupt enable flip-flop reset.
        p->expect     = PIO_EXPECT_NONE;
        p->intPending = false;
        p->rdy        = false;             // Ready inactive (low).
        p->mode3Prev  = false;
        // The vector register is deliberately left alone.

        if (pio->hooks && pio->hooks->rdyChanged)
            pio->hooks->rdyChanged(pio->hookCtx, (uint8_t)idx, false);
        pioPublish(pio, (uint8_t)idx);
    }
    pio->inService = false;
    pio->intPort   = -1;
    pioUpdateInt(pio);
}

// ---------------------------------------------------------------------------------------------------
// Interrupts.
// ---------------------------------------------------------------------------------------------------
static void pioUpdateInt(t_Z80PIO *pio)
{
    int8_t pending = -1;

    // Port A outranks port B.
    for (int idx = 0; idx < 2; idx++)
    {
        if (pio->port[idx].intPending)
        {
            pending = (int8_t)idx;
            break;
        }
    }
    pio->intPort = pending;

    if (pio->hooks && pio->hooks->intChanged)
    {
        pio->hooks->intChanged(pio->hookCtx, (pending >= 0) && !pio->inService,
                               pending < 0 ? pio->port[0].vector : pio->port[pending].vector);
    }
}

uint8_t Z80PIO_intAck(t_Z80PIO *pio)
{
    uint8_t vector = (pio->intPort < 0) ? pio->port[0].vector : pio->port[pio->intPort].vector;

    if (pio->intPort >= 0)
    {
        pio->port[pio->intPort].intPending = false;
        pio->inService = true;
        pioUpdateInt(pio);
    }
    return (vector);
}

void Z80PIO_intReti(t_Z80PIO *pio)
{
    if (pio->inService)
    {
        pio->inService = false;
        pioUpdateInt(pio);
    }
}

// Publish the driven level of a port's pins to the outside world.
static void pioPublish(t_Z80PIO *pio, uint8_t port)
{
    if (pio->hooks && pio->hooks->portOut)
    {
        pio->hooks->portOut(pio->hookCtx, port, pio->port[port & 1].outReg,
                            Z80PIO_outputMask(pio, port));
    }
}

static void pioSetRdy(t_Z80PIO *pio, uint8_t port, bool level)
{
    t_pioPort *p = &pio->port[port & 1];

    if (p->rdy == level)
        return;
    p->rdy = level;
    if (pio->hooks && pio->hooks->rdyChanged)
        pio->hooks->rdyChanged(pio->hookCtx, port, level);
}

// ---------------------------------------------------------------------------------------------------
// Mode 3 interrupt evaluation.  An interrupt is generated ONLY when the result of the logical operation
// changes from false to true - a second unmasked line becoming active concurrently must not raise a
// further interrupt.
// ---------------------------------------------------------------------------------------------------
static void pioEvalMode3(t_Z80PIO *pio, uint8_t port)
{
    t_pioPort *p = &pio->port[port & 1];
    uint8_t    monitored = (uint8_t)~p->intMask;         // Mask bit 0 = monitored.
    uint8_t    lines;
    bool       result;

    if (p->mode != PIO_MODE_CONTROL || monitored == 0)
        return;

    // Compose what the port sees: input register on input lines, output register on output lines.
    {
        uint8_t outMask = Z80PIO_outputMask(pio, port);
        lines = (uint8_t)((p->outReg & outMask) | (p->inReg & (uint8_t)~outMask));
    }

    // D5 selects the active level being monitored.
    if (!(p->intCtrl & 0x20))
        lines = (uint8_t)~lines;

    // D6: 1 = AND (all monitored lines active), 0 = OR (any monitored line active).
    if (p->intCtrl & 0x40)
        result = ((lines & monitored) == monitored);
    else
        result = ((lines & monitored) != 0);

    if (result && !p->mode3Prev && (p->intCtrl & 0x80))
    {
        p->intPending = true;
        pioUpdateInt(pio);
    }
    p->mode3Prev = result;
}

// ---------------------------------------------------------------------------------------------------
// Control port write.  The word type is identified by its low bits.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80PIO_writeControl)(t_Z80PIO *pio, uint8_t port, uint8_t data)
{
    t_pioPort *p = &pio->port[port & 1];

    // A follow word expected by this port takes precedence.
    if (p->expect == PIO_EXPECT_IOSELECT)
    {
        p->expect   = PIO_EXPECT_NONE;
        p->ioSelect = data;                  // 1 = input, 0 = output.
        pioPublish(pio, port);
        pioEvalMode3(pio, port);
        return;
    }
    if (p->expect == PIO_EXPECT_INTMASK)
    {
        p->expect  = PIO_EXPECT_NONE;
        p->intMask = data;                   // Only lines whose mask bit is 0 are monitored.
        p->mode3Prev = false;                // Re-arm the edge detector against the new mask.
        pioEvalMode3(pio, port);
        return;
    }

    if ((data & 0x0F) == 0x0F)
    {
        // ---- Mode word.  D7:D6 select the mode, D5/D4 ignored. ----------------------------------
        p->mode = (uint8_t)((data >> 6) & 3);

        if (p->mode == PIO_MODE_CONTROL)
        {
            // The next control word must define which lines are inputs.
            p->expect = PIO_EXPECT_IOSELECT;

            // ARDY is forced low whenever port A is in mode 3.  BRDY is held low whenever port B is in
            // mode 3 unless port A is in mode 2, in which case BRDY is not affected.
            if ((port & 1) == PIO_PORT_A)
                pioSetRdy(pio, PIO_PORT_A, false);
            else if (pio->port[PIO_PORT_A].mode != PIO_MODE_BIDIR)
                pioSetRdy(pio, PIO_PORT_B, false);
        }
        else
        {
            pioSetRdy(pio, port, false);
        }
        pioPublish(pio, port);
        return;
    }

    if ((data & 0x0F) == 0x07)
    {
        // ---- Interrupt control word. ------------------------------------------------------------
        p->intCtrl = data;

        // D4 = 1: a mask follows.  Setting D4 in ANY mode resets a pending interrupt.
        if (data & 0x10)
        {
            p->expect     = PIO_EXPECT_INTMASK;
            p->intPending = false;
            pioUpdateInt(pio);
        }

        if (!(data & 0x80))
        {
            p->intPending = false;
            pioUpdateInt(pio);
        }
        else
        {
            // Enabling with an interrupt already pending presents it to the CPU.
            pioUpdateInt(pio);
        }
        return;
    }

    if ((data & 0x0F) == 0x03)
    {
        // ---- Interrupt disable/enable word (D7 only). -------------------------------------------
        p->intCtrl = (uint8_t)((p->intCtrl & 0x7F) | (data & 0x80));
        if (!(data & 0x80))
        {
            p->intPending = false;
        }
        pioUpdateInt(pio);
        return;
    }

    if ((data & 0x01) == 0x00)
    {
        // ---- Interrupt vector (D0 = 0). ---------------------------------------------------------
        p->vector = data;
        return;
    }
}

uint8_t __not_in_flash_func(Z80PIO_readControl)(t_Z80PIO *pio, uint8_t port)
{
    (void)port;
    (void)pio;
    return (0xFF);           // The Z8420 has no readable control register.
}

// ---------------------------------------------------------------------------------------------------
// Data port access.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80PIO_writeData)(t_Z80PIO *pio, uint8_t port, uint8_t data)
{
    t_pioPort *p = &pio->port[port & 1];

    p->outReg = data;
    pioPublish(pio, port);

    // Mode 0 (and the output half of mode 2): the write raises Ready to tell the peripheral that data
    // is available.  It stays active until the strobe's rising edge.
    if (p->mode == PIO_MODE_OUTPUT || p->mode == PIO_MODE_BIDIR)
        pioSetRdy(pio, port, true);

    if (p->mode == PIO_MODE_CONTROL)
        pioEvalMode3(pio, port);
}

uint8_t __not_in_flash_func(Z80PIO_readData)(t_Z80PIO *pio, uint8_t port)
{
    t_pioPort *p = &pio->port[port & 1];
    uint8_t    outMask;

    switch (p->mode)
    {
    case PIO_MODE_OUTPUT:
        return (p->outReg);              // Reading back the output register.

    case PIO_MODE_INPUT:
        // The read initiates the handshake: Ready tells the peripheral the input register is empty.
        pioSetRdy(pio, port, true);
        return (p->inReg);

    case PIO_MODE_CONTROL:
        // Output register bits for output lines, input register bits for input lines.
        outMask = Z80PIO_outputMask(pio, port);
        return ((uint8_t)((p->outReg & outMask) | (p->inReg & (uint8_t)~outMask)));

    case PIO_MODE_BIDIR:
    default:
        pioSetRdy(pio, PIO_PORT_B, true);
        return (p->inReg);
    }
}

// ---------------------------------------------------------------------------------------------------
// External world.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80PIO_setInputPort)(t_Z80PIO *pio, uint8_t port, uint8_t value)
{
    pio->port[port & 1].inReg = value;
    pioEvalMode3(pio, port);
}

void __not_in_flash_func(Z80PIO_setInputBit)(t_Z80PIO *pio, uint8_t port, uint8_t bit, bool level)
{
    t_pioPort *p = &pio->port[port & 1];

    if (level) p->inReg |=  (uint8_t)(1u << (bit & 7));
    else       p->inReg &= (uint8_t)~(1u << (bit & 7));

    pioEvalMode3(pio, port);
}

// The RISING edge of the strobe is the significant one: it latches data in input mode, and in either
// direction it raises an interrupt (when enabled) and takes Ready inactive.
void __not_in_flash_func(Z80PIO_setStrobe)(t_Z80PIO *pio, uint8_t port, bool level)
{
    t_pioPort *p      = &pio->port[port & 1];
    bool       rising = (!p->strobe && level);

    p->strobe = level;

    if (p->mode == PIO_MODE_BIDIR)
        pioPublish(pio, port);          // Bidirectional data is driven only while the strobe is active.

    if (!rising || p->mode == PIO_MODE_CONTROL)
        return;                         // Mode 3 ignores the strobe entirely.

    pioSetRdy(pio, port, false);

    if (p->intCtrl & 0x80)
    {
        p->intPending = true;
        pioUpdateInt(pio);
    }
}
