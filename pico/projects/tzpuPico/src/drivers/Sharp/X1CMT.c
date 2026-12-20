/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            X1CMT.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Virtual Cassette (CMT) unit for the Sharp X1 / X1 Turbo - engine + interface.
//                  See X1CMT.h for the X1 cassette port map, the sub-CPU transport protocol and the .tap
//                  file format this engine plays and records.
//
//                  Why this is NOT the Sharp MZ CMT engine (drivers/Sharp/CMT.c): the MZ world stores tapes
//                  as MZF files - a 128-byte header record plus a body - and the deck driver has to ENCODE
//                  them into a SHARP-PWM waveform (leader, tape-mark, start bit, 8 data bits, checksum).
//                  The X1 world stores tapes as .tap files, which are already the cassette waveform: a
//                  constant-rate 1-bit-per-sample recording of the read line. So there is no codec here at
//                  all. Playback clocks the stored bitstream onto Port B bit1 against the wall clock, and
//                  record samples Port C bit0 back into the same representation. Everything that differs
//                  between the two machines - format, transport, ports - differs completely, which is why
//                  the X1 gets its own engine rather than another family inside CMT.c.
//
//                  Three things are intercepted, and only while the deck is VIRTUAL:
//                    1. 0x1A01 (8255 Port B) reads  - the real port is read, then bit1 (READ DATA) is
//                       replaced with the virtual tape's current sample. Every other bit (V-DISP, IBF/OBF,
//                       IPL RESET, BUSY, CV-SYNC, -BREAK) is left exactly as the hardware reported it.
//                    2. 0x1900-0x19FF (sub-CPU) - the command stream is tracked so cassette control (0xE9)
//                       can drive the virtual transport, and so the deck-status (0xEA) and sensor (0xEB)
//                       replies can be answered from the virtual deck instead of the real one, which has no
//                       tape in it. The 0xE9 PARAMETER is rewritten to STOP on its way to the real sub-CPU
//                       so a virtual tape can never spin (or record over) a tape sitting in the real deck.
//                       The write itself is always passed through, so the 8255 IBF/OBF handshake with the
//                       real sub-CPU keeps running exactly as the BIOS expects.
//                    3. 0x1A02 / 0x1A03 (8255 Port C, direct and bit-set/reset) writes - WRITE DATA (PC0)
//                       is sampled into the record buffer. The write still reaches the hardware.
//
//                  Playback STREAMS from SD. X1 .tap files run from ~60KB to ~7MB (44.1/48kHz transfers of
//                  long multi-load games), so staging a whole tape in RAM is not an option. A ring buffer
//                  follows the head, refilled a sector at a time through the inter-core queue. The refill is
//                  pumped from the Port B read handler - NOT only from PollCB, which runs about every 250ms
//                  and could not keep a 48kHz tape (6000 bytes/s) fed. Same reasoning, and the same
//                  inline-drain pattern, as the SASI driver's status read.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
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

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <unistd.h>            // sbrk() - used to measure the free PSRAM heap before sizing the record buffer.
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/X1CMT.h"
#include "debug.h"

t_X1CMT *x1cmtCtrl = NULL;  // Control structure for the X1 virtual CMT (single instance).

// Verbose diagnostics: per-command sub-CPU tracing and stream/ring accounting. Off by default; set to 1 when
// bringing the deck up on hardware or chasing a transport/timing issue. State milestones (play, stop, record
// started/written, underrun) stay on either way.
// NB: leave this OFF while a tape is actually loading. Each x1cmtVdbg() is a debugf over USB CDC from the
// Z80 core, which stalls Core 1 for a few hundred microseconds - longer than the 125us half-cycle the X1 is
// timing. Per-fetch logging alone (twice a second on an 8kHz tape) injects a dropout, and a corrupt byte,
// into every block. Turn it on to watch the transport and the SD refill; turn it off to test decoding.
#define X1CMT_DEBUG_VERBOSE 0
#if X1CMT_DEBUG_VERBOSE
#define x1cmtVdbg(...) debugf(__VA_ARGS__)
#else
#define x1cmtVdbg(...) ((void) 0)
#endif

// .tap container layout (see X1CMT.h for the full field list).
#define X1CMT_TAP_HDR_LEN     0x28  // Header length of the "TAPE"-identified variant.
#define X1CMT_TAP_RAW_HDR_LEN 0x04  // Header length of the headerless variant (sample rate only).
#define X1CMT_TAP_OFS_NOTCH   0x1A
#define X1CMT_TAP_OFS_FORMAT  0x1B
#define X1CMT_TAP_OFS_RATE    0x1C
#define X1CMT_TAP_OFS_BITS    0x20
#define X1CMT_TAP_OFS_POS     0x24

// Sample-rate sanity window. Real-world X1 tapes use 8000 (the vast majority), 22050, 24000, 32000, 44100
// and 48000; anything outside this window means the header was misread, so fall back to the common rate.
#define X1CMT_RATE_MIN        1000
#define X1CMT_RATE_MAX        192000
#define X1CMT_RATE_DEFAULT    8000

// Record capture. 16kHz gives ~6.7 samples per cycle of the X1's 2400Hz mark tone - comfortably enough to
// place every edge - while costing only 2000 bytes/s, so a modest buffer holds a long SAVE. (For reference,
// most tapes in circulation are sampled at 8000Hz, which the X1's ratio-based decoder also reads happily;
// 16kHz simply removes any doubt about edge placement in a freshly captured tape.)
// 48kHz, not the obvious 16kHz. A 0 cell's half is 125us, so 16kHz put just TWO samples across it and one
// sample of quantisation error was enough to round a 0 cell up to a 1 cell's length. Decoding the first real
// SAVEs showed exactly that: isolated single-bit errors, roughly one per few hundred bytes (a 22H quote read
// back as 23H). At 48kHz a short half is six samples, so the same error is a sixth of a cell and harmless.
#define X1CMT_REC_RATE        48000
#define X1CMT_REC_BUF_MIN     (64u * 1024u)    // Smallest useful capture buffer (~11s at 48kHz).
// Cap on the capture buffer (~32s at 48kHz, which is far longer than any program SAVE).  It was 512KB, but
// this buffer is allocated on the FIRST record and never released, out of the same heap the floppy image
// buffers and - crucially - a config apply come from.  On an X1 with two 1.3MB drive buffers that left too
// little for the apply's 70KB config header, and calloc() PANICS rather than failing under the SDK default
// PICO_MALLOC_PANIC=1: a silent hang, a watchdog reset 30s later, and a config that never reached flash.
#define X1CMT_REC_BUF_MAX     (192u * 1024u)
#define X1CMT_REC_HEAP_RSVD   (192u * 1024u)   // Heap left for WiFi/ESP/dir-cache allocations.

// Forward declarations.
static void x1cmtPumpStream(void);
static void x1cmtStopDeck(void);
static void x1cmtRecFinalise(void);

// ---------------------------------------------------------------------------------------------------
// Small helpers.
// ---------------------------------------------------------------------------------------------------

// Read a 32-bit little-endian value from a byte buffer.
static inline uint32_t x1cmtLe32(const uint8_t *p)
{
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

// Write a 32-bit little-endian value into a byte buffer.
static inline void x1cmtPutLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t) (v & 0xFF);
    p[1] = (uint8_t) ((v >> 8) & 0xFF);
    p[2] = (uint8_t) ((v >> 16) & 0xFF);
    p[3] = (uint8_t) ((v >> 24) & 0xFF);
}

