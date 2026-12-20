// -----------------------------------------------------------------------
// Name:            PPI8255.c
// Created:         April 2026
// Author(s):       Philip Smart
// Description:     Intel 8255 Programmable Peripheral Interface emulation.
//
//                  Full Mode 0 (simple I/O) implementation with:
//                    - Independent direction for PA, PB, PC upper, PC lower
//                    - Bit Set/Reset (BSR) for Port C
//                    - Output latching (ports retain last written value)
//                    - Per-port input callbacks (driver provides live values)
//                    - Output change callback (driver notified on writes)
//                    - Input injection (driver pushes values for input ports)
//                    - Modes 1 & 2 accepted but operate as Mode 0
//
//                  Register map (accent offset from base):
//                    +0  Port A data
//                    +1  Port B data
//                    +2  Port C data
//                    +3  Control register
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         April 2026 - New standalone reusable module.
// -----------------------------------------------------------------------
// This source file is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
// -----------------------------------------------------------------------

#include <string.h>
#include "pico/stdlib.h"      // Provides __not_in_flash_func (via pico.h) — do not include
                              // pico/platform.h directly; the SDK rejects that.
#include "drivers/PPI8255.h"

// -----------------------------------------------------------------------
// Internal helpers
// -----------------------------------------------------------------------

// Decode the control word (D7=1) and update direction/mode fields.
static void __not_in_flash_func(ppiDecodeControlWord)(t_PPI8255 *ppi, uint8_t cw)
{
    ppi->controlWord    = cw;
    ppi->groupAMode     = (cw >> 5) & 0x03;   // D6:D5
    ppi->portAInput     = (cw & 0x10) != 0;    // D4
    ppi->portCUpperInput = (cw & 0x08) != 0;   // D3
    ppi->groupBMode     = (cw >> 2) & 0x01;    // D2
    ppi->portBInput     = (cw & 0x02) != 0;    // D1
    ppi->portCLowerInput = (cw & 0x01) != 0;   // D0

    // On control word write, all output latches are cleared to 0.
    ppi->portA = 0;
    ppi->portB = 0;
    ppi->portC = 0;
}

// Build the Port C read value, combining output latch bits with input bits.
static uint8_t __not_in_flash_func(ppiBuildPortCRead)(t_PPI8255 *ppi)
{
    uint8_t value = 0;

    // Upper nibble (PC7-PC4).
    if (ppi->portCUpperInput)
    {
        // Input: get value from callback or injected state.
        if (ppi->inputCallbackC)
        {
            uint8_t ext = ppi->inputCallbackC(PPI_PORT_C, ppi->callbackCtx);
            value |= (ext & 0xF0);
        }
        else
        {
            value |= (ppi->portC & 0xF0);  // Use injected value.
        }
    }
    else
    {
        // Output: return latched output.
        value |= (ppi->portC & 0xF0);
    }

    // Lower nibble (PC3-PC0).
    if (ppi->portCLowerInput)
    {
        if (ppi->inputCallbackC)
        {
            uint8_t ext = ppi->inputCallbackC(PPI_PORT_C, ppi->callbackCtx);
            value |= (ext & 0x0F);
        }
        else
        {
            value |= (ppi->portC & 0x0F);
        }
    }
    else
    {
        value |= (ppi->portC & 0x0F);
    }

    return value;
}

// -----------------------------------------------------------------------
// Public API
// -----------------------------------------------------------------------

void PPI8255_init(t_PPI8255 *ppi)
{
    memset(ppi, 0, sizeof(t_PPI8255));

    // Default: Mode 0, all ports input (control word 0x9B).
    ppiDecodeControlWord(ppi, 0x9B);
    ppi->initialized = true;
}

void PPI8255_reset(t_PPI8255 *ppi)
{
    // Preserve callbacks across reset.
    t_PPIOutputCallback outCb = ppi->outputCallback;
    t_PPIInputCallback  inA   = ppi->inputCallbackA;
    t_PPIInputCallback  inB   = ppi->inputCallbackB;
    t_PPIInputCallback  inC   = ppi->inputCallbackC;
    void               *ctx   = ppi->callbackCtx;

    memset(ppi, 0, sizeof(t_PPI8255));
    ppiDecodeControlWord(ppi, 0x9B);

    ppi->outputCallback = outCb;
    ppi->inputCallbackA = inA;
    ppi->inputCallbackB = inB;
    ppi->inputCallbackC = inC;
    ppi->callbackCtx    = ctx;
    ppi->initialized    = true;
}

void PPI8255_setOutputCallback(t_PPI8255 *ppi, t_PPIOutputCallback cb, void *ctx)
{
    ppi->outputCallback = cb;
    ppi->callbackCtx    = ctx;
}

void PPI8255_setInputCallback(t_PPI8255 *ppi, t_PPIPort port, t_PPIInputCallback cb)
{
    switch (port)
    {
    case PPI_PORT_A: ppi->inputCallbackA = cb; break;
    case PPI_PORT_B: ppi->inputCallbackB = cb; break;
    case PPI_PORT_C: ppi->inputCallbackC = cb; break;
    default: break;
    }
}

