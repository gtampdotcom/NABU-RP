/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            CMT.h
// Created:         July 2026
// Author(s):       Philip Smart
// Description:     Virtual Cassette (CMT) unit for the Sharp MZ series.
//                  Emulates a real cassette deck at the waveform level: a GUI-configured queue of MZF
//                  files is serialised one-by-one and fed onto the machine's cassette read-data line on
//                  demand (motor enabled), and the write-data line is sampled to record to SD. See
//                  docs/VIRTUAL_CMT_DESIGN.md for the full design.
//
//                  Two machine families share one engine:
//                    - Simple    : MZ-80K/80A/700/800 - 8255 motor on/off, linear tape (1200 baud).
//                    - Controlled: MZ-80B/2000/2500    - computer-controlled transport (2000 baud).
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef CMT_H
#define CMT_H

// Constants.
#define CMT_MAX_QUEUE      16   // Maximum tape files queued (the virtual tape).
#define CMT_QUEUE_NAME_LEN 112  // Max length of a queued MZF filename (matches MAX_IC_FILENAME_LEN).

// Machine family - selects port glue, baud table and transport model.
enum t_CMTFamily
{
    CMT_FAMILY_SIMPLE = 0,      // MZ-80K/80A/700/800: 8255 motor on/off, linear tape.
    CMT_FAMILY_CONTROLLED = 1,  // MZ-80B/2000/2500: computer-controlled transport (FF/REW/STOP/EJECT/APSS).
};

// Controlled-family transport dialect. The two machines drive the 8255 Port A very differently:
//  MZ-80B : ACTIVE-HIGH pulses - PA0 reel-motor / PA1 FF-direction / PA2 play / PA3 stop; FF/REW engaged via PC5 latch.
//  MZ-2000: ACTIVE-LOW pulses (idle 0xFF) - PA0 REW / PA1 FF / PA2 play / PA3 stop / PA7 APSS-search-next-program;
//           FF/REW are Port A bits (not PC5). (MZ-2200/2500 share the MZ-2000 dialect.)
enum t_CMTCtrlVariant
{
    CMT_CV_MZ80B  = 0,
    CMT_CV_MZ2000 = 1,
    CMT_CV_MZ2500 = 2,  // Like MZ-2000 (active-low PA0-3 = REW/FF/PLAY/STOP, PB6 RDATA, PB5 tape-set, PB4 write-enable)
                        // but ALSO drives PB3 = TEND motor/run-sense (0 = running, 1 = stopped). PA4 = VID (not cassette).
};

// Real vs Virtual deck (runtime toggle via the web GUI actions menu / reverse command queue).
enum t_CMTMode
{
    CMT_MODE_VIRTUAL = 0,  // Overlay virtual cassette bits on read; suppress motor/transport writes to hardware.
    CMT_MODE_REAL = 1,     // Pure passthrough to the physically connected deck; CMT snoops read-only.
};

// Transport state. The simple family only uses STOP/PLAY/REC; the controlled family uses all.
enum t_CMTTransport
{
    CMT_STOP = 0,
    CMT_PLAY,
    CMT_FF,
    CMT_REW,
    CMT_REC,
    CMT_EJECT,
};

