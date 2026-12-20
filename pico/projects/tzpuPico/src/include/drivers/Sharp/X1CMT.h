/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            X1CMT.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Virtual Cassette (CMT) unit for the Sharp X1 / X1 Turbo.
//                  Emulates the X1's cassette deck at the SAMPLE level. Unlike the Sharp MZ series - whose
//                  tapes are stored as structured MZF records and re-encoded into a SHARP-PWM waveform by
//                  CMT.c - the X1 world stores tapes as ".tap" files: a raw, constant-rate SAMPLED BITSTREAM
//                  of the cassette read line (1 bit per sample, MSB first). So this engine does not encode
//                  anything: it simply clocks that bitstream onto the X1's read-data line against the wall
//                  clock, and samples the write-data line back into the same format when recording.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write. Streaming .tap playback, sub-CPU transport, record.
//
// Notes:           X1 cassette hardware (Sharp_X1_IO_MAP.pdf, "PIA (8255)" + "Sub CPU (MSM80C49)"):
//
//                    0x1A01 8255 Port B (in)   bit1 = READ DATA   (cassette read data)
//                    0x1A02 8255 Port C (out)  bit0 = WRITE DATA  (cassette write data)
//                    0x1A03 8255 control       bit-set/reset (BSR) form is the usual way PC0 is driven
//                    0x1A00-0x1AFF             the 4 registers repeat every 4 ports (undecoded)
//
//                  The TRANSPORT is not wired to the main Z80 at all - it is commanded through the MSM80C49
//                  sub-CPU at 0x1900-0x19FF:
//                    write 0xE9 + 1 byte : cassette deck control
//                                          00 eject, 01 stop, 02 play, 03 FF, 04 REW,
//                                          05 APSS +1, 06 APSS -1, 0A record
//                    write 0xEA          : read deck status  -> next read returns the current control command
//                    write 0xEB          : read deck sensors -> next read returns bit2 WP (0 = writable),
//                                          bit1 SET (1 = cassette present), bit0 END (1 = tape end)
//
//                  .tap file format (t-tune / X millennium "tape_fmt.txt"):
//                    00H  4  "TAPE" identifier          (ABSENT in the headerless variant)
//                    04H 17  tape name (asciiz)
//                    15H  5  reserved
//                    1AH  1  write-protect notch (00 = writable, 10 = protected)
//                    1BH  1  record format (01 = constant-rate sampling)
//                    1CH  4  sampling frequency, Hz (u32 LE)
//                    20H  4  tape data size, BITS (u32 LE)
//                    24H  4  tape position, BITS (u32 LE)
//                    28H  ?  tape data - 1 bit per sample, MSB first, 1 = read line high
//                  Headerless variant: 00H 4 = sampling frequency (u32 LE), data from 04H.
//                  Real-world rates seen in the wild: 8000 (majority), 22050, 24000, 32000, 44100, 48000.
//                  Files run to several MB, so playback STREAMS from SD through a ring buffer rather than
//                  staging the whole tape in RAM (see X1CMT.c).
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

#ifndef X1CMT_H
#define X1CMT_H

#include "drivers/Sharp/MZ.h"

