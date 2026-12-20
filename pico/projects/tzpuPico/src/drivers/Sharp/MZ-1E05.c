/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1E05.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ700 - MZ-1E05 Floppy Disk Controller
//                  This file contains setup and driver to mimic a Sharp MZ-1E05 Floppy Disk Controller.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2025 v1.0 - Initial write.
//                  Aug 2026      - Added MZ1E05_IO_A10Toggle, the FDC hardware-acceleration fetch handler (DRQ
//                                  ORed with ROM address line A10) installed at 0xF3FE/0xF7FE, so TZFS's DSKREAD
//                                  (INI on the WD1773 data port 0xDB) can boot MZ-80A/MZ-700/MZ-800 floppies from
//                                  within TZFS. TZFS v1.8.3.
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

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <unistd.h>            // sbrk() — used to measure free PSRAM heap for drive auto-sizing.
#include <pico/printf.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/MZ-1E05.h"

t_MZ1E05 *mz1e05Ctrl;  // Control structure for the MZ-1E05 Floppy Disk Interface.

// -----------------------------------------------------------------------------------------------
// Multi-drive support. The WD1773 emulation holds a single disk image; to let drives C:/D:/... be
// independent we keep one cache entry per drive (mz1e05Ctrl->drive[]) carved from the heap disk
// block, and swap the active context in/out on drive-select. Mirrors the MZ80AFI implementation.
// -----------------------------------------------------------------------------------------------

// Save the live WD1773 context into drive[d]'s cache (call before switching the active drive away).
static void MZ1E05_saveDrive(int d)
{
    if (!mz1e05Ctrl || d < 0 || d >= MAX_MZ1E05_DISK_DRIVES)
        return;
    t_WD1773      *wd = &mz1e05Ctrl->fdc;
    t_MZ1E05Drive *c  = &mz1e05Ctrl->drive[d];
    c->loaded          = wd->diskLoaded;
    c->diskImage       = wd->diskImage;
    c->diskSize        = wd->diskSize;
    c->cylinders       = wd->cylinders;
    c->heads           = wd->heads;
    c->sectorsPerTrack = wd->sectorsPerTrack;
    c->sectorSize      = wd->sectorSize;
    c->isExtendedDsk   = wd->isExtendedDsk;
    c->isD88           = wd->isD88;
    c->densityMfm      = wd->densityMfm;
    c->trackOffsets    = wd->trackOffsets;
    c->trackSizes      = wd->trackSizes;
    c->d88PhysMap      = wd->d88PhysMap;
    c->totalTracks     = wd->totalTracks;
    debugf("MZ1E05:saveDrive %d img=%p loaded=%d cyl=%d trk=%d ext=%d offs=%p sz=%p\r\n",
           d, (void *) wd->diskImage, wd->diskLoaded, wd->cylinders, wd->totalTracks,
           wd->isExtendedDsk, (void *) wd->trackOffsets, (void *) wd->trackSizes);
}

// Load drive[d]'s cache into the live WD1773 context (call after switching to drive d). Points the
// controller at drive d's heap region and restores its geometry and format tables.
static void MZ1E05_restoreDrive(int d)
{
    if (!mz1e05Ctrl || d < 0 || d >= MAX_MZ1E05_DISK_DRIVES)
        return;
    t_WD1773      *wd = &mz1e05Ctrl->fdc;
    t_MZ1E05Drive *c  = &mz1e05Ctrl->drive[d];
    wd->diskImage      = c->diskImage;
    wd->diskLoaded     = c->available ? c->loaded : false;   // Unbuffered drive always reads as no-disk.
    wd->diskSize       = c->diskSize;
    wd->cylinders      = c->cylinders;
    wd->heads          = c->heads;
    wd->sectorsPerTrack = c->sectorsPerTrack;
    wd->sectorSize     = c->sectorSize;
    wd->isExtendedDsk  = c->isExtendedDsk;
    wd->isD88          = c->isD88;
    wd->densityMfm     = c->densityMfm;
    wd->trackOffsets   = c->trackOffsets;
    wd->trackSizes     = c->trackSizes;
    wd->d88PhysMap     = c->d88PhysMap;
    wd->totalTracks    = c->totalTracks;
    // Filename drives sector write-back, so it must follow the active drive's image.
    if (wd->filename) { free((void *) wd->filename); wd->filename = NULL; }
    if (mz1e05Ctrl->diskName[d]) wd->filename = strdup(mz1e05Ctrl->diskName[d]);
    debugf("MZ1E05:restoreDrive %d avail=%d img=%p loaded=%d cyl=%d trk=%d ext=%d offs=%p sz=%p\r\n",
           d, c->available, (void *) wd->diskImage, wd->diskLoaded, wd->cylinders, wd->totalTracks,
           wd->isExtendedDsk, (void *) wd->trackOffsets, (void *) wd->trackSizes);
}

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-1E05 Floppy Disk Interface Board.
// Description: A Floppy Drive interface including driver ROM to allow use of Floppy Disk Drives.
// -----------------------------------------------------------------------------------------------