// Control structure for the virtual CMT.
typedef struct
{
    enum t_CMTFamily    family;               // Machine family (simple / controlled).
    enum t_CMTMode      mode;                  // Virtual or Real deck (runtime toggle).
    enum t_CMTTransport transport;            // Current transport state.
    bool                motorOn;              // Virtual motor running (data streams only while true).
    uint8_t             pc3Prev;              // Previous M-ON (PC3) level, for 0->1 edge-toggle detect (simple).
    bool                bootMonPending;       // Consume the FIRST post-reset M-ON edge (the monitor's boot 8255 init
                                              // pulse) deterministically, independent of the time gate - the MZ-800's
                                              // slow SPI boot pushes that pulse past the 700ms gate (simple family).
    bool                hooked;               // True once the memio (simple) / io (controlled) hooks are installed.
    uint16_t            base;                 // Cassette 8255 window base (E000 simple / 0xE0 controlled).
    uint32_t            savedBlockPtr;        // Original _membankPtr for the retyped 8255 block, to restore on disable.

    // Tape queue - the ordered list of MZF files that make up the virtual tape. Seeded from the config ifParam[] at
    // Init, then editable at runtime from the web GUI (CMT_QUEUE_CHANGE task). Owned 2D storage (not config pointers)
    // so tapes can be added/removed live without depending on the config's string lifetimes.
    char                queue[CMT_MAX_QUEUE][CMT_QUEUE_NAME_LEN];  // SD filenames, in play order.
    int                 queueCount;            // Number of files in the queue.
    int                 queueIdx;              // Index of the file currently under the "head".

    // Phase 1 playback engine: staged MZF + wall-clock streaming edge cursor.
    queue_t            *requestQueue;   // Inter-core SD request queue  (&cpu->requestQueue).
    queue_t            *responseQueue;  // Inter-core SD response queue (&cpu->responseQueue).
    uint8_t            *tapeBuf;        // Staged MZF file buffer (128-byte header + body).
    int                 tapeBufMax;     // Allocated size of tapeBuf.
    int                 tapeLen;        // Bytes staged (0 = nothing loaded yet).
    int                 bodyLen;        // Data-record length actually streamed/checksummed: the MZF header's declared
                                        // size (bytes 0x12-13), clamped to the bytes present after the 128-byte header.
                                        // The loader reads exactly this many, so it - not the raw file size - defines
                                        // the data block and its checksum (a padded/mis-sized file otherwise mismatches).
    bool                loadPending;    // A queue-file load is in flight to Core 0.
    bool                streamActive;   // A waveform stream is currently playing.

    // Streaming edge cursor (the tape stream is a sequence of short/long pulses; each pulse = a mark half-wave
    // (line high) followed by a space half-wave (line low), timed against the wall clock).
    int                 curRecord;      // 0 = header (info) record, 1 = data (body) record.
    int                 streamCopy;     // Which redundancy copy of the program is playing (0 = first, 1 = second). The
                                        // controlled family (MZ-80B/2000/2200/2500) writes each program TWICE, and the
                                        // monitor's VERIFY reads BOTH copies - so playback repeats header+data once.
    int                 phase;          // Current stream phase (leader / tape-mark / block / checksum / gap / done).
    int                 phaseCnt;       // Pulses remaining in a leader / tape-mark / gap phase.
    const uint8_t      *blockPtr;       // Current block data (header 128 / body N).
    int                 blockLen;       // Current block length in bytes.
    int                 byteIdx;        // Byte index within the block.
    int                 bitIdx;         // 0 = start bit, 1..8 = the 8 data bits (MSB first).
    uint8_t             curByte;        // Byte currently being emitted.
    uint16_t            checksum;       // 16-bit count-of-1-bits checksum for the current block.
    uint16_t            csHeader;       // Precomputed header-record checksum (computed once at stream start).
    uint16_t            csData;         // Precomputed data-record checksum (computed once at stream start).
    int                 csByteIdx;      // Checksum byte index (0 = high, 1 = low).
    int                 half;           // Half-wave phase: 0 = mark (high), 1 = space (low).
    bool                curLong;        // Current pulse is long (bit 1) vs short (bit 0).
    uint8_t             level;          // Current RDATA output level (0/1).
    uint64_t            halfEndUs;      // Wall-clock time (us) the current half-wave ends.

    // Playback pulse half-wave durations (us), selected by family in CMT_Init: the simple family plays MZ-700 1200-baud
    // (504/958us) and the controlled family plays MZ-80B/2000 ~1800-baud (333/667us). Held per-instance so the hot read
    // loop just indexes them instead of branching on family.
    uint16_t            pShortMark, pShortSpace;  // short-pulse (bit 0) mark (high) / space (low) halves.
    uint16_t            pLongMark, pLongSpace;    // long-pulse  (bit 1) mark (high) / space (low) halves.
    uint64_t            lastReadUs;     // Wall-clock of the last cassette read-data poll (for park-at-leader detection).
    uint64_t            resetUs;        // Wall-clock of the last reset/init; motor-on loads are suppressed briefly after
                                        // it so the monitor's power-on/reset 8255 init (which pulses M-ON) can't
                                        // spuriously stage a tape and re-arm a boot loop.
    bool                locked;         // True once a load has committed past the leader; suppresses park-rewinds so a
                                        // mid-load motor cycle (loader stops/starts the motor between header & data)
                                        // does not rewind the tape. Cleared when the tape is (re)parked at the leader.

    // Phase 3 record: WDATA (PC1) transition capture -> streaming pulse/bit/byte decode -> MZF -> SD.
    bool                recording;      // Currently capturing a SAVE.
    int                 recPhase;       // Decoder phase (sync / header / hdr-cksum / re-sync / data / data-cksum / done).
    uint8_t            *recBuf;         // Decoded MZF bytes (header 128 + body).
    int                 recBufMax;      // Allocated size of recBuf.
    int                 recLen;         // Decoded MZF bytes so far.
    uint64_t            recLastEdgeUs;  // Wall-clock of the last WDATA rising edge (0 = none yet).
    uint8_t             recPrevW;       // Previous WDATA (PC1) level, for rising-edge detection.
    int                 recLongRun;     // Consecutive long pulses (tape-mark detection).
    int                 recShortRun;    // Consecutive short pulses.
    uint8_t             recByte;        // Byte being assembled.
    int                 recBit;         // Bit position in the current byte (0 = expecting the long start bit).
    int                 recExpect;      // Bytes/pulses still expected in the current decoder phase.
    uint32_t            recSeq;         // Sequence number for the record filename fallback.

    // Controlled family (MZ-80B/2000/2200/2500): the transport is COMMANDED via an I/O 8255 at 0xE0-E3, not inferred
    // from a memory-mapped motor toggle. The machine's PPI handler delegates the cassette bits here; we keep our own
    // shadow of Port A (transport commands) and Port C (WDATA/head R-W/FF-REW/eject) so the glue stays self-contained
    // and machine-agnostic. Reads overlay RDATA/tape-present onto Port B. WDATA (PC7) reuses the shared record engine.
    uint8_t             ctrlPortA;      // Shadow of 8255 Port A (PA0 motor / PA1 prep-FF / PA2 play / PA3 stop).
    uint8_t             ctrlPortC;      // Shadow of 8255 Port C (PC7 WDATA / PC6 head R-W / PC5 FF-REW / PC4 eject).
    uint8_t             ctrlPrevA;      // Previous Port A shadow, for play/stop command edge detection (the monitor
                                        // PULSES the transport bits, so PLAY/STOP are rising edges not levels).
    uint8_t             ctrlPrevC;      // Previous Port C shadow, for eject / FF-REW latch edge detection.
    enum t_CMTCtrlVariant ctrlVariant;   // Controlled-family transport dialect (MZ-80B active-high vs MZ-2000 active-low).
    bool                ffAdvanced;     // True once a stopped-deck FF has stepped the queue since the last PLAY. The
                                        // monitor pulses FF repeatedly to cross a (possibly long) inter-PROGRAM gap; the
                                        // virtual queue has no gap, so the whole reposition is ONE program step. Only
                                        // the first FF advances; the rest are ignored until a PLAY reads the program.

    // Record (SAVE) waveform analysis. dbgRecMin is FUNCTIONAL - the running-minimum pulse period auto-calibrates the
    // short/long bit threshold (see cmtRecordWData). The histogram/min/max feed the gated SAVE-timing dump (cmtVdbg,
    // compiled out unless CMT_DEBUG_VERBOSE) and the "tape-mark synced" progress print.
    uint32_t            dbgRecPulse;    // Record WDATA pulse counter (rate-limits the SAVE-timing dump; shown at sync).
    uint32_t            dbgRecHist[8];  // Period histogram over a whole SAVE (buckets, see cmtRecordWData).
    uint32_t            dbgRecMin;      // Shortest pulse period seen this recording (0 = none yet) - sets the bit threshold.
    uint32_t            dbgRecMax;      // Longest pulse period seen this recording.
    uint32_t            dbgRecPrevBkt;  // Previous pulse's histogram bucket, for logging waveform-structure transitions.
} t_CMT;

