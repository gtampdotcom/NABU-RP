/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MC6854.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Motorola MC6854 ADLC - host-independent, frame-level chip model (contract in MC6854.h).
//
//                  Receiver: a frame handed in by the host trickles into the 3-byte FIFO one byte per
//                  line byte-time. The byte that opens a frame carries ADDRESS PRESENT, the byte that
//                  closes it sets FRAME VALID (sticky until clear-RX-status / RX reset). RDA follows the
//                  transfer mode: two bytes available in 2-byte mode, one in 1-byte mode - the Acorn
//                  ROMs read pairs in 2-byte mode and switch to 1-byte mode to drain the odd last byte
//                  once FV shows with RDA clear. A read pops the FIFO head.
//                  Transmitter: CPU writes fill a 3-byte FIFO that drains at the byte rate into the
//                  frame buffer; TDRA (2-byte mode: two free slots) rises as it drains, which is what
//                  paces the ROM's interrupt-driven two-bytes-per-NMI transmit loop. The byte marked
//                  last (a write to the terminate register, or CR2 TX LAST DATA after the write) ends
//                  the frame: the host gets the whole frame and FRAME COMPLETE is set.
//                  Interrupts: RIE gates the receiver conditions, TIE the transmitter's; each condition
//                  that RISES while enabled asserts IRQ (an NMI edge on the BBC), so a standing condition
//                  such as the idle line never masks a new one.
//
//                  Rules: RAM-resident, no printing (runs inside the host's bus handlers); a trace ring
//                  records events for the host's reporting path.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and#or modify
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
#include "drivers/MC6854.h"

// ---------------------------------------------------------------------------------------------------
// Helpers.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(mc6854_trace)(t_MC6854 *c, uint8_t kind, uint8_t a, uint16_t b)
{
    if (!c->trace_on)
        return;
    uint16_t h = c->trHead;
    // A ROM polling a status register floods the ring (thousands of identical reads while it waits
    // for idle): collapse a repeat of the previous status read into a count in its low 16 bits.
    if ((kind == MC6854_TR_SR1 || kind == MC6854_TR_SR2) && h != c->trTail)
    {
        uint32_t *prev = &c->trace[(uint16_t) (h - 1) & (MC6854_TRACE_SIZE - 1)];
        if ((*prev & 0xFFFF0000u) == (((uint32_t) kind << 24) | ((uint32_t) a << 16)))
        {
            if ((*prev & 0xFFFFu) < 0xFFFFu) (*prev)++;
            return;
        }
    }
    c->trace[h & (MC6854_TRACE_SIZE - 1)] = ((uint32_t) kind << 24) | ((uint32_t) a << 16) | b;
    c->trHead = h + 1;
}

static inline uint64_t adlc_now(t_MC6854 *c) { return (c->host->nowUs(c->host->ctx)); }
// One byte time: the ROM handlers finish their two-byte access well inside it on a real 6502; the
// emulated one has been seen to take most of it.
#define MC6854_ACCESS_HOLDOFF_US 40u
static inline bool     adlc_lineUp(t_MC6854 *c) { return (c->host->lineUp(c->host->ctx)); }
static inline bool     adlc_twoByte(t_MC6854 *c) { return ((c->cr2 & MC6854_CR2_2BYTE) != 0); }

// SR2 conditions before the priority tree. The interrupt side of inactive idle is the STORED event
// (idleEvent); the bit the CPU reads also carries the detector level (idleFlag).
static uint8_t __not_in_flash_func(adlc_sr2raw)(t_MC6854 *c, bool forIrq)
{
    uint8_t sr = 0;
    if (!(c->cr1 & MC6854_CR1_RXRS))
    {
        if (c->rxCount && c->rxFv[0]) c->fv = 1;      // the frame's last byte has reached the read position: FRAME VALID (sticky).
        if (c->rxCount && c->rxAp[0]) sr |= MC6854_SR2_AP;
        if (c->fv)                    sr |= MC6854_SR2_FV;
        if (c->idleEvent || (!forIrq && c->idleFlag)) sr |= MC6854_SR2_IDLE;
        if (c->overrun)               sr |= MC6854_SR2_OVRN;
        if (adlc_twoByte(c) ? (c->rxCount >= 2) : (c->rxCount >= 1)) sr |= MC6854_SR2_RDA;
    }
    if (!adlc_lineUp(c))
        sr |= MC6854_SR2_DCD;
    return (sr);
}

