/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            SASI.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     SASI Bus Controller Emulation Header
//
//                  Register-level emulation of a SASI (Shugart Associates System Interface) bus
//                  controller. Reusable across different host boards (MZ-1E30, etc.).
//                  Supports up to 4 targets, 256-byte blocks, async SD I/O via queues.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef SASI_H
#define SASI_H

#include <stdint.h>
#include <stdbool.h>
#include "pico/util/queue.h"

/* ========================================================================================
 * Constants
 * ======================================================================================== */

#define SASI_MAX_TARGETS        4                            // Maximum SASI targets (IDs 0-3)
#define SASI_BLOCK_SIZE         256                          // MZ-2500 SASI block size (bytes)
#define SASI_CDB_SIZE           6                            // CDB6 command descriptor block
#define SASI_STD_BLOCKS         87648                        // Standard disk: 87648 blocks = ~21.4MB
#define SASI_STD_DISK_SIZE      (SASI_STD_BLOCKS * SASI_BLOCK_SIZE)
#define SASI_ROM_SIZE           32768                        // 32KB IPL ROM (A14-A0 = 15 bits)

/* SASI commands (CDB6 format) */
#define SASI_CMD_TEST_UNIT_READY 0x00
#define SASI_CMD_REQUEST_SENSE   0x03
#define SASI_CMD_READ6           0x08
#define SASI_CMD_WRITE6          0x0A
#define SASI_CMD_SEEK6           0x0B
#define SASI_CMD_INQUIRY         0x12

/* Port 0xA5 write — control output bits */
#define SASI_CTRL_SEL            0x20                        // Bit 5: Assert -SEL
#define SASI_CTRL_RST            0x08                        // Bit 3: Assert -RST
#define SASI_CTRL_DMA            0x02                        // Bit 1: DMA enable (MZ-2800 only)
#define SASI_CTRL_INT            0x01                        // Bit 0: Interrupt enable (MZ-2800 only)

/* Port 0xA5 read — status bits */
#define SASI_STAT_REQ            0x80                        // Bit 7: -REQ active (target requesting transfer)
#define SASI_STAT_ACK            0x40                        // Bit 6: -ACK active (host acknowledging)
#define SASI_STAT_BSY            0x20                        // Bit 5: -BSY active (target busy)
#define SASI_STAT_MSG            0x10                        // Bit 4: -MSG active (message phase)
#define SASI_STAT_CD             0x08                        // Bit 3: -C/D active (1=command, 0=data)
#define SASI_STAT_IO             0x04                        // Bit 2: -I/O active (1=input/target→host, 0=output/host→target)
#define SASI_STAT_INT_STATUS     0x01                        // Bit 0: Interrupt status (MZ-2800)

/* SASI status byte values (returned in STATUS_IN phase) */
#define SASI_STATUS_GOOD         0x00
#define SASI_STATUS_CHECK        0x02                        // Check Condition

/* SASI message byte values (returned in MESSAGE_IN phase) */
#define SASI_MSG_COMPLETE        0x00                        // Command Complete

/* SASI sense keys (for REQUEST SENSE) */
#define SASI_SENSE_NO_SENSE      0x00
#define SASI_SENSE_NOT_READY     0x04
#define SASI_SENSE_ILLEGAL_REQ   0x05

/* Debug trace ring buffer size */
#define SASI_TRACE_SIZE          256

/* ========================================================================================
 * Data Types
 * ======================================================================================== */

/**
 * @brief SASI bus phases
 *
 * Bus signal encoding: MSG(4) | C/D(3) | I/O(2)
 * BUS_FREE:    all deasserted                = 0x00
 * COMMAND:     C/D=1                         = 0x08  (but MSG=0, I/O=0 → host→target)
 * DATA_OUT:    all 0                         = 0x00  (host→target data)
 * DATA_IN:     I/O=1                         = 0x04  (target→host data)
 * STATUS_IN:   C/D=1, I/O=1                 = 0x0C
 * MESSAGE_IN:  MSG=1, C/D=1, I/O=1          = 0x1C
 */
typedef enum
{
    SASI_PHASE_BUS_FREE = 0,
    SASI_PHASE_SELECTION,
    SASI_PHASE_COMMAND,
    SASI_PHASE_DATA_IN,
    SASI_PHASE_DATA_OUT,
    SASI_PHASE_STATUS_IN,
    SASI_PHASE_MESSAGE_IN
} t_SASIPhase;

/**
 * @brief Per-target state (one per SASI device ID)
 *
 * Disk images are NOT loaded into PSRAM (22MB+ per target is too large).
 * Instead, sectors are read/written on demand via MSG_READ_SECTOR/MSG_WRITE_SECTOR
 * through the inter-core queue to ESP32 SD card.
 */
typedef struct
{
    char     *filename;                                      // Disk image filename on SD card
    uint32_t  diskSize;                                      // Total disk size in bytes (0 = not configured)
    bool      ready;                                         // Target is ready (filename configured)
} t_SASITarget;

/**
 * @brief Complete SASI controller state
 */
