/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCCMT.c
// Created:         Sept 2026
// Author(s):       Philip Smart
// Description:     Virtual cassette (UEF tape deck) for the BBC persona.
//
//                  The BBC loads tape through the 6850 ACIA ($FE08/09) fed by the Serial ULA
//                  ($FE10: b0-2 TX baud, b3-5 RX baud, b6 RS423-not-cassette, b7 motor relay).
//                  Loading is INTERRUPT driven: the MOS enables the ACIA RX interrupt and consumes
//                  bytes (and DCD carrier-detect events) from its IRQ handler. This interface
//                  virtualises the ACIA + SERPROC with per-byte FUNC entries and plays a UEF tape
//                  image from the SD card into it, raising a VIRTUAL IRQ line (g_m6502VirtIrq -
//                  OR-ed with the physical /IRQ at the core's per-instruction sample) at real
//                  1200/300-baud pacing. Writes still pass to the physical ACIA/ULA, so the real
//                  motor relay clicks. Register semantics follow B-em 0.6 (6850ACIA.C/SERIAL.C),
//                  which the MOS CFS LOAD is proven against: carrier -> DCD+IRQ, data start -> DCD
//                  low, per byte -> RDRF+IRQ, DCD status bit cleared by the two-status-read dance.
//
//                  SAVE (B-em 0.6 has NO transmit model - its data write clears TDRE for ever, so
//                  the TX side is modelled from the MOS 1.20 ROM itself, 2026-10-02): the CFS SAVE
//                  is TRANSMIT-INTERRUPT driven. File start ($FBE2) resets the ACIA and writes the
//                  $AA dummy byte with interrupts off; each block ($F7EC) then writes control
//                  $30|fmt = TRANSMIT INTERRUPT ENABLE and the main loop parks a byte in $BD and
//                  spins at $F884 on 'BIT $C0'. The ONLY writer of $C0 is the IRQ path: $DC93 reads
//                  the status register and needs bit 7 (IRQ) set, then $F588 'DEC $C0' releases
//                  the loop and sends $BD when TDRE is set. So the virtual ACIA must (a) raise the
//                  status IRQ bit + the virtual IRQ line whenever TDRE is set with TIE on, (b) drop
//                  TDRE on a data write and re-assert it one byte time later (8.33ms at 1200 baud,
//                  33ms at 300 = CR divide 64) from a tick that runs even with NO tape in the deck,
//                  and (c) never let the PHYSICAL ACIA interrupt: it gets the control byte with the
//                  three interrupt-enable bits masked, otherwise the real chip asserts /IRQ that the
//                  MOS cannot see in the virtual status register = an IRQ storm (the 'save hang').
//                  The captured stream is encoded to UEF: a lone $AA run between carriers becomes a
//                  0111 chunk, data runs 0100, carriers 0110; the file is named from the $2A-prefixed
//                  CFS block header.
//
//                  UEF: chunked format, optionally gzipped (inflated in place via zlib's puff -
//                  no malloc, gzip header walked by hand). Chunks served: 0100 implicit data,
//                  0104 defined data, 0110 carrier, 0111 carrier+dummy, 0112/0116 gaps,
//                  0113/0117 baud changes; metadata chunks skipped, unknown chunks skipped with
//                  a one-time log (unlike B-em, which exits). End of tape parks the deck; the
//                  dbgsh 'bbc tape rew' rewinds it.
//
//                  The tape file loads asynchronously over the ESP link (MSG_LOAD_RAMFILE house
//                  pattern) into a PSRAM staging buffer - a missing file reports and disables.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Sept 2026 v1.0 - Initial write.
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

#include "drivers/Acorn/BBCCMT.h"
#include "puff.h"
#include "puff.c"          // zlib contrib inflate - tiny, malloc-free; TU-local is intentional.

// PSRAM staging (the BBC persona uses < 0x6C000; the pool is 4MB).
// The four tape buffers are placed by the PSRAM arena at init (BBCCMT_Init), 2.6 MB in all - the
// largest consumer of the pool, so a configuration without a cassette frees that much for the
// others (a hard disc cache, a RAM disc).
extern volatile uint8_t g_servicesReady;   // M6502CPU.c: the SD/ESP32 link is up (the tape read waits on it).

#define CMT_TAPE_CLASS 0x10000u    // a tape region is sized to the file, rounded up to 64K: the arena pool reuses it across tapes.
#define CMT_TAPE_MAX   0x200000u   // 2 MB cap for a tape as read or inflated - bigger is refused (nothing on a cassette is).
#define CMT_REC_MAX    0x020000u   // RECORD: 128K captured ACIA TX bytes (a big game is ~40K) - taken at the first motor-on.
#define CMT_RECUEF_MAX 0x028000u   // RECORD: 160K build area for the UEF image held until written.
#define CMT_LOAD_CHUNK 8192u       // bytes per SD read while loading a tape (Core 0) - one link burst (IPCF_MAX_PAYLOAD).
static uint32_t s_cmtRawBase    = PSRAM_ARENA_BASE;   // RAM[] offsets: UEF as read from SD (a pool region sized to the file).
static uint32_t s_cmtTapeBase   = PSRAM_ARENA_BASE;   // effective UEF chunk stream: the raw region itself, or the inflated copy.
static uint32_t s_cmtRecBase    = PSRAM_ARENA_BASE;   // RECORD: captured TX bytes.
static uint32_t s_cmtRecUefBase = PSRAM_ARENA_BASE;   // RECORD: the finalised UEF image.
#define CMT_REC_SEGMAX 512         // data runs per recording (a run per CFS block pair).
#define CMT_REC_GAP_US 50000u      // >50ms between TX bytes = carrier gap (blocks ~8.3ms/byte).

// ACIA status bits (6850).
#define ACIA_RDRF  0x01
#define ACIA_TDRE  0x02
#define ACIA_DCD   0x04
#define ACIA_CTS   0x08
#define ACIA_OVRN  0x20
#define ACIA_IRQ   0x80

// Deck states.
enum { CMT_IDLE = 0, CMT_LOADING, CMT_READY, CMT_END, CMT_ERROR };

#define CMT_QUEUE_MAX 6

