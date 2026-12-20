/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            CMT.c
// Created:         July 2026
// Author(s):       Philip Smart
// Description:     Virtual Cassette (CMT) unit for the Sharp MZ series - engine + interface.
//                  See docs/VIRTUAL_CMT_DESIGN.md for the full design. This is the Phase 0 skeleton:
//                  it registers as a selectable interface, captures the GUI-configured tape queue, and
//                  provides the Init/Reset/PollCB/TaskProcessor/MemIO entry points. The waveform engine
//                  (Phase 1), queue auto-advance (Phase 2), record (Phase 3), the other simple machines
//                  (Phase 4), and the controlled family (Phase 5+) are filled in per the phased plan.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/CMT.h"

t_CMT *cmtCtrl;  // Control structure for the virtual CMT interface (single instance).

// Cassette family requested by the active machine driver for the NEXT CMT_Init. The controlled machines
// (MZ-80B/2000/2200/2500) set this to CMT_FAMILY_CONTROLLED before configuring their interfaces; simple machines
// (MZ-700/80A/80K/1500/800) leave it at SIMPLE. CMT_Init consumes it. Mirrors the MZ8BFI_machineType global - a
// machine-set, interface-read hint - and is order-safe because machine init runs before the interface-init loop.
enum t_CMTFamily CMT_requestedFamily = CMT_FAMILY_SIMPLE;

// Controlled-transport dialect for the NEXT CMT_Init (MZ-80B active-high vs MZ-2000 active-low + APSS). See CMT.h.
enum t_CMTCtrlVariant CMT_requestedCtrlVariant = CMT_CV_MZ80B;

// One-shot armed by an 8255 MODE word on the control port and consumed by the very next control write. Every Sharp
// monitor 8255 init (1Z-013A QMODE / SA-1510 ?MODE / 1Z-013B @INI55) is "mode 8AH, then a blind 07H PC3 set" whose
// stated purpose is to SEND AN EDGE to M-ON ("turn it on if it was off and vice versa") - that edge must never
// toggle the virtual motor. The bootMonPending latch swallows exactly ONE such pulse per reset, which broke on the
// RFS persona: its boot path re-runs the monitor init, emitting a SECOND init pulse that toggled the motor ON at
// boot, so the user's LOAD toggled it OFF - a silent, error-less hang (2026-09-09). This arm generalises the guard
// to every init, however many times it runs, while a real @MGON load pulse (06H then 07H, no mode word) still passes.
static bool cmtInitPulseArm = false;

// Verbose CMT diagnostics: per-pulse record timing (rec[N]), the record histogram, decoded byte dumps, and the
// 250ms poll tick. Off by default now the SAVE/LOAD path is verified; set to 1 when bringing up a new machine or
// family, or chasing a decode/timing issue. State milestones (record started/synced/paused/recorded) stay on.
#define CMT_DEBUG_VERBOSE 1   // TEMP: MZ-800 TZFS cassette bring-up - revert to 0 once diagnosed.
#if CMT_DEBUG_VERBOSE
#define cmtVdbg(...) debugf(__VA_ARGS__)
#else
#define cmtVdbg(...) ((void) 0)
#endif

// Simple-family (MZ-80K/80A/700/800) 8255 cassette register window. The 8255 is at E000-E003 and mirrors every
// 16 bytes through the block; we route the whole 512-byte block through the handler and pass every non-cassette
// register straight to the physical hardware.
#define CMT_S_BASE    0x0E000  // 8255 Port A base (block E000-E1FF).
#define CMT_S_REGC    0x02     // Port C register offset (RDATA/motor-sense in; WDATA/M-ON out via BSR).
#define CMT_S_CTRL    0x03     // 8255 control/BSR register offset.
#define CMT_PC5_RDATA 0x20     // Port C bit5 (in)  = cassette read data.
#define CMT_PC4_MOTOR 0x10     // Port C bit4 (in)  = motor/PLAY sense.
#define CMT_PC3_MON   3        // Port C bit3 (out via BSR) = motor on (toggles on a 0->1 edge).
#define CMT_PC1_WDATA 1        // Port C bit1 (out via BSR) = cassette write data.

// Controlled-family (MZ-80B/2000/2200/2500) 8255 cassette bits at I/O ports 0xE0-E3. The transport is COMMANDED (the
// software asserts play/stop/FF/rew rather than toggling a motor line). PC1(NST)/PC3(BST) memory-remap bits are owned
// by the machine's PPI handler and are NOT touched here. Ref: MZ80B.c 8255 map.
#define CMT_C_PA0_MOTOR   0x01  // Port A (out): activate reel motor.
#define CMT_C_PA1_FF      0x02  // Port A (out): prepare FF state (direction latch for FF vs REW).
#define CMT_C_PA2_PLAY    0x04  // Port A (out): play cassette.
#define CMT_C_PA3_STOP    0x08  // Port A (out): stop cassette.
#define CMT_C_PB7_BREAK   0x80  // Port B (in):  break-key detect during play.
#define CMT_C_PB6_RDATA   0x40  // Port B (in):  cassette read data.
#define CMT_C_PB5_TAPESET 0x20  // Port B (in):  tape set indicator (L = tape present).
#define CMT_C_PB4_WPROT   0x10  // Port B (in):  write-protect pawl (L active).
#define CMT_C_PB3_TEND    0x08  // Port B (in):  MZ-2500 TEND motor/run sense (L = recorder running, H = stopped).
#define CMT_C_PC7_WDATA   0x80  // Port C (out): cassette write data.
#define CMT_C_PC6_HEADRW  0x40  // Port C (out): head amp READ/WRITE (H = READ, L = WRITE).
#define CMT_C_PC5_FFREW   0x20  // Port C (out): FF/REW latch (engage fast-wind; direction from PA1).
#define CMT_C_PC4_EJECT   0x10  // Port C (out): eject (L active).

// --- 1200-baud MZ-700 waveform constants (SHARP PWM). Each bit is one cycle: a mark (line high) half-wave then a
//     space (line low) half-wave. Short cycle = bit 0, long cycle = bit 1. The mark durations bracket every
//     standard loader's post-edge sample point (~368us) so short reads low and long reads high.
#define CMT_SHORT_MARK  240    // us, short-pulse high half.
#define CMT_SHORT_SPACE 264    // us, short-pulse low half  (period ~504us).
#define CMT_LONG_MARK   464    // us, long-pulse high half.
#define CMT_LONG_SPACE  494    // us, long-pulse low half   (period ~958us).

// --- Controlled family (MZ-80B/2000/2200/2500) playback timing. EMPIRICAL: the MZ-80B loader (tested on MZ-2500 in
//     80B mode) samples the read line at ~368us after the edge, like the MZ-700 - so a LONG pulse's mark must stay high
//     past 368us. The "native 1800-baud" spec (long mark ~323us) reads LOW at 368us, making longs indistinguishable
//     from shorts, and it broke the load (BASIC SB-5520 stopped decoding). So the controlled family plays at the SAME
//     1200-baud-class timing as the MZ-700, which loads correctly. (These are kept as separate constants so a specific
//     controlled machine can be retuned later if a real trace shows it needs it - do NOT drop below ~368us long mark.)
#define CMT_CTRL_SHORT_MARK  240   // us, short-pulse high half.
#define CMT_CTRL_SHORT_SPACE 264   // us, short-pulse low half  (period ~504us).
#define CMT_CTRL_LONG_MARK   464   // us, long-pulse high half.
#define CMT_CTRL_LONG_SPACE  494   // us, long-pulse low half   (period ~958us).
// Leader (run of short pulses) and tape-mark (N long + N short + 1 long) counts. Leaders are shortened from the
// authentic 22000/11000 (~11s/5.5s) to a practical ~1s - well above what the loader needs to sync; raise for
// full authenticity.
#define CMT_LEADER_HDR  2000
#define CMT_LEADER_DATA 2000
#define CMT_TMARK_HDR   40
#define CMT_TMARK_DATA  20     // Authentic shorter data tape-mark (kept distinct from the leader run).
#define CMT_GAP_PULSES  256    // Short-pulse gap between the header and data records.
#define CMT_PARK_GAP_US 2000   // us; read-gap above which the tape rewinds to the leader (idle vs active-load).
#define CMT_LOAD_GATE_US 700000 // us; motor-on loads are ignored for this long after a reset (skip the boot 8255 init).
#define CMT_MZF_HEADER  128    // MZF header block size (attr/name/size/load/exec/comment).
#define CMT_TAPEBUF_MAX (64 * 1024)  // Max staged MZF (MZ-700 program body <= ~48K + header).

// Stream phases.
enum
{
    CP_IDLE = 0,
    CP_LEADER,
    CP_TMARK_LONG,
    CP_TMARK_SHORT,
    CP_TMARK_FINAL,
    CP_BLOCK,
    CP_CHECKSUM,
    CP_GAP,
    CP_DONE,
};

static void cmtRewindCursor(void);  // Forward decl: cmtReadDataLevel parks the tape via a rewind on a large read gap.
static void cmtFinishStream(void);  // Forward decl: end the current stream and advance the queue.

