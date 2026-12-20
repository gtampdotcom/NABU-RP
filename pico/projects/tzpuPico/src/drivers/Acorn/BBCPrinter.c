/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCPrinter.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual parallel printer (BBC-PRN). See BBCPrinter.h.
//
//                  The hardware: User VIA port A is the printer data, DDRA all outputs, CA2 the
//                  STROBE (pulse / handshake output via the PCR), the printer's ACK on CA1 - IFR
//                  bit 1, and an IRQ when IER bit 1 is set. The MOS printer driver writes a byte to
//                  ORA ($FE61, the handshaking address), which strobes it out, and sends the next
//                  byte from the CA1 interrupt; the ORA access itself clears the CA1 flag, as on any
//                  6522. BeebEm's model: the write to ORA is the byte, the ACK follows a moment later.
//
//                  The overlay: this handler takes the whole User VIA window and OWNS port A (ORA,
//                  DDRA, PCR) and bit 1 of IFR / IER; every other register goes DOWNSTREAM - to the
//                  virtual MMFS card's handler when that card is on (it owns port B, the shift
//                  register and IFR/IER bit 2 the same way), else to the real chip on the bus. A
//                  real printer on the user port therefore still works when the virtual one is off
//                  or switched to "real", and MMFS is untouched either way. DDRA and the PCR are
//                  passed to the real chip too (harmless; the real CA2 pulses into thin air), the
//                  data byte is not: it would print on a physically connected printer as well.
//
//                  The ACK: 50 us after the byte (the fast tick), IFR bit 1 goes up and, with IER
//                  bit 1 set, the IRQ line follows (one bit of the shared bus-devices IRQ word). A
//                  real printer acknowledges within tens of microseconds; the MOS only waits for it.
//
//                  Spooling (Core 0, the poll): bytes leave the capture ring into a job file,
//                  <dir>/<yyyymmdd-hhmmss>.prn when the ESP32's clock is set, else <dir>/printNNNN.prn,
//                  raw - control codes included. A job ends after "idle" seconds without a byte (or
//                  at a form feed when "splitff"), then the optional forward streams the file to a
//                  network printer's raw port a kilobyte per poll so Core 0 keeps serving.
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

#include "drivers/Acorn/BBCPrinter.h"
#include "drivers/Acorn/BBCMMC.h"
#include "psramArena.h"

#define PRN_RING          16384u
#define PRN_ACK_US        50u
#define PRN_CHUNK         512u                        // bytes per SD write.
#define PRN_FWD_CHUNK     1024u                       // bytes per poll to the network printer.
#define PRN_FWD_SOCK      2                           // ESP32 socket (4 exist: Econet uses 3, RS423 1).
#define PRN_IRQ_BIT       0x02                        // our bit of g_m6502BusIrq (the Winchester card has bit 0).

// VIA register offsets (port A side).
#define VIA_ORA_HS  0x1
#define VIA_DDRA    0x3
#define VIA_PCR     0xC
#define VIA_IFR_R   0xD
#define VIA_IER_R   0xE
#define VIA_ORA     0xF

enum { FWD_IDLE = 0, FWD_OPEN, FWD_SEND, FWD_CLOSE };

static struct
{
    uint8_t     enable, real;
    char        dir[64];
    uint16_t    idleS;
    uint8_t     splitFf;
    char        forward[64];
    uint32_t    fwdIp;                 // network byte order.
    uint16_t    fwdPort;
    t_M6502CPU *cpu;
    // VIA port A view.
    uint8_t     ora, ddra, pcr;
    uint8_t     ifr1, ier1;
    volatile uint8_t ackPending;
    uint64_t    ackAt;
    // Capture ring (Core 1 writes, Core 0 reads) - in PSRAM with the two working buffers (on-chip RAM is full).
    uint8_t    *ring;
    volatile uint32_t head, tail;
    uint32_t    bytes, dropped;
    // Spooler (Core 0).
    uint8_t     jobOpen, flushReq;
    char        jobName[96];
    uint32_t    jobBytes, jobSeq, jobs;
    uint64_t    lastByteUs;
    uint8_t    *pend;
    uint32_t    pendLen;
    uint8_t     jobFailed;
    // Forward (Core 0 state machine).
    uint8_t     fwdState, fwdSock;
    char        fwdFile[96];
    uint32_t    fwdPos, fwdLen, fwdFail;
    uint8_t    *fwdBuf;
    // Events for the poll.
    uint8_t     evInit, evJobEnd, evFwdDone, evFwdFail;
    char        evName[96];
    uint32_t    evBytes;
} s_prn;

