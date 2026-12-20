/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCTeletext.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual Acorn Teletext adapter (ANC02) on the 1 MHz bus, FRED
//                  $FC10-$FC13, the register model BeebEm derived from the adapter's service manual:
//                    $FC10 read  : status - bit 7 INT (latched at the end of the data entry window),
//                                  bit 6 DOR (INT still standing when the next window opened), bit 5
//                                  DEW (live, high for the 17 lines of the window), bit 4 FSYN (latched
//                                  at field sync), bits 0-3 the option links (read 1, left open).
//                    $FC10 write : control latch - bits 0-1 channel, bit 2 teletext enable, bit 3
//                                  interrupt enable, bit 4 AFC, bit 5 spare.
//                    $FC11 write : row counter (0-15), column reset.
//                    $FC12       : the byte at row/column, the column stepping on (wraps at 64).
//                    $FC13       : either access clears INT, DOR and FSYN.
//                  Each field (50 Hz) the window delivers up to 16 packets into the row buffer: byte 0
//                  the framing code $27, then the 42 bytes of the packet (magazine/row address and 40
//                  characters, Hamming and parity coded as broadcast - the ROM decodes them). The
//                  Teletext ROM reads the rows after each INT.
//                  Sources, one per channel, served by Core 0 into a ring of fields in the PSRAM arena
//                  which the Core 1 field machine drains: an SD capture file (BeebEm layout, 860-byte
//                  fields of 20 x 43-byte packets with the first three skipped, or a raw .t42 stream
//                  of 42-byte packets taken 16 to a field), looping at the end; or a teletext packet
//                  server over TCP (frames of two fields of 16 x 42 bytes - what BeebEm and the
//                  vbit2 / raspi-teletext servers exchange), reconnecting every 5 s. Only the selected
//                  channel is served (one ESP32 socket is spare); a channel change switches source.
//                  Included textually by M6502CPU.c.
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

#include "drivers/Acorn/BBCTeletext.h"
#include "psramArena.h"

extern volatile uint8_t g_servicesReady;

#define TTX_ROWS            16u
#define TTX_ROW_BYTES       64u
#define TTX_PKT             42u                       // a teletext packet: 2 address bytes + 40 characters.
#define TTX_PKT_PAD         43u                       // the capture-file packet: 42 bytes and a pad byte.
#define TTX_FILE_FIELD      860u                      // capture file: 20 x 43 bytes per field...
#define TTX_FILE_SKIP       (3u * TTX_PKT_PAD)        // ...of which packets 3-18 are the window's 16.
#define TTX_T42_FIELD       (TTX_ROWS * TTX_PKT)      // raw .t42 and the packet servers: 16 x 42 = 672 per field.
#define TTX_SLOT            (TTX_ROWS * TTX_PKT_PAD)  // ring slot: 16 packets in the padded layout (688).
#define TTX_RING            32u                       // fields buffered ahead of the picture (0.64 s).
#define TTX_AHEAD           24u                       // Core 0 tops the ring up to this many.
#define TTX_FILE_BURST      8u                        // capture-file fields per SD read (6880 bytes, one SPI burst).
#define TTX_STAGE           (TTX_FILE_BURST * TTX_FILE_FIELD)   // staging area, also the TCP accumulator (6880).
#define TTX_TRACE_N         256u                      // register-access trace entries (op, value, 6502 PC) - 1 KB after the staging area.
#define TTX_SOCK            0                         // ESP32 socket (4 exist: RS423 1, printer 2, Econet 3).
#define TTX_IRQ_BIT         0x08                      // our bit of g_m6502BusIrq (Winchester 0, printer 1, RS423 2).
#define TTX_RETRY_MS        5000u                     // source retry (missing file, TCP reconnect).
#define TTX_STATUS_MS       1000u                     // TCP liveness query interval.
#define TTX_RECV_MS         40u                       // TCP receive window interval (two fields' worth).
#define TTX_FIELD_US        20000u                    // 50 Hz.
#define TTX_FS_TO_DEW_US    300u                      // SAA5030: DEW ~290 / 320 us after field sync.
#define TTX_DEW_US          1088u                     // the window: 17 video lines.