// Constants.
#define X1CMT_MAX_QUEUE       16    // Maximum tape files queued (the virtual tape).
#define X1CMT_QUEUE_NAME_LEN  112   // Max length of a queued .tap filename (matches MAX_IC_FILENAME_LEN).
#define X1CMT_RING_SIZE       65536 // Playback stream ring buffer (must be a multiple of X1CMT_CHUNK).
#define X1CMT_CHUNK           512   // SD read granularity (MSG_READ_SECTOR services exactly one sector).
#define X1CMT_MAX_INFLIGHT    8     // Chunk fetches allowed in flight at once (they complete in order).
// Playback speed auto-calibration. The X1 decodes a bit by sampling ONCE at a fixed delay after a rising
// edge (IPL 7298H = 665 T = 166us on a real 4MHz Z80), so the decoder is inherently sensitive to tape speed.
// Our emulated Z80 runs that tight DEC A/JP NZ loop SLOWER than real (~230us measured) even though the
// overall instruction mix averages ~5% fast. With the X1's 4000Hz short cycle lasting only 250us, a 230us
// delay leaves too little margin: the sample still reads the correct level, but the FOLLOWING sync poll
// lands past the cycle boundary and misses that rising edge, so the decoder skips cycles and reads ~27 bits
// where the tape holds 40. The 2000Hz bits (500us cycle) are unaffected - which is exactly the asymmetry
// seen on hardware. The fix is to play the tape slightly slow, exactly as a real deck with a slow motor
// would, so the short cycle comfortably exceeds our delay. Calibrated at runtime, so it tracks whatever
// speed this build/clock actually achieves rather than a hard-coded guess.
#define X1CMT_SHORT_CYCLE_US  250   // The X1's 4000Hz bit cell (measured on real .tap files). 2000Hz = 2x.
#define X1CMT_CAL_MIN_US      100   // Gaps below this are sync-loop polls, not the ROM's inter-bit delay.
#define X1CMT_CAL_MAX_US      600   // Gaps above this are a stall, not a delay - ignore for calibration.
#define X1CMT_CAL_SAMPLES     64    // Delays measured before committing to a speed (~32ms of leader).
#define X1CMT_CAL_HEADROOM_US 80
// Cell = CELL_NUM/CELL_DEN x the measured delay. The constraint is delay < cell < 2*delay, but the upper
// bound is really cell > delay + postSampleLatency, and that latency (the ~9 instructions between the ROM's
// sample and the first poll of the next sync) is emulator-dependent. Measured empirically: 1.6x loads a
// program, 1.37x does not - so the latency is far larger than the instruction count suggests. It is now
// measured directly (calPostMax) and reported, so this factor can be replaced by arithmetic once confirmed.    // Short cycle must exceed the LONGEST delay by this (poll + jitter).
#define X1CMT_CELL_NUM        16
#define X1CMT_CELL_DEN        10
// FF and REW WIND the tape at this multiple of play speed, exactly as a real deck does - the PROGRAM decides
// when to stop by issuing STOP after a measured interval. Flappy depends on it: after loading its PCG stage
// it winds BACK a few percent to re-read a section (confirmed by watching the same title in CSP - tape
// counter runs to 34%, then rewinds to 28%). Modelling REW as an instant jump to the start of the tape put
// the head nowhere near where the program expected, and the load failed every time. 16 = CSP vm/x1/x1.h
// DATAREC_FAST_FWD_SPEED / DATAREC_FAST_REW_SPEED.
#define X1CMT_FFREW_SPEED     16
// Bring-up scaffolding, both OFF by default. The bit capture dumps ~22 lines every time the deck stops, and
// the sub-CPU trace logs every command byte - invaluable while getting a tape to decode, pure noise once it
// does. Set either to 1 when bringing up a new machine or chasing a decode fault.
#define X1CMT_DEBUG_CAPTURE   0
#define X1CMT_DEBUG_SUBTRACE  0     // Number of sub-CPU events to log after each PLAY (0 = off).
#define X1CMT_CAP_TRIGGER_S   20    // Capture bits from this far into the tape - i.e. inside the main program
                                    // body, where the errors that break the load actually occur, rather than
                                    // in the leader where everything has always looked clean.
#define X1CMT_CAP_BITS        2200  // Bits captured for the decode dump (~1.1s of tape at 2000 bit/s).
#define X1CMT_CAP_GAP_US      100   // A Port B read after a gap this long is a post-delay SAMPLE, i.e. a bit.
#define X1CMT_PUMP_MASK       0x1F  // Service the SD refill on 1 read in N - see x1cmtReadLevel for why.

// Port map. The X1 partially decodes both windows, so the whole 256-byte range of each is hooked and the
// register is taken from the low bits (sub-CPU: any address; 8255: addr & 3).
#define X1CMT_SUB_BASE        0x1900  // MSM80C49 sub-CPU command/data port (mirrors through 0x19FF).
#define X1CMT_SUB_TOP         0x19FF
#define X1CMT_PIO_BASE        0x1A00  // Main 8255 PPI (mirrors every 4 ports through 0x1AFF).
#define X1CMT_PIO_TOP         0x1AFF
#define X1CMT_PB0_BREAK       0x01    // Port B bit0 (in)  = -BREAK (0 = the sub-CPU is reporting BREAK).
#define X1CMT_PB1_RDATA       0x02    // Port B bit1 (in)  = cassette READ DATA.
#define X1CMT_PC0_WDATA       0x01    // Port C bit0 (out) = cassette WRITE DATA.

// Sub-CPU commands this driver cares about (all others are snooped only to keep the parameter/response
// framing in step, then passed straight through to the real sub-CPU).
#define X1CMT_SUBCMD_CTRL     0xE9    // Cassette deck control      (+1 parameter byte).
#define X1CMT_SUBCMD_STATUS   0xEA    // Read cassette deck status  (returns 1 byte).
#define X1CMT_SUBCMD_SENSOR   0xEB    // Read cassette sensors      (returns 1 byte).