// Runtime deck mode: true = REAL physical passthrough (web GUI Virtual<->Real toggle), false = virtual
// emulation. Only meaningful when the interface was configured VIRTUAL (physical-configured = early return).
static bool mz1e05Real = false;

// Install (or remove) the virtual FDC's I/O-port handlers, relative to the (possibly relocated) base port.
// Removing sets the entries back to NULL, which makes Z80CPU_read/writeIO fall through to the physical bus -
// i.e. the REAL FDC hardware decodes the ports. Used at Init and by the Virtual<->Real deck toggle.
// WD1773     base+0 Status
//            base+1 Track
//            base+2 Sector
//            base+3 Data
// Drive Sel  base+4 D2 = 1 (enable), D1:D0 Drive 0-3, D7 High = Motor On
// Side  Sel  base+5 D0 = Side
// MFM Mode   base+6 D0 = Mode, 0 = DDEN Enable
static void mz1e05_installIOHooks(t_Z80CPU *cpu, bool install)
{
    uint8_t base = mz1e05Ctrl->ioBase;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xff;
        if (port >= base && port < (uint8_t)(base + 4))
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ1E05_IO_WD1773 : NULL;
        if (port == (uint8_t)(base + 4))
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ1E05_IO_DriveSel : NULL;
        if (port == (uint8_t)(base + 5))
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ1E05_IO_SideSel : NULL;
        if (port == (uint8_t)(base + 6))
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ1E05_IO_DDENSel : NULL;
    }
}

// Switch the FDC between VIRTUAL (emulated WD1773 over SD disk images) and REAL (physical passthrough to a
// real MZ-1E05/SFD700 card) at runtime - the web GUI Floppy-menu toggle. The port hooks are removed so the
// real card decodes the registers; the A10/FDCJMP MEMIO handler stays installed and branches on mz1e05Real.
// The emulated controller is parked (in-flight command aborted) but keeps its disk images for switching back.
static void mz1e05_setDeckMode(t_Z80CPU *cpu, bool real)
{
    if (mz1e05Ctrl == NULL || mz1e05Real == real)
        return;
    mz1e05Real = real;
    cpu->floppyReal = real;
    mz1e05_installIOHooks(cpu, !real);

    t_WD1773 *fdc = &mz1e05Ctrl->fdc;
    fdc->busy = false;
    fdc->drq = false;
    fdc->currentOperation = OP_NONE;
    debugf("MZ1E05: deck mode -> %s\r\n", real ? "REAL" : "VIRTUAL");
}