// Status bits.
#define ST_LINKS            0x0F
#define ST_FSYN             0x10
#define ST_DEW              0x20
#define ST_DOR              0x40
#define ST_INT              0x80
#define ST_LATCHES          (ST_INT | ST_DOR | ST_FSYN)
// Control latch.
#define CR_CHAN             0x03
#define CR_ENABLE           0x04
#define CR_IE               0x08

enum { SRC_NONE = 0, SRC_FILE, SRC_T42, SRC_TCP };
enum { FS_FIELD = 0, FS_FSYNC, FS_DEW };
enum { TTS_CLOSED = 0, TTS_SIZE, TTS_READY, TTS_OPEN, TTS_UP, TTS_RETRY };

typedef struct
{
    uint8_t     kind;                  // SRC_*.
    char        spec[96];              // the SD path or the tcp:// URL as configured.
    uint32_t    ip;                    // TCP: network byte order.
    uint16_t    port;
} t_TtxChan;

static struct
{
    uint8_t     enable;
    t_TtxChan   ch[BBCTTX_CHANNELS];
    t_M6502CPU *cpu;
    // The chip (Core 1).
    uint8_t     status, ctrl, rowPtr, colPtr;
    uint8_t     fstate;
    uint64_t    nextUs;
    uint8_t     rows[TTX_ROWS][TTX_ROW_BYTES];
    // The field ring (PSRAM arena): Core 0 fills at head, Core 1 drains at tail. A slot carries the
    // source generation it was filled under; a channel change bumps the generation and the drain skips
    // what the previous source left (no lock needed).
    uint8_t    *ring;
    uint8_t    *stage;
    uint8_t    *trace;                 // TTX_TRACE_N x 4: [0] reg | 0x80 write, [1] value, [2..3] PC.
    volatile uint32_t trHead;
    volatile uint32_t head, tail;
    volatile uint8_t  gen;
    volatile uint8_t  slotGen[TTX_RING];
    volatile uint8_t  srcOpen;         // the selected channel has a signal (sync and INT only then, as BeebEm).
    // The source (Core 0).
    uint8_t     srcChan, srcKind, srcState;
    uint32_t    fileFields, fileField; // capture file: fields in it, the next to read.
    uint32_t    stageLen;              // TCP: bytes accumulated in the staging area.
    uint32_t    tLastMs, tStatMs, tRecvMs;
    // Counters.
    uint32_t    fields, fieldsEmpty, packets, irqs, skipped, errors, reconnects;
    uint32_t    lastField;             // fields at the previous poll (rate).
    // Events for the poll.
    uint8_t     evInit, evChan, evOpen, evFail, evDown, evChange, evChangeChan;
} s_ttx;

static inline uint64_t ttxNowUs(void)
{
    #ifndef BUILD_SIM
    uint32_t hi, lo;
    do { hi = timer_hw->timerawh; lo = timer_hw->timerawl; } while (timer_hw->timerawh != hi);
    return (((uint64_t) hi << 32) | lo);
    #else
    return (time_us_64());
    #endif
}

static inline uint32_t ttxRingCount(void)
{
    return ((s_ttx.head + TTX_RING - s_ttx.tail) % TTX_RING);
}

// Our bit of the bus-devices IRQ word (both writers run on Core 1): INT standing with interrupts enabled.
static inline void __not_in_flash_func(ttxIrq)(void)
{
    uint8_t v = g_m6502BusIrq, was = v;
    if ((s_ttx.status & ST_INT) && (s_ttx.ctrl & CR_IE)) v |= TTX_IRQ_BIT; else v &= (uint8_t) ~TTX_IRQ_BIT;
    g_m6502BusIrq = v;
    if ((v & ~was) & TTX_IRQ_BIT) s_ttx.irqs++;
}

// ---------------------------------------------------------------------------------------------------
// The register model (Core 1, bus speed). Every access is logged with the 6502 PC ('bbc ttx' prints the
// tail): the Teletext ROM probes the adapter at reset and disables itself on the wrong answer.
// ---------------------------------------------------------------------------------------------------
static inline void __not_in_flash_func(ttxTrace)(uint8_t op, uint8_t val, uint16_t pc)
{
    uint8_t *e = s_ttx.trace + (s_ttx.trHead % TTX_TRACE_N) * 4u;
    e[0] = op; e[1] = val; e[2] = (uint8_t) pc; e[3] = (uint8_t) (pc >> 8);
    s_ttx.trHead++;
}