// Conservative lower bound on the free PSRAM heap. calloc()/malloc() PANIC rather than return NULL under the
// SDK default PICO_MALLOC_PANIC=1, so an allocation this size or larger must never be attempted blind - the
// same measure-first approach the X1FDC uses to size its drive buffers.
static size_t x1cmtFreeHeap(void)
{
    extern char __HeapLimit;
    char *heapBrk = (char *) sbrk(0);
    return (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;
}

// Number of parameter bytes the main Z80 must still send after this sub-CPU command byte. Taken from the
// Sharp sub-CPU command table: timer set D0-D7 take 6, interrupt-vector set E4 / TV control E7 / cassette
// control E9 take 1, calendar set EC and clock set EE take 3, everything else takes none. Tracking this is
// what keeps a parameter byte from being mistaken for the next command.
static int x1cmtSubParamLen(uint8_t cmd)
{
    if (cmd >= 0xD0 && cmd <= 0xD7)
        return 6;
    switch (cmd)
    {
    case 0xE4:  // Interrupt vector set.
    case 0xE7:  // TV control.
    case X1CMT_SUBCMD_CTRL:
        return 1;
    case 0xEC:  // Calendar set.
    case 0xEE:  // Clock set.
        return 3;
    default:
        return 0;
    }
}

// ---------------------------------------------------------------------------------------------------
// Playback stream - ring buffer over the .tap file on SD.
// ---------------------------------------------------------------------------------------------------

// Total bytes of the current tape that hold sample data, or 0 when the length is not declared (the
// headerless .tap variant), in which case the end of tape is found by reading off the end of the file.
static inline uint32_t x1cmtTapeBytes(void)
{
    if (x1cmtCtrl->totalSamples == 0)
        return 0;
    return x1cmtCtrl->dataOfs + ((x1cmtCtrl->totalSamples + 7u) >> 3);
}

// Point the streaming window at a file offset, dropping whatever it currently holds. Fetches already in
// flight cannot be cancelled and their data would land at the wrong place in the ring, so they are counted
// off into `discard` and their completions thrown away; no new fetch is issued until they have all drained.
static void __func_in_RAM(x1cmtRingSeek)(uint32_t fileOfs)
{
    t_X1CMT *cmt = x1cmtCtrl;

    cmt->ringStart = fileOfs & ~(uint32_t) (X1CMT_CHUNK - 1);
    cmt->ringLen = 0;
    cmt->fetchOfs = cmt->ringStart;
    cmt->discard += cmt->inFlight;
    cmt->inFlight = 0;
}

// Top the streaming window up. Several chunk fetches are kept in flight at once: each one only carries 512
// bytes (MSG_READ_SECTOR is a single sector), so with just one outstanding the refill rate is capped at one
// sector per inter-core round trip - and any hiccup on Core 0 then starves the tape. A starved tape is not a
// slow tape, it is a CORRUPT one: playback freezes at the last sample, which the machine sees as a DC
// dropout in the middle of a program and abandons the load. Fetches are issued in ascending order and
// complete in order (one FIFO), so each completion simply extends the window by one chunk. Chunk-aligned,
// in-order fetching is also what makes the plain `ring[offset % X1CMT_RING_SIZE]` addressing valid.
static void __func_in_RAM(x1cmtRequestChunk)(void)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (cmt->ring == NULL || cmt->requestQueue == NULL || cmt->discard > 0)
        return;
    if (cmt->queueCount == 0 || cmt->queueIdx >= cmt->queueCount)
        return;

    uint32_t limit = x1cmtTapeBytes();

    while (cmt->inFlight < X1CMT_MAX_INFLIGHT)
    {
        // Reserve ring space for every chunk already in flight as well as the bytes already held, so an
        // outstanding fetch can never be handed a buffer slot the head has not yet passed.
        uint32_t reserved = cmt->ringLen + (uint32_t) cmt->inFlight * X1CMT_CHUNK;
        if (reserved > (uint32_t) (X1CMT_RING_SIZE - X1CMT_CHUNK))
            return;
        if (limit != 0 && cmt->fetchOfs >= limit)
            return;  // The whole declared tape is buffered or requested - nothing more to read.

        t_CoreMsg msg = {0};
        msg.type = MSG_READ_SECTOR;
        msg.context = (void *) cmt;
        msg.requestId = ++cmt->reqSeq;
        strncpy(msg.sectorOp.filename, cmt->queue[cmt->queueIdx], MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.offset = cmt->fetchOfs;
        msg.sectorOp.size = X1CMT_CHUNK;
        msg.sectorOp.buffer = &cmt->ring[cmt->fetchOfs % X1CMT_RING_SIZE];

        if (!queue_try_add(cmt->requestQueue, &msg))
            return;  // Queue momentarily full - retried on the next pump.

        x1cmtVdbg("X1CMT: fetch %lu (inflight %d)\r\n", (unsigned long) cmt->fetchOfs, cmt->inFlight + 1);
        cmt->fetchOfs += X1CMT_CHUNK;
        cmt->inFlight++;
    }
}

// Parse the .tap container header out of the first chunk of the file. Two variants exist: the "TAPE"
// identified one (0x28-byte header carrying the sample rate, the tape length in bits and a play position),
// and a headerless one whose first 4 bytes are just the sample rate. Both are common in the wild.
static void x1cmtParseHeader(void)
{
    t_X1CMT *cmt = x1cmtCtrl;
    const uint8_t *h = cmt->ring;  // ringStart is 0 here, so ring[0..] is file[0..].

    if (h[0] == 'T' && h[1] == 'A' && h[2] == 'P' && h[3] == 'E' && h[X1CMT_TAP_OFS_FORMAT] == 0x01)
    {
        cmt->dataOfs = X1CMT_TAP_HDR_LEN;
        cmt->sampleRate = x1cmtLe32(&h[X1CMT_TAP_OFS_RATE]);
        cmt->totalSamples = x1cmtLe32(&h[X1CMT_TAP_OFS_BITS]);
    }
    else
    {
        // Headerless variant - the sample rate is the whole header. The tape length is then unknown, so the
        // end of tape is detected by reading past the end of the file instead.
        cmt->dataOfs = X1CMT_TAP_RAW_HDR_LEN;
        cmt->sampleRate = x1cmtLe32(&h[0]);
        cmt->totalSamples = 0;
    }

    if (cmt->sampleRate < X1CMT_RATE_MIN || cmt->sampleRate > X1CMT_RATE_MAX)
    {
        debugf("X1CMT: implausible sample rate %lu in '%s', using %d\r\n", (unsigned long) cmt->sampleRate,
               cmt->queue[cmt->queueIdx], X1CMT_RATE_DEFAULT);
        cmt->sampleRate = X1CMT_RATE_DEFAULT;
    }

    // Samples per microsecond in Q32, so the hot read path needs one multiply rather than a 64-bit divide.
    cmt->sampleQ32 = (uint32_t) (((uint64_t) cmt->sampleRate << 32) / 1000000ULL);
    cmt->hdrValid = true;
    debugf("X1CMT: tape '%s' %luHz, %lu samples declared, data at %lu\r\n", cmt->queue[cmt->queueIdx],
           (unsigned long) cmt->sampleRate, (unsigned long) cmt->totalSamples, (unsigned long) cmt->dataOfs);
}

// Drain inter-core completions belonging to this driver. Foreign messages are put back and the drain stops,
// per the shared-queue contract. Called both from PollCB and, crucially, inline from the Port B read handler
// - a 48kHz tape needs a fresh chunk roughly every 85ms, far more often than the ~250ms driver poll.
static void __func_in_RAM(x1cmtDrainResponses)(void)
{
    t_X1CMT *cmt = x1cmtCtrl;
    t_CoreMsg resp;

    while (queue_try_remove(cmt->responseQueue, &resp))
    {
        if (resp.context != (void *) cmt)
        {
            queue_try_add(cmt->responseQueue, &resp);
            break;
        }

        if (resp.type == MSG_READ_COMPLETE)
        {
            // Completions arrive in issue order, so the oldest outstanding fetch is the one that just landed;
            // a seek counts its in-flight fetches into `discard` and those are dropped here.
            if (cmt->discard > 0)
            {
                cmt->discard--;
                continue;
            }
            if (cmt->inFlight <= 0)
                continue;  // Stray completion - nothing outstanding.
            cmt->inFlight--;

            if (resp.response.success)
            {
                cmt->ringLen += X1CMT_CHUNK;
                if (!cmt->hdrValid && cmt->ringStart == 0 && cmt->ringLen >= X1CMT_TAP_HDR_LEN)
                    x1cmtParseHeader();
            }
            else
            {
                // A short read is how the end of the file announces itself: MSG_READ_SECTOR only reports
                // success when a whole sector was delivered. When the tape declares its length, the partial
                // final sector has already been copied into the ring by the ESP handler, so accept it and let
                // the declared sample count bound the playback; otherwise stop the tape here. Either way, up
                // to one sector of the trailing leader may be lost, which is past the recorded program.
                uint32_t endOfs = cmt->ringStart + cmt->ringLen;   // Offset this fetch was to deliver.
                uint32_t limit = x1cmtTapeBytes();
                if (limit != 0 && endOfs < limit)
                    cmt->ringLen += X1CMT_CHUNK;
                else if (cmt->totalSamples == 0)
                    cmt->totalSamples = (endOfs - cmt->dataOfs) << 3;
                x1cmtVdbg("X1CMT: short read at %lu - end of tape\r\n", (unsigned long) endOfs);
            }
        }
        else if (resp.type == MSG_WRITE_COMPLETE)
        {
            cmt->recWritePending = false;
            if (!resp.response.success)
                debugf("X1CMT: recording failed to write to SD\r\n");
        }
    }
}

// Service the streaming window: collect anything Core 0 has finished, then top the window back up.
static void __func_in_RAM(x1cmtPumpStream)(void)
{
    if (x1cmtCtrl->inFlight > 0 || x1cmtCtrl->discard > 0 || x1cmtCtrl->recWritePending)
        x1cmtDrainResponses();
    x1cmtRequestChunk();
}

// Select a tape from the queue and park the head at its start. The header is re-read (tapes can be swapped
// under us from the web GUI), so playback holds until the first chunk lands.
static void __func_in_RAM(x1cmtSelectTape)(int idx)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (idx < 0 || idx >= cmt->queueCount)
        return;
    cmt->queueIdx = idx;
    cmt->hdrValid = false;
    cmt->totalSamples = 0;
    cmt->dataOfs = X1CMT_TAP_HDR_LEN;
    cmt->sampleRate = X1CMT_RATE_DEFAULT;
    cmt->sampleQ32 = (uint32_t) (((uint64_t) X1CMT_RATE_DEFAULT << 32) / 1000000ULL);
    cmt->curSample = 0;
    cmt->baseSample = 0;
    cmt->baseUs = time_us_64();
    cmt->atEnd = false;
    x1cmtRingSeek(0);
    x1cmtPumpStream();
}

// Rewind the current tape to its start without re-reading the header.
static void __func_in_RAM(x1cmtRewindTape)(void)
{
    t_X1CMT *cmt = x1cmtCtrl;

    cmt->curSample = 0;
    cmt->baseSample = 0;
    cmt->baseUs = time_us_64();
    cmt->atEnd = false;
    // With a parsed header the window can open straight at the sample data; without one it has to start at
    // the file header so the next chunk can be parsed.
    x1cmtRingSeek(cmt->hdrValid ? cmt->dataOfs : 0);
    x1cmtPumpStream();
}

// Hold the tape still: re-datum the wall clock at the current head position so the time spent waiting (for
// the header, or for a stalled refill) is not credited as tape motion.
static inline void x1cmtHold(uint64_t now)
{
    x1cmtCtrl->baseUs = now;
    x1cmtCtrl->baseSample = x1cmtCtrl->curSample;
}

