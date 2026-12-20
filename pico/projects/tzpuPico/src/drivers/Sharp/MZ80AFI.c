/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80AFI.c
// Created:         Apr 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-80A - MZ80AFI Floppy Disk Controller
//                  This file contains setup and driver to mimic the MZ-80A Floppy Disk Controller.
//                  Functionally similar to the MZ-1E05 but uses MZ_80A disk format parameters.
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

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/MZ80AFI.h"

t_MZ80AFI *mz80afiCtrl;  // Control structure for the MZ80AFI Floppy Disk Interface.
static bool mz80afiIsPhysical = false;  // True when MZ80AFI interface is physical (hardware FDC).
// wd1773_read()/wd1773_write() ALREADY emulate the MZ-80A card's data-bus inverters internally
// (~val). So commands, status, track, sector and MZ-80A-family disk data all come out correct with
// NO inversion here. The one exception is the DATA register for native MZ-80K disks: those were
// written by the non-inverting MZ-80FIO/T3444M so the image holds TRUE bytes, yet wd1773 still
// inverts them - so for MZ-80K disks we invert reg 3 again to cancel that. mz80afiDataInvert records
// the disk type (auto-detected in MZ80AFI_PollCB): true = MZ-80A-family (256-byte/MFM, no cancel),
// false = MZ-80K (128-byte/FM, cancel reg-3 inversion).
static bool mz80afiDataInvert = true;
// Auto-detected floppy sector-size code (sectorSize/128: 1=128/MZ-80K, 2=256/MZ-80A, 4=512), set on
// disk load in MZ80AFI_PollCB. Exposed RAW (not bus-inverted) on picoZ80 port 0xDF so the CP/M CBIOS
// can pick the matching DPB (a Read-Address probe can't: the size code's bus inversion is itself
// disk-type dependent). Defaults to 2 (256/MZ-80A) until a disk is detected.
static uint8_t mz80afiSecSizeCode = 2;
// Drive whose sector-size code port 0xDF should report. The CBIOS SELDSK writes the drive number to
// 0xDF just before reading it, so the right DPB is chosen for the drive being *selected* even though
// the FDC's hardware drive-select still points at whichever drive last did I/O (CP/M defers the
// physical select to the first read/write). -1 = report the active drive (legacy/no-write behaviour).
static int mz80afiSecInfoDrive = -1;
// [DIAG] log the first bytes of the first few Read-Sector transfers so we can see exactly what data
// CP/M receives (true vs inverted vs shifted). Reset on each Read-Sector command write.
static int mz80afiDataLogCnt = 99;
static int mz80afiDataLogSec = 0;

// -----------------------------------------------------------------------------------------------
// Multi-drive support. The WD1773 emulation holds a single disk image; to let drives C:/D:/... be
// independent we keep one cache entry per drive (mz80afiCtrl->drive[]) carved from the heap disk
// block, and swap the active context in/out on drive-select. Mirrors the EinsteinFDC driveCache.
// -----------------------------------------------------------------------------------------------

// Save the live WD1773 context into drive[d]'s cache (call before switching the active drive away).
static void __func_in_RAM(mz80afi_saveDrive)(int d)
{
    if (!mz80afiCtrl || d < 0 || d >= MAX_MZ80AFI_DISK_DRIVES)
        return;
    t_WD1773       *wd = &mz80afiCtrl->fdc;
    t_MZ80AFIDrive *c  = &mz80afiCtrl->drive[d];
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
    c->dataInvert      = mz80afiDataInvert;
    c->secSizeCode     = mz80afiSecSizeCode;
}

