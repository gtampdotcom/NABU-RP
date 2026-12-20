/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            T3444M.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Toshiba T3444M / T3444A Floppy Disk Controller Emulation Header
//
//                  Register-level emulation of the Toshiba T3444M FDC used in the Sharp MZ-80FD /
//                  MZ-80FIO floppy disk interface for the MZ-80K/C/1200. Unlike the Western Digital
//                  WD17xx family the T3444M is a 4-bit microcontroller based controller with a
//                  command/status/track/sector/data register set and a host-driven RQM handshake.
//
//                  FM single density, 35 cylinders x 2 heads x 16 sectors x 128 bytes/sector.
//
//                  The disk-image backend (Extended CPC .DSK load/parse, sector lookup and async
//                  SD I/O via the Pico inter-core queues) is shared with the WD1773 driver by
//                  embedding a t_WD1773 instance — only the T3444M register/command protocol is
//                  implemented here.
//
// Credits:         T3444A/T3444M command set and status semantics cross-referenced against
//                  Takeda Toshiya's Common Source Code Project (t3444a.cpp / mz80fio.cpp, GPL),
//                  and the Sharp MZ-80FIO Boot ROM (FDIF.ROM) disassembly.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef T3444M_H
#define T3444M_H

#include <stdint.h>
#include <stdbool.h>
#include <pico/time.h>
#include "drivers/Sharp/WD1773.h"

/* ========================================================================================
 * T3444M Status Register Result Codes (low 3 bits of the internal status byte)
 * ======================================================================================== */
#define T3444M_STA_FDC_READY    0x08    // 1 = Ready (command complete / idle), 0 = Busy
#define T3444M_STA_SUCCESS      0x00    // Command successfully executed
#define T3444M_STA_DATA_ERROR   0x01    // Error in data field (CRC)
#define T3444M_STA_ID_MISSING   0x02    // ID field is missing (record not found)
#define T3444M_STA_LAST_SECTOR  0x03    // Terminated at the last sector of the track
#define T3444M_STA_SUCCESS_DDM  0x04    // Success and deleted-data address mark detected
#define T3444M_STA_ID_ERROR     0x05    // Track address in ID field is 0xff (defective track)
#define T3444M_STA_CMD_ERROR    0x06    // Illegal command / drive not ready / write protected
#define T3444M_STA_SEEK_ERROR   0x07    // Seek error

/* ========================================================================================
 * T3444M Command Codes (written to the command register, low 4 bits)
 * On the MZ-80FIO the command byte is presented on the high nibble of port 0xFA.
 * ======================================================================================== */
#define T3444M_CMD_SEEK_ZERO        0x00    // Seek to track 0 (restore / recalibrate)
#define T3444M_CMD_SENSE_DRV_STAT   0x01    // Sense drive status
#define T3444M_CMD_SEEK             0x03    // Seek
#define T3444M_CMD_READ             0x05    // Read data
#define T3444M_CMD_SEEK_READ        0x07    // Seek and read data
#define T3444M_CMD_WRITE_ID         0x08    // Write index/ID (format track)
#define T3444M_CMD_WRITE            0x09    // Write data
#define T3444M_CMD_SEEK_WRITE_ID    0x0A    // Seek and write index/ID
#define T3444M_CMD_SEEK_WRITE       0x0B    // Seek and write data
#define T3444M_CMD_WRITE_DDM        0x0D    // Write data with deleted data address mark
#define T3444M_CMD_SEEK_WRITE_DDM   0x0F    // Seek and write data with deleted data address mark

/* Maximum sectors per track on the MZ-80FD (T3444M single density). */
#define T3444M_SECTORS_IN_TRACK     16

/* The T3444M addresses up to 4 drives. */
#define T3444M_MAX_DRIVES           4

/* ========================================================================================
 * T3444M controller state
 * ======================================================================================== */
typedef struct
{
    t_WD1773 drive[T3444M_MAX_DRIVES];  // Per-drive disk-image backends (image buffer, parse, sector lookup, SD I/O).

    // --- T3444M core registers ---
    uint8_t  status;            // Internal status: bit3 = FDC_READY, low 3 bits = result code.
    uint8_t  cmdreg;            // Current command (0-15).
    uint8_t  trkreg;            // Track register (0-127).
    uint8_t  secreg;            // Sector register (1-16).
    uint8_t  datareg;           // Data register.
    uint8_t  drvreg;            // Selected drive (0-3).
    uint8_t  sidereg;           // Selected side (0/1).
    bool     timerflag;         // Seek timing flag (bit7 of track-register write).

    // --- Transfer state ---
    int      trackPos[4];       // Per-drive physical head position.
    int      index;             // Byte index within the current sector buffer.
    int      sectorSize;        // Size of the sector currently being transferred.
    bool     rqm;               // Data request: a byte is ready to transfer.
    bool     nowSearch;         // Command issued and searching (FDC busy, no data yet).
    bool     motorOn;           // Drive selected / motor running.
    bool     tnd;               // Terminate signal latched from the host (A12 of an IN to 0xF8).

    // --- Format (WRITE_ID) staging ---
    uint8_t  sectorId[T3444M_SECTORS_IN_TRACK * 4];  // C,H,R,N for each sector during a format.

    bool     isPhysical;        // True when the real MZ-80FIO hardware is present on the bus.
} t_T3444M;

/* ========================================================================================
 * Public function prototypes
 * ======================================================================================== */

// Initialise the controller and queue the initial disk-image load for each populated drive.
// diskNames[] holds up to numDrives filenames (NULL or "" = empty drive). diskBuf is a single
// contiguous buffer sliced into numDrives slots of bufPerDrive bytes each.
bool t3444m_init(t_T3444M *t, queue_t *requestQueue, queue_t *responseQueue, char *const diskNames[], int numDrives, uint8_t *diskBuf, uint32_t bufPerDrive, int machineType);

// Disk-image size for the given machine type (buffer sizing helper).
int  t3444m_getDiskSize(t_T3444M *t, int machineType);

// Change the currently loaded disk image (asynchronous load).
void t3444m_changeDisk(t_T3444M *t, const char *newFilename, int diskNo);

// Drain inter-core responses (disk load complete / sector write complete).
void t3444m_processResponses(t_T3444M *t);

// MZ-80FIO port handlers (Z80 view, already de-inverted by the interface layer if required).
void     t3444m_writeSector(t_T3444M *t, uint8_t val);   // OUT 0xF8 — sector register (+ side bit for T3444M).
void     t3444m_writeTrack(t_T3444M *t, uint8_t val);    // OUT 0xF9 — track register (+ timer flag).
void     t3444m_writeCommand(t_T3444M *t, uint8_t cmd);  // OUT 0xFA high nibble — command register.
void     t3444m_writeData(t_T3444M *t, uint8_t val);     // OUT 0xFB — data register.
uint8_t  t3444m_readStatusF9(t_T3444M *t);               // IN  0xF9 — DRDY/CRDY/RQM status.
uint8_t  t3444m_readResultFA(t_T3444M *t);               // IN  0xFA — (status & 0x0F) << 4 result nibble.
uint8_t  t3444m_readData(t_T3444M *t);                   // IN  0xFB — data register.
void     t3444m_selectF8(t_T3444M *t, uint16_t addr);    // IN  0xF8 — latch drive/motor/tnd from A8-A15.

#endif  // T3444M_H