// Advance the stream state machine and return the next pulse: 1 = long (bit 1), 0 = short (bit 0), -1 = end.
static int __func_in_RAM(cmtNextPulse)(void)
{
    for (;;)
    {
        switch (cmtCtrl->phase)
        {
        case CP_LEADER:
            if (cmtCtrl->phaseCnt-- > 0)
                return 0;
            cmtCtrl->locked = true;  // Committed past the leader - stop parking (tolerate mid-load motor cycles).
            cmtCtrl->phase = CP_TMARK_LONG;
            cmtCtrl->phaseCnt = (cmtCtrl->curRecord == 0) ? CMT_TMARK_HDR : CMT_TMARK_DATA;
            break;

        case CP_TMARK_LONG:
            if (cmtCtrl->phaseCnt-- > 0)
                return 1;
            cmtCtrl->phase = CP_TMARK_SHORT;
            cmtCtrl->phaseCnt = (cmtCtrl->curRecord == 0) ? CMT_TMARK_HDR : CMT_TMARK_DATA;
            break;

        case CP_TMARK_SHORT:
            if (cmtCtrl->phaseCnt-- > 0)
                return 0;
            cmtCtrl->phase = CP_TMARK_FINAL;
            break;

        case CP_TMARK_FINAL:
            // Use the checksum precomputed at stream start (computing it here would spin Core 1 for ~27k iterations
            // mid-read, slipping the loader's timing right as the data block begins). Emit the tape-mark's final
            // single long pulse and drop into the byte stream.
            cmtCtrl->checksum = (cmtCtrl->curRecord == 0) ? cmtCtrl->csHeader : cmtCtrl->csData;
            cmtCtrl->phase = CP_BLOCK;
            cmtCtrl->byteIdx = 0;
            cmtCtrl->bitIdx = 0;
            return 1;

        case CP_BLOCK:
            if (cmtCtrl->byteIdx >= cmtCtrl->blockLen)
            {
                cmtCtrl->phase = CP_CHECKSUM;
                cmtCtrl->csByteIdx = 0;
                cmtCtrl->bitIdx = 0;
                break;
            }
            if (cmtCtrl->bitIdx == 0)
            {
                cmtCtrl->curByte = cmtCtrl->blockPtr[cmtCtrl->byteIdx];
                cmtCtrl->bitIdx = 1;
                return 1;  // start bit (always long).
            }
            {
                int bit = (cmtCtrl->curByte >> (8 - cmtCtrl->bitIdx)) & 1;  // MSB first.
                if (++cmtCtrl->bitIdx > 8)
                {
                    cmtCtrl->byteIdx++;
                    cmtCtrl->bitIdx = 0;
                }
                return bit;
            }

        case CP_CHECKSUM:
            if (cmtCtrl->csByteIdx >= 2)
            {
                // Both records are followed by a gap of pulses. For the header it separates the two records; for the
                // data record it provides the TRAILING edges the loader needs to finalise the last checksum byte (a
                // bit is closed by the next edge) - without it the loader hangs on the final byte and never returns.
                cmtCtrl->phase = CP_GAP;
                cmtCtrl->phaseCnt = CMT_GAP_PULSES;
                break;
            }
            if (cmtCtrl->bitIdx == 0)
            {
                cmtCtrl->curByte = (cmtCtrl->csByteIdx == 0) ? (uint8_t)(cmtCtrl->checksum >> 8) : (uint8_t)(cmtCtrl->checksum & 0xFF);
                cmtCtrl->bitIdx = 1;
                return 1;  // start bit.
            }
            {
                int bit = (cmtCtrl->curByte >> (8 - cmtCtrl->bitIdx)) & 1;
                if (++cmtCtrl->bitIdx > 8)
                {
                    cmtCtrl->csByteIdx++;
                    cmtCtrl->bitIdx = 0;
                }
                return bit;
            }

        case CP_GAP:
            if (cmtCtrl->phaseCnt-- > 0)
                return 0;
            // Redundancy. The SHARP tape writes each BLOCK twice within a single tapemark record - the layout per record
            // is [tapemark][gap][block][checksum][gap][block-copy][checksum]. The loader (MZ-2000 IPL RTAPE) reads the
            // first copy and, ONLY if its checksum fails, winds to the second; VERIFY reads BOTH copies and compares. So
            // for the CONTROLLED family (MZ-80B/2000/2200/2500), after a block's checksum+gap, replay the SAME block
            // once more - WITHOUT a fresh leader/tapemark (this trailing gap IS the inter-copy gap; the copy starts
            // straight at the byte stream, exactly as RTAPE's per-copy gap-skip expects). A mid-stream FF drops the 2nd
            // copy (a LOAD only wants one - see the streamCopy FF-skip). The simple family streams a single copy.
            if (cmtCtrl->family == CMT_FAMILY_CONTROLLED && cmtCtrl->streamCopy == 0)
            {
                cmtCtrl->streamCopy = 1;
                cmtCtrl->phase   = CP_BLOCK;   // 2nd copy of THIS block: re-emit block + checksum after this gap.
                cmtCtrl->byteIdx = 0;
                cmtCtrl->bitIdx  = 0;
                break;
            }
            cmtCtrl->streamCopy = 0;           // both copies of this block streamed -> advance to the next block.
            if (cmtCtrl->curRecord == 0)        // Header record done -> set up and stream the data record.
            {
                cmtCtrl->curRecord = 1;
                cmtCtrl->blockPtr = cmtCtrl->tapeBuf + CMT_MZF_HEADER;
                cmtCtrl->blockLen = cmtCtrl->bodyLen;  // header-declared size, matching the loader (see cmtStartStream).
                cmtCtrl->phase = CP_LEADER;
                cmtCtrl->phaseCnt = CMT_LEADER_DATA;
            }
            else  // Data record done -> end of this file's stream (Phase 2 auto-advances the queue).
            {
                cmtCtrl->phase = CP_DONE;
            }
            break;

        case CP_DONE:
        default:
            return -1;
        }
    }
}

// Return the current virtual cassette read-data level (0/1), advanced against the wall clock while the motor runs.
static inline uint8_t cmtReadDataLevel(void)
{
    if (!cmtCtrl->streamActive || !cmtCtrl->motorOn)
        return cmtCtrl->level;  // Idle - hold the last level (no edges, so a loader just waits).

    uint64_t now = time_us_64();

    // Park-at-leader: an active loader hammers E002 (~tens of us between reads); when the machine is merely idling it
    // only polls E002 for VBLK (~ms apart). If reads are sparse the tape is not really being read (e.g. a spurious
    // boot-time M-ON pulse), so rewind to the leader. That keeps the tape "at the start / Play position" until a real
    // LOAD begins its tight read loop, without any way to hook the LOAD command directly. Only while unlocked (still
    // waiting at the leader): once a load commits past the leader we must NOT rewind, or the loader's mid-load motor
    // cycle (it stops/starts the motor between the header and data records) would snap the tape back to the header.
    if (!cmtCtrl->locked && cmtCtrl->lastReadUs != 0 && (now - cmtCtrl->lastReadUs) > CMT_PARK_GAP_US)
        cmtRewindCursor();
    cmtCtrl->lastReadUs = now;

    int guard = 0;
    while (now >= cmtCtrl->halfEndUs)
    {
        // Safety cap: if E002 hasn't been read for a long stretch (e.g. the motor was left on after an aborted LT and
        // only the monitor's VBLK polls touch E002), the gap can be enormous. Don't spin Core 1 into the watchdog -
        // resync to now and carry on (the un-read span is skipped, which is correct: nobody was listening).
        if (++guard > 512)
        {
            cmtCtrl->halfEndUs = now;
            break;
        }
        if (cmtCtrl->half == 0)  // Was the mark (high) half -> switch to the space (low) half.
        {
            cmtCtrl->half = 1;
            cmtCtrl->level = 0;
            cmtCtrl->halfEndUs += cmtCtrl->curLong ? cmtCtrl->pLongSpace : cmtCtrl->pShortSpace;
        }
        else  // End of a space -> fetch the next pulse and start its mark (high) half.
        {
            int p = cmtNextPulse();
            if (p < 0)
            {
                cmtFinishStream();  // End of this file's stream -> advance the queue (Phase 2).
                break;
            }
            cmtCtrl->curLong = (p == 1);
            cmtCtrl->half = 0;
            cmtCtrl->level = 1;
            cmtCtrl->halfEndUs += cmtCtrl->curLong ? cmtCtrl->pLongMark : cmtCtrl->pShortMark;
        }
    }
    return cmtCtrl->level;
}

// Rewind the streaming cursor to the very start of the staged MZF (header record leader). Used both when a stream
// first starts and to keep the tape "parked" at the leader while the loader is not actively reading it (see below).
static void __func_in_RAM(cmtRewindCursor)(void)
{
    cmtCtrl->curRecord = 0;
    cmtCtrl->streamCopy = 0;
    cmtCtrl->blockPtr = cmtCtrl->tapeBuf;
    cmtCtrl->blockLen = CMT_MZF_HEADER;
    cmtCtrl->phase = CP_LEADER;
    cmtCtrl->phaseCnt = CMT_LEADER_HDR;
    cmtCtrl->byteIdx = 0;
    cmtCtrl->bitIdx = 0;
    cmtCtrl->csByteIdx = 0;
    cmtCtrl->half = 1;  // Pretend we're at the end of a space so the first advance fetches pulse #1.
    cmtCtrl->level = 0;
    cmtCtrl->halfEndUs = time_us_64();  // Fire immediately.
    cmtCtrl->locked = false;  // Back at the leader / parked - re-enable park-rewinds until a load commits.
}

// Initialise the streaming cursor at the head of the staged MZF (header record first).
static void __func_in_RAM(cmtStartStream)(void)
{
    // Data-record length = the MZF header's declared size (bytes 0x12-13), which is what the loader reads. Trust it,
    // but clamp to the bytes actually present after the header (a corrupt/short file must not over-read the buffer);
    // fall back to the raw file body if the header declares 0 or more than is present. This must match the loader's
    // byte count exactly or its recomputed checksum won't equal the one we append (the file stores no checksum).
    int avail = cmtCtrl->tapeLen - CMT_MZF_HEADER;
    int declared = cmtCtrl->tapeBuf[0x12] | (cmtCtrl->tapeBuf[0x13] << 8);
    cmtCtrl->bodyLen = (declared > 0 && declared <= avail) ? declared : avail;

    // Precompute both record checksums (count of 1-bits) here, once, off the read hotpath.
    cmtCtrl->csHeader = 0;
    for (int i = 0; i < CMT_MZF_HEADER; i++)
        cmtCtrl->csHeader += __builtin_popcount(cmtCtrl->tapeBuf[i]);
    cmtCtrl->csData = 0;
    for (int i = CMT_MZF_HEADER; i < CMT_MZF_HEADER + cmtCtrl->bodyLen; i++)
        cmtCtrl->csData += __builtin_popcount(cmtCtrl->tapeBuf[i]);

    cmtRewindCursor();
    cmtCtrl->streamActive = true;
    cmtCtrl->lastReadUs = 0;  // Force the first read to see a "large gap" so the tape stays parked at the leader.
    debugf("CMT: stream started (%d bytes staged, header-declared body %d of %d avail, csH=%u csD=%u)\r\n",
           cmtCtrl->tapeLen, cmtCtrl->bodyLen, avail, cmtCtrl->csHeader, cmtCtrl->csData);
}

// End the current playback stream and advance the virtual tape to the next queued file. Called both when the stream
// plays out naturally (CP_DONE) and when the loader cuts the motor after the data record (it stops the tape as soon
// as it has verified the checksum, which lands in the trailing gap - the stream must not be left frozen mid-gap).
static void __func_in_RAM(cmtFinishStream)(void)
{
    cmtCtrl->streamActive = false;
    cmtCtrl->level = 0;
    cmtCtrl->tapeLen = 0;
    cmtCtrl->locked = false;
    cmtCtrl->phase = CP_IDLE;
    // Advance the virtual tape to the next queued file for LINEAR-tape machines: the SIMPLE family (MZ-700 etc.) and the
    // MZ-2000 controlled dialect, whose monitor reads programs SEQUENTIALLY (a plain LOAD is STOP+rewind+read with no
    // APSS, so it must move forward each load: boot reads BASIC -> step -> next LOAD reads the next program). The MZ-80B
    // AND MZ-2500 model an INTELLIGENT cassette that REWINDS to the start after each load (the MZ-2500 monitor issues an
    // explicit REW right after a load completes) and steps only on an explicit FF/APSS search - so they must NOT auto-
    // advance here, else the next reset/LOAD reads the wrong tape (skipping the master BASIC).
    bool linearTape = (cmtCtrl->family == CMT_FAMILY_SIMPLE) ||
                      (cmtCtrl->family == CMT_FAMILY_CONTROLLED && cmtCtrl->ctrlVariant == CMT_CV_MZ2000);
    if (linearTape && cmtCtrl->queueCount > 0)
        cmtCtrl->queueIdx = (cmtCtrl->queueIdx + 1) % cmtCtrl->queueCount;
}