// Load drive[d]'s cache into the live WD1773 context (call after switching to drive d). Points the
// controller at drive d's heap region and restores its geometry, format tables and data-inversion.
static void __func_in_RAM(mz80afi_restoreDrive)(int d)
{
    if (!mz80afiCtrl || d < 0 || d >= MAX_MZ80AFI_DISK_DRIVES)
        return;
    t_WD1773       *wd = &mz80afiCtrl->fdc;
    t_MZ80AFIDrive *c  = &mz80afiCtrl->drive[d];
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
    mz80afiDataInvert  = c->dataInvert;
    mz80afiSecSizeCode = c->secSizeCode;
    // Filename drives sector write-back, so it must follow the active drive's image.
    if (wd->filename) { free((void *) wd->filename); wd->filename = NULL; }
    if (mz80afiCtrl->diskName[d]) wd->filename = strdup(mz80afiCtrl->diskName[d]);
}

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-80A Floppy Disk Interface Board (MZ80AFI).
// Description: A Floppy Drive interface including driver ROM to allow use of Floppy Disk Drives
//              on the MZ-80A. Uses the same WD1773 FDC as the MZ-1E05 but initialised for
//              MZ-80A disk format.
// -----------------------------------------------------------------------------------------------

// Install (or remove) the virtual FDC's I/O-port handlers. Removing sets the entries back to NULL, which
// makes Z80CPU_read/writeIO fall through to the physical bus - i.e. the REAL FDC hardware decodes the ports.
// Used at Init and by the web GUI's Virtual<->Real deck toggle (DRIVE_MODE_CHANGE).
// WD1773     0xD8 Status
//            0xD9 Track
//            0xDA Sector
//            0xDB Data
// Drive Sel  0xDC D2 = 1 (enable), D1:D0 Drive 0-3, D7 High = Motor On
// Side  Sel  0xDD D0 = Side
// MFM Mode   0xDE D0 = Mode, 0 = DDEN Enable
static void mz80afi_installIOHooks(t_Z80CPU *cpu, bool install)
{
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if ((idx & 0xff) >= 0xd8 && (idx & 0xff) < 0xdc)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ80AFI_IO_WD1773 : NULL;
        if ((idx & 0xff) == 0xdc)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ80AFI_IO_DriveSel : NULL;
        if ((idx & 0xff) == 0xdd)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ80AFI_IO_SideSel : NULL;
        if ((idx & 0xff) == 0xde)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ80AFI_IO_DDENSel : NULL;
        if ((idx & 0xff) == 0xdf)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ80AFI_IO_SecInfo : NULL;   // picoZ80: report detected sector size to CBIOS.
    }
}

// Switch the FDC between VIRTUAL (emulated WD1773 over SD disk images) and REAL (physical passthrough to the
// hardware FDC) at runtime - the web GUI Floppy-menu toggle. Only available when the interface was configured
// VIRTUAL (a physical-configured interface never allocated the emulation). The port hooks are removed so the
// real card decodes the registers; the A10/FDCJMP MEMIO handler stays installed and branches on
// mz80afiIsPhysical (same mechanism as the virtual-ROM + physical-FDC persona combination). The emulated
// controller is parked (in-flight command aborted) but keeps its loaded disk images for switching back.
static void mz80afi_setDeckMode(t_Z80CPU *cpu, bool real)
{
    if (mz80afiCtrl == NULL || mz80afiIsPhysical == real)
        return;
    mz80afiIsPhysical = real;
    cpu->floppyReal = real;
    mz80afi_installIOHooks(cpu, !real);

    // Park the emulated controller: abort any in-flight command so a half-read sector can't resume when
    // the mode flips back. Disk images and geometry stay cached - like a disk left in the drive.
    t_WD1773 *fdc = &mz80afiCtrl->fdc;
    fdc->busy = false;
    fdc->drq = false;
    fdc->currentOperation = OP_NONE;
    debugf("MZ80AFI: deck mode -> %s\r\n", real ? "REAL" : "VIRTUAL");
}