static inline uint64_t prnNowUs(void)
{
    #ifndef BUILD_SIM
    uint32_t hi, lo;
    do { hi = timer_hw->timerawh; lo = timer_hw->timerawl; } while (timer_hw->timerawh != hi);
    return (((uint64_t) hi << 32) | lo);
    #else
    return (time_us_64());
    #endif
}

// Our bit of the bus-devices IRQ word (both writers run on Core 1).
static inline void __not_in_flash_func(prnIrq)(void)
{
    uint8_t v = g_m6502BusIrq;
    if (s_prn.ifr1 && s_prn.ier1) v |= PRN_IRQ_BIT; else v &= (uint8_t) ~PRN_IRQ_BIT;
    g_m6502BusIrq = v;
}

// Everything we do not own: the MMFS card's overlay when it is on, else the real chip.
static inline uint8_t *__not_in_flash_func(prnDown)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (BBCMMC_Enabled())
        return (BBCMMC_ViaAccess(cpu, read, addr, data));
    if (read)
        return ((uint8_t *)(uintptr_t) M6502CPU_readPhysicalMem(cpu, addr));
    M6502CPU_writePhysicalMem(cpu, addr, data);
    return (NULL);
}

static uint8_t *__not_in_flash_func(bbcPrnViaFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t reg = (uint8_t) (addr & 0x0F);
    if (read)
    {
        switch (reg)
        {
            case VIA_ORA_HS:
                s_prn.ifr1 = 0; prnIrq();            // an ORA access clears the CA1 flag.
                return ((uint8_t *)(uintptr_t) (uint8_t) ((s_prn.ora & s_prn.ddra) | (uint8_t) ~s_prn.ddra));
            case VIA_ORA:
                return ((uint8_t *)(uintptr_t) (uint8_t) ((s_prn.ora & s_prn.ddra) | (uint8_t) ~s_prn.ddra));
            case VIA_DDRA: return ((uint8_t *)(uintptr_t) s_prn.ddra);
            case VIA_PCR:  return ((uint8_t *)(uintptr_t) s_prn.pcr);
            case VIA_IFR_R:
            {
                uint8_t v = (uint8_t) ((uintptr_t) prnDown(cpu, true, addr, 0) & (uint8_t) ~PRN_IRQ_BIT);
                if (s_prn.ifr1) v |= (uint8_t) (0x02 | (s_prn.ier1 ? 0x80 : 0x00));
                return ((uint8_t *)(uintptr_t) v);
            }
            case VIA_IER_R:
            {
                uint8_t v = (uint8_t) ((uintptr_t) prnDown(cpu, true, addr, 0) & (uint8_t) ~0x02);
                return ((uint8_t *)(uintptr_t) (uint8_t) (0x80 | v | (s_prn.ier1 ? 0x02 : 0x00)));
            }
            default:
                return (prnDown(cpu, true, addr, 0));
        }
    }
    switch (reg)
    {
        case VIA_ORA_HS:                              // the byte, strobed out: capture it, ACK follows.
            s_prn.ora = data;
            s_prn.ifr1 = 0; prnIrq();
            {
                uint32_t next = (s_prn.head + 1u) % PRN_RING;
                if (next != s_prn.tail) { s_prn.ring[s_prn.head] = data; s_prn.head = next; s_prn.bytes++; }
                else                    s_prn.dropped++;
            }
            s_prn.ackAt = prnNowUs() + PRN_ACK_US;
            s_prn.ackPending = 1;
            return (NULL);
        case VIA_ORA:                                 // no handshake: the latch only (no strobe, no byte).
            s_prn.ora = data;
            return (NULL);
        case VIA_DDRA:
            s_prn.ddra = data;
            prnDown(cpu, false, addr, data);
            return (NULL);
        case VIA_PCR:
            s_prn.pcr = data;
            prnDown(cpu, false, addr, data);
            return (NULL);
        case VIA_IFR_R:
            if (data & 0x02) { s_prn.ifr1 = 0; prnIrq(); }
            prnDown(cpu, false, addr, (uint8_t) (data & ~0x02));
            return (NULL);
        case VIA_IER_R:
            if (data & 0x02) { s_prn.ier1 = (uint8_t) ((data & 0x80) ? 1 : 0); prnIrq(); }
            prnDown(cpu, false, addr, (uint8_t) (data & ~0x02));   // the real CA1 interrupt is never enabled.
            return (NULL);
        default:
            prnDown(cpu, false, addr, data);
            return (NULL);
    }
}