// Request the current queue file be loaded into the tape buffer (Core 0 services it via MSG_LOAD_FILE).
static void __func_in_RAM(cmtRequestLoad)(void)
{
    if (cmtCtrl->queueCount == 0 || cmtCtrl->queueIdx >= cmtCtrl->queueCount || cmtCtrl->requestQueue == NULL)
        return;
    // tapeBuf is pre-allocated in CMT_Init (off the Core-1 hotpath). This NULL-guard is a belt only -
    // it must not malloc here (that was the SLOW SLICE spike); if the init allocation failed, just bail.
    if (cmtCtrl->tapeBuf == NULL)
        return;

    t_CoreMsg msg = {0};
    msg.type = MSG_LOAD_FILE;
    msg.context = (void *) cmtCtrl;
    strncpy(msg.fileOp.filename, cmtCtrl->queue[cmtCtrl->queueIdx], MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = cmtCtrl->tapeBuf;
    msg.fileOp.size = cmtCtrl->tapeBufMax;
    cmtCtrl->loadPending = true;
    queue_try_add(cmtCtrl->requestQueue, &msg);
    debugf("CMT: loading queue[%d] '%s'\r\n", cmtCtrl->queueIdx, cmtCtrl->queue[cmtCtrl->queueIdx]);
}

// --- Phase 3 record. A SAVE toggles WDATA (PC1); we timestamp each rising edge, classify the period since the
//     previous one (short 0 / long 1 about a threshold midway between the ~504us and ~958us periods), and run the
//     inverse of the playback generator to recover the MZF bytes. FIRST CUT - the framing wants a real SAVE to tune.
#define CMT_REC_THRESH 731  // us, short/long pulse-period decision point ((504+958)/2), with the runs giving hysteresis.

enum
{
    RP_SYNC = 0,     // Skipping the leader, detecting the header tape-mark.
    RP_HEADER,       // Reading the 128 header bytes.
    RP_HDR_CKSUM,    // Consuming the header's 2 checksum bytes.
    RP_RESYNC,       // Skipping the data leader, detecting the data tape-mark.
    RP_DATA,         // Reading the body bytes.
    RP_DATA_CKSUM,   // Consuming the data's 2 checksum bytes.
    RP_DONE,
};

// Start a fresh capture.
static void __func_in_RAM(cmtRecInit)(void)
{
    // recBuf is pre-allocated in CMT_Init (off the Core-1 hotpath); this is a belt-only guard - never malloc
    // here, this runs on the Z80 loop when a SAVE (or a spurious WDATA edge during LOAD) arms the recorder.
    if (cmtCtrl->recBuf == NULL)
        return;
    cmtCtrl->recLen = 0;
    cmtCtrl->recPhase = RP_SYNC;
    cmtCtrl->recLastEdgeUs = 0;
    cmtCtrl->recPrevW = 0;
    cmtCtrl->recLongRun = 0;
    cmtCtrl->recShortRun = 0;
    cmtCtrl->recBit = 0;
    cmtCtrl->recByte = 0;
    cmtCtrl->recExpect = 0;
    cmtCtrl->dbgRecPulse = 0;
    for (int i = 0; i < 8; i++) cmtCtrl->dbgRecHist[i] = 0;
    cmtCtrl->dbgRecMin = 0;
    cmtCtrl->dbgRecMax = 0;
    cmtCtrl->dbgRecPrevBkt = 0xFF;
    debugf("CMT: record started\r\n");
}

// Feed one decoded pulse (1 = long/bit1, 0 = short/bit0) into the record state machine.
static void __func_in_RAM(cmtRecPulse)(int bit)
{
    switch (cmtCtrl->recPhase)
    {
    case RP_SYNC:
    case RP_RESYNC:
        // Standard Sharp MZ tape-mark - written identically by the monitor ROM SAVE, TZFS, RFS, or any program (this
        // driver snoops the 8255 hardware, so it is agnostic to what drives it): <leader shorts> <>=8 LONG> <>=8 SHORT>
        // <1 final LONG> then the byte stream. Sync completes on that FINAL long - the first long AFTER the mark's short
        // run - which lands us exactly on byte 0's start bit. (The previous code fired at "8 shorts" mid-mark AND
        // zeroed recLongRun on every short, so recShortRun could never climb past 1 and RP_SYNC never completed.)
        if (bit)  // long pulse
        {
            if (cmtCtrl->recShortRun >= 8)
            {
                // Final tape-mark long -> the byte stream begins on the next pulse (byte 0's start bit).
                cmtCtrl->recPhase = (cmtCtrl->recPhase == RP_SYNC) ? RP_HEADER : RP_DATA;
                if (cmtCtrl->recPhase == RP_HEADER)
                    cmtCtrl->recExpect = CMT_MZF_HEADER;  // RP_DATA keeps recExpect = body size (from RP_HDR_CKSUM).
                cmtCtrl->recBit = 0;
                cmtCtrl->recByte = 0;
                cmtCtrl->recLongRun = 0;
                cmtCtrl->recShortRun = 0;
                debugf("CMT: tape-mark synced -> %s (pulse %lu)\r\n",
                       cmtCtrl->recPhase == RP_HEADER ? "HEADER" : "DATA", (unsigned long) cmtCtrl->dbgRecPulse);
                return;
            }
            cmtCtrl->recLongRun++;
            cmtCtrl->recShortRun = 0;   // a long (re)opens the mark's long run; trailing-short count restarts.
        }
        else  // short pulse
        {
            if (cmtCtrl->recLongRun >= 8)
                cmtCtrl->recShortRun++;     // in the mark's short run - keep recLongRun LATCHED so shorts accumulate.
            else
                cmtCtrl->recLongRun = 0;    // long run too short - false start, drop it.
        }
        return;

    case RP_HEADER:
    case RP_DATA:
        if (cmtCtrl->recBit == 0)  // discard the long start bit.
        {
            cmtCtrl->recBit = 1;
            cmtCtrl->recByte = 0;
            return;
        }
        cmtCtrl->recByte = (cmtCtrl->recByte << 1) | (bit & 1);  // MSB first.
        if (++cmtCtrl->recBit > 8)
        {
            if (cmtCtrl->recLen < cmtCtrl->recBufMax)
                cmtCtrl->recBuf[cmtCtrl->recLen++] = cmtCtrl->recByte;
            // diag: dump the first header bytes (byte0 = MZF attribute, 1..17 = name) AND the first data-block bytes
            // (after the 128B header) - if the data bytes are 00 while the histogram shows the data pulses were SHORT,
            // the machine wrote zeros (source-read issue); if the pulses were LONG but decode 00, it's a decode bug.
            if (cmtCtrl->recLen <= 20 ||
                (cmtCtrl->recLen > CMT_MZF_HEADER && cmtCtrl->recLen <= CMT_MZF_HEADER + 16))
                cmtVdbg("CMT rec byte[%d] = %02X\r\n", cmtCtrl->recLen - 1, cmtCtrl->recByte);
            cmtCtrl->recBit = 0;
            if (--cmtCtrl->recExpect <= 0)
            {
                cmtCtrl->recPhase = (cmtCtrl->recPhase == RP_HEADER) ? RP_HDR_CKSUM : RP_DATA_CKSUM;
                cmtCtrl->recExpect = 2;
            }
        }
        return;

    case RP_HDR_CKSUM:
    case RP_DATA_CKSUM:
        if (cmtCtrl->recBit == 0)  // start bit of a (discarded) checksum byte.
        {
            cmtCtrl->recBit = 1;
            return;
        }
        if (++cmtCtrl->recBit > 8)
        {
            cmtCtrl->recBit = 0;
            if (--cmtCtrl->recExpect <= 0)
            {
                if (cmtCtrl->recPhase == RP_HDR_CKSUM)
                {
                    int size = cmtCtrl->recBuf[0x12] | (cmtCtrl->recBuf[0x13] << 8);  // body length from the header.
                    cmtCtrl->recExpect = (size > 0 && size <= cmtCtrl->recBufMax - CMT_MZF_HEADER) ? size : 0;
                    cmtCtrl->recPhase = RP_RESYNC;
                    cmtCtrl->recLongRun = 0;
                    cmtCtrl->recShortRun = 0;
                }
                else
                {
                    cmtCtrl->recPhase = RP_DONE;
                }
            }
        }
        return;

    default:
        return;
    }
}

// Motor-off during record: assemble the captured MZF (128-byte header + body) and write it to SD via Core 0.
static void __func_in_RAM(cmtRecFinalize)(void)
{
    // diag: dump the whole-save period histogram so the true short/long pulse timing is visible (retune CMT_REC_THRESH).
    cmtVdbg("CMT rec hist: total=%lu min=%luus max=%luus  <250:%lu 250-374:%lu 375-499:%lu 500-649:%lu "
           "650-849:%lu 850-1099:%lu 1100-1499:%lu >=1500:%lu\r\n",
           (unsigned long) cmtCtrl->dbgRecPulse, (unsigned long) cmtCtrl->dbgRecMin, (unsigned long) cmtCtrl->dbgRecMax,
           (unsigned long) cmtCtrl->dbgRecHist[0], (unsigned long) cmtCtrl->dbgRecHist[1],
           (unsigned long) cmtCtrl->dbgRecHist[2], (unsigned long) cmtCtrl->dbgRecHist[3],
           (unsigned long) cmtCtrl->dbgRecHist[4], (unsigned long) cmtCtrl->dbgRecHist[5],
           (unsigned long) cmtCtrl->dbgRecHist[6], (unsigned long) cmtCtrl->dbgRecHist[7]);

    // Only a fully-decoded record (header + body + both checksums -> RP_DONE) is a valid MZF. A record that
    // ends earlier (e.g. TZFS drops the motor between the header and data blocks, finalising us mid-stream) is
    // reported with the phase reached + byte count so the header/data-spanning behaviour is visible, then dropped.
    if (cmtCtrl->recPhase != RP_DONE)
    {
        debugf("CMT: record incomplete (recPhase=%d, %d bytes), discarded\r\n", cmtCtrl->recPhase, cmtCtrl->recLen);
        return;
    }

    // Best-effort filename from the recorded Sharp name (17 bytes, 0x0D-terminated). FIRST CUT: printable-ASCII
    // sanitise + a sequence number. TODO Phase 7: the proper Sharp display-code -> ASCII transcode + the ESP32
    // strftime timestamp -> CMT/taperecord_<name>_<YYYYMMDD_HHMMSS>.mzf.
    char name[24];
    int  n = 0;
    for (int i = 0; i < 17 && n < (int) sizeof(name) - 1; i++)
    {
        uint8_t c = cmtCtrl->recBuf[1 + i];
        if (c == 0x0D || c == 0x00)
            break;
        if (c >= 0x20 && c < 0x7F && c != '/' && c != '\\' && c != ':' && c != '*' && c != '?' && c != '"' && c != '<' &&
            c != '>' && c != '|')
            name[n++] = (c == ' ') ? '_' : (char) c;
        else
            name[n++] = '_';
    }
    name[n] = 0;

    char path[MAX_IC_FILENAME_LEN];
    if (n > 0)
        snprintf(path, sizeof(path), "CMT/taperecord_%s_%04lu.mzf", name, (unsigned long) cmtCtrl->recSeq++);
    else
        snprintf(path, sizeof(path), "CMT/taperecord_%04lu.mzf", (unsigned long) cmtCtrl->recSeq++);

    t_CoreMsg msg = {0};
    msg.type = MSG_WRITE_FILE;
    msg.context = (void *) cmtCtrl;
    strncpy(msg.fileOp.filename, path, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = cmtCtrl->recBuf;  // Core 0 writes it before the next SAVE reuses the buffer.
    msg.fileOp.size = cmtCtrl->recLen;
    queue_try_add(cmtCtrl->requestQueue, &msg);
    debugf("CMT: recorded '%s' (%d bytes)\r\n", path, cmtCtrl->recLen);

    // VERIFY support: the monitor's V (verify) command reads the tape straight back after a SAVE and compares it to
    // memory. So the just-recorded image must become THE NEXT TAPE READ - otherwise verify reads whatever tape was
    // loaded before the SAVE (the previous program) and always mismatches. Two things:
    //  (1) STAGE the recorded bytes as the current tape (recBuf -> tapeBuf) so an immediate read-back plays back
    //      exactly what was written, without waiting on the async SD write. streamActive is already false (the record
    //      cancelled playback), so the monitor's next PLAY restarts the stream from this staged data.
    //  (2) INSERT the recorded file into the queue at the current index, so it is the next tape and also appears in
    //      the web-GUI list (loadable again later, once Core 0 has written it to SD).
    if (cmtCtrl->tapeBuf != NULL && cmtCtrl->recLen > 0 && cmtCtrl->recLen <= cmtCtrl->tapeBufMax)
    {
        memcpy(cmtCtrl->tapeBuf, cmtCtrl->recBuf, cmtCtrl->recLen);
        cmtCtrl->tapeLen = cmtCtrl->recLen;
    }
    if (cmtCtrl->queueCount < CMT_MAX_QUEUE && cmtCtrl->queueIdx <= cmtCtrl->queueCount)
    {
        for (int i = cmtCtrl->queueCount; i > cmtCtrl->queueIdx; i--)  // open a slot at queueIdx (shift the tail down).
            strncpy(cmtCtrl->queue[i], cmtCtrl->queue[i - 1], CMT_QUEUE_NAME_LEN);
        strncpy(cmtCtrl->queue[cmtCtrl->queueIdx], path, CMT_QUEUE_NAME_LEN - 1);
        cmtCtrl->queue[cmtCtrl->queueIdx][CMT_QUEUE_NAME_LEN - 1] = '\0';
        cmtCtrl->queueCount++;
        debugf("CMT: staged recording as queue[%d] for verify/read-back (%d tapes)\r\n", cmtCtrl->queueIdx,
               cmtCtrl->queueCount);
    }
}

// Arm the recorder on the first WDATA edge of a SAVE. Resume the in-progress MZF if we paused after the header block
// (RP_RESYNC, header already captured) waiting for the data block; otherwise start a fresh recording. On resume,
// clear only the edge timer so the motor-off gap between blocks doesn't synthesise a spurious first pulse. Shared by
// both families (simple = WDATA on PC1 of the memory-mapped 8255; controlled = WDATA on PC7 of the I/O 8255).
static void __func_in_RAM(cmtRecordArm)(void)
{
    cmtCtrl->recording = true;
    cmtCtrl->streamActive = false;  // cancel any speculative playback stream.
    if (cmtCtrl->recPhase == RP_RESYNC && cmtCtrl->recLen >= CMT_MZF_HEADER)
    {
        cmtCtrl->recLastEdgeUs = 0;
        cmtCtrl->recPrevW = 0;
        debugf("CMT: resuming record into data block (header %d bytes)\r\n", cmtCtrl->recLen);
    }
    else
    {
        cmtRecInit();
    }
}

// Feed one WDATA level sample into the recorder. On a 0->1 rising edge, classify the period since the previous rising
// edge and hand the decoded bit to the streaming byte decoder (cmtRecPulse). The decode is waveform-only and identical
// whether WDATA arrives on PC1 (simple, memory-mapped 8255) or PC7 (controlled, I/O 8255), so both families share it.
static void __func_in_RAM(cmtRecordWData)(uint8_t bitVal)
{
    // Rising edge (0->1) starts a pulse; classify the period since the previous rising edge.
    if (bitVal == 1 && cmtCtrl->recPrevW == 0)
    {
        uint64_t now = time_us_64();
        if (cmtCtrl->recLastEdgeUs != 0)
        {
            uint32_t per = (uint32_t)(now - cmtCtrl->recLastEdgeUs);
            // diag: histogram the WHOLE save (bucket by period), plus min/max, so both the short AND long pulse timing
            // is visible. Bucket edges (us): 0:<250 1:250-374 2:375-499 3:500-649 4:650-849 5:850-1099 6:1100-1499 7:>=1500
            uint32_t bkt = per < 250 ? 0 : per < 375 ? 1 : per < 500 ? 2 : per < 650 ? 3 :
                           per < 850 ? 4 : per < 1100 ? 5 : per < 1500 ? 6 : 7;
            cmtCtrl->dbgRecHist[bkt]++;
            if (cmtCtrl->dbgRecMin == 0 || per < cmtCtrl->dbgRecMin) cmtCtrl->dbgRecMin = per;
            if (per > cmtCtrl->dbgRecMax) cmtCtrl->dbgRecMax = per;
            // Auto-calibrated short/long threshold: the SAVE always opens with a long leader of identical SHORT pulses,
            // so the running minimum period is a reliable "short" reference. threshold = min * 1.5 sits squarely in the
            // short/long gap for both the standard-count ROM (376/746us) and the picoZ80-scaled ROM (504/958us), so
            // recording no longer depends on the exact write timing. Floor the reference at 250us so a lone glitch can't
            // collapse the threshold (no real pulse is below ~367us; the <250 bucket is always empty).
            uint32_t shortRef = cmtCtrl->dbgRecMin < 250 ? 250 : cmtCtrl->dbgRecMin;
            uint32_t thresh = shortRef + (shortRef >> 1);  // min * 1.5
            int bit = per > thresh ? 1 : 0;
            // Log the first few pulses, then only when the bucket CHANGES (leader->tape-mark->data structure).
            if (cmtCtrl->dbgRecPulse < 12 || (bkt != cmtCtrl->dbgRecPrevBkt && cmtCtrl->dbgRecPulse < 400))
            {
                cmtVdbg("CMT rec[%lu]: %luus bkt%lu %s thr=%lu phase=%d longRun=%d shortRun=%d len=%d\r\n",
                       (unsigned long)cmtCtrl->dbgRecPulse, (unsigned long)per, (unsigned long)bkt,
                       bit ? "LONG " : "short", (unsigned long)thresh, cmtCtrl->recPhase,
                       cmtCtrl->recLongRun, cmtCtrl->recShortRun, cmtCtrl->recLen);
            }
            cmtCtrl->dbgRecPulse++;
            cmtCtrl->dbgRecPrevBkt = bkt;
            cmtRecPulse(bit);
        }
        cmtCtrl->recLastEdgeUs = now;
    }
    cmtCtrl->recPrevW = bitVal;
}

// Toggle the virtual motor. Simple family: M-ON (PC3) flips a flip-flop on each 0->1 edge.
static void __func_in_RAM(cmtMotorToggle)(t_Z80CPU *cpu)
{
    cmtCtrl->motorOn = !cmtCtrl->motorOn;
    cmtCtrl->transport = cmtCtrl->motorOn ? CMT_PLAY : CMT_STOP;

    // Motor toggles are rare, user-driven events, and the flip-flop's absolute state is exactly what silent tape
    // failures hinge on (an inverted flip-flop = LOAD turns the motor OFF, no error anywhere) - log every one.
    debugf("CMT: motor %s (staged=%d stream=%d locked=%d rec=%d)\r\n", cmtCtrl->motorOn ? "ON" : "OFF",
           cmtCtrl->tapeLen, cmtCtrl->streamActive, cmtCtrl->locked, cmtCtrl->recording);

    if (cmtCtrl->motorOn)
    {
        // Resume-from-pause: a real tape is STOPPED while the motor is off, so it must resume from exactly where it
        // paused - NOT skip forward by the off-duration. The loader drops the motor between the header and data records
        // (and, for some files, holds it off for many seconds while it processes/prints the header); our wall-clock
        // waveform would otherwise, on the first read after resume, see a huge now-halfEndUs delta and lossily skip
        // that whole span - shredding the data-record leader/tape-mark so the loader mis-syncs and scrolls garbage
        // before it recovers. Rebasing the half-wave clock to now freezes the tape across the off-gap (2026-09-08).
        if (cmtCtrl->streamActive && cmtCtrl->locked)
        {
            cmtCtrl->halfEndUs = time_us_64();
            cmtCtrl->lastReadUs = 0;   // don't count the off-gap as a read gap (and re-arm the park-gap baseline).
        }
        // On motor-on with nothing staged, optimistically stage the current queue file for playback. A SAVE will
        // switch to record on its first WDATA write (cancelling this). (The caller only reaches here past the
        // post-reset gate, so the monitor's boot 8255 init M-ON pulse can't spuriously stage a tape.)
        if (!cmtCtrl->recording && !cmtCtrl->streamActive && !cmtCtrl->loadPending && cmtCtrl->tapeLen == 0)
            cmtRequestLoad();
    }
    else  // motor off.
    {
        if (cmtCtrl->recording)  // motor-off ends (or pauses) a recording.
        {
            cmtCtrl->recording = false;
            // Some tape routines (e.g. TZFS) drop the motor BETWEEN the header and data blocks, so the two arrive as
            // separate motor-on records; others (e.g. the monitor ROM SAVE) keep the motor running and stream both in
            // one pass (handled naturally - RP_RESYNC just flows into the data). For the split case: if we've captured
            // the header and are waiting for the data block's tape-mark (RP_RESYNC), PAUSE - keep all decoder state so
            // the next motor-on resumes straight into the data block. Otherwise finalise: cmtRecFinalize writes the MZF
            // when the whole thing decoded (RP_DONE), else it logs + discards.
            if (cmtCtrl->recPhase == RP_RESYNC && cmtCtrl->recLen >= CMT_MZF_HEADER)
            {
                debugf("CMT: record paused after header (%d bytes), awaiting data block\r\n", cmtCtrl->recLen);
            }
            else
            {
                cmtRecFinalize();
                cmtCtrl->recPhase = RP_SYNC;  // reset so the next motor-on starts a fresh MZF (no stale resume).
                cmtCtrl->recLen = 0;
            }
        }
        // A successful LOAD cuts the motor as soon as the loader has verified the data-record checksum - which happens
        // during our trailing gap (curRecord 1, CP_GAP/CP_DONE). Finalise now so the stream is not left frozen mid-gap
        // (streamActive stuck on, queue never advancing) - otherwise that stale state persists across a reset.
        else if (cmtCtrl->streamActive && cmtCtrl->curRecord == 1 &&
                 (cmtCtrl->phase == CP_GAP || cmtCtrl->phase == CP_DONE))
            cmtFinishStream();
    }
}

// (Re)establish or drop the block-112 cassette overlay to match the CURRENT memory map. Called after any paging change
// (MZ-700 hiDRAM/inhibit ports, TZFS mode switch, reset). The 8255 window is PHYSICAL_HW, which bypasses memioPtr, so
// to intercept it we re-type the block to RAM and install the handler across it. When the paging instead maps E000
// to RAM (MZ-700 hiDRAM, TZFS all-RAM modes) or ROM, we drop the overlay so the Z80 sees plain memory - this was the
// regression: freezing the overlay across a hiDRAM switch made BASIC's E000-E1FF RAM hit the real 8255. No-op if the
// CMT is not installed.
void CMT_sync(t_Z80CPU *cpu)
{
    if (cmtCtrl == NULL || !cmtCtrl->hooked || cmtCtrl->family != CMT_FAMILY_SIMPLE)
        return;

    uint16_t base = cmtCtrl->base;               // Configurable cassette-8255 window base (default 0xE000).
    int block = base / MEMORY_BLOCK_SIZE;
    uint32_t p = cpu->_membankPtr[block];
    uint8_t type = p >> 24;
    uint16_t bank = (p >> 16) & 0xFF;

    // "The 8255 window is present here" is true both when the paging just mapped it raw (PHYSICAL_HW) AND when we
    // already overlaid it (RAM bank0 + our memio) - the latter matters so a second CMT_sync (e.g. MZ700_Reset then
    // CMT_Reset) does NOT mistake our own overlay for paged RAM and tear it down. Anything else (hiDRAM RAM bank1,
    // TZFS all-RAM bankN, ROM) is genuinely paged away, so drop the overlay.
    bool ourOverlay = (type == MEMBANK_TYPE_RAM && bank == MZ700_MEMBANK_0 && MEMIO_BIT_TEST(cpu, base));
    if (ourOverlay)
        return;  // Overlay already in place (e.g. a double-call MZ700_Reset -> CMT_Reset) - leave it, avoid re-work.

    if (type == MEMBANK_TYPE_PHYSICAL_HW)
    {
        // The 8255 window is present raw -> overlay it: re-type to RAM+memio so CMT_MemIO can intercept the cassette
        // bits (E002 read = RDATA, E003 write = M-ON/WDATA) and pass everything else through to the real 8255/8253.
        cpu->_membankPtr[block] = (MEMBANK_TYPE_RAM << 24) | (MZ700_MEMBANK_0 << 16) | (block * MEMORY_BLOCK_SIZE);
        for (int i = 0; i < MEMORY_BLOCK_SIZE; i++)
            MEMIO_SET(cpu, (uint16_t) (base + i), (t_MemoryFunc) CMT_MemIO);
    }
    else if (MEMIO_BIT_TEST(cpu, base))
    {
        // Paged to RAM(bank!=0) / ROM and we still hold a live overlay -> drop it so plain memory access works (the
        // block type is left as the paging set it). Guarded so a no-op sync doesn't walk the 512 addresses needlessly.
        for (int i = 0; i < MEMORY_BLOCK_SIZE; i++)
            MEMIO_BIT_CLR(cpu, (uint16_t) (base + i));
    }
}

// Revert our overlay to the underlying 8255 (PHYSICAL_HW) mapping BEFORE the paging saves the block (MZ-700 hiDRAM /
// inhibit save loops), so it captures the real 8255 window rather than our RAM+memio overlay. Only acts while we own
// the block (RAM+memio); if it has already been paged to RAM/ROM it is left untouched. No-op if not installed.
void CMT_unoverlay(t_Z80CPU *cpu)
{
    if (cmtCtrl == NULL || !cmtCtrl->hooked || cmtCtrl->family != CMT_FAMILY_SIMPLE)
        return;

    uint16_t base = cmtCtrl->base;               // Configurable cassette-8255 window base (default 0xE000).
    int block = base / MEMORY_BLOCK_SIZE;
    if ((cpu->_membankPtr[block] >> 24) == MEMBANK_TYPE_RAM && MEMIO_BIT_TEST(cpu, base))
    {
        cpu->_membankPtr[block] = cmtCtrl->savedBlockPtr;  // Underlying 8255 window captured at hook time.
        for (int i = 0; i < MEMORY_BLOCK_SIZE; i++)
            MEMIO_BIT_CLR(cpu, (uint16_t) (base + i));
    }
}

// -----------------------------------------------------------------------------------------------
// Interface: Virtual Cassette (CMT) unit.
// Description: Emulates a physical cassette deck at the waveform level. A queue of MZF files is fed,
//              one at a time, onto the machine's cassette read-data line while the motor is enabled;
//              the write-data line is sampled to record new files back to the SD card.
// -----------------------------------------------------------------------------------------------

// Capture the ordered tape queue from the interface's ifParam[] file list. Note: the config parser
// already drops disabled/empty entries and compacts the array, so ifParam[i] is the i'th ENABLED file
// and its index == the play order on the virtual tape.
static void CMT_captureQueue(t_drvIFConfig *config)
{
    cmtCtrl->queueCount = 0;
    for (int i = 0; i < config->ifParamCount && cmtCtrl->queueCount < CMT_MAX_QUEUE; i++)
    {
        if (config->ifParam[i].file != NULL && strlen(config->ifParam[i].file) > 0)
        {
            // Copy into our owned 2D storage (not a config pointer) so the queue survives config lifetime and can be
            // edited live from the web GUI.
            strncpy(cmtCtrl->queue[cmtCtrl->queueCount], config->ifParam[i].file, CMT_QUEUE_NAME_LEN - 1);
            cmtCtrl->queue[cmtCtrl->queueCount][CMT_QUEUE_NAME_LEN - 1] = '\0';
            cmtCtrl->queueCount++;
        }
    }
}

// Method to initialise the virtual CMT interface.
uint8_t CMT_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // The CMT is a virtual device (it may still pass through to a real deck in Real mode), so - like the
    // QD interface - do not reject on config->isPhysical.

    // First instance, allocate memory. Only one CMT unit is supported.
    if (cmtCtrl == NULL)
    {
        cmtCtrl = (t_CMT *) calloc(1, sizeof(t_CMT));
        if (!cmtCtrl)
        {
            debugf("Failed to allocate memory for the CMT control structure\r\n");
            return (0);
        }
    }

    // Default state: virtual deck, stopped, motor off. The family is chosen by the active machine driver via the
    // CMT_requestedFamily hint (SIMPLE for MZ-700-class memory-mapped decks; CONTROLLED for the MZ-80B/2000/2200/2500
    // I/O-commanded decks). Simple installs a memory-mapped 8255 overlay (below); controlled is driven by the machine's
    // PPI handler delegating to CMT_ControlledIO, so it installs no memory hook.
    cmtCtrl->family = CMT_requestedFamily;
    cmtCtrl->ctrlVariant = CMT_requestedCtrlVariant;
    // NB: leave ctrlPortA/ctrlPrevA at the calloc 0. For the MZ-2000 active-low dialect this means the monitor's early
    // multi-bit init writes (e.g. 0x10) do NOT register as commands (no bit was previously high, so no falling edge);
    // the real 0xFF idle the monitor then writes establishes the baseline, after which single-bit lows are detected.

    // Select the playback pulse timing for the family: MZ-700 1200-baud (simple) vs MZ-80B/2000 ~1800-baud (controlled).
    if (cmtCtrl->family == CMT_FAMILY_CONTROLLED)
    {
        cmtCtrl->pShortMark = CMT_CTRL_SHORT_MARK;   cmtCtrl->pShortSpace = CMT_CTRL_SHORT_SPACE;
        cmtCtrl->pLongMark  = CMT_CTRL_LONG_MARK;    cmtCtrl->pLongSpace  = CMT_CTRL_LONG_SPACE;
    }
    else
    {
        cmtCtrl->pShortMark = CMT_SHORT_MARK;        cmtCtrl->pShortSpace = CMT_SHORT_SPACE;
        cmtCtrl->pLongMark  = CMT_LONG_MARK;         cmtCtrl->pLongSpace  = CMT_LONG_SPACE;
    }
    cmtCtrl->mode = CMT_MODE_VIRTUAL;
    cmtCtrl->transport = CMT_STOP;
    cmtCtrl->motorOn = false;
    cmtCtrl->pc3Prev = 0;
    cmtCtrl->bootMonPending = true;                // Arm the boot-M-ON latch (swallow the monitor's boot 8255 pulse).
    cmtInitPulseArm = false;                       // No mode word seen yet this life; the first one arms it.
    cmtCtrl->queueIdx = 0;
    cmtCtrl->resetUs = time_us_64();               // Start the post-reset load gate (skip the boot 8255 init pulse).
    cmtCtrl->requestQueue = &cpu->requestQueue;    // Inter-core SD I/O (Core 0 services loads/writes).
    cmtCtrl->responseQueue = &cpu->responseQueue;

    // Pre-allocate the playback and record buffers HERE (Core 0, config time) rather than lazily in
    // cmtRequestLoad / cmtRecordArm - those run on the Core-1 Z80 hotpath (via CMT_MemIO on an OUT to the
    // 8255), where a 64K malloc pulls the flash-resident allocator and takes the heap mutex for several
    // ms. On a machine whose DRAM is refreshed only by the Z80's own /RFSH that is a refresh pause, and it
    // showed as the ~5-8ms "Z80 SLOW SLICE" spikes at the first load / first record (2026-09-09). Allocated
    // once for the CMT's life; the lazy paths below keep their NULL-guards as a belt but never fire now.
    if (cmtCtrl->tapeBuf == NULL)
    {
        cmtCtrl->tapeBuf = (uint8_t *) malloc(CMT_TAPEBUF_MAX);
        cmtCtrl->tapeBufMax = (cmtCtrl->tapeBuf != NULL) ? CMT_TAPEBUF_MAX : 0;
    }
    if (cmtCtrl->recBuf == NULL)
    {
        cmtCtrl->recBuf = (uint8_t *) malloc(CMT_TAPEBUF_MAX);
        cmtCtrl->recBufMax = (cmtCtrl->recBuf != NULL) ? CMT_TAPEBUF_MAX : 0;
    }

    // Capture the GUI-configured tape queue (ordered list of MZF files).
    CMT_captureQueue(config);
    debugf("CMT: initialised, %d file(s) queued, mode=%s family=%s\r\n", cmtCtrl->queueCount,
           cmtCtrl->mode == CMT_MODE_VIRTUAL ? "VIRTUAL" : "REAL",
           cmtCtrl->family == CMT_FAMILY_CONTROLLED ? "CONTROLLED" : "SIMPLE");

    // Install the cassette hooks. The simple-family 8255 is memory-mapped inside a PHYSICAL_HW block, so to
    // intercept it via memioPtr WITHOUT touching the tuned physical hotpath we RE-TYPE the whole 512-byte block
    // (E000-E1FF) to RAM - which already consults memioPtr - and install this handler across every address in it.
    // Non-cassette registers (keyboard E000/E001, 8253 E004-E007, joystick E008, and the 16-byte mirrors) are
    // passed straight through to the real chip via Z80CPU_read/writePhysicalMem; only Port C's cassette bits are
    // superimposed/snooped. (Controlled family, Phase 5: ioPtr on E0-E3, which is already memio-routed.)
    if (!cmtCtrl->hooked && cmtCtrl->family == CMT_FAMILY_SIMPLE)
    {
        // Base address of the cassette 8255 window. Default 0xE000 (MZ-700/80K/80A/800/1500), but CONFIGURABLE via the
        // interface's JSON "addrmap" / Web GUI, so an experimenter persona (OpenZ80) can relocate the deck anywhere in
        // memory. Convention matches the relocatable I/O cards: the chosen base is the addrMap entry's DEST address
        // (dstAddr), with srcAddr = the card default - we accept either (or the built-in default if no map is given).
        // The whole 512-byte block containing this address is retyped RAM+memio and CMT_MemIO decodes the register from
        // the low nibble (the 8255 mirrors every 16 bytes across the block), so any placement works; we snap to the
        // block base for the overlay bookkeeping.
        uint16_t reqBase = CMT_S_BASE;
        if (config->addrMapCount > 0 && config->addrMap != NULL)
        {
            if (config->addrMap[0].dstAddr != 0)      reqBase = config->addrMap[0].dstAddr;
            else if (config->addrMap[0].srcAddr != 0) reqBase = config->addrMap[0].srcAddr;
        }
        int block = reqBase / MEMORY_BLOCK_SIZE;
        cmtCtrl->base = (uint16_t) (block * MEMORY_BLOCK_SIZE);  // Block-aligned window base actually overlaid.
        cmtCtrl->savedBlockPtr = cpu->_membankPtr[block];  // Underlying 8255 (PHYSICAL_HW) mapping to overlay/restore.
        cmtCtrl->hooked = true;
        CMT_sync(cpu);  // Overlay the 8255 window as RAM+memio; kept in sync with the paging by CMT_sync thereafter.
        debugf("CMT: hooked 8255 window at %04X (block %d, %d addrs)\r\n", (unsigned) cmtCtrl->base, block, MEMORY_BLOCK_SIZE);
    }

    // Report CMT presence to the host (ESP32 INF) so the web GUI shows the CMT menu — but only when this interface
    // is VIRTUAL. In physical mode the tape is changed in the real deck, so the virtual queue menu has no function.
    if (!config->isPhysical)
        cpu->cmtActive = true;

    result = 1;
    return (result);
}

// Reset handler - re-assert the stopped/virtual initial state (media stays queued; the tape position is PRESERVED - a
// machine reset stops the deck but does not move the tape, so the next LOAD reads the next queued file, not queue[0]).
uint8_t CMT_Reset(t_Z80CPU *cpu)
{
    if (cmtCtrl != NULL)
    {
        // Transport / motor. NOTE: queueIdx is deliberately NOT reset here - see the function header.
        cmtCtrl->transport = CMT_STOP;
        cmtCtrl->motorOn = false;
        cmtCtrl->pc3Prev = 0;
        cmtCtrl->bootMonPending = true;   // Re-arm the boot-M-ON latch: the next M-ON edge is the boot 8255 init pulse.
        cmtInitPulseArm = false;          // Stale arm from before the reset must not swallow a post-reset load pulse.
        cmtCtrl->resetUs = time_us_64();  // Re-arm the post-reset load gate so the boot 8255 init can't restage a tape.

        // Fully tear down any in-flight playback and record state - otherwise a stream left active/locked (or a
        // half-decoded SAVE) persists across the reset and corrupts the next boot.
        cmtCtrl->streamActive = false;
        cmtCtrl->loadPending = false;
        cmtCtrl->tapeLen = 0;
        cmtCtrl->locked = false;
        cmtCtrl->level = 0;
        cmtCtrl->phase = CP_IDLE;
        cmtCtrl->lastReadUs = 0;
        cmtCtrl->recording = false;
        cmtCtrl->recPrevW = 0;
        cmtCtrl->recLastEdgeUs = 0;

        // Controlled family: clear the Port A / Port C shadows so a reset can't leave a stale transport command latched.
        // Both dialects reset to 0 (see CMT_Init: for the MZ-2000 active-low dialect this avoids the early multi-bit
        // init write registering as a flurry of commands; the monitor's 0xFF idle re-establishes the baseline).
        cmtCtrl->ctrlPortA = 0;
        cmtCtrl->ctrlPrevA = 0;
        cmtCtrl->ctrlPortC = 0;
        cmtCtrl->ctrlPrevC = 0;
        cmtCtrl->ffAdvanced = false;

        // Re-sync the 8255 memio overlay to the (just-reset) memory map (cold path, not the hotpath): the MZ-700 reset
        // restores the E000 window to the 8255, so CMT_sync re-overlays it.
        CMT_sync(cpu);
    }
    return (1);
}

// Poll handler - runs on the core-0/management path. Drains inter-core SD completions (context-matched)
// and, in later phases, advances the streaming waveform cursor / record decoder against the wall clock.
uint8_t __func_in_RAM(CMT_PollCB)(t_Z80CPU *cpu)
{
    if (cmtCtrl == NULL || cmtCtrl->responseQueue == NULL)
        return (0);

    // Drain inter-core completions. Scan at most the queue's current depth: foreign-context messages (another
    // driver's) are put back - preserving their relative order - and the scan CONTINUES so our own completion is
    // found wherever it sits. "Put back one foreign and stop" deadlocked when two drivers each had a message
    // queued in adversarial order: every poll cycle each popped the OTHER's, put it back and stopped, restoring
    // the identical order for the next cycle - neither response was ever processed (2026-09-09).
    t_CoreMsg resp;
    for (uint pending = queue_get_level(cmtCtrl->responseQueue); pending > 0; pending--)
    {
        if (!queue_try_remove(cmtCtrl->responseQueue, &resp))
            break;
        if (resp.context != (void *) cmtCtrl)
        {
            queue_add_blocking(cmtCtrl->responseQueue, &resp);
            continue;
        }
        if (resp.type == MSG_LOAD_COMPLETE)
        {
            cmtCtrl->loadPending = false;
            // MZF files fit the Z80 address space (<= ~48K), so every tape fits the 64K tapeBuf and ESP_readFile never
            // reallocates it (it grows ONLY when a file is larger than the buffer - see ESP_readFile_), so cmtCtrl->tapeBuf
            // stays valid across loads. The upper bound guards a pathological oversized file (couldn't be a real tape).
            if (resp.response.success && (int) resp.response.size >= CMT_MZF_HEADER &&
                (int) resp.response.size <= cmtCtrl->tapeBufMax)
            {
                // Drop a load that lands after a switch to REAL - the real deck owns the transport now, and a
                // stream must not sit armed waiting for the next switch back to virtual.
                if (cmtCtrl->mode == CMT_MODE_VIRTUAL)
                {
                    cmtCtrl->tapeLen = (int) resp.response.size;
                    cmtStartStream();  // Head at the header record; the read handler streams it out on the wall clock.
                }
            }
            else
            {
                debugf("CMT: load failed / too small (%d bytes)\r\n", (int) resp.response.size);
            }
        }
        // TODO Phase 3: MSG_WRITE_COMPLETE for a finished recording.
    }
    return (0);
}

// Serialise the live tape queue for the INF status payload sent up to the ESP32 web GUI. Format is a single line:
//   "<active>|<count>|<mode>|<file0>|<file1>|..."   (active = queueIdx, i.e. the tape the NEXT motor-on/LOAD will
// play; mode = deck mode, 0 virtual / 1 real, drives the actions-menu Virtual/Real toggle label).
// Kept compact and '|'-delimited so the ESP32 relays it verbatim and the browser splits it. Empty if no CMT.
void CMT_getQueueString(char *buf, size_t len)
{
    if (buf == NULL || len == 0)
        return;
    buf[0] = '\0';
    if (cmtCtrl == NULL)
        return;

    int n = snprintf(buf, len, "%d|%d|%d", cmtCtrl->queueIdx, cmtCtrl->queueCount, (int) cmtCtrl->mode);
    for (int i = 0; i < cmtCtrl->queueCount && n > 0 && (size_t) n < len; i++)
        n += snprintf(buf + n, len - (size_t) n, "|%s", cmtCtrl->queue[i]);
}

// Switch the deck between VIRTUAL (overlay/suppress) and REAL (pure passthrough) at runtime - the web GUI
// actions-menu toggle. Runs on Core 1 with the CPU held (via CMT_QUEUE_CHANGE) so it can't race the hot paths.
// The tape queue and head position are preserved so switching back resumes where the virtual tape was left.
static void cmtSetMode(enum t_CMTMode newMode)
{
    if (cmtCtrl == NULL || cmtCtrl->mode == newMode)
        return;
    cmtCtrl->mode = newMode;

    // Park the virtual deck: tear down any in-flight playback/record state so a live stream doesn't resume when
    // the mode flips back, and the real deck takes over from a clean transport. Mirrors the CMT_Reset teardown
    // (queueIdx deliberately preserved - the virtual tape position survives, like a tape left in a real deck).
    cmtCtrl->transport = CMT_STOP;
    cmtCtrl->motorOn = false;
    cmtCtrl->pc3Prev = 0;
    cmtCtrl->streamActive = false;
    cmtCtrl->tapeLen = 0;
    cmtCtrl->locked = false;
    cmtCtrl->level = 0;
    cmtCtrl->phase = CP_IDLE;
    cmtCtrl->lastReadUs = 0;
    cmtCtrl->recording = false;
    cmtCtrl->recPrevW = 0;
    cmtCtrl->recLastEdgeUs = 0;
    cmtCtrl->ctrlPortA = 0;
    cmtCtrl->ctrlPrevA = 0;
    cmtCtrl->ctrlPortC = 0;
    cmtCtrl->ctrlPrevC = 0;
    cmtCtrl->ffAdvanced = false;
    cmtCtrl->resetUs = time_us_64();  // Re-arm the post-switch load gate so a leftover M-ON pulse can't stage a tape.

    debugf("CMT: deck mode -> %s\r\n", newMode == CMT_MODE_REAL ? "REAL" : "VIRTUAL");
}

// Mutate the tape queue / deck mode - runs on Core 1 (via CMT_QUEUE_CHANGE, CPU held) so it can't race
// CMT_PollCB / CMT_MemIO. param: "A:<file>" append a tape, "D:<idx>" delete a tape, "S:<idx>" seek (make idx
// the next-to-play tape), "M:<0|1>" set deck mode (0 = virtual, 1 = real).
static void cmtQueueChange(const char *param)
{
    if (cmtCtrl == NULL || param == NULL || param[0] == '\0' || param[1] != ':')
        return;
    char op = param[0];
    const char *arg = param + 2;

    if (op == 'A')
    {
        if (arg[0] == '\0' || cmtCtrl->queueCount >= CMT_MAX_QUEUE)
            return;
        strncpy(cmtCtrl->queue[cmtCtrl->queueCount], arg, CMT_QUEUE_NAME_LEN - 1);
        cmtCtrl->queue[cmtCtrl->queueCount][CMT_QUEUE_NAME_LEN - 1] = '\0';
        cmtCtrl->queueCount++;
        debugf("CMT: queue add '%s' (%d tapes)\r\n", arg, cmtCtrl->queueCount);
    }
    else if (op == 'D')
    {
        int idx = atoi(arg);
        if (idx < 0 || idx >= cmtCtrl->queueCount)
            return;
        for (int i = idx; i < cmtCtrl->queueCount - 1; i++)  // Shift the tail down over the deleted slot.
            strncpy(cmtCtrl->queue[i], cmtCtrl->queue[i + 1], CMT_QUEUE_NAME_LEN);
        cmtCtrl->queueCount--;
        cmtCtrl->queue[cmtCtrl->queueCount][0] = '\0';
        if (cmtCtrl->queueIdx > idx || cmtCtrl->queueIdx >= cmtCtrl->queueCount)  // Keep the head valid / pointing sanely.
            cmtCtrl->queueIdx = (cmtCtrl->queueCount > 0) ? (cmtCtrl->queueIdx > 0 ? cmtCtrl->queueIdx - 1 : 0) : 0;
        debugf("CMT: queue delete [%d] (%d tapes)\r\n", idx, cmtCtrl->queueCount);
    }
    else if (op == 'S')
    {
        int idx = atoi(arg);
        if (idx < 0 || idx >= cmtCtrl->queueCount)
            return;
        cmtCtrl->queueIdx = idx;  // "Seek": the next motor-on/LOAD plays this tape.
        debugf("CMT: queue seek -> [%d] '%s'\r\n", idx, cmtCtrl->queue[idx]);
    }
    else if (op == 'M')
    {
        // Virtual <-> Real deck toggle from the web GUI actions menu.
        cmtSetMode(arg[0] == '1' ? CMT_MODE_REAL : CMT_MODE_VIRTUAL);
    }
}

// Task processor - external events (e.g. media/queue change, Virtual<->Real toggle from the web GUI).
uint8_t CMT_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    switch (task)
    {
    case CMT_QUEUE_CHANGE:  // Web GUI live tape-queue edit (add/delete/seek) or Virtual<->Real deck toggle ("M:<n>").
        cmtQueueChange(param);
        break;

    default:
        result = 1;
        break;
    }
    return (result);
}