// Method to initialise the CPU state to support an MZ-1E05 Floppy Disk Interface.
uint8_t MZ1E05_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // The interface initialises its virtual machinery in BOTH configurations so the web GUI Floppy menu +
    // Virtual/Real toggle are available either way (drive buffers auto-cap to free heap, same as a virtual
    // config). A physical-configured interface simply starts in REAL deck mode: the FDC ports are left
    // unhooked so the real card decodes them. The A10/FDCJMP MEMIO handler is installed in both modes and
    // branches on mz1e05Real (inert over a fully-physical ROM block - MEMIO does not apply to
    // PHYSICAL-typed blocks).
    mz1e05Real = config->isPhysical;

    // First instance, allocate memory.
    if (mz1e05Ctrl == NULL)
    {
        mz1e05Ctrl = (t_MZ1E05 *) calloc(1, sizeof(t_MZ1E05));
        if (!mz1e05Ctrl)
        {
            return (0);
        }
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    // Size the per-drive buffer for the largest supported floppy, with 50% headroom for the
    // Track-Info overhead of native D88/ExtDSK images. NB: wd1773_getDiskSize(MZ_700/MZ_800/MZ_1500)
    // all return the 40-cylinder size (327680) because they share one geometry case in
    // wd1773_setDiskSize — too small for an 80-track MZ-800 disk (e.g. MZ-800 BASIC is ~680K as
    // ExtDSK and overruns the region, while a 40-track CP/M disk fits). Compute the 80-cylinder 2DD
    // size (80 x 2 x 16 x 256 = 640K) directly so it covers both. The actual geometry is still read
    // adaptively from each image's Track-Info on load.
    // Size for the LARGEST supported floppy: 1.44MB 2HD = 80 cyl x 2 heads x 18 sectors x 512 bytes
    // = 1474560 raw. ExtDSK/D88 add Track-Info headers (a real 1.44MB ExtDSK measures ~1515776), so
    // add 25% headroom. The previous 2DD sizing (16 x 256 = 655360) was ~532KB too small for a 2HD
    // ExtDSK: the load was silently truncated and the FDC then read sectors past the buffer end
    // (out of bounds into the adjacent drive slot), corrupting reads and — with two 2HD disks loaded —
    // running past the whole calloc block. Sizing for 2HD fixes 1.44MB CP/M disks (Hitech C, Z80 Forth).
    int diskSize = 80 * 2 * 18 * 512;          // 1474560 = 1.44MB 2HD raw capacity
    int bufSize = diskSize + diskSize / 8;     // 1658880 — holds a 1.44MB ExtDSK (~1515776) + margin

    // Auto-configure the number of buffered drives to what the PSRAM heap can actually hold.
    // calloc() PANICS (does not return NULL) on OOM under the SDK default PICO_MALLOC_PANIC=1, so the
    // old "calloc-then-shrink-on-NULL" loop could never shrink — a 2 x 1.44MB (~3.3MB) request simply
    // panicked and killed core 1 with a HardFault. Instead measure the free heap up front
    // (__HeapLimit - current sbrk break — a conservative lower bound, freed blocks below the break are
    // not counted) and cap nDrives so the single calloc() below is guaranteed to fit, keeping a reserve
    // for other runtime allocations (WiFi/ESP/dir-cache). A 1.44MB ExtDSK needs ~1.6MB, so typically
    // only one drive is buffered; drives that don't fit are marked unavailable and report "no disk".
    int nDrives = MAX_MZ1E05_DISK_DRIVES;
    if (bufSize > 0)
    {
        extern char  __HeapLimit;
        char        *heapBrk  = (char *) sbrk(0);
        size_t       freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;
        const size_t reserve  = 384u * 1024u;   // headroom left for WiFi/ESP/dir-cache allocations.
        int          fit;
        if (freeHeap < (size_t) bufSize)
            fit = 0;                                                     // can't hold even one image
        else if (freeHeap <= reserve + (size_t) bufSize)
            fit = 1;                                                     // room for exactly one (tight, as the old build ran)
        else
            fit = (int) ((freeHeap - reserve) / (size_t) bufSize);      // room for more, keeping the reserve
        if (nDrives > fit)
            nDrives = fit;
        debugf("MZ1E05: freeHeap=%uKB bufSize=%dKB -> %d of %d drive(s) buffered\r\n",
               (unsigned) (freeHeap / 1024u), bufSize / 1024, nDrives, MAX_MZ1E05_DISK_DRIVES);
        if (nDrives > 0)
            mz1e05Ctrl->disk = (uint8_t *) calloc(nDrives, bufSize);
    }
    if (mz1e05Ctrl->disk != NULL)
    {
        mz1e05Ctrl->numDrivesAvail  = nDrives;
        mz1e05Ctrl->bufSizePerDrive = (uint32_t) bufSize;
        mz1e05Ctrl->currentDrive    = 0;
        mz1e05Ctrl->loadingDrive    = 0;   // wd1773_init queues drive 0's initial load below.
        if (nDrives < MAX_MZ1E05_DISK_DRIVES)
            debugf("MZ1E05: heap fits %d of %d drives; extra drives report disk error.\r\n",
                   nDrives, MAX_MZ1E05_DISK_DRIVES);

        // Initialise the per-drive cache: each drive points at its own region of the heap block.
        for (int d = 0; d < MAX_MZ1E05_DISK_DRIVES; d++)
        {
            t_MZ1E05Drive *c = &mz1e05Ctrl->drive[d];
            c->available = (d < nDrives);
            c->loaded    = false;
            c->diskImage = c->available ? (mz1e05Ctrl->disk + (uint32_t) d * (uint32_t) bufSize) : NULL;
        }

        // Go through the config parameters to obtain any predefined FDC disk file names.
        for (int idx = 0; idx < MAX_MZ1E05_DISK_DRIVES; idx++)
        {
            if (idx < config->ifParamCount)
            {
                // Index the entry for THIS drive - ifParam is an array, and ifParam->file is only ever
                // entry 0, so every drive was given drive 0's image.  The key is also optional: a param
                // entry may carry only a port or an ip, and the JSON parser leaves .file NULL for an
                // empty or absent "file", so it cannot be handed to strdup unchecked.
                const char *imageName = config->ifParam[idx].file;
                mz1e05Ctrl->diskName[idx] = (imageName != NULL) ? strdup(imageName) : NULL;
                mz1e05Ctrl->diskctl = FDC_FILE_NOT_LOADED;
            }
            else
            {
                mz1e05Ctrl->diskName[idx] = NULL;
                mz1e05Ctrl->diskctl = FDC_NO_FILE;
            }
        }
        if (wd1773_init(&mz1e05Ctrl->fdc, &cpu->requestQueue, &cpu->responseQueue, mz1e05Ctrl->diskName[0], mz1e05Ctrl->disk, bufSize, MZ_700))
        {
            result = 1;

            // An empty drive (no image name) must report "not ready".  wd1773_init marks a file-less
            // drive as LOADED, which is right where an image is simply not named yet, but here it would
            // tell the FDC a disk is present over an empty buffer.  Same correction T3444M already
            // makes for its drives.  Reachable only since wd1773_init stopped crashing on a NULL name.
            if (mz1e05Ctrl->diskName[0] == NULL || mz1e05Ctrl->diskName[0][0] == '\0')
                mz1e05Ctrl->fdc.diskLoaded = false;

            // Report drive count to the host (ESP32 INF) so the web GUI shows the right slots.
            cpu->floppyDriveCount = mz1e05Ctrl->numDrivesAvail;

            // Determine the I/O base port. Defaults to 0xD8 (authentic MZ-1E05); an optional ioMap entry
            // in the config relocates the whole 7-register block to any base (dstAddr) for a custom board.
            mz1e05Ctrl->ioBase = MZ1E05_DEFAULT_BASE;
            for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
            {
                mz1e05Ctrl->ioBase = (uint8_t) config->ioMap[remapIdx].dstAddr;
            }

            // Install I/O handlers, relative to the (possibly relocated) base port (see
            // mz1e05_installIOHooks for the register map) - only when starting VIRTUAL; a
            // physical-configured interface leaves the ports to the real card until toggled.
            mz1e05_installIOHooks(cpu, !mz1e05Real);
            cpu->floppyReal = mz1e05Real;

            // Install the FDC hardware-acceleration fetch handlers (DRQ ORed with ROM address line A10),
            // identical in mechanism to the MZ-80A. TZFS's shared disk-read loop relies on this on the
            // MZ-800 too: JP (IX) at F3FE spins until DRQ, then A10 flips the fetch to JP (IY) at F7FE.
            // Without these the boot wedges forever at PC=F3FE after reading the first sector. See
            // MZ1E05_IO_A10Toggle (resolves the A10-toggled byte through the MZ-800 bank map).
            MEMIO_SET(cpu, 0xF3FE, (t_MemoryFunc) MZ1E05_IO_A10Toggle);
            MEMIO_SET(cpu, 0xF3FF, (t_MemoryFunc) MZ1E05_IO_A10Toggle);

            // Register FDC debug-shell hooks so `fdctrace` can trace the WD1773 commands on the
            // MZ-700 / MZ-800 / MZ-1500 floppy. Logging is gated by the global fdcDbgEnabled flag
            // shared by all WD1773 instances (only one FDC is active at a time).
#ifdef INCLUDE_DBGSH
            extern void WD1773_dumpLog(void);
            extern bool fdcDbgEnabled;
            cpu->dbgHooks.fdcName         = "WD1773";
            cpu->dbgHooks.fdcTraceDump    = WD1773_dumpLog;
            cpu->dbgHooks.fdcTraceEnabled = &fdcDbgEnabled;
#endif
        }
    }

    // Any errors allocating the disk images then we cant activate the interface, free memory and exit.
    if (!result)
    {
        if (mz1e05Ctrl->disk != NULL)
            free(mz1e05Ctrl->disk);
        if (mz1e05Ctrl != NULL)
            free(mz1e05Ctrl);
        mz1e05Ctrl = NULL;
    }

    return (result);
}

