/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            uPD765.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     NEC uPD765 FDC Emulation
//
//                  Reusable uPD765 Floppy Disk Controller emulation for the picoZ80.
//                  Supports standard and Extended CPC DSK disk image formats.
//                  Used by the Amstrad PCW-9512 persona; can be reused for CPC, Spectrum +3.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef UPD765_H
#define UPD765_H

#include <stdint.h>
#include <stdbool.h>
#include "pico/util/queue.h"

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------
#define UPD765_MAX_DRIVES           4
#define UPD765_MAX_CMD_BYTES        9       // Largest command: READ/WRITE DATA (1 cmd + 8 params)
#define UPD765_MAX_RESULT_BYTES     7       // Largest result: READ/WRITE DATA (ST0-ST2 + C/H/R/N)
#define UPD765_SECTOR_BUF_SIZE      512        // Single sector buffer (multi-sector refills per sector)
#define UPD765_MAX_TRACKS           164     // Max tracks in offset table (80 cyl × 2 heads + margin)
#define UPD765_TRACE_SIZE           64      // Debug trace ring buffer entries

// ---------------------------------------------------------------------------
// Main Status Register (MSR) — port 0x00 read
// ---------------------------------------------------------------------------
#define UPD765_MSR_RQM              0x80    // Request for Master — FDC ready for host
#define UPD765_MSR_DIO              0x40    // Data direction: 1=FDC→CPU, 0=CPU→FDC
#define UPD765_MSR_EXM              0x20    // Execution mode (data transfer in progress)
#define UPD765_MSR_CB               0x10    // Controller busy
#define UPD765_MSR_D3B              0x08    // Drive 3 busy (seeking)
#define UPD765_MSR_D2B              0x04    // Drive 2 busy
#define UPD765_MSR_D1B              0x02    // Drive 1 busy
#define UPD765_MSR_D0B              0x01    // Drive 0 busy

// ---------------------------------------------------------------------------
// Status Register 0 (ST0) — first result byte
// ---------------------------------------------------------------------------
#define UPD765_ST0_IC_MASK          0xC0    // Interrupt Code
#define UPD765_ST0_IC_NORMAL        0x00    // Normal termination
#define UPD765_ST0_IC_ABNORMAL      0x40    // Abnormal termination
#define UPD765_ST0_IC_INVALID       0x80    // Invalid command
#define UPD765_ST0_IC_ABORTED       0xC0    // Abnormal termination (polling)
#define UPD765_ST0_SE               0x20    // Seek End
#define UPD765_ST0_EC               0x10    // Equipment Check (fault)
#define UPD765_ST0_NR               0x08    // Not Ready
#define UPD765_ST0_HD               0x04    // Head Address
#define UPD765_ST0_US_MASK          0x03    // Unit Select

// ---------------------------------------------------------------------------
// Status Register 1 (ST1) — data transfer errors
// ---------------------------------------------------------------------------
#define UPD765_ST1_EN               0x80    // End of Cylinder
#define UPD765_ST1_DE               0x20    // Data Error (CRC)
#define UPD765_ST1_OR               0x10    // Overrun
#define UPD765_ST1_ND               0x04    // No Data (sector not found)
#define UPD765_ST1_NW               0x02    // Not Writable (write protect)
#define UPD765_ST1_MA               0x01    // Missing Address Mark

// ---------------------------------------------------------------------------
// Status Register 2 (ST2) — control field errors
// ---------------------------------------------------------------------------
#define UPD765_ST2_DD               0x20    // Data Error in Data Field
#define UPD765_ST2_WC               0x10    // Wrong Cylinder
#define UPD765_ST2_SH               0x08    // Scan Equal Hit
#define UPD765_ST2_SN               0x04    // Scan Not Satisfied
#define UPD765_ST2_BC               0x02    // Bad Cylinder
#define UPD765_ST2_MD               0x01    // Missing Address Mark in Data

// ---------------------------------------------------------------------------
// Status Register 3 (ST3) — drive status (SENSE DRIVE STATUS result)
// ---------------------------------------------------------------------------
#define UPD765_ST3_FT               0x80    // Fault
#define UPD765_ST3_WP               0x40    // Write Protect
#define UPD765_ST3_RY               0x20    // Ready
#define UPD765_ST3_T0               0x10    // Track 0
#define UPD765_ST3_TS               0x08    // Two Side
#define UPD765_ST3_HD               0x04    // Head Address
#define UPD765_ST3_US_MASK          0x03    // Unit Select

