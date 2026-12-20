/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            WD1770.h
// Created:         Oct 2025
// Author(s):       Philip Smart
// Description:     WD1770 Floppy Disk Controller Emulation Header
//
//                  Full register-level emulation of the WD1770 FDC used in Tatung Einstein TC01.
//                  Supports raw and Extended CPC .DSK formats, async SD I/O via queues,
//                  motor spin-up, index pulse, DRQ/INTRQ.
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

#ifndef WD1770_H
#define WD1770_H

#include <stdint.h>
#include <stdbool.h>
#include <pico/time.h>

/* ========================================================================================
 * WD1770 Register Bit Definitions
 * ======================================================================================== */

/* Status Register (Read from offset 0) */
#define WD1770_STATUS_BUSY          0x01                 // Bit 0: FDC is executing a command
#define WD1770_STATUS_DRQ           0x02                 // Bit 1: Data Request - byte ready (or INDEX pulse in Type I)
#define WD1770_STATUS_TRACK0        0x04                 // Bit 2: Head is at track 0 (Type I only)
#define WD1770_STATUS_LOST_DATA     0x04                 // Bit 2: Host missed DRQ (Type II/III) - shares bit
#define WD1770_STATUS_CRC_ERROR     0x08                 // Bit 3: CRC error in ID or data field
#define WD1770_STATUS_RNF           0x10                 // Bit 4: Record Not Found - sector not found
#define WD1770_STATUS_SEEK_ERROR    0x10                 // Bit 4: Seek failed verification (Type I)
#define WD1770_STATUS_HEAD_LOADED   0x20                 // Bit 5: Head is engaged (Type I)
#define WD1770_STATUS_RECORD_TYPE   0x20                 // Bit 5: Deleted data mark (Type II)
#define WD1770_STATUS_WRITE_PROTECT 0x40                 // Bit 6: Disk is write-protected
#define WD1770_STATUS_NOT_READY     0x80                 // Bit 7: Drive not ready (motor off, no disk)

/* Command Register (Write to offset 0) */
#define WD1770_CMD_RESTORE          0x00                 // Seek to track 0
#define WD1770_CMD_SEEK             0x10                 // Seek to track in Data Register
#define WD1770_CMD_STEP             0x20                 // Step in current direction
#define WD1770_CMD_STEP_IN          0x40                 // Step toward higher track
#define WD1770_CMD_STEP_OUT         0x60                 // Step toward track 0
#define WD1770_CMD_UPDATE_TRACK     0x10                 // Bit 4: Update Track Register after step
#define WD1770_CMD_HEAD_LOAD        0x08                 // Bit 3: Load head (set bit 5)
#define WD1770_CMD_VERIFY           0x04                 // Bit 2: Verify track after seek/step

#define WD1770_CMD_READ_SECTOR      0x80                 // Read one or more sectors
#define WD1770_CMD_WRITE_SECTOR     0xA0                 // Write one or more sectors
#define WD1770_CMD_MULTIPLE         0x10                 // Bit 4: Multiple sector mode

#define WD1770_CMD_READ_ADDRESS     0xC0                 // Read 6-byte ID field
#define WD1770_CMD_READ_TRACK       0xE0                 // Read entire track
#define WD1770_CMD_WRITE_TRACK      0xF0                 // Format track

#define WD1770_CMD_FORCE_INTERRUPT  0xD0                 // Force INTRQ

/* ========================================================================================
 * Constants
 * ======================================================================================== */

#define MAX_SECTOR_SIZE             1024                 // Largest sector size supported
#define MAX_TRACK_SIZE              8192                 // Max track data (32×256)
#define MAX_DISK_SIZE               (80 * 2 * 16 * 256)  // Max supported disk size (640KB)
#define ROTATION_US                 200000               // 300 RPM = 200ms
#define PULSE_WIDTH_US              100000               // Index pulse duration — widened for virtual mode
                                                         // (real: 2ms; virtual: 100ms = 50% duty cycle)
                                                         // ensures fast virtual-mode polling catches it
#define SPIN_UP_US                  500000ULL            // Motor spin-up time (default, real-speed Z80 with tCycSync)

