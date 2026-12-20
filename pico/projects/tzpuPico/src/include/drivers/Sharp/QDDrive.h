/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            QDDrive.h
// Created:         Nov 2025
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - QD Drive Emulation for Sharp MZ-700
//                  This file contains the header declarations and constants for logic to emulate
//                  a QD Drive (2.5" Floppy with spiral track) using Z80 SIO.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Nov 2025 v1.0 - Initial write.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify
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

#ifndef QDDRIVE_H
#define QDDRIVE_H

// QD Image Example:
//
// Offset  Data                Meaning
// ------  ----                -------
// 0x00    00                  MARK
// 0x01    16 16               SYNC
// 0x03    a5                  Block Flag
// 0x04    <type>              MZF Header: Type=0x01, "BASIC MZ-5Z008"
// 0x05    00 40               Size = 0x0040 (64 bytes)
// 0x06    42 41 53 49 43      Filename: "BASIC MZ-5Z008"
//         ...                 MZF header continues
//         ff 00 00 00 00      Part of MZF header
//         00 ff ff ff ...     More header + padding
// 0x6a    00
// 0x6b    16 16               NEXT SYNC (after 64 + 6 = 70 bytes from flag)
// 0x6d    a5 05 ff            Next block: Type = 0x05
//         ...                 BASIC program code

// Constants

// Sharp QD values
#define MAX_QD_SIZE          61455U          // Standard QD disk image size (~60KB, compact format)
#define MAX_QD_FORMAT_SIZE   64139U          // Formatted size of a QD (compact).
#define MAX_QDF_SIZE         81920U          // Japanese standard QDF format (full formatted track, 80KB)
#define QDF_HEADER_SIZE      16U             // QDF file header size ("-QD format-" + padding)
#define QDF_FILE_SIZE        (QDF_HEADER_SIZE + MAX_QDF_SIZE)  // Total QDF file size (81936 bytes)
#define QDF_SIGNATURE        "-QD format-"   // QDF file header signature (11 bytes)
#ifndef ROTATION_US
#define ROTATION_US          200000ULL       // 300 RPM spiral track rotation period
#endif
#ifndef PULSE_WIDTH_US
#define PULSE_WIDTH_US       2000ULL         // Index pulse width (1% of rotation)
#endif
#define MAX_HUNT_TIME_US     200000ULL       // Maximum time a hunt for next block should take.
#define QD_MARK_FLAG         0x00            // SYNC marker byte.
#define QD_SYNC_FLAG         0x16            // SYNC byte.
#define QD_ADDR_FLAG         0xA5            // Address of packet after SYNC (0x00,0x16,0x16)

// Status register bits returned to Z80 (used by QD BIOS)
#define QD_BUSY_BIT          0x01            // Drive busy (not used by QD)
#define QD_DRQ_BIT           0x02            // Data Request – byte ready for CPU
#define QD_LOST_DATA_BIT     0x04            // Data lost (overrun/underrun)
#define QD_CRC_ERROR_BIT     0x08            // CRC error during read
#define QD_SEEK_ERROR_BIT    0x10            // Hunt/seek failed
#define QD_WRITE_PROTECT_BIT 0x40            // Disk is write-protected
#define QD_NOT_READY_BIT     0x80            // Drive not ready (no disk, not spun up)

// Operation state
typedef enum
{
    QD_OP_NONE,                              // No active operation
    QD_OP_READ,                              // Reading from spiral track
    QD_OP_WRITE                              // Writing to spiral track
} t_qdOperMode;

// Inter-core async operation tracking
typedef struct
{
    bool     loadPending;                    // True if disk image load is pending
    uint32_t pendingWriteId;                 // Request ID for current pending write
    bool     writePending;                   // True if write to SD is pending
    uint32_t pendingReadId;                  // (unused)
    bool     readPending;                    // (unused)
} t_qdOperation;

// Z80 SIO/2 channel state (exact hardware replica)
typedef struct
{
    uint8_t  pointer;                        // WR0 register pointer (0–7)
    uint8_t  wr[8];                          // Write registers WR0–WR7
    uint8_t  rr[3];                          // Read registers RR0–RR2 (RR3 not used)
} t_sioChannel;