static struct
{
    // Config.
    uint8_t  enable;
    char     files[CMT_QUEUE_MAX][112];  // the tape carousel; empty slots skipped (112 = MAX_IC_FILENAME_LEN).
    uint8_t  curTape;
    char     file[112];      // the tape in the deck (files[curTape]).
    uint32_t speed;          // pacing divisor: 1 = authentic, N = N-times faster.
    // Deferred events - NO debugf may run in the tick or the FUNC handlers: they execute at
    // the DEEPEST point of Core 1's stack (inside m6502_run's memory dispatch) and
    // dbgCore1Push's 256-byte line buffer there overflowed the Core 1 stack into the heap -
    // the 2026-09-30 double-core crash. Handlers set flags; the poll (top-level stack) prints.
    volatile uint8_t  evMotorOn, evMotorOff, evEndOfTape, evStall, evNextTape, evTxDone;
    volatile uint16_t evUnkChunk;
    uint32_t motorEdges;
    // Load.
    uint8_t  state;
    t_M6502CPU *cpu;
    volatile uint8_t  needLoad;      // -> Core 0 service: read s_cmt.file into a pool region sized to it.
    volatile uint8_t  loadReq, loadDone;   // request sequence: a result is only used when it is the latest request's.
    volatile uint8_t  evLoaded;      // Core 0 -> poll: the read finished (loadErr / loadGot); cleared after processing.
    uint8_t  loadErr;        // 0 ok, 1 not found, 2 no PSRAM, 3 read failed, 4 over the 2 MB cap.
    uint32_t loadGot;
    uint32_t rawCap, tapeCap;        // pool regions in use (0 = none); tapeIsRaw = one region is both.
    uint8_t  tapeIsRaw;
    uint32_t recCap, recUefCap;      // the record areas (0 = not taken yet - the first motor-on takes them).
    uint8_t  recFail;
    volatile uint8_t  evRecAlloc, evRecFail;
    uint32_t size;           // effective UEF size (after inflate).
    // ACIA + SERPROC.
    uint8_t  aciaSr, aciaCr, aciaDr;
    uint8_t  serReg, motor;
    uint8_t  clearDcd;       // the B-em two-status-read DCD clear dance.
    // Parser.
    uint32_t pos;            // byte offset into the effective UEF.
    uint16_t chunkId;
    uint32_t chunkRemain;    // payload bytes still to serve in the current data chunk.
    uint8_t  inChunk;
    uint32_t baud;           // 1200 or 300 (or float override).
    uint32_t byteUs;         // us per served byte at current baud/speed.
    uint64_t nextEventUs;
    uint8_t  dummyPhase;     // 0111 chunk: 0 = pre-carrier, 1 = dummy byte, 2 = post-carrier.
    uint16_t postCycles;     // 0111: cycles after the dummy byte.
    // Record/transmit detect: the BBC's ACIA has no play/record bit; a SAVE is inferred from
    // the host WRITING the ACIA data register. While transmitting we must NOT play the loaded
    // tape into RX (the 2026-10-02 save hang: playback IRQs collided with the save loop and
    // tripped the stall guard). txActive gates the tick; txBytes counts captured TX (record
    // is a later phase - for now a SAVE completes cleanly instead of wedging).
    volatile uint8_t  detached;      // dbgsh 'bbc tape off': tick + taps unhooked (the persona's composite tick calls us regardless).
    volatile uint8_t  txActive;
    volatile uint64_t lastTxUs;
    uint32_t txBytes;
    // Transmit engine (the MOS SAVE handshake - see the header): TDRE drops on a data write and
    // comes back at txDoneUs; with TIE set that re-assertion is an interrupt.
    volatile uint8_t  txPending;     // byte in the (virtual) shift register, TDRE low.
    volatile uint64_t txDoneUs;      // when it has been shifted out.
    // Record-to-UEF capture: TX bytes land in CMT_REC_BUF; recSeg[] splits them into data runs
    // separated by carrier gaps (us). Finalized into a UEF by the poll on motor-off.
    struct { uint32_t gapUs; uint32_t len; } recSeg[CMT_REC_SEGMAX];
    uint16_t recSegCount;
    uint32_t recBytes;
    uint8_t  recOverflow;
    uint64_t motorOnUs;
    uint8_t  pendingWrite;
    uint16_t recSeq;
    char     recName[40];
    // ACIA access trace (diagnostic): the RAM handlers log every $FE08/09 access; the poll
    // prints new entries. Reveals the real LOAD/SAVE handshake the MOS performs.
    volatile uint16_t trHead, trTail;
    uint32_t *trace;         // 128 entries in the PSRAM arena: [31:24]=op(0=SRrd 1=DRrd 2=CRwr 3=DRwr) [23:16]=val [15:0]=pc
    volatile uint8_t  trace_on;
    // Diagnostics.
    uint32_t bytesServed;
    uint32_t overruns;
    uint16_t unkChunk;       // first unknown chunk id met (one-time log).
} s_cmt;

// Inline microsecond clock: direct TIMERAWH/TIMERAWL register reads, so the RAM-resident hot
// path (tick + FUNC taps, called from inside m6502_run) never calls the flash-resident SDK
// time_us_64() - keeping core 1 entirely off the flash/QMI during emulation.
static inline uint64_t cmtNowUs(void)
{
    #ifndef BUILD_SIM
    uint32_t hi, lo;
    do { hi = timer_hw->timerawh; lo = timer_hw->timerawl; } while (timer_hw->timerawh != hi);
    return (((uint64_t) hi << 32) | lo);
    #else
    return (time_us_64());
    #endif
}

// ---------------------------------------------------------------------------------------------------
// Virtual IRQ + ACIA plumbing.
// ---------------------------------------------------------------------------------------------------
static inline void __not_in_flash_func(cmtTrace)(uint8_t op, uint8_t val, uint16_t pc)
{
    if (!s_cmt.trace_on)
        return;
    uint16_t h = s_cmt.trHead;
    if (!s_cmt.trace) return;
    s_cmt.trace[h & 127] = ((uint32_t) op << 24) | ((uint32_t) val << 16) | pc;
    s_cmt.trHead = h + 1;
}

// 6850 transmit interrupt: TDRE set while CR bits 6:5 == 01 (TIE). Not latched in aciaSr (bit 7
// there is the RX/DCD latch) - derived, so it clears the instant TDRE drops or TIE goes away.
static inline uint8_t cmtTxIrq(void)
{
    return (((s_cmt.aciaCr & 0x60) == 0x20) && (s_cmt.aciaSr & ACIA_TDRE)) ? 1u : 0u;
}

// Status register as the host sees it: the RX latch plus the derived TX interrupt bit.
static inline uint8_t cmtStatus(void)
{
    return (uint8_t) (s_cmt.aciaSr | (cmtTxIrq() ? ACIA_IRQ : 0));
}

static void __not_in_flash_func(cmtUpdateIrq)(void)
{
    uint8_t rx = ((s_cmt.aciaSr & ACIA_IRQ) && (s_cmt.aciaCr & 0x80)) ? 1u : 0u;
    g_m6502VirtIrq = (uint8_t) (rx | cmtTxIrq());
}

// One transmitted byte time: the Serial ULA's cassette clock through the ACIA divider - CR
// divide-by-64 (bits 1:0 = 10, MOS $C6 = 6) is 300 baud, divide-by-16 is 1200. Honour the
// fast-play divisor: the MOS SAVE is purely interrupt paced, so a quicker TDRE is harmless.
static inline uint32_t cmtTxByteUs(void)
{
    uint32_t spd = s_cmt.speed ? s_cmt.speed : 1;
    uint32_t us  = ((s_cmt.aciaCr & 0x03) == 0x02) ? 33333u : 8333u;
    us /= spd;
    return (us ? us : 1u);
}

// Transmit tick: re-assert TDRE once the byte has shifted out; with TIE on that is the next
// interrupt the MOS SAVE loop is waiting for. RAM-resident, no tape needed (a SAVE to an empty
// deck must pace too) - called from the fast tick and the ACIA read tap.
static inline void __not_in_flash_func(cmtTxTick)(void)
{
    if (!s_cmt.txPending)
        return;
    if (cmtNowUs() < s_cmt.txDoneUs)
        return;
    s_cmt.txPending = 0;
    s_cmt.aciaSr   |= ACIA_TDRE;
    cmtUpdateIrq();
}

static void __not_in_flash_func(cmtReceive)(uint8_t val)
{
    if (s_cmt.aciaSr & ACIA_RDRF)
    {
        s_cmt.overruns++;               // MOS didn't keep up - real tape doesn't wait either.
        s_cmt.aciaSr |= ACIA_OVRN;
    }
    s_cmt.aciaDr  = val;
    s_cmt.aciaSr |= ACIA_RDRF | ACIA_IRQ;
    s_cmt.bytesServed++;
    cmtUpdateIrq();
}

static void __not_in_flash_func(cmtDcdHigh)(void)  // carrier tone begins.
{
    s_cmt.aciaSr |= ACIA_DCD | ACIA_IRQ;
    cmtUpdateIrq();
}

static void __not_in_flash_func(cmtDcdLow)(void)   // carrier ends (data or gap begins).
{
    s_cmt.aciaSr = (uint8_t) ((s_cmt.aciaSr & ~ACIA_DCD) | ACIA_IRQ);
    cmtUpdateIrq();
}

static void __not_in_flash_func(cmtSetBaud)(uint32_t baud)
{
    if (baud < 100 || baud > 19200)
        return;
    s_cmt.baud   = baud;
    uint32_t spd = s_cmt.speed ? s_cmt.speed : 1;
    s_cmt.byteUs = (10000000u / baud) / spd;      // 10-bit frames (1 start + 8 + 1 stop).
    if (s_cmt.byteUs == 0)
        s_cmt.byteUs = 1;
}

// Duration of N carrier/gap cycles: the tone runs at 2x baud.
static uint32_t __not_in_flash_func(cmtCyclesUs)(uint32_t cycles)
{
    uint32_t spd = s_cmt.speed ? s_cmt.speed : 1;
    return (uint32_t) (((uint64_t) cycles * 1000000u) / (2u * s_cmt.baud)) / spd;
}

