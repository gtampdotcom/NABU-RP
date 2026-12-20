/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            AppleACI.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     6502 CPU DRIVER - Apple I virtual ACI (Apple Cassette Interface).
//
//                  The ACI is a tiny card: a 256-byte PROM (the Woz cassette firmware, run at $C100), an
//                  output flip-flop driving the tape out jack and a comparator on the tape in jack. Its
//                  decode, as built (and as MAME's a1cassette models it):
//
//                      $C000-$C0FF   ANY access toggles the output flip-flop (the firmware's own writes
//                                    land on either half: it toggles with LDY $C000,X and X runs $FF..$01).
//                                    Reads return PROM data:
//                                    $C000-$C07F  PROM[A7..A0]
//                                    $C080-$C0FF  PROM[A7..A0] with A0 forced low while the tape input
//                                                 is high - the firmware reads $C081 (TAPEIN) and only
//                                                 compares the byte with the previous one.
//                      $C100-$C1FF   the PROM itself.
//
//                  The firmware times everything in CPU cycles (1.0227MHz on the Apple I):
//                      header        592-cycle halves (~860Hz), 10s from W
//                      start bit     a 180-cycle half then a 238-cycle half
//                      data          MSB first; a 0 is two 238-cycle halves, a 1 two 473-cycle halves
//                  R first waits for one full cycle, then sits in a ~3.3s delay loop (WHEADER, toggling
//                  the output as it goes) to let the tape settle, then hunts for the short start bit and
//                  reads bits by counting 12-cycle polls against a mid threshold.
//
//                  This driver replaces the card's $C000-$C0FF with a virtual one:
//                    - PLAYBACK: the tape is held as a list of RECORDS (byte runs). Each record plays as an
//                      ideal waveform synthesised in CPU cycles - leader, start bit, data - so it works at
//                      any CPU speed (PHYSICAL, VIRTUAL real or max) without a sampled tape. The tape moves
//                      only while it is being read: the first TAPEIN read starts a record's leader, the
//                      leader lasts at least "leader" seconds AND until the firmware's settle delay is over
//                      (its slow output toggles stop - input polls come every 12 cycles, toggles hundreds
//                      apart) so it can never be cut short; a record abandoned part
//                      way (RESET) restarts on the next R; each R after a complete record plays the next.
//                    - RECORDING: the output flip-flop's edges are timed and classified as the firmware
//                      wrote them (header / start / bit pairs); each W range becomes a record. When the
//                      output goes quiet the session is written to the SD card as cmt/apple1/ACI_nnn.wav
//                      (playable into a real Apple I) and ACI_nnn.bin (the raw bytes), and the WAV goes
//                      into the deck so R reads it straight back.
//                    - IMAGES: .wav or .aif (PCM 8/16-bit, mono/stereo, any rate, any length - streamed through
//                      the image buffer a window at a time and demodulated by zero crossings with the same
//                      classifier, scaled to the recording's own header) or anything else as a raw binary
//                      (one record).
//                    - The PROM: the interface's own ROM entry (the ACI firmware image, 256 bytes, or a
//                      512-byte $C000-$C1FF dump) installed at $C100-$C1FF; without one,
//                      whatever $C100-$C1FF already holds (a driver ROM there, or a real card's PROM).
//                    - Six-slot tape carousel, the web GUI's CMT menu and the debug shell 'aci' command.
//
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

// NB: #included insitu by M6502CPU.c, after AppleI.c (the persona owns the card).
#include "drivers/Apple/AppleACI.h"

// Card decode.
#define ACI_LO            0xC000          // The I/O half of the card ...
#define ACI_PROM          0xC100          // ... and its PROM.
#define ACI_TAPEIN_BIT    0x80            // Offsets $80-$FF sample the tape input.

// Firmware timings, CPU cycles.
#define ACI_CPU_HZ        1022727u        // Apple I: 14.31818MHz / 14.
#define ACI_HDR           592u            // Header half.
#define ACI_START1        180u            // Start bit, first half.
#define ACI_START2        238u            // Start bit, second half.
#define ACI_ZERO          238u            // A 0 bit: two of these.
#define ACI_ONE           473u            // A 1 bit: two of these.
#define ACI_TAIL_HALVES   8               // Tone after a record's last bit (closes its final cycle).
#define ACI_GUARD         20000u          // Leader continues this long after the last slow access.
#define ACI_SLOW_ACC      100u            // An access this long after the previous one is a write-style
                                          // toggle, not a poll of the input (those are 12-30 apart).
#define ACI_ABORT         600000u         // A record not read for this long was abandoned (~0.6s).
#define ACI_TAIL_IDLE     100000u         // Reader gone this long after a record's last bit (~0.1s): the
                                          // record is complete (the reader never waits out the tail).
#define ACI_REC_IDLE      400000u         // Output quiet this long = the recording session is over.
#define ACI_POLL_GAP      2000u           // Two input reads this close = a loader polling the tape (W
                                          // reads $C0FF once per record when X wraps - not a reader).
#define ACI_HDR_MIN       16              // Header halves needed before a start bit is believed.
#define ACI_LEADER_RUN    512             // Leader-length cycles in a row inside data = the next record's
                                          // leader (W writes 10s = ~8600). Shorter runs are data: some
                                          // tape generators make a 1 bit the same length as the leader.
#define ACI_MIN_HALF      100u            // Shorter than any half the firmware writes (its shortest is
                                          // 180): R's input polls (12-30 apart) or an audio glitch.
#define ACI_WAV_LEADER    10u             // Seconds of leader written per record (as the firmware's W).

// PSRAM staging. The Apple I persona uses bank 0 only; the pool is 4MB. Accessed only through the
// no-cache alias (the BBC CMT lesson: streaming buffers must not thrash the shared XIP cache).
#define ACI_RAW_BUF       0x100000u       // Image as read from SD / the WAV being written.
#define ACI_RAW_MAX       0x280000u       // 2.5MB.
#define ACI_TAPE_BUF      0x380000u       // The tape in the deck: record bytes, back to back.
#define ACI_TAPE_MAX      0x040000u       // 256K.
#define ACI_REC_BUF       0x3C0000u       // Recorder capture.
#define ACI_REC_MAX       0x020000u       // 128K.
_Static_assert(ACI_REC_BUF + ACI_REC_MAX <= MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE, "ACI buffers overrun PSRAM RAM[]");

#define ACI_MAX_RECS      32              // Records per tape / per recording session.
#define ACI_DECODE_CHUNK  0x40000u        // WAV bytes demodulated per poll (keeps each poll short).

enum { ACI_NOTAPE = 0, ACI_LOADING, ACI_DECODING, ACI_READY, ACI_ERROR, ACI_WINDOW };
enum { PB_IDLE = 0, PB_LEADER, PB_START, PB_DATA, PB_TAIL, PB_DONE, PB_END };
enum { DEC_IDLE = 0, DEC_HDR, DEC_START2, DEC_DATA };
enum { SV_IDLE = 0, SV_PROBE, SV_BUILD, SV_WRITE };

typedef struct
{
    uint32_t ofs;
    uint32_t len;
} t_aciRec;

// Waveform classifier, shared by the recorder (exact CPU-cycle halves) and the WAV demodulator
// (halves measured from zero crossings). Thresholds scale from the header half it measured, so a
// recording made on a slightly fast or slow machine or tape still decodes.
typedef struct
{
    uint8_t  state;
    uint8_t  half;                       // DATA: 0 = a bit's first half expected, 1 = its second.
    uint8_t  bits;
    uint8_t  byte;
    uint8_t  overflow;
    uint16_t hdr;                        // Consecutive header halves.
    uint16_t hrun;                       // DATA: consecutive leader-length cycles.
    uint16_t nrec;
    uint32_t hAvg;                       // Header half as measured (cycles).
    uint32_t h1;
    uint32_t recStart;
    uint32_t runLen;                     // DATA: bytes stored when the current leader-length run began.
    uint32_t len;
    uint32_t max;
    uint8_t *buf;
    t_aciRec rec[ACI_MAX_RECS];
} t_aciDec;