// Reset handler for the MZ1E05 Floppy Disk Interface.
uint8_t MZ1E05_Reset(t_Z80CPU *cpu)
{
    // Locals.

    return (0);
}

// Poll handler for the MZ1E05 Floppy Disk Interface.
//uint8_t MZ1E05_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ1E05_PollCB)(t_Z80CPU *cpu)
{
    // Drain any pending WD1773 responses from the shared intercore queue.
    // Guard avoids calling flash-resident SDK queue functions when idle.
    if (mz1e05Ctrl && (mz1e05Ctrl->fdc.opState.loadPending || mz1e05Ctrl->fdc.opState.writePending))
    {
        bool wasLoading = mz1e05Ctrl->fdc.opState.loadPending;
        wd1773_processResponses(&mz1e05Ctrl->fdc);

        // When a disk load completes, persist the parsed geometry/format into the drive the load
        // targeted (active context during the load) so it survives a later drive switch.
        if (wasLoading && !mz1e05Ctrl->fdc.opState.loadPending && mz1e05Ctrl->fdc.diskLoaded)
        {
            int ld = (mz1e05Ctrl->loadingDrive >= 0) ? mz1e05Ctrl->loadingDrive : mz1e05Ctrl->currentDrive;
            MZ1E05_saveDrive(ld);
            mz1e05Ctrl->loadingDrive = -1;
        }
    }

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ1E05_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Process according to requested task.
    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real deck toggle ("F:<0|1>"; 'Q' params are for the QD interface).
        if (param && param[0] == 'F' && param[1] == ':')
            mz1e05_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
        int diskNo = atoi(strtok(param, ","));
        char *fileName = strtok(NULL, ",");
        if (fileName != NULL)
        {
            if (diskNo < 0 || diskNo >= MAX_MZ1E05_DISK_DRIVES || !mz1e05Ctrl->drive[diskNo].available)
            {
                debugf("MZ1E05: CHGD drive %d unavailable (only %d buffered) - disk error.\r\n",
                       diskNo, mz1e05Ctrl->numDrivesAvail);
                result = 1;
                break;
            }
            // Make the target drive the active context so the async load + format parse land in
            // that drive's own heap region (not drive 0's), then queue the load.
            MZ1E05_saveDrive(mz1e05Ctrl->currentDrive);
            MZ1E05_restoreDrive(diskNo);
            mz1e05Ctrl->currentDrive = diskNo;
            mz1e05Ctrl->loadingDrive = diskNo;
            if (mz1e05Ctrl->diskName[diskNo])
                free(mz1e05Ctrl->diskName[diskNo]);
            mz1e05Ctrl->diskName[diskNo] = strdup(fileName);
            wd1773_changeDisk(&mz1e05Ctrl->fdc, fileName, diskNo);   // Loads into drive diskNo's region.
        }
        else
        {
            // Empty path -> EJECT drive diskNo (web GUI Floppy-menu Eject): unmount so the FDC reports no disk.
            if (diskNo >= 0 && diskNo < MAX_MZ1E05_DISK_DRIVES && mz1e05Ctrl->drive[diskNo].available)
            {
                MZ1E05_saveDrive(mz1e05Ctrl->currentDrive);
                MZ1E05_restoreDrive(diskNo);
                mz1e05Ctrl->currentDrive = diskNo;
                if (mz1e05Ctrl->diskName[diskNo])
                {
                    free(mz1e05Ctrl->diskName[diskNo]);
                    mz1e05Ctrl->diskName[diskNo] = NULL;
                }
                wd1773_changeDisk(&mz1e05Ctrl->fdc, "", diskNo);
            }
        }
        break;

    case QUICK_DISK_CHANGE:
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

uint8_t __func_in_RAM(MZ1E05_IO_WD1773)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Register index is relative to the (possibly relocated) base port: base+0..3 = Status/Track/Sector/Data.
    uint8_t reg = ((uint8_t) addr - mz1e05Ctrl->ioBase) & 0x03;
    if (read)
    {
        result = wd1773_read(&mz1e05Ctrl->fdc, reg);
    }
    else
    {
        wd1773_write(&mz1e05Ctrl->fdc, reg, data);
    }

    return (result);
}