// ---------------------------------------------------------------------------------------------------
// UEF parser / deck engine. Runs on Core 1 (the fast tick + the FUNC reads).
// ---------------------------------------------------------------------------------------------------
// The tape buffer is accessed EXCLUSIVELY through the XIP NO-CACHE-NO-ALLOC alias
// (+0x04000000: 0x11xxxxxx -> 0x15xxxxxx). RP2350's flash XIP and PSRAM share ONE cache;
// the tape's streaming reads at PSRAM +1..3MB thrash sets holding core-0 CODE lines -
// cache pressure the pre-CMT personas never generated, and the prime suspect for the
// corrupted-XIP-refill core-0 faults (2026-09-30 saga). Alias-only = zero cache pressure
// and no mixed-window coherence hazard (writes during load go uncached too).
static inline uint8_t *cmtRecBuf(t_M6502CPU *cpu)
{
    #ifndef BUILD_SIM
    return ((uint8_t *) (((uintptr_t) &cpu->_PSRAM->RAM[s_cmtRecBase]) + 0x04000000u));
    #else
    return (&cpu->_PSRAM->RAM[s_cmtRecBase]);
    #endif
}

static inline uint8_t *cmtTape(t_M6502CPU *cpu)
{
    #ifndef BUILD_SIM
    return ((uint8_t *) (((uintptr_t) &cpu->_PSRAM->RAM[s_cmtTapeBase]) + 0x04000000u));
    #else
    return (&cpu->_PSRAM->RAM[s_cmtTapeBase]);
    #endif
}

static void __not_in_flash_func(cmtTick)(t_M6502CPU *cpu)
{
    if (s_cmt.state != CMT_READY || !s_cmt.motor || (s_cmt.serReg & 0x40))
        return;                                   // no tape / motor off / RS423 selected.
    if (s_cmt.txActive)
        return;                                   // host is SAVING - don't play tape into RX.
    uint64_t now = cmtNowUs();
    if (now < s_cmt.nextEventUs)
        return;
    // STALL GUARD: an unread byte older than 2s means the program stopped consuming (crashed
    // loader / IRQs ignored). Park the deck and release the virtual IRQ line - a stuck-high
    // level would storm the guest CPU forever. A data/status access resumes play.
    if (s_cmt.aciaSr & ACIA_RDRF)
    {
        if (now - s_cmt.nextEventUs > 2000000ull)
        {
            g_m6502VirtIrq = 0;
            s_cmt.evStall  = 1;
            s_cmt.nextEventUs = now + 500000;     // re-check lazily until the reader returns.
        }
        return;                                   // never overrun: wait for the reader instead.
    }
    uint8_t *t = cmtTape(cpu);

    for (int budget = 4; budget > 0; budget--)    // serve a small burst per tick at most.
    {
        if (!s_cmt.inChunk)
        {
            if (s_cmt.pos + 6 > s_cmt.size)
            {
                s_cmt.state = CMT_END;
                cmtDcdLow();
                s_cmt.evEndOfTape = 1;            // reported (and queue-advanced) by the poll.
                return;
            }
            s_cmt.chunkId     = (uint16_t) (t[s_cmt.pos] | (t[s_cmt.pos + 1] << 8));
            s_cmt.chunkRemain = (uint32_t) (t[s_cmt.pos + 2] | (t[s_cmt.pos + 3] << 8) |
                                            (t[s_cmt.pos + 4] << 16) | ((uint32_t) t[s_cmt.pos + 5] << 24));
            s_cmt.pos    += 6;
            s_cmt.inChunk = 1;
            s_cmt.dummyPhase = 0;
            if (s_cmt.pos + s_cmt.chunkRemain > s_cmt.size)   // truncated file guard.
            {
                s_cmt.state = CMT_ERROR;
                s_cmt.evUnkChunk = 0xFFFF;        // poll reports the truncation.
                return;
            }
        }

        uint32_t p = s_cmt.pos;
        switch (s_cmt.chunkId)
        {
            case 0x0100:                          // implicit data: 8N1 bytes.
            case 0x0104:                          // defined data: 3 format bytes then data.
                if (s_cmt.chunkId == 0x0104 && s_cmt.dummyPhase == 0)
                {
                    s_cmt.dummyPhase = 1;         // consume the format triplet once.
                    if (s_cmt.chunkRemain >= 3) { s_cmt.pos += 3; s_cmt.chunkRemain -= 3; }
                    else                        { s_cmt.pos += s_cmt.chunkRemain; s_cmt.chunkRemain = 0; }
                    continue;
                }
                if (s_cmt.chunkRemain == 0) { s_cmt.inChunk = 0; continue; }
                if (s_cmt.dummyPhase != 2)        // first byte of a data chunk: carrier stops.
                {
                    cmtDcdLow();
                    s_cmt.dummyPhase = 2;
                }
                cmtReceive(t[p]);
                s_cmt.pos++;
                s_cmt.chunkRemain--;
                if (s_cmt.chunkRemain == 0)
                    s_cmt.inChunk = 0;
                s_cmt.nextEventUs = now + s_cmt.byteUs;
                return;

            case 0x0110:                          // carrier tone: u16 cycles.
            {
                uint32_t cyc = (s_cmt.chunkRemain >= 2) ? (uint32_t) (t[p] | (t[p + 1] << 8)) : 0;
                s_cmt.pos += s_cmt.chunkRemain;
                s_cmt.inChunk = 0;
                cmtDcdHigh();
                s_cmt.nextEventUs = now + cmtCyclesUs(cyc);
                return;
            }

            case 0x0111:                          // carrier + $AA dummy + carrier.
                if (s_cmt.dummyPhase == 0)
                {
                    uint32_t pre = (s_cmt.chunkRemain >= 4) ? (uint32_t) (t[p] | (t[p + 1] << 8)) : 0;
                    s_cmt.postCycles = (uint16_t) ((s_cmt.chunkRemain >= 4) ? (t[p + 2] | (t[p + 3] << 8)) : 0);
                    s_cmt.pos += s_cmt.chunkRemain;
                    s_cmt.dummyPhase  = 1;
                    cmtDcdHigh();
                    s_cmt.nextEventUs = now + cmtCyclesUs(pre);
                    return;
                }
                if (s_cmt.dummyPhase == 1)
                {
                    cmtDcdLow();
                    cmtReceive(0xAA);
                    s_cmt.dummyPhase  = 2;
                    s_cmt.nextEventUs = now + s_cmt.byteUs;
                    return;
                }
                cmtDcdHigh();
                s_cmt.inChunk     = 0;
                s_cmt.nextEventUs = now + cmtCyclesUs(s_cmt.postCycles);
                return;

            case 0x0112:                          // gap: u16 in 1/(2*baud) units.
            {
                uint32_t cyc = (s_cmt.chunkRemain >= 2) ? (uint32_t) (t[p] | (t[p + 1] << 8)) : 0;
                s_cmt.pos += s_cmt.chunkRemain;
                s_cmt.inChunk = 0;
                cmtDcdLow();
                s_cmt.nextEventUs = now + cmtCyclesUs(cyc);
                return;
            }

            case 0x0116:                          // gap: float seconds.
            {
                float f = 0;
                if (s_cmt.chunkRemain >= 4)
                    memcpy(&f, &t[p], 4);
                s_cmt.pos += s_cmt.chunkRemain;
                s_cmt.inChunk = 0;
                cmtDcdLow();
                if (f < 0 || f > 60.0f)
                    f = 0.5f;
                s_cmt.nextEventUs = now + (uint64_t) (f * 1000000.0f) / (s_cmt.speed ? s_cmt.speed : 1);
                return;
            }

            case 0x0113:                          // float baud rate change.
            {
                float f = 0;
                if (s_cmt.chunkRemain >= 4)
                    memcpy(&f, &t[p], 4);
                s_cmt.pos += s_cmt.chunkRemain;
                s_cmt.inChunk = 0;
                cmtSetBaud((uint32_t) f);
                continue;
            }

            case 0x0117:                          // u16 baud (300/1200).
            {
                uint32_t b = (s_cmt.chunkRemain >= 2) ? (uint32_t) (t[p] | (t[p + 1] << 8)) : 1200;
                s_cmt.pos += s_cmt.chunkRemain;
                s_cmt.inChunk = 0;
                cmtSetBaud(b);
                continue;
            }

            default:                              // metadata / unhandled: skip payload.
                if (!s_cmt.unkChunk && s_cmt.chunkId >= 0x0100 && s_cmt.chunkId < 0x0200)
                {
                    s_cmt.unkChunk  = s_cmt.chunkId;  // tape-class chunk we don't model: note once.
                    s_cmt.evUnkChunk = s_cmt.chunkId; // poll prints it.
                }
                s_cmt.pos += s_cmt.chunkRemain;
                s_cmt.inChunk = 0;
                continue;
        }
    }
}