// Cassette family requested by the active machine driver for the next CMT_Init (see CMT.c). A controlled machine
// (MZ-80B/2000/2200/2500) sets this to CMT_FAMILY_CONTROLLED before configuring its interfaces; the default is SIMPLE.
extern enum t_CMTFamily CMT_requestedFamily;

// Controlled-transport dialect requested by the active machine driver for the next CMT_Init. MZ-2000/2200/2500 set
// CMT_CV_MZ2000 before configuring interfaces; the default (and MZ-80B) is CMT_CV_MZ80B.
extern enum t_CMTCtrlVariant CMT_requestedCtrlVariant;

// Public prototypes.
uint8_t CMT_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t CMT_Reset(t_Z80CPU *cpu);
uint8_t CMT_PollCB(t_Z80CPU *cpu);
uint8_t CMT_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t CMT_MemIO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);  // Simple family: memio handler for E002/E003.

// Controlled family (MZ-80B/2000/2200/2500): the machine's own 8255 PPI I/O handler (which must keep owning E0-E3 for
// its BST/NST memory remap, LEDs and display bits) DELEGATES the cassette bits here. Call it for every E0-E3 access:
//   read  -> returns `data` with RDATA/tape-present overlaid when the port is Port B (E1); otherwise `data` unchanged.
//   write -> snoops Port A transport commands and Port C WDATA/head/FF-REW/eject; returns `data` unchanged.
// It is inert unless the active family is CMT_FAMILY_CONTROLLED, so a machine can call it unconditionally. It NEVER
// touches PC1(NST)/PC3(BST) - the machine handler must resolve those (and early-return) BEFORE delegating here.
uint8_t CMT_ControlledIO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

// True when a controlled-family cassette is active and in VIRTUAL mode: the machine's PPI handler should suppress the
// real cassette transport bits from reaching the physical 8255 so a virtual tape can't drive/erase a tape in the deck.
bool CMT_ControlledVirtualActive(void);

// Paging integration (simple family): the cassette 8255 window (E000-E1FF) is intercepted by re-typing its block to
// RAM+memio. Because the MZ-700 / TZFS paging swaps that block between the 8255 I/O window and plain RAM (hiDRAM /
// all-RAM modes), the overlay must be kept in sync with the current map instead of frozen.
void CMT_sync(t_Z80CPU *cpu);       // After a paging change: overlay if E000 is the 8255 window, else drop the overlay.
void CMT_unoverlay(t_Z80CPU *cpu);  // Before a paging save: revert our overlay to the underlying 8255 mapping.

// Web GUI queue integration. CMT_getQueueString serialises the live tape queue for the INF status payload sent up to
// the ESP32 ("<active>|<count>|<mode>|<file0>|<file1>|...", mode = 0 virtual / 1 real); the queue AND the deck mode
// are mutated via the CMT_QUEUE_CHANGE task (Core 1) - ops "A:<file>" / "D:<idx>" / "S:<idx>" / "M:<0|1>".
void CMT_getQueueString(char *buf, size_t len);

#endif  // CMT_H