static struct
{
    // Config.
    uint8_t  enable;
    uint32_t leaderCyc;                  // Minimum leader, cycles.
    char     prom[112];                  // The card's PROM image ("" = $C100-$C1FF as already mapped).
    char     files[APPLEACI_QUEUE_MAX][112];
    uint8_t  curTape;
    char     file[112];
    // Deck.
    uint8_t  state;
    uint8_t  pendingLoad;
    volatile int8_t reqLoad;             // Slot to load (+1), set from Core 0 / events, run by the poll.
    volatile uint8_t reqRewind;
    uint32_t rawSize;
    t_aciDec tape;                       // The tape's records (bytes in ACI_TAPE_BUF).
    // WAV demodulator (poll, chunked).
    struct
    {
        uint32_t pos, end;               // File offsets: next sample, end of the audio.
        uint32_t winStart, winLen;       // The part of the file in the image buffer.
        uint32_t idx, lastEdge;          // Sample counters.
        uint64_t cps16;                  // CPU cycles per sample, Q16.
        uint32_t rate;
        int32_t  env;
        uint32_t pend;                   // Half held back one edge, to absorb a glitch into it.
        uint16_t align;
        uint8_t  bits, level, glitch;
        uint8_t  aiff;                   // AIFF: big-endian, 8-bit samples signed.
    } wav;
    // Playback (Core 1, the FUNC handler).
    uint8_t  pbState;
    uint8_t  level;                      // Tape input as the card sees it.
    uint8_t  bitIdx, half, curByte, tail, flipSeen, armed;
    uint16_t rec;
    uint32_t edgeAt, lastRead, leaderStart, lastFlip, lastAcc;
    uint32_t bytePos, recEnd;
    uint8_t *tapePtr;
    // Recorder (Core 1).
    t_aciDec rcd;
    uint8_t  rcActive;
    uint32_t rcLast;
    // Save (poll).
    uint8_t  svState, svPending, svFail;
    uint16_t svSeq;
    uint16_t svNrec;
    uint32_t svLen;
    t_aciRec svRec[ACI_MAX_RECS];
    char     svName[48];
    uint8_t  svProbe[4];
    // Events (handlers may not print - they run at the deepest point of Core 1's stack).
    volatile uint8_t  evEnd, evAbort, evDropped;
    volatile uint16_t evPlay;            // Record number + 1 that started playing.
    // Statistics.
    uint32_t reads, flips, played;
} s_aci = { .leaderCyc = (uint32_t) (APPLEACI_LEADER_DEF * ACI_CPU_HZ), .reqLoad = 0 };

static inline uint8_t *aciPs(t_M6502CPU *cpu, uint32_t ofs)
{
    return (PSRAM_UNCACHED(&cpu->_PSRAM->RAM[ofs]));
}

//---------------------------------------------------------------------------------------------------
// Classifier. Runs inside the FUNC handler for the recorder: RAM-resident, no printing.
//---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(aciDecReset)(t_aciDec *d)
{
    d->state = DEC_IDLE;
    d->hdr = 0;
    d->nrec = 0;
    d->len = 0;
    d->overflow = 0;
}

static void __not_in_flash_func(aciDecEnd)(t_aciDec *d)
{
    if (d->state == DEC_DATA && d->len > d->recStart && d->nrec < ACI_MAX_RECS)
    {
        d->rec[d->nrec].ofs = d->recStart;
        d->rec[d->nrec].len = d->len - d->recStart;
        d->nrec++;
    }
    else if (d->state == DEC_DATA)
        d->len = d->recStart;            // An empty record (R's settle delay) or no room: dropped.
    d->state = DEC_IDLE;
    d->hdr = 0;
}

static void __not_in_flash_func(aciDecHalf)(t_aciDec *d, uint32_t half)
{
    uint32_t h = d->hAvg;

    switch (d->state)
    {
        case DEC_DATA:
            if (half > 2 * h)
            {
                aciDecEnd(d);            // Longer than any data half (silence, hiss): the record is over.
                return;
            }
            if (half < ACI_MIN_HALF)
            {
                // Not a recording - R's input polls after its settle delay. The record is abandoned.
                d->len   = d->recStart;
                d->state = DEC_IDLE;
                d->hdr   = 0;
                return;
            }
            if (d->half == 0)
            {
                d->h1   = half;
                d->half = 1;
                return;
            }
            d->half = 0;
            if ((d->h1 + half) * 10 >= h * 18)
            {
                // A leader-length cycle. A long run of them is the next record's leader: the record
                // ended where the run began (any partial byte dropped). Until then it is a 1 bit.
                if (d->hrun++ == 0)
                    d->runLen = d->len;
                if (d->hrun >= ACI_LEADER_RUN)
                {
                    d->len = d->runLen;
                    aciDecEnd(d);
                    d->state = DEC_HDR;
                    d->hdr   = ACI_LEADER_RUN;
                    return;
                }
            }
            else
                d->hrun = 0;
            d->byte = (uint8_t) ((d->byte << 1) | (((d->h1 + half) * 10 >= h * 12) ? 1 : 0));
            if (++d->bits == 8)
            {
                if (d->len < d->max)
                    d->buf[d->len++] = d->byte;
                else
                    d->overflow = 1;
                d->bits = 0;
            }
            return;

        case DEC_START2:
            if (half < ACI_MIN_HALF)
            {
                d->state = DEC_IDLE;     // As above: input polls, not a start bit.
                d->hdr   = 0;
                return;
            }
            d->state    = DEC_DATA;      // The start bit's second half (any length - the firmware does
            d->half     = 0;             // not time it): data follows.
            d->hrun     = 0;
            d->bits     = 0;
            d->byte     = 0;
            d->recStart = d->len;
            return;

        default:
            if (d->hdr > 0 && half * 5 >= h * 4 && half * 4 <= h * 5)
            {
                if (d->hdr < 0xFFFF)
                    d->hdr++;
                d->hAvg = (h * 7 + half) / 8;
                return;
            }
            if (d->hdr >= ACI_HDR_MIN && half * 10 < h * 6 && h >= 400 && h <= 900)
            {
                d->state = DEC_START2;
                return;
            }
            d->state = DEC_HDR;          // Anything else may begin a header.
            d->hdr   = 1;
            d->hAvg  = half;
            return;
    }
}

//---------------------------------------------------------------------------------------------------
// Playback waveform: the duration of the half after the current edge (0 = the record is over).
//---------------------------------------------------------------------------------------------------
static uint32_t __not_in_flash_func(aciNextHalf)(uint32_t now)
{
    uint32_t dur;

    switch (s_aci.pbState)
    {
        case PB_LEADER:
            // At least the configured leader, and on until the firmware has finished its settle delay
            // (it toggles the output throughout it, slowly) - plus a guard for its full-cycle sync.
            if ((now - s_aci.leaderStart) >= s_aci.leaderCyc && (!s_aci.flipSeen || (now - s_aci.lastFlip) >= ACI_GUARD))
            {
                s_aci.pbState = PB_START;
                return (ACI_START1);
            }
            return (ACI_HDR);

        case PB_START:
            s_aci.pbState = PB_DATA;
            s_aci.bitIdx  = 0;
            s_aci.half    = 0;
            s_aci.curByte = s_aci.tapePtr[s_aci.bytePos];
            return (ACI_START2);

        case PB_DATA:
            dur = (s_aci.curByte & (0x80 >> s_aci.bitIdx)) ? ACI_ONE : ACI_ZERO;
            if (s_aci.half == 0)
            {
                s_aci.half = 1;
                return (dur);
            }
            s_aci.half = 0;
            if (++s_aci.bitIdx == 8)
            {
                s_aci.bitIdx = 0;
                if (++s_aci.bytePos >= s_aci.recEnd)
                {
                    s_aci.pbState = PB_TAIL;
                    s_aci.tail    = ACI_TAIL_HALVES;
                }
                else
                    s_aci.curByte = s_aci.tapePtr[s_aci.bytePos];
            }
            return (dur);

        case PB_TAIL:
            if (s_aci.tail-- > 0)
                return (ACI_HDR);
            s_aci.pbState = PB_DONE;
            s_aci.rec++;
            s_aci.played++;
            return (0);

        default:
            return (0);
    }
}