// Simple-family memio handler covering the whole retyped 8255 block (E000-E1FF). Every non-cassette register is
// a straight physical passthrough; only Port C (reg 0x02 read / control BSR 0x03 write) carries cassette bits:
//  - Read  Port C : real physical read, then superimpose virtual RDATA (PC5) + motor sense (PC4) in Virtual mode.
//  - Write control: snoop the M-ON (PC3, motor edge-toggle) and WDATA (PC1) BSR bits; pass through to hardware
//                   EXCEPT suppress the M-ON write in Virtual mode so the real deck never spins.
uint8_t __func_in_RAM(CMT_MemIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint16_t reg = addr & 0x0F;  // Register within the mirrored 16-byte 8255/8253 window.

    if (read)
    {
        uint8_t real = Z80CPU_readPhysicalMem(cpu, addr);  // Real hardware (VBLK PC7 / 556 PC6 / keyboard / PIT preserved).
        if (reg == CMT_S_REGC && cmtCtrl->mode == CMT_MODE_VIRTUAL)
        {
            uint8_t rd = cmtReadDataLevel();
            real &= ~(CMT_PC5_RDATA | CMT_PC4_MOTOR);           // Overlay only the two cassette input bits.
            real |= rd ? CMT_PC5_RDATA : 0;                     // Virtual read-data.
            real |= cmtCtrl->motorOn ? CMT_PC4_MOTOR : 0;       // Virtual motor / PLAY sense.
        }
        return real;
    }

    // Write path. The 8255 control port is a Bit-Set/Reset command ONLY when bit7=0 (format: 0 x x x b b b s, bbb =
    // Port-C bit, s = set/reset). When bit7=1 it is a MODE word configuring the port directions (written e.g. during
    // the monitor's power-on/reset 8255 init) - that is not a cassette action and must NOT be decoded as a bit op, or
    // its bit pattern spuriously toggles the motor / triggers record. Mode words simply pass through to the real chip.
    if (reg == CMT_S_CTRL && (data & 0x80) != 0)
    {
        // 8255 MODE word: the chip clears EVERY Port C output on a mode set, so the real PC3 drops to 0 - mirror
        // that in pc3Prev or the init's following 07H (a genuine rising edge on the chip) is missed as "already
        // high" whenever the monitor re-inits. Arm the init-pulse one-shot (see cmtInitPulseArm above).
        cmtCtrl->pc3Prev = 0;
        cmtInitPulseArm = true;
    }
    else if (reg == CMT_S_CTRL)
    {
        // One-shot: only the control write DIRECTLY after a mode word can be the init's blind M-ON pulse. @MGON's
        // genuine load pulse writes 06H (clear, consumes the arm harmlessly) then 07H (the edge) - always passes.
        bool initPulse = cmtInitPulseArm;
        cmtInitPulseArm = false;

        uint8_t bitNum = (data >> 1) & 0x07;
        uint8_t bitVal = data & 0x01;
        if (bitNum == CMT_PC3_MON)  // M-ON: virtual motor flip-flop toggles on a 0->1 edge.
        {
            // Swallow the monitor's 8255 init pulse (mode 8AH then LD (E003),07 -> PC3=1) so it can't leave the
            // motor stuck ON - then a real LOAD, finding the motor already on, would never generate a fresh edge
            // and nothing loads. Guards, in order:
            //   1. init-pulse one-shot - a PC3 set directly after a MODE word is the init's blind M-ON edge
            //      (1Z-013A QMODE / SA-1510 ?MODE / 1Z-013B @INI55 all write "8AH then 07H" back-to-back, so the
            //      07H reaching the overlay means the 8AH did too one instruction earlier). This catches the boot
            //      init pulse DETERMINISTICALLY regardless of when it lands - it superseded the old time gate that
            //      failed on the MZ-800's >1s slow-SPI boot (2026-09-07).
            //   2. past-gate = real user action: any PC3 edge well after boot is a genuine LOAD, so toggle - AND
            //      void any stale bootMonPending. The latch is only reliable when the boot init pulse actually
            //      reaches the overlay; if the overlay is installed AFTER the monitor's boot init (as on pZ80sim,
            //      where core0 wires the CMT window after the boot init has already run) the latch is never
            //      consumed and, left armed, would swallow the user's first real LOAD edge - a silent hang
            //      indistinguishable from the bugs above (2026-09-09). Clearing it here makes it self-heal.
            //   3. bootMonPending - belt for an early (in-gate) non-init edge that guard 1 didn't catch.
            if (bitVal == 1 && cmtCtrl->pc3Prev == 0)
            {
                if (initPulse)
                    cmtCtrl->bootMonPending = false;                                  // Init pulse - consume, don't toggle.
                else if ((time_us_64() - cmtCtrl->resetUs) > CMT_LOAD_GATE_US)
                {
                    cmtCtrl->bootMonPending = false;                                  // Void any stale latch - this is a real LOAD.
                    cmtMotorToggle(cpu);
                }
                else if (cmtCtrl->bootMonPending)
                    cmtCtrl->bootMonPending = false;                                  // Early non-init edge - swallow once.
            }
            cmtCtrl->pc3Prev = bitVal;
            if (cmtCtrl->mode == CMT_MODE_VIRTUAL)
                return data;  // SUPPRESS: do not drive the real deck's motor line in Virtual mode.
        }
        else if (bitNum == CMT_PC1_WDATA && cmtCtrl->mode == CMT_MODE_VIRTUAL && cmtCtrl->motorOn)
        {
            // A SAVE is driving the write-data line. First WDATA write switches us from playback to record, then every
            // WDATA level feeds the shared recorder (edge classify -> byte decode).
            if (!cmtCtrl->recording)
                cmtRecordArm();
            cmtRecordWData(bitVal);
            // In Virtual mode we still fall through and pass WDATA to hardware (harmless - the real motor is off);
            // only M-ON is suppressed. (Nothing to return here.)
        }
    }
    Z80CPU_writePhysicalMem(cpu, addr, data);  // Passthrough: all non-cassette registers + non-suppressed control bits.
    return data;
}