// The head reached the end of the tape. A real deck's end-of-tape sensor stops the transport and the
// sub-CPU reports STOP, so do the same; the END sensor bit stays set until the tape is moved.
// Report how the playback actually went. `tape` vs `wall` should agree within a fraction of a percent - a
// mismatch means the sample clock is wrong. `max poll gap` must stay well under one half-cycle of the tape
// (125us on a standard 8kHz X1 tape) or the machine physically could not see every transition.
static void __func_in_RAM(x1cmtReportPlayback)(const char *why)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (cmt->pbReads == 0 || cmt->sampleRate == 0)
        return;
    uint32_t tapeMs = (uint32_t) (((uint64_t) (cmt->curSample - cmt->playStartSample) * 1000ULL) / cmt->sampleRate);
    uint32_t wallMs = (uint32_t) ((time_us_64() - cmt->playStartUs) / 1000ULL);
    // pbGapsOver (gap > half a cell) is EXPECTED - it is the IPL's own ~226us inter-bit delay (7298H), once
    // per bit. pbGapsCell (gap > a WHOLE cell) is the fatal one: the sample then lands beyond the cell and
    // reads the wrong level, corrupting a byte. On a good load it must be ZERO.
    debugf("X1CMT: %s - tape %lums wall %lums, %lu reads, %lu delays (%lu OVERSHOT the %luus cell, max %luus), "
           "raw PortB %02X\r\n",
           why, (unsigned long) tapeMs, (unsigned long) wallMs, (unsigned long) cmt->pbReads,
           (unsigned long) cmt->pbGapsOver, (unsigned long) cmt->pbGapsCell, (unsigned long) cmt->cellUs,
           (unsigned long) cmt->pbMaxGapUs, cmt->pbRaw);
}

static void __func_in_RAM(x1cmtEndOfTape)(void)
{
    x1cmtCtrl->atEnd = true;
    x1cmtCtrl->playing = false;
    x1cmtCtrl->deckStatus = X1CMT_CTRL_STOP;
    x1cmtReportPlayback("end of tape");
    debugf("X1CMT: end of tape (queue[%d])\r\n", x1cmtCtrl->queueIdx);
}

// Choose a playback speed this machine can actually decode, from the inter-bit delays just measured.
//
// The X1 samples each bit once, `delay` microseconds after its rising edge, then immediately hunts the next
// rising edge. For a short (4000Hz) cell of length C that requires BOTH:
//     C/2 < delay          - so the sample falls in the cell's low half and reads 0 rather than 1
//     delay + poll < C     - so the following sync poll still precedes the next edge, or a cycle is skipped
// Long (2000Hz) cells are 2C and satisfy both automatically. So C must sit between the longest delay (plus
// a little for the sync poll and jitter) and twice the shortest. If the tape's native 250us cell already
// clears that, nothing is changed; otherwise the sample clock is scaled so the cell grows to fit, and the
// position is re-datumed so playback stays continuous across the change.
static void __func_in_RAM(x1cmtCalibrateSpeed)(uint64_t now)
{
    t_X1CMT *cmt = x1cmtCtrl;

    cmt->calDone = true;

    // Median of the measured delays (insertion sort - 64 entries, once per tape).
    for (uint32_t i = 1; i < cmt->calCount; i++)
    {
        uint16_t v = cmt->calDelay[i];
        int j = (int) i - 1;
        while (j >= 0 && cmt->calDelay[j] > v) { cmt->calDelay[j + 1] = cmt->calDelay[j]; j--; }
        cmt->calDelay[j + 1] = v;
    }
    uint32_t d = cmt->calDelay[cmt->calCount / 2];
    cmt->delayTyp = d;
    if (d == 0 || cmt->sampleRate == 0)
    {
        cmt->calSpeedPct = 100;
        return;
    }

    // cell must satisfy  d + postSampleLatency < cell < 2d.  Balancing the two margins analytically gave
    // ~1.37d and FAILED on hardware, while 1.6d loads - so the post-sample latency is much larger than the
    // ROM's instruction count implies. Keep the factor that works and report the measured latency, so the
    // arithmetic can replace the constant once there is a number to trust.
    uint32_t cell = (d * X1CMT_CELL_NUM) / X1CMT_CELL_DEN;
    cmt->cellUs = (cell > X1CMT_SHORT_CYCLE_US) ? cell : X1CMT_SHORT_CYCLE_US;

    if (cell <= X1CMT_SHORT_CYCLE_US)
    {
        cmt->calSpeedPct = 100;
        debugf("X1CMT: bit delay %luus (spread %lu-%lu), native %dus cell is fine - playing at 100%%\r\n",
               (unsigned long) d, (unsigned long) cmt->calDelayMin, (unsigned long) cmt->calDelayMax,
               X1CMT_SHORT_CYCLE_US);
        return;
    }

    uint64_t effRate = ((uint64_t) cmt->sampleRate * X1CMT_SHORT_CYCLE_US) / cell;
    if (effRate == 0)
        effRate = cmt->sampleRate;
    cmt->calSpeedPct = (uint32_t) ((effRate * 100u) / cmt->sampleRate);

    cmt->baseSample = cmt->curSample;      // re-datum BEFORE the rate changes, so the head does not jump
    cmt->baseUs = now;
    cmt->sampleQ32 = (uint32_t) ((effRate << 32) / 1000000ULL);

    debugf("X1CMT: sample->next-sync latency max %luus (cell must exceed delay+this)\r\n",
           (unsigned long) cmt->calPostMax);
    debugf("X1CMT: bit delay %luus (spread %lu-%lu) needs a %luus cell (native %d) - playing at %lu%% (%lu Hz)\r\n",
           (unsigned long) d, (unsigned long) cmt->calDelayMin, (unsigned long) cmt->calDelayMax,
           (unsigned long) cell, X1CMT_SHORT_CYCLE_US, (unsigned long) cmt->calSpeedPct,
           (unsigned long) effRate);
    if (cmt->calDelayMax + X1CMT_CAL_HEADROOM_US > cell)
        debugf("X1CMT: WARNING - delay jitter reaches %luus against a %luus cell; decoding may be marginal\r\n",
               (unsigned long) cmt->calDelayMax, (unsigned long) cell);
}

// Current virtual read-data level (0/1), advanced against the wall clock while the deck is playing. This is
// the hot path: it runs on every read of 8255 Port B, which the X1's tape loader polls in a tight loop.
static uint8_t __func_in_RAM(x1cmtReadLevel)(void)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (!cmt->playing)
        return cmt->level;  // Stopped - hold the last level so a loader simply sees no edges.

    uint64_t now = time_us_64();

    // Waiting on the tape's header - no motion yet.
    if (!cmt->hdrValid)
    {
        x1cmtHold(now);
        x1cmtPumpStream();
        return cmt->level;
    }

    // Elapsed microseconds -> samples, via the precomputed Q32 samples-per-microsecond constant. This runs on
    // EVERY Port B poll and the machine polls it in a tight loop, so the 64-bit divide this replaces was pure
    // overhead added to the loop the X1's tape decoder times its measurements with.
    // Poll accounting (two cheap compares) - see the field comments in X1CMT.h for why this is the number
    // that matters when a tape will not decode.
    uint32_t gap = (cmt->pbLastUs != 0) ? (uint32_t) (now - cmt->pbLastUs) : 0;
    if (gap != 0)
    {
        if (gap > cmt->pbMaxGapUs)
            cmt->pbMaxGapUs = gap;
        if (cmt->cellUs != 0)
        {
            if (gap > cmt->cellUs / 2) cmt->pbGapsOver++;
            if (gap > cmt->cellUs)     cmt->pbGapsCell++;   // stall exceeded a cell -> corrupted bit
        }
        // NB: an earlier version counted "gaps that are neither a poll nor the inter-bit delay" as stalls.
        // That was wrong - it fires once per BYTE, because the ROM does its checksum and byte-store work
        // between bytes, and both Flappy and Harvest load fine with ~38000 of them. Only pbGapsCell (a gap
        // exceeding a whole cell) actually indicates a corrupted bit.
        // The gap immediately after a post-delay sample IS the ROM's sample-to-next-sync latency, which sets
        // how much bigger than the delay the cell has to be. Measured rather than assumed.
        if (!cmt->calDone)
        {
            if (cmt->calAfterDelay)
            {
                if (gap > cmt->calPostMax) cmt->calPostMax = gap;
                cmt->calAfterDelay = false;
            }
            if (gap >= X1CMT_CAL_MIN_US && gap <= X1CMT_CAL_MAX_US)
                cmt->calAfterDelay = true;
        }
    }
    cmt->pbLastUs = now;
    cmt->pbReads++;

    uint32_t deltaUs = (uint32_t) (now - cmt->baseUs);
    uint32_t idx = cmt->baseSample + (uint32_t) (((uint64_t) deltaUs * cmt->sampleQ32) >> 32);

    if (cmt->totalSamples != 0 && idx >= cmt->totalSamples)
    {
        x1cmtEndOfTape();
        return cmt->level;
    }

    uint32_t byteOfs = cmt->dataOfs + (idx >> 3);
    if (byteOfs < cmt->ringStart || byteOfs >= cmt->ringStart + cmt->ringLen)
    {
        // The head has run past what is buffered. Freeze the tape rather than skip over unread samples - a
        // gap in the middle of a program would corrupt the load silently, whereas a stall is recoverable and
        // visible. Under normal conditions this never fires: the window is refilled far ahead of the head.
        if (cmt->inFlight == 0 && cmt->totalSamples != 0 && byteOfs >= x1cmtTapeBytes())
        {
            x1cmtEndOfTape();
            return cmt->level;
        }
        // Report the ring state, not just the sample: it distinguishes "Core 0 stalled" (window empty, nothing
        // in flight) from "the head outran a refill that is keeping up" (fetches outstanding).
        if ((cmt->underruns++ & 0xFF) == 0)
            debugf("X1CMT: stream underrun at sample %lu (count %lu, window %lu+%lu, inflight %d)\r\n",
                   (unsigned long) idx, (unsigned long) cmt->underruns, (unsigned long) cmt->ringStart,
                   (unsigned long) cmt->ringLen, cmt->inFlight);
        x1cmtHold(now);
        x1cmtPumpStream();
        return cmt->level;
    }

    cmt->curSample = idx;
    cmt->level = (uint8_t) ((cmt->ring[byteOfs % X1CMT_RING_SIZE] >> (7 - (idx & 7))) & 1);

    // Capture the bit the machine just decoded. A read that follows a long gap is the ROM's single post-delay
    // sample (7298H then IN A,(C)), so its level IS the bit. Two compares on the hot path, and it stops after
    // X1CMT_CAP_BITS - cheap enough not to perturb what it is measuring.
    // Speed calibration: a gap in this band is the ROM's fixed inter-bit delay (7298H), which is what the
    // usable cell length has to be derived from. Measured on the tape's leader, well before the sync pattern.
    if (!cmt->calDone && gap >= X1CMT_CAL_MIN_US && gap <= X1CMT_CAL_MAX_US)
    {
        if (cmt->calDelayMin == 0 || gap < cmt->calDelayMin) cmt->calDelayMin = gap;
        if (gap > cmt->calDelayMax)                          cmt->calDelayMax = gap;
        cmt->calDelay[cmt->calCount] = (uint16_t) gap;
        if (++cmt->calCount >= X1CMT_CAL_SAMPLES)
            x1cmtCalibrateSpeed(now);
    }

    if (cmt->capBits != NULL && !cmt->capDone && gap >= X1CMT_CAP_GAP_US && idx >= cmt->capTrigger)
    {
        cmt->capBits[cmt->capLen++] = (char) ('0' + cmt->level);
        if (cmt->capLen >= X1CMT_CAP_BITS)
            cmt->capDone = true;
    }

    // Retire chunks the head has passed, then top the window back up. The refill only needs servicing a few
    // hundred times a second, but this handler runs on every Port B poll - tens of thousands of times a second
    // while a tape is loading, and the X1 measures the tape with the very loop that issues those polls - so
    // ANY work here lands as jitter in its bit timing. Even a once-per-chunk refill punched 400-735us stalls
    // through a load. The refill runs from X1CMT_PollCB instead, which at ~250ms and up to
    // X1CMT_MAX_INFLIGHT x 512B per call outruns the tape (~1KB/s) many times over behind a 64KB ring.
    while (cmt->ringLen >= X1CMT_CHUNK && byteOfs >= cmt->ringStart + X1CMT_CHUNK)
    {
        cmt->ringStart += X1CMT_CHUNK;
        cmt->ringLen -= X1CMT_CHUNK;
    }
    return cmt->level;
}

