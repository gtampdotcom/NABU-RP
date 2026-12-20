/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCRS423.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual RS423 (BBC-RS423). See BBCRS423.h.
//
//                  The hardware: one 6850 ACIA serves both the cassette and the RS423 port; the Serial
//                  ULA (SERPROC, $FE10) routes it - bit 6 set = RS423 - and sets the baud rates (bits
//                  0-2 transmit, 3-5 receive: 19200, 1200, 4800, 150, 9600, 300, 2400, 75 for codes 0-7,
//                  the ACIA's own divider then applies: /16 normally, /64 for the cassette's 300 baud).
//                  The MOS transmits from the TDRE interrupt (*FX 3) and receives from RDRF (*FX 2);
//                  RTS comes from the ACIA control register (bits 6-5 = 10 negates it) and the MOS
//                  negates it when its input buffer is nearly full.
//
//                  The overlay: this handler takes the ACIA and ULA windows (its Remap runs after the
//                  cassette driver's). While the ULA selects the cassette every access goes DOWNSTREAM
//                  to the cassette driver's handlers (BBCCMT_AciaAccess / BBCCMT_SerProcAccess) - or,
//                  without a cassette driver, to the real chips. While it selects RS423 the ACIA is
//                  this model: TDRE drops on a data write and returns one byte time later (paced to
//                  the transmit baud, so the MOS's TDRE cadence is a real line's), received bytes are
//                  delivered one per byte time at the receive baud while RTS is asserted, CTS is held
//                  asserted and DCD clear. Control-register writes are mirrored in both models so a
//                  switch of bit 6 lands on a consistent chip. The IRQ is bit 2 of the bus-devices word.
//
//                  Transports (Core 0): "usb" rides the USB bridge's serial pump on CDC port 2 (the
//                  pico's third serial port, the one the Z80 serial card uses); "tcp://:port" listens
//                  through the ESP32 for one terminal, "tcp://a.b.c.d:port" connects out and retries;
//                  bytes move through two 4 KB rings in the PSRAM arena (on-chip RAM is full).
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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

#include "drivers/Acorn/BBCRS423.h"
#include "drivers/Acorn/BBCCMT.h"
#include "psramArena.h"
#ifndef BUILD_SIM
#include "tusb.h"
#include "usb_bridge.h"
#endif

#define RS_RING          4096u
#define RS_IRQ_BIT       0x04                         // our bit of g_m6502BusIrq (Winchester bit 0, printer bit 1).
#define RS_USB_CDC       2                            // CDC port: the pico's third serial port.
#define RS_TCP_SOCK      1                            // ESP32 socket (Econet uses 3, the printer forward 2).
#define RS_RECV_MS       20u                          // TCP receive poll interval.
#define RS_STATUS_MS     500u                         // listening / connection check interval.
#define RS_RETRY_MS      5000u                        // client reconnect interval.
#define RS_TX_CHUNK      512u

// ACIA status bits (6850).
#define SR_RDRF  0x01
#define SR_TDRE  0x02
#define SR_DCD   0x04
#define SR_CTS   0x08
#define SR_OVRN  0x20
#define SR_IRQ   0x80

enum { TR_NONE = 0, TR_USB, TR_TCP_LISTEN, TR_TCP_CLIENT };
enum { TS_IDLE = 0, TS_OPEN, TS_WAIT, TS_UP, TS_RETRY };

static const uint32_t s_rsBaud[8] = { 19200, 1200, 4800, 150, 9600, 300, 2400, 75 };

