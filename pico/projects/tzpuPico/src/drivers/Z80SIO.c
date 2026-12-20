/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80SIO.c
// Created:         Jul 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Z80 SIO (Serial Input/Output) chip emulation.
//                  Register-accurate, instance-based model of the Zilog Z80 SIO. See Z80SIO.h for a
//                  full description. Used by the MZ-8BIO3 and MZ-1E24 dual RS-232C interface cards.
//
//                  Port model (per the MZ-8BIO3/MZ-1E24 service manuals and diagnostic listing):
//                    offset 0 : channel A data   (read = Rx, write = Tx)
//                    offset 1 : channel A control (read = RRn, write = WRn / command)
//                    offset 2 : channel B data
//                    offset 3 : channel B control
//                  The real cards decode these at Z80 ports B0-B3H (A0=data/cmd, A1=channel).
//
// Credits:         Zilog Z80 SIO Technical Manual; QDDrive.c (existing Z80 SIO/2 emulation).
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jul 2026 v1.0 - Initial write.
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
#include "pico/stdlib.h"      // Provides __not_in_flash_func (via pico.h) — do not include pico/platform.h directly.
#include "drivers/Z80SIO.h"

// ---------------------------------------------------------------------------------------------------
// SPSC ring helpers. One producer + one consumer per ring, so no locking is needed; head/tail are
// volatile. We keep one slot empty to distinguish full from empty.
// ---------------------------------------------------------------------------------------------------
static inline bool sioRingEmpty(const t_sioRing *r)
{
    return (r->head == r->tail);
}

static inline bool sioRingHasSpace(const t_sioRing *r)
{
    return (((r->head + 1) & SIO_RING_MASK) != r->tail);
}

// Producer side.
static inline bool sioRingPush(t_sioRing *r, uint8_t b)
{
    uint16_t next = (r->head + 1) & SIO_RING_MASK;
    if (next == r->tail)
        return (false);                      // Full.
    r->buf[r->head] = b;
    r->head = next;
    return (true);
}

// Consumer side.
static inline bool sioRingPop(t_sioRing *r, uint8_t *b)
{
    if (r->head == r->tail)
        return (false);                      // Empty.
    *b = r->buf[r->tail];
    r->tail = (r->tail + 1) & SIO_RING_MASK;
    return (true);
}

// ---------------------------------------------------------------------------------------------------
// Interrupt priority table. The Z80 SIO daisy-chains its eight internal sources; channel A outranks
// channel B, and within a channel: Special-Rx > Rx-char > Tx-empty > Ext/Status. rank 0 = highest.
// vcode is the 3-bit status-affects-vector code substituted into vector bits D3:D1 when WR1[B] D2 = 1.
// ---------------------------------------------------------------------------------------------------
enum { SIO_SRC_SPECIAL_RX = 0, SIO_SRC_RX, SIO_SRC_TX, SIO_SRC_EXT };
typedef struct
{
    uint8_t channel;                         // 0 = A, 1 = B.
    uint8_t type;                            // SIO_SRC_*.
    uint8_t vcode;                           // Status-affects-vector code.
} t_sioIntSrc;

static const t_sioIntSrc sioIntTable[8] =
{
    { SIO_CH_A, SIO_SRC_SPECIAL_RX, 7 },     // rank 0 - highest priority.
    { SIO_CH_A, SIO_SRC_RX,         6 },     // rank 1.
    { SIO_CH_A, SIO_SRC_TX,         4 },     // rank 2.
    { SIO_CH_A, SIO_SRC_EXT,        5 },     // rank 3.
    { SIO_CH_B, SIO_SRC_SPECIAL_RX, 3 },     // rank 4.
    { SIO_CH_B, SIO_SRC_RX,         2 },     // rank 5.
    { SIO_CH_B, SIO_SRC_TX,         0 },     // rank 6.
    { SIO_CH_B, SIO_SRC_EXT,        1 },     // rank 7 - lowest priority.
};