// ===========================================================================================================
// Controlled family (MZ-80B / 2000 / 2200 / 2500)
// -----------------------------------------------------------------------------------------------------------
// The transport is COMMANDED via the machine's I/O 8255 (0xE0-E3): Port A = transport (motor/prep-FF/play/stop),
// Port C = WDATA/head-R-W/FF-REW/eject, Port B = read inputs (RDATA/tape-present/write-protect/break). Unlike the
// simple family (which infers everything from a memory-mapped motor toggle), here the software asks for play, stop,
// fast-wind and eject explicitly. The machine's PPI handler owns E0-E3 (for its BST/NST remap + LEDs) and DELEGATES
// the cassette bits to CMT_ControlledIO; we keep our own Port A / Port C shadows so the glue stays self-contained.
// Playback, record and the MZF engines are all shared with the simple family - only the port interpretation is new.
// ===========================================================================================================

// STOP the transport: finalise (or pause) an in-progress record, or park/advance a playback stream.
static void __func_in_RAM(cmtControlledStop)(t_Z80CPU *cpu)
{
    if (cmtCtrl->transport == CMT_STOP)
        return;
    cmtCtrl->motorOn = false;

    if (cmtCtrl->recording)
    {
        cmtCtrl->recording = false;
        // Controlled decks stream header+data in a single motor run, so STOP finalises the whole MZF. Guard the split
        // case anyway (RP_RESYNC = header captured, awaiting data) so an unusual sequence can still resume.
        if (cmtCtrl->recPhase == RP_RESYNC && cmtCtrl->recLen >= CMT_MZF_HEADER)
            debugf("CMT: record paused after header (%d bytes), awaiting data block\r\n", cmtCtrl->recLen);
        else
        {
            cmtRecFinalize();
            cmtCtrl->recPhase = RP_SYNC;
            cmtCtrl->recLen = 0;
        }
    }
    else if (cmtCtrl->streamActive)
    {
        // Advance-on-stop policy differs by dialect:
        if (cmtCtrl->ctrlVariant == CMT_CV_MZ2500)
        {
            // MZ-2500: the monitor STOPS the motor BETWEEN reading the header and the data (and/or does a PLAY-STOP-PLAY
            // kickstart before it reads at all) - it does NOT read a program in one motor run like the MZ-2000. So a STOP
            // while still in the HEADER phase (curRecord==0) is a MID-LOAD motor cycle, not end-of-program: PAUSE the
            // stream. Leave streamActive TRUE and the cursor exactly where it is (motorOn is already false above) so the
            // next PLAY RESUMES from here - it must NOT rewind (the machine would re-read the header) NOR advance (it
            // would skip to the next tape). curRecord only reaches 1 AFTER the whole header phase (both redundancy copies)
            // has streamed, so it is a reliable "data record reached" flag: a STOP then means the program was read ->
            // advance the queue. (A parked stream also idles safely if the machine never resumes.)
            if (cmtCtrl->curRecord == 1)
                cmtFinishStream();
            // else: pause - nothing to do (stream + cursor preserved, motor already stopped).
        }
        else
        {
            //  MZ-2000 (sequential/linear): the tape always moves FORWARD, so ANY stop during a read advances the queue -
            //    including a FAILED/rejected load (wrap to the boot binary, LOAD from BASIC, error+stop before the data).
            //    It reads a program in a SINGLE motor run, so there is no mid-load stop to confuse with end-of-program.
            //  MZ-80B (intelligent): only a completed DATA read (curRecord==1) counts as "played past"; a header-only
            //    search read (curRecord==0) re-parks so the search can re-read / the FF-APSS latch can step the queue.
            bool advance = (cmtCtrl->ctrlVariant == CMT_CV_MZ2000) || (cmtCtrl->curRecord == 1);
            if (advance)
                cmtFinishStream();   // (only steps the queue for LINEAR machines - MZ-80B just cleans up here.)
            else
            {
                cmtCtrl->streamActive = false;
                cmtRewindCursor();
            }
        }
    }
    cmtCtrl->transport = CMT_STOP;
    debugf("CMT: STOP (controlled)\r\n");
}