// ---------------------------------------------------------------------------------------------------
// Record - sample the write-data line back into a .tap image.
// ---------------------------------------------------------------------------------------------------

// Fill the capture buffer from the last recorded sample up to `upto`, at the level held since the previous
// transition. Done a byte at a time where possible so a long steady stretch (silence between blocks) costs a
// memset rather than one bit-set per sample.
static void __func_in_RAM(x1cmtRecFill)(uint32_t upto)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (upto > cmt->recMaxSamples)
    {
        upto = cmt->recMaxSamples;
        if (!cmt->recFull)
        {
            cmt->recFull = true;
            debugf("X1CMT: capture buffer full at %lu samples - recording truncated\r\n", (unsigned long) upto);
        }
    }
    if (upto <= cmt->recSamples)
        return;

    uint8_t *data = cmt->recBuf + X1CMT_TAP_HDR_LEN;
    uint32_t from = cmt->recSamples;

    if (cmt->recLevel)
    {
        // Leading partial byte.
        while (from < upto && (from & 7) != 0)
        {
            data[from >> 3] |= (uint8_t) (0x80 >> (from & 7));
            from++;
        }
        // Whole bytes.
        if (upto - from >= 8)
        {
            uint32_t bytes = (upto - from) >> 3;
            memset(&data[from >> 3], 0xFF, bytes);
            from += bytes << 3;
        }
        // Trailing partial byte.
        while (from < upto)
        {
            data[from >> 3] |= (uint8_t) (0x80 >> (from & 7));
            from++;
        }
    }
    // A low level needs no work: the buffer was zeroed when the capture started.

    cmt->recSamples = upto;
}

// Begin a capture. The buffer is sized from whatever heap is genuinely free at this moment - the FDC has
// already taken its share by then - and is allocated once, then reused by later recordings.
static void x1cmtRecStart(void)
{
    t_X1CMT *cmt = x1cmtCtrl;

    // Core 0 writes the previous recording straight out of recBuf, so it must not be cleared underneath it.
    // In practice the write is long finished (a second SAVE cannot be typed inside the ~0.5s it takes), but
    // give it a chance to complete and say so plainly if it has not.
    if (cmt->recWritePending)
    {
        x1cmtDrainResponses();
        if (cmt->recWritePending)
            debugf("X1CMT: previous recording is still being written - it may be truncated\r\n");
    }

    if (cmt->recBuf == NULL)
    {
        size_t freeHeap = x1cmtFreeHeap();
        size_t want = (freeHeap > X1CMT_REC_HEAP_RSVD) ? (freeHeap - X1CMT_REC_HEAP_RSVD) : 0;
        if (want > X1CMT_REC_BUF_MAX)
            want = X1CMT_REC_BUF_MAX;
        if (want < X1CMT_REC_BUF_MIN)
        {
            debugf("X1CMT: only %uKB heap free - cannot allocate a capture buffer, RECORD ignored\r\n",
                   (unsigned) (freeHeap / 1024u));
            return;
        }
        cmt->recBuf = (uint8_t *) calloc(1, want);
        if (cmt->recBuf == NULL)
            return;
        cmt->recBufMax = (uint32_t) want;
        cmt->recMaxSamples = (uint32_t) ((want - X1CMT_TAP_HDR_LEN) << 3);
        debugf("X1CMT: capture buffer %uKB (%lu s at %dHz)\r\n", (unsigned) (want / 1024u),
               (unsigned long) (cmt->recMaxSamples / X1CMT_REC_RATE), X1CMT_REC_RATE);
    }

    memset(cmt->recBuf, 0, cmt->recBufMax);
    cmt->recording = true;
    cmt->recArmed = false;
    cmt->recSamples = 0;
    cmt->recLevel = 0;
    cmt->recFull = false;
    cmt->playing = false;   // A capture cancels any playback - the head cannot do both.
    debugf("X1CMT: RECORD armed\r\n");
}

// Feed one write-data (Port C bit0) level into the capture. The X1 drives this line directly from its tape
// routine, so a transition is the only event that matters: everything between two transitions is the
// previous level, and the elapsed wall-clock time says how many samples that is.
static void __func_in_RAM(x1cmtRecWData)(uint8_t bitVal)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (!cmt->recording || cmt->recBuf == NULL)
        return;

    uint64_t now = time_us_64();

    if (!cmt->recArmed)
    {
        cmt->recArmed = true;
        cmt->recBaseUs = now;
        cmt->recLevel = bitVal;
        return;
    }
    if (bitVal == cmt->recLevel)
        return;  // No transition - nothing to close off yet.

    uint32_t upto = (uint32_t) (((now - cmt->recBaseUs) * (uint64_t) X1CMT_REC_RATE) / 1000000ULL);
    x1cmtRecFill(upto);
    cmt->recLevel = bitVal;
}

// Close a capture: flush the run in progress, build the .tap container around it and hand it to Core 0 to be
// written. The recording is then inserted into the tape queue at the current position so an immediate
// read-back plays exactly what was just written (the SD write is queued ahead of any later chunk fetch, so it
// has completed by the time playback asks for the file).
// Report the cell timing of a capture. The X1 writes a bit as ONE cycle - 125us halves for a 0, 250us for a
// 1 - so the two modal half-periods in a recording say directly how close the machine's tape write loop ran
// to nominal. That loop is executed by the EMULATED Z80, whose tight loops carry per-instruction firmware
// overhead, so a capture comes out uniformly STRETCHED (the same effect the playback calibration measures
// from the other side). The factor printed here is what a normalisation pass would have to divide out before
// a recording is portable to a real X1 or an emulator; read back through our own calibrating engine it does
// not matter, because both sides are stretched by the same amount.
#define X1CMT_REC_HIST  64                  // Run lengths, in samples, worth counting (longer = leader/gap).
static void x1cmtRecCellReport(void)
{
    t_X1CMT *cmt = x1cmtCtrl;
    const uint8_t *b = cmt->recBuf + X1CMT_TAP_HDR_LEN;
    uint32_t hist[X1CMT_REC_HIST] = {0};
    uint32_t run = 0;
    int last = -1;

    for (uint32_t i = 0; i < cmt->recSamples; i++)
    {
        int v = (b[i >> 3] >> (7 - (i & 7))) & 1;
        if (v == last)
        {
            run++;
            continue;
        }
        if (last >= 0 && run < X1CMT_REC_HIST)
            hist[run]++;
        last = v;
        run = 1;
    }

    // The two modal half-periods are the 0-cell and 1-cell halves; anything between them is jitter.
    int m1 = 0, m2 = 0;
    for (int i = 1; i < X1CMT_REC_HIST; i++)
        if (hist[i] > hist[m1])
            m1 = i;
    for (int i = 1; i < X1CMT_REC_HIST; i++)
        if (hist[i] > hist[m2] && (i * 4 < m1 * 3 || i * 3 > m1 * 4))
            m2 = i;
    if (m1 == 0)
        return;

    int shortLen = (m2 != 0 && m2 < m1) ? m2 : m1;
    int longLen  = (m2 != 0 && m2 > m1) ? m2 : m1;
    uint32_t shortUs = (uint32_t) shortLen * 1000000u / X1CMT_REC_RATE;
    uint32_t longUs  = (uint32_t) longLen  * 1000000u / X1CMT_REC_RATE;

    debugf("X1CMT: cell timing - halves %luus (n=%lu) and %luus (n=%lu) vs nominal 125/250us\r\n",
           (unsigned long) shortUs, (unsigned long) hist[shortLen],
           (unsigned long) longUs, (unsigned long) hist[longLen]);
    if (longLen != shortLen)
        debugf("X1CMT: the machine wrote at %lu%% of nominal speed - fine to read back here, stretched for "
               "other players\r\n", (unsigned long) (longUs * 100u / 250u));
}

