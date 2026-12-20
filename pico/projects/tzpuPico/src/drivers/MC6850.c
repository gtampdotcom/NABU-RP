/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MC6850.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Motorola MC6850 / 68B50 ACIA emulation.
//                  See MC6850.h for a description and the source reference.
// Credits:         Motorola MC6850 ACIA data sheet.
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
#include "drivers/MC6850.h"

// Transmit interrupt is enabled when the transmit control field selects it (CR6:CR5 = 01).
#define TX_INT_ENABLED(a)   (((a)->control & ACIA_CR_TXCTL) == 0x20)
#define RX_INT_ENABLED(a)   (((a)->control & ACIA_CR_RXINT) != 0)

void MC6850_init(t_MC6850 *acia, volatile bool *intLine)
{
    memset(acia, 0, sizeof(t_MC6850));
    acia->intLine = intLine;
    // Modem inputs idle asserted so a design which does not wire them still transmits and receives.
    acia->dcd = false;
    acia->cts = false;
    MC6850_reset(acia);
}

void MC6850_reset(t_MC6850 *acia)
{
    acia->control = 0;
    acia->status  = ACIA_SR_TDRE;
    acia->rxFull  = false;
    acia->overrun = false;
    acia->rxData  = 0;
    byteRingReset(&acia->txRing);
    byteRingReset(&acia->rxRing);
    MC6850_update(acia);
}

// Recompute the status register and the interrupt line.
void __not_in_flash_func(MC6850_update)(t_MC6850 *acia)
{
    uint8_t st = 0;
    bool    irq;

    // A character is available as soon as one is waiting in the ring or already latched.
    if (acia->rxFull || !byteRingEmpty(&acia->rxRing))
        st |= ACIA_SR_RDRF;

    // The transmitter is ready whenever the ring can take another byte.
    if (byteRingHasSpace(&acia->txRing))
        st |= ACIA_SR_TDRE;

    if (acia->dcd)     st |= ACIA_SR_DCD;
    if (acia->cts)     st |= ACIA_SR_CTS;
    if (acia->overrun) st |= ACIA_SR_OVRN;

    irq = ((st & ACIA_SR_RDRF) && RX_INT_ENABLED(acia)) ||
          ((st & ACIA_SR_TDRE) && TX_INT_ENABLED(acia));

    if (irq)
        st |= ACIA_SR_IRQ;

    acia->status = st;

    if (acia->intLine)
        *acia->intLine = irq;
}

uint8_t __not_in_flash_func(MC6850_read)(t_MC6850 *acia, uint8_t offset)
{
    if ((offset & 1) == 0)
    {
        MC6850_update(acia);
        return (acia->status);
    }

    // Data register: take the latched byte, or pull the next one straight from the ring.
    if (!acia->rxFull)
    {
        uint8_t b;
        if (byteRingPop(&acia->rxRing, &b))
            acia->rxData = b;
    }
    acia->rxFull  = false;
    acia->overrun = false;                     // Reading the data register clears the overrun flag.
    MC6850_update(acia);
    return (acia->rxData);
}

void __not_in_flash_func(MC6850_write)(t_MC6850 *acia, uint8_t offset, uint8_t data)
{
    if ((offset & 1) == 0)
    {
        // Control register.  Counter divide 11 is a master reset.
        if ((data & ACIA_CR_CLKDIV) == 0x03)
        {
            uint8_t keep = data;
            MC6850_reset(acia);
            acia->control = keep;
            MC6850_update(acia);
            return;
        }
        acia->control = data;
        MC6850_update(acia);
        return;
    }

    // Transmit data register.  A write when the ring is full is simply lost, as it would be on a real
    // part whose transmitter had not yet emptied.
    byteRingPush(&acia->txRing, data);
    MC6850_update(acia);
}

// ---------------------------------------------------------------------------------------------------
// Host side.
// ---------------------------------------------------------------------------------------------------
bool __not_in_flash_func(MC6850_rxPush)(t_MC6850 *acia, uint8_t byte)
{
    bool ok = byteRingPush(&acia->rxRing, byte);

    if (!ok)
        acia->overrun = true;                  // Nowhere to put it - the receiver has overrun.
    MC6850_update(acia);
    return (ok);
}

bool __not_in_flash_func(MC6850_txPop)(t_MC6850 *acia, uint8_t *byte)
{
    bool ok = byteRingPop(&acia->txRing, byte);
    if (ok)
        MC6850_update(acia);
    return (ok);
}

bool MC6850_rxHasSpace(t_MC6850 *acia)
{
    return (byteRingHasSpace(&acia->rxRing));
}

void MC6850_setModem(t_MC6850 *acia, bool dcd, bool cts)
{
    acia->dcd = dcd;
    acia->cts = cts;
    MC6850_update(acia);
}