static struct
{
    uint8_t     enable, pace;
    uint8_t     transport;
    char        spec[64];
    uint32_t    tcpIp;                 // network byte order (client).
    uint16_t    tcpPort;
    t_M6502CPU *cpu;
    // Chip model (the RS423 role).
    uint8_t     cr, sr, dr, serReg;
    uint8_t     rs423;                 // ULA bit 6: this model is live.
    volatile uint8_t txPending;
    uint64_t    txDoneUs, rxNextUs;
    uint32_t    txBaud, rxBaud;
    // Rings (PSRAM): rx = transport -> ACIA (Core 0 writes, Core 1 reads), tx = ACIA -> transport.
    uint8_t    *rx, *tx;
    volatile uint32_t rxHead, rxTail, txHead, txTail;
    // Transport (Core 0).
    uint8_t     tState, connected;
    uint32_t    tLastMs, tRecvMs, tStatMs;
    uint8_t    *tbuf;                  // 512-byte staging in PSRAM.
    // Counters / events.
    uint32_t    rxBytes, txBytes, rxDrop, txDrop, overruns;
    uint8_t     evInit, evUp, evDown, evFail;
    // ACIA access trace (diagnostic, 'bbc rs423 trace on'): the handlers log every access with the 6502 PC;
    // the poll prints. 256 entries in the arena after the rings: [31:24]=op [23:16]=val [15:0]=pc.
    volatile uint16_t trHead, trTail;
    uint32_t   *trace;
    volatile uint8_t  trace_on;
} s_rs;

#define RS_TRACE_N 256
enum { RT_SR = 0, RT_DR, RT_CR, RT_WR, RT_ULA, RT_TDRE, RT_RX, RT_IRQ };   // S R C W U T X I

static inline void __not_in_flash_func(rsTrace)(uint8_t op, uint8_t val, uint16_t pc)
{
    if (!s_rs.trace_on || !s_rs.trace)
        return;
    uint16_t h = s_rs.trHead;
    s_rs.trace[h & (RS_TRACE_N - 1)] = ((uint32_t) op << 24) | ((uint32_t) val << 16) | pc;
    s_rs.trHead = h + 1;
}

static inline uint64_t rsNowUs(void)
{
    #ifndef BUILD_SIM
    uint32_t hi, lo;
    do { hi = timer_hw->timerawh; lo = timer_hw->timerawl; } while (timer_hw->timerawh != hi);
    return (((uint64_t) hi << 32) | lo);
    #else
    return (time_us_64());
    #endif
}

static inline uint32_t rsRxAvail(void) { return ((s_rs.rxHead + RS_RING - s_rs.rxTail) % RS_RING); }
static inline uint32_t rsTxAvail(void) { return ((s_rs.txHead + RS_RING - s_rs.txTail) % RS_RING); }

static inline uint8_t __not_in_flash_func(rsTxIrq)(void)
{
    return (((s_rs.cr & 0x60) == 0x20) && (s_rs.sr & SR_TDRE)) ? 1u : 0u;
}

// The 6850's IRQ status bit (SR bit 7) and IRQ line: an ENABLED source only - RDRF with RIE, TDRE with
// TIE. Not "a byte arrived": the MOS tests bit 7 alone to decide the ACIA is interrupting, and with
// RS423 input off (RIE clear, *FX 2,0) a byte that slipped in during the reset window made it run its
// serial handler on every VIA tick without ever servicing the VIA - the machine locked (Oct 21 trace).
static inline uint8_t __not_in_flash_func(rsIrqBit)(void)
{
    return (((s_rs.sr & SR_RDRF) && (s_rs.cr & 0x80)) || rsTxIrq()) ? 1u : 0u;
}

// RTS negated: CR bits 6-5 = 10, or the chip in master reset (bits 1-0 = 11 - RTS is high until programmed).
static inline uint8_t __not_in_flash_func(rsRtsHigh)(void)
{
    return (((s_rs.cr & 0x60) == 0x40) || ((s_rs.cr & 0x03) == 0x03)) ? 1u : 0u;
}

static inline void __not_in_flash_func(rsIrq)(void)
{
    uint8_t v  = g_m6502BusIrq, was = v;
    if (s_rs.rs423 && rsIrqBit()) v |= RS_IRQ_BIT; else v &= (uint8_t) ~RS_IRQ_BIT;
    g_m6502BusIrq = v;
    if ((v ^ was) & RS_IRQ_BIT) rsTrace(RT_IRQ, (uint8_t) ((v & RS_IRQ_BIT) ? 1 : 0), 0);
}