// Read the saved program's name out of a finished capture. A SAVE writes its header record first -
// attribute byte, then a 16-byte space-padded name - so the capture names itself, which beats a sequence
// counter that restarts at zero on every reboot and silently overwrites the last session's recordings.
//
// Decoding works off the CYCLE SHAPE, not the ROM's sampling trick: a 0 cell's high half is half the length
// of a 1 cell's whatever the overall tape speed, so a threshold placed between the two modal high runs
// survives the time stretch our captures carry. Framing follows the ROM - 8 bits per byte MSB first, then
// one whole cycle that is synced on and discarded.
static bool x1cmtRecProgramName(char *out, size_t outLen)
{
    t_X1CMT *cmt = x1cmtCtrl;
    const uint8_t *b = cmt->recBuf + X1CMT_TAP_HDR_LEN;
    uint32_t hist[X1CMT_REC_HIST] = {0};
    uint32_t run = 0;
    int last = -1;

    // Modal high-run lengths: the 0 cell's and the 1 cell's.
    for (uint32_t i = 0; i < cmt->recSamples; i++)
    {
        int v = (b[i >> 3] >> (7 - (i & 7))) & 1;
        if (v == last)
        {
            run++;
            continue;
        }
        if (last == 1 && run < X1CMT_REC_HIST)
            hist[run]++;
        last = v;
        run = 1;
    }
    if (last == 1 && run < X1CMT_REC_HIST)
        hist[run]++;

    int m1 = 0, m2 = 0;
    for (int i = 1; i < X1CMT_REC_HIST; i++)
        if (hist[i] > hist[m1])
            m1 = i;
    for (int i = 1; i < X1CMT_REC_HIST; i++)
        if (hist[i] > hist[m2] && (i * 4 < m1 * 3 || i * 3 > m1 * 4))
            m2 = i;
    if (m1 == 0 || m2 == 0)
        return false;                       // Only one cell size present - a leader, not a recording.
    uint32_t thr = ((uint32_t) m1 + (uint32_t) m2 + 1) / 2;

    // Walk the cycles: sync pattern (a long run of 0 bits, then of 1 bits), then the header record's bytes.
    enum { FIND_ZEROS, FIND_ONES, READ_DATA } state = FIND_ZEROS;
    uint32_t zeros = 0, ones = 0;
    uint8_t  rec[17];
    int      nbytes = 0, nbits = 0;
    uint8_t  acc = 0;
    bool     skipCycle = false;

    run = 0;
    last = -1;
    for (uint32_t i = 0; i <= cmt->recSamples && nbytes < (int) sizeof(rec); i++)
    {
        int v = (i < cmt->recSamples) ? ((b[i >> 3] >> (7 - (i & 7))) & 1) : -2;
        if (v == last)
        {
            run++;
            continue;
        }
        if (last == 1)
        {
            int bit = (run >= thr) ? 1 : 0;
            switch (state)
            {
            case FIND_ZEROS:
                if (bit == 0)
                    zeros++;
                else if (zeros >= X1CMT_SYNC_MIN_ZEROS)
                {
                    ones = 1;
                    state = FIND_ONES;
                }
                else
                    zeros = 0;
                break;

            case FIND_ONES:
                if (bit == 1)
                    ones++;
                else if (ones >= X1CMT_SYNC_MIN_ONES)
                {
                    // This 0 is the first bit of the first byte - the attribute, which is never 80H or over.
                    acc = 0;
                    nbits = 1;
                    state = READ_DATA;
                    skipCycle = false;
                }
                else
                {
                    zeros = 1;
                    state = FIND_ZEROS;
                }
                break;

            case READ_DATA:
                if (skipCycle)
                    skipCycle = false;      // The 9th cycle of a byte: synced on, never sampled.
                else
                {
                    acc = (uint8_t) ((acc << 1) | bit);
                    if (++nbits == 8)
                    {
                        rec[nbytes++] = acc;
                        acc = 0;
                        nbits = 0;
                        skipCycle = true;
                    }
                }
                break;
            }
        }
        last = v;
        run = 1;
    }

    if (nbytes < (int) sizeof(rec) || rec[0] == 0 || rec[0] > 0x05)
        return false;                       // No header record, or not one of the known file attributes.

    // 16-byte space-padded name -> a filename that is safe on a FAT card.
    size_t len = 0;
    for (int i = 1; i <= 16 && len + 1 < outLen; i++)
    {
        uint8_t ch = rec[i];
        if (ch == 0x20 || ch == 0x00)
            continue;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
              ch == '_' || ch == '-'))
            ch = '_';
        out[len++] = (char) ch;
    }
    out[len] = '\0';
    return len > 0;
}

static void x1cmtRecFinalise(void)
{
    t_X1CMT *cmt = x1cmtCtrl;

    cmt->recording = false;
    if (cmt->recBuf == NULL || !cmt->recArmed)
        return;

    x1cmtRecFill((uint32_t) (((time_us_64() - cmt->recBaseUs) * (uint64_t) X1CMT_REC_RATE) / 1000000ULL));
    if (cmt->recSamples == 0)
    {
        debugf("X1CMT: nothing captured, recording discarded\r\n");
        return;
    }

    // .tap header. The name field is informational only; the notch reads writable and the format is the
    // constant-rate sampling one, which is the only format the X1 tools understand.
    uint8_t *h = cmt->recBuf;
    memset(h, 0, X1CMT_TAP_HDR_LEN);
    memcpy(h, "TAPE", 4);
    memcpy(&h[4], "picoZ80 record", 15);   // 17-byte asciiz name field; the rest is already zeroed.
    h[X1CMT_TAP_OFS_NOTCH] = 0x00;
    h[X1CMT_TAP_OFS_FORMAT] = 0x01;
    x1cmtPutLe32(&h[X1CMT_TAP_OFS_RATE], X1CMT_REC_RATE);
    x1cmtPutLe32(&h[X1CMT_TAP_OFS_BITS], cmt->recSamples);
    x1cmtPutLe32(&h[X1CMT_TAP_OFS_POS], 0);

    uint32_t len = X1CMT_TAP_HDR_LEN + ((cmt->recSamples + 7u) >> 3);

    x1cmtRecCellReport();

    // Name the recording after the program it holds. The sequence counter is only a fallback for a capture
    // whose header record could not be decoded - it lives in RAM, so it restarts at zero every boot and would
    // otherwise overwrite the previous session's first recording, which is what happened here.
    char path[MAX_IC_FILENAME_LEN];
    char prog[20];
    bool named = x1cmtRecProgramName(prog, sizeof(prog));
    if (named)
        snprintf(path, sizeof(path), "CMT/%s.tap", prog);
    else
        snprintf(path, sizeof(path), "CMT/x1record_%04lu.tap", (unsigned long) cmt->recSeq++);

    t_CoreMsg msg = {0};
    msg.type = MSG_WRITE_FILE;
    msg.context = (void *) cmt;
    strncpy(msg.fileOp.filename, path, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = cmt->recBuf;
    msg.fileOp.size = len;
    cmt->recWritePending = queue_try_add(cmt->requestQueue, &msg);
    debugf("X1CMT: recorded '%s' (%lu samples, %lu bytes, %dHz)%s\r\n", path,
           (unsigned long) cmt->recSamples, (unsigned long) len, X1CMT_REC_RATE,
           named ? " - named from the tape header, so a re-save of the same program replaces it"
                 : " - header record did not decode, fell back to a numbered name");

    // Make the recording the tape under the head so a verify / read-back reads it rather than whatever was
    // loaded before the SAVE, and so it shows up in the web GUI tape list.
    if (cmt->queueCount < X1CMT_MAX_QUEUE && cmt->queueIdx <= cmt->queueCount)
    {
        for (int i = cmt->queueCount; i > cmt->queueIdx; i--)
            strncpy(cmt->queue[i], cmt->queue[i - 1], X1CMT_QUEUE_NAME_LEN);
        strncpy(cmt->queue[cmt->queueIdx], path, X1CMT_QUEUE_NAME_LEN - 1);
        cmt->queue[cmt->queueIdx][X1CMT_QUEUE_NAME_LEN - 1] = '\0';
        cmt->queueCount++;
        x1cmtSelectTape(cmt->queueIdx);
        debugf("X1CMT: staged recording as queue[%d] (%d tapes)\r\n", cmt->queueIdx, cmt->queueCount);
    }
}

// ---------------------------------------------------------------------------------------------------
// Transport - driven by the sub-CPU's cassette control command (0xE9).
// ---------------------------------------------------------------------------------------------------

// Head position at `now`, honouring a wind in progress. Playback and winding share one time base: position =
// base +/- elapsed x rate, with the rate multiplied by X1CMT_FFREW_SPEED while winding.
static uint32_t __func_in_RAM(x1cmtPosAt)(uint64_t now)
{
    t_X1CMT *cmt = x1cmtCtrl;
    uint32_t dt = (uint32_t) (now - cmt->baseUs);
    uint64_t adv = ((uint64_t) dt * cmt->sampleQ32) >> 32;

    if (cmt->windDir == 0)
        return cmt->baseSample + (uint32_t) adv;

    adv *= X1CMT_FFREW_SPEED;
    if (cmt->windDir < 0)
        return (adv >= cmt->baseSample) ? 0 : (uint32_t) (cmt->baseSample - adv);

    uint32_t pos = cmt->baseSample + (uint32_t) adv;
    if (cmt->totalSamples != 0 && pos > cmt->totalSamples)
        pos = cmt->totalSamples;
    return pos;
}

// Begin winding. The tape keeps moving until the PROGRAM stops it - that is the whole point, and what makes
// a partial rewind (Flappy's 34% -> 28%) work instead of snapping to the start of the tape.
static void __func_in_RAM(x1cmtStartWind)(int dir, const char *what)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (cmt->recording)
        x1cmtRecFinalise();
    if (cmt->playing)
        x1cmtReportPlayback(what);

    uint64_t now = time_us_64();
    cmt->curSample = x1cmtPosAt(now);      // settle the position under the OLD motion first
    cmt->playing = false;
    cmt->windDir = dir;
    cmt->baseSample = cmt->curSample;
    cmt->baseUs = now;
    cmt->atEnd = false;
    cmt->deckStatus = (dir > 0) ? X1CMT_CTRL_FF : X1CMT_CTRL_REW;
    debugf("X1CMT: %s from sample %lu (%d x speed)\r\n", what, (unsigned long) cmt->curSample,
           X1CMT_FFREW_SPEED);
}