// What the CPU reads: with PSE (CR2 bit 0) the priority tree shows only the most important condition
// - ERR/FV/DCD/OVRN/ABORT inhibit idle, AP and RDA; idle inhibits AP and RDA; AP inhibits RDA. So in
// PSE mode RDA means "non-address, non-last data available", as the datasheet puts it.
static uint8_t __not_in_flash_func(adlc_sr2)(t_MC6854 *c)
{
    uint8_t sr = adlc_sr2raw(c, false);
    if (c->cr2 & MC6854_CR2_PSE)
    {
        if (sr & (MC6854_SR2_FV | MC6854_SR2_ABORT | MC6854_SR2_ERR | MC6854_SR2_DCD | MC6854_SR2_OVRN))
            sr &= (uint8_t) ~(MC6854_SR2_IDLE | MC6854_SR2_AP | MC6854_SR2_RDA);
        else if (sr & MC6854_SR2_IDLE)
            sr &= (uint8_t) ~(MC6854_SR2_AP | MC6854_SR2_RDA);
        else if (sr & MC6854_SR2_AP)
            sr &= (uint8_t) ~MC6854_SR2_RDA;
    }
    return (sr);
}

static uint8_t __not_in_flash_func(adlc_sr1raw)(t_MC6854 *c, uint8_t sr2)
{
    uint8_t sr = 0;
    bool txReset = (c->cr1 & MC6854_CR1_TXRS) != 0;
    // /CTS stays active while the transmitter still owns the line: RTS up, or a frame still leaving
    // after RTS was dropped with TXLAST (datasheet: TDRA/FC is inhibited by CTS high, so FC must
    // remain readable until the ROM clears TX status or resets the transmitter).
    bool ctsOk   = ((c->cr2 & MC6854_CR2_RTS) || c->txCount || c->txClosing || c->txFrameDone) && adlc_lineUp(c);
    bool ctsBit  = !ctsOk;
    if (sr2 & MC6854_SR2_RDA) sr |= MC6854_SR1_RDA;
    if (sr2 & (MC6854_SR2_AP | MC6854_SR2_FV | MC6854_SR2_IDLE | MC6854_SR2_ABORT | MC6854_SR2_ERR | MC6854_SR2_DCD | MC6854_SR2_OVRN))
        sr |= MC6854_SR1_S2RQ;
    if (c->fd && (c->cr3 & 0x10)) sr |= MC6854_SR1_FD;
    if (ctsBit) sr |= MC6854_SR1_CTS;
    if (c->txUnderrun) sr |= MC6854_SR1_TXU;
    if (c->cr2 & MC6854_CR2_FCTDRA)
    {
        if (c->txFrameDone) sr |= MC6854_SR1_TDRA;          // frame complete.
    }
    else if (!txReset && !ctsBit)
    {
        uint8_t freeSlots = (uint8_t) (3u - c->txCount);
        if (adlc_twoByte(c) ? (freeSlots >= 2) : (freeSlots >= 1)) sr |= MC6854_SR1_TDRA;
    }
    return (sr);
}

static uint8_t __not_in_flash_func(adlc_sr1)(t_MC6854 *c)
{
    uint8_t sr = adlc_sr1raw(c, adlc_sr2(c));
    if (c->cr2 & MC6854_CR2_PSE)
    {
        // Priority trees: transmitter CTS > TXU > TDRA/FC; receiver FD > S2RQ > RDA.
        if (sr & MC6854_SR1_CTS)      sr &= (uint8_t) ~(MC6854_SR1_TXU | MC6854_SR1_TDRA);
        else if (sr & MC6854_SR1_TXU) sr &= (uint8_t) ~MC6854_SR1_TDRA;
        if (sr & MC6854_SR1_FD)        sr &= (uint8_t) ~(MC6854_SR1_S2RQ | MC6854_SR1_RDA);
        else if (sr & MC6854_SR1_S2RQ) sr &= (uint8_t) ~MC6854_SR1_RDA;
    }
    if (c->irq) sr |= MC6854_SR1_IRQ;
    return (sr);
}

