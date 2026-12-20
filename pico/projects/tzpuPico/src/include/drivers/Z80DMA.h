/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80DMA.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Zilog Z80 DMA (Z8410) chip emulation.
//                  A reusable, instance-based, register-accurate model of the Z8410. The register model
//                  is deliberately free of any CPU, PIO or config dependency - all bus activity goes
//                  through an injected accessor table (t_dmaBus) so the module can be reused and unit
//                  tested standalone.
//
// Credits:         Modelled against the Zilog Z80 DMA User Manual UM008101 (register chapter p90, timing
//                  chapter p120, Tables 11-15) with the Z80 DMA Product Specification (Feb 80) Figures
//                  8a/8b and 13/14/15 as a second source. Cross-checked against the MAME derived Z80DMA
//                  in the Common Source Code Project; where the two disagree the manual is followed and
//                  the difference is noted inline (search for "MANUAL:").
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

#ifndef Z80DMA_H
#define Z80DMA_H

#include <stdint.h>
#include <stdbool.h>

// ---------------------------------------------------------------------------------------------------
// WR6 commands (UM008101 Figure 46).  NOTE: the command figure in both Zilog documents misprints several
// of these in its HEX column (C8 for CB, B7/B3 for 87/83, B8 for 8B and BB); the values below are
// recomputed from the authoritative bit columns and agree with the surrounding prose.
// ---------------------------------------------------------------------------------------------------
#define DMA_CMD_RESET                   0xC3
#define DMA_CMD_RESET_PORT_A_TIMING     0xC7
#define DMA_CMD_RESET_PORT_B_TIMING     0xCB
#define DMA_CMD_LOAD                    0xCF
#define DMA_CMD_CONTINUE                0xD3
#define DMA_CMD_DISABLE_INTERRUPTS      0xAF
#define DMA_CMD_ENABLE_INTERRUPTS       0xAB
#define DMA_CMD_RESET_AND_DISABLE_INTS  0xA3
#define DMA_CMD_ENABLE_AFTER_RETI       0xB7
#define DMA_CMD_READ_STATUS_BYTE        0xBF
#define DMA_CMD_REINIT_STATUS_BYTE      0x8B
#define DMA_CMD_INITIATE_READ_SEQUENCE  0xA7
#define DMA_CMD_FORCE_READY             0xB3
#define DMA_CMD_ENABLE_DMA              0x87
#define DMA_CMD_DISABLE_DMA             0x83
#define DMA_CMD_READ_MASK_FOLLOWS       0xBB

// Transfer class (WR0 D1:D0).
#define DMA_CLASS_UNUSED                0
#define DMA_CLASS_TRANSFER              1
#define DMA_CLASS_SEARCH                2
#define DMA_CLASS_SEARCH_TRANSFER       3

// Operating mode (WR4 D6:D5).
#define DMA_MODE_BYTE                   0
#define DMA_MODE_CONTINUOUS             1
#define DMA_MODE_BURST                  2

// Interrupt conditions, used to build the status-affects-vector code (UM008101 WR4 group).
#define DMA_INT_RDY                     0
#define DMA_INT_MATCH                   1
#define DMA_INT_END_OF_BLOCK            2

// Chip state, Table 13.  Reported by dbgsh; drives nothing on its own.
enum { DMA_STATE_DISABLED = 0, DMA_STATE_INACTIVE, DMA_STATE_SUSPENDED, DMA_STATE_ACTIVE };