// Halt a wind and leave the head wherever it ended up, re-pointing the stream window at it.
static void __func_in_RAM(x1cmtStopWind)(void)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (cmt->windDir == 0)
        return;
    uint64_t now = time_us_64();
    cmt->curSample = x1cmtPosAt(now);
    cmt->windDir = 0;
    cmt->baseSample = cmt->curSample;
    cmt->baseUs = now;
    if (cmt->hdrValid)
        x1cmtRingSeek(cmt->dataOfs + (cmt->curSample >> 3));
    x1cmtRequestChunk();
    debugf("X1CMT: wind stopped at sample %lu (%lu%% of tape)\r\n", (unsigned long) cmt->curSample,
           (unsigned long) (cmt->totalSamples ? (100ULL * cmt->curSample) / cmt->totalSamples : 0));
}

// Stop the deck: end any capture, halt playback, leave the head where it is.
static void __func_in_RAM(x1cmtStopDeck)(void)
{
    if (x1cmtCtrl->windDir != 0)
    {
        x1cmtStopWind();
        x1cmtCtrl->deckStatus = X1CMT_CTRL_STOP;
        return;
    }
    if (x1cmtCtrl->recording)
        x1cmtRecFinalise();
    if (x1cmtCtrl->playing)
        x1cmtReportPlayback("STOP");
    x1cmtCtrl->playing = false;
    x1cmtCtrl->deckStatus = X1CMT_CTRL_STOP;
}

// Start (or resume) playback of the tape under the head.
static void __func_in_RAM(x1cmtPlayDeck)(void)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (cmt->queueCount == 0 || cmt->ejected)
    {
        // No cassette. The sub-CPU answers a PLAY with no tape by reverting to EJECT, so do the same - the
        // BIOS polls the deck status and reports "no tape" from it.
        cmt->deckStatus = X1CMT_CTRL_EJECT;
        return;
    }
    if (cmt->recording)
        x1cmtRecFinalise();
    if (cmt->windDir != 0)
        x1cmtStopWind();          // resume from wherever the wind left the head, not from the start

    // A PLAY after the tape ran out steps on to the next tape in the queue, which is how a queue of separate
    // .tap files stands in for one long cassette. At the last tape the head simply stays at the end.
    if (cmt->atEnd)
    {
        if (cmt->queueIdx + 1 < cmt->queueCount)
            x1cmtSelectTape(cmt->queueIdx + 1);
        else
        {
            cmt->deckStatus = X1CMT_CTRL_STOP;
            return;
        }
    }
    else if (!cmt->hdrValid)
    {
        x1cmtSelectTape(cmt->queueIdx);
    }

    cmt->playing = true;
    cmt->deckStatus = X1CMT_CTRL_PLAY;
    cmt->baseSample = cmt->curSample;
    cmt->baseUs = time_us_64();
    cmt->pbReads = 0;
    cmt->pbMaxGapUs = 0;
    cmt->pbGapsOver = 0;
    cmt->pbGapsCell = 0;
    cmt->pbAnom = 0;
    cmt->breakForced = false;
    cmt->pbLastUs = 0;
    cmt->playStartUs = cmt->baseUs;
    cmt->playStartSample = cmt->curSample;
    cmt->subTrace = X1CMT_DEBUG_SUBTRACE;   // sub-CPU conversation trace (0 = off, see X1CMT.h)

    // Arm the bit capture. Trigger a little before the tape's carrier begins so the window spans the leader,
    // the 40-zero/40-one sync pattern the IPL hunts for (7206H), and the first header bytes.
#if X1CMT_DEBUG_CAPTURE
    if (cmt->capBits == NULL)
        cmt->capBits = (char *) malloc(X1CMT_CAP_BITS + 1);
#endif
    cmt->capLen = 0;
    cmt->capDone = false;
    cmt->capDumped = false;
    cmt->capTrigger = (cmt->sampleRate != 0)
                    ? (uint32_t) ((uint64_t) cmt->sampleRate * X1CMT_CAP_TRIGGER_S) : 0;
    cmt->calDelayMin = 0;
    cmt->calDelayMax = 0;
    cmt->windDir = 0;
    cmt->calCount = 0;
    cmt->calPostMax = 0;
    cmt->calAfterDelay = false;
    cmt->calDone = false;
    cmt->calSpeedPct = 100;
    cmt->cellUs = X1CMT_SHORT_CYCLE_US;   // until calibration decides otherwise
    x1cmtPumpStream();
    debugf("X1CMT: PLAY queue[%d] '%s' from sample %lu\r\n", cmt->queueIdx, cmt->queue[cmt->queueIdx],
           (unsigned long) cmt->curSample);
}

// Step the virtual tape by one program. On a real deck FF/APSS wind across the blank gap between recordings;
// here one queue entry IS one program, so a wind is a queue step and completes instantly - which is why the
// deck then reports STOP, exactly as the sub-CPU does when a real wind reaches the next program.

// Apply a cassette control command from the sub-CPU command stream (command 0xE9, parameter byte).
static void __func_in_RAM(x1cmtControl)(uint8_t cmd)
{
    t_X1CMT *cmt = x1cmtCtrl;

    switch (cmd)
    {
    case X1CMT_CTRL_EJECT:
        // Software eject. The drawer is modelled as staying shut; ejecting simply removes the cassette, so
        // the SET sensor reads empty and the queue is cleared. The user re-populates it from the web GUI.
        if (cmt->recording)
            x1cmtRecFinalise();
        cmt->playing = false;
        cmt->ejected = true;
        cmt->hdrValid = false;
        cmt->atEnd = false;
        cmt->queueCount = 0;
        cmt->queueIdx = 0;
        cmt->deckStatus = X1CMT_CTRL_EJECT;
        debugf("X1CMT: EJECT - tape queue cleared\r\n");
        break;

    case X1CMT_CTRL_STOP:
        x1cmtStopDeck();
        break;

    case X1CMT_CTRL_PLAY:
        if (cmt->playing)
            break;              // Already running - a repeat must not re-seat the playback time base.
        x1cmtPlayDeck();
        break;

    // An X1 .tap is one WHOLE cassette holding several programs, so FF/REW move WITHIN it rather than between
    // queue entries - the queue is for swapping cassettes. APSS is meant to auto-stop at the next
    // inter-program gap; winding is the safe approximation until a title is seen to need the real thing.
    case X1CMT_CTRL_FF:
    case X1CMT_CTRL_APSSFWD:
        x1cmtStartWind(+1, "FF");
        break;

    case X1CMT_CTRL_REW:
    case X1CMT_CTRL_APSSREV:
        x1cmtStartWind(-1, "REW");
        break;

    case X1CMT_CTRL_REC:
        // An empty queue is a blank cassette and can be recorded onto; an EJECTED deck has no cassette at
        // all, and the sub-CPU answers any transport command with EJECT while the drawer is empty.
        if (cmt->ejected)
        {
            cmt->deckStatus = X1CMT_CTRL_EJECT;
            break;
        }
        // A SAVE writes TWO blocks - the header (filename, load address) and then the program - and BASIC
        // re-issues REC before the second one without ever stopping the deck. Restarting the capture there
        // wiped the header block and left a .tap holding only the program, so a repeated REC is held to be
        // what it is on a real deck: the button is already down, nothing happens. CSP does the same by only
        // acting when the requested transport state CHANGES.
        if (cmt->recording)
        {
            cmt->deckStatus = X1CMT_CTRL_REC;
            break;
        }
        x1cmtRecStart();
        cmt->deckStatus = cmt->recording ? X1CMT_CTRL_REC : X1CMT_CTRL_STOP;
        break;

    default:
        debugf("X1CMT: unknown cassette control command %02X\r\n", cmd);
        break;
    }
}

// Build the sensor byte returned by sub-CPU command 0xEB. Modelled on CSP's psub.cpp rather than on the
// Sharp I/O map, because the map's description of bit0 does not match what real software needs - see the
// X1CMT_SENSE_NOTEND note in X1CMT.h. CSP: (play ? 2 : rec ? 6 : 0) | ((play||rec) && !eot ? 1 : 0).
//
// Bit2 is the record-tab sensor and it reads INVERTED from its "WP" name: set = recordable (see the
// X1CMT_SENSE_RECOK note). It also describes the CASSETTE, not the transport, so it must be answered before
// any recording starts - BASIC reads the sensor to decide whether a SAVE is allowed at all, and only then
// issues REC. Gating it on cmt->recording therefore always reported "Write protected" and the SAVE never
// began. Our recordings are always written to a NEW file, so a virtual cassette is never protected.
static uint8_t __func_in_RAM(x1cmtSensorByte)(void)
{
    t_X1CMT *cmt = x1cmtCtrl;
    bool present = (cmt->queueCount > 0 && !cmt->ejected);
    uint8_t v = 0;

    if (present)
        v |= X1CMT_SENSE_SET | X1CMT_SENSE_RECOK;   // bit1: cassette loaded. bit2: and it can be recorded on.
    if (present && !cmt->atEnd)
        v |= X1CMT_SENSE_NOTEND;              // bit0: set while the tape still has tape left to play.
    return v;
}