// Start record s_aci.rec playing from its leader.
static void __not_in_flash_func(aciStartRecord)(uint32_t now)
{
    s_aci.bytePos     = s_aci.tape.rec[s_aci.rec].ofs;
    s_aci.recEnd      = s_aci.bytePos + s_aci.tape.rec[s_aci.rec].len;
    s_aci.pbState     = PB_LEADER;
    s_aci.leaderStart = now;
    s_aci.flipSeen    = 0;
    s_aci.edgeAt      = now + ACI_HDR;
    s_aci.evPlay      = (uint16_t) (s_aci.rec + 1);
}

// A TAPEIN read: move the tape to 'now' and return the input level.
static uint8_t __not_in_flash_func(aciTapeIn)(uint32_t now)
{
    s_aci.reads++;
    if (s_aci.state != ACI_READY)
        return (s_aci.level);            // No tape: the input sits still (R waits, as on the real card).

    if (s_aci.pbState == PB_TAIL && (now - s_aci.lastRead) > ACI_ABORT)
    {
        s_aci.pbState = PB_DONE;         // All its data was read: the record is complete, the next R
        s_aci.armed   = 0;               // plays the next one.
        s_aci.rec++;
        s_aci.played++;
    }
    else if (s_aci.pbState >= PB_START && s_aci.pbState <= PB_DATA && (now - s_aci.lastRead) > ACI_ABORT)
    {
        s_aci.pbState = PB_IDLE;         // Abandoned part way (RESET, a short R): the next R plays it again.
        s_aci.armed   = 0;
        s_aci.evAbort = 1;
    }
    if (s_aci.pbState == PB_IDLE || s_aci.pbState == PB_DONE)
    {
        // The tape starts when something polls it: a read close behind another. A lone read arms.
        if (!s_aci.armed || (now - s_aci.lastRead) > ACI_POLL_GAP)
            s_aci.armed = 1;
        else if (s_aci.rec >= s_aci.tape.nrec)
        {
            s_aci.pbState = PB_END;      // Off the end: the poll rewinds or loads the next tape.
            s_aci.evEnd   = 1;
        }
        else
        {
            s_aci.armed = 0;
            aciStartRecord(now);
        }
    }
    s_aci.lastRead = now;

    if (s_aci.pbState >= PB_LEADER && s_aci.pbState <= PB_TAIL)
    {
        // The settle delay leaves the tape unread for seconds: step whole leader halves at once.
        uint32_t late = now - s_aci.edgeAt;
        if (s_aci.pbState == PB_LEADER && (int32_t) late > (int32_t) (8 * ACI_HDR))
        {
            uint32_t n = late / ACI_HDR;
            s_aci.edgeAt += n * ACI_HDR;
            s_aci.level  ^= (uint8_t) (n & 1);
        }
        while ((int32_t) (now - s_aci.edgeAt) >= 0)
        {
            uint32_t h;
            s_aci.level ^= 1;
            h = aciNextHalf(now);
            if (h == 0)
                break;
            s_aci.edgeAt += h;
        }
    }
    return (s_aci.level);
}

// Any access to the card: the output flip-flop toggles - one edge for the recorder. Input polls make
// edges too (as on the real card); their 12-cycle halves never classify as a header, so they record
// nothing.
static void __not_in_flash_func(aciFlip)(uint32_t now)
{
    uint32_t half = now - s_aci.rcLast;
    bool     slow = (now - s_aci.lastAcc) >= ACI_SLOW_ACC;

    s_aci.lastAcc = now;
    if (slow)
    {
        s_aci.flips++;
        s_aci.lastFlip = now;
        s_aci.flipSeen = 1;
    }
    if (s_aci.svState != SV_IDLE)
    {
        if (slow)
            s_aci.evDropped = 1;         // Written to while the previous session is still being saved.
        return;
    }
    s_aci.rcLast   = now;
    s_aci.rcActive = 1;
    aciDecHalf(&s_aci.rcd, half > 4000000u ? 4000000u : half);
}

//---------------------------------------------------------------------------------------------------
// The card: FUNC handler for $C000-$C0FF. Core 1, inside m6502_run - RAM-resident, no printing.
//---------------------------------------------------------------------------------------------------
static uint8_t *__not_in_flash_func(aciFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint32_t now = cpu->_M6502.cycles;
    uint16_t off = (uint16_t) (addr & 0xFF);
    uint16_t p;

    (void) data;
    aciFlip(now);
    if (!read)
        return (NULL);
    p = (uint16_t) (ACI_PROM | off);
    if ((off & ACI_TAPEIN_BIT) && aciTapeIn(now))
        p &= (uint16_t) ~1u;
    // The PROM byte, from wherever $C1xx is mapped (virtual ROM, or the physical card's PROM - one
    // bus read in place of the one the CPU made).
    return ((uint8_t *) (uintptr_t) M6502CPU_readMem(cpu, p, cpu->_PSRAM->memPtr[p]));
}

// Host /RESET: playback and recording stop where they are (a part-played record restarts).
void __not_in_flash_func(AppleACI_Reset)(void)
{
    if (s_aci.pbState >= PB_LEADER && s_aci.pbState <= PB_TAIL)
        s_aci.pbState = PB_IDLE;
    if (s_aci.svState == SV_IDLE)
    {
        s_aci.rcActive = 0;
        aciDecReset(&s_aci.rcd);
    }
}

//---------------------------------------------------------------------------------------------------
// Tape images.
//---------------------------------------------------------------------------------------------------
static inline uint32_t aciLe32(const uint8_t *p) { return ((uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24)); }
static inline uint16_t aciLe16(const uint8_t *p) { return ((uint16_t) (p[0] | (p[1] << 8))); }

static void aciTapeReady(void)
{
    uint32_t bytes = 0;

    for (uint16_t r = 0; r < s_aci.tape.nrec; r++)
        bytes += s_aci.tape.rec[r].len;
    s_aci.rec     = 0;
    s_aci.pbState = PB_IDLE;
    s_aci.state   = ACI_READY;
    debugf("Apple ACI: tape %u '%s' ready - %u record(s), %lu bytes\n", s_aci.curTape + 1, s_aci.file,
           s_aci.tape.nrec, (unsigned long) bytes);
    for (uint16_t r = 0; r < s_aci.tape.nrec && r < 8; r++)
        debugf("Apple ACI:   record %u: %lu bytes\n", r + 1, (unsigned long) s_aci.tape.rec[r].len);
}

