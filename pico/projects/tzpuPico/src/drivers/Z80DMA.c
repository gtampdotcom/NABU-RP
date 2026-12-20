/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80DMA.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Zilog Z80 DMA (Z8410) chip emulation.
//                  See Z80DMA.h for a full description and the source references.
//
//                  Seven places where the manual and the common emulator models disagree are marked
//                  "MANUAL:" below; in each case the manual is followed.
// Credits:         Zilog Z80 DMA User Manual UM008101; Z80 DMA Product Specification Feb 1980.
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
#include "pico/stdlib.h"      // Provides __not_in_flash_func (via pico.h).
#include "drivers/Z80DMA.h"

// ---------------------------------------------------------------------------------------------------
// Register accessors.  regs[group][index]: index 0 is the group's base register byte.
// A follow-byte destination is encoded as (group << 3) | index.
// ---------------------------------------------------------------------------------------------------
#define WR0                 dma->regs[0][0]
#define WR1                 dma->regs[1][0]
#define WR2                 dma->regs[2][0]
#define WR3                 dma->regs[3][0]
#define WR4                 dma->regs[4][0]
#define WR5                 dma->regs[5][0]
#define WR6                 dma->regs[6][0]

#define REG(g, i)           (((g) << 3) | (i))
#define PORTA_ADDR_L        REG(0, 1)
#define PORTA_ADDR_H        REG(0, 2)
#define BLOCKLEN_L          REG(0, 3)
#define BLOCKLEN_H          REG(0, 4)
#define PORTA_TIMING        REG(1, 1)
#define PORTB_TIMING        REG(2, 1)
#define MASK_BYTE           REG(3, 1)
#define MATCH_BYTE          REG(3, 2)
#define PORTB_ADDR_L        REG(4, 1)
#define PORTB_ADDR_H        REG(4, 2)
#define INTERRUPT_CTRL      REG(4, 3)
#define PULSE_CTRL          REG(4, 4)
#define INTERRUPT_VECTOR    REG(4, 5)
#define READ_MASK           REG(6, 1)

#define RVAL(r)             dma->regs[(r) >> 3][(r) & 7]

// Derived fields.
#define PORTA_ADDRESS       ((uint16_t)((RVAL(PORTA_ADDR_H) << 8) | RVAL(PORTA_ADDR_L)))
#define PORTB_ADDRESS       ((uint16_t)((RVAL(PORTB_ADDR_H) << 8) | RVAL(PORTB_ADDR_L)))
#define BLOCKLEN_PROG       ((uint16_t)((RVAL(BLOCKLEN_H) << 8) | RVAL(BLOCKLEN_L)))

#define TRANSFER_CLASS      (WR0 & 0x03)
#define PORTA_IS_SOURCE     ((WR0 >> 2) & 1)

#define PORTA_IS_IO         (((WR1 >> 3) & 1) != 0)
#define PORTB_IS_IO         (((WR2 >> 3) & 1) != 0)
#define PORTA_FIXED         ((((WR1 >> 4) & 3) & 2) == 2)
#define PORTB_FIXED         ((((WR2 >> 4) & 3) & 2) == 2)
#define PORTA_INC           ((WR1 & 0x10) != 0)
#define PORTB_INC           ((WR2 & 0x10) != 0)

#define STOP_ON_MATCH       ((WR3 >> 2) & 1)
#define INTERRUPT_ENABLE    (WR3 & 0x20)

#define OPERATING_MODE      ((WR4 >> 5) & 3)

#define READY_ACTIVE_HIGH   ((WR5 >> 3) & 1)
#define AUTO_RESTART        ((WR5 >> 5) & 1)

#define INT_ON_MATCH        (RVAL(INTERRUPT_CTRL) & 0x01)
#define INT_ON_END_OF_BLOCK (RVAL(INTERRUPT_CTRL) & 0x02)
#define INT_ON_READY        (RVAL(INTERRUPT_CTRL) & 0x40)
#define STATUS_AFFECTS_VEC  (RVAL(INTERRUPT_CTRL) & 0x20)
#define PULSE_GENERATED     (RVAL(INTERRUPT_CTRL) & 0x04)