// Method to initialise the CPU state to support an MZ80AFI Floppy Disk Interface.
uint8_t MZ80AFI_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // The interface initialises its virtual machinery in BOTH configurations so the web GUI Floppy menu +
    // Virtual/Real toggle are available either way (drive buffers auto-cap to free heap, same as a virtual
    // config). A physical-configured interface simply starts in REAL deck mode: the FDC ports are left
    // unhooked so the real card decodes them. The A10 toggle handler is installed in both modes and branches
    // on mz80afiIsPhysical (it is inert over a fully-physical ROM block - MEMIO does not apply to
    // PHYSICAL-typed blocks - which also covers the VIRTUAL-driver-ROM + PHYSICAL-FDC persona combination
    // MZ80A_Init handles).
    mz80afiIsPhysical = config->isPhysical;

    // First instance, allocate memory.
    if (mz80afiCtrl == NULL)
    {
        mz80afiCtrl = (t_MZ80AFI *) calloc(1, sizeof(t_MZ80AFI));
        if (!mz80afiCtrl)
        {
            return (0);
        }
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    // Get raw disk image size. D88/ExtDSK files are kept in native format
    // and can be larger than raw — allocate 50% headroom.
    int diskSize = wd1773_getDiskSize(&mz80afiCtrl->fdc, MZ_80A);
    int bufSize = diskSize + diskSize / 2;
    // Allocate one full per-drive image region from the heap (the 4MB remainder, NOT banked PSRAM).
    // If the heap can't hold all MAX drives, cap to as many as fit; the remaining drives are marked
    // unavailable and any CHGD/access to them returns a disk error (chosen overflow policy).
    int nDrives = MAX_MZ80AFI_DISK_DRIVES;
    if (bufSize > 0)
    {
        while (nDrives > 0)
        {
            mz80afiCtrl->disk = (uint8_t *) calloc(nDrives, bufSize);
            if (mz80afiCtrl->disk != NULL)
                break;
            nDrives--;   // Heap short — retry with fewer drives.
        }
    }
    if (mz80afiCtrl->disk != NULL)
    {
        mz80afiCtrl->numDrivesAvail  = nDrives;
        mz80afiCtrl->bufSizePerDrive = (uint32_t) bufSize;
        mz80afiCtrl->currentDrive    = 0;
        mz80afiCtrl->loadingDrive    = 0;   // wd1773_init queues drive 0's initial load below.
        if (nDrives < MAX_MZ80AFI_DISK_DRIVES)
            debugf("MZ80AFI: heap fits %d of %d drives; extra drives report disk error.\r\n",
                   nDrives, MAX_MZ80AFI_DISK_DRIVES);

        // Initialise the per-drive cache: each drive points at its own region of the heap block.
        for (int d = 0; d < MAX_MZ80AFI_DISK_DRIVES; d++)
        {
            t_MZ80AFIDrive *c = &mz80afiCtrl->drive[d];
            c->available   = (d < nDrives);
            c->loaded      = false;
            c->diskImage   = c->available ? (mz80afiCtrl->disk + (uint32_t) d * (uint32_t) bufSize) : NULL;
            c->dataInvert  = true;   // Default to MZ-80A-family until a disk is detected.
            c->secSizeCode = 2;
        }

        // Go through the config parameters to obtain any predefined FDC disk file names.
        for (int idx = 0; idx < MAX_MZ80AFI_DISK_DRIVES; idx++)
        {
            if (idx < config->ifParamCount)
            {
                // Index the entry for THIS drive - ifParam is an array, and ifParam->file is only ever
                // entry 0, so every drive was given drive 0's image.  The key is also optional: a param
                // entry may carry only a port or an ip, and the JSON parser leaves .file NULL for an
                // empty or absent "file", so it cannot be handed to strdup unchecked.
                const char *imageName = config->ifParam[idx].file;
                mz80afiCtrl->diskName[idx] = (imageName != NULL) ? strdup(imageName) : NULL;
                mz80afiCtrl->diskctl = MZ80AFI_FDC_FILE_NOT_LOADED;
            }
            else
            {
                mz80afiCtrl->diskName[idx] = NULL;
                mz80afiCtrl->diskctl = MZ80AFI_FDC_NO_FILE;
            }
        }
        if (wd1773_init(&mz80afiCtrl->fdc, &cpu->requestQueue, &cpu->responseQueue, mz80afiCtrl->diskName[0], mz80afiCtrl->disk, bufSize, MZ_80A))
        {
            result = 1;

            // An empty drive (no image name) must report "not ready".  wd1773_init marks a file-less
            // drive as LOADED, which is right where an image is simply not named yet, but here it would
            // tell the FDC a disk is present over an empty buffer.  Same correction T3444M already
            // makes for its drives.  Reachable only since wd1773_init stopped crashing on a NULL name.
            if (mz80afiCtrl->diskName[0] == NULL || mz80afiCtrl->diskName[0][0] == '\0')
                mz80afiCtrl->fdc.diskLoaded = false;

            // Tell the host how many floppy drives are actually available (heap-capped) so the web
            // GUI Action Menu can hide drive slots that have no buffer. Reported to ESP32 via INF.
            cpu->floppyDriveCount = mz80afiCtrl->numDrivesAvail;

            // Install I/O handlers (see mz80afi_installIOHooks for the register map) - only when starting
            // VIRTUAL; a physical-configured interface leaves the ports to the real card until toggled.
            mz80afi_installIOHooks(cpu, !mz80afiIsPhysical);
            cpu->floppyReal = mz80afiIsPhysical;

            // Install memory-mapped I/O handlers for MZ-80A FDC hardware acceleration.
            // The MZ-80A FDC ORs the WD1773 DRQ signal with address line A10 for ROM
            // fetches. The FDC driver places JP (IX) at F3FE and JP (IY) at F7FE.
            // When DRQ is low, Z80 fetches from F3FE (spin loop). When DRQ goes high,
            // A10 is forced high so F3FE fetch returns F7FE data (exit to INI handler).
            MEMIO_SET(cpu, 0xF3FE, (t_MemoryFunc) MZ80AFI_IO_A10Toggle);
            MEMIO_SET(cpu, 0xF3FF, (t_MemoryFunc) MZ80AFI_IO_A10Toggle);

            // Register FDC debug-shell hooks so "fdctrace on" + "fdctrace" work for the MZ-80K/MZ-80A
            // (shares the WD1773 trace-enable flag and dump). Without this the dbgsh reports no driver.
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
        if (mz80afiCtrl->disk != NULL)
            free(mz80afiCtrl->disk);
        if (mz80afiCtrl != NULL)
            free(mz80afiCtrl);
        mz80afiCtrl = NULL;
    }

    return (result);
}

// Reset handler for the MZ80AFI Floppy Disk Interface.
uint8_t MZ80AFI_Reset(t_Z80CPU *cpu)
{
    // Locals.

    return (0);
}

// Poll handler for the MZ80AFI Floppy Disk Interface.
//uint8_t MZ80AFI_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ80AFI_PollCB)(t_Z80CPU *cpu)
{
    // Drain any pending WD1773 responses from the shared intercore queue.
    // Guard avoids calling flash-resident SDK queue functions when idle.
    if (mz80afiCtrl && (mz80afiCtrl->fdc.opState.loadPending || mz80afiCtrl->fdc.opState.writePending))
    {
        bool wasLoading = mz80afiCtrl->fdc.opState.loadPending;
        wd1773_processResponses(&mz80afiCtrl->fdc);

        // When a disk load completes, auto-detect the data-bus inversion from the disk's format.
        // Native MZ-80K disks use 128-byte FM (single-density) sectors and were written by the
        // non-inverting MZ-80FIO/T3444M, so their data is stored true -> data inversion OFF. The
        // MZ-80A/700/800/2200 disks use 256-byte MFM sectors written through the card's inverting
        // bus -> data inversion ON. Control-register inversion (regs 0-2) is unaffected (always on).
        if (wasLoading && !mz80afiCtrl->fdc.opState.loadPending && mz80afiCtrl->fdc.diskLoaded)
        {
            int sectors = 0, sectorSize = 0;
            wd1773_getTrackParams(&mz80afiCtrl->fdc, 0, 0, &sectors, &sectorSize);
            mz80afiDataInvert = (sectorSize != 128);
            mz80afiSecSizeCode = (uint8_t)(sectorSize / 128);   // 1=128 (MZ-80K), 2=256, 4=512; read by CBIOS at 0xDF.
            debugf("MZ80AFI: disk track0 sectorSize=%d -> dataInvert=%d (%s disk)\r\n",
                   sectorSize, mz80afiDataInvert, mz80afiDataInvert ? "MZ-80A-family" : "MZ-80K");

            // Persist the freshly parsed geometry/format tables and data-inversion into the drive
            // the load targeted, so they survive a later drive switch. The parse ran on the active
            // WD1773 context, which is this drive (CHGD set currentDrive=loadingDrive before loading).
            int ld = (mz80afiCtrl->loadingDrive >= 0) ? mz80afiCtrl->loadingDrive : mz80afiCtrl->currentDrive;
            mz80afi_saveDrive(ld);
            mz80afiCtrl->loadingDrive = -1;
        }
    }

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ80AFI_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Process according to requested task.
    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real deck toggle ("F:<0|1>"; 'Q' params are for the QD interface).
        if (param && param[0] == 'F' && param[1] == ':')
            mz80afi_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
        if (mz80afiCtrl)
        {
            int diskNo = atoi(strtok(param, ","));
            char *fileName = strtok(NULL, ",");
            if (fileName != NULL)
            {
                if (diskNo < 0 || diskNo >= MAX_MZ80AFI_DISK_DRIVES || !mz80afiCtrl->drive[diskNo].available)
                {
                    debugf("MZ80AFI: CHGD drive %d unavailable (only %d buffered) - disk error.\r\n",
                           diskNo, mz80afiCtrl->numDrivesAvail);
                    result = 1;
                    break;
                }
                // Make the target drive the active context so the async load + format parse land in
                // that drive's own heap region (not drive 0's), then queue the load.
                mz80afi_saveDrive(mz80afiCtrl->currentDrive);
                mz80afi_restoreDrive(diskNo);
                mz80afiCtrl->currentDrive = diskNo;
                mz80afiCtrl->loadingDrive = diskNo;
                if (mz80afiCtrl->diskName[diskNo])
                    free(mz80afiCtrl->diskName[diskNo]);
                mz80afiCtrl->diskName[diskNo] = strdup(fileName);
                wd1773_changeDisk(&mz80afiCtrl->fdc, fileName, diskNo);   // Loads into drive diskNo's region.
            }
            else
            {
                // Empty path -> EJECT drive diskNo (web GUI Floppy-menu Eject): unmount so the FDC reports no disk.
                if (diskNo >= 0 && diskNo < MAX_MZ80AFI_DISK_DRIVES && mz80afiCtrl->drive[diskNo].available)
                {
                    mz80afi_saveDrive(mz80afiCtrl->currentDrive);
                    mz80afi_restoreDrive(diskNo);
                    mz80afiCtrl->currentDrive = diskNo;
                    if (mz80afiCtrl->diskName[diskNo])
                    {
                        free(mz80afiCtrl->diskName[diskNo]);
                        mz80afiCtrl->diskName[diskNo] = NULL;
                    }
                    wd1773_changeDisk(&mz80afiCtrl->fdc, "", diskNo);
                    mz80afi_saveDrive(diskNo);   // Persist the unmounted state to this drive's region.
                }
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

// MZ-80A FDC hardware acceleration: A10 toggle via DRQ.
// On the real MZ-80A, the FDC interface ORs the WD1773 DRQ signal with address line A10
// during ROM fetches. This allows a tight spin loop at F3FE (JP (IX)) to automatically
// exit to F7FE (JP (IY)) when data is ready, without polling the status register.
// picoZ80-only port 0xDF: report the auto-detected floppy sector-size code (1=128/MZ-80K, 2=256,
// 4=512) so the CP/M CBIOS can select the matching DPB at drive-select. Returned RAW (this port is
// NOT on the inverting WD1773 data bus), so the CBIOS reads the true value regardless of disk type.
uint8_t __func_in_RAM(MZ80AFI_IO_SecInfo)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {
        // Report the sector-size code for the drive the CBIOS asked about (written just before this
        // read), so SELDSK selects the matching DPB for the drive being selected. Each drive's code
        // is kept current by the load/drive-switch save. Fall back to the active drive if unset.
        int d = mz80afiSecInfoDrive;
        if (mz80afiCtrl && d >= 0 && d < MAX_MZ80AFI_DISK_DRIVES)
            return mz80afiCtrl->drive[d].secSizeCode;
        return mz80afiSecSizeCode;
    }
    // Write latches which drive's sector-size code the next read should return.
    mz80afiSecInfoDrive = data;
    return data;
}

uint8_t __func_in_RAM(MZ80AFI_IO_A10Toggle)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (!read)
        return data;

    // When DRQ is active, force A10 high — F3FE reads as F7FE, F3FF reads as F7FF.
    bool drq = false;
    if (mz80afiIsPhysical)
    {
        // Physical FDC: read WD1773 status register via physical bus.
        // MZ-80A inverts the data bus for the FDC, so DRQ (bit 1) is 0 when active.
        uint8_t status = Z80CPU_readPhysicalIO(cpu, 0xD8);
        drq = !(status & 0x02);
    }
    else if (mz80afiCtrl != NULL)
    {
        t_WD1773 *fdc = &mz80afiCtrl->fdc;
        // The MZ-80A boot transfers sector data with a tight JP(IX)->JP(IY) loop that polls DRQ
        // through THIS A10 fetch, never reading the status register. wd1773_readSector loads the
        // sector buffer synchronously but defers DRQ to the first *status* read (an MZ-2500 quirk),
        // which never happens here - so raise DRQ as soon as a sector is buffered and a read is in
        // progress, letting the loop drain the buffer (wd1773_read clears DRQ on the final byte).
        if (!fdc->drq && fdc->busy && fdc->bufferSize > 0 && fdc->bufferPos < fdc->bufferSize &&
            (fdc->currentOperation == OP_READ_SECTOR || fdc->currentOperation == OP_READ_TRACK ||
             fdc->currentOperation == OP_READ_ADDRESS))
            fdc->drq = true;
        drq = fdc->drq;
    }

    uint16_t effectiveAddr = drq ? (addr | 0x0400) : addr;
    return cpu->_z80PSRAM->RAM[effectiveAddr];
}

// The WD1773 emulation already handles MZ-80A bus inversion internally:
// wd1773_write() does val=~val, wd1773_read() does return ~val.
// No additional inversion needed in the handler.

uint8_t __func_in_RAM(MZ80AFI_IO_WD1773)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;
    uint8_t reg = addr & 0x03;

    // wd1773_read()/wd1773_write() already invert the bus internally (~val). Pass data straight
    // through - EXCEPT the data register (reg 3) for native MZ-80K disks, which store true bytes
    // that wd1773 would wrongly invert, so we invert reg 3 again to cancel and present true data.
    bool cancelInvert = (reg == 3) && !mz80afiDataInvert;
    if (read)
    {
        result = wd1773_read(&mz80afiCtrl->fdc, reg);
        if (cancelInvert)
            result ^= 0xFF;
        // Log first 5 status reads (reg 0) to trace ready/busy polling without flooding.
        static int statusReadCount = 0;
        if (reg == 0 && statusReadCount < 8)
        {
            debugf("FDC R[0] st=%02X(true %02X) mot=%d loaded=%d drq=%d busy=%d op=%d\r\n",
                   result, (uint8_t)~result, mz80afiCtrl->fdc.motorOn, mz80afiCtrl->fdc.diskLoaded,
                   mz80afiCtrl->fdc.drq, mz80afiCtrl->fdc.busy, mz80afiCtrl->fdc.currentOperation);
            statusReadCount++;
        }
        // [DIAG] dump the first 12 bytes of each 128-byte record across the first 512-byte block
        // (4 CP/M records) so we can confirm the WHOLE block, not just entry 0. Each record start
        // should be a valid directory entry (user 0x00 + 8+3 char filename); garbage in records 1-3
        // would mean the multiple-sector read corrupts data past the first 128-byte sector.
        if (reg == 3 && mz80afiDataLogSec == 1 && mz80afiDataLogCnt < 512)
        {
            if ((mz80afiDataLogCnt & 0x7F) < 12)
                debugf("FDC D[%d]=%02X\r\n", mz80afiDataLogCnt, result);
            mz80afiDataLogCnt++;
        }
    }
    else
    {
        uint8_t outData = cancelInvert ? (data ^ 0xFF) : data;
        // [DIAG] on a Read-Sector command, arm the data-byte log for the next transfer.
        if (reg == 0)
        {
            uint8_t trueCmd = (uint8_t) ~data;          // WD1773 inverts internally; real command.
            if ((trueCmd & 0xE0) == 0x80 && mz80afiDataLogSec <= 4)
            {
                mz80afiDataLogCnt = 0;
                mz80afiDataLogSec++;
            }
        }
        // Log register writes. cmd = true value the WD1773 will see (it inverts internally).
        if (reg <= 2)
            debugf("FDC W[%d] raw=%02X cmd=%02X trk=%d hd=%d sec=%d\r\n",
                   reg, data, (uint8_t)~data, mz80afiCtrl->fdc.trackReg, mz80afiCtrl->fdc.currentHead,
                   mz80afiCtrl->fdc.sectorReg);
        wd1773_write(&mz80afiCtrl->fdc, reg, outData);
    }

    return (result);
}

uint8_t __func_in_RAM(MZ80AFI_IO_DriveSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Drive-select: bits D1:D0 choose the active drive (D7=motor, D2=enable). Swap the single WD1773
    // context to the selected drive's cached image so C:/D:/... stay independent. A drive with no
    // heap buffer restores as "no disk" (reads return RNF) rather than clobbering another drive.
    int drv = data & 0x03;
    if (drv < MAX_MZ80AFI_DISK_DRIVES && drv != mz80afiCtrl->currentDrive)
    {
        mz80afi_saveDrive(mz80afiCtrl->currentDrive);
        mz80afi_restoreDrive(drv);
        mz80afiCtrl->currentDrive = drv;
    }

    // Check if motor already spinning, if it isnt, preset the spin up time.
    bool oldMotor = mz80afiCtrl->fdc.motorOn;
    mz80afiCtrl->fdc.motorOn = (data & 0x80) != 0;
    if (mz80afiCtrl->fdc.motorOn && !oldMotor)
    {
        mz80afiCtrl->fdc.motorStartTime = get_absolute_time();
    }
    debugf("FDC DC=%02X mot=%d loaded=%d\r\n", data, mz80afiCtrl->fdc.motorOn, mz80afiCtrl->fdc.diskLoaded);

    return (result);
}

uint8_t __func_in_RAM(MZ80AFI_IO_SideSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Set head, 0 or 1.
    wd1773_setHead(&mz80afiCtrl->fdc, data & 0x01);
    return (result);
}

// DDEN select (0 = MFM, 1 = FM)
uint8_t __func_in_RAM(MZ80AFI_IO_DDENSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Setup density, 0 = MFM, 1 = FM
    wd1773_setDensity(&mz80afiCtrl->fdc, data & 0x01);
    return (result);
}