// True if the given interrupt source currently has an enabled, present condition.
static bool sioSrcActive(t_Z80SIO *sio, uint8_t rank)
{
    const t_sioIntSrc *s  = &sioIntTable[rank];
    t_sioChan         *ch = &sio->ch[s->channel];
    uint8_t            wr1 = ch->wr[1];

    switch (s->type)
    {
    case SIO_SRC_SPECIAL_RX:
        // Special-receive-condition interrupts are enabled whenever any Rx interrupt mode is active
        // (WR1 D4:D3 != 00). They fire on a latched error (parity/overrun/framing).
        return (ch->specialRxPending && (wr1 & 0x18) != 0);

    case SIO_SRC_RX:
    {
        bool rxEnabled = (wr1 & 0x18) != 0;                    // WR1 D4:D3 - Rx interrupt mode.
        bool firstOnly = (wr1 & 0x18) == 0x08;                // 01 = interrupt on first Rx char only.
        if (!rxEnabled || sioRingEmpty(&ch->rxRing))
            return (false);
        if (firstOnly && !ch->rxFirstArmed)
            return (false);
        return (true);
    }

    case SIO_SRC_TX:
        return (ch->txIntPending && (wr1 & 0x02) != 0);       // WR1 D1 - Tx interrupt enable.

    case SIO_SRC_EXT:
        return (ch->statusIntPending && (wr1 & 0x01) != 0);   // WR1 D0 - Ext/Status interrupt enable.
    }
    return (false);
}

// Find the highest-priority (lowest rank) source that is active AND higher priority than anything
// currently under service. Returns -1 if none can interrupt right now.
static int sioHighestPending(t_Z80SIO *sio)
{
    int8_t highestInService = (sio->iusSp > 0) ? sio->iusStack[sio->iusSp - 1] : 127;
    for (int rank = 0; rank < 8; rank++)
    {
        if (rank >= highestInService)
            break;                            // No source of equal/lower priority may interrupt.
        if (sioSrcActive(sio, rank))
            return (rank);
    }
    return (-1);
}

// Recompute the /INT output line from the current pending/enabled/in-service state. This is called
// from BOTH cores (Core 1 on register access, Core 0 on ring push/pop), so it only writes the single
// volatile bool /INT line (atomic on ARM). The RR0 D1 "interrupt pending" status bit is derived from
// this line by sioUpdateStatus on the Core-1 control-read path, avoiding a cross-core RMW on RR0.
void __not_in_flash_func(Z80SIO_updateInt)(t_Z80SIO *sio)
{
    bool assert = (sioHighestPending(sio) >= 0);
    if (sio->intLine != NULL)
        *sio->intLine = assert;
}

// ---------------------------------------------------------------------------------------------------
// Status register refresh — recompute RR0/RR1 live bits from ring + latch state before a control read.
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(sioUpdateStatus)(t_Z80SIO *sio, t_sioChan *ch)
{
    uint8_t rr0 = ch->rr[0];

    // D0 - Rx character available.
    if (!sioRingEmpty(&ch->rxRing))
        rr0 |= SIO_RR0_RX_AVAIL;
    else
        rr0 &= ~SIO_RR0_RX_AVAIL;

    // D2 - Tx buffer empty (we can accept another byte).
    if (sioRingHasSpace(&ch->txRing))
        rr0 |= SIO_RR0_TX_EMPTY;
    else
        rr0 &= ~SIO_RR0_TX_EMPTY;

    // D3/D5 - DCD / CTS modem inputs (latched level).
    if (ch->dcd) rr0 |= SIO_RR0_DCD; else rr0 &= ~SIO_RR0_DCD;
    if (ch->cts) rr0 |= SIO_RR0_CTS; else rr0 &= ~SIO_RR0_CTS;

    // D1 - Interrupt Pending (reported in channel A only), derived from the /INT line. Computed here
    // on the Core-1 read path so RR0 is only ever written by Core 1.
    if (ch == &sio->ch[SIO_CH_A])
    {
        if (sio->intLine != NULL && *sio->intLine)
            rr0 |= SIO_RR0_INT_PENDING;
        else
            rr0 &= ~SIO_RR0_INT_PENDING;
    }

    ch->rr[0] = rr0;

    // RR1 D0 - All Sent (Tx fully drained). Error bits (D4-D6) are latched elsewhere.
    if (sioRingEmpty(&ch->txRing))
        ch->rr[1] |= SIO_RR1_ALL_SENT;
    else
        ch->rr[1] &= ~SIO_RR1_ALL_SENT;
}