// Byte time at a baud, through the ACIA divider: 10 bits per frame.
static inline uint32_t __not_in_flash_func(rsByteUs)(uint32_t baud)
{
    uint32_t div = s_rs.cr & 0x03;
    if (div == 2) baud /= 4;                          // /64 instead of /16.
    else if (div == 0) baud *= 16;                    // /1.
    if (baud == 0) baud = 1200;
    if (!s_rs.pace) return (20u);
    return (10000000u / baud);
}

static inline void __not_in_flash_func(rsSetBauds)(void)
{
    s_rs.txBaud = s_rsBaud[s_rs.serReg & 7];
    s_rs.rxBaud = s_rsBaud[(s_rs.serReg >> 3) & 7];
}

// Downstream: the cassette model (it also passes writes to the real chips) or the real chips.
static inline uint8_t *__not_in_flash_func(rsDownAcia)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (BBCCMT_Enabled()) return (BBCCMT_AciaAccess(cpu, read, addr, data));
    if (read) return ((uint8_t *)(uintptr_t) M6502CPU_readPhysicalMem(cpu, addr));
    M6502CPU_writePhysicalMem(cpu, addr, data);
    return (NULL);
}

static inline uint8_t *__not_in_flash_func(rsDownSer)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (BBCCMT_Enabled()) return (BBCCMT_SerProcAccess(cpu, read, addr, data));
    if (read) return ((uint8_t *)(uintptr_t) M6502CPU_readPhysicalMem(cpu, addr));
    M6502CPU_writePhysicalMem(cpu, addr, data);
    return (NULL);
}

// Receive side: one byte per byte time into the ACIA while RTS is asserted (CR bits 6-5 != 10).
static inline void __not_in_flash_func(rsRxTick)(void)
{
    if ((s_rs.sr & SR_RDRF) || s_rs.rxHead == s_rs.rxTail) return;
    if (rsRtsHigh()) return;                          // RTS negated (buffer full / input off / reset): hold the byte.
    uint64_t now = rsNowUs();
    if ((int64_t) (now - s_rs.rxNextUs) < 0) return;
    s_rs.dr = s_rs.rx[s_rs.rxTail];
    s_rs.rxTail = (s_rs.rxTail + 1u) % RS_RING;
    s_rs.sr |= SR_RDRF;
    s_rs.rxBytes++;
    rsTrace(RT_RX, s_rs.dr, 0);
    s_rs.rxNextUs = now + rsByteUs(s_rs.rxBaud);
    rsIrq();
}

static inline void __not_in_flash_func(rsTxTick)(void)
{
    if (!s_rs.txPending) return;
    if ((int64_t) (rsNowUs() - s_rs.txDoneUs) < 0) return;
    s_rs.txPending = 0;
    s_rs.sr |= SR_TDRE;
    rsTrace(RT_TDRE, s_rs.sr, 0);
    rsIrq();
}