// Recompute the interrupt state after any change. A condition becoming set BY THE LINE (data arriving
// or reaching the read position, the transmit FIFO draining, the line going idle) while its enable is
// on raises a service request; the request stands until that condition clears (data read, status
// cleared, reset). IRQ is the level "any request standing", and the host's NMI is the rising edge of
// that level. Two consequences the Acorn ROMs depend on: toggling RIE/TIE does not drop or re-raise a
// standing request (ANFS clears and restores RIE around its frame-end handling with FV still set), and
// a condition that merely becomes visible through a control write (RDA after the switch to 1-byte mode,
// PSE off) adds no request of its own - fire=false for control writes.
static void __not_in_flash_func(adlc_update2)(t_MC6854 *c, bool fire)
{
    uint8_t  sr2 = adlc_sr2raw(c, true);
    uint8_t  sr1 = adlc_sr1raw(c, sr2);
    uint16_t rxMask = (uint16_t) (MC6854_SR2_AP | MC6854_SR2_FV | MC6854_SR2_IDLE | MC6854_SR2_ABORT | MC6854_SR2_ERR |
                                  MC6854_SR2_DCD | MC6854_SR2_OVRN | MC6854_SR2_RDA)
                    | (uint16_t) (MC6854_SR1_FD << 8);
    uint16_t txMask = (uint16_t) ((MC6854_SR1_TDRA | MC6854_SR1_TXU) << 8);
    uint16_t conds  = (uint16_t) sr2 | (uint16_t) ((sr1 & (MC6854_SR1_FD | MC6854_SR1_TDRA | MC6854_SR1_TXU)) << 8);
    // TDRA is readable as soon as RTS is up (ANFS polls it ~10us after enabling TIE and gives up if it
    // is clear), but it requests service only once the line turn-round has passed: the transmit-start
    // path stores its interrupt continuation AFTER enabling TIE, and an earlier NMI would run the
    // generic handler, which puts the chip back into receive and kills the transmission.
    if (c->txReadyPending && !(c->cr2 & MC6854_CR2_FCTDRA)) conds &= (uint16_t) ~(MC6854_SR1_TDRA << 8);
    // Data requests hold off for a few tens of microseconds after the CPU's own FIFO access: the ROM
    // handlers move two bytes per interrupt, and a TDRA/RDA that re-asserts between the two halves
    // (a byte draining, or arriving, in that window) would nest the handler and corrupt the frame.
    // On the real chip the CPU is comfortably faster than the line; this gives the emulated one the
    // same margin. The visible status is not affected, only when the interrupt request may rise.
    {
        uint64_t nowUs = adlc_now(c);
        if (!(c->cr2 & MC6854_CR2_FCTDRA) && (nowUs - c->lastTxWriteUs) < MC6854_ACCESS_HOLDOFF_US) conds &= (uint16_t) ~(MC6854_SR1_TDRA << 8);
        if ((nowUs - c->lastRxReadUs) < MC6854_ACCESS_HOLDOFF_US) conds &= (uint16_t) ~MC6854_SR2_RDA;
    }
    uint16_t enable = (uint16_t) (((c->cr1 & MC6854_CR1_RIE) ? rxMask : 0) | ((c->cr1 & MC6854_CR1_TIE) ? txMask : 0));
    uint16_t risen  = fire ? (uint16_t) (conds & ~c->causes & enable) : 0u;
    // Level continuity across the ROM's end-of-frame turn-round: it resets the receiver and enables
    // TIE in ONE write (CR1=$44) with RTS already up from its flag fill. On the chip FV disappears and
    // TDRA (true since RTS rose) takes over, so IRQ never goes inactive and the CPU sees no new edge.
    // Here TDRA may still be inside the turn-round gate; carrying the request over keeps the level,
    // which is what the ROM relies on (an edge here re-enters its handler mid-frame).
    if (!fire && c->irq && (c->cr1 & MC6854_CR1_TIE) && !(c->cr1 & MC6854_CR1_TXRS) && !(c->cr2 & MC6854_CR2_FCTDRA)
        && c->txReadyPending && (c->cr2 & MC6854_CR2_RTS) && adlc_lineUp(c) && c->txCount <= 1u)
        conds |= (uint16_t) (MC6854_SR1_TDRA << 8);
    c->causes = conds;
    if (risen && c->irq && (risen & ~c->fired))
        mc6854_trace(c, MC6854_TR_IRQLVL, (uint8_t) (risen >> 8), (uint16_t) (risen & 0xFF));   // joins a standing level: the CPU sees no edge for it.
    c->fired  = (uint16_t) ((c->fired & conds) | risen);   // requests drop with their condition; new ones join.
    if (!fire && c->irq && (conds & (uint16_t) (MC6854_SR1_TDRA << 8)) && (c->cr1 & MC6854_CR1_TIE) && c->fired == 0)
        c->fired = (uint16_t) (MC6854_SR1_TDRA << 8);  // the request that keeps the level up.
    uint8_t level = c->fired ? 1u : 0u;
    if (level && !c->irq)
    {
        c->irqs++;
        mc6854_trace(c, MC6854_TR_IRQ, (uint8_t) (c->fired >> 8), (uint16_t) (c->fired & 0xFF));
        c->host->setIrq(c->host->ctx, true);          // the IRQ level rises: the host's NMI edge.
    }
    else if (!level && c->irq)
        c->host->setIrq(c->host->ctx, false);
    c->irq = level;
}