static inline uint32_t aciBe32(const uint8_t *p) { return (((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3]); }

// AIFF (FORM/AIFF): COMM + SSND, big-endian PCM. Fills the same fields as the WAV parser.
static bool aciAiffParse(uint8_t *raw, uint32_t win, uint32_t size, uint16_t *chans)
{
    uint8_t  hdr[26];
    uint32_t ofs = 12;

    while (ofs + 16 <= win)
    {
        memcpy(hdr, &raw[ofs], 8);
        uint32_t clen = aciBe32(&hdr[4]);
        if (memcmp(hdr, "COMM", 4) == 0 && clen >= 18)
        {
            memcpy(hdr, &raw[ofs + 8], 18);
            int32_t e = (int32_t) (((hdr[8] & 0x7F) << 8) | hdr[9]) - 16383;   // 80-bit extended rate.
            *chans          = (uint16_t) ((hdr[0] << 8) | hdr[1]);
            s_aci.wav.bits  = (uint8_t) hdr[7];
            s_aci.wav.rate  = (e >= 0 && e <= 31) ? (aciBe32(&hdr[10]) >> (31 - e)) : 0;
            s_aci.wav.align = (uint16_t) (*chans * ((s_aci.wav.bits + 7) / 8));
        }
        else if (memcmp(hdr, "SSND", 4) == 0 && clen >= 8)
        {
            memcpy(hdr, &raw[ofs + 8], 4);
            s_aci.wav.pos = ofs + 16 + aciBe32(hdr);
            s_aci.wav.end = (ofs + 8 + clen <= size) ? ofs + 8 + clen : size;
            break;
        }
        ofs += 8 + clen + (clen & 1);
    }
    return (s_aci.wav.end != 0);
}

// Parse a RIFF/WAVE or FORM/AIFF header; on success set up the chunked demodulator.
static bool aciWavOpen(t_M6502CPU *cpu, uint32_t size)
{
    uint8_t  hdr[64];
    uint8_t *raw = aciPs(cpu, ACI_RAW_BUF);
    uint32_t ofs = 12;
    uint32_t win = (size < ACI_RAW_MAX) ? size : ACI_RAW_MAX;
    uint16_t fmt = 0, chans = 0;

    memcpy(hdr, raw, 12);
    s_aci.wav.aiff = (size >= 54 && memcmp(hdr, "FORM", 4) == 0 && memcmp(&hdr[8], "AIFF", 4) == 0);
    if (!s_aci.wav.aiff && (size < 44 || memcmp(hdr, "RIFF", 4) != 0 || memcmp(&hdr[8], "WAVE", 4) != 0))
        return (false);

    s_aci.wav.rate     = 0;
    s_aci.wav.end      = 0;
    s_aci.wav.winStart = 0;
    s_aci.wav.winLen   = win;
    if (s_aci.wav.aiff && aciAiffParse(raw, win, size, &chans))
        fmt = 1;                         // AIFF is always PCM.
    while (!s_aci.wav.aiff && ofs + 24 <= win)
    {
        memcpy(hdr, &raw[ofs], 8);
        uint32_t clen = aciLe32(&hdr[4]);
        if (memcmp(hdr, "fmt ", 4) == 0 && clen >= 16)
        {
            memcpy(hdr, &raw[ofs + 8], 16);
            fmt               = aciLe16(&hdr[0]);
            chans             = aciLe16(&hdr[2]);
            s_aci.wav.rate    = aciLe32(&hdr[4]);
            s_aci.wav.align   = aciLe16(&hdr[12]);
            s_aci.wav.bits    = (uint8_t) aciLe16(&hdr[14]);
        }
        else if (memcmp(hdr, "data", 4) == 0)
        {
            s_aci.wav.pos = ofs + 8;
            s_aci.wav.end = (ofs + 8 + clen <= size) ? ofs + 8 + clen : size;   // A truncated file plays what it has.
            break;
        }
        ofs += 8 + clen + (clen & 1);
    }
    if ((fmt != 1 && fmt != 0xFFFE) || chans == 0 || (s_aci.wav.bits != 8 && s_aci.wav.bits != 16) ||
        s_aci.wav.rate < 4000 || s_aci.wav.rate > 192000 || s_aci.wav.align == 0 || s_aci.wav.end == 0)
    {
        debugf("Apple ACI: '%s' - unsupported %s (format %u, %u channel(s), %u-bit, %luHz): PCM 8/16-bit needed\n",
               s_aci.file, s_aci.wav.aiff ? "AIFF" : "WAV", fmt, chans, s_aci.wav.bits, (unsigned long) s_aci.wav.rate);
        s_aci.state = ACI_ERROR;
        return (true);
    }
    s_aci.wav.cps16    = ((uint64_t) ACI_CPU_HZ << 16) / s_aci.wav.rate;
    s_aci.wav.idx      = 0;
    s_aci.wav.lastEdge = 0;
    s_aci.wav.env      = 0;
    s_aci.wav.level    = 0;
    s_aci.wav.pend     = 0;
    s_aci.wav.glitch   = 0;
    aciDecReset(&s_aci.tape);
    s_aci.tape.buf = aciPs(cpu, ACI_TAPE_BUF);
    s_aci.tape.max = ACI_TAPE_MAX;
    s_aci.state    = ACI_DECODING;
    debugf("Apple ACI: '%s' - %s %u-bit %u channel(s) %luHz, %lu.%lus of audio: demodulating\n", s_aci.file,
           s_aci.wav.aiff ? "AIFF" : "WAV", s_aci.wav.bits, chans, (unsigned long) s_aci.wav.rate,
           (unsigned long) ((s_aci.wav.end - s_aci.wav.pos) / s_aci.wav.align / s_aci.wav.rate),
           (unsigned long) (((s_aci.wav.end - s_aci.wav.pos) / s_aci.wav.align % s_aci.wav.rate) * 10 / s_aci.wav.rate));
    return (true);
}

// Fetch the next window of a WAV longer than the image buffer (completion lands in the poll).
static void aciWavWindow(t_M6502CPU *cpu)
{
    t_CoreMsg msg  = {.type = MSG_READ_SECTOR, .context = &s_aci, .requestId = 0x84};
    uint32_t  want = s_aci.wav.end - s_aci.wav.pos;

    strncpy(msg.sectorOp.filename, s_aci.file, MAX_IC_FILENAME_LEN - 1);
    msg.sectorOp.offset = s_aci.wav.pos;
    msg.sectorOp.size   = (want < ACI_RAW_MAX) ? want : ACI_RAW_MAX;
    msg.sectorOp.buffer = aciPs(cpu, ACI_RAW_BUF);
    s_aci.state         = ACI_WINDOW;
    if (!queue_try_add(&cpu->requestQueue, &msg))
    {
        s_aci.state = ACI_ERROR;
        debugf("Apple ACI: request queue full - '%s' not loaded\n", s_aci.file);
        return;
    }
    s_aci.pendingLoad = 1;
}

// One half from the zero-crossing detector. A dropout or click makes a spike - two crossings a few
// samples apart inside a real half: the spike and the half after it are folded back into the half
// it interrupted (held back one edge for the purpose), so a glitch costs nothing.
static void aciWavHalf(uint32_t half)
{
    if (s_aci.wav.pend == 0)
        s_aci.wav.pend = half;
    else if (half < ACI_MIN_HALF)
    {
        s_aci.wav.pend  += half;
        s_aci.wav.glitch = 1;
    }
    else if (s_aci.wav.glitch)
    {
        s_aci.wav.pend  += half;
        s_aci.wav.glitch = 0;
    }
    else
    {
        aciDecHalf(&s_aci.tape, s_aci.wav.pend > 4000000u ? 4000000u : s_aci.wav.pend);
        s_aci.wav.pend = half;
    }
}

// Demodulate the next slice of the WAV: zero crossings give the halves, the halves go through the
// classifier. The crossing hysteresis follows the signal envelope at 1/32 of it - low, as the ACI's
// own comparator is: tuned on real recordings, where a higher threshold missed crossings in the
// dips of a worn tape.
static void aciWavStep(t_M6502CPU *cpu)
{
    uint8_t  blk[512];
    uint8_t *raw   = aciPs(cpu, ACI_RAW_BUF);
    uint32_t limit = s_aci.wav.pos + ACI_DECODE_CHUNK;
    uint32_t align = s_aci.wav.align;

    if (limit > s_aci.wav.end)
        limit = s_aci.wav.end;
    if (limit > s_aci.wav.winStart + s_aci.wav.winLen)
        limit = s_aci.wav.winStart + s_aci.wav.winLen;
    while (s_aci.wav.pos + align <= limit)
    {
        uint32_t n = limit - s_aci.wav.pos;
        n = (n > sizeof(blk)) ? sizeof(blk) : n;
        n -= n % align;
        if (n == 0)
            break;
        memcpy(blk, &raw[s_aci.wav.pos - s_aci.wav.winStart], n);
        for (uint32_t i = 0; i < n; i += align)
        {
            int32_t s;
            if (s_aci.wav.bits == 8)
                s = s_aci.wav.aiff ? (int32_t) (int8_t) blk[i] * 256 : ((int32_t) blk[i] - 128) * 256;
            else
                s = s_aci.wav.aiff ? (int32_t) (int16_t) ((blk[i] << 8) | blk[i + 1]) : (int32_t) (int16_t) aciLe16(&blk[i]);
            int32_t mag = s < 0 ? -s : s;
            int32_t th;

            if (mag > s_aci.wav.env)
                s_aci.wav.env = mag;
            else
                s_aci.wav.env -= s_aci.wav.env >> 10;
            th = s_aci.wav.env >> 5;
            if (th < 150)
                th = 150;                // ~0.5% of full scale: below that is silence.
            if ((s_aci.wav.level == 0 && s > th) || (s_aci.wav.level == 1 && s < -th))
            {
                uint32_t samples = s_aci.wav.idx - s_aci.wav.lastEdge;
                uint64_t cyc     = ((uint64_t) samples * s_aci.wav.cps16) >> 16;
                s_aci.wav.level    ^= 1;
                s_aci.wav.lastEdge  = s_aci.wav.idx;
                aciWavHalf(cyc > 4000000u ? 4000000u : (uint32_t) cyc);
            }
            s_aci.wav.idx++;
        }
        s_aci.wav.pos += n;
    }
    if (s_aci.wav.pos + align <= s_aci.wav.end && s_aci.wav.pos + align > s_aci.wav.winStart + s_aci.wav.winLen)
    {
        aciWavWindow(cpu);               // The buffer is spent: the next part of the file.
        return;
    }
    if (s_aci.wav.pos + align > s_aci.wav.end)
    {
        if (s_aci.wav.pend)
            aciDecHalf(&s_aci.tape, s_aci.wav.pend);
        aciDecEnd(&s_aci.tape);
        if (s_aci.tape.overflow)
            debugf("Apple ACI: '%s' - more data than the %luK tape buffer, truncated\n", s_aci.file,
                   (unsigned long) (ACI_TAPE_MAX / 1024));
        if (s_aci.tape.nrec == 0)
        {
            s_aci.state = ACI_ERROR;
            debugf("Apple ACI: '%s' - no ACI records found in the audio\n", s_aci.file);
            return;
        }
        aciTapeReady();
    }
}

static void aciProcessImage(t_M6502CPU *cpu, uint32_t size)
{
    if (aciWavOpen(cpu, size))
        return;
    if (size > ACI_RAW_MAX)
        size = ACI_RAW_MAX;
    // Anything that is not a WAV is the raw bytes of one record.
    if (size > ACI_TAPE_MAX)
    {
        debugf("Apple ACI: '%s' - %lu bytes is more than a tape holds (%luK), truncated\n", s_aci.file,
               (unsigned long) size, (unsigned long) (ACI_TAPE_MAX / 1024));
        size = ACI_TAPE_MAX;
    }
    memcpy(aciPs(cpu, ACI_TAPE_BUF), aciPs(cpu, ACI_RAW_BUF), size);
    aciDecReset(&s_aci.tape);
    s_aci.tape.nrec       = 1;
    s_aci.tape.rec[0].ofs = 0;
    s_aci.tape.rec[0].len = size;
    aciTapeReady();
}

// Begin loading tape 'slot' into the deck (async - completion lands in the poll).
static void aciLoadTape(t_M6502CPU *cpu, uint8_t slot)
{
    t_CoreMsg msg = {.type = MSG_LOAD_FILE, .context = &s_aci, .requestId = 0x81};

    if (slot >= APPLEACI_QUEUE_MAX || !s_aci.files[slot][0])
        return;
    s_aci.curTape = slot;
    strcpy(s_aci.file, s_aci.files[slot]);
    strncpy(msg.fileOp.filename, s_aci.file, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = aciPs(cpu, ACI_RAW_BUF);
    msg.fileOp.size   = ACI_RAW_MAX;
    s_aci.state       = ACI_LOADING;     // The handler sees no tape until it is ready.
    s_aci.pbState     = PB_IDLE;
    if (!queue_try_add(&cpu->requestQueue, &msg))
    {
        s_aci.state = ACI_ERROR;
        debugf("Apple ACI: request queue full - tape '%s' not loaded\n", s_aci.file);
        return;
    }
    s_aci.pendingLoad = 1;
    debugf("Apple ACI: loading tape %u '%s'\n", slot + 1, s_aci.file);
}

//---------------------------------------------------------------------------------------------------
// Recording -> SD card. WAV: 8-bit mono, the firmware's waveform re-synthesised from the bytes with
// the 10s leader W writes, so a real Apple I can load it back from a player.
//---------------------------------------------------------------------------------------------------
static struct
{
    uint8_t *out;
    uint32_t o, max;
    uint8_t  blk[512];
    uint16_t bn;
    uint64_t acc;                        // Waveform time in samples, Q32.
    uint64_t spc32;                      // Samples per CPU cycle, Q32.
    uint32_t smp;                        // Samples written.
    uint32_t rate;
    uint8_t  level;
} s_wo;

static void aciWoFlush(void)
{
    if (s_wo.bn && s_wo.o + s_wo.bn <= s_wo.max)
        memcpy(&s_wo.out[s_wo.o], s_wo.blk, s_wo.bn);
    s_wo.o += s_wo.bn;
    s_wo.bn = 0;
}

static void aciWoSample(uint8_t v)
{
    s_wo.blk[s_wo.bn++] = v;
    if (s_wo.bn == sizeof(s_wo.blk))
        aciWoFlush();
    s_wo.smp++;
}

// One half of the waveform at the current level, then the level flips.
static void aciWoHalf(uint32_t cycles)
{
    uint32_t target;

    s_wo.acc += (uint64_t) cycles * s_wo.spc32;
    target    = (uint32_t) (s_wo.acc >> 32);
    while (s_wo.smp < target)
        aciWoSample(s_wo.level ? 0xE0 : 0x20);
    s_wo.level ^= 1;
}

static void aciWoSilence(uint32_t ms)
{
    uint32_t n = (s_wo.rate * ms) / 1000;

    for (uint32_t i = 0; i < n; i++)
        aciWoSample(0x80);
    s_wo.acc = (uint64_t) s_wo.smp << 32;
}

static uint32_t aciWavSize(uint32_t rate, const uint8_t *rec)
{
    uint64_t cyc = 0;

    for (uint16_t r = 0; r < s_aci.svNrec; r++)
    {
        uint32_t ones = 0;
        for (uint32_t i = 0; i < s_aci.svRec[r].len; i++)
            ones += (uint32_t) __builtin_popcount(rec[s_aci.svRec[r].ofs + i]);
        cyc += (uint64_t) ACI_WAV_LEADER * ACI_CPU_HZ + ACI_START1 + ACI_START2 +
               (uint64_t) ones * 2 * ACI_ONE + (uint64_t) (s_aci.svRec[r].len * 8 - ones) * 2 * ACI_ZERO;
    }
    return ((uint32_t) ((cyc * rate) / ACI_CPU_HZ) + rate * (s_aci.svNrec + 1) / 2 + 44 + 64);
}

static uint32_t aciBuildWav(t_M6502CPU *cpu)
{
    uint8_t *rec  = aciPs(cpu, ACI_REC_BUF);
    uint32_t rate = 22050;

    if (aciWavSize(rate, rec) > ACI_RAW_MAX)
        rate = 11025;
    if (aciWavSize(rate, rec) > ACI_RAW_MAX)
        return (0);

    memset(&s_wo, 0, sizeof(s_wo));
    s_wo.out  = aciPs(cpu, ACI_RAW_BUF);
    s_wo.max  = ACI_RAW_MAX;
    s_wo.rate  = rate;
    s_wo.spc32 = ((uint64_t) rate << 32) / ACI_CPU_HZ;
    s_wo.o     = 44;                      // Header last, once the size is known.
    aciWoSilence(250);
    for (uint16_t r = 0; r < s_aci.svNrec; r++)
    {
        uint32_t halves = (ACI_WAV_LEADER * ACI_CPU_HZ) / ACI_HDR;
        s_wo.level = 1;
        for (uint32_t i = 0; i < halves; i++)
            aciWoHalf(ACI_HDR);
        aciWoHalf(ACI_START1);
        aciWoHalf(ACI_START2);
        for (uint32_t i = 0; i < s_aci.svRec[r].len; i++)
        {
            uint8_t b = rec[s_aci.svRec[r].ofs + i];
            for (uint8_t m = 0x80; m; m >>= 1)
            {
                aciWoHalf((b & m) ? ACI_ONE : ACI_ZERO);
                aciWoHalf((b & m) ? ACI_ONE : ACI_ZERO);
            }
        }
        aciWoHalf(ACI_ZERO);             // Hold the last level briefly so the final edge is clean.
        aciWoSilence(500);
    }
    aciWoFlush();

    uint32_t dataLen = s_wo.o - 44;
    uint8_t  h[44];
    memcpy(&h[0], "RIFF", 4);
    h[4] = (uint8_t) (dataLen + 36); h[5] = (uint8_t) ((dataLen + 36) >> 8); h[6] = (uint8_t) ((dataLen + 36) >> 16); h[7] = (uint8_t) ((dataLen + 36) >> 24);
    memcpy(&h[8], "WAVEfmt ", 8);
    h[16] = 16; h[17] = 0; h[18] = 0; h[19] = 0;
    h[20] = 1; h[21] = 0;                // PCM
    h[22] = 1; h[23] = 0;                // mono
    h[24] = (uint8_t) rate; h[25] = (uint8_t) (rate >> 8); h[26] = 0; h[27] = 0;
    h[28] = (uint8_t) rate; h[29] = (uint8_t) (rate >> 8); h[30] = 0; h[31] = 0;   // byte rate = rate x 1
    h[32] = 1; h[33] = 0;                // block align
    h[34] = 8; h[35] = 0;                // bits
    memcpy(&h[36], "data", 4);
    h[40] = (uint8_t) dataLen; h[41] = (uint8_t) (dataLen >> 8); h[42] = (uint8_t) (dataLen >> 16); h[43] = (uint8_t) (dataLen >> 24);
    memcpy(s_wo.out, h, sizeof(h));
    return (s_wo.o);
}

static void aciSaveProbe(t_M6502CPU *cpu)
{
    t_CoreMsg msg = {.type = MSG_READ_SECTOR, .context = &s_aci, .requestId = 0x83};

    snprintf(s_aci.svName, sizeof(s_aci.svName), "cmt/apple1/ACI_%03u.wav", s_aci.svSeq);
    strncpy(msg.sectorOp.filename, s_aci.svName, MAX_IC_FILENAME_LEN - 1);
    msg.sectorOp.offset = 0;
    msg.sectorOp.size   = 1;
    msg.sectorOp.buffer = s_aci.svProbe;
    if (queue_try_add(&cpu->requestQueue, &msg))
        s_aci.svPending = 1;
}

static void aciSaveWrite(t_M6502CPU *cpu)
{
    t_CoreMsg msg = {.type = MSG_WRITE_FILE, .context = &s_aci, .requestId = 0x82};
    uint32_t  wavLen = aciBuildWav(cpu);
    char      binName[48];

    s_aci.svPending = 0;
    s_aci.svFail    = 0;
    if (wavLen)
    {
        strncpy(msg.fileOp.filename, s_aci.svName, MAX_IC_FILENAME_LEN - 1);
        msg.fileOp.buffer = aciPs(cpu, ACI_RAW_BUF);
        msg.fileOp.size   = wavLen;
        if (queue_try_add(&cpu->requestQueue, &msg))
            s_aci.svPending++;
    }
    else
        debugf("Apple ACI: recording too long for a WAV (%luK of audio space) - BIN only\n", (unsigned long) (ACI_RAW_MAX / 1024));

    strcpy(binName, s_aci.svName);
    strcpy(&binName[strlen(binName) - 3], "bin");
    memset(&msg.fileOp, 0, sizeof(msg.fileOp));
    strncpy(msg.fileOp.filename, binName, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = aciPs(cpu, ACI_REC_BUF);
    msg.fileOp.size   = s_aci.svLen;
    if (queue_try_add(&cpu->requestQueue, &msg))
        s_aci.svPending++;
    if (!wavLen)
        s_aci.svName[0] = '\0';          // Nothing to put in the deck.
    s_aci.svState = SV_WRITE;
    debugf("Apple ACI: writing %s%s'%s' (%u record(s), %lu bytes)\n", wavLen ? s_aci.svName : "", wavLen ? " + " : "",
           binName, s_aci.svNrec, (unsigned long) s_aci.svLen);
}

//---------------------------------------------------------------------------------------------------
// Public API.
//---------------------------------------------------------------------------------------------------
void AppleACI_SetConfig(uint8_t enable, float leaderSec)
{
    s_aci.enable = enable;
    if (!(leaderSec >= 0.1f && leaderSec <= 30.0f))
        leaderSec = APPLEACI_LEADER_DEF;
    s_aci.leaderCyc = (uint32_t) (leaderSec * (float) ACI_CPU_HZ);
    s_aci.prom[0]   = '\0';
    for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX; i++)
        s_aci.files[i][0] = '\0';
}

void AppleACI_SetProm(const char *romFile)
{
    strncpy(s_aci.prom, romFile ? romFile : "", sizeof(s_aci.prom) - 1);
    s_aci.prom[sizeof(s_aci.prom) - 1] = '\0';
}

// Install the PROM image at $C100-$C1FF as virtual ROM (bank 0, where the 6502 sees it - as a driver
// ROM loaded there would be). The image comes from flash: parseJSONStore captured it with the config.
static void aciInstallProm(t_M6502CPU *cpu)
{
    uint8_t img[513];
    int     got;

    if (!s_aci.prom[0])
        return;
    got = M6502CPU_flashRomRead(cpu, s_aci.prom, img, (int) sizeof(img));
    if (got < 256)
    {
        debugf("Apple ACI: PROM '%s' %s - $C100-$C1FF left as mapped\n", s_aci.prom,
               got <= 0 ? "could not be read" : "is under 256 bytes");
        return;
    }
    // 256 bytes = the PROM; 512 = a $C000-$C1FF dump, whose upper half is the PROM. Any other size is
    // not an ACI image: its first 256 bytes are used, with a warning.
    if (got != 256 && got != 512)
        debugf("Apple ACI: PROM '%s' is not 256 bytes - using its first 256\n", s_aci.prom);
    memcpy(&cpu->_PSRAM->RAM[ACI_PROM], &img[got == 512 ? 256 : 0], 256);
    for (uint32_t a = ACI_PROM; a < ACI_PROM + 0x100; a++)
        cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_ROM << 24) | ACI_LO;
    debugf("Apple ACI: PROM '%s' at $C100-$C1FF\n", s_aci.prom);
}

void AppleACI_SetConfigSlot(uint8_t slot, const char *tapeFile)
{
    if (slot >= APPLEACI_QUEUE_MAX || !tapeFile)
        return;
    strncpy(s_aci.files[slot], tapeFile, sizeof(s_aci.files[slot]) - 1);
    s_aci.files[slot][sizeof(s_aci.files[slot]) - 1] = '\0';
}

uint8_t AppleACI_Enabled(void)
{
    return (s_aci.enable);
}

// Install the card: every address of $C000-$C0FF becomes the handler. The 512-byte block becomes
// per-address so $C100-$C1FF (the PROM) keeps the block's own mapping.
void AppleACI_Init(t_M6502CPU *cpu)
{
    uint32_t blk = ACI_LO / MEMORY_BLOCK_SIZE;
    uint32_t ent = cpu->_SRAM.membankPtr[blk];
    uint8_t  first = 0xFF;

    if (!s_aci.enable)
        return;
    if ((ent >> 24) != MEMBANK_TYPE_PTR)
    {
        for (uint32_t a = ACI_LO; a < ACI_LO + MEMORY_BLOCK_SIZE; a++)
            cpu->_PSRAM->memPtr[a] = ent;
        cpu->_SRAM.membankPtr[blk] = (MEMBANK_TYPE_PTR << 24) | ACI_LO;
    }
    for (uint32_t a = ACI_LO; a < ACI_PROM; a++)
    {
        cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_FUNC << 24) | a;
        M6502_SET_MEMIO(cpu, a, aciFunc);
    }
    aciInstallProm(cpu);
    g_qBufLen = 0;                       // Stream barrier: the region's meaning just changed.

    s_aci.tape.buf = aciPs(cpu, ACI_TAPE_BUF);
    s_aci.tapePtr  = s_aci.tape.buf;
    s_aci.rcd.buf  = aciPs(cpu, ACI_REC_BUF);
    s_aci.rcd.max  = ACI_REC_MAX;
    aciDecReset(&s_aci.rcd);
    s_aci.rcActive = 0;
    s_aci.state    = ACI_NOTAPE;
    s_aci.pbState  = PB_IDLE;
    s_aci.svState  = SV_IDLE;
    s_aci.svSeq    = 1;
    s_aci.reqLoad  = 0;
    cpu->cmtActive = true;               // INF payload flag: the web GUI shows the CMT menu.

    for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX; i++)
    {
        if (s_aci.files[i][0])
        {
            first = i;
            break;
        }
    }
    debugf("Apple ACI: virtual cassette interface at $C000-$C0FF (PROM $C100-$C1FF), leader >= %lu.%lus%s\n",
           (unsigned long) (s_aci.leaderCyc / ACI_CPU_HZ), (unsigned long) ((s_aci.leaderCyc % ACI_CPU_HZ) * 10 / ACI_CPU_HZ),
           first == 0xFF ? " - no tape in the deck" : "");
    if (first != 0xFF)
        s_aci.reqLoad = (int8_t) (first + 1);
}