static uint8_t *__not_in_flash_func(bbcTtxFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t reg = (uint8_t) (addr & 0x03), v = 0;
    switch (reg)
    {
        case 0x00:
            if (read)
            {
                v = s_ttx.status;
                if (s_ttx.fstate == FS_DEW && s_ttx.srcOpen) v |= ST_DEW;
                break;
            }
            if ((data ^ s_ttx.ctrl) & CR_CHAN) s_ttx.evChan = 1;
            s_ttx.ctrl = data & 0x3F;
            ttxIrq();
            break;
        case 0x01:
            if (read) break;                                             // undefined on the hardware: 0.
            s_ttx.rowPtr = data & 0x0F;
            s_ttx.colPtr = 0;
            break;
        case 0x02:
        {
            uint8_t *p = &s_ttx.rows[s_ttx.rowPtr][s_ttx.colPtr];
            s_ttx.colPtr = (uint8_t) ((s_ttx.colPtr + 1u) & 0x3F);
            if (read) { v = *p; break; }
            *p = data;
            break;
        }
        default:                                                         // $FC13: either access clears the latches.
            s_ttx.status &= (uint8_t) ~ST_LATCHES;
            ttxIrq();
            break;
    }
    ttxTrace((uint8_t) (reg | (read ? 0 : 0x80)), read ? v : data, cpu->_M6502.pc);
    return (read ? (uint8_t *)(uintptr_t) v : NULL);
}

// The data entry window opens: the next field from the ring into the row buffer (teletext enabled), the
// pointers home. Stale slots (the previous source's) are stepped over.
static void __not_in_flash_func(ttxWindow)(void)
{
    uint8_t gen = s_ttx.gen;
    while (s_ttx.tail != s_ttx.head && s_ttx.slotGen[s_ttx.tail] != gen)
        s_ttx.tail = (s_ttx.tail + 1u) % TTX_RING;
    if (s_ttx.tail == s_ttx.head)
    {
        s_ttx.fieldsEmpty++;
        return;
    }
    if (s_ttx.ctrl & CR_ENABLE)
    {
        const uint8_t *slot = s_ttx.ring + s_ttx.tail * TTX_SLOT;
        for (uint32_t r = 0; r < TTX_ROWS; r++, slot += TTX_PKT_PAD)
        {
            if (slot[0] == 0)
                continue;                                                // no packet on this line.
            uint8_t *row = s_ttx.rows[r];
            row[0] = 0x27;                                               // the framing code, as the SAA5040 stores it.
            for (uint32_t i = 0; i < TTX_PKT; i++)
                row[1 + i] = slot[i];
            s_ttx.packets++;
        }
        s_ttx.rowPtr = 0;
        s_ttx.colPtr = 0;
    }
    s_ttx.tail = (s_ttx.tail + 1u) % TTX_RING;
}

// The 50 Hz field machine: field sync -> the window (rows filled, DOR if INT still stands) -> INT at the
// window's end, IRQ if enabled. Sync, DOR and INT only while the selected channel has a signal.
void __not_in_flash_func(BBCTeletext_FastTick)(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_ttx.enable)
        return;
    uint64_t now = ttxNowUs();
    if ((int64_t) (now - s_ttx.nextUs) < 0)
        return;
    switch (s_ttx.fstate)
    {
        case FS_FIELD:
            s_ttx.fstate = FS_FSYNC;
            if (s_ttx.srcOpen) s_ttx.status |= ST_FSYN;
            s_ttx.nextUs += TTX_FS_TO_DEW_US;
            break;
        case FS_FSYNC:
            s_ttx.fstate = FS_DEW;
            if (s_ttx.srcOpen)
                s_ttx.status = (uint8_t) ((s_ttx.status & ~ST_DOR) | ((s_ttx.status & ST_INT) >> 1));
            ttxWindow();
            s_ttx.nextUs += TTX_DEW_US;
            break;
        default:
            s_ttx.fstate = FS_FIELD;
            if (s_ttx.srcOpen) { s_ttx.status |= ST_INT; ttxIrq(); }
            s_ttx.fields++;
            s_ttx.nextUs += TTX_FIELD_US - TTX_FS_TO_DEW_US - TTX_DEW_US;
            break;
    }
    if ((int64_t) (now - s_ttx.nextUs) > (int64_t) (2u * TTX_FIELD_US))   // the core was held: fall back into step.
        s_ttx.nextUs = now;
}