// RR0 status bits.  Every condition bit is active LOW (0 = the condition has occurred).
// MANUAL NOTE: UM008101's prose says D1 "1 indicates an active Ready line", which contradicts Product
// Specification Figure 8a ("0 = READY ACTIVE") and every other bit in the same byte.  Figure 8a is
// followed here - see VIRTUAL_Z80DMA_DESIGN.md section 4.5.
#define STATUS_MATCH_SET    (dma->status &= ~0x10)
#define STATUS_MATCH_CLEAR  (dma->status |=  0x10)
#define STATUS_EOB_SET      (dma->status &= ~0x20)
#define STATUS_EOB_CLEAR    (dma->status |=  0x20)

// Standard Z80 CPU cycle timing: no strobe ends early (D7,D6,D3,D2 = 1) and D1:D0 = 11.
// MANUAL: RESET and the RESET PORT x TIMING commands "reinitialize Ports A and B to standard Z80 cycle
// timing" - the whole byte, not just the two cycle-length bits.
#define TIMING_STANDARD     0xCF

static void dmaUpdateInt(t_Z80DMA *dma);

// ---------------------------------------------------------------------------------------------------
// True when the DMA has an active Ready condition, from either the RDY pin or an internal Force Ready.
// ---------------------------------------------------------------------------------------------------
bool __not_in_flash_func(Z80DMA_isReady)(t_Z80DMA *dma)
{
    if (dma->forceReady)
        return (true);

    // The pin level is stored raw; WR5 D3 decides which level is "active".
    return (READY_ACTIVE_HIGH ? dma->readyLine : !dma->readyLine);
}

// Live status byte: the stored latches plus the two live conditions.
uint8_t __not_in_flash_func(Z80DMA_statusByte)(t_Z80DMA *dma)
{
    return (uint8_t)(dma->status | (Z80DMA_isReady(dma) ? 0 : 0x02) | (dma->reqIntr ? 0 : 0x08));
}

// ---------------------------------------------------------------------------------------------------
// Assemble the read sequence selected by the read mask.  Reads return the CURRENT counters, not the
// programmed values.
// ---------------------------------------------------------------------------------------------------
static void dmaUpdateReadBuffer(t_Z80DMA *dma)
{
    uint8_t mask = RVAL(READ_MASK);

    dma->readPtr = dma->readCount = 0;
    if (mask & 0x01) dma->readBuf[dma->readCount++] = Z80DMA_statusByte(dma);
    if (mask & 0x02) dma->readBuf[dma->readCount++] = (uint8_t)(dma->upcount & 0xff);
    if (mask & 0x04) dma->readBuf[dma->readCount++] = (uint8_t)((dma->upcount >> 8) & 0xff);
    if (mask & 0x08) dma->readBuf[dma->readCount++] = (uint8_t)(dma->addrA & 0xff);
    if (mask & 0x10) dma->readBuf[dma->readCount++] = (uint8_t)(dma->addrA >> 8);
    if (mask & 0x20) dma->readBuf[dma->readCount++] = (uint8_t)(dma->addrB & 0xff);
    if (mask & 0x40) dma->readBuf[dma->readCount++] = (uint8_t)(dma->addrB >> 8);
}

// ---------------------------------------------------------------------------------------------------
// Interrupt handling.  'level' is the condition code placed in vector bits D2:D1 when WR4's interrupt
// control byte has Status Affects Vector set.
// ---------------------------------------------------------------------------------------------------
static void dmaRequestInt(t_Z80DMA *dma, int level)
{
    if (dma->inService || !INTERRUPT_ENABLE)
        return;

    dma->reqIntr = true;
    dma->vector  = STATUS_AFFECTS_VEC
                 ? (uint8_t)((RVAL(INTERRUPT_VECTOR) & 0xf9) | ((level & 3) << 1))
                 : (uint8_t)RVAL(INTERRUPT_VECTOR);
    dmaUpdateInt(dma);
}

static void dmaUpdateInt(t_Z80DMA *dma)
{
    if (dma->bus && dma->bus->intChanged)
        dma->bus->intChanged(dma->busCtx, dma->reqIntr && !dma->inService, dma->vector);
}

uint8_t Z80DMA_intAck(t_Z80DMA *dma)
{
    if (dma->reqIntr)
    {
        dma->reqIntr   = false;
        dma->inService = true;
        dmaUpdateInt(dma);
    }
    return (dma->vector);
}