static uint8_t *__not_in_flash_func(bbcRsAciaFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (!s_rs.rs423)
    {
        if (!read && !(addr & 1)) s_rs.cr = data;     // keep the control register mirrored.
        return (rsDownAcia(cpu, read, addr, data));
    }
    if (read)
    {
        rsTxTick(); rsRxTick();
        if (addr & 1)
        {
            rsTrace(RT_DR, s_rs.dr, cpu->_M6502.pc);
            s_rs.sr &= (uint8_t) ~(SR_RDRF | SR_OVRN);
            rsIrq();
            return ((uint8_t *)(uintptr_t) s_rs.dr);
        }
        uint8_t sr = (uint8_t) ((s_rs.sr & (uint8_t) ~(SR_CTS | SR_IRQ)) | (rsIrqBit() ? SR_IRQ : 0));   // CTS asserted (bit clear); IRQ = enabled sources only.
        rsTrace(RT_SR, sr, cpu->_M6502.pc);
        return ((uint8_t *)(uintptr_t) sr);
    }
    if (addr & 1)                                     // transmit data.
    {
        rsTrace(RT_WR, data, cpu->_M6502.pc);
        uint32_t next = (s_rs.txHead + 1u) % RS_RING;
        if (s_rs.connected && next != s_rs.txTail) { s_rs.tx[s_rs.txHead] = data; s_rs.txHead = next; s_rs.txBytes++; }
        else s_rs.txDrop++;
        s_rs.sr &= (uint8_t) ~SR_TDRE;
        s_rs.txDoneUs  = rsNowUs() + rsByteUs(s_rs.txBaud);
        s_rs.txPending = 1;
        rsIrq();
        return (NULL);
    }
    rsTrace(RT_CR, data, cpu->_M6502.pc);
    s_rs.cr = data;                                   // control register: mirrored downstream too (consistent chip).
    // The REAL ACIA must never interrupt while the line is ours: it has nothing to send, so its TDRE is
    // permanently set and TIE would hold the physical IRQ low with no cause in the virtual status - the
    // MOS handler then loops forever (the first-byte hang, Oct 21). RIE/TIE (bits 7-5) are masked on the
    // way to the chip, as the cassette model does for its own writes (it masks itself when it is the next hop).
    if (BBCCMT_Enabled()) BBCCMT_AciaAccess(cpu, false, addr, data);
    else                  M6502CPU_writePhysicalMem(cpu, addr, (uint8_t) (data & 0x1F));
    if ((data & 0x03) == 0x03)                        // master reset.
    {
        s_rs.sr = SR_TDRE; s_rs.txPending = 0;
    }
    rsIrq();
    return (NULL);
}

static uint8_t *__not_in_flash_func(bbcRsSerFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (rsDownSer(cpu, true, addr, 0));
    rsTrace(RT_ULA, data, cpu->_M6502.pc);
    s_rs.serReg = data;
    uint8_t was = s_rs.rs423;
    s_rs.rs423  = (uint8_t) ((data & 0x40) ? 1 : 0);
    rsSetBauds();
    rsDownSer(cpu, false, addr, data);                // the cassette model follows bit 6 / the motor; the real ULA gets it.
    if (s_rs.rs423 && !was)
    {
        s_rs.sr = (uint8_t) ((s_rs.sr & (SR_RDRF | SR_OVRN)) | SR_TDRE);   // fresh line: ready to send, no carrier bits.
        s_rs.txPending = 0;
        s_rs.rxNextUs  = rsNowUs();
        if (!BBCCMT_Enabled()) M6502CPU_writePhysicalMem(cpu, 0xFE08, (uint8_t) (s_rs.cr & 0x1F));   // the real chip: interrupts off while the line is ours.
    }
    else if (!s_rs.rs423 && was)
    {
        if (!BBCCMT_Enabled()) M6502CPU_writePhysicalMem(cpu, 0xFE08, s_rs.cr);   // back to the cassette: the real ACIA interrupts again.
    }
    rsIrq();
    return (NULL);
}

// ---------------------------------------------------------------------------------------------------
// Configuration and lifecycle.
// ---------------------------------------------------------------------------------------------------
void BBCRS423_SetConfig(uint8_t enable, const char *transport, uint8_t pace)
{
    s_rs.enable = enable;
    s_rs.pace   = pace ? 1u : 0u;
    s_rs.transport = TR_NONE; s_rs.tcpIp = 0; s_rs.tcpPort = 0;
    memset(s_rs.spec, 0, sizeof(s_rs.spec));
    if (!transport || !transport[0]) transport = "usb";
    strncpy(s_rs.spec, transport, sizeof(s_rs.spec) - 1);
    if (strcasecmp(transport, "usb") == 0)
        s_rs.transport = TR_USB;
    else if (strncasecmp(transport, "tcp://", 6) == 0)
    {
        const char *p = transport + 6;
        if (*p == ':') { s_rs.transport = TR_TCP_LISTEN; s_rs.tcpPort = (uint16_t) strtoul(p + 1, NULL, 10); }
        else
        {
            unsigned a, b, c, d, port = 23;
            if (sscanf(p, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) >= 4 && a < 256 && b < 256 && c < 256 && d < 256 && port < 65536)
            {
                s_rs.transport = TR_TCP_CLIENT;
                s_rs.tcpIp   = (uint32_t) a | ((uint32_t) b << 8) | ((uint32_t) c << 16) | ((uint32_t) d << 24);
                s_rs.tcpPort = (uint16_t) port;
            }
        }
    }
}