/* Machine types */
#define EINSTEIN_TC01               0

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
 * @brief Complete state of the WD1770 FDC emulation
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

    // --- Disk Image ---
    uint8_t *diskImage;                                  // Pointer to loaded disk image
    uint32_t diskSize;                                   // Total size of image
    int      cylinders;                                  // Number of cylinders
    int      heads;                                      // Number of heads
    int      sectorsPerTrack;                            // Base sectors per track
    int      sectorSize;                                 // Base sector size
    int      sectorStart;                                // First sector number (0 or 1)
    int      machineType;                                // Einstein TC01, etc.
    bool     densityMfm;                                 // true = MFM, false = FM

    // --- File & Async I/O ---
    char    *filename;                                   // Current disk filename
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
    uint32_t *trackOffsets;                              // Array of track start offsets (ExtDSK and D88)
    uint32_t *trackSizes;                                // Array of track data sizes (ExtDSK only)
    int      totalTracks;                                // Total D88 track offset entries
    int      *d88PhysMap;                                // D88: maps physical (cyl*heads+head) → D88 track index (-1=empty)
} t_WD1770;

/* ========================================================================================
 * Public Function Prototypes
 * ======================================================================================== */

/**
 * @brief Initialize the WD1770 controller
 * @param wd Pointer to controller state
 * @param requestQueue Queue to send requests to Core 0
 * @param responseQueue Queue to receive responses
 * @param filename Disk image filename
 * @param diskImage Buffer to load image into
 * @param bufferSize Size of buffer
 * @param machineType EINSTEIN_TC01, etc.
 * @return true on success
 */
bool wd1770_init(t_WD1770 *wd, queue_t *requestQueue, queue_t *responseQueue, const char *filename, uint8_t *diskImage, uint32_t bufferSize, int machineType);

/**
 * @brief Set disk geometry based on machine type
 */
bool wd1770_setDiskSize(t_WD1770 *wd, int machineType);

/**
 * @brief Calculate total disk size in bytes
 */
int wd1770_getDiskSize(t_WD1770 *wd, int machineType);

/**
 * @brief Change currently loaded disk image
 */
void wd1770_changeDisk(t_WD1770 *wd, const char *newFilename, int diskNo);

/**
 * @brief Set current head (0 or 1)
 */
void wd1770_setHead(t_WD1770 *wd, uint8_t head);

/**
 * @brief Set density (0=MFM, 1=FM)
 */
void wd1770_setDensity(t_WD1770 *wd, uint8_t singleDensity);

/**
 * @brief Write to FDC register (Z80 view)
 */
void wd1770_write(t_WD1770 *wd, uint8_t offset, uint8_t val);

/**
 * @brief Read from FDC register (Z80 view)
 */
uint8_t wd1770_read(t_WD1770 *wd, uint8_t offset);

/* ========================================================================================
 * Private Function Prototypes
 * ======================================================================================== */

uint32_t wd1770_getNextRequestId(t_WD1770 *wd);
int wd1770_processDeviceResponses(t_WD1770 *wd, queue_t *responseQueue);
void wd1770_processResponses(t_WD1770 *wd);
bool wd1770_parseExtendedDsk(t_WD1770 *wd);
bool wd1770_parseStandardDsk(t_WD1770 *wd);
bool wd1770_parseD88(t_WD1770 *wd);
void wd1770_setStatusFlag(t_WD1770 *wd, uint8_t flag);
void wd1770_clearStatusFlags(t_WD1770 *wd);
uint8_t wd1770_getStatus(t_WD1770 *wd);
void wd1770_executeCommand(t_WD1770 *wd);
void wd1770_readSector(t_WD1770 *wd);
void wd1770_writeSector(t_WD1770 *wd);
void wd1770_readTrack(t_WD1770 *wd);
void wd1770_writeTrack(t_WD1770 *wd);
void wd1770_readAddress(t_WD1770 *wd);
void wd1770_getTrackParams(t_WD1770 *wd, int track, int head, int *sectors, int *sectorSize);
bool wd1770_findSectorInTrack(t_WD1770 *wd, int track, int head, int sectorId, uint32_t *dataOffset, uint32_t *dataLength, uint8_t *st1, uint8_t *st2);
void wd1770_cleanup(t_WD1770 *wd);

/* Debug trace — call from interface I/O handlers for drive/side/dden ports */
void WD1770_dumpLog(void);
void WD1770_logDriveSel(uint8_t val);
void WD1770_logSideSel(uint8_t val);
void WD1770_logDDENSel(uint8_t val);

#endif  // WD1770_H