// Periodic poll (Core 1, top level of the emulation loop): events, loads, demodulation, saves.
uint8_t AppleACI_Poll(t_M6502CPU *cpu)
{
    uint32_t now = cpu->_M6502.cycles;

    if (s_aci.evPlay)
    {
        uint16_t r = (uint16_t) (s_aci.evPlay - 1);
        s_aci.evPlay = 0;
        debugf("Apple ACI: playing record %u/%u (%lu bytes) from '%s'\n", r + 1, s_aci.tape.nrec,
               (unsigned long) s_aci.tape.rec[r].len, s_aci.file);
    }
    if (s_aci.evAbort)
    {
        s_aci.evAbort = 0;
        debugf("Apple ACI: record %u left part way through - the next read starts it again\n", s_aci.rec + 1);
    }
    if (s_aci.evDropped)
    {
        s_aci.evDropped = 0;
        debugf("Apple ACI: output ignored - the previous recording is still being written\n");
    }
    // A record whose data has all been read is complete once the reader has gone: it never reads the
    // trailing tone, so without this the tape would sit in its tail until the next R. At the end of
    // the tape that moves the carousel on straight away, as a deck that ran out would.
    if (s_aci.state == ACI_READY && s_aci.pbState == PB_TAIL && (now - s_aci.lastRead) > ACI_TAIL_IDLE)
    {
        s_aci.pbState = PB_DONE;
        s_aci.armed   = 0;
        s_aci.rec++;
        s_aci.played++;
        if (s_aci.rec >= s_aci.tape.nrec)
        {
            s_aci.pbState = PB_END;
            s_aci.evEnd   = 1;
        }
    }
    if (s_aci.evEnd)
    {
        s_aci.evEnd = 0;
        for (uint8_t nxt = (uint8_t) (s_aci.curTape + 1); nxt < APPLEACI_QUEUE_MAX; nxt++)
        {
            if (s_aci.files[nxt][0])
            {
                debugf("Apple ACI: end of tape %u - next tape\n", s_aci.curTape + 1);
                s_aci.reqLoad = (int8_t) (nxt + 1);
                break;
            }
        }
        if (!s_aci.reqLoad)
        {
            s_aci.rec     = 0;
            s_aci.pbState = PB_IDLE;
            debugf("Apple ACI: end of tape %u - rewound\n", s_aci.curTape + 1);
        }
    }
    if (s_aci.reqRewind)
    {
        s_aci.reqRewind = 0;
        if (s_aci.state == ACI_READY)
        {
            s_aci.rec     = 0;
            s_aci.pbState = PB_IDLE;
            debugf("Apple ACI: tape rewound\n");
        }
    }

    // Recording session over? (Output quiet - measured in CPU cycles, so it holds at any speed.)
    if (s_aci.rcActive && s_aci.svState == SV_IDLE && (now - s_aci.rcLast) > ACI_REC_IDLE)
    {
        s_aci.rcActive = 0;
        aciDecEnd(&s_aci.rcd);
        if (s_aci.rcd.nrec)
        {
            s_aci.svNrec = s_aci.rcd.nrec;
            s_aci.svLen  = s_aci.rcd.len;
            memcpy(s_aci.svRec, s_aci.rcd.rec, sizeof(s_aci.svRec));
            debugf("Apple ACI: recorded %u record(s), %lu bytes%s\n", s_aci.svNrec, (unsigned long) s_aci.svLen,
                   s_aci.rcd.overflow ? " (TRUNCATED - capture limit)" : "");
            s_aci.svState = SV_PROBE;
            aciSaveProbe(cpu);
        }
        aciDecReset(&s_aci.rcd);
    }
    // The WAV is built in the image buffer: only once no load or demodulation needs it.
    if (s_aci.svState == SV_BUILD && !s_aci.pendingLoad && s_aci.state != ACI_DECODING && s_aci.state != ACI_WINDOW)
        aciSaveWrite(cpu);

    // A requested load waits for a save to clear the image buffer.
    if (s_aci.reqLoad && !s_aci.pendingLoad && s_aci.svState != SV_BUILD && s_aci.svState != SV_WRITE)
    {
        uint8_t slot = (uint8_t) (s_aci.reqLoad - 1);
        s_aci.reqLoad = 0;
        aciLoadTape(cpu, slot);
    }
    if (s_aci.state == ACI_DECODING)
        aciWavStep(cpu);

    // Responses - the push-back contract: a foreign message is requeued and the drain stops.
    while (s_aci.pendingLoad || s_aci.svPending)
    {
        t_CoreMsg rsp;
        if (!queue_try_remove(&cpu->responseQueue, &rsp))
            break;
        if (rsp.context != (void *) &s_aci)
        {
            queue_add_blocking(&cpu->responseQueue, &rsp);
            break;
        }
        if (rsp.type == MSG_READ_COMPLETE && rsp.requestId == 0x84)
        {
            s_aci.pendingLoad = 0;
            if (!rsp.response.success || rsp.response.size == 0)
            {
                s_aci.state = ACI_ERROR;
                debugf("Apple ACI: '%s' - read failed at offset %lu\n", s_aci.file, (unsigned long) s_aci.wav.pos);
                continue;
            }
            s_aci.wav.winStart = s_aci.wav.pos;
            s_aci.wav.winLen   = rsp.response.size;
            s_aci.state        = ACI_DECODING;
            continue;
        }
        if (rsp.type == MSG_READ_COMPLETE)
        {
            s_aci.svPending = 0;
            if (rsp.response.success && s_aci.svSeq < 999)
            {
                s_aci.svSeq++;           // Name taken: try the next.
                aciSaveProbe(cpu);
            }
            else
                s_aci.svState = SV_BUILD;
            continue;
        }
        if (rsp.type == MSG_WRITE_COMPLETE)
        {
            if (!rsp.response.success)
                s_aci.svFail = 1;
            if (s_aci.svPending)
                s_aci.svPending--;
            if (s_aci.svPending == 0)
            {
                s_aci.svState = SV_IDLE;
                s_aci.svSeq++;
                if (s_aci.svFail)
                    debugf("Apple ACI: writing the recording to the SD card FAILED\n");
                else if (s_aci.svName[0])
                {
                    debugf("Apple ACI: recording saved - '%s' is now in the deck\n", s_aci.svName);
                    // Into the first free carousel slot (or the last), and into the deck: R reads it back.
                    uint8_t slot = APPLEACI_QUEUE_MAX - 1;
                    for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX; i++)
                    {
                        if (!s_aci.files[i][0])
                        {
                            slot = i;
                            break;
                        }
                    }
                    if (s_aci.files[slot][0])
                        debugf("Apple ACI: carousel full - '%s' leaves tape slot %u\n", s_aci.files[slot], slot + 1);
                    AppleACI_SetConfigSlot(slot, s_aci.svName);
                    s_aci.reqLoad = (int8_t) (slot + 1);
                }
            }
            continue;
        }
        s_aci.pendingLoad = 0;
        if (rsp.type == MSG_LOAD_COMPLETE)
        {
            uint32_t got = rsp.response.size;
            if (!rsp.response.success || got == 0)
            {
                s_aci.state = ACI_ERROR;
                debugf("Apple ACI: tape '%s' not found on the SD card\n", s_aci.file);
            }
            else
            {
                s_aci.rawSize = got;     // The file's size; the buffer holds its first ACI_RAW_MAX.
                aciProcessImage(cpu, got);
            }
        }
    }
    return (0);
}

