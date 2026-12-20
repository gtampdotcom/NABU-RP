/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            WD1773.h
// Created:         Oct 2025
// Author(s):       Philip Smart
// Description:     WD1773 Floppy Disk Controller Emulation Header
//
//                  Full register-level emulation of the WD1773 FDC used in Sharp MZ series.
//                  Supports raw and Extended CPC .DSK formats, async SD I/O via queues,
//                  motor spin-up, index pulse, DRQ/INTRQ, Z80 inverted I/O.
//
//                  Open Source — Contributions Welcome!
//                  GitHub: https://github.com/your-repo-link-here
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef WD1773_H
#define WD1773_H

#include <stdint.h>
#include <stdbool.h>
#include <pico/time.h>

/* ========================================================================================
 * WD1773 Register Bit Definitions
 * ======================================================================================== */

/* Status Register (Read from offset 0) */
#define WD1773_STATUS_BUSY          0x01                 // Bit 0: FDC is executing a command
#define WD1773_STATUS_DRQ           0x02                 // Bit 1: Data Request - byte ready (or INDEX pulse in Type I)
#define WD1773_STATUS_TRACK0        0x04                 // Bit 2: Head is at track 0 (Type I only)
#define WD1773_STATUS_LOST_DATA     0x04                 // Bit 2: Host missed DRQ (Type II/III) - shares bit
#define WD1773_STATUS_CRC_ERROR     0x08                 // Bit 3: CRC error in ID or data field
#define WD1773_STATUS_RNF           0x10                 // Bit 4: Record Not Found - sector not found
#define WD1773_STATUS_SEEK_ERROR    0x10                 // Bit 4: Seek failed verification (Type I)
#define WD1773_STATUS_HEAD_LOADED   0x20                 // Bit 5: Head is engaged (Type I)
#define WD1773_STATUS_RECORD_TYPE   0x20                 // Bit 5: Deleted data mark (Type II)
#define WD1773_STATUS_WRITE_PROTECT 0x40                 // Bit 6: Disk is write-protected
#define WD1773_STATUS_NOT_READY     0x80                 // Bit 7: Drive not ready (motor off, no disk)

/* Command Register (Write to offset 0) */
#define WD1773_CMD_RESTORE          0x00                 // Seek to track 0
#define WD1773_CMD_SEEK             0x10                 // Seek to track in Data Register
#define WD1773_CMD_STEP             0x20                 // Step in current direction
#define WD1773_CMD_STEP_IN          0x40                 // Step toward higher track
#define WD1773_CMD_STEP_OUT         0x60                 // Step toward track 0
#define WD1773_CMD_UPDATE_TRACK     0x10                 // Bit 4: Update Track Register after step
#define WD1773_CMD_HEAD_LOAD        0x08                 // Bit 3: Load head (set bit 5)
#define WD1773_CMD_VERIFY           0x04                 // Bit 2: Verify track after seek/step

#define WD1773_CMD_READ_SECTOR      0x80                 // Read one or more sectors
#define WD1773_CMD_WRITE_SECTOR     0xA0                 // Write one or more sectors
#define WD1773_CMD_MULTIPLE         0x10                 // Bit 4: Multiple sector mode

#define WD1773_CMD_READ_ADDRESS     0xC0                 // Read 6-byte ID field
#define WD1773_CMD_READ_TRACK       0xE0                 // Read entire track
#define WD1773_CMD_WRITE_TRACK      0xF0                 // Format track

#define WD1773_CMD_FORCE_INTERRUPT  0xD0                 // Force INTRQ

/* ========================================================================================
 * Constants
 * ======================================================================================== */

// How long a sector transfer may sit with DRQ asserted and NOT ONE byte taken before the engine ends it the
// way the chip does - LOST DATA, command complete.  A real 256-byte sector streams in ~8ms at 250kbit/s; the
// emulated Z80 drains one in well under 50ms, so this is ~10x any legitimate transfer and only ever fires for
// a host that is polling status without reading data at all.
#define WD1773_XFER_STALL_US    250000

#define MAX_SECTOR_SIZE             1024                 // Largest sector size supported
#define MAX_TRACK_SIZE              8192                 // Max track data (32×256)
#define MAX_DISK_SIZE               (80 * 2 * 16 * 256)  // MZ-2500 max (640KB, 3.5" 2DD)
#define ROTATION_US                 200000               // 300 RPM = 200ms
#define PULSE_WIDTH_US              2000                 // Index pulse duration
#define SPIN_UP_US                  500000ULL            // Motor spin-up time (default, real-speed Z80 with tCycSync)