static inline void __not_in_flash_func(adlc_update)(t_MC6854 *c) { adlc_update2(c, true); }

static void __not_in_flash_func(adlc_rxClear)(t_MC6854 *c)
{
    c->rxCount = 0; c->rxActive = 0; c->rxLen = 0; c->rxPos = 0;
    c->fv = 0; c->ap = 0; c->fd = 0; c->overrun = 0;
    c->idleFlag = 0; c->idleEvent = 0; c->idleArmed = 1; c->idleReUs = adlc_now(c) + 2u * c->byteUs;
}

static void __not_in_flash_func(adlc_txClear)(t_MC6854 *c)
{
    c->txCount = 0; c->txLast = 0xFF; c->txClosing = 0;
    c->txLen = 0; c->txFrameDone = 0; c->txUnderrun = 0;
}

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void mc6854_init(t_MC6854 *c, const t_MC6854Host *host, uint32_t byteUs)
{
    memset(c, 0, sizeof(*c));
    c->host   = host;
    c->byteUs = byteUs ? byteUs : 40u;
    mc6854_reset(c);
}

void mc6854_reset(t_MC6854 *c)
{
    c->cr1 = MC6854_CR1_RXRS | MC6854_CR1_TXRS;      // both halves in reset after /RESET.
    c->cr2 = 0; c->cr3 = 0; c->cr4 = 0;
    adlc_rxClear(c);
    adlc_txClear(c);
    c->irq = 0; c->fired = 0; c->causes = 0;
    c->host->setIrq(c->host->ctx, false);
}

bool __not_in_flash_func(mc6854_rxIdle)(t_MC6854 *c)
{
    return (!c->rxActive && c->rxCount == 0 && !c->fv);   // FV blocks the FIFO's read position until the ROM clears it.
}

void __not_in_flash_func(mc6854_rxFlush)(t_MC6854 *c)
{
    // A frame the host presented but the CPU never took (it was not listening on that port): on the
    // wire it would simply have passed. Remove what is left of it so the FIFO does not show a stale
    // address byte for ever - the ROM's transmit path polls for idle and would report "Line jammed".
    c->rxActive = 0; c->rxLen = 0; c->rxPos = 0; c->rxCount = 0;
    adlc_update(c);
}