// ---------------------------------------------------------------------------------------------------
// I/O handlers.
// ---------------------------------------------------------------------------------------------------

// MSM80C49 sub-CPU port, 0x1900-0x19FF (one register, mirrored across the range).
//
// Writes: the command/parameter stream is tracked so a cassette control command can be acted on, and so a
// parameter byte is never mistaken for a command. The byte always reaches the real sub-CPU - suppressing it
// would stall the 8255 IBF/OBF handshake the BIOS waits on - but in Virtual mode the PARAMETER of a cassette
// control command is rewritten to STOP, so the real deck stays idle whatever the virtual deck is asked to do.
//
// Reads: always read the real port (that is what advances the handshake), then substitute the deck status
// (0xEA) or sensor (0xEB) reply, which the real sub-CPU would answer from its own empty deck.
uint8_t __func_in_RAM(X1CMT_IO_Sub)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (read)
    {
        uint8_t real = Z80CPU_readPhysicalIO(cpu, addr);
        if (cmt != NULL && cmt->mode == X1CMT_MODE_VIRTUAL && cmt->subRespRemain > 0)
        {
            cmt->subRespRemain--;
            if (cmt->subTrace > 0)
            {
                cmt->subTrace--;
                debugf("X1CMT/sub: reply %02X to cmd %02X (real sub-CPU would have said %02X)\r\n",
                       cmt->subResp, cmt->subCmd, real);
            }
            return cmt->subResp;
        }
        return real;
    }

    if (cmt != NULL)
    {
        uint8_t out = data;

        if (cmt->subParamRemain > 0)
        {
            if (cmt->subParamIdx < (int) sizeof(cmt->subParam))
                cmt->subParam[cmt->subParamIdx++] = data;
            if (--cmt->subParamRemain == 0 && cmt->subCmd == X1CMT_SUBCMD_CTRL)
            {
                if (cmt->mode == X1CMT_MODE_VIRTUAL)
                {
                    if (cmt->subTrace > 0)
                    {
                        cmt->subTrace--;
                        debugf("X1CMT/sub: cassette control %02X\r\n", cmt->subParam[0]);
                    }
                    x1cmtControl(cmt->subParam[0]);
                    out = X1CMT_CTRL_STOP;  // Hold the real deck stopped whatever the virtual deck is doing.
                }
            }
        }
        else
        {
            cmt->subCmd = data;
            cmt->subParamIdx = 0;
            cmt->subParamRemain = x1cmtSubParamLen(data);
            if (cmt->subTrace > 0 && cmt->mode == X1CMT_MODE_VIRTUAL)
            {
                cmt->subTrace--;
                debugf("X1CMT/sub: cmd %02X (%d params)\r\n", data, cmt->subParamRemain);
            }

            // A command that returns data resets the substitution window: ours are armed here, and every
            // other read-back command explicitly clears it so its reply is never overwritten.
            if (data == X1CMT_SUBCMD_STATUS)
            {
                cmt->subResp = cmt->deckStatus;
                cmt->subRespRemain = 1;
            }
            else if (data == X1CMT_SUBCMD_SENSOR)
            {
                cmt->subResp = x1cmtSensorByte();
                cmt->subRespRemain = 1;
            }
            else
            {
                cmt->subRespRemain = 0;
            }
        }
        data = out;
    }

    Z80CPU_writePhysicalIO(cpu, addr, data);
    return data;
}

// Main 8255 PPI, 0x1A00-0x1AFF (the four registers repeat every 4 ports).
//   Port B (reg 1, read)  : bit1 READ DATA  - overlaid from the virtual tape, every other bit untouched.
//   Port C (reg 2, write) : bit0 WRITE DATA - sampled into the capture.
//   Control (reg 3, write): the bit-set/reset form is the usual way PC0 is driven, so resolve it against the
//                           Port C shadow; a mode word (bit7 = 1) clears the Port C outputs, as the chip does.
// Everything else passes straight through to the real 8255.
uint8_t __func_in_RAM(X1CMT_IO_Pio)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_X1CMT *cmt = x1cmtCtrl;
    uint16_t reg = addr & 0x03;

    if (read)
    {
        uint8_t real = Z80CPU_readPhysicalIO(cpu, addr);
        if (reg == 1 && cmt != NULL && cmt->mode == X1CMT_MODE_VIRTUAL)
        {
            cmt->pbRaw = real;

            // -BREAK (PB0) GATES THE WHOLE TAPE READ. The turbo IPL's bit-cell sync (7235H) is
            //     IN A,(C) / CPL / RRCA / RET C / RRCA / JR NC
            // where that first RRCA/RET C tests PB0 and ABANDONS the byte the instant it reads low. PB0 is
            // driven by the sub-CPU - the same sub-CPU we deliberately hold at STOP so a virtual tape can
            // never spin the real deck. If stopping it also makes it report BREAK, every tape read aborts
            // before a single bit is sampled, which looks exactly like "searching but never finds anything".
            // A virtual tape has no physical break key, so hold it inactive while we own the deck.
            if (!(real & X1CMT_PB0_BREAK) && !cmt->breakForced)
            {
                cmt->breakForced = true;
                debugf("X1CMT: real Port B reports -BREAK asserted (raw %02X) - holding it inactive\r\n", real);
            }
            real |= X1CMT_PB0_BREAK;

            real &= (uint8_t) ~X1CMT_PB1_RDATA;
            real |= x1cmtReadLevel() ? X1CMT_PB1_RDATA : 0;
        }
        return real;
    }

    if (cmt != NULL && cmt->mode == X1CMT_MODE_VIRTUAL)
    {
        if (reg == 2)
        {
            cmt->portC = data;
            x1cmtRecWData((uint8_t) (data & X1CMT_PC0_WDATA));
        }
        else if (reg == 3)
        {
            if ((data & 0x80) == 0)
            {
                // Bit set/reset: 0 x x x b b b s - bbb selects the Port C bit, s is the new level.
                uint8_t bitNum = (data >> 1) & 0x07;
                if (data & 0x01)
                    cmt->portC |= (uint8_t) (1 << bitNum);
                else
                    cmt->portC &= (uint8_t) ~(1 << bitNum);
                if (bitNum == 0)
                    x1cmtRecWData((uint8_t) (data & 0x01));
            }
            else
            {
                cmt->portC = 0;  // A mode word clears every Port C output.
            }
        }
    }

    Z80CPU_writePhysicalIO(cpu, addr, data);
    return data;
}

// ---------------------------------------------------------------------------------------------------
// Interface: Sharp X1 virtual Cassette (CMT) unit.
// ---------------------------------------------------------------------------------------------------

// Install (or remove) the cassette I/O hooks. Removing sets the entries back to NULL so Z80CPU_read/writeIO
// falls through to the physical bus - i.e. the real sub-CPU and 8255 own the cassette entirely.
static void x1cmtInstallIOHooks(t_Z80CPU *cpu, bool install)
{
    for (int addr = X1CMT_SUB_BASE; addr <= X1CMT_SUB_TOP; addr++)
        cpu->_z80PSRAM->ioPtr[addr] = install ? (t_MemoryFunc) X1CMT_IO_Sub : NULL;

    // Only Port B (read overlay), Port C and the control port (write snoop) are hooked; Port A is printer
    // data and is left entirely to the hardware.
    for (int addr = X1CMT_PIO_BASE; addr <= X1CMT_PIO_TOP; addr++)
    {
        if ((addr & 0x03) != 0)
            cpu->_z80PSRAM->ioPtr[addr] = install ? (t_MemoryFunc) X1CMT_IO_Pio : NULL;
    }
}

// Capture the ordered tape queue from the interface's ifParam[] file list. The config parser has already
// dropped disabled/empty entries and compacted the array, so ifParam[i] is the i'th enabled file and its
// index is its position on the virtual tape.
static void x1cmtCaptureQueue(t_drvIFConfig *config)
{
    x1cmtCtrl->queueCount = 0;
    for (int i = 0; i < config->ifParamCount && x1cmtCtrl->queueCount < X1CMT_MAX_QUEUE; i++)
    {
        if (config->ifParam[i].file != NULL && strlen(config->ifParam[i].file) > 0)
        {
            strncpy(x1cmtCtrl->queue[x1cmtCtrl->queueCount], config->ifParam[i].file, X1CMT_QUEUE_NAME_LEN - 1);
            x1cmtCtrl->queue[x1cmtCtrl->queueCount][X1CMT_QUEUE_NAME_LEN - 1] = '\0';
            x1cmtCtrl->queueCount++;
        }
    }
}