void BBCRS423_Remap(t_M6502CPU *cpu)
{
    if (!s_rs.enable)
        return;
    if (((cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFE00;
        for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = 0xFE08; a <= 0xFE0F; a++)
    {
        cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, bbcRsAciaFunc);
    }
    for (uint32_t a = 0xFE10; a <= 0xFE17; a++)
    {
        cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, bbcRsSerFunc);
    }
    g_qBufLen = 0;
}

#ifndef BUILD_SIM
static void (*s_rsPrevUsbPump)(int cdcItf) = NULL;

// USB bridge serial pump (Core 0, every main-loop pass): CDC port 2 is ours; the rest go on to whoever
// registered before us (the Z80 serial card's devices, if any).
static void rsUsbPump(int cdcItf)
{
    if (cdcItf != RS_USB_CDC || s_rs.transport != TR_USB)
    {
        if (s_rsPrevUsbPump) s_rsPrevUsbPump(cdcItf);
        return;
    }
    bool up = tud_cdc_n_connected(cdcItf);
    if (up != (s_rs.connected != 0)) { s_rs.connected = up ? 1u : 0u; if (up) s_rs.evUp = 1; else s_rs.evDown = 1; }
    if (!up) return;
    int budget = 256;
    while (budget-- > 0 && tud_cdc_n_available(cdcItf))
    {
        uint32_t next = (s_rs.rxHead + 1u) % RS_RING;
        if (next == s_rs.rxTail) { s_rs.rxDrop++; break; }
        uint8_t b;
        if (tud_cdc_n_read(cdcItf, &b, 1) != 1) break;
        s_rs.rx[s_rs.rxHead] = b; s_rs.rxHead = next;
    }
    while (tud_cdc_n_write_available(cdcItf) > 0 && s_rs.txTail != s_rs.txHead)
    {
        uint8_t b = s_rs.tx[s_rs.txTail];
        s_rs.txTail = (s_rs.txTail + 1u) % RS_RING;
        tud_cdc_n_write(cdcItf, &b, 1);
    }
    tud_cdc_n_write_flush(cdcItf);
}
#endif

void BBCRS423_Init(t_M6502CPU *cpu)
{
    if (!s_rs.enable)
        return;
    s_rs.cpu = cpu;
    uint32_t at = PsramArena_Alloc(2u * RS_RING + 512u + RS_TRACE_N * sizeof(uint32_t), "BBC-RS423 serial rings");
    if (at == PSRAM_ARENA_FAIL)
    {
        debugf("BBC RS423: no PSRAM for the serial rings - interface disabled\n");
        s_rs.enable = 0;
        return;
    }
    s_rs.rx   = PSRAM_UNCACHED(&cpu->_PSRAM->RAM[at]);
    s_rs.tx   = s_rs.rx + RS_RING;
    s_rs.tbuf = s_rs.tx + RS_RING;
    s_rs.trace = (uint32_t *) (s_rs.tbuf + 512u);
    s_rs.trHead = s_rs.trTail = 0;
    s_rs.rxHead = s_rs.rxTail = s_rs.txHead = s_rs.txTail = 0;
    s_rs.cr = 0x03; s_rs.sr = SR_TDRE; s_rs.dr = 0; s_rs.serReg = 0; s_rs.rs423 = 0; s_rs.txPending = 0;   // cr: master-reset state, RTS high.
    s_rs.tState = TS_IDLE; s_rs.connected = 0;
    rsSetBauds();
    BBCRS423_Remap(cpu);
    #ifndef BUILD_SIM
    if (s_rs.transport == TR_USB)
    {
        if (g_usbSerialPump != rsUsbPump) s_rsPrevUsbPump = g_usbSerialPump;
        g_usbSerialPump = rsUsbPump;
    }
    #endif
    s_rs.evInit = 1;
}

