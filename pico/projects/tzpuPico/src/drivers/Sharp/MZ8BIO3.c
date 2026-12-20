/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ8BIO3.c
// Created:         Jul 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-8BIO3 / MZ-1E24 dual RS-232C serial interface card.
//                  Emulates a Zilog Z80 SIO/0 (see Z80SIO.c) at Z80 I/O ports B0-B3H and bridges its
//                  two channels to two USB CDC serial ports:
//                      channel A (ports B0/B1) <-> USB CDC 2  (VSER_CHANNEL_A)
//                      channel B (ports B2/B3) <-> USB CDC 3  (VSER_CHANNEL_B)
//                  Full Z80 mode-2 vectored interrupts are supported via the generic software
//                  interrupt-source hook in Z80CPU (cpu->swIntAssert / swIntAckVector / swIntReti).
//
//                  This file also holds the SIOCard_* shared implementation reused by the MZ-1E24
//                  driver (MZ1E24.c). Only ONE serial card may be active at a time (both decode
//                  B0-B3H), so a single static SIO instance is used.
//
//                  Core split: the SIO register model and the ioPtr handler run on Core 1 (Z80
//                  emulation); SIOCard_usbPump runs on Core 0 (USB service, called from
//                  pollUSBtoUART) and shuttles bytes between the SIO Tx/Rx rings and the USB CDC
//                  FIFOs. The two sides meet only at the lock-free SPSC rings inside the SIO.
//
// Credits:         MZ-8BIO3/MZ-1E24 service manuals; Z80SIO.c register model.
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

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include <tusb.h>
#include "usb_bridge.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Z80SIO.h"
#include "drivers/Sharp/MZ8BIO3.h"

// Single active card state (only one RS-232C card may occupy B0-B3H at a time).
static t_Z80SIO   g_sio;                       // The emulated Z80 SIO device.
static bool       g_sioActive  = false;        // True once a card is installed.
static uint16_t   g_sioBase    = SIOCARD_DEFAULT_PORT; // Base I/O port (B0).

// ---------------------------------------------------------------------------------------------------
// Z80CPU software interrupt-source hooks (installed into cpu->swIntAckVector / swIntReti).
// ---------------------------------------------------------------------------------------------------
static uint8_t __func_in_RAM(sioCardAckVector)(t_Z80CPU *cpu)
{
    (void) cpu;
    return (Z80SIO_intAck(&g_sio));
}

static void __func_in_RAM(sioCardReti)(t_Z80CPU *cpu)
{
    (void) cpu;
    Z80SIO_intReti(&g_sio);
}

// ---------------------------------------------------------------------------------------------------
// Z80 I/O handler for the four SIO ports (Core 1). offset 0=data A, 1=ctrl A, 2=data B, 3=ctrl B.
// ---------------------------------------------------------------------------------------------------
uint8_t __func_in_RAM(SIOCard_IO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu;
    uint8_t offset = (uint8_t)(addr - g_sioBase) & 0x03;

    if (read)
        return (Z80SIO_read(&g_sio, offset));

    Z80SIO_write(&g_sio, offset, data);
    return (0);
}

// ---------------------------------------------------------------------------------------------------
// USB service pump (Core 0) — called from pollUSBtoUART for CDC channels 2 and 3.
// ---------------------------------------------------------------------------------------------------
void SIOCard_usbPump(int cdcItf)
{
    if (!g_sioActive)
        return;

    uint8_t chIdx = (cdcItf == VSER_CHANNEL_B) ? SIO_CH_B : SIO_CH_A;

    // Rx: host -> SIO. Only pull bytes the SIO Rx ring can accept, so surplus stays in the CDC FIFO
    // (natural flow control) rather than being dropped as an overrun.
    int budget = SIO_RING_SIZE;
    while (budget-- > 0 && Z80SIO_rxHasSpace(&g_sio, chIdx) && tud_cdc_n_available(cdcItf))
    {
        uint8_t b;
        if (tud_cdc_n_read(cdcItf, &b, 1) != 1)
            break;
        Z80SIO_rxPush(&g_sio, chIdx, b);
    }

    // Tx: SIO -> host. Only pop bytes the USB CDC FIFO can accept.
    bool wrote = false;
    while (Z80SIO_txHasData(&g_sio, chIdx) && tud_cdc_n_write_available(cdcItf) > 0)
    {
        uint8_t b;
        if (!Z80SIO_txPop(&g_sio, chIdx, &b))
            break;
        tud_cdc_n_write(cdcItf, &b, 1);
        wrote = true;
    }
    if (wrote)
        tud_cdc_n_write_flush(cdcItf);
}