//---------------------------------------------------------------------------------------------------
// Debug shell 'aci'.
//---------------------------------------------------------------------------------------------------
void AppleACI_DbgStatus(void)
{
    static const char *stName[] = { "no tape", "loading", "demodulating", "ready", "ERROR", "loading" };
    static const char *pbName[] = { "stopped", "leader", "start bit", "data", "tail", "between records", "end" };

    if (!s_aci.enable)
    {
        debugf("Apple ACI: interface not enabled\n");
        return;
    }
    debugf("Apple ACI: '%s' %s, record %u/%u, %s, input %u\n", s_aci.file, stName[s_aci.state], s_aci.rec + 1,
           s_aci.tape.nrec, pbName[s_aci.pbState], s_aci.level);
    if (s_aci.pbState == PB_DATA)
        debugf("Apple ACI: byte %lu of %lu\n", (unsigned long) (s_aci.bytePos - s_aci.tape.rec[s_aci.rec].ofs),
               (unsigned long) s_aci.tape.rec[s_aci.rec].len);
    debugf("Apple ACI: %lu input reads, %lu write-style toggles, %lu record(s) played; recorder %s (%lu bytes, %u record(s))%s\n",
           (unsigned long) s_aci.reads, (unsigned long) s_aci.flips, (unsigned long) s_aci.played,
           s_aci.rcActive ? "active" : "idle", (unsigned long) s_aci.rcd.len, s_aci.rcd.nrec,
           s_aci.svState != SV_IDLE ? " - saving" : "");
    for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX; i++)
    {
        if (s_aci.files[i][0])
            debugf("Apple ACI: tape %u%s '%s'\n", i + 1, i == s_aci.curTape ? " [in deck]" : "", s_aci.files[i]);
    }
}