// Method to initialise the X1 virtual CMT interface.
uint8_t X1CMT_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // The CMT is a virtual device even when it passes through to the real deck, so - like the QD and FDC
    // interfaces - do not reject a physically-configured interface; it simply starts in REAL deck mode.

    if (x1cmtCtrl == NULL)
    {
        x1cmtCtrl = (t_X1CMT *) calloc(1, sizeof(t_X1CMT));
        if (x1cmtCtrl == NULL)
        {
            debugf("Failed to allocate memory for the X1 CMT control structure\r\n");
            return (0);
        }
    }
    else
    {
        return (0);  // Only one cassette deck is supported.
    }

    x1cmtCtrl->ring = (uint8_t *) malloc(X1CMT_RING_SIZE);
    if (x1cmtCtrl->ring == NULL)
    {
        debugf("Failed to allocate the X1 CMT stream buffer\r\n");
        free(x1cmtCtrl);
        x1cmtCtrl = NULL;
        return (0);
    }

    x1cmtCtrl->mode = config->isPhysical ? X1CMT_MODE_REAL : X1CMT_MODE_VIRTUAL;
    x1cmtCtrl->deckStatus = X1CMT_CTRL_STOP;
    x1cmtCtrl->sampleRate = X1CMT_RATE_DEFAULT;
    x1cmtCtrl->sampleQ32 = (uint32_t) (((uint64_t) X1CMT_RATE_DEFAULT << 32) / 1000000ULL);
    x1cmtCtrl->dataOfs = X1CMT_TAP_HDR_LEN;
    x1cmtCtrl->requestQueue = &cpu->requestQueue;
    x1cmtCtrl->responseQueue = &cpu->responseQueue;

    x1cmtCaptureQueue(config);

    // A physically-configured interface starts in REAL deck mode, so the ports are left to the real sub-CPU
    // and 8255 until the web GUI toggles it. `hooked` records that the card is installed and owns those
    // ports whenever it is virtual.
    x1cmtInstallIOHooks(cpu, x1cmtCtrl->mode == X1CMT_MODE_VIRTUAL);
    x1cmtCtrl->hooked = true;

    // Report CMT presence to the host (ESP32 INF) so the web GUI shows the cassette menu. Reported in both
    // deck modes so the Virtual/Real toggle is reachable either way.
    cpu->cmtActive = true;

    debugf("X1CMT: initialised, %d tape(s) queued, mode=%s, hooked sub-CPU %04X-%04X + 8255 %04X-%04X\r\n",
           x1cmtCtrl->queueCount, x1cmtCtrl->mode == X1CMT_MODE_VIRTUAL ? "VIRTUAL" : "REAL",
           X1CMT_SUB_BASE, X1CMT_SUB_TOP, X1CMT_PIO_BASE, X1CMT_PIO_TOP);
    return (1);
}

// Reset handler - stop the deck and clear the sub-CPU framing. The tape position and the queue are PRESERVED:
// a machine reset stops the capstan, it does not move the tape or empty the drawer.
uint8_t X1CMT_Reset(t_Z80CPU *cpu)
{
    if (x1cmtCtrl != NULL)
    {
        if (x1cmtCtrl->recording)
            x1cmtRecFinalise();
        x1cmtCtrl->playing = false;
        x1cmtCtrl->deckStatus = X1CMT_CTRL_STOP;
        x1cmtCtrl->level = 0;
        x1cmtCtrl->subCmd = 0;
        x1cmtCtrl->subParamRemain = 0;
        x1cmtCtrl->subParamIdx = 0;
        x1cmtCtrl->subRespRemain = 0;
        x1cmtCtrl->portC = 0;

        // The BIOS re-initialises the 8255 and the sub-CPU on reset, so re-assert the hooks in case another
        // interface has since claimed a port in our window (cold path - nothing here touches the hot path).
        if (x1cmtCtrl->hooked)
            x1cmtInstallIOHooks(cpu, x1cmtCtrl->mode == X1CMT_MODE_VIRTUAL);
    }
    return (1);
}

// Poll handler - drains inter-core completions. The streaming refill does NOT rely on this (it is pumped from
// the Port B read handler, which runs orders of magnitude more often); this catches completions that arrive
// while the machine is not touching the cassette at all, e.g. after a stop.
uint8_t __func_in_RAM(X1CMT_PollCB)(t_Z80CPU *cpu)
{
    if (x1cmtCtrl == NULL || x1cmtCtrl->responseQueue == NULL)
        return (0);
    // A wind runs until the program stops it - but it must still halt at either end of the tape.
    if (x1cmtCtrl->windDir != 0)
    {
        uint32_t pos = x1cmtPosAt(time_us_64());
        if (pos == 0 || (x1cmtCtrl->totalSamples != 0 && pos >= x1cmtCtrl->totalSamples))
        {
            x1cmtStopWind();
            x1cmtCtrl->deckStatus = X1CMT_CTRL_STOP;
        }
    }

    x1cmtDrainResponses();
    // Refill from HERE, never from the read path - and only once the window has drained below half, so the
    // common poll costs nothing.
    if (x1cmtCtrl->ringLen < (X1CMT_RING_SIZE / 2))
        x1cmtRequestChunk();

    // Dump the captured bit sequence - the exact bits the X1's decoder read off our waveform. Done here, on
    // the poll path, so the printing cannot disturb the tape it is reporting on.
    // ...but only once the deck has stopped: this is ~22 lines of debugf, which would otherwise stall the
    // Z80 mid-load and corrupt the very bits it is reporting on.
    if (x1cmtCtrl->capDone && !x1cmtCtrl->capDumped && !x1cmtCtrl->playing && x1cmtCtrl->capBits != NULL)
    {
        x1cmtCtrl->capDumped = true;
        x1cmtCtrl->capBits[x1cmtCtrl->capLen] = '\0';
        debugf("X1CMT: --- %lu decoded bits (what the X1 actually read) ---\r\n",
               (unsigned long) x1cmtCtrl->capLen);
        for (uint32_t i = 0; i < x1cmtCtrl->capLen; i += 100)
        {
            char line[104];
            uint32_t m = (x1cmtCtrl->capLen - i > 100) ? 100 : (x1cmtCtrl->capLen - i);
            memcpy(line, &x1cmtCtrl->capBits[i], m);
            line[m] = '\0';
            debugf("%04lu %s\r\n", (unsigned long) i, line);
        }
        debugf("X1CMT: --- end capture ---\r\n");
    }
    return (0);
}

// Serialise the live tape queue for the INF status payload sent up to the ESP32 web GUI (see X1CMT.h).
void X1CMT_getQueueString(char *buf, size_t len)
{
    if (buf == NULL || len == 0)
        return;
    buf[0] = '\0';
    if (x1cmtCtrl == NULL)
        return;

    int n = snprintf(buf, len, "%d|%d|%d", x1cmtCtrl->queueIdx, x1cmtCtrl->queueCount, (int) x1cmtCtrl->mode);
    for (int i = 0; i < x1cmtCtrl->queueCount && n > 0 && (size_t) n < len; i++)
        n += snprintf(buf + n, len - (size_t) n, "|%s", x1cmtCtrl->queue[i]);
}

// Switch the deck between VIRTUAL (overlay + virtual transport) and REAL (pure passthrough) at runtime - the
// web GUI actions-menu toggle. The queue and head position survive, so switching back resumes where the
// virtual tape was left.
static void x1cmtSetMode(t_Z80CPU *cpu, enum t_X1CMTMode newMode)
{
    if (x1cmtCtrl == NULL || x1cmtCtrl->mode == newMode)
        return;

    if (x1cmtCtrl->recording)
        x1cmtRecFinalise();
    x1cmtCtrl->playing = false;
    x1cmtCtrl->deckStatus = X1CMT_CTRL_STOP;
    x1cmtCtrl->subParamRemain = 0;
    x1cmtCtrl->subRespRemain = 0;
    x1cmtCtrl->mode = newMode;

    // In REAL mode the hooks come out altogether so the cassette costs the machine nothing at all.
    x1cmtInstallIOHooks(cpu, newMode == X1CMT_MODE_VIRTUAL);
    debugf("X1CMT: deck mode -> %s\r\n", newMode == X1CMT_MODE_REAL ? "REAL" : "VIRTUAL");
}

// Mutate the tape queue / deck mode. Runs with the Z80 held (posted as CMT_QUEUE_CHANGE from Core 0) so it
// cannot race the I/O handlers. param: "A:<file>" append a tape, "D:<idx>" delete a tape, "S:<idx>" seek
// (make idx the tape under the head), "M:<0|1>" set the deck mode (0 = virtual, 1 = real).
static void x1cmtQueueChange(t_Z80CPU *cpu, const char *param)
{
    t_X1CMT *cmt = x1cmtCtrl;

    if (cmt == NULL || param == NULL || param[0] == '\0' || param[1] != ':')
        return;
    char op = param[0];
    const char *arg = param + 2;

    if (op == 'A')
    {
        if (arg[0] == '\0' || cmt->queueCount >= X1CMT_MAX_QUEUE)
            return;
        strncpy(cmt->queue[cmt->queueCount], arg, X1CMT_QUEUE_NAME_LEN - 1);
        cmt->queue[cmt->queueCount][X1CMT_QUEUE_NAME_LEN - 1] = '\0';
        cmt->queueCount++;
        cmt->ejected = false;   // Loading a tape closes the drawer again.
        debugf("X1CMT: queue add '%s' (%d tapes)\r\n", arg, cmt->queueCount);
    }
    else if (op == 'D')
    {
        int idx = atoi(arg);
        if (idx < 0 || idx >= cmt->queueCount)
            return;
        for (int i = idx; i < cmt->queueCount - 1; i++)
            strncpy(cmt->queue[i], cmt->queue[i + 1], X1CMT_QUEUE_NAME_LEN);
        cmt->queueCount--;
        cmt->queue[cmt->queueCount][0] = '\0';
        if (cmt->queueIdx > idx || cmt->queueIdx >= cmt->queueCount)
            cmt->queueIdx = (cmt->queueCount > 0) ? (cmt->queueIdx > 0 ? cmt->queueIdx - 1 : 0) : 0;
        cmt->playing = false;
        cmt->hdrValid = false;
        debugf("X1CMT: queue delete [%d] (%d tapes)\r\n", idx, cmt->queueCount);
    }
    else if (op == 'S')
    {
        int idx = atoi(arg);
        if (idx < 0 || idx >= cmt->queueCount)
            return;
        cmt->playing = false;
        x1cmtSelectTape(idx);
        debugf("X1CMT: queue seek -> [%d] '%s'\r\n", idx, cmt->queue[idx]);
    }
    else if (op == 'M')
    {
        x1cmtSetMode(cpu, arg[0] == '1' ? X1CMT_MODE_REAL : X1CMT_MODE_VIRTUAL);
    }
}

// Task processor - external events (web GUI tape queue edits, Virtual<->Real deck toggle).
uint8_t X1CMT_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    uint8_t result = 0;

    switch (task)
    {
    case CMT_QUEUE_CHANGE:
        x1cmtQueueChange(cpu, param);
        break;

    default:
        result = 1;
        break;
    }
    return (result);
}