// Fast-tick hook target (called from the Core 1 emulation loop every slice iteration).
// RAM-RESIDENT + idle guard: this is called from the 6502 hot loop every ~1024 cycles. It was
// flash-resident, so it added a per-slice XIP/QMI access to a loop that is otherwise 100% RAM -
// the sustained core-1 QMI traffic that (vs the games era) tipped the shared flash+PSRAM QMI
// into contention-corruption (the 2026-09-30 core-0 crash saga). The motor/ready guard makes
// the idle case (the crash's usual state) a single RAM compare with zero memory traffic.
void __not_in_flash_func(BBCCMT_FastTick)(t_M6502CPU *cpu)
{
    if (!s_cmt.enable || s_cmt.detached)
        return;
    if (s_cmt.txPending)                          // SAVE pacing - independent of the deck.
        cmtTxTick();
    if (s_cmt.state != CMT_READY || !s_cmt.motor)
        return;
    cmtTick(cpu);
}

// ---------------------------------------------------------------------------------------------------
// Virtual ACIA ($FE08-$FE0F) + SERPROC ($FE10-$FE17) FUNC handlers. Writes pass through to the
// physical devices (the real motor relay clicks); reads are served virtually while the interface
// is enabled. Register semantics follow B-em 0.6, proven against the MOS CFS.
// ---------------------------------------------------------------------------------------------------
static uint8_t *__not_in_flash_func(bbcAciaFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {
        cmtTxTick();                              // freshness: TDRE due? (SAVE pacing)
        cmtTick(cpu);                             // freshness: serve anything due before the read.
        if (addr & 1)
        {                                         // data register: read clears RDRF + IRQ.
            cmtTrace(1, s_cmt.aciaDr, cpu->_M6502.pc);
            s_cmt.aciaSr &= (uint8_t) ~(ACIA_RDRF | ACIA_IRQ | ACIA_OVRN);
            cmtUpdateIrq();
            return ((uint8_t *)(uintptr_t) s_cmt.aciaDr);
        }
        // Status register (RX latch + derived TX interrupt bit) - with the B-em DCD clear dance
        // (two status reads release the latch).
        uint8_t sr = cmtStatus();
        cmtTrace(0, sr, cpu->_M6502.pc);
        if ((s_cmt.aciaSr & ACIA_DCD) && !s_cmt.clearDcd)
            s_cmt.clearDcd = 2;
        else if (s_cmt.aciaSr & ACIA_DCD)
        {
            if (--s_cmt.clearDcd == 0)
                s_cmt.aciaSr &= (uint8_t) ~ACIA_DCD;
        }
        return ((uint8_t *)(uintptr_t) sr);
    }
    // Keep the real ACIA initialised (and transmitting into the cassette port - harmless), but
    // NEVER let it interrupt: RIE/TIE (bits 7,6,5) are masked on the way to the physical chip.
    // The virtual model owns the IRQ line; a physical ACIA interrupt is invisible in the virtual
    // status register and would storm the MOS handler (the 2026-10-02 'save hang').
    M6502CPU_writePhysicalMem(cpu, addr, (addr & 1) ? data : (uint8_t) (data & 0x1F));
    if (addr & 1)
    {
        // TX data: the host is SAVING. Suppress playback (txActive gates the tick), drop TDRE
        // for one byte time (the TX engine re-asserts it = the next TDRE interrupt the MOS SAVE
        // loop waits for), release stale RX/DCD state, and CAPTURE the byte with its timing: a
        // gap of more than CMT_REC_GAP_US between bytes means carrier tone on a real tape, which
        // splits the stream into data runs for the UEF encoder.
        uint64_t now = cmtNowUs();
        uint8_t *rec = cmtRecBuf(cpu);
        cmtTrace(3, data, cpu->_M6502.pc);
        if (!s_cmt.txActive)
        {
            s_cmt.txActive = 1;                    // save begins: first byte after motor-on.
            if (s_cmt.recSegCount < CMT_REC_SEGMAX)
            {
                s_cmt.recSeg[s_cmt.recSegCount].gapUs = (uint32_t) (now - s_cmt.motorOnUs);
                s_cmt.recSeg[s_cmt.recSegCount].len   = 0;
                s_cmt.recSegCount++;
            }
        }
        else if ((now - s_cmt.lastTxUs) > CMT_REC_GAP_US)
        {
            if (s_cmt.recSegCount < CMT_REC_SEGMAX)
            {
                s_cmt.recSeg[s_cmt.recSegCount].gapUs = (uint32_t) (now - s_cmt.lastTxUs);
                s_cmt.recSeg[s_cmt.recSegCount].len   = 0;
                s_cmt.recSegCount++;
            }
            else
                s_cmt.recOverflow = 1;
        }
        s_cmt.lastTxUs = now;
        if (s_cmt.recBytes < s_cmt.recCap && s_cmt.recSegCount > 0 && s_cmt.recSegCount <= CMT_REC_SEGMAX)
        {
            rec[s_cmt.recBytes++] = data;
            s_cmt.recSeg[s_cmt.recSegCount - 1].len++;
        }
        else
            s_cmt.recOverflow = 1;
        s_cmt.aciaSr    = (uint8_t) (s_cmt.aciaSr & ~(ACIA_TDRE | ACIA_RDRF | ACIA_DCD | ACIA_IRQ | ACIA_OVRN));
        s_cmt.txDoneUs  = now + cmtTxByteUs();
        s_cmt.txPending = 1;
        s_cmt.txBytes++;
        cmtUpdateIrq();                           // TDRE low: the TX interrupt drops here.
    }
    else
    {
        cmtTrace(2, data, cpu->_M6502.pc);
        s_cmt.aciaCr = data;
        if ((data & 0x03) == 0x03)                // master reset.
        {
            s_cmt.aciaSr    = (uint8_t) ((s_cmt.aciaSr & ACIA_CTS) | ACIA_TDRE);
            s_cmt.txPending = 0;
            s_cmt.clearDcd  = 0;
        }
        cmtUpdateIrq();                           // TIE just enabled with TDRE set = IRQ now.
    }
    return (NULL);
}

static uint8_t *__not_in_flash_func(bbcSerProcFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {                                             // B-em: a read acts like writing $FE - motor off.
        s_cmt.motor = 0;
        return ((uint8_t *)(uintptr_t) 0);
    }
    M6502CPU_writePhysicalMem(cpu, addr, data);   // the real relay clicks - authentic feel.
    s_cmt.serReg = data;
    uint8_t motorWas = s_cmt.motor;
    s_cmt.motor = (uint8_t) ((data & 0x80) ? 1 : 0);
    if (data & 0x40)
        s_cmt.aciaSr &= (uint8_t) ~ACIA_DCD;      // RS423 selected: no cassette carrier.
    else
        s_cmt.aciaSr &= (uint8_t) ~ACIA_CTS;      // cassette selected: CTS asserted.
    if (s_cmt.motor && !motorWas)
    {
        s_cmt.nextEventUs = cmtNowUs() + 100000;     // ~100ms of leader before the tape rolls.
        s_cmt.motorOnUs   = s_cmt.nextEventUs - 100000;  // leader-gap baseline for a recording.
        s_cmt.evMotorOn   = 1;
        s_cmt.motorEdges++;
    }
    if (!s_cmt.motor && motorWas)
    {
        s_cmt.evMotorOff = 1;
        if (s_cmt.txActive)
        {
            s_cmt.txActive = 0;        // save ended with the motor - re-enable playback.
            s_cmt.evTxDone = 1;        // poll reports the captured byte count.
        }
    }
    cmtUpdateIrq();
    return (NULL);
}

uint8_t *__not_in_flash_func(BBCCMT_AciaAccess)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return (bbcAciaFunc(cpu, read, addr, data));
}

uint8_t *__not_in_flash_func(BBCCMT_SerProcAccess)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return (bbcSerProcFunc(cpu, read, addr, data));
}

