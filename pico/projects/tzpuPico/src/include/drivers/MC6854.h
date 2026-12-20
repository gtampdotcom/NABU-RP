/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MC6854.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Motorola MC6854 Advanced Data Link Controller (ADLC) - host-independent chip model,
//                  the Econet controller of the BBC Micro / Master (and the Acorn Archimedes podule).
//
//                  Modelled at FRAME level from the datasheet: the four registers (CR1/SR1, CR2 or
//                  CR3 / SR2, RX FIFO or TX FIFO continue, TX FIFO terminate or CR4), the control bits
//                  the Acorn network ROMs drive (RX/TX reset, RIE/TIE, discontinue, PSE, 1/2-byte
//                  transfer, flag/mark idle, FC/TDRA select, TX last data, clear RX/TX status, RTS,
//                  address control), the status bits they poll (RDA, S2RQ, FD, CTS, TDRA/FC, IRQ; AP,
//                  FV, inactive idle, abort, FCS error, DCD, overrun, RDA), the 3-byte receive and
//                  transmit FIFOs with their 1/2-byte transfer semantics, and the IRQ output (the BBC
//                  wires it to /NMI). Bits on the wire are not modelled: the host hands the chip whole
//                  received frames (which trickle into the RX FIFO at the line's byte rate) and
//                  collects whole transmitted frames (complete when the ROM marks the last byte).
//
//                  It is a DEVICE: the host supplies the frames, the clock (byte pacing), the line
//                  state (DCD = Econet clock present) and what to do with IRQ.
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
#ifndef MC6854_H
#define MC6854_H

#include <stdint.h>
#include <stdbool.h>

// Register numbers (RS1 RS0).
#define MC6854_REG_CR1_SR1   0
#define MC6854_REG_CR2_SR2   1   // CR3 when CR1.AC = 1 (writes); SR2 (reads).
#define MC6854_REG_FIFO      2   // RX FIFO (read) / TX FIFO continue (write).
#define MC6854_REG_FIFO_LAST 3   // TX FIFO terminate (write); CR4 when CR1.AC = 1.

// CR1 bits.
#define MC6854_CR1_AC       0x01  // address control: register 1/3 = CR3/CR4.
#define MC6854_CR1_RIE      0x02  // receiver interrupt enable.
#define MC6854_CR1_TIE      0x04  // transmitter interrupt enable.
#define MC6854_CR1_RDSR     0x08  // RX DMA mode (unused here).
#define MC6854_CR1_TDSR     0x10  // TX DMA mode (unused here).
#define MC6854_CR1_DISC     0x20  // RX frame discontinue.
#define MC6854_CR1_RXRS     0x40  // receiver reset.
#define MC6854_CR1_TXRS     0x80  // transmitter reset.
// CR2 bits.
#define MC6854_CR2_PSE      0x01  // prioritised status enable.
#define MC6854_CR2_2BYTE    0x02  // 2-byte transfer (RDA/TDRA need 2 bytes).
#define MC6854_CR2_FLAGIDLE 0x04  // flag (1) / mark (0) idle.
#define MC6854_CR2_FCTDRA   0x08  // SR1.6 = frame complete (1) / TDRA (0).
#define MC6854_CR2_TXLAST   0x10  // transmit last data (the byte just written ends the frame).
#define MC6854_CR2_CLRRX    0x20  // clear receiver status.
#define MC6854_CR2_CLRTX    0x40  // clear transmitter status.
#define MC6854_CR2_RTS      0x80  // request to send.
// SR1 bits.
#define MC6854_SR1_RDA      0x01
#define MC6854_SR1_S2RQ     0x02
#define MC6854_SR1_LOOP     0x04
#define MC6854_SR1_FD       0x08
#define MC6854_SR1_CTS      0x10  // /CTS inactive (1 = NOT clear to send).
#define MC6854_SR1_TXU      0x20
#define MC6854_SR1_TDRA     0x40  // or FC.
#define MC6854_SR1_IRQ      0x80
// SR2 bits.
#define MC6854_SR2_AP       0x01
#define MC6854_SR2_FV       0x02
#define MC6854_SR2_IDLE     0x04  // inactive idle received.
#define MC6854_SR2_ABORT    0x08
#define MC6854_SR2_ERR      0x10  // FCS error.
#define MC6854_SR2_DCD      0x20  // /DCD inactive: no carrier (no Econet clock).
#define MC6854_SR2_OVRN     0x40
#define MC6854_SR2_RDA      0x80

#define MC6854_MAX_FRAME 2048
#define MC6854_TRACE_SIZE 1024         // power of two.

// What the host provides. Every callback runs in the host's bus-handler/tick context (Core 1):
// RAM-resident, no printing.
typedef struct
{
    void    *ctx;
    void     (*txFrame)(void *ctx, const uint8_t *data, uint16_t len);   // a complete frame was transmitted.
    void     (*setIrq)(void *ctx, bool level);                            // IRQ pin level.
    bool     (*lineUp)(void *ctx);                                        // Econet clock present (DCD active).
    uint64_t (*nowUs)(void *ctx);
} t_MC6854Host;