void Z80DMA_intReti(t_Z80DMA *dma)
{
    if (dma->inService)
    {
        dma->inService = false;
        dmaUpdateInt(dma);

        // MANUAL: "Enable after RETI" arms the DMA to request the bus only after a RETI has been seen.
        if (dma->enableAfterReti)
            Z80DMA_run(dma);
    }
}

// ---------------------------------------------------------------------------------------------------
// Lifecycle.
// ---------------------------------------------------------------------------------------------------
void Z80DMA_init(t_Z80DMA *dma, const t_dmaBus *bus, void *busCtx)
{
    memset(dma, 0, sizeof(t_Z80DMA));
    dma->bus    = bus;
    dma->busCtx = busCtx;
    dma->readyLine = true;       // Idle high; WR5 D3 decides what that means.
    Z80DMA_reset(dma);
}

void Z80DMA_reset(t_Z80DMA *dma)
{
    // Command C3: disable interrupt and bus request logic, reset the interrupt latches, unforce Force
    // Ready, reset Auto Repeat and the Wait function (WR5 D5:D4), and reinitialise both port timings.
    WR3 &= ~0x20;
    dma->status = 0x30;

    RVAL(PORTA_TIMING) = TIMING_STANDARD;
    RVAL(PORTB_TIMING) = TIMING_STANDARD;

    dma->followCount = dma->followPtr = 0;
    dma->readCount   = dma->readPtr   = 0;

    dma->enabled         = false;
    dma->forceReady      = false;
    dma->enableAfterReti = false;
    dma->reqIntr         = false;
    dma->inService       = false;
    dma->vector          = 0;

    dma->upcount         = 0;
    dma->blocklen        = 0;
    dma->dmaStop         = false;
    dma->destLoadPending = false;
    dma->busMaster    = false;
    dma->pulseCounter = 0;
    dma->state        = DMA_STATE_DISABLED;

    WR5 &= ~0x30;                // Auto restart and Wait function off.

    dmaUpdateInt(dma);
}