// ---------------------------------------------------------------------------------------------------
// Configuration and lifecycle.
// ---------------------------------------------------------------------------------------------------
void BBCPrinter_SetConfig(uint8_t enable, const char *dir, uint16_t idleS, uint8_t splitFf, const char *forward)
{
    s_prn.enable  = enable;
    s_prn.idleS   = idleS ? idleS : 3u;
    s_prn.splitFf = splitFf ? 1u : 0u;
    memset(s_prn.dir, 0, sizeof(s_prn.dir));
    strncpy(s_prn.dir, (dir && dir[0]) ? dir : "prn/BBC", sizeof(s_prn.dir) - 1);
    while (strlen(s_prn.dir) > 1 && s_prn.dir[strlen(s_prn.dir) - 1] == '/') s_prn.dir[strlen(s_prn.dir) - 1] = '\0';
    memset(s_prn.forward, 0, sizeof(s_prn.forward));
    s_prn.fwdIp = 0; s_prn.fwdPort = 0;
    if (forward && forward[0])
    {
        strncpy(s_prn.forward, forward, sizeof(s_prn.forward) - 1);
        const char *p = forward;
        if (strncasecmp(p, "raw://", 6) == 0) p += 6;
        else if (strncasecmp(p, "tcp://", 6) == 0) p += 6;
        unsigned a, b, c, d, port = 9100;
        if (sscanf(p, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) >= 4 && a < 256 && b < 256 && c < 256 && d < 256 && port < 65536)
        {
            s_prn.fwdIp   = (uint32_t) a | ((uint32_t) b << 8) | ((uint32_t) c << 16) | ((uint32_t) d << 24);
            s_prn.fwdPort = (uint16_t) port;
        }
    }
}

void BBCPrinter_Remap(t_M6502CPU *cpu)
{
    if (!s_prn.enable || s_prn.real)
        return;                                       // real: whatever is downstream (MMFS or the chip) has the window.
    if (((cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFE00;
        for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = 0xFE60; a <= 0xFE7F; a++)
    {
        cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, bbcPrnViaFunc);
    }
    g_qBufLen = 0;
}

void BBCPrinter_Init(t_M6502CPU *cpu)
{
    if (!s_prn.enable)
        return;
    s_prn.cpu = cpu;
    {
        uint32_t at = PsramArena_Alloc(PRN_RING + PRN_CHUNK + PRN_FWD_CHUNK, "BBC-PRN spool ring");
        if (at == PSRAM_ARENA_FAIL)
        {
            debugf("BBC PRN: no PSRAM for the spool ring - interface disabled\n");
            s_prn.enable = 0;
            return;
        }
        s_prn.ring   = PSRAM_UNCACHED(&cpu->_PSRAM->RAM[at]);
        s_prn.pend   = s_prn.ring + PRN_RING;
        s_prn.fwdBuf = s_prn.pend + PRN_CHUNK;
    }
    s_prn.ora = 0; s_prn.ddra = 0; s_prn.pcr = 0; s_prn.ifr1 = 0; s_prn.ier1 = 0; s_prn.ackPending = 0;
    s_prn.head = s_prn.tail = 0; s_prn.bytes = 0; s_prn.dropped = 0;
    s_prn.jobOpen = 0; s_prn.jobSeq = 1; s_prn.jobs = 0; s_prn.pendLen = 0; s_prn.flushReq = 0;
    s_prn.fwdState = FWD_IDLE; s_prn.fwdSock = PRN_FWD_SOCK;
    s_prn.real = 0;
    BBCPrinter_Remap(cpu);
    s_prn.evInit = 1;
}

void BBCPrinter_HostReset(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_prn.enable) return;
    s_prn.ifr1 = 0; s_prn.ier1 = 0; s_prn.ackPending = 0; prnIrq();
}