void BBCRS423_HostReset(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_rs.enable) return;
    s_rs.sr = SR_TDRE; s_rs.cr = 0x03; s_rs.txPending = 0; s_rs.rs423 = 0; s_rs.serReg = 0;   // /RES = master reset: RTS high until the MOS programs the chip.
    rsIrq();
}

uint8_t BBCRS423_Enabled(void) { return (s_rs.enable); }

// ---------------------------------------------------------------------------------------------------
// Fast tick (Core 1): pacing.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(BBCRS423_FastTick)(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_rs.enable || !s_rs.rs423)
        return;
    rsTxTick();
    rsRxTick();
}

// ---------------------------------------------------------------------------------------------------
// Core 0 service: the TCP transport. One socket; listen for a terminal or connect out, move the rings,
// notice the far end going away through the ESP32's status query, and start again.
// ---------------------------------------------------------------------------------------------------
void BBCRS423_Core0Service(void)
{
    if (!s_rs.enable || !g_servicesReady || (s_rs.transport != TR_TCP_LISTEN && s_rs.transport != TR_TCP_CLIENT))
        return;
    uint32_t nowMs = to_ms_since_boot(get_absolute_time());
    uint8_t  st = 0;
    switch (s_rs.tState)
    {
        case TS_IDLE:
            s_rs.tState = TS_OPEN;
            break;
        case TS_OPEN:
            if (!ESP_netSocket(RS_TCP_SOCK, 0x01, 1, 0, 0, &st) || st != 0x13) { s_rs.evFail = 1; s_rs.tState = TS_RETRY; s_rs.tLastMs = nowMs; break; }
            if (s_rs.transport == TR_TCP_LISTEN)
            {
                if (!ESP_netSocket(RS_TCP_SOCK, 0x02, 1, 0, s_rs.tcpPort, &st) || st != 0x14) { ESP_netSocket(RS_TCP_SOCK, 0x10, 1, 0, 0, &st); s_rs.evFail = 1; s_rs.tState = TS_RETRY; s_rs.tLastMs = nowMs; break; }
                s_rs.tState = TS_WAIT; s_rs.tStatMs = nowMs;
            }
            else
            {
                if (!ESP_netSocket(RS_TCP_SOCK, 0x04, 1, s_rs.tcpIp, s_rs.tcpPort, &st) || st != 0x17) { ESP_netSocket(RS_TCP_SOCK, 0x10, 1, 0, 0, &st); s_rs.tState = TS_RETRY; s_rs.tLastMs = nowMs; break; }
                s_rs.tState = TS_UP; s_rs.connected = 1; s_rs.evUp = 1; s_rs.tRecvMs = nowMs; s_rs.tStatMs = nowMs;
            }
            break;
        case TS_WAIT:                                 // listening: ask the ESP32 whether a terminal arrived (it accepts).
            if (nowMs - s_rs.tStatMs < RS_STATUS_MS) break;
            s_rs.tStatMs = nowMs;
            if (ESP_netSocket(RS_TCP_SOCK, 0x20, 1, 0, 0, &st) && st == 0x17)
            {
                s_rs.tState = TS_UP; s_rs.connected = 1; s_rs.evUp = 1; s_rs.tRecvMs = nowMs;
                s_rs.txHead = s_rs.txTail;            // nothing stale for the new terminal.
            }
            else if (st == 0x00)
            {
                s_rs.tState = TS_RETRY; s_rs.tLastMs = nowMs;
            }
            break;
        case TS_UP:
        {
            // Out: whatever the ACIA queued, up to a chunk per pass.
            if (s_rs.txTail != s_rs.txHead)
            {
                uint32_t n = 0;
                while (n < RS_TX_CHUNK && s_rs.txTail != s_rs.txHead)
                {
                    s_rs.tbuf[n++] = s_rs.tx[s_rs.txTail];
                    s_rs.txTail = (s_rs.txTail + 1u) % RS_RING;
                }
                uint32_t sent = 0;
                if (!ESP_netSend(RS_TCP_SOCK, s_rs.tbuf, n, &sent) || sent != n) { s_rs.txDrop += n; s_rs.tState = TS_RETRY; s_rs.connected = 0; s_rs.evDown = 1; s_rs.tLastMs = nowMs; break; }
            }
            // In: a 512-byte window every RS_RECV_MS while the ring has room for it.
            if (nowMs - s_rs.tRecvMs >= RS_RECV_MS && RS_RING - rsRxAvail() > 512u)
            {
                s_rs.tRecvMs = nowMs;
                uint32_t got = 0;
                if (ESP_netRecv(RS_TCP_SOCK, s_rs.tbuf, 512u, &got) && got)
                    for (uint32_t i = 0; i < got; i++)
                    {
                        uint32_t next = (s_rs.rxHead + 1u) % RS_RING;
                        if (next == s_rs.rxTail) { s_rs.rxDrop += got - i; break; }
                        s_rs.rx[s_rs.rxHead] = s_rs.tbuf[i]; s_rs.rxHead = next;
                    }
            }
            // Alive? The ESP32 closes the descriptor when the far end hangs up; its status then reads closed.
            if (nowMs - s_rs.tStatMs >= RS_STATUS_MS)
            {
                s_rs.tStatMs = nowMs;
                if (ESP_netSocket(RS_TCP_SOCK, 0x20, 1, 0, 0, &st) && st != 0x17)
                {
                    s_rs.connected = 0; s_rs.evDown = 1; s_rs.tState = TS_RETRY; s_rs.tLastMs = nowMs;
                }
            }
            break;
        }
        case TS_RETRY:
            if (nowMs - s_rs.tLastMs < RS_RETRY_MS) break;
            ESP_netSocket(RS_TCP_SOCK, 0x10, 1, 0, 0, &st);
            s_rs.tState = TS_OPEN;
            break;
        default:
            s_rs.tState = TS_IDLE;
            break;
    }
}