typedef struct
{
    // --- Bus State ---
    t_SASIPhase   phase;                                     // Current bus phase
    bool          selAsserted;                               // Host -SEL output state
    bool          rstAsserted;                               // Host -RST output state
    bool          req;                                       // Target -REQ state
    bool          ack;                                       // Host -ACK state (auto-generated)
    bool          bsy;                                       // Target -BSY state
    uint8_t       dataOut;                                   // Last value written to data port (0xA4)

    // --- Target Selection ---
    int           selectedTarget;                            // Currently selected target ID (-1 = none)

    // --- Command ---
    uint8_t       cdb[SASI_CDB_SIZE];                        // Command Descriptor Block
    int           cdbPos;                                     // Bytes received in current CDB

    // --- Data Transfer ---
    uint8_t       buffer[SASI_BLOCK_SIZE];                    // Transfer buffer (one block)
    int           bufferPos;                                  // Current byte position in buffer
    int           bufferSize;                                 // Total bytes to transfer in buffer
    uint32_t      lba;                                        // Current logical block address
    int           blocksRemaining;                            // Blocks left to transfer
    int           totalBlocks;                                // Total blocks in current command

    // --- Status / Message ---
    uint8_t       statusByte;                                 // Status for STATUS_IN phase
    uint8_t       messageByte;                                // Message for MESSAGE_IN phase
    uint8_t       senseKey;                                   // Last sense key (for REQUEST SENSE)

    // --- Targets ---
    t_SASITarget  target[SASI_MAX_TARGETS];                   // Per-target state

    // --- ROM ---
    uint8_t      *romData;                                    // IPL ROM data buffer (up to 32KB)
    uint32_t      romSize;                                    // Actual ROM size loaded
    uint8_t       romAddrHigh;                                // Latched upper address (A14-A8 via port 0xA8)

    // --- Async I/O ---
    queue_t      *requestQueue;                               // Queue to Core 0
    queue_t      *responseQueue;                              // Queue from Core 0
    uint32_t      nextRequestId;                              // Next async request ID

    // --- Sector Read (on-demand from SD via ESP32) ---
    bool          readPending;                                // Sector read in progress (waiting for Core 0)
    uint32_t      readRequestId;                              // ID of pending read request

    // --- Sector Write-back ---
    bool          writePending;                               // Sector write queued to SD card
    uint32_t      writeRequestId;                             // ID of pending write request

    // --- Debug Trace ---
    struct
    {
        uint32_t  entries[SASI_TRACE_SIZE];                   // Packed: [phase(4)|rw(1)|port(3)|data(8)|extra(16)]
        int       head;                                       // Next write position
        int       count;                                      // Total entries (saturates at SASI_TRACE_SIZE)
    } trace;
} t_SASI;

/* ========================================================================================
 * Public Function Prototypes
 * ======================================================================================== */

/**
 * @brief Initialize the SASI controller
 * @param sasi Pointer to controller state
 * @param requestQueue Queue to send requests to Core 0
 * @param responseQueue Queue to receive responses from Core 0
 * @return true on success
 */
bool sasiInit(t_SASI *sasi, queue_t *requestQueue, queue_t *responseQueue);

/**
 * @brief Reset the SASI bus to BUS_FREE
 */
void sasiReset(t_SASI *sasi);

/**
 * @brief Write to SASI data port (0xA4)
 *
 * Handles: target ID during SELECTION, CDB bytes during COMMAND, data during DATA_OUT.
 * Auto-generates ACK pulse.
 */
void sasiWriteData(t_SASI *sasi, uint8_t val);

/**
 * @brief Read from SASI data port (0xA4)
 *
 * Handles: data during DATA_IN, status during STATUS_IN, message during MESSAGE_IN.
 * Auto-generates ACK pulse and advances bus phase.
 */
uint8_t sasiReadData(t_SASI *sasi);

/**
 * @brief Write to SASI control port (0xA5)
 *
 * Handles: SEL assert/deassert, RST.
 */
void sasiWriteControl(t_SASI *sasi, uint8_t val);

/**
 * @brief Read from SASI status port (0xA5)
 *
 * Returns: REQ, ACK, BSY, MSG, C/D, I/O bits reflecting current bus phase.
 */
uint8_t sasiReadStatus(t_SASI *sasi);

/**
 * @brief Process async disk image load/write completions from Core 0
 */
void sasiProcessResponses(t_SASI *sasi);

/**
 * @brief Configure a disk target (filename only — no RAM allocation needed)
 * @param sasi Controller state
 * @param targetId Target ID (0-3)
 * @param filename Disk image filename on SD card
 * @param diskSize Disk size in bytes (e.g. SASI_STD_DISK_SIZE)
 */
void sasiSetTarget(t_SASI *sasi, int targetId, const char *filename, uint32_t diskSize);

/**
 * @brief Change disk image for a target (runtime, from web GUI)
 */
void sasiChangeDisk(t_SASI *sasi, int targetId, const char *newFilename);

/**
 * @brief Write to ROM address latch (port 0xA8)
 *
 * Data bits 6-0 → ROM A14-A8. Bus address bits A3:A2 must be 0 (decoded externally).
 */
void sasiWriteRomAddr(t_SASI *sasi, uint8_t val);

/**
 * @brief Read ROM data (port 0xA9)
 *
 * Address = (romAddrHigh << 8) | (bus addr A7-A0).
 * The lower 8 bits come from the Z80 address bus, passed as 'addrLow'.
 */
uint8_t sasiReadRomData(t_SASI *sasi, uint8_t addrLow);

/**
 * @brief Dump SASI trace ring buffer (debug shell)
 */
void sasiTraceDump(void);

/**
 * @brief Debug trace enable flag (toggled by debug shell)
 */
extern bool sasiDbgEnabled;

#endif  // SASI_H