// ---------------------------------------------------------------------------------------------------
// Tape image intake: gzip detection + inflate (zlib puff - no malloc), UEF validation.
// ---------------------------------------------------------------------------------------------------
static void cmtProcessImage(t_M6502CPU *cpu, uint32_t rawSize)
{
    uint8_t *raw  = PSRAM_UNCACHED(&cpu->_PSRAM->RAM[s_cmtRawBase]);   // Core 0 wrote it through the no-cache window: read it the same way.
    uint32_t size = rawSize;

    if (rawSize >= 18 && raw[0] == 0x1F && raw[1] == 0x8B)
    {
        if (raw[2] != 8)
        {
            s_cmt.state = CMT_ERROR;
            debugf("BBC CMT: '%s' gzip method %u unsupported\n", s_cmt.file, raw[2]);
            return;
        }
        uint8_t  flg = raw[3];
        uint32_t ofs = 10;
        if (flg & 0x04) { uint32_t xl = (uint32_t) (raw[ofs] | (raw[ofs + 1] << 8)); ofs += 2 + xl; }
        if (flg & 0x08) { while (ofs < rawSize && raw[ofs]) ofs++; ofs++; }   // FNAME
        if (flg & 0x10) { while (ofs < rawSize && raw[ofs]) ofs++; ofs++; }   // FCOMMENT
        if (flg & 0x02) ofs += 2;                                             // FHCRC
        // The gzip trailer ends with ISIZE, the inflated length: the inflated region is sized to it.
        uint32_t isize = (uint32_t) raw[rawSize - 4] | ((uint32_t) raw[rawSize - 3] << 8) |
                         ((uint32_t) raw[rawSize - 2] << 16) | ((uint32_t) raw[rawSize - 1] << 24);
        if (isize < 14 || isize > CMT_TAPE_MAX)
        {
            s_cmt.state = CMT_ERROR;
            debugf("BBC CMT: '%s' inflates to %lu bytes - not a tape this deck can hold (%lu KB limit)\n", s_cmt.file,
                   (unsigned long) isize, (unsigned long) (CMT_TAPE_MAX / 1024u));
            return;
        }
        uint32_t cap = (isize + CMT_TAPE_CLASS - 1u) & ~(CMT_TAPE_CLASS - 1u);
        uint32_t at  = PsramArena_PoolAlloc(cap, "CMT-UEF tape (inflated)");
        if (at == PSRAM_ARENA_FAIL)
        {
            s_cmt.state = CMT_ERROR;
            debugf("BBC CMT: no PSRAM for the inflated tape (%lu KB) - '%s' not loaded\n", (unsigned long) (cap / 1024u), s_cmt.file);
            return;
        }
        s_cmtTapeBase = at; s_cmt.tapeCap = cap; s_cmt.tapeIsRaw = 0;
        uint8_t *tape = cmtTape(cpu);
        unsigned long destLen = cap, srcLen = rawSize - ofs;
        int r = puff(tape, &destLen, &raw[ofs], &srcLen);
        if (r != 0)
        {
            s_cmt.state = CMT_ERROR;
            debugf("BBC CMT: '%s' gzip inflate failed (%d)\n", s_cmt.file, r);
            return;                               // both regions stay booked; the next load releases them.
        }
        size = (uint32_t) destLen;
        PsramArena_PoolFree(s_cmtRawBase);        // the compressed image is finished with.
        s_cmt.rawCap = 0;
        debugf("BBC CMT: '%s' gunzipped %lu -> %lu bytes\n", s_cmt.file,
               (unsigned long) rawSize, (unsigned long) size);
    }
    else
    {
        s_cmtTapeBase = s_cmtRawBase;             // a plain UEF plays straight from the region it was read into.
        s_cmt.tapeCap = s_cmt.rawCap; s_cmt.tapeIsRaw = 1;
    }
    uint8_t *tape = cmtTape(cpu);

    if (size < 14 || memcmp(tape, "UEF File!", 9) != 0 || tape[9] != 0)
    {
        s_cmt.state = CMT_ERROR;
        debugf("BBC CMT: '%s' is not a UEF image\n", s_cmt.file);
        return;
    }
    s_cmt.size  = size;
    s_cmt.pos   = 12;                             // skip magic + version.
    s_cmt.inChunk = 0;
    s_cmt.state = CMT_READY;
    cmtSetBaud(1200);
    debugf("BBC CMT: tape '%s' ready - UEF v%u.%u, %lu bytes in %lu KB of PSRAM%s\n", s_cmt.file,
           tape[11], tape[10], (unsigned long) size, (unsigned long) ((s_cmt.rawCap + s_cmt.tapeCap - (s_cmt.tapeIsRaw ? s_cmt.rawCap : 0)) / 1024u),
           s_cmt.speed > 1 ? " (fast play)" : "");
}

// The record areas: taken from the pool at the first motor-on (the poll, Core 1 top level) - the MOS
// sends its first byte seconds after the motor relay, so they are in place for a SAVE and cost nothing
// while the cassette is merely enabled.
static void cmtRecAlloc(void)
{
    uint32_t rec = PsramArena_PoolAlloc(CMT_REC_MAX, "CMT-UEF record capture");
    uint32_t ruf = (rec == PSRAM_ARENA_FAIL) ? PSRAM_ARENA_FAIL : PsramArena_PoolAlloc(CMT_RECUEF_MAX, "CMT-UEF record image");
    if (rec == PSRAM_ARENA_FAIL || ruf == PSRAM_ARENA_FAIL)
    {
        if (rec != PSRAM_ARENA_FAIL) PsramArena_PoolFree(rec);
        s_cmt.recFail = 1; s_cmt.evRecFail = 1;
        return;
    }
    s_cmtRecBase = rec; s_cmtRecUefBase = ruf;
    s_cmt.recCap = CMT_REC_MAX; s_cmt.recUefCap = CMT_RECUEF_MAX;
    s_cmt.evRecAlloc = 1;
}

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void BBCCMT_SetConfig(uint8_t enable, const char *tapeFile, uint32_t speed)
{
    s_cmt.enable = enable;
    s_cmt.speed  = (speed >= 1 && speed <= 100) ? speed : 1;
    if (tapeFile && tapeFile[0])
        BBCCMT_SetConfigSlot(0, tapeFile);
}

// Carousel slot (0..5). Empty slots are skipped by the auto-advance.
void BBCCMT_SetConfigSlot(uint8_t slot, const char *tapeFile)
{
    if (slot >= CMT_QUEUE_MAX || !tapeFile)
        return;
    strncpy(s_cmt.files[slot], tapeFile, sizeof(s_cmt.files[slot]) - 1);
    s_cmt.files[slot][sizeof(s_cmt.files[slot]) - 1] = '\0';
}

// Begin loading tape 'slot' into the deck: the Core 0 service reads the file into a pool region sized to it
// (BBCCMT_Core0Service), the poll validates / inflates it. Until then the deck is LOADING and the tick is off.
static void cmtLoadTape(t_M6502CPU *cpu, uint8_t slot)
{
    (void) cpu;
    if (slot >= CMT_QUEUE_MAX || !s_cmt.files[slot][0])
        return;
    s_cmt.curTape = slot;
    strcpy(s_cmt.file, s_cmt.files[slot]);
    s_cmt.state    = CMT_LOADING;
    s_cmt.loadReq++;
    s_cmt.needLoad = 1;
    debugf("BBC CMT: loading tape %u '%s'\n", slot + 1, s_cmt.file);
}

// Core 0 main loop: the tape read. Previous regions go back to the pool first (the deck is LOADING, so
// nothing reads them). The file name and request number are captured up front: a change of tape while
// the read runs simply queues another pass, and the poll ignores a result that is not the latest request's.
void BBCCMT_Core0Service(void)
{
    if (!s_cmt.enable || !s_cmt.needLoad || s_cmt.evLoaded || !g_servicesReady)
        return;                                   // evLoaded: the poll has not consumed the previous result yet.
    s_cmt.needLoad = 0;
    t_M6502CPU *cpu = s_cmt.cpu;
    uint8_t seq = s_cmt.loadReq;
    char name[sizeof(s_cmt.file)];
    strcpy(name, s_cmt.file);
    if (s_cmt.tapeCap && !s_cmt.tapeIsRaw) PsramArena_PoolFree(s_cmtTapeBase);
    if (s_cmt.rawCap)                        PsramArena_PoolFree(s_cmtRawBase);
    s_cmt.rawCap = 0; s_cmt.tapeCap = 0; s_cmt.tapeIsRaw = 0;
    s_cmt.loadGot = 0; s_cmt.loadErr = 0;
    uint32_t size = 0; bool isDir = false;
    if (!ESP_fileSize(name, &size, &isDir) || isDir || size < 14)
        s_cmt.loadErr = 1;
    else if (size > CMT_TAPE_MAX)
        s_cmt.loadErr = 4;
    else
    {
        uint32_t cap = (size + CMT_TAPE_CLASS - 1u) & ~(CMT_TAPE_CLASS - 1u);
        uint32_t at  = PsramArena_PoolAlloc(cap, "CMT-UEF tape (as read)");
        if (at == PSRAM_ARENA_FAIL)
            s_cmt.loadErr = 2;
        else
        {
            s_cmtRawBase = at; s_cmt.rawCap = cap;
            uint32_t pos = 0;
            while (pos < size)
            {
                uint32_t n = size - pos; if (n > CMT_LOAD_CHUNK) n = CMT_LOAD_CHUNK;
                if (ESP_readFileAt(name, pos, PSRAM_UNCACHED(&cpu->_PSRAM->RAM[at + pos]), n) != (int) n)
                    break;
                pos += n;
                watchdog_update();
            }
            s_cmt.loadGot = pos;
            if (pos != size) s_cmt.loadErr = 3;
        }
    }
    s_cmt.loadDone = seq;
    s_cmt.evLoaded = 1;
}