// ---------------------------------------------------------------------------------------------------
// Lifecycle.
// ---------------------------------------------------------------------------------------------------
static void sioResetChannel(t_sioChan *ch)
{
    memset(ch->wr, 0, sizeof(ch->wr));
    memset(ch->rr, 0, sizeof(ch->rr));
    ch->pointer          = 0;
    ch->txIntPending     = false;
    ch->rxFirstArmed     = false;
    ch->statusIntPending = false;
    ch->specialRxPending = false;
    ch->rxRing.head = ch->rxRing.tail = 0;
    ch->txRing.head = ch->txRing.tail = 0;
    ch->lastRxByte  = 0xFF;
    // Modem inputs asserted: over USB there is no real modem control, so keep DCD/CTS high otherwise
    // the WR3/WR5 auto-enable bits (set by the standard MZ init: WR3=0xE1) would block Rx and Tx.
    ch->dcd = true;
    ch->cts = true;
    // Power-on RR0 = Tx buffer empty + DCD + CTS = 0x2C (matches the persona's "SIO not present" stub).
    ch->rr[0] = SIO_RR0_TX_EMPTY | SIO_RR0_DCD | SIO_RR0_CTS;
    ch->rr[1] = SIO_RR1_ALL_SENT;
}

void Z80SIO_init(t_Z80SIO *sio, volatile bool *intLine, uint8_t mode)
{
    memset(sio, 0, sizeof(t_Z80SIO));
    sio->intLine = intLine;
    sio->mode    = mode;
    sio->iusSp   = 0;
    sioResetChannel(&sio->ch[SIO_CH_A]);
    sioResetChannel(&sio->ch[SIO_CH_B]);
    if (intLine != NULL)
        *intLine = false;
}

void Z80SIO_reset(t_Z80SIO *sio)
{
    sio->iusSp = 0;
    sioResetChannel(&sio->ch[SIO_CH_A]);
    sioResetChannel(&sio->ch[SIO_CH_B]);
    if (sio->intLine != NULL)
        *sio->intLine = false;
}

// ---------------------------------------------------------------------------------------------------
// Control-port write: the WR0 register-pointer / command protocol, then WRn side effects.
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(sioWriteControl)(t_Z80SIO *sio, uint8_t chIdx, uint8_t val)
{
    t_sioChan *ch = &sio->ch[chIdx];

    if (ch->pointer == 0)
    {
        uint8_t newPointer = val & 0x07;
        uint8_t cmd        = (val >> 3) & 0x07;
        uint8_t crcCmd     = (val >> 6) & 0x03;

        switch (cmd)
        {
        case SIO_CMD_RESET_EXT_INT:
            ch->statusIntPending = false;
            ch->rr[0] &= ~(SIO_RR0_BREAK | SIO_RR0_TX_UNDERRUN);
            break;

        case SIO_CMD_CHAN_RESET:
            sioResetChannel(ch);
            Z80SIO_updateInt(sio);
            return;                           // Pointer already 0; nothing further.

        case SIO_CMD_ENA_RX_INT:
            ch->rxFirstArmed = true;          // Re-arm "interrupt on next Rx char" (first-char mode).
            break;

        case SIO_CMD_RESET_TX_INT:
            ch->txIntPending = false;
            break;

        case SIO_CMD_ERROR_RESET:
            ch->specialRxPending = false;
            ch->rr[1] &= ~(SIO_RR1_PARITY_ERR | SIO_RR1_RX_OVERRUN | SIO_RR1_FRAMING_ERR);
            break;

        case SIO_CMD_RETURN_INT:
            // Return From Interrupt (channel A) - reset the highest in-service latch (EOI).
            if (sio->iusSp > 0)
                sio->iusSp--;
            break;

        default:
            break;
        }

        // WR0 D7:D6 - CRC reset codes. Code 3 = reset the Tx underrun/EOM latch.
        if (crcCmd == 3)
            ch->rr[0] &= ~SIO_RR0_TX_UNDERRUN;

        // Select the register for the following write (0 keeps WR0/command mode).
        ch->pointer = newPointer;
        Z80SIO_updateInt(sio);
        return;
    }

    // Second byte of a WR access — store into the selected register and act on it.
    uint8_t reg = ch->pointer;
    ch->wr[reg] = val;
    ch->pointer = 0;                          // Pointer auto-resets to 0 after any WRn access.

    switch (reg)
    {
    case 1:                                   // WR1 - interrupt enables / modes.
        // Changing enables may raise or drop /INT. If Tx int is (re)enabled while the buffer is
        // empty, prime a Tx-buffer-empty interrupt so an interrupt-driven output loop can start.
        if ((val & 0x02) && sioRingHasSpace(&ch->txRing))
            ch->txIntPending = true;
        if (!(val & 0x02))
            ch->txIntPending = false;
        break;

    case 2:                                   // WR2 (channel B) - interrupt vector base.
        if (chIdx == SIO_CH_B)
            sio->ch[SIO_CH_B].rr[2] = val;    // RR2 base value (unmodified until read w/ SAV).
        break;

    case 5:                                   // WR5 - Tx enable, RTS/DTR, break. (Cosmetic over USB.)
        break;

    default:
        break;                                // WR3/WR4/WR6/WR7 stored; no active USB-side effect.
    }

    Z80SIO_updateInt(sio);
}