void __not_in_flash_func(mc6854_rxDiscard)(t_MC6854 *c)
{
    // The line does not wait for the CPU: a frame arriving while stale bytes (or a standing FV) still
    // occupy the FIFO overruns them. The CPU sees OVRN, the old bytes are gone, the new frame enters.
    c->rxActive = 0; c->rxLen = 0; c->rxPos = 0; c->rxCount = 0;
    c->fv = 0; c->overrun = 1;
    adlc_update(c);
}

void __not_in_flash_func(mc6854_setFlagFill)(t_MC6854 *c, bool on)
{
    c->flagFill = on ? 1u : 0u;                       // tick applies it (idle re-arm / clear).
}

bool __not_in_flash_func(mc6854_rxFrame)(t_MC6854 *c, const uint8_t *data, uint16_t len)
{
    if (len == 0 || len > MC6854_MAX_FRAME)
        return (true);                                // nothing to deliver.
    if (c->cr1 & MC6854_CR1_RXRS)
    {
        c->drops++;                                   // receiver in reset: the frame passes unheard, as on the wire.
        mc6854_trace(c, MC6854_TR_RXDROP, 0, len);
        return (true);
    }
    if (c->rxActive || c->rxCount || c->fv)
        return (false);                               // still delivering/draining the previous frame (FV holds the read position).
    memcpy(c->rxFrame, data, len);
    c->rxLen = len; c->rxPos = 0; c->rxActive = 1;
    c->rxNextUs = adlc_now(c) + c->byteUs;
    c->fd = 1;                                        // opening flag seen.
    c->idleFlag = 0;                                  // a 0 on the line: the idling detector drops.
    c->rxFrames++;
    mc6854_trace(c, MC6854_TR_RXFRAME, data[0], len);
    adlc_update(c);
    return (true);
}