// Begin (or re-affirm) playback of the currently-selected queue entry. Shared by both transport dialects.
static void __func_in_RAM(cmtControlledPlay)(void)
{
    if (cmtCtrl->transport == CMT_REC)
        return;  // a SAVE is in progress - don't clobber it.
    // A PLAY commits to reading the selected program, ending any FF/APSS reposition: re-arm so the NEXT reposition may
    // advance again (see the ffAdvanced note in cmtControlledPortC).
    cmtCtrl->ffAdvanced = false;
    cmtCtrl->motorOn    = true;
    cmtCtrl->transport  = CMT_PLAY;
    debugf("CMT: PLAY (controlled) -> queue[%d]\r\n", cmtCtrl->queueIdx);
    if (cmtCtrl->recording || cmtCtrl->loadPending || cmtCtrl->streamActive)
        return;
    if (cmtCtrl->tapeLen == 0)
        cmtRequestLoad();   // nothing staged -> async-load the queued file (the stream starts on completion).
    else
        cmtStartStream();   // tape staged but PARKED (a prior STOP mid-read rewound the cursor) -> restart the stream.
}

// Step the virtual queue by one program (dir +1 = next, -1 = previous), collapsing the monitor's repeated FF pulses
// (used to cross a long inter-program gap) into ONE step via ffAdvanced. Only when the deck is stopped; a mid-stream
// FF is a within-program gap/duplicate skip and must not touch the queue (see cmtControlledPortC). Shared by both.
static void __func_in_RAM(cmtControlledQueueStep)(int dir)
{
    if (cmtCtrl->streamActive)
    {
        // Mid-stream: a within-program reposition, leave the queue + stream alone. BUT a FORWARD wind is the monitor
        // skipping the redundant 2nd copy of the CURRENT block after reading the first (a LOAD reads one copy then winds
        // past the other; VERIFY reads both copies and does NOT wind here, so it plays out). Drop the pending 2nd copy.
        if (dir > 0)
            cmtCtrl->streamCopy = 1;
        return;
    }
    if (cmtCtrl->ffAdvanced)
        return;  // already stepped once this reposition.
    if (cmtCtrl->queueCount > 0)
        cmtCtrl->queueIdx = (cmtCtrl->queueIdx + dir + cmtCtrl->queueCount) % cmtCtrl->queueCount;
    cmtCtrl->tapeLen    = 0;  // re-stage the newly-selected tape on the next PLAY.
    cmtCtrl->ffAdvanced = true;
    cmtCtrl->transport  = dir > 0 ? CMT_FF : CMT_REW;
    debugf("CMT: %s (controlled) -> queue[%d] (next program)\r\n", dir > 0 ? "FF/APSS" : "REW/APSS", cmtCtrl->queueIdx);
}