void BBCRS423_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_rs.enable) return;
    if (s_rs.trace_on)
    {
        static const char opCh[8] = {'S', 'R', 'C', 'W', 'U', 'T', 'X', 'I'};   // SRrd DRrd CRwr DRwr ULAwr TDRE RXbyte IRQline
        uint16_t h = s_rs.trHead;
        if ((uint16_t) (h - s_rs.trTail) > RS_TRACE_N)
            s_rs.trTail = (uint16_t) (h - RS_TRACE_N);      // overrun: keep the newest window.
        int n = 0;
        char line[100]; int ll = 0;
        while (s_rs.trTail != h && n < 48)
        {
            uint32_t e = s_rs.trace[s_rs.trTail & (RS_TRACE_N - 1)];
            s_rs.trTail++;
            ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %c%02lX@%04lX",
                           opCh[(e >> 24) & 7], (unsigned long) ((e >> 16) & 0xFF), (unsigned long) (e & 0xFFFF));
            if (ll > 80) { debugf("RS423:%s\n", line); ll = 0; line[0] = '\0'; }
            n++;
        }
        if (ll > 0)
            debugf("RS423:%s\n", line);
    }
    if (s_rs.evInit)
    {
        s_rs.evInit = 0;
        debugf("BBC RS423: virtual serial port (ACIA $FE08 / ULA $FE10 in their RS423 role) over %s%s%s - %s\n",
               s_rs.transport == TR_USB ? "the USB serial port 3 (CDC 2)" : s_rs.transport == TR_TCP_LISTEN ? "TCP, listening on port " : s_rs.transport == TR_TCP_CLIENT ? "TCP, connecting to " : "NOTHING (transport not understood: ",
               s_rs.transport == TR_USB ? "" : s_rs.spec, s_rs.transport == TR_NONE ? ")" : "",
               s_rs.pace ? "bytes paced to the selected baud" : "unpaced");
        if (BBCCMT_Enabled()) debugf("BBC RS423: the cassette driver keeps the cassette role (ULA bit 6 clear)\n");
    }
    if (s_rs.evUp)   { s_rs.evUp = 0;   debugf("BBC RS423: %s connected\n", s_rs.transport == TR_USB ? "terminal (USB)" : "peer (TCP)"); }
    if (s_rs.evDown) { s_rs.evDown = 0; debugf("BBC RS423: %s gone%s\n", s_rs.transport == TR_USB ? "terminal (USB)" : "peer (TCP)", s_rs.transport == TR_TCP_LISTEN ? " - listening again" : s_rs.transport == TR_TCP_CLIENT ? " - reconnecting" : ""); }
    if (s_rs.evFail) { s_rs.evFail = 0; debugf("BBC RS423: TCP socket open / listen failed (ESP32 link?) - retrying\n"); }
}