void __not_in_flash_func(mc6854_tick)(t_MC6854 *c)
{
    uint64_t now = adlc_now(c);
    bool changed = false;
    // Receiver: next byte into the FIFO at the line rate (it waits if the FIFO is full - the ROM reads
    // faster than 40us a byte, so the overrun path is not needed to serve it).
    // The host's tick may be far coarser than a byte time (on the board it runs once per execution
    // slice, ~1ms), so move every byte that is due - but only up to what the CPU takes per interrupt
    // (two bytes in 2-byte mode, one otherwise). A real line never queues more than that ahead of a
    // ROM that keeps up: ANFS reads one byte per NMI at the start of a scout and relies on RDA
    // dropping and returning for the next, so a third queued byte would leave RDA standing, no new
    // NMI edge, and the frame unread.
    // ... and never in the moments right after the CPU's own FIFO read: the ROM handlers move two
    // bytes per NMI, and a byte arriving between those two reads would raise RDA mid-handler, nest
    // the handler and lose the frame. Topping up resumes once the CPU has been quiet for the hold-off.
    uint8_t rxGroup = adlc_twoByte(c) ? 2u : 1u;
    uint8_t rxRoom  = rxGroup;
    if ((now - c->lastRxReadUs) < MC6854_ACCESS_HOLDOFF_US) rxRoom = 0;
    // The sender does not wait for a CPU that has stopped reading: once the FIFO has held a group
    // for far longer than any handler takes, the frame keeps coming at the line rate and the bytes
    // are lost - RECEIVER OVERRUN - so the frame still ends and the line still goes idle (the ROM's
    // transmit path waits for exactly that; a frame parked in the chip would jam the line for ever).
    if (c->rxActive && now >= c->rxNextUs && c->rxCount >= rxGroup && (now - c->lastRxReadUs) > 10u * c->byteUs)
    {
        c->overrun = 1;
        c->rxPos++;
        if (c->rxPos >= c->rxLen) c->rxActive = 0;
        c->rxNextUs = now + c->byteUs;
        changed = true;
    }
    while (c->rxActive && now >= c->rxNextUs && c->rxCount < rxRoom)
    {
        uint8_t slot = c->rxCount++;
        c->rxFifo[slot] = c->rxFrame[c->rxPos];
        c->rxAp[slot]   = (uint8_t) (c->rxPos == 0);
        c->rxFv[slot]   = (uint8_t) (c->rxPos + 1u == c->rxLen);
        c->rxBytes++;
        c->rxPos++;
        if (c->rxPos >= c->rxLen) c->rxActive = 0;
        c->rxNextUs += c->byteUs;
        if ((int64_t) (now - c->rxNextUs) > (int64_t) (3u * c->byteUs)) c->rxNextUs = now;   // long gap: do not burst more than the FIFO.
        changed = true;
    }
    // Idling detector: the line is quiet when no frame is arriving or waiting in the FIFO and nobody
    // is flag-filling; 15 ones (~2 byte times) later the detector reports idle and the event is stored
    // (one interrupt). A 0 on the line (frame start, flags) drops the detector and re-arms it.
    // ... and never while this station itself drives the line: RTS up (flags) or data still draining.
    // Idle is a LINE condition: the detector does not care whether the CPU has emptied the FIFO.
    bool quiet = !c->rxActive && !c->flagFill && !(c->cr1 & MC6854_CR1_RXRS)
              && c->txCount == 0 && !c->txClosing && !(c->cr2 & MC6854_CR2_RTS);
    if (!quiet)
    {
        if (c->idleFlag) { c->idleFlag = 0; changed = true; }
        c->idleArmed = 1;
        c->idleReUs  = now + 2u * c->byteUs;
    }
    else if (c->idleArmed && now >= c->idleReUs)
    {
        c->idleArmed = 0;
        c->idleFlag  = 1;
        c->idleEvent = 1;
        changed = true;
    }
    // Transmitter: FIFO drains at the line rate; the byte marked last completes the frame.
    // Transmitter: ONE byte per tick at most (a late tick slows the frame, it never bunches bytes -
    // the frame-complete must stay a byte time away from the ROM's TXLAST write), then the closing
    // flag takes a byte time before FRAME COMPLETE shows and the frame reaches the host.
    if (c->txCount && now >= c->txNextUs && !(c->cr1 & MC6854_CR1_TXRS) && !c->txClosing)
    {
        uint8_t b = c->txFifo[0];
        bool last = (c->txLast == 0);
        c->txFifo[0] = c->txFifo[1]; c->txFifo[1] = c->txFifo[2];
        c->txCount--;
        if (c->txLast != 0xFF) { if (c->txLast == 0) c->txLast = 0xFF; else c->txLast--; }
        if (c->txLen < MC6854_MAX_FRAME) c->txBuf[c->txLen++] = b;
        c->txBytes++;
        c->txNextUs = now + c->byteUs;
        if (last)
        {
            c->txClosing = 1;                         // closing flag on the line.
            c->txCloseUs = now + c->byteUs;
        }
        changed = true;
    }
    if (c->txClosing && now >= c->txCloseUs && !(c->cr1 & MC6854_CR1_TXRS))
    {
        c->txClosing = 0;
        c->txFrames++;
        c->txFrameDone = 1;
        mc6854_trace(c, MC6854_TR_TXFRAME, c->txBuf[0], c->txLen);
        c->host->txFrame(c->host->ctx, c->txBuf, c->txLen);
        c->txLen = 0;
        changed = true;
    }
    if (c->txReadyPending && now >= c->txReadyUs)
    {
        c->txReadyPending = 0;                        // the opening flag has gone: TDRA may rise now.
        changed = true;
    }
    if (changed)
        adlc_update(c);
}

uint8_t __not_in_flash_func(mc6854_read)(t_MC6854 *c, uint8_t reg)
{
    switch (reg & 3)
    {
        case MC6854_REG_CR1_SR1:
        {
            uint8_t sr = adlc_sr1(c);
            mc6854_trace(c, MC6854_TR_SR1, sr, 1);
            return (sr);
        }
        case MC6854_REG_CR2_SR2:
        {
            uint8_t sr = adlc_sr2(c);
            mc6854_trace(c, MC6854_TR_SR2, sr, 1);
            return (sr);
        }
        default:
        {
            // RX FIFO: pop the head (both register 2 and 3 read the FIFO).
            uint8_t v = 0;
            if (c->rxCount)
            {
                v = c->rxFifo[0];
                c->rxFifo[0] = c->rxFifo[1]; c->rxAp[0] = c->rxAp[1]; c->rxFv[0] = c->rxFv[1];
                c->rxFifo[1] = c->rxFifo[2]; c->rxAp[1] = c->rxAp[2]; c->rxFv[1] = c->rxFv[2];
                c->rxCount--;
                c->lastRxReadUs = adlc_now(c);
                mc6854_trace(c, MC6854_TR_RXBYTE, v, c->rxCount);
                adlc_update(c);
            }
            return (v);
        }
    }
}