// MZ-80B transport dialect: ACTIVE-HIGH Port A pulses. PLAY = PA2 rising, STOP = PA3 rising (PA0 reel-motor is not set
// for normal play). Queue stepping is driven from the PC5 FF/REW latch in cmtControlledPortC, not here.
static void __func_in_RAM(cmtControlledTransportMZ80B)(t_Z80CPU *cpu)
{
    uint8_t a     = cmtCtrl->ctrlPortA;
    uint8_t prevA = cmtCtrl->ctrlPrevA;
    cmtCtrl->ctrlPrevA = a;

    if ((a & CMT_C_PA3_STOP) && !(prevA & CMT_C_PA3_STOP))   // STOP (PA3 rising).
    {
        cmtControlledStop(cpu);
        return;
    }
    if ((a & CMT_C_PA2_PLAY) && !(prevA & CMT_C_PA2_PLAY))   // PLAY (PA2 rising).
        cmtControlledPlay();
}

// MZ-2000 transport dialect: ACTIVE-LOW Port A pulses (idle 0xFF, command = pull a bit low). PA2=play, PA3=stop,
// PA1=FF, PA0=REW, PA7=APSS "search next program" (pulsed low before FF/REW to make the wind a PROGRAM search). So a
// stopped FF/REW steps the virtual queue; a mid-stream FF is a within-program skip (handled by cmtControlledQueueStep).
static void __func_in_RAM(cmtControlledTransportMZ2000)(t_Z80CPU *cpu)
{
    (void) cpu;
    uint8_t a     = cmtCtrl->ctrlPortA;
    uint8_t prevA = cmtCtrl->ctrlPrevA;
    cmtCtrl->ctrlPrevA = a;

    // Falling edge (1->0) = command asserted (active-low).
    #define CMT_FELL(bit) (!(a & (bit)) && (prevA & (bit)))

    if (CMT_FELL(CMT_C_PA3_STOP))       // PA3 low: STOP.
    {
        cmtControlledStop(cpu);
        return;
    }
    if (CMT_FELL(CMT_C_PA2_PLAY))       // PA2 low: PLAY (commits to the selected program; loads/restarts the stream).
        cmtControlledPlay();

    // FF (PA1) / REW (PA0) / APSS (PA7): the MZ-2000 reads programs SEQUENTIALLY. The virtual queue advances on each
    // LOAD COMPLETION (cmtFinishStream), which already models the tape moving forward past the program just read. The
    // monitor's FF/REW/APSS wind is the PHYSICAL equivalent of that same forward motion, so it must NOT also step the
    // queue - doing both double-advances (skips a program) and mis-wraps at the tape end. Just reflect transport state.
    if (CMT_FELL(CMT_C_PA1_FF) || CMT_FELL(0x80))
    {
        cmtCtrl->transport = CMT_FF;
        // A mid-stream forward wind is the monitor skipping the redundant 2nd copy of the CURRENT block after reading
        // the first (a LOAD reads one copy then winds past the other). Drop the pending 2nd copy. VERIFY reads both
        // copies and does NOT wind here, so it plays out.
        if (cmtCtrl->streamActive)
            cmtCtrl->streamCopy = 1;
    }
    if (CMT_FELL(CMT_C_PA0_MOTOR))
        cmtCtrl->transport = CMT_REW;

    #undef CMT_FELL
}