// ---------------------------------------------------------------------------
// Command byte modifier flags (bits 7-5 of first command byte)
// ---------------------------------------------------------------------------
#define UPD765_CMD_MT               0x80    // Multi-Track
#define UPD765_CMD_MF               0x40    // MFM mode
#define UPD765_CMD_SK               0x20    // Skip deleted data

// ---------------------------------------------------------------------------
// Phase state machine
// ---------------------------------------------------------------------------
typedef enum {
    UPD765_PHASE_IDLE,                      // Waiting for command byte
    UPD765_PHASE_COMMAND,                   // Receiving command parameter bytes
    UPD765_PHASE_EXECUTION,                 // Data transfer in progress
    UPD765_PHASE_RESULT,                    // Returning result bytes
} t_uPD765Phase;

// ---------------------------------------------------------------------------
// Command identifiers (decoded from command byte bits 4-0)
// ---------------------------------------------------------------------------
typedef enum {
    UPD765_CMD_INVALID = 0,
    UPD765_CMD_READ_DATA,                   // 0x06
    UPD765_CMD_READ_DELETED_DATA,           // 0x0C
    UPD765_CMD_WRITE_DATA,                  // 0x05
    UPD765_CMD_WRITE_DELETED_DATA,          // 0x09
    UPD765_CMD_READ_ID,                     // 0x0A
    UPD765_CMD_FORMAT_TRACK,                // 0x0D
    UPD765_CMD_RECALIBRATE,                 // 0x07
    UPD765_CMD_SEEK,                        // 0x0F
    UPD765_CMD_SENSE_INT_STATUS,            // 0x08
    UPD765_CMD_SENSE_DRIVE_STATUS,          // 0x04
    UPD765_CMD_SPECIFY,                     // 0x03
} t_uPD765CmdId;

// ---------------------------------------------------------------------------
// Command decode table entry
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t         mask;                   // Mask applied to command byte
    uint8_t         value;                  // Expected value after masking
    t_uPD765CmdId   id;                     // Decoded command ID
    int             paramCount;             // Parameter bytes after command byte
    int             resultCount;            // Result bytes (0 for seek/recal/specify)
    bool            hasExec;                // true if command has data transfer phase
} t_uPD765CmdDef;

// ---------------------------------------------------------------------------
// Per-drive state (includes disk image for multi-drive support)
// ---------------------------------------------------------------------------
typedef struct {
    // Mechanical state.
    int             cylinder;               // Current cylinder position (0-79)
    int             head;                   // Current head (0-1)
    bool            seekComplete;           // Set after RECALIBRATE/SEEK completes
    uint8_t         st0Latch;               // ST0 latched at seek completion
    uint8_t         pcn;                    // Present Cylinder Number

    // Disk image (CPC DSK format).
    uint8_t         *diskImage;             // Loaded CPC DSK image in PSRAM
    uint32_t        diskSize;               // Actual loaded size
    uint32_t        diskBufSize;            // Allocated buffer capacity
    char            filename[112];          // Current disk filename (matches MAX_IC_FILENAME_LEN)
    bool            diskLoaded;             // Image loaded and parsed
    bool            isExtendedDsk;          // Extended CPC DSK format
    int             cylinders;              // Geometry: cylinder count
    int             heads;                  // Geometry: head count
    int             sectorsPerTrack;        // Geometry: sectors per track
    int             sectorSize;             // Geometry: bytes per sector (128 << N)
    uint32_t        trackOffsets[UPD765_MAX_TRACKS]; // Track start offsets within image
    uint32_t        trackSizes[UPD765_MAX_TRACKS];   // Track data sizes (Extended DSK)
    int             totalTracks;            // Total tracks in image
    bool            writeProtect;           // Write protect flag

    // Async I/O state per drive.
    bool            loadPending;            // Disk image load in progress
    bool            writePending;           // Sector write-back in progress
    uint32_t        pendingWriteId;         // Request ID for pending write
} t_uPD765Drive;

// ---------------------------------------------------------------------------
// Debug trace entry
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t         type;                   // 'C'=cmd, 'P'=param, 'R'=result, 'D'=data, 'S'=status
    uint8_t         data;                   // Byte value
    uint8_t         phase;                  // Phase at time of event
    uint8_t         msr;                    // MSR at time of event
    uint16_t        pc;                     // Z80 PC at time of event
} t_uPD765Trace;

