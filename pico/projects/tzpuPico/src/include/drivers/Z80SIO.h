/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80SIO.h
// Created:         Jul 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Z80 SIO (Serial Input/Output) chip emulation.
//                  A reusable, instance-based register-accurate model of the Zilog Z80 SIO used by the
//                  Sharp MZ-8BIO3 and MZ-1E24 dual RS-232C interface cards. It models both channels
//                  (A and B), the full WR0-WR7 / RR0-RR2 register set, the WR0 register-pointer and
//                  command protocol, per-channel Tx/Rx byte streams (SPSC rings that bridge the Z80
//                  emulation core to the USB CDC service), and Z80 mode-2 vectored interrupts with a
//                  status-affects-vector and IEI/IEO in-service daisy chain.
//
//                  The module is deliberately free of any USB or CPU dependency: it exposes ring
//                  push/pop helpers for the USB side and drives an abstract "/INT line" (a volatile
//                  bool pointer) for the interrupt side, so it can be reused/tested standalone.
// Credits:         Register model cross-referenced against the Zilog Z80 SIO Technical Manual and the
//                  existing QDDrive.c Z80 SIO/2 emulation, plus the MZ-8BIO3/MZ-1E24 service manuals.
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

#ifndef Z80SIO_H
#define Z80SIO_H

#include <stdint.h>
#include <stdbool.h>

// Channel selectors.
#define SIO_CH_A            0
#define SIO_CH_B            1

// RR0 status register bit definitions (returned to the Z80 on a control-port read with pointer 0).
#define SIO_RR0_RX_AVAIL    0x01   // D0 - Receive character available.
#define SIO_RR0_INT_PENDING 0x02   // D1 - Interrupt pending (channel A only).
#define SIO_RR0_TX_EMPTY    0x04   // D2 - Transmit buffer empty.
#define SIO_RR0_DCD         0x08   // D3 - Data Carrier Detect (modem input, latched).
#define SIO_RR0_SYNC_HUNT   0x10   // D4 - Sync/Hunt (unused in async).
#define SIO_RR0_CTS         0x20   // D5 - Clear To Send (modem input, latched).
#define SIO_RR0_TX_UNDERRUN 0x40   // D6 - Tx underrun / End Of Message.
#define SIO_RR0_BREAK       0x80   // D7 - Break/Abort detected.

// RR1 special-receive-condition register bit definitions.
#define SIO_RR1_ALL_SENT    0x01   // D0 - All characters transmitted (Tx fully drained).
#define SIO_RR1_PARITY_ERR  0x10   // D4 - Parity error.
#define SIO_RR1_RX_OVERRUN  0x20   // D5 - Receive overrun error.
#define SIO_RR1_FRAMING_ERR 0x40   // D6 - CRC / framing error.

// WR0 command codes (bits D5:D3).
#define SIO_CMD_NULL          0
#define SIO_CMD_SEND_ABORT    1
#define SIO_CMD_RESET_EXT_INT 2    // Reset External/Status interrupts.
#define SIO_CMD_CHAN_RESET    3    // Channel reset.
#define SIO_CMD_ENA_RX_INT    4    // Enable interrupt on next Rx character.
#define SIO_CMD_RESET_TX_INT  5    // Reset Tx interrupt pending.
#define SIO_CMD_ERROR_RESET   6    // Error reset (clears RR1 error bits).
#define SIO_CMD_RETURN_INT    7    // Return from interrupt (reset highest IUS, channel A).

// SPSC byte ring shared between the Z80 core (core 1) and the USB service (core 0). One producer and
// one consumer only, so no lock is required — head/tail are volatile and updated by a single side each.
// Size MUST be a power of two.
#define SIO_RING_SIZE       1024
#define SIO_RING_MASK       (SIO_RING_SIZE - 1)
typedef struct
{
    volatile uint16_t head;                  // Producer write index.
    volatile uint16_t tail;                  // Consumer read index.
    uint8_t           buf[SIO_RING_SIZE];    // Byte storage.
} t_sioRing;

