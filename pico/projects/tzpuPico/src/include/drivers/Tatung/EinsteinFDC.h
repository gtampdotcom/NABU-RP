/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            EinsteinFDC.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Einstein TC-01 FDC Interface
//                  WD1770 FDC emulation for the Tatung Einstein TC-01.
//                  Ports 0x18-0x1B (WD1770), port 0x23 (drive select + side).
//                  Physical disk imaging: read/write floppy ↔ CPC DSK file.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef EINSTEINFDC_H
#define EINSTEINFDC_H

#include "drivers/Tatung/WD1770.h"
#include "drivers/Tatung/EinsteinTC01.h"

// Disk imaging constants.
#define EDSK_HEADER_SIZE        256                        // CPC DSK disk header.
#define EDSK_TRACK_HDR_SIZE     256                        // CPC DSK Track-Info header.
#define EDSK_TRACK_DATA_SIZE    (EINSTEIN_DISK_SPT * EINSTEIN_DISK_SECSZ)
#define EDSK_TRACK_SIZE         (EDSK_TRACK_HDR_SIZE + EDSK_TRACK_DATA_SIZE)
#define EDSK_MAX_RETRIES        10                         // Read retries per sector.

// Disk imaging state.
typedef struct
{
    bool     readArmed;                                    // Read imaging armed (floppy → SD).
    bool     writeArmed;                                   // Write imaging armed (SD → floppy).
    bool     active;                                       // Imaging in progress.
    bool     writeLoadPending;                             // Waiting for DSK file load from SD.
    char     filename[112];                                // Filename on SD card.
    int      cylinders;                                    // Geometry (0 = auto-detect/default).
    int      heads;
} t_EinsteinDskImg;

// Per-drive cached disk state — avoids SD card reload on drive switch.
typedef struct
{
    bool      loaded;                                      // Image loaded into PSRAM buffer.
    uint32_t  diskSize;                                    // Image size in bytes.
    bool      isExtendedDsk;                               // ExtDSK or StdDSK format.
    bool      isD88;                                       // D88 native format.
    uint32_t *trackOffsets;                                // Track offset table (ExtDSK/D88).
    uint32_t *trackSizes;                                  // Track size table (ExtDSK).
    int      *d88PhysMap;                                  // D88 physical mapping.
    int       totalTracks;                                 // Total tracks.
    int       cylinders;                                   // Geometry from image.
    int       heads;
    bool      writeProtect;                                // Write protect flag.
} t_EinsteinDriveCache;

// Struct for the Einstein FDC Interface.
typedef struct
{
    t_WD1770    fdc;                                       // FDC controller instance (virtual mode).
    uint8_t     *disk[EINSTEIN_MAX_DRIVES];                // Disk drive image buffers in PSRAM.
    char        *diskName[EINSTEIN_MAX_DRIVES];            // Filenames on ESP32 SD card.
    uint8_t     driveSelect;                               // Current drive select register.
    bool        motorOn;                                   // Motor state.
    int         currentDrive;                              // Currently selected virtual drive (0-based).
    t_EinsteinDriveCache driveCache[EINSTEIN_MAX_DRIVES];  // Per-drive parsed format state.
    t_EinsteinDskImg dskImg;                               // Disk imaging state.
} t_EinsteinFDC;

// Public prototypes.
uint8_t EinsteinFDC_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t EinsteinFDC_Reset(t_Z80CPU *cpu);
uint8_t EinsteinFDC_PollCB(t_Z80CPU *cpu);
uint8_t EinsteinFDC_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

#endif  // EINSTEINFDC_H