/* Internal command classification */
#define TYPE_I                      1                    // Movement
#define TYPE_II                     2                    // Read/Write Sector
#define TYPE_III                    3                    // Read Address/Track, Write Track
#define TYPE_IV                     4                    // Force Interrupt

/* ========================================================================================
 * Data Types
 * ======================================================================================== */

/**
 * @brief Current operation being performed by the FDC
 */
typedef enum
{
    OP_NONE,
    OP_READ_SECTOR,
    OP_WRITE_SECTOR,
    OP_READ_TRACK,
    OP_WRITE_TRACK,
    OP_READ_ADDRESS
} t_OperationType;

/**
 * @brief State tracking for asynchronous disk operations
 */
typedef struct
{
    bool     loadPending;                                // Disk image load in progress
    uint32_t pendingWriteId;                             // ID of pending write request
    bool     writePending;                               // Write queued to SD card
    uint32_t pendingReadId;                              // ID of pending read request
    bool     readPending;                                // Read queued
} t_OperationState;

/**
 * @brief Complete state of the WD1773 FDC emulation
 */
typedef struct
{
    // --- Registers ---
    uint8_t  statusFlags;                                // Internal error/status flags
    uint8_t  trackReg;                                   // Track Register (0–79)
    uint8_t  sectorReg;                                  // Sector Register (1–16)
    uint8_t  dataReg;                                    // Data Register (used in Seek)
    uint8_t  command;                                    // Last command issued

    // --- Physical State ---
    int      currentTrack;                               // Current head position (0–79)
    int      currentHead;                                // Current head (0 or 1)
    int      direction;                                  // Step direction: 1 = in, -1 = out
    bool     headLoaded;                                 // Head engaged
    bool     writeProtect;                               // Write protect status
    bool     drq;                                        // Data Request flag
    bool     intrq;                                      // Interrupt Request flag
    bool     busy;                                       // FDC busy

    // --- Operation State ---
    uint8_t  lastCommandType;                            // TYPE_I, TYPE_II, etc.
    uint8_t  buffer[MAX_TRACK_SIZE];                     // Data transfer buffer
    int      bufferPos;                                  // Current position in buffer
    int      bufferSize;                                 // Bytes in buffer
    int      statusPollCount;                            // Consecutive status reads with data unread (MZ-800 BASIC verify auto-advance)
    int      endTrackBusy;                               // Multiblock end-of-track: hold BUSY (emulated MB8877 search) for N status reads before latching RNF

    // --- Disk Image ---
    uint8_t *diskImage;                                  // Pointer to loaded disk image
    uint32_t diskSize;                                   // Total size of image
    int      cylinders;                                  // Number of cylinders
    int      heads;                                      // Number of heads
    int      sectorsPerTrack;                            // Base sectors per track
    int      sectorSize;                                 // Base sector size
    int      machineType;                                // MZ-700, MZ-2500, etc.
    bool     densityMfm;                                 // true = MFM, false = FM

    // --- File & Async I/O ---
    char    *filename;                                   // Current disk filename
    int      diskNo;                                     // Drive number reported to Core 0 / ESP32 on load (default 0)
    queue_t *requestQueue;                               // Queue to Core 0 (SD card)
    queue_t *responseQueue;                              // Queue from Core 0
    uint32_t nextRequestId;                              // Next async request ID
    t_OperationState opState;                            // Async operation state
    t_OperationType currentOperation;                    // Current FDC operation

    // --- Timing ---
    absolute_time_t lastRotation;                        // For index pulse emulation
    bool     motorOn;                                    // Motor status
    absolute_time_t motorStartTime;                      // Spin-up start time
    uint64_t spinUpUs;                                   // Motor spin-up time (machine-specific)

    // --- Rotation Simulation ---
    int      addressSector;                              // Simulated sector rotation for READ ADDRESS
    absolute_time_t lastByteTime;                        // Time of last data register read/DRQ assert

    // --- Format Support ---
    uint32_t diskBufSize;                                // Allocated buffer capacity (bytes)
    bool     diskLoaded;                                 // Image successfully loaded
    bool     isExtendedDsk;                              // true if Extended CPC .DSK
    bool     isD88;                                      // true if D88 native format (not converted to raw)
    bool     mediaBlocked;                               // Host selected a media type this disk is NOT recorded
                                                         // in - sector ops answer RNF, as a wrong data rate does
                                                         // on real hardware.  Only drivers that model media
                                                         // select (X1FDC) ever set it.
    uint8_t  mediaType;                                  // D88 byte 0x1B: 00=2D, 10=2DD, 20=2HD (0 = not D88)
    uint32_t *trackOffsets;                              // Array of track start offsets (ExtDSK and D88)
    uint32_t *trackSizes;                                // Array of track data sizes (ExtDSK only)
    int      totalTracks;                                // Total D88 track offset entries
    int      *d88PhysMap;                                // D88: maps physical (cyl*heads+head) → D88 track index (-1=empty)
} t_WD1773;

