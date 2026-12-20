// -----------------------------------------------------------------------
// Name:            PPI8255.h
// Created:         April 2026
// Author(s):       Philip Smart
// Description:     Intel 8255 Programmable Peripheral Interface emulation.
//                  Standalone module usable by any Sharp MZ series driver.
//
//                  Supports:
//                    - Mode 0 (simple I/O) for all ports
//                    - Modes 1 & 2 (strobed/bidirectional) — stubbed
//                    - Bit Set/Reset (BSR) for Port C
//                    - Independent direction control for PA, PB, PCU, PCL
//                    - Per-bit callbacks for output changes
//                    - Per-port input injection for reads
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

#ifndef PPI8255_H
#define PPI8255_H

#include <stdint.h>
#include <stdbool.h>

// Port identifiers.
typedef enum
{
    PPI_PORT_A  = 0,
    PPI_PORT_B  = 1,
    PPI_PORT_C  = 2,
    PPI_CONTROL = 3
} t_PPIPort;

// Callback for output changes.
// port  = PPI_PORT_A / B / C
// value = new 8-bit output value for the port
// bit   = specific bit that changed (0-7), or -1 if full-port write
// state = bit value (0 or 1) for BSR, or -1 for full-port write
// ctx   = user context pointer registered at init time
typedef void (*t_PPIOutputCallback)(t_PPIPort port, uint8_t value, int bit, int state, void *ctx);

// Callback for input reads.
// port  = PPI_PORT_A / B / C
// ctx   = user context pointer
// Returns the 8-bit value to present on the port.
typedef uint8_t (*t_PPIInputCallback)(t_PPIPort port, void *ctx);

// PPI context — one instance per emulated 8255.
typedef struct
{
    // Latched output values.
    uint8_t         portA;
    uint8_t         portB;
    uint8_t         portC;

    // Control word (last I/O mode control word written with D7=1).
    uint8_t         controlWord;

    // Direction flags derived from control word.
    // true = input, false = output.
    bool            portAInput;         // Port A direction.
    bool            portBInput;         // Port B direction.
    bool            portCUpperInput;    // PC7-PC4 direction.
    bool            portCLowerInput;    // PC3-PC0 direction.

    // Group modes (from control word).
    uint8_t         groupAMode;         // 0, 1, or 2.
    uint8_t         groupBMode;         // 0 or 1.

    // Callbacks.
    t_PPIOutputCallback outputCallback; // Called when an output port changes.
    t_PPIInputCallback  inputCallbackA; // Called when Port A is read (if input).
    t_PPIInputCallback  inputCallbackB; // Called when Port B is read (if input).
    t_PPIInputCallback  inputCallbackC; // Called when Port C is read (if input).
    void               *callbackCtx;    // User context passed to all callbacks.

    bool            initialized;
} t_PPI8255;

// -----------------------------------------------------------------------
// API
// -----------------------------------------------------------------------

// Initialise a PPI context.  All ports default to Mode 0 input, values = 0.
void PPI8255_init(t_PPI8255 *ppi);

// Reset a PPI context.  Clears all ports and sets Mode 0 all-input.
void PPI8255_reset(t_PPI8255 *ppi);

// Register the output callback (called whenever an output port value changes).
void PPI8255_setOutputCallback(t_PPI8255 *ppi, t_PPIOutputCallback cb, void *ctx);

// Register per-port input callbacks (called when a port configured as input is read).
void PPI8255_setInputCallback(t_PPI8255 *ppi, t_PPIPort port, t_PPIInputCallback cb);

// I/O handler.  port = 0 (PA), 1 (PB), 2 (PC), 3 (Control).
// read = true for read, false for write.  data = byte written (ignored on read).
// Returns the byte read (or 0 for writes).
uint8_t PPI8255_IO(t_PPI8255 *ppi, bool read, uint8_t port, uint8_t data);

// Inject a value into an input port (for use by the driver to provide external state).
// Only affects ports configured as input.  For Port C, the value is masked by
// the input bits (upper/lower nibble direction).
void PPI8255_injectInput(t_PPI8255 *ppi, t_PPIPort port, uint8_t value);

// Read the current output latch value of a port (for use by the driver to
// query what the Z80 last wrote).  For Port C, returns the combined
// output bits with input bits masked to 0.
uint8_t PPI8255_getOutput(t_PPI8255 *ppi, t_PPIPort port);

// Read the current state of a specific Port C bit (0-7).
// Returns the output latch bit for output-direction bits, or the injected
// input bit for input-direction bits.
uint8_t PPI8255_getPortCBit(t_PPI8255 *ppi, uint8_t bit);

#endif // PPI8255_H