uint8_t BBCCMT_Enabled(void) { return (s_cmt.enable); }

// Install (or reinstall) the ACIA/SERPROC FUNC entries. The $FE00 block must already be per-byte
// (the OS socket / Master init builds it; a plain passthrough persona gets it built here).
void BBCCMT_Remap(t_M6502CPU *cpu)
{
    if (!s_cmt.enable)
        return;
    if (((cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFE00;
        for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = 0xFE08; a <= 0xFE0F; a++)
    {
        cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, bbcAciaFunc);
    }
    for (uint32_t a = 0xFE10; a <= 0xFE17; a++)
    {
        cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, bbcSerProcFunc);
    }
    g_qBufLen = 0;                    // stream barrier: the region's meaning just changed.
}

void BBCCMT_Init(t_M6502CPU *cpu)
{
    if (!s_cmt.enable)
        return;
    {
        // The tape and record regions come from the arena pool when needed - the tape at load time,
        // sized to the file (Core 0 service); the record areas at the first motor-on. Only the trace
        // ring is fixed, so an enabled but idle cassette costs the arena nothing.
        s_cmt.cpu = cpu;
        uint32_t tr = PsramArena_Alloc(128u * sizeof(uint32_t), "CMT-UEF trace ring");
        s_cmt.trace = (tr == PSRAM_ARENA_FAIL) ? NULL : (uint32_t *) PSRAM_UNCACHED(&cpu->_PSRAM->RAM[tr]);
    }
    s_cmt.aciaSr = ACIA_TDRE;
    BBCCMT_Remap(cpu);                            // the fast tick is chained by the persona (BBCModelB).
    uint8_t first = 0xFF;
    for (uint8_t i = 0; i < CMT_QUEUE_MAX; i++)
        if (s_cmt.files[i][0]) { first = i; break; }
    cpu->cmtActive = true;                        // INF payload flag: the web GUI shows the CMT menu.
    debugf("BBC CMT: cassette interface enabled%s\n", first == 0xFF ? " - no tape in the deck" : "");
    if (first != 0xFF)
        cmtLoadTape(cpu, first);
}

// Response drain - the same push-back contract as the persistence poll: one foreign message is
// requeued and the drain stops for this pass.
// Build a UEF image from the captured SAVE and queue it for writing to the SD card. Runs in
// the poll (Core 1, top-level stack). Encoding: for each data run, a 0x0110 carrier chunk for
// the gap before it (the leader / inter-block tone a real tape would carry) then a 0x0100
// implicit-data chunk with the bytes; a short carrier tail closes the tape. 1200 baud 8N1 -
// the only rate the MOS CFS writes. The image is held in CMT_RECUEF_BUF until the write
// completes (the intercore write copies at dequeue, but the response round-trip is the safe
// lifetime marker).
static void cmtRecFinalize(t_M6502CPU *cpu)
{
    uint32_t total = s_cmt.recBytes;
    if (total == 0 || s_cmt.recSegCount == 0)
    {
        debugf("BBC CMT: SAVE ended with no data captured\n");
        s_cmt.txBytes = 0;
        return;
    }
    uint8_t *rec = cmtRecBuf(cpu);
    uint8_t *out;
    #ifndef BUILD_SIM
    out = (uint8_t *) (((uintptr_t) &cpu->_PSRAM->RAM[s_cmtRecUefBase]) + 0x04000000u);
    #else
    out = &cpu->_PSRAM->RAM[s_cmtRecUefBase];
    #endif
    uint32_t o = 0, srcPos = 0;
    uint8_t  carrierDone = 0;                     // next run's leading carrier already emitted (0111).
    uint32_t nameRun = 0xFFFFFFFFu;               // offset of the first run starting with the $2A sync.
    memcpy(&out[o], "UEF File!\0", 10); o += 10;
    out[o++] = 10; out[o++] = 0;                  // version 0.10 (minor, major).
    for (uint16_t seg = 0; seg < s_cmt.recSegCount; seg++)
    {
        // Carrier for the gap preceding this run (floor 0.5s so a loader always finds tone).
        uint64_t cyc64 = ((uint64_t) s_cmt.recSeg[seg].gapUs * 2400u) / 1000000u;
        uint32_t cyc   = (cyc64 > 65535) ? 65535u : (cyc64 < 1200 ? 1200u : (uint32_t) cyc64);
        uint32_t len   = s_cmt.recSeg[seg].len;
        // The MOS file-start dummy: a lone $AA between two carriers = UEF chunk 0111 (carrier,
        // dummy byte, carrier), exactly what a real recording decodes to. The MOS sends it TWICE
        // (once at 'RECORD then RETURN', once at block 0), so a 0111 whose leading carrier was
        // already emitted as the previous chunk's trailing tone carries a zero pre-tone rather
        // than counting the same gap again.
        if (len == 1 && rec[srcPos] == 0xAA && seg + 1 < s_cmt.recSegCount)
        {
            uint64_t post64 = ((uint64_t) s_cmt.recSeg[seg + 1].gapUs * 2400u) / 1000000u;
            uint32_t post   = (post64 > 65535) ? 65535u : (post64 < 1200 ? 1200u : (uint32_t) post64);
            uint32_t pre    = carrierDone ? 0u : cyc;
            out[o++] = 0x11; out[o++] = 0x01;     // chunk 0x0111 carrier + $AA + carrier.
            out[o++] = 4; out[o++] = 0; out[o++] = 0; out[o++] = 0;
            out[o++] = (uint8_t) pre;  out[o++] = (uint8_t) (pre >> 8);
            out[o++] = (uint8_t) post; out[o++] = (uint8_t) (post >> 8);
            srcPos++;
            carrierDone = 1;
            continue;
        }
        if (!carrierDone)
        {
            out[o++] = 0x10; out[o++] = 0x01;     // chunk 0x0110 carrier tone.
            out[o++] = 2; out[o++] = 0; out[o++] = 0; out[o++] = 0;
            out[o++] = (uint8_t) cyc; out[o++] = (uint8_t) (cyc >> 8);
        }
        carrierDone = 0;
        if (len == 0)
            continue;
        if (nameRun == 0xFFFFFFFFu && len >= 2 && rec[srcPos] == 0x2A)
            nameRun = srcPos;
        out[o++] = 0x00; out[o++] = 0x01;         // chunk 0x0100 implicit data.
        out[o++] = (uint8_t) len;        out[o++] = (uint8_t) (len >> 8);
        out[o++] = (uint8_t) (len >> 16); out[o++] = (uint8_t) (len >> 24);
        for (uint32_t i = 0; i < len && srcPos < total; i++)
            out[o++] = rec[srcPos++];
        if (o > s_cmt.recUefCap - 64)
            break;                                // build-area guard (cannot trigger within caps).
    }
    out[o++] = 0x10; out[o++] = 0x01;             // carrier tail, 0.5s.
    out[o++] = 2; out[o++] = 0; out[o++] = 0; out[o++] = 0;
    out[o++] = (uint8_t) 1200; out[o++] = (uint8_t) (1200 >> 8);

    // Name the file from the SAVE itself (the picoZ80 house convention): every CFS block the
    // MOS transmits starts with the sync byte $2A followed by the NUL-terminated filename -
    // lift it from the first run that carries the sync (run 0 is the $AA dummy, not a block).
    // Sanitised for FAT; falls back to a sequence name.
    {
        char tname[12]; uint32_t tn = 0;
        if (nameRun != 0xFFFFFFFFu)
        {
            for (uint32_t i = nameRun + 1; i <= nameRun + 10 && i < total && rec[i] != 0; i++)
            {
                char c = (char) rec[i];
                tname[tn++] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                              (c >= '0' && c <= '9') || c == '-' || c == '_' ? c : '_';
            }
        }
        tname[tn] = '\0';
        s_cmt.recSeq++;
        if (tn > 0)
            snprintf(s_cmt.recName, sizeof(s_cmt.recName), "cmt/%s.uef", tname);
        else
            snprintf(s_cmt.recName, sizeof(s_cmt.recName), "cmt/RECORDED_%u.uef", s_cmt.recSeq);
    }
    t_CoreMsg msg = {.type = MSG_WRITE_FILE, .context = &s_cmt, .requestId = 0x72};
    strncpy(msg.fileOp.filename, s_cmt.recName, MAX_IC_FILENAME_LEN - 1);
    // Core 0 must read through the SAME no-cache window the builder wrote - a cached-window
    // read here would serve stale lines from a PREVIOUS save (the second-save corruption).
    msg.fileOp.buffer = out;
    msg.fileOp.size = o;
    queue_try_add(&cpu->requestQueue, &msg);
    s_cmt.pendingWrite = 1;
    debugf("BBC CMT: SAVE captured %lu byte(s) in %u block run(s)%s - writing '%s' (%lu bytes UEF)\n",
           (unsigned long) total, s_cmt.recSegCount,
           s_cmt.recOverflow ? " (TRUNCATED - capture limit hit)" : "",
           s_cmt.recName, (unsigned long) o);
    // Reset the capture for the next save.
    s_cmt.recSegCount = 0; s_cmt.recBytes = 0; s_cmt.recOverflow = 0; s_cmt.txBytes = 0;
}