uint8_t __func_in_RAM(MZ1E05_IO_DriveSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Drive-select: bits D1:D0 choose the active drive (D7=motor, D2=enable). Swap the single WD1773
    // context to the selected drive's cached image so C:/D: stay independent. A drive with no heap
    // buffer restores as "no disk" (reads return RNF) rather than clobbering another drive.
    int drv = data & 0x03;
    if (drv < MAX_MZ1E05_DISK_DRIVES && drv != mz1e05Ctrl->currentDrive)
    {
        debugf("MZ1E05:DriveSel %d->%d (data=%02X avail=%d)\r\n",
               mz1e05Ctrl->currentDrive, drv, data, mz1e05Ctrl->drive[drv].available);
        MZ1E05_saveDrive(mz1e05Ctrl->currentDrive);
        MZ1E05_restoreDrive(drv);
        mz1e05Ctrl->currentDrive = drv;
    }

    // Check if motor already spinning, if it isnt, preset the spin up time.
    bool oldMotor = mz1e05Ctrl->fdc.motorOn;
    mz1e05Ctrl->fdc.motorOn = (data & 0x80) != 0;
    if (mz1e05Ctrl->fdc.motorOn && !oldMotor)
    {
        mz1e05Ctrl->fdc.motorStartTime = get_absolute_time();
    }

    return (result);
}