// Main QD drive state.
typedef struct
{
    // General status & control
    uint8_t  statusFlags;                    // QD status register returned to Z80
    uint8_t  dataReg;                        // Last byte written to data port (debug)
    uint8_t  controlA;                       // Last value written to control port A (debug)
    uint8_t  controlB;                       // Last value written to control port B (debug)

    // Position & motor control
    int      currentPosition;                // Current byte offset in spiral track (0–61454)
    bool     motorOn;                        // True when motor is running
    bool     huntActive;                     // True when in Hunt Phase (searching for sync)
    bool     rxEnable;                       // WR3 bit 0 – receiver enabled
    bool     crcEnable;                      // WR3 bit 3 – CRC checking enabled
    uint8_t  syncChar1;                      // WR6 – first sync character (always 0x16)
    uint8_t  syncChar2;                      // WR7 – second sync character (always 0x16)
    uint8_t  syncCount;                      // Counter for detected sync bytes during hunt
    bool     diskLoaded;                     // True when disk image is loaded
    bool     writeProtect;                   // True if disk is write-protected
    bool     sync16bit;                      // WR4 bit 5 – 16-bit sync mode
    bool     drq;                            // Data Request – byte available
    bool     intrq;                          // Interrupt request pending
    bool     busy;                           // Drive busy (not used)
    bool     trackEnded;                     // True when end of track reached
    bool     formatFill;                     // True when next block is format fill (after FNBLK count=0)
    uint8_t  currentBlockType;               // Block type from header (0x00 = MZF header, 0x05 = data)
    uint32_t currentBlockSize;               // Block data size from header
    bool     inBlock;                        // True when inside a block (after A5)
    uint8_t  crcBytesRead;                   // Count of CRC bytes read (for future use)
    uint16_t bytesReadInBlock;               // Bytes read in current block
    uint8_t  postEndBlkDiag;                 // Diagnostic: log N ctrl reads after END_BLK
    bool     inhibit;                        // WR3 bit 1 – sync load inhibit
    uint32_t writeStartPos;                  // Position where current write block started
    uint32_t bytesWritten;                   // Bytes written in current block

    // Disk & file system
    uint8_t *diskImage;                      // Pointer to active disk data (may be offset from diskBuf for QDF).
    uint8_t *diskBuf;                        // Original allocated buffer base (used for loads).
    uint32_t diskBufSize;                    // Allocated buffer size.
    uint32_t diskSize;                       // Active disk image size.
    char    *filename;                       // Current disk filename (for SD save/load)

    // Inter-core communication
    int      machineType;                    // MZ-700 / MZ-800 selector
    queue_t *requestQueue;                   // Queue to core 0 (SD operations)
    queue_t *responseQueue;                  // Queue from core 0
    uint32_t nextRequestId;                  // Monotonic request ID
    t_qdOperation opState;                   // Async operation state

    // Current operation
    t_qdOperMode currentOperation;           // NONE / READ / WRITE

    // Timing
    absolute_time_t lastRotation;            // For index pulse emulation
    absolute_time_t motorStartTime;          // For spin-up delay
    absolute_time_t huntStartTime;           // For hunt timeout

    // SIO channels
    t_sioChannel chA;                        // Channel A – data channel (spiral track)
    t_sioChannel chB;                        // Channel B – motor/status channel
} t_QdDrive;

// Public Prototypes.
int qdGetDiskSize(t_QdDrive *qd, int machineType);
// REAL deck mode paced passthrough for the QD SIO ports - forwards to the physical bus while
// enforcing the chip's inter-access recovery gap. Installed by the interface drivers in REAL mode.
struct Z80CPU;
uint8_t QD_IO_RealPaced(struct Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

bool qdInit(t_QdDrive *qd, queue_t *requestQueue, queue_t *responseQueue, const char *filename, uint8_t *diskImage, uint32_t bufferSize, int machineType);
void qdReset(t_QdDrive *qd);

void qdWrite(t_QdDrive *qd, uint8_t offset, uint8_t val);
uint8_t qdRead(t_QdDrive *qd, uint8_t offset);

void qdChangeDisk(t_QdDrive *qd, const char *newFilename, int diskNo);
void qdWriteDisk(t_QdDrive *qd);
void qdWriteSector(t_QdDrive *qd, uint32_t pos, const uint8_t *data, uint32_t size);

// Internal Prototypes.
void qdSioWriteControl(t_QdDrive *qd, t_sioChannel *ch, uint8_t val, bool isChannelB);
uint8_t qdSioReadControl(t_QdDrive *qd, t_sioChannel *ch, bool isChannelB);
uint32_t qdGetNextRequestId(t_QdDrive *qd);
int qdProcessDeviceResponses(t_QdDrive *qd, queue_t *responseQueue);
void qdProcessResponses(t_QdDrive *qd);
void qdSetStatusFlag(t_QdDrive *qd, uint8_t flag);
void qdClearStatusFlags(t_QdDrive *qd);

#endif  // QDDRIVE_H