/* ========================================================================================
 * Public Function Prototypes
 * ======================================================================================== */

/**
 * @brief Initialize the WD1773 controller
 * @param wd Pointer to controller state
 * @param requestQueue Queue to send requests to Core 0
 * @param responseQueue Queue to receive responses
 * @param filename Disk image filename
 * @param diskImage Buffer to load image into
 * @param bufferSize Size of buffer
 * @param machineType MZ-700, MZ-2500, etc.
 * @return true on success
 */
bool wd1773_init(t_WD1773 *wd, queue_t *requestQueue, queue_t *responseQueue, const char *filename, uint8_t *diskImage, uint32_t bufferSize, int machineType);

/**
 * @brief Set disk geometry based on machine type
 */
bool wd1773_setDiskSize(t_WD1773 *wd, int machineType);

/**
 * @brief Calculate total disk size in bytes
 */
int wd1773_getDiskSize(t_WD1773 *wd, int machineType);

/**
 * @brief Change currently loaded disk image
 */
void wd1773_changeDisk(t_WD1773 *wd, const char *newFilename, int diskNo);

/**
 * @brief Set current head (0 or 1)
 */
void wd1773_setHead(t_WD1773 *wd, uint8_t head);

/**
 * @brief Set density (0=MFM, 1=FM)
 */
void wd1773_setDensity(t_WD1773 *wd, uint8_t singleDensity);

/**
 * @brief Write to FDC register (Z80 view)
 */
void wd1773_write(t_WD1773 *wd, uint8_t offset, uint8_t val);

/**
 * @brief Read from FDC register (Z80 view)
 */
uint8_t wd1773_read(t_WD1773 *wd, uint8_t offset);

/* ========================================================================================
 * Private Function Prototypes
 * ======================================================================================== */

uint32_t wd1773_getNextRequestId(t_WD1773 *wd);
int wd1773_processDeviceResponses(t_WD1773 *wd, queue_t *responseQueue);
void wd1773_processResponses(t_WD1773 *wd);
bool wd1773_parseExtendedDsk(t_WD1773 *wd);
bool wd1773_parseD88(t_WD1773 *wd);
void wd1773_setStatusFlag(t_WD1773 *wd, uint8_t flag);
void wd1773_clearStatusFlags(t_WD1773 *wd);
uint8_t wd1773_getStatus(t_WD1773 *wd);
void wd1773_executeCommand(t_WD1773 *wd);
void wd1773_readSector(t_WD1773 *wd);
void wd1773_writeSector(t_WD1773 *wd);
void wd1773_readTrack(t_WD1773 *wd);
void wd1773_writeTrack(t_WD1773 *wd);
void wd1773_readAddress(t_WD1773 *wd);
void wd1773_getTrackParams(t_WD1773 *wd, int track, int head, int *sectors, int *sectorSize);
bool wd1773_findSectorInTrack(t_WD1773 *wd, int track, int head, int sectorId, uint32_t *dataOffset, uint32_t *dataLength, uint8_t *st1, uint8_t *st2);
void wd1773_cleanup(t_WD1773 *wd);

/* Debug trace — call from interface I/O handlers for drive/side/dden ports */
void WD1773_dumpLog(void);
void WD1773_logDriveSel(uint8_t val);
void WD1773_logSideSel(uint8_t val);
void WD1773_logDDENSel(uint8_t val);

#endif  // WD1773_H
