/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ8BFI.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-8BFI / E0054PA Floppy Disk Controller
//                  This file contains setup and driver for the MZ-2000 Floppy Disk Interface
//                  (MZ-8BFI / E0054PA). Same FDC hardware as the MZ-1E05 but without a driver ROM
//                  (the FDC code resides in the MZ-2000 IPL ROM).
//
//                  I/O ports:
//                    0xD8-0xDB : MB8866 (WD1773 compatible) FDC registers
//                    0xDC      : Drive select and motor control
//                    0xDD      : Side select
//                    0xDE      : Double density enable
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ-1E05 driver.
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

#ifndef MZ8BFI_H
#define MZ8BFI_H

#include "drivers/Sharp/WD1773.h"

// Constants.
#define MAX_MZ8BFI_DISK_DRIVES 2  // 2 virtual drives — 4 would exhaust 8MB PSRAM heap.

enum t_MZ8BFIDiskCtrl
{
    MZ8BFI_FDC_NO_FILE = 0,          // No file defined as disk image.
    MZ8BFI_FDC_FILE_NOT_LOADED = 1,  // File has not been loaded into RAM.
};

// Per-drive cached disk/format state. The single WD1773 controller context is swapped to/from these
// entries on drive-select so every drive keeps its own image and parsed geometry (drive d's buffer =
// disk + d*bufSizePerDrive), so loading drive D no longer clobbers drive C.
typedef struct
{
    bool      available;                      // A heap buffer was allocated for this drive (else CHGD/access errors).
    bool      loaded;                         // An image is currently resident.
    uint8_t  *diskImage;                      // This drive's region within mz8bfiCtrl->disk (NULL if unavailable).
    uint32_t  diskSize;                       // Size of the loaded image.
    int       cylinders;                      // Parsed geometry.
    int       heads;
    int       sectorsPerTrack;
    int       sectorSize;
    bool      isExtendedDsk;                  // Format flags.
    bool      isD88;
    bool      densityMfm;
    uint32_t *trackOffsets;                   // ExtDSK/D88 format tables (owned per drive).
    uint32_t *trackSizes;
    int      *d88PhysMap;
    int       totalTracks;
} t_MZ8BFIDrive;

// Physical floppy <-> D88 imaging state (dskimage debug-shell command). On real MZ-2000/2500
// hardware this drives the actual MB8877 (via Z80CPU_read/writePhysicalIO at 0xD8-0xDE) to read a
// disk to a .d88 file on the SD card, or write a .d88 file back to the disk.
typedef struct
{
    char      filename[96];                   // Target .d88 filename on the SD card.
    int       drive;                          // Physical drive to image (0-3).
    int       cylinders;                      // Geometry (0 = machine default).
    int       heads;
    int       spt;                            // Sectors/track (0 = default 16 for 2DD).
    int       secSize;                        // Bytes/sector (0 = default 256 for 2DD).
    bool      readArmed;                       // Read (floppy -> file) requested via dskimage read.
    bool      writeArmed;                      // Write (file -> floppy) requested via dskimage write.
    bool      writeLoadPending;                // Awaiting async .d88 load from SD before writing.
    bool      active;                          // Imaging operation in progress.
    uint8_t  *buf;                             // Scratch for D88 assembly (free PSRAM bank pool region).
    uint32_t  bufSize;                         // Size of buf.
} t_MZ8BFIDskImg;

// Struct for the MZ-8BFI / E0054PA Floppy Disk Interface (no ROM).
typedef struct
{
    t_WD1773 fdc;                             // FDC Controller instance (holds the active drive's context).
    uint8_t *disk;                            // Heap block holding all drives' images (drive d = disk + d*bufSizePerDrive).
    char *diskName[MAX_MZ8BFI_DISK_DRIVES];   // Filename of the disk on the ESP32 SD card.
    enum t_MZ8BFIDiskCtrl diskctl;            // Disk control.
    t_MZ8BFIDrive drive[MAX_MZ8BFI_DISK_DRIVES]; // Per-drive cached state.
    int      currentDrive;                    // Drive whose context is currently loaded into fdc.
    int      numDrivesAvail;                  // Drives with an allocated buffer (capped when heap is short).
    uint32_t bufSizePerDrive;                 // Bytes reserved per drive region.
    int      loadingDrive;                    // Drive that a pending async load targets (-1 = none).
    t_MZ8BFIDskImg dskImg;                    // Physical floppy <-> D88 imaging state.
} t_MZ8BFI;

// Machine type for FDC geometry — set by persona driver before calling MZ8BFI_Init.
// Defaults to MZ_2000 if not set. Values from MZ.h: MZ_80B, MZ_2000, MZ_2200, MZ_2500.
extern int MZ8BFI_machineType;

// Public prototypes.
uint8_t MZ8BFI_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ8BFI_Reset(t_Z80CPU *cpu);
uint8_t MZ8BFI_PollCB(t_Z80CPU *cpu);
uint8_t MZ8BFI_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ8BFI_IO_WD1773(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ8BFI_IO_DriveSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ8BFI_IO_SideSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ8BFI_IO_DDENSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ8BFI_H
