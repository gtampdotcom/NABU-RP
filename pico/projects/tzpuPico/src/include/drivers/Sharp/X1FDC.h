/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            X1FDC.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp X1 / X1 Turbo built-in Floppy Disk Controller.
//                  Virtual MB8877A (WD1793-compatible) 5.25" FDC for the Sharp X1 family. Presents SD-card
//                  disk images to a physical (or virtual) X1 through the built-in FDC ports 0xFF8-0xFFF.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write based on MZ80AFI (WD1773 engine), adapted for the X1 port map.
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

#ifndef X1FDC_H
#define X1FDC_H

#include "drivers/Sharp/WD1773.h"

// Constants.
#define MAX_X1FDC_DISK_DRIVES   4      // The X1 Turbo supports up to 4 drives (heap-capped at Init if short).

// Largest geometry any X1 floppy format reaches, used only to size the per-drive image buffer.  The disk
// menu offers 320K 2D, 640K 2DD, 1M 2HD, 1M 2D-256 and 240K 1S-128; the 1M formats are the demanding ones
// at 77 cylinders and 26 sectors per track.  Actual geometry is always read from the image itself on load.
#define X1FDC_MAX_CYLINDERS     77
#define X1FDC_MAX_HEADS         2
#define X1FDC_MAX_SPT           26

// X1 built-in FDC port map (16-bit I/O ports; the X1 partially decodes so these are the canonical bases).
//   0xFF8  MB8877A status (R) / command (W)
//   0xFF9  MB8877A track register
//   0xFFA  MB8877A sector register
//   0xFFB  MB8877A data register
//   0xFFC  (W) motor/side/drive latch: bit7 MON, bit4 SIDE1, bits1:0 DRVSEL
//   0xFFC-0xFFF (R) density/media select: FFC=FM, FFD=MFM, FFE=2HD, FFF=2D/2DD
#define X1FDC_REG_BASE          0x0FF8 // WD1773 register block base (FF8-FFB).
#define X1FDC_LATCH_PORT        0x0FFC // Motor/side/drive latch (write) + density select (read).
#define X1FDC_DENS_FM           0x0FFC
#define X1FDC_DENS_MFM          0x0FFD
#define X1FDC_DENS_2HD          0x0FFE
#define X1FDC_DENS_2D2DD        0x0FFF

// Z80 DMA (turbo).  The chip is a catalogue device (drivers/Z80DMA.c) declared by the persona; these are the
// ports it answers on, which this driver only needs so it can unhook them in REAL deck mode.
// This card's own pins in the interlink signal table.  The persona wires them, e.g.
//     "interlink": [ { "dst": "fddma.RDY", "src": [ "x1fdc.DRQ" ] } ]
#define X1FDC_SIGNAL_ID         "x1fdc"
enum { X1FDC_PIN_DRQ = 0, X1FDC_PIN_INTRQ, X1FDC_PIN_COUNT };

#define X1FDC_DMA_BASE          0x1F80
#define X1FDC_DMA_TOP           0x1F8F

// What the host last selected by READING 0FFEH / 0FFFH.  The X1 turbo picks its media (and therefore its data
// rate) that way, and a BIOS discovers what is in the drive by selecting one, trying a read, and switching if
// that fails.  Until a select is seen we cannot know, so nothing is enforced.
enum t_X1FDCMedia
{
    X1FDC_MEDIA_UNKNOWN = 0,
    X1FDC_MEDIA_2D2DD   = 1,    // 0FFFH read - 250kbit/s.
    X1FDC_MEDIA_2HD     = 2,    // 0FFEH read - 500kbit/s.
};

enum t_X1FDCDiskCtrl
{
    X1FDC_NO_FILE = 0,          // No file defined as disk image.
    X1FDC_FILE_NOT_LOADED = 1,  // File has not been loaded into RAM.
};