// ---------------------------------------------------------------------------------------------------
// Injected bus accessors.  The DMA never touches the Z80 emulation directly.
// ---------------------------------------------------------------------------------------------------
typedef struct
{
    uint8_t (*readMem)  (void *ctx, uint16_t addr);
    void    (*writeMem) (void *ctx, uint16_t addr, uint8_t data);
    uint8_t (*readIO)   (void *ctx, uint16_t addr);
    void    (*writeIO)  (void *ctx, uint16_t addr, uint8_t data);
    void    (*busAcquire)(void *ctx);          // Assert /BUSACK, account acquisition time.
    void    (*busRelease)(void *ctx, bool byteMode);
    bool    (*hostBusRequested)(void *ctx);    // A real host /BUSRQ is pending - relinquish.
    void    (*addCycles)(void *ctx, int tStates);
    void    (*intChanged)(void *ctx, bool asserted, uint8_t vector);
} t_dmaBus;

// ---------------------------------------------------------------------------------------------------
// The device.  regs[group][index] mirrors the manual's register groups: index 0 is the base register
// byte of the group and 1..n are its associated (follow) registers.
// ---------------------------------------------------------------------------------------------------
#define DMA_FOLLOW_MAX      6

typedef struct
{
    uint8_t         regs[7][8];            // WR0..WR6 base bytes plus their associated registers.
    uint8_t         status;                // RR0 status byte.

    uint8_t         followReg[DMA_FOLLOW_MAX];  // Pending follow-byte destinations (group<<3 | index).
    uint8_t         followCount;
    uint8_t         followPtr;

    uint8_t         readBuf[7];            // Read sequence assembled from the read mask.
    uint8_t         readCount;
    uint8_t         readPtr;

    bool            enabled;               // Bus request logic enabled (WR3 D6 / commands 87,83).
    bool            forceReady;            // Internal Force Ready condition (command B3).
    bool            enableAfterReti;       // Command B7.
    bool            readyLine;             // Level of the RDY pin, already polarity-corrected.

    uint16_t        addrA;                 // Working address counters.
    uint16_t        addrB;
    int32_t         upcount;               // Byte counter.
    int32_t         blocklen;              // Effective block length for the transfer in progress.
    bool            dmaStop;               // Stopped on match / end of block, awaiting CONTINUE.
    bool            destLoadPending;       // LOAD arms the DESTINATION counter to load on its first
                                           // count.  Must be a latch, not "upcount == 0" - that is
                                           // true at the head of EVERY block, so a CONTINUE-driven
                                           // multi-block transfer would restart at the programmed
                                           // address each time and pile every block on one page.
    bool            busMaster;

    bool            reqIntr;               // Interrupt pending (IP).
    bool            inService;             // Interrupt under service (IUS).
    uint8_t         vector;                // Vector presented at INTA.

    uint32_t        pulseCounter;          // Bytes since the last Pulse output (INT/PULSE pin).

    uint32_t        maxBurst;              // Guard: bytes moved in one visit before yielding (0 = none).
    uint32_t        burstThrottled;        // Count of visits cut short by the guard, for diagnostics.

    uint8_t         state;                 // DMA_STATE_*, for diagnostics.
    const t_dmaBus *bus;
    void           *busCtx;
} t_Z80DMA;

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void    Z80DMA_init(t_Z80DMA *dma, const t_dmaBus *bus, void *busCtx);
void    Z80DMA_reset(t_Z80DMA *dma);

// Z80 port access.  The Z8410 decodes a single address, so there is no offset.
uint8_t Z80DMA_read(t_Z80DMA *dma);
void    Z80DMA_write(t_Z80DMA *dma, uint8_t data);

// RDY input level change (already corrected for WR5 D3 polarity by the caller).
void    Z80DMA_setReady(t_Z80DMA *dma, bool active);

// Run the transfer engine.  Safe to call at any time; returns immediately unless a transfer is due.
void    Z80DMA_run(t_Z80DMA *dma);

// Interrupt daisy chain hooks.
uint8_t Z80DMA_intAck(t_Z80DMA *dma);
void    Z80DMA_intReti(t_Z80DMA *dma);

// Diagnostics.
bool    Z80DMA_isReady(t_Z80DMA *dma);
uint8_t Z80DMA_statusByte(t_Z80DMA *dma);

#endif  // Z80DMA_H