// ---------------------------------------------------------------------------------------------------
// Configuration and lifecycle.
// ---------------------------------------------------------------------------------------------------
void BBCTeletext_SetConfig(uint8_t enable)
{
    s_ttx.enable = enable;
}

void BBCTeletext_SetChannel(uint8_t channel, const char *source)
{
    if (channel >= BBCTTX_CHANNELS)
        return;
    t_TtxChan *c = &s_ttx.ch[channel];
    memset(c, 0, sizeof(*c));
    if (source == NULL || source[0] == 0)
        return;
    strncpy(c->spec, source, sizeof(c->spec) - 1);
    if (strncasecmp(source, "tcp://", 6) == 0)
    {
        unsigned a, b, cc, d, port = 19761u + channel;
        if (sscanf(source + 6, "%u.%u.%u.%u:%u", &a, &b, &cc, &d, &port) >= 4 && a < 256 && b < 256 && cc < 256 && d < 256 && port < 65536)
        {
            c->kind = SRC_TCP;
            c->ip   = (uint32_t) a | ((uint32_t) b << 8) | ((uint32_t) cc << 16) | ((uint32_t) d << 24);
            c->port = (uint16_t) port;
        }
        return;
    }
    size_t n = strlen(source);
    c->kind = (n > 4 && strcasecmp(source + n - 4, ".t42") == 0) ? SRC_T42 : SRC_FILE;
}

static void ttxSrcClose(void);

// The web GUI's view (INF): the source of each channel and the channel the ROM has tuned.
static void ttxNameHook(int chan, char *buf, int len)
{
    if (chan < 0 || chan >= BBCTTX_CHANNELS || len <= 0) return;
    strncpy(buf, s_ttx.ch[chan].spec, (size_t) len - 1);
    buf[len - 1] = '\0';
}

static int32_t ttxSelHook(void) { return (s_ttx.ctrl & CR_CHAN); }

// A new source for a channel from the web GUI (Core 0, the same loop that serves the source): the channel
// on air is closed first and the service reopens it from the new spec; the ring empties under a new
// generation so nothing of the old recording reaches the window.
void BBCTeletext_ChangeChannel(uint8_t channel, const char *source)
{
    if (!s_ttx.enable || channel >= BBCTTX_CHANNELS)
        return;
    if (channel == s_ttx.srcChan)
    {
        ttxSrcClose();
        s_ttx.srcChan = 0xFF;
    }
    BBCTeletext_SetChannel(channel, source);
    s_ttx.evChangeChan = channel;
    s_ttx.evChange     = 1;
}