uint8_t BBCPrinter_Enabled(void) { return (s_prn.enable); }
uint8_t BBCPrinter_Real(void)    { return (s_prn.real); }
uint32_t BBCPrinter_Jobs(void)   { return (s_prn.jobs); }

void BBCPrinter_SetReal(t_M6502CPU *cpu, uint8_t real)
{
    if (!s_prn.enable) return;
    s_prn.real = real ? 1u : 0u;
    s_prn.ifr1 = 0; s_prn.ackPending = 0; prnIrq();
    if (s_prn.real)
    {
        // Hand the window back: the MMFS card re-installs its overlay, else the bytes return to the bus.
        if (BBCMMC_Enabled())
            BBCMMC_Remap(cpu);
        else
            for (uint32_t a = 0xFE60; a <= 0xFE7F; a++)
            {
                cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
                M6502_SET_MEMIO(cpu, a, NULL);
            }
        g_qBufLen = 0;
    }
    else
        BBCPrinter_Remap(cpu);
    debugf("BBC PRN: printer port %s\n", s_prn.real ? "REAL - the user port is the host's own (a real printer)" : "VIRTUAL - jobs spooled to the SD card");
}

void BBCPrinter_Flush(void) { s_prn.flushReq = 1; }

// ---------------------------------------------------------------------------------------------------
// Fast tick (Core 1): the ACK after a byte.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(BBCPrinter_FastTick)(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_prn.enable || !s_prn.ackPending)
        return;
    if ((int64_t) (prnNowUs() - s_prn.ackAt) >= 0)
    {
        s_prn.ackPending = 0;
        s_prn.ifr1 = 1;
        prnIrq();
    }
}

// ---------------------------------------------------------------------------------------------------
// Spooler (Core 0, the poll).
// ---------------------------------------------------------------------------------------------------
static bool prnJobOpen(void)
{
    uint64_t epoch = 0; bool synced = false;
    if (ESP_getTime(&epoch, &synced) && synced && epoch > 1600000000ull)
    {
        // Civil date from the epoch (local time as the ESP32 keeps it): yyyymmdd-hhmmss.
        uint64_t days = epoch / 86400ull, secs = epoch % 86400ull;
        uint64_t z = days + 719468ull, era = z / 146097ull, doe = z - era * 146097ull;
        uint64_t yoe = (doe - doe / 1460ull + doe / 36524ull - doe / 146096ull) / 365ull;
        uint64_t y = yoe + era * 400ull, doy = doe - (365ull * yoe + yoe / 4ull - yoe / 100ull), mp = (5ull * doy + 2ull) / 153ull;
        unsigned dd = (unsigned) (doy - (153ull * mp + 2ull) / 5ull + 1ull), mm = (unsigned) (mp < 10ull ? mp + 3ull : mp - 9ull);
        unsigned yy = (unsigned) (y + (mm <= 2 ? 1ull : 0ull));
        snprintf(s_prn.jobName, sizeof(s_prn.jobName), "%s/%04u%02u%02u-%02u%02u%02u.prn", s_prn.dir, yy, mm, dd,
                 (unsigned) (secs / 3600ull), (unsigned) ((secs / 60ull) % 60ull), (unsigned) (secs % 60ull));
    }
    else
    {
        uint32_t size; bool isDir;
        for (int tries = 0; tries < 50; tries++, s_prn.jobSeq++)
        {
            snprintf(s_prn.jobName, sizeof(s_prn.jobName), "%s/print%04lu.prn", s_prn.dir, (unsigned long) s_prn.jobSeq);
            if (!ESP_fileSize(s_prn.jobName, &size, &isDir)) break;
        }
        s_prn.jobSeq++;
    }
    s_prn.jobOpen = 1; s_prn.jobBytes = 0; s_prn.jobFailed = 0;
    return (true);
}