// ---------------------------------------------------------------------------------------------------
// Port write.  Either a base register byte (which selects the group and may queue follow bytes) or the
// next queued follow byte.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80DMA_write)(t_Z80DMA *dma, uint8_t data)
{
    if (dma->followCount == 0)
    {
        // ---- Base register byte.  The mask tests overlap, so the order below matters. ----------------
        // MANUAL: "[ENABLE DMA], and bit 6 of WR3, are the only control bytes that do not disable the
        // DMA.  All other control bytes written to the DMA automatically disable the DMA."
        bool keepEnabled = false;

        if ((data & 0x87) == 0x00)                       // WR2 - port B configuration.
        {
            WR2 = data;
            if (data & 0x40)
                dma->followReg[dma->followCount++] = PORTB_TIMING;
        }
        else if ((data & 0x87) == 0x04)                  // WR1 - port A configuration.
        {
            WR1 = data;
            if (data & 0x40)
                dma->followReg[dma->followCount++] = PORTA_TIMING;
        }
        else if ((data & 0x80) == 0x00)                  // WR0 - class, direction, port A addr, length.
        {
            WR0 = data;
            if (data & 0x08) dma->followReg[dma->followCount++] = PORTA_ADDR_L;
            if (data & 0x10) dma->followReg[dma->followCount++] = PORTA_ADDR_H;
            if (data & 0x20) dma->followReg[dma->followCount++] = BLOCKLEN_L;
            if (data & 0x40) dma->followReg[dma->followCount++] = BLOCKLEN_H;
        }
        else if ((data & 0x83) == 0x80)                  // WR3 - mask/match, interrupt and DMA enable.
        {
            WR3 = data;
            if (data & 0x08) dma->followReg[dma->followCount++] = MASK_BYTE;
            if (data & 0x10) dma->followReg[dma->followCount++] = MATCH_BYTE;

            // WR3 D6 is one of the two things that does not disable the DMA.
            if (data & 0x40)
                keepEnabled = true;

            // RDY is sampled as a LEVEL, so enabling while it is already active must interrupt.
            if (Z80DMA_isReady(dma) && INT_ON_READY)
                dmaRequestInt(dma, DMA_INT_RDY);
        }
        else if ((data & 0x83) == 0x81)                  // WR4 - mode, port B address, interrupt control.
        {
            WR4 = data;
            if (data & 0x04) dma->followReg[dma->followCount++] = PORTB_ADDR_L;
            if (data & 0x08) dma->followReg[dma->followCount++] = PORTB_ADDR_H;
            if (data & 0x10) dma->followReg[dma->followCount++] = INTERRUPT_CTRL;
        }
        else if ((data & 0xC7) == 0x82)                  // WR5 - ready polarity, CE/WAIT, auto restart.
        {
            WR5 = data;
            if (Z80DMA_isReady(dma) && INT_ON_READY)
                dmaRequestInt(dma, DMA_INT_RDY);
        }
        else if ((data & 0x83) == 0x83)                  // WR6 - command.
        {
            WR6 = data;

            // Commands which do NOT clear a pending stop condition.
            switch (data)
            {
            case DMA_CMD_CONTINUE:
            case DMA_CMD_READ_STATUS_BYTE:
            case DMA_CMD_INITIATE_READ_SEQUENCE:
            case DMA_CMD_ENABLE_DMA:
            case DMA_CMD_DISABLE_DMA:
            case DMA_CMD_READ_MASK_FOLLOWS:
                break;
            default:
                dma->dmaStop = false;
                break;
            }

            switch (data)
            {
            case DMA_CMD_RESET:
                Z80DMA_reset(dma);
                break;

            case DMA_CMD_RESET_PORT_A_TIMING:
                RVAL(PORTA_TIMING) = TIMING_STANDARD;
                break;

            case DMA_CMD_RESET_PORT_B_TIMING:
                RVAL(PORTB_TIMING) = TIMING_STANDARD;
                break;

            case DMA_CMD_LOAD:
                // MANUAL: LOAD loads only the address counter of the port currently declared as SOURCE.
                // The destination counter is loaded during its first count, and a FIXED destination
                // address is never loaded at all - which is why a fixed destination must be programmed
                // by temporarily declaring its port as the source.
                dma->forceReady = false;
                if (PORTA_IS_SOURCE)
                    dma->addrA = PORTA_ADDRESS;
                else
                    dma->addrB = PORTB_ADDRESS;
                dma->destLoadPending = true;      // Consumed by the destination's first count.
                dma->upcount = 0;
                dma->status |= 0x30;
                dma->status &= ~0x01;     // "DMA operation has occurred" is cleared by LOAD.
                break;

            case DMA_CMD_CONTINUE:
                // Clears the byte counter, leaves both address counters where they are.  MANUAL: this
                // command disables the DMA like any other, so it must be followed by ENABLE DMA.
                dma->upcount = (dma->dmaStop && dma->upcount != dma->blocklen) ? -1 : 0;
                dma->status |= 0x30;
                break;

            case DMA_CMD_DISABLE_INTERRUPTS:
                WR3 &= ~0x20;
                break;

            case DMA_CMD_ENABLE_INTERRUPTS:
                WR3 |= 0x20;
                if (Z80DMA_isReady(dma) && INT_ON_READY)
                    dmaRequestInt(dma, DMA_INT_RDY);
                break;

            case DMA_CMD_RESET_AND_DISABLE_INTS:
                WR3 &= ~0x20;
                dma->reqIntr   = false;
                dma->inService = false;
                dma->forceReady = false;
                dmaUpdateInt(dma);
                break;

            case DMA_CMD_ENABLE_AFTER_RETI:
                dma->enableAfterReti = true;
                break;

            case DMA_CMD_READ_STATUS_BYTE:
                RVAL(READ_MASK) = 0x01;
                dmaUpdateReadBuffer(dma);
                break;

            case DMA_CMD_REINIT_STATUS_BYTE:
                // Reinitialises bits 4 and 5 only.
                dma->status |= 0x30;
                dma->reqIntr = false;
                dmaUpdateInt(dma);
                break;

            case DMA_CMD_INITIATE_READ_SEQUENCE:
                dmaUpdateReadBuffer(dma);
                break;

            case DMA_CMD_FORCE_READY:
                dma->forceReady = true;
                if (INT_ON_READY)
                    dmaRequestInt(dma, DMA_INT_RDY);
                break;

            case DMA_CMD_ENABLE_DMA:
                keepEnabled = true;
                break;

            case DMA_CMD_DISABLE_DMA:
                break;

            case DMA_CMD_READ_MASK_FOLLOWS:
                dma->followReg[dma->followCount++] = READ_MASK;
                break;

            default:
                break;
            }
        }

        dma->enabled  = keepEnabled;
        dma->followPtr = 0;
        dma->state    = dma->enabled ? DMA_STATE_INACTIVE : DMA_STATE_DISABLED;

        if (dma->enabled)
            Z80DMA_run(dma);
        return;
    }

    // ---- Follow byte. --------------------------------------------------------------------------------
    {
        uint8_t reg = dma->followReg[dma->followPtr];
        RVAL(reg) = data;

        if (++dma->followPtr >= dma->followCount)
            dma->followCount = dma->followPtr = 0;

        // The interrupt control byte re-arms the follow list with its own associated registers.
        if (reg == INTERRUPT_CTRL)
        {
            dma->followCount = dma->followPtr = 0;
            if (data & 0x08) dma->followReg[dma->followCount++] = PULSE_CTRL;
            if (data & 0x10) dma->followReg[dma->followCount++] = INTERRUPT_VECTOR;
            if (Z80DMA_isReady(dma) && INT_ON_READY)
                dmaRequestInt(dma, DMA_INT_RDY);
        }
        else if (reg == READ_MASK)
        {
            dmaUpdateReadBuffer(dma);
        }
    }
}

