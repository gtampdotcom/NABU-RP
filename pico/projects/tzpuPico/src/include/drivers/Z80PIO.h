/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80PIO.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Zilog Z80 PIO (Z8420) parallel I/O emulation.
//                  Two 8 bit ports with the four operating modes: 0 output, 1 input, 2 bidirectional
//                  (port A only) and 3 control. Models the control word state machine, the I/O select
//                  mask, the interrupt mask with its AND/OR and active-level rules, the handshake lines
//                  and mode 2 vectored interrupts.
//
//                  Free of any CPU or config dependency - the port pins, the handshake outputs and the
//                  interrupt line are driven through callbacks.
// Credits:         Zilog Z80 PIO User Manual UM008101, programming p188, timing p196.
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

#ifndef Z80PIO_H
#define Z80PIO_H

#include <stdint.h>
#include <stdbool.h>

#define PIO_PORT_A          0
#define PIO_PORT_B          1

// Operating modes (mode word D7:D6).
#define PIO_MODE_OUTPUT     0
#define PIO_MODE_INPUT      1
#define PIO_MODE_BIDIR      2
#define PIO_MODE_CONTROL    3

// What the port expects as its next control word.
enum { PIO_EXPECT_NONE = 0, PIO_EXPECT_IOSELECT, PIO_EXPECT_INTMASK };

typedef struct
{
    uint8_t  mode;              // PIO_MODE_*.
    uint8_t  outReg;            // Output register.
    uint8_t  inReg;             // Input register (level presented by the outside world).
    uint8_t  ioSelect;          // Mode 3 I/O select: 1 = that line is an INPUT.
    uint8_t  intCtrl;           // Interrupt control word (D7 enable, D6 AND/OR, D5 high/low).
    uint8_t  intMask;           // Interrupt mask: only lines whose mask bit is 0 are monitored.
    uint8_t  expect;            // PIO_EXPECT_*.
    uint8_t  vector;
    bool     intPending;
    bool     rdy;               // Handshake ready output level.
    bool     strobe;            // Last seen strobe input level (the RISING edge is significant).
    bool     mode3Prev;         // Previous result of the mode 3 logical equation (false->true only).
} t_pioPort;

// Callbacks: portOut() publishes the driven level of a port's pins, rdyChanged() its handshake output.
typedef struct
{
    void (*portOut)(void *ctx, uint8_t port, uint8_t value, uint8_t outputMask);
    void (*rdyChanged)(void *ctx, uint8_t port, bool level);
    void (*intChanged)(void *ctx, bool asserted, uint8_t vector);
} t_pioHooks;

typedef struct
{
    t_pioPort         port[2];
    bool              inService;
    int8_t            intPort;      // Port whose interrupt is pending/in service, -1 = none.
    const t_pioHooks *hooks;
    void             *hookCtx;
} t_Z80PIO;

// ---------------------------------------------------------------------------------------------------
// Public API.  'sel' is the two low address bits of the decode: bit0 = data/control, bit1 = port.
// ---------------------------------------------------------------------------------------------------
void    Z80PIO_init(t_Z80PIO *pio, const t_pioHooks *hooks, void *hookCtx);
void    Z80PIO_reset(t_Z80PIO *pio);

uint8_t Z80PIO_readData(t_Z80PIO *pio, uint8_t port);
void    Z80PIO_writeData(t_Z80PIO *pio, uint8_t port, uint8_t data);
uint8_t Z80PIO_readControl(t_Z80PIO *pio, uint8_t port);
void    Z80PIO_writeControl(t_Z80PIO *pio, uint8_t port, uint8_t data);

// External world drives one port pin (bit) or a whole port.
void    Z80PIO_setInputBit(t_Z80PIO *pio, uint8_t port, uint8_t bit, bool level);
void    Z80PIO_setInputPort(t_Z80PIO *pio, uint8_t port, uint8_t value);

// Strobe input; the rising edge latches and may interrupt.
void    Z80PIO_setStrobe(t_Z80PIO *pio, uint8_t port, bool level);

// The mask of lines this port currently drives as outputs.
uint8_t Z80PIO_outputMask(t_Z80PIO *pio, uint8_t port);

// Interrupt daisy chain hooks.
uint8_t Z80PIO_intAck(t_Z80PIO *pio);
void    Z80PIO_intReti(t_Z80PIO *pio);

#endif  // Z80PIO_H