static void prnJobWrite(void)
{
    if (!s_prn.pendLen) return;
    if (!s_prn.jobOpen) prnJobOpen();
    bool ok;
    if (s_prn.jobBytes == 0) ok = ESP_writeFile(s_prn.jobName, s_prn.pend, (int) s_prn.pendLen);                 // creates the file.
    else                     ok = ESP_writeSector(s_prn.jobName, (int) s_prn.jobBytes, s_prn.pend, (int) s_prn.pendLen);
    if (ok) s_prn.jobBytes += s_prn.pendLen; else s_prn.jobFailed = 1;
    s_prn.pendLen = 0;
    watchdog_update();
}

static void prnJobClose(void)
{
    prnJobWrite();
    if (!s_prn.jobOpen) return;
    s_prn.jobOpen = 0;
    s_prn.jobs++;
    strncpy(s_prn.evName, s_prn.jobName, sizeof(s_prn.evName) - 1); s_prn.evName[sizeof(s_prn.evName) - 1] = '\0';
    s_prn.evBytes = s_prn.jobBytes; s_prn.evJobEnd = 1;
    if (s_prn.fwdIp && s_prn.fwdPort && s_prn.jobBytes && !s_prn.jobFailed && s_prn.fwdState == FWD_IDLE)
    {
        strncpy(s_prn.fwdFile, s_prn.jobName, sizeof(s_prn.fwdFile) - 1); s_prn.fwdFile[sizeof(s_prn.fwdFile) - 1] = '\0';
        s_prn.fwdLen = s_prn.jobBytes; s_prn.fwdPos = 0; s_prn.fwdState = FWD_OPEN;
    }
}

// One step of the network forward per poll: open+connect, a chunk, close.
static void prnForwardStep(void)
{
    uint8_t st = 0;
    switch (s_prn.fwdState)
    {
        case FWD_OPEN:
            if (!ESP_netSocket(s_prn.fwdSock, 0x01, 1, 0, 0, &st) || st != 0x13) { s_prn.fwdFail++; s_prn.evFwdFail = 1; s_prn.fwdState = FWD_IDLE; break; }
            if (!ESP_netSocket(s_prn.fwdSock, 0x04, 1, s_prn.fwdIp, s_prn.fwdPort, &st) || st != 0x17)
            {
                ESP_netSocket(s_prn.fwdSock, 0x10, 1, 0, 0, &st);
                s_prn.fwdFail++; s_prn.evFwdFail = 1; s_prn.fwdState = FWD_IDLE; break;
            }
            s_prn.fwdState = FWD_SEND;
            break;
        case FWD_SEND:
        {
            uint32_t n = s_prn.fwdLen - s_prn.fwdPos;
            if (n > PRN_FWD_CHUNK) n = PRN_FWD_CHUNK;
            if (n == 0) { s_prn.fwdState = FWD_CLOSE; break; }
            if (ESP_readFileAt(s_prn.fwdFile, s_prn.fwdPos, s_prn.fwdBuf, n) != (int) n) { s_prn.fwdFail++; s_prn.evFwdFail = 1; s_prn.fwdState = FWD_CLOSE; break; }
            uint32_t sent = 0;
            if (!ESP_netSend(s_prn.fwdSock, s_prn.fwdBuf, n, &sent) || sent != n) { s_prn.fwdFail++; s_prn.evFwdFail = 1; s_prn.fwdState = FWD_CLOSE; break; }
            s_prn.fwdPos += n;
            if (s_prn.fwdPos >= s_prn.fwdLen) s_prn.fwdState = FWD_CLOSE;
            break;
        }
        case FWD_CLOSE:
            ESP_netSocket(s_prn.fwdSock, 0x08, 1, 0, 0, &st);     // DISCON: shutdown then close - the printer sees EOF.
            if (s_prn.fwdPos >= s_prn.fwdLen) s_prn.evFwdDone = 1;
            s_prn.fwdState = FWD_IDLE;
            break;
        default:
            break;
    }
    watchdog_update();
}