// ---------------------------------------------------------------------------------------------------
// Port read.  Returns the next byte of the read sequence, or the live status byte when none is set up.
// ---------------------------------------------------------------------------------------------------
uint8_t __not_in_flash_func(Z80DMA_read)(t_Z80DMA *dma)
{
    uint8_t data;

    if (dma->readCount == 0)
        return (Z80DMA_statusByte(dma));

    data = dma->readBuf[dma->readPtr];
    if (++dma->readPtr >= dma->readCount)
        dma->readPtr = 0;

    return (data);
}

// ---------------------------------------------------------------------------------------------------
// RDY input.  Level sensitive: a rising active edge both interrupts (if armed) and starts a transfer.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80DMA_setReady)(t_Z80DMA *dma, bool level)
{
    bool wasReady = Z80DMA_isReady(dma);

    dma->readyLine = level;

    if (!wasReady && Z80DMA_isReady(dma))
    {
        if (INT_ON_READY)
            dmaRequestInt(dma, DMA_INT_RDY);
        Z80DMA_run(dma);
    }
}

// ---------------------------------------------------------------------------------------------------
// Address stepping for one participating port.
// ---------------------------------------------------------------------------------------------------
static inline void dmaStepA(t_Z80DMA *dma)
{
    if (!PORTA_FIXED)
        dma->addrA = (uint16_t)(dma->addrA + (PORTA_INC ? 1 : -1));
}

static inline void dmaStepB(t_Z80DMA *dma)
{
    if (!PORTB_FIXED)
        dma->addrB = (uint16_t)(dma->addrB + (PORTB_INC ? 1 : -1));
}

