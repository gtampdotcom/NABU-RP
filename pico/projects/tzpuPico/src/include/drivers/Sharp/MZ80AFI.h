/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80AFI.h
// Created:         Apr 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ80AFI Floppy Disk Controller
//                  This file contains setup and driver to mimic an MZ-80A Floppy Disk Controller.
//                  The MZ80AFI is functionally similar to the MZ-1E05 but intended for the MZ-80A.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Apr 2026 v1.0 - Initial write based on MZ-1E05.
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

#ifndef MZ80AFI_H
#define MZ80AFI_H

#include "drivers/Sharp/WD1773.h"

// Constants.
#define MAX_MZ80AFI_DISK_DRIVES 2  // Maximum number of Disk Drives attached to the MZ80AFI board.

enum t_MZ80AFIDiskCtrl
{
    MZ80AFI_FDC_NO_FILE = 0,          // No file defined as disk image.
    MZ80AFI_FDC_FILE_NOT_LOADED = 1,  // File has not been loaded into RAM.
};

// Per-drive cached disk/format state. The single WD1773 controller context is swapped to/from these
// entries on drive-select (see mz80afi_saveDrive/mz80afi_restoreDrive in MZ80AFI.c) so every drive
// keeps its own image and parsed geometry. Each drive's buffer is a region of the heap-allocated
// disk block (drive d = disk + d*bufSizePerDrive), so loading drive D no longer clobbers drive C.
typedef struct
{
    bool      available;                        // A heap buffer was allocated for this drive (else CHGD/access errors).
    bool      loaded;                           // An image is currently resident.
    uint8_t  *diskImage;                        // This drive's region within mz80afiCtrl->disk (NULL if unavailable).
    uint32_t  diskSize;                         // Size of the loaded image.
    int       cylinders;                        // Parsed geometry.
    int       heads;
    int       sectorsPerTrack;
    int       sectorSize;
    bool      isExtendedDsk;                    // Format flags.
    bool      isD88;
    bool      densityMfm;
    uint32_t *trackOffsets;                     // ExtDSK/D88 format tables (owned per drive).
    uint32_t *trackSizes;
    int      *d88PhysMap;
    int       totalTracks;
    bool      dataInvert;                       // MZ-80K (false=cancel reg3) vs MZ-80A-family (true).
    uint8_t   secSizeCode;                      // sectorSize/128, reported to the CBIOS at port 0xDF.
} t_MZ80AFIDrive;

// Struct for the MZ80AFI Floppy Disk Interface with ROM.
typedef struct
{
    t_WD1773 fdc;                               // FDC Controller instance (holds the active drive's context).
    uint8_t *disk;                              // Heap block holding all drives' images (drive d = disk + d*bufSizePerDrive).
    char *diskName[MAX_MZ80AFI_DISK_DRIVES];    // Filename of the disk on the ESP32 SD card.
    enum t_MZ80AFIDiskCtrl diskctl;             // Disk control.
    t_MZ80AFIDrive drive[MAX_MZ80AFI_DISK_DRIVES]; // Per-drive cached state.
    int      currentDrive;                      // Drive whose context is currently loaded into fdc.
    int      numDrivesAvail;                    // Drives with an allocated buffer (capped when heap is short).
    uint32_t bufSizePerDrive;                   // Bytes reserved per drive region.
    int      loadingDrive;                      // Drive that a pending async load targets (-1 = none).
} t_MZ80AFI;

// Public prototypes.
uint8_t MZ80AFI_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ80AFI_Reset(t_Z80CPU *cpu);
uint8_t MZ80AFI_PollCB(t_Z80CPU *cpu);
uint8_t MZ80AFI_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ80AFI_IO_A10Toggle(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80AFI_IO_WD1773(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80AFI_IO_DriveSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80AFI_IO_SideSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80AFI_IO_DDENSel(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ80AFI_IO_SecInfo(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ80AFI_H