void BBCPrinter_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_prn.enable)
        return;
    if (s_prn.evInit)
    {
        s_prn.evInit = 0;
        debugf("BBC PRN: virtual parallel printer on the User VIA (port A, CA1 ACK %u us) - jobs spooled to '%s', end after %u s idle%s%s%s%s\n",
               (unsigned) PRN_ACK_US, s_prn.dir, (unsigned) s_prn.idleS, s_prn.splitFf ? " or a form feed" : "",
               s_prn.fwdIp ? ", forwarded to " : "", s_prn.fwdIp ? s_prn.forward : "",
               BBCMMC_Enabled() ? "; port B / shift register stay with the MMFS card" : "");
        if (s_prn.forward[0] && !s_prn.fwdIp)
            debugf("BBC PRN: forward '%s' not understood - use raw://a.b.c.d:port\n", s_prn.forward);
    }
    if (s_prn.evJobEnd)
    {
        s_prn.evJobEnd = 0;
        debugf("BBC PRN: job %lu - %lu bytes in '%s'%s%s\n", (unsigned long) s_prn.jobs, (unsigned long) s_prn.evBytes, s_prn.evName,
               s_prn.jobFailed ? " (SD WRITE FAILED - part of the job is lost)" : "", s_prn.fwdIp ? ", forwarding" : "");
    }
    if (s_prn.evFwdDone) { s_prn.evFwdDone = 0; debugf("BBC PRN: '%s' sent to %s\n", s_prn.fwdFile, s_prn.forward); }
    if (s_prn.evFwdFail) { s_prn.evFwdFail = 0; debugf("BBC PRN: forward of '%s' to %s FAILED (connection refused / lost?) - the file is on the card\n", s_prn.fwdFile, s_prn.forward); }
}

// Core 0 main loop: the spooler (SD writes) and the forward (TCP) - the SD and network calls block,
// so they run here and never on the emulation core.
void BBCPrinter_Core0Service(void)
{
    if (!s_prn.enable || !g_servicesReady)
        return;
    {
        uint32_t guard = 0;
        while (s_prn.tail != s_prn.head && guard++ < 4096u)
        {
            uint8_t c = s_prn.ring[s_prn.tail];
            s_prn.tail = (s_prn.tail + 1u) % PRN_RING;
            s_prn.pend[s_prn.pendLen++] = c;
            s_prn.lastByteUs = prnNowUs();
            if (!s_prn.jobOpen) prnJobOpen();
            if (s_prn.pendLen >= PRN_CHUNK) prnJobWrite();
            if (c == 0x0C && s_prn.splitFf) { prnJobClose(); break; }
        }
        if (s_prn.jobOpen && (s_prn.flushReq || (int64_t) (prnNowUs() - s_prn.lastByteUs) > (int64_t) s_prn.idleS * 1000000ll))
            prnJobClose();
        s_prn.flushReq = 0;
        if (s_prn.fwdState != FWD_IDLE)
            prnForwardStep();
    }
}

void BBCPrinter_DbgStatus(void)
{
    if (!s_prn.enable) { debugf("BBC PRN: interface not enabled\n"); return; }
    debugf("BBC PRN: %s, spool '%s', idle %u s%s%s%s - VIA ora=%02X ddra=%02X pcr=%02X ifr1=%u ier1=%u ack %s; %lu bytes captured, %lu dropped, ring %lu pending, %lu jobs%s%s, forward %s (%lu failed)\n",
           s_prn.real ? "REAL (host's own port)" : "VIRTUAL", s_prn.dir, (unsigned) s_prn.idleS, s_prn.splitFf ? ", split at FF" : "",
           s_prn.jobOpen ? ", job open: " : "", s_prn.jobOpen ? s_prn.jobName : "",
           s_prn.ora, s_prn.ddra, s_prn.pcr, s_prn.ifr1, s_prn.ier1, s_prn.ackPending ? "pending" : "idle",
           (unsigned long) s_prn.bytes, (unsigned long) s_prn.dropped, (unsigned long) ((s_prn.head + PRN_RING - s_prn.tail) % PRN_RING),
           (unsigned long) s_prn.jobs, s_prn.jobOpen ? " (+1 open, " : "", s_prn.jobOpen ? "bytes so far)" : "",
           s_prn.fwdIp ? s_prn.forward : "off", (unsigned long) s_prn.fwdFail);
}