// 'aci next' (slot < 0) / 'aci sel <n>'. Core 0: the request is carried out by the poll.
void AppleACI_DbgSelect(int slot)
{
    if (slot < 0)
    {
        for (uint8_t nxt = (uint8_t) (s_aci.curTape + 1); nxt < APPLEACI_QUEUE_MAX; nxt++)
        {
            if (s_aci.files[nxt][0])
            {
                s_aci.reqLoad = (int8_t) (nxt + 1);
                return;
            }
        }
        debugf("Apple ACI: no further tapes in the carousel\n");
        return;
    }
    if (slot >= 1 && slot <= APPLEACI_QUEUE_MAX && s_aci.files[slot - 1][0])
        s_aci.reqLoad = (int8_t) slot;
    else
        debugf("Apple ACI: tape slot %d is empty\n", slot);
}

void AppleACI_DbgRewind(void)
{
    s_aci.reqRewind = 1;
}

//---------------------------------------------------------------------------------------------------
// Web GUI deck integration (the navbar CMT dropdown): "<active>|<count>|<mode>|<file0>|..." as the
// Sharp and BBC decks; mode 0 = virtual (the only mode).
//---------------------------------------------------------------------------------------------------
void AppleACI_GetQueueString(char *buf, size_t len)
{
    int count = 0, active = 0, n;

    if (buf == NULL || len == 0)
        return;
    buf[0] = '\0';
    if (!s_aci.enable)
        return;
    for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX; i++)
    {
        if (s_aci.files[i][0])
        {
            if (i == s_aci.curTape)
                active = count;
            count++;
        }
    }
    n = snprintf(buf, len, "%d|%d|0", active, count);
    for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX && n > 0 && (size_t) n < len; i++)
    {
        if (s_aci.files[i][0])
            n += snprintf(buf + n, len - (size_t) n, "|%s", s_aci.files[i]);
    }
}

