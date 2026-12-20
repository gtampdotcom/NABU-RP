/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1E05.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1E05 Floppy Disk Controller
//                  This file contains setup and driver to mimic an MZ-1E05 Floppy Disk Controller.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the z80 struct.
//                  Aug 2026      - Prototype for MZ1E05_IO_A10Toggle (TZFS floppy-boot FDC A10-toggle fetch
//                                  handler). TZFS v1.8.3.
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

#ifndef MZ1E05_H
#define MZ1E05_H

#include "drivers/Sharp/WD1773.h"

// Constants.
#define MAX_MZ1E05_DISK_DRIVES 2  // Maximum number of Disk Drives attached to the MZ1E05 board.
#define MZ1E05_DEFAULT_BASE    0xD8 // Default I/O base: base+0..3 WD1773, +4 DriveSel, +5 SideSel, +6 DDEN/MFM.

enum t_MZ1E05DiskCtrl
{
    FDC_NO_FILE = 0,          // No file defined as disk image.
    FDC_FILE_NOT_LOADED = 1,  // File has not been loaded into RAM.
};

// Per-drive cached disk/format state. The single WD1773 controller context is swapped to/from these
// entries on drive-select so every drive keeps its own image and parsed geometry (drive d's buffer =
// disk + d*bufSizePerDrive), so loading drive D no longer clobbers drive C. (No data-inversion fields:
// the MZ-700 FDC is all 256-byte MFM, unlike the MZ-80K's 128-byte single-density disks.)
typedef struct
{
    bool      available;                     // A heap buffer was allocated for this drive (else CHGD/access errors).
    bool      loaded;                        // An image is currently resident.
    uint8_t  *diskImage;                     // This drive's region within mz1e05Ctrl->disk (NULL if unavailable).
    uint32_t  diskSize;                      // Size of the loaded image.
    int       cylinders;                     // Parsed geometry.
    int       heads;
    int       sectorsPerTrack;
    int       sectorSize;
    bool      isExtendedDsk;                 // Format flags.
    bool      isD88;
    bool      densityMfm;
    uint32_t *trackOffsets;                  // ExtDSK/D88 format tables (owned per drive).
    uint32_t *trackSizes;
    int      *d88PhysMap;
    int       totalTracks;
} t_MZ1E05Drive;

// Struct for the MZ-1E05 Floppy Disk Interface with ROM.
typedef struct
{
    t_WD1773 fdc;                            // FDC Controller instance (holds the active drive's context).
    uint8_t *disk;                           // Heap block holding all drives' images (drive d = disk + d*bufSizePerDrive).
    char *diskName[MAX_MZ1E05_DISK_DRIVES];  // Filename of the disk on the ESP32 SD card.
    enum t_MZ1E05DiskCtrl diskctl;           // Disk control.
    t_MZ1E05Drive drive[MAX_MZ1E05_DISK_DRIVES]; // Per-drive cached state.
    int      currentDrive;                   // Drive whose context is currently loaded into fdc.
    int      numDrivesAvail;                 // Drives with an allocated buffer (capped when heap is short).
    uint32_t bufSizePerDrive;                // Bytes reserved per drive region.
    int      loadingDrive;                   // Drive that a pending async load targets (-1 = none).
    uint8_t  ioBase;                         // I/O base port of the 7-register block (default 0xD8; ioMap-relocatable).
} t_MZ1E05;

// Public prototypes.
uint8_t MZ1E05_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ1E05_Reset(t_Z80CPU *cpu);
uint8_t MZ1E05_PollCB(t_Z80CPU *cpu);
uint8_t MZ1E05_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1E05_IO_WD1773(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1E05_IO_DriveSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1E05_IO_SideSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1E05_IO_DDENSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1E05_IO_A10Toggle(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ1E05_H