void BBCTeletext_Remap(t_M6502CPU *cpu)
{
    if (!s_ttx.enable)
        return;
    // $FC00-$FDFF (FRED and JIM) is physical until a device lives in it: promote it to a per-byte PTR
    // block, every other byte still the bus (the Winchester and JIM cards do the same; whichever comes first).
    if (((cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFC00;
        for (uint32_t a = 0xFC00; a <= 0xFDFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = 0xFC10; a <= 0xFC13; a++)
    {
        cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_FUNC << 24) | 0xFC00;
        M6502_SET_MEMIO(cpu, a, bbcTtxFunc);
    }
}

static void ttxChipReset(void)
{
    s_ttx.status = ST_LINKS;                      // the links read 1 (left open on the adapter).
    s_ttx.ctrl   = 0;
    s_ttx.rowPtr = 0;
    s_ttx.colPtr = 0;
    ttxIrq();
}

void BBCTeletext_Init(t_M6502CPU *cpu)
{
    if (!s_ttx.enable)
        return;
    s_ttx.cpu = cpu;
    uint32_t at = PsramArena_Alloc(TTX_RING * TTX_SLOT + TTX_STAGE + TTX_TRACE_N * 4u, "BBC-TTX field ring");
    if (at == PSRAM_ARENA_FAIL)
    {
        debugf("BBC TTX: no PSRAM for the field ring - interface disabled\n");
        s_ttx.enable = 0;
        return;
    }
    s_ttx.ring  = PSRAM_UNCACHED(&cpu->_PSRAM->RAM[at]);
    s_ttx.stage = s_ttx.ring + TTX_RING * TTX_SLOT;
    s_ttx.trace = s_ttx.stage + TTX_STAGE;
    s_ttx.trHead = 0;
    memset(s_ttx.rows, 0, sizeof(s_ttx.rows));
    s_ttx.head = s_ttx.tail = 0;
    s_ttx.gen  = 1;
    s_ttx.srcOpen  = 0;
    s_ttx.srcChan  = 0xFF;                        // no source yet: Core 0 opens channel 0's.
    s_ttx.srcState = TTS_CLOSED;
    s_ttx.fstate   = FS_FIELD;
    s_ttx.nextUs   = ttxNowUs() + TTX_FIELD_US;
    ttxChipReset();
    BBCTeletext_Remap(cpu);
    g_ttxNameHook = ttxNameHook;                  // INF: the web GUI's Teletext menu.
    g_ttxSelHook  = ttxSelHook;
    g_ttxChannels = BBCTTX_CHANNELS;
    s_ttx.evInit = 1;
}

void BBCTeletext_HostReset(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_ttx.enable) return;
    ttxChipReset();                               // the adapter sees /RST: latch cleared, channel 0 (the source follows).
}

uint8_t BBCTeletext_Enabled(void) { return (s_ttx.enable); }

// ---------------------------------------------------------------------------------------------------
// Core 0 service: the selected channel's source into the ring.
// ---------------------------------------------------------------------------------------------------
static void ttxSlotFromPadded(uint8_t *slot, const uint8_t *src)          // capture-file layout: 16 x 43, as is.
{
    for (uint32_t i = 0; i < TTX_SLOT; i++) slot[i] = src[i];
}

static void ttxSlotFromRaw(uint8_t *slot, const uint8_t *src)             // 16 x 42 -> 16 x 43 (pad byte 0).
{
    for (uint32_t r = 0; r < TTX_ROWS; r++, slot += TTX_PKT_PAD, src += TTX_PKT)
    {
        for (uint32_t i = 0; i < TTX_PKT; i++) slot[i] = src[i];
        slot[TTX_PKT] = 0;
    }
}

static void ttxSrcClose(void)
{
    uint8_t st = 0;
    if (s_ttx.srcKind == SRC_TCP && (s_ttx.srcState == TTS_UP || s_ttx.srcState == TTS_OPEN))
        ESP_netSocket(TTX_SOCK, 0x10, 1, 0, 0, &st);
    s_ttx.srcOpen  = 0;
    s_ttx.srcKind  = SRC_NONE;
    s_ttx.srcState = TTS_CLOSED;
    s_ttx.stageLen = 0;
    s_ttx.gen++;                                  // whatever is in the ring belongs to the old source.
    if (s_ttx.gen == 0) s_ttx.gen = 1;
}

static void ttxSrcOpen(uint8_t chan)
{
    s_ttx.srcChan  = chan;
    s_ttx.srcKind  = s_ttx.ch[chan].kind;
    s_ttx.srcState = (s_ttx.srcKind == SRC_NONE) ? TTS_CLOSED : (s_ttx.srcKind == SRC_TCP ? TTS_OPEN : TTS_SIZE);
    s_ttx.fileField = 0;
    s_ttx.tLastMs   = 0;
}

void BBCTeletext_Core0Service(void)
{
    if (!s_ttx.enable || !g_servicesReady)
        return;
    uint32_t nowMs = to_ms_since_boot(get_absolute_time());
    uint8_t  st = 0;
    uint8_t  want = s_ttx.ctrl & CR_CHAN;
    if (want != s_ttx.srcChan)
    {
        ttxSrcClose();
        ttxSrcOpen(want);
    }
    const t_TtxChan *c = &s_ttx.ch[s_ttx.srcChan];
    switch (s_ttx.srcKind)
    {
        case SRC_FILE:
        case SRC_T42:
        {
            uint32_t fieldBytes = (s_ttx.srcKind == SRC_T42) ? TTX_T42_FIELD : TTX_FILE_FIELD;
            if (s_ttx.srcState == TTS_RETRY)
            {
                if (nowMs - s_ttx.tLastMs < TTX_RETRY_MS) break;
                s_ttx.srcState = TTS_SIZE;
            }
            if (s_ttx.srcState == TTS_SIZE)
            {
                uint32_t size = 0; bool isDir = false;
                s_ttx.fileFields = 0;
                if (ESP_fileSize(c->spec, &size, &isDir) && !isDir)
                    s_ttx.fileFields = size / fieldBytes;
                if (s_ttx.fileFields == 0)
                {
                    s_ttx.evFail = 1; s_ttx.srcState = TTS_RETRY; s_ttx.tLastMs = nowMs;
                    break;
                }
                s_ttx.fileField = 0;
                s_ttx.srcState  = TTS_READY;
                s_ttx.srcOpen   = 1;
                s_ttx.evOpen    = 1;
            }
            // Top the ring up, a burst per pass so Core 0 keeps serving the other devices.
            uint32_t count = ttxRingCount();
            if (count >= TTX_AHEAD)
                break;
            uint32_t n = TTX_RING - 1u - count;
            if (n > TTX_FILE_BURST) n = TTX_FILE_BURST;
            if (n > s_ttx.fileFields - s_ttx.fileField) n = s_ttx.fileFields - s_ttx.fileField;
            if (n == 0) { s_ttx.fileField = 0; break; }                   // the end: loop.
            if (ESP_readFileAt(c->spec, s_ttx.fileField * fieldBytes, s_ttx.stage, n * fieldBytes) != (int) (n * fieldBytes))
            {
                s_ttx.errors++;
                s_ttx.srcOpen = 0; s_ttx.evDown = 1; s_ttx.srcState = TTS_RETRY; s_ttx.tLastMs = nowMs;
                break;
            }
            for (uint32_t f = 0; f < n; f++)
            {
                uint8_t *slot = s_ttx.ring + s_ttx.head * TTX_SLOT;
                if (s_ttx.srcKind == SRC_T42) ttxSlotFromRaw(slot, s_ttx.stage + f * TTX_T42_FIELD);
                else                          ttxSlotFromPadded(slot, s_ttx.stage + f * TTX_FILE_FIELD + TTX_FILE_SKIP);
                s_ttx.slotGen[s_ttx.head] = s_ttx.gen;
                s_ttx.head = (s_ttx.head + 1u) % TTX_RING;
            }
            s_ttx.fileField += n;
            if (s_ttx.fileField >= s_ttx.fileFields) s_ttx.fileField = 0;
            watchdog_update();
            break;
        }
        case SRC_TCP:
            switch (s_ttx.srcState)
            {
                case TTS_OPEN:
                    if (!ESP_netSocket(TTX_SOCK, 0x01, 1, 0, 0, &st) || st != 0x13) { s_ttx.evFail = 1; s_ttx.srcState = TTS_RETRY; s_ttx.tLastMs = nowMs; break; }
                    if (!ESP_netSocket(TTX_SOCK, 0x04, 1, c->ip, c->port, &st) || st != 0x17) { ESP_netSocket(TTX_SOCK, 0x10, 1, 0, 0, &st); s_ttx.evFail = 1; s_ttx.srcState = TTS_RETRY; s_ttx.tLastMs = nowMs; break; }
                    s_ttx.srcState = TTS_UP; s_ttx.srcOpen = 1; s_ttx.evOpen = 1; s_ttx.stageLen = 0;
                    s_ttx.tRecvMs = nowMs; s_ttx.tStatMs = nowMs;
                    break;
                case TTS_UP:
                {
                    if (nowMs - s_ttx.tRecvMs >= TTX_RECV_MS && s_ttx.stageLen < TTX_STAGE)
                    {
                        s_ttx.tRecvMs = nowMs;
                        uint32_t got = 0;
                        if (ESP_netRecv(TTX_SOCK, s_ttx.stage + s_ttx.stageLen, TTX_STAGE - s_ttx.stageLen, &got) && got)
                            s_ttx.stageLen += got;
                    }
                    // Whole fields into the ring; a full ring drops the field (the picture stays within 0.6 s of live).
                    uint32_t used = 0;
                    while (s_ttx.stageLen - used >= TTX_T42_FIELD)
                    {
                        if (ttxRingCount() < TTX_RING - 1u)
                        {
                            uint8_t *slot = s_ttx.ring + s_ttx.head * TTX_SLOT;
                            ttxSlotFromRaw(slot, s_ttx.stage + used);
                            s_ttx.slotGen[s_ttx.head] = s_ttx.gen;
                            s_ttx.head = (s_ttx.head + 1u) % TTX_RING;
                        }
                        else
                            s_ttx.skipped++;
                        used += TTX_T42_FIELD;
                    }
                    if (used)
                    {
                        uint32_t rest = s_ttx.stageLen - used;
                        for (uint32_t i = 0; i < rest; i++) s_ttx.stage[i] = s_ttx.stage[used + i];
                        s_ttx.stageLen = rest;
                    }
                    if (nowMs - s_ttx.tStatMs >= TTX_STATUS_MS)
                    {
                        s_ttx.tStatMs = nowMs;
                        if (ESP_netSocket(TTX_SOCK, 0x20, 1, 0, 0, &st) && st != 0x17)
                        {
                            ESP_netSocket(TTX_SOCK, 0x10, 1, 0, 0, &st);
                            s_ttx.srcOpen = 0; s_ttx.evDown = 1; s_ttx.srcState = TTS_RETRY; s_ttx.tLastMs = nowMs;
                        }
                    }
                    break;
                }
                case TTS_RETRY:
                    if (nowMs - s_ttx.tLastMs < TTX_RETRY_MS) break;
                    s_ttx.reconnects++;
                    s_ttx.srcState = TTS_OPEN;
                    break;
                default:
                    s_ttx.srcState = TTS_OPEN;
                    break;
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------------------------------
// Reporting (Core 1 poll) and the debug shell.
// ---------------------------------------------------------------------------------------------------
static const char *ttxKindName(uint8_t kind)
{
    switch (kind)
    {
        case SRC_FILE: return ("capture file");
        case SRC_T42:  return ("t42 stream");
        case SRC_TCP:  return ("packet server");
        default:       return ("no signal");
    }
}

void BBCTeletext_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_ttx.enable)
        return;
    if (s_ttx.evInit)
    {
        s_ttx.evInit = 0;
        char line[256]; int ll = snprintf(line, sizeof(line), "BBC TTX: teletext adapter at $FC10-$FC13 - channels:");
        for (uint32_t i = 0; i < BBCTTX_CHANNELS && ll < (int) sizeof(line) - 1; i++)
            ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %lu=%s", (unsigned long) i, s_ttx.ch[i].kind ? s_ttx.ch[i].spec : "-");
        debugf("%s\n", line);
    }
    if (s_ttx.evChange) { s_ttx.evChange = 0; debugf("BBC TTX: channel %u source now %s (web GUI)\n", (unsigned) s_ttx.evChangeChan, s_ttx.ch[s_ttx.evChangeChan].kind ? s_ttx.ch[s_ttx.evChangeChan].spec : "none"); }
    if (s_ttx.evChan) { s_ttx.evChan = 0; debugf("BBC TTX: channel %u selected (%s)\n", (unsigned) (s_ttx.ctrl & CR_CHAN), ttxKindName(s_ttx.ch[s_ttx.ctrl & CR_CHAN].kind)); }
    if (s_ttx.evOpen)
    {
        s_ttx.evOpen = 0;
        if (s_ttx.srcKind == SRC_TCP) debugf("BBC TTX: channel %u - connected to %s\n", (unsigned) s_ttx.srcChan, s_ttx.ch[s_ttx.srcChan].spec);
        else debugf("BBC TTX: channel %u - '%s', %lu fields (%s), looping\n", (unsigned) s_ttx.srcChan, s_ttx.ch[s_ttx.srcChan].spec, (unsigned long) s_ttx.fileFields, ttxKindName(s_ttx.srcKind));
    }
    if (s_ttx.evFail) { s_ttx.evFail = 0; debugf("BBC TTX: channel %u - '%s' %s - retrying every %lu s\n", (unsigned) s_ttx.srcChan, s_ttx.ch[s_ttx.srcChan].spec, s_ttx.srcKind == SRC_TCP ? "refused the connection" : "missing or empty", (unsigned long) (TTX_RETRY_MS / 1000u)); }
    if (s_ttx.evDown) { s_ttx.evDown = 0; debugf("BBC TTX: channel %u - %s - retrying\n", (unsigned) s_ttx.srcChan, s_ttx.srcKind == SRC_TCP ? "server gone" : "read failed"); }
}

void BBCTeletext_DbgStatus(void)
{
    if (!s_ttx.enable) { debugf("BBC TTX: interface not enabled\n"); return; }
    debugf("BBC TTX: control %02X (channel %u, teletext %s, interrupts %s), status %02X%s, row %u col %u, IRQ line %s\n",
           s_ttx.ctrl, (unsigned) (s_ttx.ctrl & CR_CHAN), (s_ttx.ctrl & CR_ENABLE) ? "on" : "off", (s_ttx.ctrl & CR_IE) ? "on" : "off",
           s_ttx.status, s_ttx.fstate == FS_DEW ? " (in the window)" : "", s_ttx.rowPtr, s_ttx.colPtr,
           (g_m6502BusIrq & TTX_IRQ_BIT) ? "ASSERTED" : "clear");
    debugf("BBC TTX: %lu fields (%lu without data), %lu packets, %lu interrupts; ring %lu/%lu ahead, %lu skipped, %lu read errors, %lu reconnects\n",
           (unsigned long) s_ttx.fields, (unsigned long) s_ttx.fieldsEmpty, (unsigned long) s_ttx.packets, (unsigned long) s_ttx.irqs,
           (unsigned long) ttxRingCount(), (unsigned long) (TTX_RING - 1u), (unsigned long) s_ttx.skipped, (unsigned long) s_ttx.errors, (unsigned long) s_ttx.reconnects);
    for (uint32_t i = 0; i < BBCTTX_CHANNELS; i++)
    {
        const t_TtxChan *c = &s_ttx.ch[i];
        char line[256]; int ll = snprintf(line, sizeof(line), "BBC TTX: channel %lu: %s%s%s", (unsigned long) i, ttxKindName(c->kind), c->kind ? " " : "", c->kind ? c->spec : "");
        if (i == s_ttx.srcChan && ll < (int) sizeof(line) - 1)
        {
            if (c->kind == SRC_TCP)       ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " - %s", s_ttx.srcState == TTS_UP ? "connected" : s_ttx.srcState == TTS_RETRY ? "down, retrying" : "connecting");
            else if (c->kind != SRC_NONE) ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " - %s, field %lu of %lu", s_ttx.srcState == TTS_READY ? "playing" : s_ttx.srcState == TTS_RETRY ? "not readable, retrying" : "opening", (unsigned long) s_ttx.fileField, (unsigned long) s_ttx.fileFields);
            if (ll < (int) sizeof(line) - 1) ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " (selected)");
        }
        debugf("%s\n", line);
    }
    // The last 48 register accesses, oldest first: S=status read C=control write R=row write D=data read
    // d=data write X=clear ($FC13), value@PC.
    uint32_t n = s_ttx.trHead < 48u ? s_ttx.trHead : 48u;
    if (n == 0) { debugf("BBC TTX: no register access yet\n"); return; }
    static const char opCh[8] = {'S', '?', 'D', 'X', 'C', 'R', 'd', 'X'};
    char line[200]; int ll = 0;
    debugf("BBC TTX: last %lu accesses (S=status-rd C=control-wr R=row-wr D=data-rd d=data-wr X=clear, val@pc):\n", (unsigned long) n);
    for (uint32_t i = s_ttx.trHead - n, k = 0; i < s_ttx.trHead; i++, k++)
    {
        const uint8_t *e = s_ttx.trace + (i % TTX_TRACE_N) * 4u;
        uint8_t op = (uint8_t) ((e[0] & 3u) | ((e[0] & 0x80u) ? 4u : 0u));
        ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %c%02X@%02X%02X", opCh[op], e[1], e[3], e[2]);
        if ((k % 12u) == 11u || i + 1 == s_ttx.trHead) { debugf("BBC TTX:%s\n", line); ll = 0; }
    }
}