void __not_in_flash_func(mc6854_write)(t_MC6854 *c, uint8_t reg, uint8_t v)
{
    switch (reg & 3)
    {
        case MC6854_REG_CR1_SR1:
            mc6854_trace(c, MC6854_TR_CR1, v, 0);
            if ((v & MC6854_CR1_RXRS) && !(c->cr1 & MC6854_CR1_RXRS)) adlc_rxClear(c);
            if ((v & MC6854_CR1_TXRS) && !(c->cr1 & MC6854_CR1_TXRS)) adlc_txClear(c);
            if (v & MC6854_CR1_DISC) adlc_rxClear(c);  // discontinue: abandon the frame being received.
            c->cr1 = (uint8_t) (v & ~MC6854_CR1_DISC);  // self-clearing.
            if (c->cr1 & MC6854_CR1_RXRS) adlc_rxClear(c);
            if (c->cr1 & MC6854_CR1_TXRS) adlc_txClear(c);
            break;
        case MC6854_REG_CR2_SR2:
            if (c->cr1 & MC6854_CR1_AC)
            {
                c->cr3 = v;
                mc6854_trace(c, MC6854_TR_CR3, v, 0);
                break;
            }
            mc6854_trace(c, MC6854_TR_CR2, v, 0);
            if (v & MC6854_CR2_CLRRX)
            {
                c->fv = 0; c->overrun = 0; c->fd = 0;
                c->idleEvent = 0;                     // the stored idle (and its interrupt) clear; the detector level stays while the line is quiet.
            }
            if (v & MC6854_CR2_CLRTX) { c->txFrameDone = 0; c->txUnderrun = 0; }
            if (v & MC6854_CR2_TXLAST)
            {
                if (c->txCount) c->txLast = (uint8_t) (c->txCount - 1u);   // the byte loaded last ends the frame.
            }
            if ((v & MC6854_CR2_RTS) && !(c->cr2 & MC6854_CR2_RTS))
            {
                // RTS raised: the transmitter sends the opening flag before it asks for data. A real ROM
                // relies on this gap (it stores its interrupt continuation AFTER enabling TIE).
                c->txReadyUs = adlc_now(c) + c->byteUs;
                c->txReadyPending = 1;
            }
            c->cr2 = (uint8_t) (v & ~(MC6854_CR2_CLRRX | MC6854_CR2_CLRTX | MC6854_CR2_TXLAST));   // self-clearing bits.
            break;
        case MC6854_REG_FIFO:
        case MC6854_REG_FIFO_LAST:
            if ((reg & 3) == MC6854_REG_FIFO_LAST && (c->cr1 & MC6854_CR1_AC))
            {
                c->cr4 = v;
                mc6854_trace(c, MC6854_TR_CR4, v, 0);
                break;
            }
            if (c->cr1 & MC6854_CR1_TXRS)
                break;                                // transmitter in reset: ignored.
            if (c->txCount < 3)
            {
                if (c->txCount == 0) c->txNextUs = adlc_now(c) + c->byteUs;
                c->lastTxWriteUs = adlc_now(c);
                c->txFifo[c->txCount] = v;
                if ((reg & 3) == MC6854_REG_FIFO_LAST) c->txLast = c->txCount;
                c->txCount++;
                mc6854_trace(c, MC6854_TR_TXBYTE, v, (uint16_t) (((reg & 3) == MC6854_REG_FIFO_LAST) ? 0x100 : 0));
            }
            break;
        default:
            break;
    }
    adlc_update2(c, false);                           // a control write changes what is visible/enabled, never an event.
}