void BBCCMT_Poll(t_M6502CPU *cpu)
{
    if (s_cmt.motor && !s_cmt.recCap && !s_cmt.recFail)
        cmtRecAlloc();                            // first motor-on: the record areas (see cmtRecAlloc).
    if (s_cmt.evRecAlloc)
    {
        s_cmt.evRecAlloc = 0;
        debugf("BBC CMT: record areas taken - %lu KB capture + %lu KB image\n", (unsigned long) (CMT_REC_MAX / 1024u), (unsigned long) (CMT_RECUEF_MAX / 1024u));
    }
    if (s_cmt.evRecFail)
    {
        s_cmt.evRecFail = 0;
        debugf("BBC CMT: no PSRAM for the record areas - SAVEs are not captured\n");
    }
    if (s_cmt.evLoaded)
    {
        if (s_cmt.loadDone == s_cmt.loadReq)      // else a newer request is queued: this result is stale.
        {
            if (s_cmt.loadErr == 0)
                cmtProcessImage(cpu, s_cmt.loadGot);
            else
            {
                s_cmt.state = CMT_ERROR;
                debugf("BBC CMT: tape '%s' %s\n", s_cmt.file,
                       s_cmt.loadErr == 1 ? "not found on the SD card" :
                       s_cmt.loadErr == 2 ? "not loaded - no PSRAM for it (see the arena message)" :
                       s_cmt.loadErr == 4 ? "is over the 2 MB tape limit" : "read failed part way - not loaded");
            }
        }
        s_cmt.evLoaded = 0;                       // after processing: Core 0 waits on this before another read.
    }
    // Deferred event reporting - the tick/handlers may not print (Core 1 stack depth).
    if (s_cmt.evMotorOn)
    {
        s_cmt.evMotorOn = 0;
        if (s_cmt.motorEdges <= 8)
            debugf("BBC CMT: motor ON (tape %u '%s', pos %lu/%lu)\n", s_cmt.curTape + 1,
                   s_cmt.file, (unsigned long) s_cmt.pos, (unsigned long) s_cmt.size);
        if (s_cmt.state == CMT_END)               // motor re-engaged at end: auto-rewind.
            BBCCMT_DbgRewind();
    }
    if (s_cmt.evMotorOff)
    {
        s_cmt.evMotorOff = 0;
        if (s_cmt.motorEdges <= 8)
            debugf("BBC CMT: motor off (pos %lu/%lu)\n",
                   (unsigned long) s_cmt.pos, (unsigned long) s_cmt.size);
    }
    if (s_cmt.evStall)
    {
        static uint8_t stallReports = 0;
        s_cmt.evStall = 0;
        if (stallReports < 3)
        {
            stallReports++;
            debugf("BBC CMT: reader stalled >2s with a byte pending - deck parked (IRQ released)\n");
        }
    }
    if (s_cmt.evTxDone)
    {
        s_cmt.evTxDone = 0;
        cmtRecFinalize(cpu);
    }
    if (s_cmt.trace_on)
    {
        static const char opCh[4] = {'S', 'R', 'C', 'W'};   // SRread dataRead CtrlWrite dataWrite
        uint16_t h = s_cmt.trHead;
        if ((uint16_t) (h - s_cmt.trTail) > 128)
            s_cmt.trTail = (uint16_t) (h - 128);            // overrun: keep the newest window.
        int n = 0;
        char line[100]; int ll = 0;
        while (s_cmt.trTail != h && n < 32)
        {
            uint32_t e = s_cmt.trace[s_cmt.trTail & 127];
            s_cmt.trTail++;
            ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %c%02lX@%04lX",
                           opCh[(e >> 24) & 3], (unsigned long) ((e >> 16) & 0xFF),
                           (unsigned long) (e & 0xFFFF));
            if (ll > 80) { debugf("ACIA:%s\n", line); ll = 0; line[0] = '\0'; }
            n++;
        }
        if (ll > 0)
            debugf("ACIA:%s\n", line);
    }
    if (s_cmt.evUnkChunk)
    {
        uint16_t c = s_cmt.evUnkChunk;
        s_cmt.evUnkChunk = 0;
        if (c == 0xFFFF)
            debugf("BBC CMT: chunk overruns the file - tape stopped (truncated image?)\n");
        else
            debugf("BBC CMT: chunk %04X not modelled - skipped\n", c);
    }
    if (s_cmt.evEndOfTape)
    {
        s_cmt.evEndOfTape = 0;
        debugf("BBC CMT: end of tape %u (%lu bytes served, %lu overruns)\n", s_cmt.curTape + 1,
               (unsigned long) s_cmt.bytesServed, (unsigned long) s_cmt.overruns);
        // Carousel auto-advance: next non-empty slot loads so the following motor-on plays it.
        for (uint8_t nxt = s_cmt.curTape + 1; nxt < CMT_QUEUE_MAX; nxt++)
            if (s_cmt.files[nxt][0])
            {
                cmtLoadTape(cpu, nxt);
                break;
            }
    }

    while (s_cmt.pendingWrite)
    {
        t_CoreMsg rsp;
        if (!queue_try_remove(&cpu->responseQueue, &rsp))
            break;
        if (rsp.context != (void *) &s_cmt)
        {
            queue_add_blocking(&cpu->responseQueue, &rsp);
            break;
        }
        if (rsp.type == MSG_WRITE_COMPLETE)
        {
            s_cmt.pendingWrite = 0;
            debugf("BBC CMT: recording '%s' written to the SD card\n", s_cmt.recName);
            // Insert the fresh recording into the first free carousel slot and put it in the
            // deck - the just-recorded cassette is the one in the machine, so CH."" loads it
            // straight back. The previous tape stays in its slot ('bbc tape sel <n>' returns).
            for (uint8_t slot = 0; slot < CMT_QUEUE_MAX; slot++)
                if (!s_cmt.files[slot][0])
                {
                    BBCCMT_SetConfigSlot(slot, s_cmt.recName);
                    cmtLoadTape(cpu, slot);
                    break;
                }
            continue;
        }
    }
}

// ---------------------------------------------------------------------------------------------------
// dbgsh 'bbc tape' forensics.
// ---------------------------------------------------------------------------------------------------
static const char *cmtStateName(void)
{
    switch (s_cmt.state)
    {
        case CMT_IDLE:    return ("no tape");
        case CMT_LOADING: return ("loading");
        case CMT_READY:   return ("ready");
        case CMT_END:     return ("end of tape");
        default:          return ("ERROR");
    }
}