uint8_t __not_in_flash_func(PPI8255_IO)(t_PPI8255 *ppi, bool read, uint8_t port, uint8_t data)
{
    switch (port)
    {
    // -------------------------------------------------------------------
    // Port A (offset +0)
    // -------------------------------------------------------------------
    case 0:
        if (read)
        {
            if (ppi->portAInput)
            {
                // Input port: return live value from callback or injected state.
                if (ppi->inputCallbackA)
                    return ppi->inputCallbackA(PPI_PORT_A, ppi->callbackCtx);
                return ppi->portA;  // Injected value.
            }
            // Output port: return latched output value.
            return ppi->portA;
        }
        else
        {
            if (!ppi->portAInput)
            {
                // Output port: latch the value and notify.
                ppi->portA = data;
                if (ppi->outputCallback)
                    ppi->outputCallback(PPI_PORT_A, data, -1, -1, ppi->callbackCtx);
            }
            // Writes to input-configured ports are ignored (data is lost).
            return 0;
        }

    // -------------------------------------------------------------------
    // Port B (offset +1)
    // -------------------------------------------------------------------
    case 1:
        if (read)
        {
            if (ppi->portBInput)
            {
                if (ppi->inputCallbackB)
                    return ppi->inputCallbackB(PPI_PORT_B, ppi->callbackCtx);
                return ppi->portB;
            }
            return ppi->portB;
        }
        else
        {
            if (!ppi->portBInput)
            {
                ppi->portB = data;
                if (ppi->outputCallback)
                    ppi->outputCallback(PPI_PORT_B, data, -1, -1, ppi->callbackCtx);
            }
            return 0;
        }

    // -------------------------------------------------------------------
    // Port C (offset +2)
    // -------------------------------------------------------------------
    case 2:
        if (read)
        {
            return ppiBuildPortCRead(ppi);
        }
        else
        {
            // Write only affects output-direction bits.
            uint8_t mask = 0;
            if (!ppi->portCUpperInput) mask |= 0xF0;
            if (!ppi->portCLowerInput) mask |= 0x0F;

            ppi->portC = (ppi->portC & ~mask) | (data & mask);

            if (ppi->outputCallback && mask)
                ppi->outputCallback(PPI_PORT_C, ppi->portC, -1, -1, ppi->callbackCtx);
            return 0;
        }

    // -------------------------------------------------------------------
    // Control Register (offset +3)
    // -------------------------------------------------------------------
    case 3:
        if (read)
        {
            // Control register is write-only on the 8255.
            // Some implementations return the last control word; others return 0xFF.
            return ppi->controlWord;
        }
        else
        {
            if (data & 0x80)
            {
                // I/O Mode Control Word (D7=1).
                // Reconfigure port directions and modes.  Output latches cleared.
                uint8_t oldPortC = ppi->portC;
                ppiDecodeControlWord(ppi, data);

                // Notify output callback that ports were reset.
                if (ppi->outputCallback)
                {
                    ppi->outputCallback(PPI_PORT_A, 0, -1, -1, ppi->callbackCtx);
                    ppi->outputCallback(PPI_PORT_B, 0, -1, -1, ppi->callbackCtx);
                    if (oldPortC != 0)
                        ppi->outputCallback(PPI_PORT_C, 0, -1, -1, ppi->callbackCtx);
                }
            }
            else
            {
                // Bit Set/Reset (BSR) Mode (D7=0).
                // Affects a single Port C bit without changing other bits or modes.
                uint8_t bitNum = (data >> 1) & 0x07;  // D3:D1 = bit number (0-7).
                uint8_t setVal = data & 0x01;          // D0 = 1=set, 0=reset.
                uint8_t bitMask = (1 << bitNum);

                // BSR only works on output-direction bits.
                bool isOutput;
                if (bitNum >= 4)
                    isOutput = !ppi->portCUpperInput;
                else
                    isOutput = !ppi->portCLowerInput;

                if (isOutput)
                {
                    if (setVal)
                        ppi->portC |= bitMask;
                    else
                        ppi->portC &= ~bitMask;

                    if (ppi->outputCallback)
                        ppi->outputCallback(PPI_PORT_C, ppi->portC, bitNum, setVal, ppi->callbackCtx);
                }
            }
            return 0;
        }

    default:
        return 0xFF;
    }
}

void PPI8255_injectInput(t_PPI8255 *ppi, t_PPIPort port, uint8_t value)
{
    switch (port)
    {
    case PPI_PORT_A:
        if (ppi->portAInput)
            ppi->portA = value;
        break;
    case PPI_PORT_B:
        if (ppi->portBInput)
            ppi->portB = value;
        break;
    case PPI_PORT_C:
    {
        // Only inject into input-direction nibbles.
        uint8_t mask = 0;
        if (ppi->portCUpperInput) mask |= 0xF0;
        if (ppi->portCLowerInput) mask |= 0x0F;
        ppi->portC = (ppi->portC & ~mask) | (value & mask);
        break;
    }
    default:
        break;
    }
}

uint8_t PPI8255_getOutput(t_PPI8255 *ppi, t_PPIPort port)
{
    switch (port)
    {
    case PPI_PORT_A:
        return ppi->portAInput ? 0 : ppi->portA;
    case PPI_PORT_B:
        return ppi->portBInput ? 0 : ppi->portB;
    case PPI_PORT_C:
    {
        uint8_t value = 0;
        if (!ppi->portCUpperInput) value |= (ppi->portC & 0xF0);
        if (!ppi->portCLowerInput) value |= (ppi->portC & 0x0F);
        return value;
    }
    default:
        return 0;
    }
}

uint8_t PPI8255_getPortCBit(t_PPI8255 *ppi, uint8_t bit)
{
    if (bit > 7)
        return 0;
    return (ppi->portC >> bit) & 0x01;
}