// Cassette deck control commands (the parameter byte of sub-CPU command 0xE9, and the value reported back
// by 0xEA). Named after the Sharp I/O map's "Cassette control command" table.
enum t_X1CMTCtrl
{
    X1CMT_CTRL_EJECT   = 0x00,
    X1CMT_CTRL_STOP    = 0x01,
    X1CMT_CTRL_PLAY    = 0x02,
    X1CMT_CTRL_FF      = 0x03,
    X1CMT_CTRL_REW     = 0x04,
    X1CMT_CTRL_APSSFWD = 0x05,  // APSS +1: search forward one program.
    X1CMT_CTRL_APSSREV = 0x06,  // APSS -1: search back one program.
    X1CMT_CTRL_REC     = 0x0A,
};

// Sensor byte bits returned by sub-CPU command 0xEB.
// Sensor bit0. The Sharp I/O map documents this as "END: 1 = tape end", but that is WRONG - or the line is
// really -END. CSP's psub.cpp (which demonstrably loads these tapes) had the documented form and REPLACED it:
//     //  (play && eot ? 1 : 0)          <- documented, commented out
//         ((play || rec) && !eot ? 1 : 0) <- what actually works
// i.e. the bit is set while a tape is loaded and has NOT run out. Reporting the documented sense makes the
// BIOS treat a perfectly good tape as ended: it decodes the waveform and discards it, loading forever.
// Sensor bit2 is documented as "WP" and it is easy to read that as "1 = write protected". It is the OTHER
// way round. CSP answers 0x02 for a tape opened to PLAY and 0x06 for one opened to RECORD:
//     databuf[0x1b][0] = (play ? 2 : rec ? 6 : 0) | ((play || rec) && !eot ? 1 : 0);
// A tape opened to record cannot be the write-protected one, so bit2 SET means "this cassette can be
// recorded on" - the record tab is present. Reporting 0 makes BASIC's SAVE answer "Write protected".
// Sync pattern between the leader and a block's data: the ROM writes 40 zero bits then 40 ones for a header
// record and 20/20 for a data block, so accept the smaller form with a little margin for a mis-read edge.
#define X1CMT_SYNC_MIN_ZEROS  18
#define X1CMT_SYNC_MIN_ONES   12

#define X1CMT_SENSE_NOTEND    0x01    // 1 = tape loaded and NOT at its end (see the note above).
#define X1CMT_SENSE_SET       0x02    // 1 = cassette present.
#define X1CMT_SENSE_RECOK     0x04    // 1 = cassette is RECORDABLE (record tab present); 0 = write protected.

// Real vs Virtual deck (runtime toggle via the web GUI actions menu / reverse command queue).
enum t_X1CMTMode
{
    X1CMT_MODE_VIRTUAL = 0,  // Overlay the virtual read line, own the transport, capture the write line.
    X1CMT_MODE_REAL = 1,     // Pure passthrough - the X1's own deck and sub-CPU do everything.
};