void BBCCMT_DbgStatus(void)
{
    if (!s_cmt.enable)
    {
        debugf("BBC CMT: interface not enabled\n");
        return;
    }
    debugf("BBC CMT: '%s' %s, pos %lu/%lu, chunk %04X, motor %s, baud %lu%s\n",
           s_cmt.file, cmtStateName(), (unsigned long) s_cmt.pos, (unsigned long) s_cmt.size,
           s_cmt.chunkId, s_cmt.motor ? "ON" : "off", (unsigned long) s_cmt.baud,
           s_cmt.speed > 1 ? " (fast)" : "");
    debugf("BBC CMT: ACIA sr=%02X cr=%02X%s%s, %lu bytes served, %lu overruns, %lu motor edges\n",
           cmtStatus(), s_cmt.aciaCr, ((s_cmt.aciaCr & 0x60) == 0x20) ? " TIE" : "",
           s_cmt.txPending ? " tx-busy" : "", (unsigned long) s_cmt.bytesServed,
           (unsigned long) s_cmt.overruns, (unsigned long) s_cmt.motorEdges);
    debugf("BBC CMT: PSRAM - tape %lu KB%s, record areas %s\n",
           (unsigned long) ((s_cmt.rawCap + s_cmt.tapeCap - (s_cmt.tapeIsRaw ? s_cmt.rawCap : 0)) / 1024u),
           s_cmt.tapeIsRaw ? " (played as read)" : s_cmt.tapeCap ? " (inflated)" : "",
           s_cmt.recCap ? "taken" : s_cmt.recFail ? "REFUSED (no PSRAM)" : "not taken yet (first motor-on)");
    if (s_cmt.txActive || s_cmt.recBytes)
        debugf("BBC CMT: SAVE in progress - %lu byte(s) captured in %u run(s)\n",
               (unsigned long) s_cmt.recBytes, s_cmt.recSegCount);
    for (uint8_t i = 0; i < CMT_QUEUE_MAX; i++)
        if (s_cmt.files[i][0])
            debugf("BBC CMT: tape %u%s '%s'\n", i + 1, i == s_cmt.curTape ? " [in deck]" : "",
                   s_cmt.files[i]);
}

// dbgsh 'bbc tape trace <on|off>': ACIA access tracing (SAVE/LOAD handshake forensics).
void BBCCMT_DbgTrace(int on)
{
    s_cmt.trace_on = (uint8_t) (on != 0);
    s_cmt.trTail = s_cmt.trHead;
    debugf("BBC CMT: ACIA trace %s\n", on ? "ON (S=status-rd R=data-rd C=ctrl-wr W=data-wr, val@pc)" : "off");
}

// dbgsh 'bbc tape off' / 'bbc tape on': detach/reattach the ENTIRE cassette machinery live -
// the A/B switch for the NMI-rate and core-0-crash investigations (2026-09-30). Off restores
// the physical ACIA/SERPROC bytes, unhooks the fast tick and releases the virtual IRQ; the
// tape image and queue stay in PSRAM so 'on' resumes where things stood.
void BBCCMT_DbgAttach(t_M6502CPU *cpu, int on)
{
    if (!s_cmt.enable)
    {
        debugf("BBC CMT: interface not configured\n");
        return;
    }
    if (!on)
    {
        s_cmt.detached  = 1;
        g_m6502VirtIrq  = 0;
        s_cmt.motor     = 0;
        for (uint32_t a2 = 0xFE08; a2 <= 0xFE17; a2++)
            cpu->_PSRAM->memPtr[a2] = (MEMBANK_TYPE_PHYSICAL << 24) | a2;
        g_qBufLen = 0;                // stream barrier: the region's meaning just changed.
        debugf("BBC CMT: DETACHED - ACIA/SERPROC physical, tick unhooked\n");
    }
    else
    {
        BBCCMT_Remap(cpu);
        s_cmt.detached = 0;
        debugf("BBC CMT: reattached\n");
    }
}

// dbgsh 'bbc tape next' / 'bbc tape sel <n>': manual carousel control (needs the cpu for the
// async load; called from Core 0 - the load request queue is cross-core safe).
void BBCCMT_DbgSelect(t_M6502CPU *cpu, int slot)
{
    if (slot < 0)                                 // next non-empty after current.
    {
        for (uint8_t nxt = (uint8_t) (s_cmt.curTape + 1); nxt < CMT_QUEUE_MAX; nxt++)
            if (s_cmt.files[nxt][0]) { cmtLoadTape(cpu, nxt); return; }
        debugf("BBC CMT: no further tapes in the carousel\n");
        return;
    }
    if (slot >= 1 && slot <= CMT_QUEUE_MAX && s_cmt.files[slot - 1][0])
        cmtLoadTape(cpu, (uint8_t) (slot - 1));
    else
        debugf("BBC CMT: tape slot %d is empty\n", slot);
}

void BBCCMT_DbgRewind(void)
{
    if (s_cmt.state == CMT_READY || s_cmt.state == CMT_END)
    {
        s_cmt.pos     = 12;
        s_cmt.inChunk = 0;
        s_cmt.state   = CMT_READY;
        s_cmt.bytesServed = 0;
        s_cmt.overruns    = 0;
        cmtSetBaud(1200);
        debugf("BBC CMT: tape rewound\n");
    }
}

// ---------------------------------------------------------------------------------------------------
// Web GUI deck integration (the navbar CMT dropdown). The queue string rides the INF payload:
// "<active>|<count>|<mode>|<file0>|..." - same format as the Sharp decks. Mode is always 0
// (virtual); the physical BBC has no deck for a REAL passthrough.
// ---------------------------------------------------------------------------------------------------
void BBCCMT_GetQueueString(char *buf, size_t len)
{
    if (buf == NULL || len == 0)
        return;
    buf[0] = '\0';
    if (!s_cmt.enable)
        return;
    int count = 0, active = 0;
    for (uint8_t i = 0; i < CMT_QUEUE_MAX; i++)
        if (s_cmt.files[i][0])
        {
            if (i == s_cmt.curTape)
                active = count;
            count++;
        }
    int n = snprintf(buf, len, "%d|%d|0", active, count);
    for (uint8_t i = 0; i < CMT_QUEUE_MAX && n > 0 && (size_t) n < len; i++)
        if (s_cmt.files[i][0])
            n += snprintf(buf + n, len - (size_t) n, "|%s", s_cmt.files[i]);
}

// Web GUI queue edits - "<op>:<arg>": A:<file> add, D:<idx> delete, S:<idx> select, M:<n>
// (deck-mode toggle - ignored, this deck is virtual-only). Called from Core 0 with the 6502
// core HELD, so the deck state can't race the tick.
void BBCCMT_QueueChange(t_M6502CPU *cpu, const char *param)
{
    if (!s_cmt.enable || param == NULL || param[1] != ':')
        return;
    const char *arg = &param[2];
    // Map a queue-display index to its slot number (non-empty slots in order).
    int8_t slotOf[CMT_QUEUE_MAX]; uint8_t count = 0;
    for (uint8_t i = 0; i < CMT_QUEUE_MAX; i++)
        if (s_cmt.files[i][0])
            slotOf[count++] = (int8_t) i;
    switch (param[0])
    {
        case 'A':
            for (uint8_t i = 0; i < CMT_QUEUE_MAX; i++)
                if (!s_cmt.files[i][0])
                {
                    BBCCMT_SetConfigSlot(i, arg);
                    debugf("BBC CMT: tape added to slot %u: '%s'\n", i + 1, arg);
                    if (count == 0)
                        cmtLoadTape(cpu, i);      // first tape: straight into the deck.
                    return;
                }
            debugf("BBC CMT: carousel full - tape not added\n");
            return;
        case 'D':
        {
            int idx = atoi(arg);
            if (idx >= 0 && idx < count)
            {
                s_cmt.files[slotOf[idx]][0] = '\0';
                debugf("BBC CMT: tape %d removed\n", idx + 1);
            }
            return;
        }
        case 'S':
        {
            int idx = atoi(arg);
            if (idx >= 0 && idx < count)
                cmtLoadTape(cpu, (uint8_t) slotOf[idx]);
            return;
        }
        default:                                  // 'M' and anything else: virtual-only deck.
            return;
    }
}