// Physical floppy <-> disk-image state for the `dskimage` debug-shell command. The X1 is unusual in that
// most of its software circulates as disk images while the machines themselves often have no way to make a
// bootable floppy - so being able to write a real disk from an image (and archive an original) matters
// beyond the virtual FDC. This drives the machine's OWN MB8877A directly through Z80CPU_read/writePhysicalIO
// at 0FF8H-0FFFH, independently of the emulated controller, in either deck mode.
typedef struct
{
    char      filename[96];     // Image filename on the SD card. Extension picks the format: .d88 = D88,
                                // anything else (.2d, .2dd, .dsk, .img) = a flat sector dump.
    int       drive;            // Physical drive to image (0-3).
    int       cylinders;        // Read geometry (0 = the machine default, 2D 40x2x16x256).
    int       heads;
    int       spt;              // Sectors per track.
    int       secSize;          // Bytes per sector.
    int       density;          // DBGSH_DENSITY_* — AUTO/MFM select MFM, FM selects single density.
    bool      probeArmed;       // Read-only ID survey requested (writes nothing).
    bool      readArmed;        // Read (floppy -> file) requested.
    bool      writeArmed;       // Write (file -> floppy) requested.
    bool      writeLoadPending; // Awaiting the async image load from SD before writing.
    bool      active;           // An imaging operation is in progress.
    uint32_t  loadedSize;       // Bytes the async load actually delivered (sizes a flat image's geometry).
    uint8_t  *buf;              // Scratch for image assembly (free PSRAM bank pool region).
    uint32_t  bufSize;          // Size of buf.
} t_X1FDCDskImg;

// Per-drive cached disk/format state. The single WD1773 controller context is swapped to/from these
// entries on drive-select so every drive keeps its own image and parsed geometry.
typedef struct
{
    bool      available;                        // A heap buffer was allocated for this drive.
    bool      loaded;                           // An image is currently resident.
    uint8_t  *diskImage;                        // This drive's region within x1fdcCtrl->disk.
    uint32_t  diskSize;
    int       cylinders;
    int       heads;
    int       sectorsPerTrack;
    int       sectorSize;
    bool      isExtendedDsk;
    bool      isD88;
    bool      densityMfm;
    uint32_t *trackOffsets;
    uint32_t *trackSizes;
    int      *d88PhysMap;
    int       totalTracks;
} t_X1FDCDrive;

// Control structure for the X1 built-in FDC.
typedef struct
{
    t_WD1773 fdc;                               // WD1773 (MB8877A) engine instance.
    uint8_t *disk;                              // Heap block holding all drives' images (drive d = disk + d*bufSizePerDrive).
    char *diskName[MAX_X1FDC_DISK_DRIVES];      // Filename of the disk on the ESP32 SD card.
    enum t_X1FDCDiskCtrl diskctl;
    t_X1FDCDrive drive[MAX_X1FDC_DISK_DRIVES];
    int      currentDrive;
    int      numDrivesAvail;
    uint32_t bufSizePerDrive;
    int      loadingDrive;
    uint8_t  latch;                             // Last value written to the 0xFFC latch (motor/side/drive).
    int      mediaSel;                          // t_X1FDCMedia - what the host last selected by reading FFE/FFF.
    int      mediaTrace;                        // Media-select lines still to log (bounded; this is a hot path).
    t_X1FDCDskImg dskImg;                       // Physical floppy <-> disk-image state (dskimage command).
    int      sigBase;                           // First handle of this card's pins in the signal table.
    bool     dmaRdyLevel;                       // DRQ level last published, so only CHANGES are driven.
} t_X1FDC;

// Public prototypes.
uint8_t X1FDC_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t X1FDC_Reset(t_Z80CPU *cpu);
uint8_t X1FDC_PollCB(t_Z80CPU *cpu);
uint8_t X1FDC_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t X1FDC_IO_WD1773(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);   // FF8-FFB register access.
uint8_t X1FDC_IO_Latch(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);    // FFC-FFF latch/density.

#endif  // X1FDC_H