// Control structure for the X1 virtual CMT.
typedef struct
{
    enum t_X1CMTMode  mode;             // Virtual or Real deck (runtime toggle).
    bool              hooked;           // True once the I/O hooks are installed.
    queue_t          *requestQueue;     // Inter-core SD request queue  (&cpu->requestQueue).
    queue_t          *responseQueue;    // Inter-core SD response queue (&cpu->responseQueue).

    // Tape queue - the ordered list of .tap files that make up the virtual tape. Seeded from the interface's
    // ifParam[] file list at Init, then editable live from the web GUI (CMT_QUEUE_CHANGE task). Owned 2D
    // storage (not config pointers) so tapes survive the config's string lifetimes.
    char              queue[X1CMT_MAX_QUEUE][X1CMT_QUEUE_NAME_LEN];
    int               queueCount;       // Number of files in the queue.
    int               queueIdx;         // Index of the tape currently under the head.
    bool              ejected;          // A software EJECT removed the cassette (SET sensor reads 0).

    // ---- Deck state -------------------------------------------------------------------------------
    uint8_t           deckStatus;       // Last ACCEPTED control command; this is what sub-CPU cmd 0xEA returns.
    int               windDir;          // Tape winding: +1 = FF, -1 = REW, 0 = not winding. A wind runs until
                                        // the program issues STOP (or the tape hits an end), like real hardware.
    bool              playing;          // The virtual capstan is turning and samples are being clocked out.
    bool              atEnd;            // The head reached the end of the current tape (END sensor).

    // ---- Media / playback stream -------------------------------------------------------------------
    bool              hdrValid;         // The current tape's .tap header has been read and parsed.
    uint32_t          sampleRate;       // Sampling frequency of the current tape, Hz.
    uint32_t          dataOfs;          // File byte offset of the first sample byte (0x28 or 4).
    uint32_t          totalSamples;     // Declared sample count (0 = unknown, stream until a short read).
    uint32_t          curSample;        // Head position, in samples from the start of the tape data.
    uint32_t          baseSample;       // curSample at the moment playback (re)started - the wall-clock datum.
    uint64_t          baseUs;           // time_us_64() at the moment playback (re)started.
    uint8_t           level;            // Last read-data level driven onto Port B bit1 (0/1).

    // Streaming window. The tape is far too large to stage in RAM (files run to ~7MB), so a ring buffer
    // follows the head: `ring` holds file bytes [ringStart, ringStart+ringLen). Because every fetch is a
    // X1CMT_CHUNK-aligned chunk and X1CMT_RING_SIZE is a multiple of X1CMT_CHUNK, the byte at file offset
    // `o` always lives at ring[o % X1CMT_RING_SIZE].
    uint8_t          *ring;             // Ring buffer (X1CMT_RING_SIZE bytes).
    uint32_t          ringStart;        // File offset of the oldest valid byte (always chunk-aligned).
    uint32_t          ringLen;          // Number of valid bytes held.
    uint32_t          fetchOfs;         // Next file offset to request (always chunk-aligned, issued in order).
    int               inFlight;         // Chunk fetches currently outstanding to Core 0.
    int               discard;          // Completions still to be thrown away after a seek invalidated them.
    uint32_t          reqSeq;           // Monotonic request-id source (diagnostic only - completions are FIFO).
    uint32_t          sampleQ32;        // Samples per microsecond in Q32 fixed point, so the hot read path can
                                        // turn elapsed microseconds into a sample index with one multiply
                                        // instead of a 64-bit divide.
    uint32_t          lastPumpChunk;    // Chunk index the SD refill was last serviced on (see x1cmtReadLevel).

    // Playback diagnostics, reset at each PLAY and reported when the deck stops or reaches the end. The X1
    // distinguishes a 1 bit from a 0 by a single 125us half-cycle, and the machine can only observe the read
    // line when it polls Port B - so the POLL RATE, and above all the worst poll GAP, decide whether the
    // waveform is resolvable at all. `tape vs wall` catches the other failure mode: playing at the wrong speed.
    uint32_t          pbReads;          // Port B reads seen since PLAY.
    uint32_t          pbMaxGapUs;       // Longest interval between consecutive Port B reads.
    int               subTrace;         // Sub-CPU dialogue lines still to log. The cassette conversation is a
                                        // few events per second, so tracing it costs nothing on the data path
                                        // (unlike per-fetch logging), but it is the ONE interface never yet
                                        // observed: what the BIOS asks the sub-CPU, and what we answer.
    uint8_t           pbRaw;            // Last RAW Port B value read from the real 8255 (diagnostic).
    bool              breakForced;      // True once we have had to hold -BREAK inactive (logged once).
    // Bit capture. The machine's tape decoder takes exactly ONE sample per bit, ~166us after a rising edge
    // (IPL 7298H), so any Port B read that follows a long gap IS a decoded bit. Recording those levels gives
    // the exact bit sequence the X1 saw - the one thing that cannot be inferred from this side of the bus.
    uint16_t          calDelay[X1CMT_CAL_SAMPLES];  // Inter-bit delays measured, for the MEDIAN. A minimum is
                                        // far too fragile here: one unrelated hiccup that happens to clear the
                                        // band floor drags it down and the calibration then declines to act.
                                        // The ROM's delay is a fixed instruction loop, so it is near-constant
                                        // and the median lands on it regardless of a few outliers either way.
    uint32_t          calDelayMin;      // Shortest / longest delay seen (reported, for the jitter spread).
    uint32_t          calDelayMax;
    uint32_t          calCount;         // Delay measurements taken so far.
    bool              calDone;          // Speed has been chosen and applied.
    uint32_t          delayTyp;         // The machine's typical inter-bit delay (median), kept so anomalies
                                        // can be told apart from it.
    uint32_t          calPostMax;       // Longest gap seen immediately AFTER a sample - the ROM's
                                        // sample-to-next-sync latency. The cell must exceed delay + this or
                                        // the next poll lands past the edge and a cell is skipped.
    bool              calAfterDelay;    // The previous read was a post-delay sample, so this gap is that latency.
    uint32_t          pbAnom;           // Gaps that are neither a sync poll nor the ROM delay - i.e. SOMETHING
                                        // STALLED US. This is the number that matters now: a stall bigger than
                                        // the cell margin (~75us) shifts the edge detection and corrupts a bit,
                                        // yet is far too small to show up as a whole-cell overshoot.
    uint32_t          cellUs;           // The short-cell length actually in force after calibration, so the
                                        // diagnostics measure jitter against the real cell and not the
                                        // tape's native 250us.
    uint32_t          calSpeedPct;      // Applied speed, % of the tape's native rate (100 = unchanged).
    char             *capBits;          // Captured bit string ('0'/'1'), or NULL when not capturing.
    uint32_t          capLen;           // Bits captured so far.
    uint32_t          capTrigger;       // Start capturing once the head passes this sample index.
    bool              capDone;          // Buffer full - PollCB dumps it.
    bool              capDumped;        // Already dumped (dump once per PLAY).
    uint32_t          pbGapsCell;       // Gaps that exceeded a whole bit cell (2 half-cycles). THIS is the
                                        // fatal one: the turbo IPL samples once, ~166us after a rising edge
                                        // (7298H), and that sample must land inside [125,250]us. A gap past
                                        // 250us means the delay overshot the cycle and sampled the NEXT one,
                                        // which inverts the bit.
    uint32_t          pbGapsOver;       // How many gaps exceeded one half-cycle - the number that decides
                                        // whether the machine could decode. A high-water MAX can be a single
                                        // rare stall; a COUNT tells you it is happening constantly.
    uint64_t          pbLastUs;         // Wall clock of the previous Port B read (0 = none yet).
    uint64_t          playStartUs;      // Wall clock at PLAY, for the tape-vs-wall elapsed comparison.
    uint32_t          playStartSample;  // Head position at PLAY.
    uint32_t          underruns;        // Count of "head ran past the buffered window" events (diagnostic).

    // ---- Record -----------------------------------------------------------------------------------
    bool              recording;        // Currently capturing a SAVE.
    bool              recArmed;         // The first write-data transition has been seen (the clock datum).
    uint8_t          *recBuf;           // Captured .tap image (header + sample bits).
    uint32_t          recBufMax;        // Allocated size of recBuf.
    uint32_t          recSamples;       // Samples written so far.
    uint32_t          recMaxSamples;    // Capacity in samples (recBuf size less the header).
    uint64_t          recBaseUs;        // time_us_64() of the first captured transition.
    uint8_t           recLevel;         // Current write-data level being accumulated.
    uint32_t          recSeq;           // Sequence number for the record filename.
    bool              recFull;          // The capture buffer filled - reported once, then samples are dropped.
    bool              recWritePending;  // The last recording is still being written to SD out of recBuf, so
                                        // the buffer must not be reused until Core 0 reports the write done.

    // ---- Sub-CPU command framing -------------------------------------------------------------------
    // The main Z80 talks to the sub-CPU as a byte stream through 0x1900: <command>[<parameters>], and reads
    // any result back from the same port. To spot the cassette commands - and to substitute our own status
    // and sensor bytes - the stream has to be tracked, so a parameter byte is never mistaken for a command.
    uint8_t           subCmd;           // Command currently being assembled / last executed.
    int               subParamRemain;   // Parameter bytes still expected for subCmd.
    uint8_t           subParam[6];      // Parameter bytes collected (longest command is 6: timer set).
    int               subParamIdx;      // Next slot in subParam[].
    uint8_t           subResp;          // Response byte to substitute on the next read of 0x1900.
    int               subRespRemain;    // Response bytes still to be substituted (0 = pass the real one).

    // 8255 Port C shadow. Port C is write-only from the Z80's point of view and is usually driven a bit at a
    // time through the control port's bit-set/reset form, so the whole-port value has to be shadowed to
    // resolve WRITE DATA (PC0) out of a BSR write.
    uint8_t           portC;
} t_X1CMT;

// Public prototypes.
uint8_t X1CMT_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t X1CMT_Reset(t_Z80CPU *cpu);
uint8_t X1CMT_PollCB(t_Z80CPU *cpu);
uint8_t X1CMT_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t X1CMT_IO_Sub(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);  // 0x1900-0x19FF sub-CPU port.
uint8_t X1CMT_IO_Pio(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);  // 0x1A00-0x1AFF 8255 PPI.

// Web GUI queue integration. Serialises the live tape queue for the INF status payload sent up to the ESP32:
//   "<active>|<count>|<mode>|<file0>|<file1>|..."   (active = queueIdx, the tape the next PLAY will read;
// mode = deck mode, 0 virtual / 1 real). Writes an empty string when no X1 CMT is present. The queue and the
// deck mode are mutated by the CMT_QUEUE_CHANGE task - ops "A:<file>" / "D:<idx>" / "S:<idx>" / "M:<0|1>".
void X1CMT_getQueueString(char *buf, size_t len);

#endif  // X1CMT_H