uint8_t __func_in_RAM(MZ1E05_IO_SideSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Set head, 0 or 1. The side latch at base+5 is an EXTERNAL interface register, NOT a WD1773
    // register, so it is NOT on the inverted data bus - take the bit directly (no inversion).
    wd1773_setHead(&mz1e05Ctrl->fdc, data & 0x01);
    return (result);
}

// DDEN select (0 = MFM, 1 = FM)
uint8_t __func_in_RAM(MZ1E05_IO_DDENSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Setup density, 0 = MFM, 1 = FM
    wd1773_setDensity(&mz1e05Ctrl->fdc, data & 0x01);
    return (result);
}

// FDC hardware acceleration: A10 toggle via DRQ (identical mechanism to the MZ-80A, see MZ80AFI_IO_A10Toggle).
// The Sharp FDC interface ORs the WD1773 DRQ signal with ROM address line A10 during instruction fetches.
// TZFS's shared disk-read loop (DSKREAD) places JP (IX) at F3FE (spin, waiting for data) and JP (IY) at
// F7FE (= F3FE | A10, read the next byte via INI). While DRQ is low the Z80 fetches F3FE and, with IX=F3FE,
// spins on itself; when DRQ goes high A10 is forced high so the F3FE/F3FF fetch returns the F7FE/F7FF bytes,
// switching the executed instruction to JP (IY). TZFS uses this on the MZ-800 exactly as on the MZ-80A, so
// the MZ-1E05 emulation MUST reproduce it - without it the loop hangs forever at F3FE (JP (IX) -> itself),
// which is the classic "boot reads a sector then wedges at PC=F3FE" symptom. Unlike the MZ-80A's 1:1 memory
// map (MZ80AFI can index RAM[] linearly), the MZ-800 pages the 0xF000 window through banks, so the
// A10-toggled address is resolved through _membankPtr - the same resolution Z80CPU_fetchByte()/readMem() use.
uint8_t __func_in_RAM(MZ1E05_IO_A10Toggle)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (!read || mz1e05Ctrl == NULL)
        return data;

    // REAL deck mode (web GUI toggle): the physical FDC card decodes the register ports, so poll its DRQ
    // from the real status register (base+0). The card inverts the data bus, so DRQ (bit 1) reads 0 when
    // active. Mirrors MZ80AFI_IO_A10Toggle's physical branch.
    if (mz1e05Real)
    {
        uint8_t status = Z80CPU_readPhysicalIO(cpu, mz1e05Ctrl->ioBase);
        if (status & 0x02)
            return data;                                // DRQ low: leave the JP (IX) spin byte untouched.
        uint16_t effReal    = (uint16_t)(addr | 0x0400);
        uint8_t  blockR     = effReal / MEMORY_BLOCK_SIZE;
        uint32_t membankR   = cpu->_membankPtr[blockR];
        uint32_t RAMaddrR   = (membankR & 0x7fffff);
        uint16_t blockaddrR = (effReal & (MEMORY_BLOCK_SIZE - 1));
        return cpu->_z80PSRAM->RAM[RAMaddrR + blockaddrR];
    }

    t_WD1773 *fdc = &mz1e05Ctrl->fdc;

    // The read loop polls DRQ ONLY through this A10 fetch (it never reads the status register), but
    // wd1773_readSector defers DRQ to the first status read. So raise DRQ as soon as a sector is buffered
    // and a read is in progress, letting the loop drain the buffer (wd1773_read clears DRQ on the final
    // byte). Mirrors MZ80AFI_IO_A10Toggle.
    if (!fdc->drq && fdc->busy && fdc->bufferSize > 0 && fdc->bufferPos < fdc->bufferSize &&
        (fdc->currentOperation == OP_READ_SECTOR || fdc->currentOperation == OP_READ_TRACK ||
         fdc->currentOperation == OP_READ_ADDRESS))
        fdc->drq = true;

    if (!fdc->drq)
        return data;                                    // DRQ low: leave the JP (IX) spin byte untouched.

    // DRQ high: A10 forced high -> the fetch resolves to F7FE/F7FF (JP (IY)). Resolve the effective
    // address through the bank map exactly as the CPU fetch path does (MEMORY_BLOCK_SIZE-granular).
    uint16_t eff        = (uint16_t)(addr | 0x0400);
    uint8_t  block      = eff / MEMORY_BLOCK_SIZE;
    uint32_t membankptr = cpu->_membankPtr[block];
    uint32_t RAMaddr    = (membankptr & 0x7fffff);
    uint16_t blockaddr  = (eff & (MEMORY_BLOCK_SIZE - 1));
    return cpu->_z80PSRAM->RAM[RAMaddr + blockaddr];
}