// Web GUI queue edits "<op>:<arg>": A:<file> add, D:<idx> delete, S:<idx> select, M:<n> ignored.
// Core 0, with the 6502 core held; loads are handed to the poll.
void AppleACI_QueueChange(t_M6502CPU *cpu, const char *param)
{
    int8_t  slotOf[APPLEACI_QUEUE_MAX];
    uint8_t count = 0;
    int     idx;

    (void) cpu;
    if (!s_aci.enable || param == NULL || param[1] != ':')
        return;
    for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX; i++)
    {
        if (s_aci.files[i][0])
            slotOf[count++] = (int8_t) i;
    }
    switch (param[0])
    {
        case 'A':
            for (uint8_t i = 0; i < APPLEACI_QUEUE_MAX; i++)
            {
                if (!s_aci.files[i][0])
                {
                    AppleACI_SetConfigSlot(i, &param[2]);
                    debugf("Apple ACI: tape added to slot %u: '%s'\n", i + 1, &param[2]);
                    if (count == 0)
                        s_aci.reqLoad = (int8_t) (i + 1);   // The first tape goes straight into the deck.
                    return;
                }
            }
            debugf("Apple ACI: carousel full - tape not added\n");
            return;

        case 'D':
            idx = atoi(&param[2]);
            if (idx >= 0 && idx < count)
            {
                s_aci.files[slotOf[idx]][0] = '\0';
                debugf("Apple ACI: tape %d removed\n", idx + 1);
            }
            return;

        case 'S':
            idx = atoi(&param[2]);
            if (idx >= 0 && idx < count)
                s_aci.reqLoad = (int8_t) (slotOf[idx] + 1);
            return;

        default:
            return;
    }
}