// dbgsh 'bbc rs423 trace <on|off>': ACIA/ULA access tracing with the 6502 PC (S=SR read R=DR read C=CR write
// W=DR write U=ULA write T=TDRE back X=byte to RDRF I=IRQ line, val@pc).
void BBCRS423_DbgTrace(int on)
{
    s_rs.trace_on = (uint8_t) (on != 0);
    s_rs.trTail = s_rs.trHead;
    debugf("BBC RS423: access trace %s\n", on ? "ON (S=SR-rd R=DR-rd C=CR-wr W=DR-wr U=ULA-wr T=TDRE X=RX-byte I=IRQ-line, val@pc)" : "off");
}

void BBCRS423_DbgStatus(void)
{
    debugf("BBC RS423: chip - ULA %02X (%s), CR %02X (RIE %s, RTS %s, TIE %s), SR %02X%s%s, IRQ line %s, tx %s\n",
           s_rs.serReg, s_rs.rs423 ? "RS423 selected" : "cassette selected", s_rs.cr, (s_rs.cr & 0x80) ? "on" : "off",
           rsRtsHigh() ? "HIGH (hold)" : "low", ((s_rs.cr & 0x60) == 0x20) ? "on" : "off",
           s_rs.sr, (s_rs.sr & SR_RDRF) ? " RDRF" : "", (s_rs.sr & SR_TDRE) ? " TDRE" : "",
           (g_m6502BusIrq & RS_IRQ_BIT) ? "ASSERTED" : "clear", s_rs.txPending ? "busy" : "idle");
    if (!s_rs.enable) { debugf("BBC RS423: interface not enabled\n"); return; }
    static const char *ts[] = {"idle", "opening", "listening", "up", "retry"};
    debugf("BBC RS423: %s (%s), %s, ULA $%02X -> RS423 %s, tx %lu / rx %lu baud, ACIA cr=%02X sr=%02X%s, RTS %s, rings rx %lu tx %lu, %lu in %lu out, dropped %lu in %lu out, pace %u\n",
           s_rs.spec, s_rs.transport == TR_USB ? "USB CDC 2" : ts[s_rs.tState <= TS_RETRY ? s_rs.tState : 0], s_rs.connected ? "CONNECTED" : "not connected",
           s_rs.serReg, s_rs.rs423 ? "selected" : "not selected (cassette)", (unsigned long) s_rs.txBaud, (unsigned long) s_rs.rxBaud,
           s_rs.cr, s_rs.sr, s_rs.txPending ? " (byte shifting out)" : "", rsRtsHigh() ? "negated" : "asserted",
           (unsigned long) rsRxAvail(), (unsigned long) rsTxAvail(), (unsigned long) s_rs.rxBytes, (unsigned long) s_rs.txBytes,
           (unsigned long) s_rs.rxDrop, (unsigned long) s_rs.txDrop, s_rs.pace);
}