// ---------------------------------------------------------------------------------------------------
// Shared Init. mode selects BI/ST connector wiring (cosmetic over USB). Returns 1 on success.
// ---------------------------------------------------------------------------------------------------
uint8_t SIOCard_Init(t_Z80CPU *cpu, t_drvIFConfig *config, uint8_t mode)
{
    // A physical card uses the real Z80-SIO hardware on the bus — install nothing, leave B0-B3H
    // physical so the card drives the bus directly.
    if (config->isPhysical)
        return (0);

    // Only one virtual serial card may be active (both the MZ-8BIO3 and MZ-1E24 decode B0-B3H).
    if (g_sioActive)
    {
        debugf("SIOCard: a serial card is already active — ignoring second instance.\r\n");
        return (0);
    }

    // Base I/O port: default B0, overridable in two ways. The four ports must be aligned on a 4-port
    // boundary (A1/A0 select channel/data), so mask off the low two bits.
    //   1. Legacy "port" ifParam (kept for backward compatibility).
    //   2. An ioMap entry (dstAddr) — the uniform relocation mechanism used by the web GUI. Takes
    //      precedence when present so the "Base I/O Port" field always wins.
    g_sioBase = SIOCARD_DEFAULT_PORT;
    for (int idx = 0; idx < config->ifParamCount; idx++)
    {
        if (config->ifParam[idx].port != 0)
        {
            g_sioBase = (uint16_t)(config->ifParam[idx].port & 0xFC);
            break;
        }
    }
    for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
    {
        g_sioBase = (uint16_t)(config->ioMap[remapIdx].dstAddr & 0xFC);
    }

    // Build the SIO, wiring its abstract /INT line to the CPU's software interrupt flag.
    Z80SIO_init(&g_sio, &cpu->swIntAssert, mode);

    // Install the I/O handler on the four SIO ports at every high-byte variant (the Z80 drives B on
    // A8-A15, so the port handler must match regardless of the value in B).
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xff;
        if (port >= (g_sioBase & 0xFF) && port <= ((g_sioBase & 0xFF) + 3))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) SIOCard_IO;
    }

    // Register the software interrupt hooks so the SIO can raise Z80 mode-2 vectored interrupts, and
    // the USB pump so Core 0 services the CDC channels.
    cpu->swIntAckVector = sioCardAckVector;
    cpu->swIntReti      = sioCardReti;
    g_usbSerialPump     = SIOCard_usbPump;
    g_sioActive         = true;

    debugf("SIOCard: %s active at ports %02X-%02XH, channels A->CDC%d B->CDC%d (%s mode).\r\n",
           (mode == SIOCARD_MODE_ST) ? "MZ-1E24" : "MZ-8BIO3",
           g_sioBase & 0xFF, (g_sioBase & 0xFF) + 3, VSER_CHANNEL_A, VSER_CHANNEL_B,
           (mode == SIOCARD_MODE_ST) ? "ST" : "BI");

    return (1);
}

// Reset handler (shared).
uint8_t SIOCard_Reset(t_Z80CPU *cpu)
{
    (void) cpu;
    if (g_sioActive)
        Z80SIO_reset(&g_sio);
    return (0);
}

// Poll handler (shared, Core 1). Re-evaluate the interrupt line as a safety net in case a cross-core
// ring update did not immediately propagate (benign, cheap).
uint8_t __func_in_RAM(SIOCard_PollCB)(t_Z80CPU *cpu)
{
    (void) cpu;
    if (g_sioActive)
        Z80SIO_updateInt(&g_sio);
    return (0);
}

// Task processor (shared). This card handles no external tasks.
uint8_t SIOCard_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void) cpu;
    (void) task;
    (void) param;
    return (1);   // Not handled.
}

// ---------------------------------------------------------------------------------------------------
// MZ-8BIO3 entry point (BI mode).
// ---------------------------------------------------------------------------------------------------
uint8_t MZ8BIO3_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    return (SIOCard_Init(cpu, config, SIOCARD_MODE_BI));
}