// Dispatch to the machine's transport dialect. The MZ-2500 shares the MZ-2000's active-low PA0-3 transport (its extra
// APSS bits PA5-7 and PA4=VID are harmlessly ignored here - the linear-tape queue steps on load completion, not on FF).
static void __func_in_RAM(cmtControlledTransport)(t_Z80CPU *cpu)
{
    if (cmtCtrl->ctrlVariant == CMT_CV_MZ2000 || cmtCtrl->ctrlVariant == CMT_CV_MZ2500)
        cmtControlledTransportMZ2000(cpu);
    else
        cmtControlledTransportMZ80B(cpu);
}

// Interpret a resolved Port C value (WDATA / head R-W / FF-REW / eject). Called for both direct Port C writes and
// BSR bit-set/reset writes (CMT_ControlledIO resolves the BSR into a full Port C value first).
static void __func_in_RAM(cmtControlledPortC)(t_Z80CPU *cpu, uint8_t c)
{
    uint8_t prev = cmtCtrl->ctrlPrevC;
    cmtCtrl->ctrlPortC = c;

    // Eject (PC4, active LOW): on the 1->0 falling edge, a SOFTWARE EJECT removes the "cassette" - CLEAR THE WHOLE
    // QUEUE. The drawer is modelled as staying closed; the user re-populates the queue from the web GUI. (We do not
    // model an open drawer / no-tape-present beyond this.)
    if (!(c & CMT_C_PC4_EJECT) && (prev & CMT_C_PC4_EJECT))
    {
        debugf("CMT: EJECT (controlled) - clearing the tape queue (%d tapes)\r\n", cmtCtrl->queueCount);
        cmtCtrl->transport    = CMT_EJECT;
        cmtCtrl->motorOn      = false;
        cmtCtrl->streamActive = false;
        cmtCtrl->tapeLen      = 0;
        cmtCtrl->queueCount   = 0;  // drop every queued tape.
        cmtCtrl->queueIdx     = 0;
    }

    // MZ-80B ONLY: FF/REW is engaged via the PC5 latch, with direction from PA1 (prepare-FF). FF = forward program
    // search (steps the queue on a stopped deck; a mid-stream FF is the header->data gap skip - see cmtControlledQueueStep).
    // REW just rewinds the current tape (no queue change). The MZ-2000 drives FF/REW on Port A instead (its PC5 is
    // "Block FF/REW/STOP"), so this latch is not used there.
    if (cmtCtrl->ctrlVariant == CMT_CV_MZ80B && (c & CMT_C_PC5_FFREW) && !(prev & CMT_C_PC5_FFREW))
    {
        if (cmtCtrl->ctrlPortA & CMT_C_PA1_FF)   // FF direction.
            cmtControlledQueueStep(+1);
        else
        {
            cmtCtrl->transport = CMT_REW;
            debugf("CMT: REW (controlled, queue stays at %d)\r\n", cmtCtrl->queueIdx);
        }
    }

    // WDATA (PC7) capture: while the head is in WRITE mode (PC6 low) and the motor is running, every PC7 level feeds
    // the shared recorder. The first such write promotes the transport to REC (cancels any speculative playback).
    if (cmtCtrl->mode == CMT_MODE_VIRTUAL && cmtCtrl->motorOn && !(c & CMT_C_PC6_HEADRW))
    {
        if (!cmtCtrl->recording)
        {
            cmtRecordArm();
            debugf("CMT: REC (controlled) -> queue[%d]\r\n", cmtCtrl->queueIdx);
        }
        cmtCtrl->transport = CMT_REC;
        cmtRecordWData((c & CMT_C_PC7_WDATA) ? 1 : 0);
    }

    cmtCtrl->ctrlPrevC = c;
}

// True when a controlled-family cassette is active AND in VIRTUAL mode - i.e. the machine's PPI handler should hold the
// real cassette transport idle (a virtual tape must not drive/erase a tape physically in the deck). False if there is
// no CMT, it is the simple family, or it is in REAL (passthrough) mode.
bool __func_in_RAM(CMT_ControlledVirtualActive)(void)
{
    return cmtCtrl != NULL && cmtCtrl->family == CMT_FAMILY_CONTROLLED && cmtCtrl->mode == CMT_MODE_VIRTUAL;
}

// Controlled-family cassette I/O entry point. The machine's PPI handler calls this for every E0-E3 access AFTER it
// has resolved (and early-returned on) its own PC1(NST)/PC3(BST) memory-remap bits, so we never see or touch those.
// Inert unless the active family is CMT_FAMILY_CONTROLLED, so it is safe to call unconditionally.
uint8_t __func_in_RAM(CMT_ControlledIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (cmtCtrl == NULL || cmtCtrl->family != CMT_FAMILY_CONTROLLED)
        return data;

    uint8_t port = addr & 0x03;

    if (read)
    {
        // Only Port B (E1) carries cassette inputs; overlay them in Virtual mode, pass everything else through.
        if (port == 1 && cmtCtrl->mode == CMT_MODE_VIRTUAL)
        {
            uint8_t rd = cmtReadDataLevel();  // advances the wall-clock stream cursor (idles if no stream).
            data &= ~CMT_C_PB6_RDATA;
            data |= rd ? CMT_C_PB6_RDATA : 0;
            // Tape-present (PB5, L active): present (0) when a tape is queued and not ejected, else absent (1).
            if (cmtCtrl->queueCount > 0 && cmtCtrl->transport != CMT_EJECT)
                data &= ~CMT_C_PB5_TAPESET;
            else
                data |= CMT_C_PB5_TAPESET;
            // Write-enable (PB4) report so SAVE is permitted - polarity differs by machine:
            //   MZ-80B        : PB4 = write-protect pawl, L-active -> drive it HIGH to mean "not protected".
            //   MZ-2000/2500  : PB4 = "write/record enabled" (WREADY), L-active -> drive it LOW to mean "enabled".
            // (Confirmed from the MZ-2000 IPL: Port B "B4: L Write/Record enabled"; MOTW checks AND 10H -> Z = write OK.
            //  The MZ-2500 I/O map lists PB4 WREADY 0=writable identically.)
            if (cmtCtrl->ctrlVariant == CMT_CV_MZ2000 || cmtCtrl->ctrlVariant == CMT_CV_MZ2500)
                data &= ~CMT_C_PB4_WPROT;
            else
                data |= CMT_C_PB4_WPROT;
            // MZ-2500 ONLY: PB3 = TEND motor/run sense (L = recorder running, H = stopped). The monitor polls it to
            // confirm the deck is actually moving; report "running" whenever the virtual motor is on or a stream is
            // active, else "stopped". (The MZ-2000/80B don't read this bit here - its PB3 has a different meaning.)
            if (cmtCtrl->ctrlVariant == CMT_CV_MZ2500)
            {
                if (cmtCtrl->motorOn || cmtCtrl->streamActive)
                    data &= ~CMT_C_PB3_TEND;
                else
                    data |= CMT_C_PB3_TEND;
            }
        }
        return data;
    }

    // Writes: maintain the Port A / Port C shadows and drive the transport / record / seek logic.
    switch (port)
    {
        case 0:  // Port A direct write - transport command bits.
            cmtCtrl->ctrlPortA = data;
            cmtControlledTransport(cpu);
            break;

        case 2:  // Port C direct write.
            cmtControlledPortC(cpu, data);
            break;

        case 3:  // 8255 control word.
            if ((data & 0x80) == 0)
            {
                // BSR bit set/reset - targets a single Port C bit. Resolve into a full Port C value first.
                uint8_t bitNum = (data >> 1) & 0x07;
                uint8_t c = cmtCtrl->ctrlPortC;
                if (data & 0x01)
                    c |= (1 << bitNum);
                else
                    c &= ~(1 << bitNum);
                cmtControlledPortC(cpu, c);
            }
            else
            {
                // Mode-set word: the 8255 clears all Port C outputs. Mirror that in our shadow.
                cmtCtrl->ctrlPortC = 0;
                cmtCtrl->ctrlPrevC = 0;
            }
            break;

        // case 1: Port B is input-only; writes have no cassette effect.
    }
    return data;
}