// ---------------------------------------------------------------------------
// Complete uPD765 FDC state
// ---------------------------------------------------------------------------
typedef struct {
    // --- Phase State Machine ---
    t_uPD765Phase   phase;
    t_uPD765CmdId   currentCmd;
    uint8_t         cmdFlags;               // MT/MF/SK flags from command byte

    // --- Command Buffer ---
    uint8_t         cmdBuf[UPD765_MAX_CMD_BYTES];
    int             cmdLen;                 // Expected total command length (including cmd byte)
    int             cmdPos;                 // Bytes received so far

    // --- Result Buffer ---
    uint8_t         resultBuf[UPD765_MAX_RESULT_BYTES];
    int             resultLen;
    int             resultPos;

    // --- Data Buffer ---
    uint8_t         dataBuf[UPD765_SECTOR_BUF_SIZE];
    int             dataLen;                // Bytes in data buffer
    int             dataPos;                // Current read/write position

    // --- MSR Flags ---
    bool            rqm;                    // Request for Master
    bool            dio;                    // Data direction (1=FDC→CPU)
    bool            exm;                    // Execution mode
    bool            cb;                     // Controller busy
    bool            postBootIdle;           // true = return MSR 0x00 (mimic uninitialized FDC)
    uint8_t         resultDelay;            // Countdown: return MSR=0x10 (CB, RQM=0) until 0

    // --- Drive State ---
    t_uPD765Drive   drive[UPD765_MAX_DRIVES];
    int             currentDrive;           // Active drive from command

    // --- SPECIFY Parameters ---
    uint8_t         srt;                    // Step Rate Time
    uint8_t         hut;                    // Head Unload Time
    uint8_t         hlt;                    // Head Load Time
    bool            ndm;                    // Non-DMA mode (always true for PCW)

    // --- Command Execution State ---
    int             execCyl;                // C from command
    int             execHead;               // H from command
    int             execSector;             // R from command (current sector)
    int             execSizeCode;           // N from command
    int             execEot;                // EOT (last sector number on track)
    bool            execMultiTrack;         // MT flag active

    // --- Interrupt ---
    bool            intPending;             // FDC interrupt pending
    int             senseIntCount;          // Pending seek-completion interrupts
    uint8_t         senseIntSt0[UPD765_MAX_DRIVES]; // Latched ST0 per drive
    uint8_t         senseIntPcn[UPD765_MAX_DRIVES]; // Latched PCN per drive

    // --- Async I/O (inter-core) ---
    queue_t         *requestQueue;          // To Core 0 (SD card ops)
    queue_t         *responseQueue;         // From Core 0
    uint32_t        nextRequestId;

    // --- Motor ---
    bool            motorOn;

    // --- Rotation Simulation (for READ ID) ---
    int             rotationSector;         // Simulated sector under head

    // --- Debug Trace ---
    t_uPD765Trace   trace[UPD765_TRACE_SIZE];
    int             traceHead;
    int             traceCount;
    bool            traceEnabled;
    uint16_t        lastPC;                 // Z80 PC set by I/O handler before each access
} t_uPD765;

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

// Lifecycle
bool    upd765_init(t_uPD765 *fdc, queue_t *reqQ, queue_t *respQ);
void    upd765_initDrive(t_uPD765 *fdc, int driveNo,
                         const char *filename, uint8_t *diskBuf, uint32_t bufSize);
void    upd765_reset(t_uPD765 *fdc);
void    upd765_changeDisk(t_uPD765 *fdc, int driveNo, const char *newFilename);

// Register access (called from PCW I/O handlers)
uint8_t upd765_readStatus(t_uPD765 *fdc);           // Port 0x00: MSR
uint8_t upd765_readData(t_uPD765 *fdc);             // Port 0x01: data/result
void    upd765_writeData(t_uPD765 *fdc, uint8_t val); // Port 0x01: command/data

// Async I/O
void    upd765_processResponses(t_uPD765 *fdc);

// Motor control (called by board driver)
void    upd765_setMotor(t_uPD765 *fdc, bool on);

// Terminal Count — abort current execution phase, enter result with IC=00.
void    upd765_assertTC(t_uPD765 *fdc);

// Interrupt query
bool    upd765_intPending(t_uPD765 *fdc);

// Debug
void    upd765_dumpLog(void);

#endif  // UPD765_H