// One Z80 SIO channel (an exact register-level replica).
typedef struct
{
    uint8_t  pointer;                        // WR0 register-select pointer (0-7).
    uint8_t  wr[8];                          // Write registers WR0-WR7.
    uint8_t  rr[3];                          // Read registers RR0-RR2.

    // Modem input state (asserted over USB so WR3/WR5 auto-enables never block Tx/Rx).
    bool     dcd;                            // Data Carrier Detect input level.
    bool     cts;                            // Clear To Send input level.

    // Interrupt condition latches.
    bool     txIntPending;                   // Tx-buffer-empty interrupt latched.
    bool     rxFirstArmed;                   // "interrupt on next Rx char" re-arm flag (first-char mode).
    bool     statusIntPending;               // External/status-change interrupt latched.
    bool     specialRxPending;               // Special-receive-condition (error) interrupt latched.

    // Streams.
    t_sioRing txRing;                        // Z80 Tx (core 1 producer) -> USB out (core 0 consumer).
    t_sioRing rxRing;                        // USB in (core 0 producer) -> Z80 Rx (core 1 consumer).
    uint8_t   lastRxByte;                    // Last byte returned on a data read (for reads when empty).
} t_sioChan;

// A whole Z80 SIO device (two channels + shared interrupt logic).
#define SIO_IUS_DEPTH       4                // In-service nesting depth (daisy chain).
typedef struct
{
    t_sioChan      ch[2];                    // [0] = channel A, [1] = channel B.
    int8_t         iusStack[SIO_IUS_DEPTH];  // In-service priority ranks (stack; top = highest in service).
    uint8_t        iusSp;                    // In-service stack pointer (0 = none in service).
    volatile bool *intLine;                  // Abstract /INT output — SIO writes the asserted level here.
    uint8_t        mode;                     // Cosmetic BI/ST connector mode (recorded, no functional effect).
} t_Z80SIO;

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------

// Lifecycle. intLine may be NULL if interrupts are not wired.
void    Z80SIO_init(t_Z80SIO *sio, volatile bool *intLine, uint8_t mode);
void    Z80SIO_reset(t_Z80SIO *sio);

// Z80 I/O port access. offset is the low two address bits: 0=data A, 1=ctrl A, 2=data B, 3=ctrl B.
uint8_t Z80SIO_read(t_Z80SIO *sio, uint8_t offset);
void    Z80SIO_write(t_Z80SIO *sio, uint8_t offset, uint8_t data);

// USB-side stream access (called from the USB service on core 0).
bool    Z80SIO_rxPush(t_Z80SIO *sio, uint8_t chIdx, uint8_t byte);   // Host -> SIO Rx. false if ring full (overrun).
bool    Z80SIO_txPop(t_Z80SIO *sio, uint8_t chIdx, uint8_t *byte);   // SIO Tx -> host. false if nothing to send.
bool    Z80SIO_txHasData(t_Z80SIO *sio, uint8_t chIdx);
bool    Z80SIO_rxHasSpace(t_Z80SIO *sio, uint8_t chIdx);            // true if the Rx ring can accept a byte.
void    Z80SIO_setModem(t_Z80SIO *sio, uint8_t chIdx, bool dcd, bool cts);

// Interrupt (software daisy chain) — used by the driver's Z80CPU software-interrupt hooks.
uint8_t Z80SIO_intAck(t_Z80SIO *sio);   // INTA: latch highest pending under service, return its vector.
void    Z80SIO_intReti(t_Z80SIO *sio);  // RETI / Return-From-Int: pop highest IUS, re-evaluate /INT.
void    Z80SIO_updateInt(t_Z80SIO *sio);// Recompute the /INT line level (writes *intLine).

#endif  // Z80SIO_H