// ---------------------------------------------------------------------------------------------------
// The transfer engine.  Entered from an ENABLE DMA command, a RDY change, or a RETI when armed.
// Holds the caller (Core 1, so the emulated Z80) for the duration of a burst.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(Z80DMA_run)(t_Z80DMA *dma)
{
    bool     occurred = false;
    bool     finished = false;
    bool     found    = false;
    uint32_t moved    = 0;
    uint8_t  data     = 0;

    if (!dma->enabled || dma->bus == NULL || (dma->enableAfterReti && dma->inService))
        return;

    // A real host bus master outranks us - defer until it is done.
    if (dma->bus && dma->bus->hostBusRequested && dma->bus->hostBusRequested(dma->busCtx))
        return;

    // Effective block length.  The programmed value is N-1 for an N byte block because of the chip's
    // read-ahead pipeline, so one more transfer completes than is programmed.
    {
        uint16_t prog = BLOCKLEN_PROG;
        if (prog == 0)           dma->blocklen = 65537;
        else if (prog == 0xffff) dma->blocklen = 65536;
        else                     dma->blocklen = (int32_t)prog + 1;
    }

restart:
    while (dma->enabled && Z80DMA_isReady(dma) && !(dma->upcount >= dma->blocklen || found))
    {
        if (dma->dmaStop)
        {
            if (dma->upcount < dma->blocklen)
                dma->upcount++;
            dma->dmaStop = false;
            goto stepPorts;
        }

        if (!dma->busMaster)
        {
            if (dma->bus && dma->bus->busAcquire)
                dma->bus->busAcquire(dma->busCtx);
            dma->busMaster = true;
            dma->state     = DMA_STATE_ACTIVE;
        }

        // ---- Read from the source port. --------------------------------------------------------------
        if (PORTA_IS_SOURCE)
            data = PORTA_IS_IO ? dma->bus->readIO(dma->busCtx, dma->addrA)
                               : dma->bus->readMem(dma->busCtx, dma->addrA);
        else
            data = PORTB_IS_IO ? dma->bus->readIO(dma->busCtx, dma->addrB)
                               : dma->bus->readMem(dma->busCtx, dma->addrB);

        // ---- Write to the destination port. ----------------------------------------------------------
        if (TRANSFER_CLASS == DMA_CLASS_TRANSFER || TRANSFER_CLASS == DMA_CLASS_SEARCH_TRANSFER)
        {
            if (PORTA_IS_SOURCE)
            {
                // The destination counter is loaded on its first count AFTER A LOAD (see LOAD above) -
                // once per LOAD, not once per block.  The X1 IPL loads the DMA twice and then walks the
                // whole 40KB program in with CONTINUE + ENABLE per sector, never reloading; keying this
                // on "upcount == 0" reloaded the destination at every sector, so all 160 sectors landed
                // on the same 256-byte page and the loaded program was the last sector repeated.
                if (dma->destLoadPending && !PORTB_FIXED)
                    dma->addrB = PORTB_ADDRESS;
                dma->destLoadPending = false;
                if (PORTB_IS_IO) dma->bus->writeIO(dma->busCtx, dma->addrB, data);
                else             dma->bus->writeMem(dma->busCtx, dma->addrB, data);
            }
            else
            {
                if (dma->destLoadPending && !PORTA_FIXED)
                    dma->addrA = PORTA_ADDRESS;
                dma->destLoadPending = false;
                if (PORTA_IS_IO) dma->bus->writeIO(dma->busCtx, dma->addrA, data);
                else             dma->bus->writeMem(dma->busCtx, dma->addrA, data);
            }
        }

        // ---- Search compare. -------------------------------------------------------------------------
        if (TRANSFER_CLASS == DMA_CLASS_SEARCH || TRANSFER_CLASS == DMA_CLASS_SEARCH_TRANSFER)
        {
            if ((data & RVAL(MASK_BYTE)) == (RVAL(MATCH_BYTE) & RVAL(MASK_BYTE)))
                found = true;
        }

        dma->upcount++;
        occurred = true;
        moved++;

        // Pulse output: a signal at 256 byte intervals on the INT/PULSE pin, offset by the pulse control
        // byte.  It is emitted only while bus master, which is why the CPU cannot mistake it for an
        // interrupt.  Modelled as state here; the device wrapper drives the pin.
        if (PULSE_GENERATED)
            dma->pulseCounter++;

        // End of block: either a search match, or a zero block length ("transfer until the peripheral stops
        // asking") with RDY now inactive.  BOTH un-count the last byte and arm dmaStop, which defers that
        // byte's port step to the next visit - where CMD_CONTINUE usually discards it.  The addresses and
        // counter therefore end ONE SHORT of the byte just moved, and that is not an off-by-one: it is what
        // the real Z8410 reports and what the X1 IPL reads back and compares against.  "Correcting" it to
        // the intuitive value desynchronises the loader.  The host reloads the port addresses per sector,
        // so nothing accumulates.  Matches CSP z80dma.cpp do_dma() exactly - keep it that way.
        if (found || (BLOCKLEN_PROG == 0 && !Z80DMA_isReady(dma)))
        {
            if (dma->upcount < dma->blocklen)
                dma->upcount--;
            dma->dmaStop = true;
            break;
        }

stepPorts:
        // The source port always steps; the destination steps only when transferring.
        if (PORTA_IS_SOURCE) dmaStepA(dma);
        else                 dmaStepB(dma);

        if (TRANSFER_CLASS == DMA_CLASS_TRANSFER || TRANSFER_CLASS == DMA_CLASS_SEARCH_TRANSFER)
        {
            if (PORTA_IS_SOURCE) dmaStepB(dma);
            else                 dmaStepA(dma);
        }

        // Byte mode releases the bus after every byte, allowing at least one CPU machine cycle between
        // transfers, then requests it straight back while RDY is still asserted.  On hardware that
        // re-request is automatic and the peripheral sees an edge per byte, because a device like an FDC
        // drops DRQ as its data register is read and raises it again for the next byte.
        //
        // Here RDY is a LEVEL published by the driver that owns the peripheral, and it stays asserted for
        // a whole sector - so there is no second edge and nothing calls back into this function.  Breaking
        // out would strand the transfer after a single byte, with the peripheral still holding DRQ and the
        // host polling a status that never completes.  Keep going while the line is active instead, still
        // bounded by maxBurst, which is what the host observes on real hardware anyway.
        if (OPERATING_MODE == DMA_MODE_BYTE)
        {
            if (!Z80DMA_isReady(dma))
                break;
            if (dma->maxBurst != 0 && moved >= dma->maxBurst)
            {
                dma->burstThrottled++;
                break;
            }
        }

        // A real host bus request, or the burst guard, ends this visit; the transfer resumes on re-entry.
        // The guard exists because continuous mode legitimately never releases the bus on its own, which
        // would otherwise hold the emulated Z80 indefinitely.
        if (dma->bus->hostBusRequested && dma->bus->hostBusRequested(dma->busCtx))
            break;
        if (dma->maxBurst != 0 && moved >= dma->maxBurst)
        {
            dma->burstThrottled++;
            break;
        }
    }

    if (occurred && (dma->upcount >= dma->blocklen || found))
    {
        // Auto restart reloads and goes again.  MANUAL: Force Ready is unforced by end of block, so a
        // self restarting mirror must take RDY from a wired source rather than command B3.
        if (AUTO_RESTART && dma->upcount >= dma->blocklen && !dma->forceReady)
        {
            dma->upcount = 0;
            dma->addrA   = PORTA_ADDRESS;
            dma->addrB   = PORTB_ADDRESS;
            if (Z80DMA_isReady(dma) && dma->enabled)
                goto restart;
        }

        dma->status = 0x01;
        if (!found)                          STATUS_MATCH_CLEAR;
        if (dma->upcount != dma->blocklen)   STATUS_EOB_CLEAR;

        dma->enabled = false;
        dma->state   = DMA_STATE_DISABLED;

        // MANUAL: Force Ready is unforced by end of block and by byte match.
        dma->forceReady = false;

        {
            int level = 0;
            if (dma->upcount >= dma->blocklen)
            {
                if (INT_ON_END_OF_BLOCK) level |= DMA_INT_END_OF_BLOCK;
                finished = true;
            }
            if (found)
            {
                if (INT_ON_MATCH) level |= DMA_INT_MATCH;
                if (STOP_ON_MATCH) finished = true;
            }

            // The bus is released before the interrupt is raised.
            if (dma->busMaster)
            {
                if (dma->bus->busRelease)
                    dma->bus->busRelease(dma->busCtx, OPERATING_MODE == DMA_MODE_BYTE);
                dma->busMaster  = false;
                dma->forceReady = false;      // Bus release also unforces Force Ready.
            }

            if (level)
                dmaRequestInt(dma, level);
        }
        return;
    }

    // Bus release rules.  Continuous mode deliberately does NOT release when RDY goes inactive - it
    // idles holding the bus (Table 13 "Suspended").
    if (dma->busMaster)
    {
        bool release = finished
                    || OPERATING_MODE == DMA_MODE_BYTE
                    || (OPERATING_MODE == DMA_MODE_BURST && !Z80DMA_isReady(dma))
                    || (dma->bus->hostBusRequested && dma->bus->hostBusRequested(dma->busCtx));

        if (release)
        {
            if (dma->bus->busRelease)
                dma->bus->busRelease(dma->busCtx, OPERATING_MODE == DMA_MODE_BYTE);
            dma->busMaster  = false;
            dma->forceReady = false;          // Bus release unforces Force Ready.
            dma->state      = dma->enabled ? DMA_STATE_INACTIVE : DMA_STATE_DISABLED;
        }
        else
        {
            dma->state = Z80DMA_isReady(dma) ? DMA_STATE_ACTIVE : DMA_STATE_SUSPENDED;
        }
    }

    (void)moved;
}