typedef struct
{
    const t_MC6854Host *host;
    // Registers.
    uint8_t  cr1, cr2, cr3, cr4;
    // Receiver: the frame being delivered and the 3-byte FIFO (slot 0 = next byte the CPU reads).
    uint8_t  rxFrame[MC6854_MAX_FRAME];
    uint16_t rxLen, rxPos;             // frame queued for delivery; rxPos = next byte to move into the FIFO.
    uint8_t  rxActive;                 // a frame is being delivered (bytes still to enter the FIFO).
    uint8_t  rxFifo[3], rxAp[3], rxFv[3], rxCount;
    uint8_t  fv, ap, fd;               // sticky status until cleared (FV: last byte reached the read position).
    uint8_t  overrun;
    uint64_t rxNextUs;                 // when the next byte enters the FIFO.
    uint32_t byteUs;                   // line byte time (Econet 200kbit/s: 40us).
    // Inactive idle (datasheet): the SR2 bit is the OR of the idling DETECTOR (reflects the quiet line
    // until a 0 arrives) and the STORED event (set when 15 ones are first seen; it is what interrupts;
    // cleared by clear-RX-status). idleArmed/idleReUs time the detector: ~15 bit times of quiet.
    uint8_t  idleFlag, idleEvent, idleArmed;
    uint8_t  flagFill;                 // another station holds the line with flags (mid-handshake): no idle can be detected.
    uint64_t lastRxReadUs, lastTxWriteUs;   // the CPU's last FIFO access: data interrupts hold off briefly after it (see adlc_update2).
    uint64_t idleReUs;
    // Transmitter: the 3-byte FIFO drains at the line rate into the frame buffer; TX LAST ends the frame.
    uint8_t  txFifo[3], txCount, txLast;   // txLast = FIFO slot holding the frame's last byte, 0xFF = none.
    uint64_t txNextUs;
    uint64_t txReadyUs;                // TDRA may assert from here: RTS raised -> opening flag sent first.
    uint8_t  txReadyPending;
    uint8_t  txBuf[MC6854_MAX_FRAME];
    uint16_t txLen;
    uint8_t  txFrameDone;              // frame complete (FC) - cleared by clear-TX-status.
    uint8_t  txClosing;                // last byte has left the FIFO: the closing flag is on the line, FC follows at txCloseUs.
    uint64_t txCloseUs;
    uint8_t  txUnderrun;
    // Interrupt: the IRQ pin is a LEVEL (any enabled condition requesting service); the host's NMI is
    // the edge of that level, so a condition appearing while IRQ is already active adds no interrupt
    // - the ROMs poll SR1 before they leave the handler for exactly that reason.
    uint8_t  irq;                      // IRQ level = fired != 0.
    uint16_t causes;                   // conditions currently set (SR2 bits | SR1 TDRA/TXU/FD << 8).
    uint16_t fired;                    // conditions that raised a service request (set while enabled); each drops when its condition clears.
    // Statistics + trace ring (read by the host's reporting path).
    uint32_t rxFrames, txFrames, rxBytes, txBytes, irqs, drops;
    volatile uint16_t trHead, trTail;
    uint32_t trace[MC6854_TRACE_SIZE]; // [31:24] kind [23:16] a [15:0] b.
    volatile uint8_t trace_on;
} t_MC6854;

// Trace kinds.
enum { MC6854_TR_CR1 = 1, MC6854_TR_CR2, MC6854_TR_CR3, MC6854_TR_CR4, MC6854_TR_SR1, MC6854_TR_SR2, MC6854_TR_RXBYTE,
       MC6854_TR_TXBYTE, MC6854_TR_TXFRAME, MC6854_TR_RXFRAME, MC6854_TR_IRQ, MC6854_TR_RXDROP, MC6854_TR_IRQLVL };   // IRQLVL: a request joined while IRQ was already active (no new edge).

void    mc6854_init(t_MC6854 *c, const t_MC6854Host *host, uint32_t byteUs);
void    mc6854_reset(t_MC6854 *c);                         // /RESET.
uint8_t mc6854_read(t_MC6854 *c, uint8_t reg);             // reg = MC6854_REG_*.
void    mc6854_write(t_MC6854 *c, uint8_t reg, uint8_t v);
void    mc6854_tick(t_MC6854 *c);                          // byte pacing of the receiver (call often, sub-ms).
// Host -> chip: a frame arrives from the line. False when the receiver is busy with a previous frame
// (the host keeps it queued and retries), or in receiver reset (the frame is lost, as on the wire).
bool    mc6854_rxFrame(t_MC6854 *c, const uint8_t *data, uint16_t len);
bool    mc6854_rxIdle(t_MC6854 *c);                        // receiver has nothing queued or in the FIFO.
void    mc6854_rxFlush(t_MC6854 *c);                       // host withdraws a frame the CPU did not take (line went quiet); status untouched.
void    mc6854_rxDiscard(t_MC6854 *c);                     // a new frame arrives over bytes the CPU never read: FIFO lost (OVRN), FV released.
// Line state from the host: the remote station is flag-filling (Econet stations hold the line with
// flags between the frames of a handshake, so the sender's idle detector never fires mid-transfer).
// When flag fill ends with nothing received the idle shows ~15 bit times later - the ROMs read that
// as "no reply" (Station not present / not listening).
void    mc6854_setFlagFill(t_MC6854 *c, bool on);
void    mc6854_trace(t_MC6854 *c, uint8_t kind, uint8_t a, uint16_t b);

#endif // MC6854_H