// ---------------------------------------------------------------------------------------------------
// Control-port read: return RRn selected by the pointer, then auto-reset the pointer to 0.
// ---------------------------------------------------------------------------------------------------
static uint8_t __not_in_flash_func(sioReadControl)(t_Z80SIO *sio, uint8_t chIdx)
{
    t_sioChan *ch  = &sio->ch[chIdx];
    uint8_t    reg = ch->pointer;
    uint8_t    value;

    sioUpdateStatus(sio, ch);
    Z80SIO_updateInt(sio);

    if (reg == 2)
    {
        // RR2 exists only in channel B and returns the vector, modified by status-affects-vector
        // (WR1[B] D2) to reflect the highest-priority pending interrupt.
        uint8_t vector = sio->ch[SIO_CH_B].rr[2];
        if (chIdx == SIO_CH_B && (sio->ch[SIO_CH_B].wr[1] & 0x04))
        {
            int rank = sioHighestPending(sio);
            if (rank < 0)
                rank = 7;                     // No pending: report lowest-priority code.
            vector = (vector & ~0x0E) | (uint8_t)(sioIntTable[rank].vcode << 1);
        }
        value = vector;
    }
    else
    {
        value = ch->rr[reg & 0x03];
    }

    ch->pointer = 0;
    return (value);
}

// ---------------------------------------------------------------------------------------------------
// Data-port read: pop a received byte, update Rx status/interrupt state.
// ---------------------------------------------------------------------------------------------------
static uint8_t __not_in_flash_func(sioReadData)(t_Z80SIO *sio, uint8_t chIdx)
{
    t_sioChan *ch = &sio->ch[chIdx];
    uint8_t    b;

    if (sioRingPop(&ch->rxRing, &b))
    {
        ch->lastRxByte  = b;
        ch->rxFirstArmed = false;             // First-char interrupt consumed.
        // Reading the data clears the pending Rx interrupt for this character; the next character
        // (if any) re-asserts it via Z80SIO_updateInt.
    }
    else
    {
        b = ch->lastRxByte;                   // Reading an empty buffer returns the last byte (as HW).
    }

    if (sioRingEmpty(&ch->rxRing))
        ch->rr[0] &= ~SIO_RR0_RX_AVAIL;

    Z80SIO_updateInt(sio);
    return (b);
}

// ---------------------------------------------------------------------------------------------------
// Data-port write: queue a byte for transmission over USB.
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(sioWriteData)(t_Z80SIO *sio, uint8_t chIdx, uint8_t data)
{
    t_sioChan *ch = &sio->ch[chIdx];

    // Loading the Tx buffer clears the Tx-buffer-empty interrupt until the byte is sent.
    ch->txIntPending = false;
    sioRingPush(&ch->txRing, data);           // If full, the byte is dropped (RR0 D2 already showed !empty).
    Z80SIO_updateInt(sio);
}

// ---------------------------------------------------------------------------------------------------
// Public port dispatch. offset: 0=data A, 1=ctrl A, 2=data B, 3=ctrl B.
// ---------------------------------------------------------------------------------------------------
uint8_t __not_in_flash_func(Z80SIO_read)(t_Z80SIO *sio, uint8_t offset)
{
    uint8_t chIdx = (offset >> 1) & 0x01;     // A1 selects the channel.
    if (offset & 0x01)
        return (sioReadControl(sio, chIdx));   // Control/status port.
    return (sioReadData(sio, chIdx));          // Data port.
}

void __not_in_flash_func(Z80SIO_write)(t_Z80SIO *sio, uint8_t offset, uint8_t data)
{
    uint8_t chIdx = (offset >> 1) & 0x01;
    if (offset & 0x01)
        sioWriteControl(sio, chIdx, data);
    else
        sioWriteData(sio, chIdx, data);
}

// ---------------------------------------------------------------------------------------------------
// USB-side stream access (core 0). These update the interrupt state so that a byte arriving from the
// host, or a byte finishing transmission, promptly asserts /INT to core 1.
// ---------------------------------------------------------------------------------------------------
bool __not_in_flash_func(Z80SIO_rxPush)(t_Z80SIO *sio, uint8_t chIdx, uint8_t byte)
{
    t_sioChan *ch = &sio->ch[chIdx & 0x01];
    if (!sioRingPush(&ch->rxRing, byte))
    {
        // Receiver overrun — the Z80 has not read fast enough. Latch the special-Rx error condition.
        ch->rr[1] |= SIO_RR1_RX_OVERRUN;
        ch->specialRxPending = true;
        Z80SIO_updateInt(sio);
        return (false);
    }
    Z80SIO_updateInt(sio);
    return (true);
}

bool __not_in_flash_func(Z80SIO_txPop)(t_Z80SIO *sio, uint8_t chIdx, uint8_t *byte)
{
    t_sioChan *ch = &sio->ch[chIdx & 0x01];
    if (!sioRingPop(&ch->txRing, byte))
        return (false);
    // The Tx buffer just made space — latch a Tx-buffer-empty interrupt (honoured only if enabled).
    ch->txIntPending = true;
    Z80SIO_updateInt(sio);
    return (true);
}

bool Z80SIO_txHasData(t_Z80SIO *sio, uint8_t chIdx)
{
    return (!sioRingEmpty(&sio->ch[chIdx & 0x01].txRing));
}

bool Z80SIO_rxHasSpace(t_Z80SIO *sio, uint8_t chIdx)
{
    return (sioRingHasSpace(&sio->ch[chIdx & 0x01].rxRing));
}

void Z80SIO_setModem(t_Z80SIO *sio, uint8_t chIdx, bool dcd, bool cts)
{
    t_sioChan *ch = &sio->ch[chIdx & 0x01];
    if (ch->dcd != dcd || ch->cts != cts)
    {
        ch->dcd = dcd;
        ch->cts = cts;
        ch->statusIntPending = true;          // A modem-input change is an external/status event.
        Z80SIO_updateInt(sio);
    }
}

// ---------------------------------------------------------------------------------------------------
// Interrupt acknowledge / return — the software daisy chain used by the Z80CPU interrupt hooks.
// ---------------------------------------------------------------------------------------------------
uint8_t __not_in_flash_func(Z80SIO_intAck)(t_Z80SIO *sio)
{
    int rank = sioHighestPending(sio);
    if (rank < 0)
    {
        // Spurious acknowledge — return the unmodified vector.
        return (sio->ch[SIO_CH_B].rr[2]);
    }

    // Latch this source under service (masks itself and all lower priorities until RETI).
    if (sio->iusSp < SIO_IUS_DEPTH)
        sio->iusStack[sio->iusSp++] = (int8_t) rank;

    uint8_t vector = sio->ch[SIO_CH_B].rr[2];
    if (sio->ch[SIO_CH_B].wr[1] & 0x04)       // Status Affects Vector (WR1[B] D2).
        vector = (vector & ~0x0E) | (uint8_t)(sioIntTable[rank].vcode << 1);

    // Acknowledging the first-char Rx interrupt consumes the "armed" state.
    if (sioIntTable[rank].type == SIO_SRC_RX)
        sio->ch[sioIntTable[rank].channel].rxFirstArmed = false;

    Z80SIO_updateInt(sio);
    return (vector);
}

void __not_in_flash_func(Z80SIO_intReti)(t_Z80SIO *sio)
{
    if (sio->iusSp > 0)
        sio->iusSp--;
    Z80SIO_updateInt(sio);
}
