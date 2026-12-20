/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            uPD765.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     NEC uPD765 FDC Emulation
//
//                  Reusable uPD765 Floppy Disk Controller for the picoZ80.
//                  Supports standard and Extended CPC DSK disk image formats.
//                  Designed for the Amstrad PCW-9512; reusable for CPC, Spectrum +3.
//
//                  CPC DSK format parsing adapted from WD1773.c (Sharp FDC driver).
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "pico/stdlib.h"
#include "pico/util/queue.h"
#include "hardware/xip_cache.h"
#include "Z80CPU.h"
#include "intercore.h"
#include "drivers/Amstrad/uPD765.h"

// ---------------------------------------------------------------------------
// Debug trace ring buffer
// ---------------------------------------------------------------------------
#define FDC_DBG_SZ  64
static struct { uint8_t type; uint8_t data; uint8_t phase; uint8_t msr; uint16_t pc; } fdcDbg[FDC_DBG_SZ];
static int fdcDbgHead = 0;
static int fdcDbgCount = 0;
static t_uPD765 *fdcDbgInstance = NULL;

static void __func_in_RAM(fdcLog)(t_uPD765 *fdc, uint8_t type, uint8_t data)
{
    if (!fdc->traceEnabled) return;
    uint8_t msr = upd765_readStatus(fdc);
    fdcDbg[fdcDbgHead] = (typeof(fdcDbg[0])){type, data, (uint8_t)fdc->phase, msr, fdc->lastPC};
    fdcDbgHead = (fdcDbgHead + 1) % FDC_DBG_SZ;
    fdcDbgCount++;
}

void upd765_dumpLog(void)
{
    debugf("uPD765 log (%d entries, newest last):\r\n", fdcDbgCount > FDC_DBG_SZ ? FDC_DBG_SZ : fdcDbgCount);
    int start = fdcDbgCount > FDC_DBG_SZ ? fdcDbgHead : 0;
    int count = fdcDbgCount > FDC_DBG_SZ ? FDC_DBG_SZ : fdcDbgCount;
    const char *phaseNames[] = {"IDLE", "CMD ", "EXEC", "RSLT"};
    for (int i = 0; i < count; i++)
    {
        int idx = (start + i) % FDC_DBG_SZ;
        char t = (char)fdcDbg[idx].type;
        debugf("  %c %02X  ph=%s msr=%02X pc=%04X\r\n",
               t, fdcDbg[idx].data,
               phaseNames[fdcDbg[idx].phase & 3],
               fdcDbg[idx].msr, fdcDbg[idx].pc);
    }
    if (fdcDbgInstance)
    {
        t_uPD765 *fdc = fdcDbgInstance;
        int d = fdc->currentDrive;
        debugf("uPD765 state: phase=%d cmd=%d drv=%d cyl=%d hd=%d sec=%d motor=%d loaded=%d/%d int=%d\r\n",
               fdc->phase, fdc->currentCmd, d,
               fdc->drive[d].cylinder, fdc->drive[d].head,
               fdc->execSector, fdc->motorOn,
               fdc->drive[0].diskLoaded, fdc->drive[1].diskLoaded, fdc->intPending);
    }
}

// ---------------------------------------------------------------------------
// Command decode table
// ---------------------------------------------------------------------------
static const t_uPD765CmdDef cmdTable[] = {
    { 0x1F, 0x06, UPD765_CMD_READ_DATA,           8, 7, true  },  // READ DATA
    { 0x1F, 0x0C, UPD765_CMD_READ_DELETED_DATA,   8, 7, true  },  // READ DELETED DATA
    { 0x1F, 0x05, UPD765_CMD_WRITE_DATA,          8, 7, true  },  // WRITE DATA
    { 0x1F, 0x09, UPD765_CMD_WRITE_DELETED_DATA,  8, 7, true  },  // WRITE DELETED DATA
    { 0xBF, 0x0A, UPD765_CMD_READ_ID,             1, 7, false },  // READ ID (MF bit allowed)
    { 0xBF, 0x0D, UPD765_CMD_FORMAT_TRACK,        5, 7, true  },  // FORMAT TRACK (MF bit)
    { 0xFF, 0x07, UPD765_CMD_RECALIBRATE,         1, 0, false },  // RECALIBRATE
    { 0xFF, 0x0F, UPD765_CMD_SEEK,                2, 0, false },  // SEEK
    { 0xFF, 0x08, UPD765_CMD_SENSE_INT_STATUS,    0, 2, false },  // SENSE INTERRUPT STATUS
    { 0xFF, 0x04, UPD765_CMD_SENSE_DRIVE_STATUS,  1, 1, false },  // SENSE DRIVE STATUS
    { 0xFF, 0x03, UPD765_CMD_SPECIFY,             2, 0, false },  // SPECIFY
};
#define CMD_TABLE_SIZE  (sizeof(cmdTable) / sizeof(cmdTable[0]))

// ---------------------------------------------------------------------------
// Forward declarations
// ---------------------------------------------------------------------------
static void __func_in_RAM(upd765_execCommand)(t_uPD765 *fdc);
static bool upd765_parseStandardDsk(t_uPD765Drive *drv);
static bool upd765_parseExtendedDsk(t_uPD765Drive *drv);
static bool __func_in_RAM(upd765_findSector)(t_uPD765Drive *drv, int cyl, int head, int sectorId,
                              uint32_t *dataOffset, uint32_t *dataLength);
static void __func_in_RAM(upd765_fillResult)(t_uPD765 *fdc, uint8_t st0, uint8_t st1, uint8_t st2,
                              int c, int h, int r, int n);
static void __func_in_RAM(upd765_enterResult)(t_uPD765 *fdc);
static void __func_in_RAM(upd765_enterIdle)(t_uPD765 *fdc);

// Check if a drive needs loading.  If not yet loaded and not pending,
// queue the load.  Returns true if the drive is not ready (load in progress
// or just triggered).  The FDC command handler returns NR; CP/M retries.
static bool upd765_triggerLazyLoad(t_uPD765 *fdc, int driveNo)
{
    if (driveNo < 0 || driveNo >= UPD765_MAX_DRIVES) return false;
    t_uPD765Drive *drv = &fdc->drive[driveNo];

    if (drv->diskLoaded) return false;
    if (drv->loadPending) return true;   // Already loading.
    if (drv->filename[0] == '\0') return false;  // No disk configured.

    // Queue load to Core 0.  Don't block — the SPI DMA to PSRAM causes
    // IACCVIOL if core 1 is running Z80 code concurrently.  Just return
    // NR and let CP/M retry; processResponses handles the completion.
    drv->loadPending = true;
    t_CoreMsg msg = {.type = MSG_LOAD_FLOPPYDISK, .context = drv};
    snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, "%s", drv->filename);
    msg.fileOp.buffer = PSRAM_CACHED(drv->diskImage);
    msg.fileOp.size = drv->diskBufSize;
    msg.fileOp.diskNo = driveNo;
    if (!queue_try_add(fdc->requestQueue, &msg))
    {
        drv->loadPending = false;
        return false;
    }
    return true;  // Not ready yet — CP/M will retry.
}

// ---------------------------------------------------------------------------
// CPC DSK Format Parsing (adapted from WD1773.c)
// ---------------------------------------------------------------------------

// Parse standard CPC DSK format: "MV - CPCEMU Disk-File"
static bool upd765_parseStandardDsk(t_uPD765Drive *drv)
{
    uint8_t *img = drv->diskImage;
    if (strncmp((char *)img, "MV - CPCEMU", 11) != 0)
        return false;

    drv->isExtendedDsk = false;
    drv->cylinders = img[0x30];
    drv->heads = img[0x31];
    drv->totalTracks = drv->cylinders * drv->heads;

    // Standard DSK: all tracks have the same size (stored at 0x32-0x33, little-endian).
    uint32_t trackSize = img[0x32] | (img[0x33] << 8);

    uint32_t offset = 0x100;  // Track data starts after 256-byte disk header.
    for (int i = 0; i < drv->totalTracks && i < UPD765_MAX_TRACKS; i++)
    {
        drv->trackOffsets[i] = offset;
        drv->trackSizes[i] = trackSize;
        offset += trackSize;
    }

    // Read geometry from first Track-Info block.
    uint8_t *tib = img + 0x100;
    if (strncmp((char *)tib, "Track-Info\r\n", 12) == 0)
    {
        drv->sectorsPerTrack = tib[0x15];
        uint8_t sizeCode = tib[0x14];
        drv->sectorSize = 128 << sizeCode;
    }
    else
    {
        drv->sectorsPerTrack = 9;
        drv->sectorSize = 512;
    }

    debugf("uPD765: StdDSK cyl=%d heads=%d spt=%d ssz=%d tracks=%d\r\n",
           drv->cylinders, drv->heads, drv->sectorsPerTrack, drv->sectorSize, drv->totalTracks);
    return true;
}

// Parse Extended CPC DSK format: "EXTENDED CPC DSK File"
static bool upd765_parseExtendedDsk(t_uPD765Drive *drv)
{
    uint8_t *img = drv->diskImage;
    if (strncmp((char *)img, "EXTENDED CPC DSK File", 21) != 0)
        return false;

    drv->isExtendedDsk = true;
    drv->cylinders = img[0x30];
    drv->heads = img[0x31];
    drv->totalTracks = drv->cylinders * drv->heads;

    uint32_t offset = 0x100;
    for (int i = 0; i < drv->totalTracks && i < UPD765_MAX_TRACKS; i++)
    {
        uint32_t size = img[0x34 + i] * 256;
        drv->trackSizes[i] = size;
        drv->trackOffsets[i] = offset;
        offset += size;
    }

    // Read geometry from first non-empty Track-Info.
    for (int i = 0; i < drv->totalTracks && i < UPD765_MAX_TRACKS; i++)
    {
        if (drv->trackSizes[i] == 0) continue;
        uint8_t *tib = img + drv->trackOffsets[i];
        if (strncmp((char *)tib, "Track-Info\r\n", 12) == 0)
        {
            drv->sectorsPerTrack = tib[0x15];
            uint8_t sizeCode = tib[0x14];
            drv->sectorSize = 128 << sizeCode;
            break;
        }
    }

    drv->diskSize = offset;
    debugf("uPD765: ExtDSK cyl=%d heads=%d spt=%d ssz=%d tracks=%d size=%d\r\n",
           drv->cylinders, drv->heads, drv->sectorsPerTrack, drv->sectorSize, drv->totalTracks, offset);
    return true;
}

// Find a sector in the CPC DSK Track-Info block.
// Returns true if found, with dataOffset and dataLength set.
static bool __func_in_RAM(upd765_findSector)(t_uPD765Drive *drv, int cyl, int head, int sectorId,
                              uint32_t *dataOffset, uint32_t *dataLength)
{
    int idx = cyl * drv->heads + head;
    if (idx >= drv->totalTracks || idx >= UPD765_MAX_TRACKS || drv->trackSizes[idx] == 0)
        return false;

    uint8_t *tib = drv->diskImage + drv->trackOffsets[idx];
    if (strncmp((char *)tib, "Track-Info\r\n", 12) != 0)
        return false;

    uint8_t numSectors = tib[0x15];
    uint32_t data = drv->trackOffsets[idx] + 0x100;  // Sector data starts after 256-byte track header.

    for (int s = 0; s < numSectors; s++)
    {
        uint8_t *info = tib + 0x18 + s * 8;
        uint32_t sectorDataLen;

        if (drv->isExtendedDsk)
            sectorDataLen = (info[7] << 8) | info[6];  // Extended DSK: per-sector data length.
        else
            sectorDataLen = drv->sectorSize;  // Standard DSK: uniform sector size.

        if (info[2] == sectorId)
        {
            *dataOffset = data;
            *dataLength = sectorDataLen;
            return true;
        }
        data += sectorDataLen;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool upd765_init(t_uPD765 *fdc, queue_t *reqQ, queue_t *respQ)
{
    memset(fdc, 0, sizeof(t_uPD765));

    fdc->requestQueue = reqQ;
    fdc->responseQueue = respQ;
    fdc->nextRequestId = 1;
    fdc->rqm = true;   // Ready for first command.
    fdc->ndm = true;    // Non-DMA mode (always for PCW).

    fdcDbgInstance = fdc;

    return true;
}

void upd765_initDrive(t_uPD765 *fdc, int driveNo,
                      const char *filename, uint8_t *diskBuf, uint32_t bufSize)
{
    if (driveNo < 0 || driveNo >= UPD765_MAX_DRIVES) return;
    t_uPD765Drive *drv = &fdc->drive[driveNo];

    drv->diskImage = diskBuf;
    drv->diskBufSize = bufSize;

    // Default geometry for PCW 180K format (overridden on disk load).
    drv->cylinders = 40;
    drv->heads = 1;
    drv->sectorsPerTrack = 9;
    drv->sectorSize = 512;

    if (filename)
        strncpy(drv->filename, filename, sizeof(drv->filename) - 1);

    // Queue disk image load to Core 0.  All drives load during bootstrap
    // when the Z80 uses physical DRAM (no PSRAM access = no QMI contention).
    // The FDC returns NR until loading completes.
    if (filename && strlen(filename) > 0)
    {
        drv->loadPending = true;
        t_CoreMsg msg = {.type = MSG_LOAD_FLOPPYDISK, .context = drv};
        snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, "%s", filename);
        msg.fileOp.buffer = diskBuf;
        msg.fileOp.size = bufSize;
        msg.fileOp.diskNo = driveNo;
        if (!queue_try_add(fdc->requestQueue, &msg))
        {
            debugf("uPD765: initDrive %d — queue full, disk load deferred\r\n", driveNo);
            drv->loadPending = false;
        }
    }
    else
    {
        drv->diskLoaded = true;
    }
}

void upd765_reset(t_uPD765 *fdc)
{
    fdc->phase = UPD765_PHASE_IDLE;
    fdc->currentCmd = UPD765_CMD_INVALID;
    fdc->cmdPos = 0;
    fdc->cmdLen = 0;
    fdc->resultPos = 0;
    fdc->resultLen = 0;
    fdc->dataPos = 0;
    fdc->dataLen = 0;
    fdc->rqm = true;
    fdc->dio = false;
    fdc->exm = false;
    fdc->cb = false;
    fdc->intPending = false;
    fdc->senseIntCount = 0;

    for (int i = 0; i < UPD765_MAX_DRIVES; i++)
    {
        fdc->drive[i].cylinder = 0;
        fdc->drive[i].head = 0;
        fdc->drive[i].seekComplete = false;
    }
}

void upd765_changeDisk(t_uPD765 *fdc, int driveNo, const char *newFilename)
{
    if (driveNo < 0 || driveNo >= UPD765_MAX_DRIVES) return;
    t_uPD765Drive *drv = &fdc->drive[driveNo];

    strncpy(drv->filename, newFilename, sizeof(drv->filename) - 1);
    drv->filename[sizeof(drv->filename) - 1] = '\0';

    drv->diskLoaded = false;
    drv->isExtendedDsk = false;
    drv->totalTracks = 0;
    drv->loadPending = true;

    t_CoreMsg msg = {.type = MSG_LOAD_FLOPPYDISK, .context = drv};
    strncpy(msg.fileOp.filename, newFilename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
    msg.fileOp.buffer = PSRAM_CACHED(drv->diskImage);  // DMA uses cached alias.
    msg.fileOp.size = drv->diskBufSize;
    msg.fileOp.diskNo = driveNo;
    if (!queue_try_add(fdc->requestQueue, &msg))
        debugf("uPD765: changeDisk[%d] queue full!\r\n", driveNo);
}

// ---------------------------------------------------------------------------
// Async I/O Response Processing
// ---------------------------------------------------------------------------

void upd765_processResponses(t_uPD765 *fdc)
{
    t_CoreMsg msg;
    while (queue_try_remove(fdc->responseQueue, &msg))
    {
        // Context points to the t_uPD765Drive that initiated the I/O.
        // Verify it belongs to one of our drives.
        t_uPD765Drive *drv = NULL;
        for (int d = 0; d < UPD765_MAX_DRIVES; d++)
        {
            if (msg.context == (void *)&fdc->drive[d])
            {
                drv = &fdc->drive[d];
                break;
            }
        }
        if (!drv)
        {
            queue_add_blocking(fdc->responseQueue, &msg);
            break;
        }

        switch (msg.type)
        {
        case MSG_LOAD_COMPLETE:
            drv->loadPending = false;
            if (!msg.response.success)
            {
                debugf("uPD765: LOAD FAILED\r\n");
            }
            else
            {
                drv->diskSize = msg.response.size;
                // Don't parse yet — another drive's DMA may still be in
                // progress.  xip_cache_invalidate_all during concurrent DMA
                // causes IACCVIOL.  Defer to the "all loads complete" block.
            }
            break;

        case MSG_WRITE_COMPLETE:
            if (msg.requestId == drv->pendingWriteId)
            {
                drv->writePending = false;
                if (!msg.response.success)
                    debugf("uPD765: WriteSector IPC failed (in-memory OK)\r\n");
            }
            break;

        default:
            break;
        }
    }

    // Once ALL pending loads are complete, it's safe to invalidate the XIP
    // cache and parse the disk images.  During bootstrap the Z80 uses physical
    // DRAM so there's no QMI contention.  During runtime (changeDisk), only
    // one drive loads at a time so this also works.
    bool anyPending = false;
    bool anyNeedsParse = false;
    for (int d = 0; d < UPD765_MAX_DRIVES; d++)
    {
        if (fdc->drive[d].loadPending)
            anyPending = true;
        if (fdc->drive[d].diskSize > 0 && !fdc->drive[d].diskLoaded)
            anyNeedsParse = true;
    }
    if (!anyPending && anyNeedsParse)
    {
        xip_cache_clean_all();
        xip_cache_invalidate_all();

        for (int d = 0; d < UPD765_MAX_DRIVES; d++)
        {
            t_uPD765Drive *drvp = &fdc->drive[d];
            if (drvp->diskSize > 0 && !drvp->diskLoaded)
            {
                drvp->diskImage = PSRAM_UNCACHED(drvp->diskImage);
                drvp->diskLoaded = true;

                if (!upd765_parseExtendedDsk(drvp))
                    upd765_parseStandardDsk(drvp);

                debugf("uPD765: LOAD OK drv=%d size=%d extDsk=%d cyl=%d hd=%d spt=%d\r\n",
                       d, drvp->diskSize, drvp->isExtendedDsk,
                       drvp->cylinders, drvp->heads, drvp->sectorsPerTrack);
            }
        }
    }

    // (Lazy loading: drives > 0 are loaded on first access, not at init.)
}

// ---------------------------------------------------------------------------
// Motor & Interrupt Query
// ---------------------------------------------------------------------------

void __func_in_RAM(upd765_setMotor)(t_uPD765 *fdc, bool on)
{
    fdc->motorOn = on;
}

bool __func_in_RAM(upd765_intPending)(t_uPD765 *fdc)
{
    return fdc->intPending;
}

// ---------------------------------------------------------------------------
// MSR Read (Port 0x00)
// ---------------------------------------------------------------------------

uint8_t __func_in_RAM(upd765_readStatus)(t_uPD765 *fdc)
{
    // After boot loading, return MSR=0x00 to mimic an uninitialized FDC.
    if (fdc->postBootIdle)
        return 0x00;

    // Command processing delay: the real uPD765 holds RQM=0 (MSR=0x10, CB only)
    // for several poll cycles after receiving a command, before the result is ready.
    // Without this, CP/M's polling code may not recognise the command was accepted.
    if (fdc->resultDelay > 0)
    {
        fdc->resultDelay--;
        return UPD765_MSR_CB;   // 0x10: busy, not ready
    }

    uint8_t msr = 0;
    if (fdc->rqm) msr |= UPD765_MSR_RQM;
    if (fdc->dio) msr |= UPD765_MSR_DIO;
    if (fdc->exm) msr |= UPD765_MSR_EXM;
    if (fdc->cb)  msr |= UPD765_MSR_CB;
    return msr;
}

// ---------------------------------------------------------------------------
// Helper: fill result buffer with standard 7-byte result
// ---------------------------------------------------------------------------

static void __func_in_RAM(upd765_fillResult)(t_uPD765 *fdc, uint8_t st0, uint8_t st1, uint8_t st2,
                              int c, int h, int r, int n)
{
    fdc->resultBuf[0] = st0;
    fdc->resultBuf[1] = st1;
    fdc->resultBuf[2] = st2;
    fdc->resultBuf[3] = (uint8_t)c;
    fdc->resultBuf[4] = (uint8_t)h;
    fdc->resultBuf[5] = (uint8_t)r;
    fdc->resultBuf[6] = (uint8_t)n;
    fdc->resultLen = 7;
    fdc->resultPos = 0;
}

static void __func_in_RAM(upd765_enterResult)(t_uPD765 *fdc)
{
    fdc->phase = UPD765_PHASE_RESULT;
    fdc->rqm = true;
    fdc->dio = true;   // FDC → CPU.
    fdc->exm = false;
    fdc->cb = true;
    // Assert intPending on result entry.  The PCW gate array deferred
    // interrupt model (JOYCE-style) propagates this through a deadline
    // timer, so it won't fire prematurely.  The latch is cleared when
    // SENSE INT is issued or all result bytes are read.
    fdc->intPending = true;
}

static void __func_in_RAM(upd765_enterIdle)(t_uPD765 *fdc)
{
    fdc->phase = UPD765_PHASE_IDLE;
    fdc->rqm = true;
    fdc->dio = false;
    fdc->exm = false;
    fdc->cb = false;
    fdc->currentCmd = UPD765_CMD_INVALID;
}

// ---------------------------------------------------------------------------
// Terminal Count — gate array asserts TC to terminate current operation.
// ---------------------------------------------------------------------------

void __func_in_RAM(upd765_assertTC)(t_uPD765 *fdc)
{
    if (fdc->phase == UPD765_PHASE_EXECUTION)
    {
        // TC terminates the current read/write with IC=00 (normal completion).
        // intPending stays asserted through the result phase — the deferred
        // gate array latch model prevents premature NMI delivery.
        upd765_fillResult(fdc,
            (fdc->currentDrive & UPD765_ST0_US_MASK) |
            (fdc->execHead ? UPD765_ST0_HD : 0),
            0, 0,
            fdc->execCyl, fdc->execHead, fdc->execSector, fdc->execSizeCode);
        upd765_enterResult(fdc);
    }
}

// ---------------------------------------------------------------------------
// Command Execution
// ---------------------------------------------------------------------------

static void __func_in_RAM(upd765_execCommand)(t_uPD765 *fdc)
{
    int unit;

    // Compact command trace (one line per command).
    if (fdc->traceEnabled)
    {
        switch (fdc->currentCmd)
        {
        case UPD765_CMD_READ_DATA:
        case UPD765_CMD_WRITE_DATA:
            debugf("F: %s C%d H%d R%d E%d\r\n",
                   fdc->currentCmd == UPD765_CMD_READ_DATA ? "RD" : "WR",
                   fdc->cmdBuf[2], (fdc->cmdBuf[1]>>2)&1, fdc->cmdBuf[4], fdc->cmdBuf[6]);
            break;
        case UPD765_CMD_SEEK:
            debugf("F: SK D%d C%d\r\n", fdc->cmdBuf[1]&3, fdc->cmdBuf[2]);
            break;
        case UPD765_CMD_RECALIBRATE:
            debugf("F: RC D%d\r\n", fdc->cmdBuf[1]&3);
            break;
        case UPD765_CMD_SENSE_INT_STATUS:
            debugf("F: SI sc=%d\r\n", fdc->senseIntCount);
            break;
        case UPD765_CMD_READ_ID:
            debugf("F: ID H%d\r\n", (fdc->cmdBuf[1]>>2)&1);
            break;
        default:
            debugf("F: cmd%d\r\n", fdc->currentCmd);
            break;
        }
    }

    switch (fdc->currentCmd)
    {
    // ----- SPECIFY (0x03) -----
    case UPD765_CMD_SPECIFY:
        fdc->srt = (fdc->cmdBuf[1] >> 4) & 0x0F;
        fdc->hut = fdc->cmdBuf[1] & 0x0F;
        fdc->hlt = (fdc->cmdBuf[2] >> 1) & 0x7F;
        fdc->ndm = fdc->cmdBuf[2] & 0x01;
        upd765_enterIdle(fdc);
        break;

    // ----- SENSE INTERRUPT STATUS (0x08) -----
    case UPD765_CMD_SENSE_INT_STATUS:
        if (fdc->senseIntCount > 0)
        {
            // Find the drive with a pending seek completion.
            for (int d = 0; d < UPD765_MAX_DRIVES; d++)
            {
                if (fdc->drive[d].seekComplete)
                {
                    fdc->resultBuf[0] = fdc->senseIntSt0[d];
                    fdc->resultBuf[1] = fdc->senseIntPcn[d];
                    fdc->drive[d].seekComplete = false;
                    fdc->senseIntCount--;
                    break;
                }
            }
        }
        else
        {
            // No pending interrupts — return ONLY ST0 with IC=10 (invalid).
            // Real uPD765: result is 1 byte only (no PCN) when no interrupt pending.
            // CP/M's BIOS issues SENSE INT in a loop until IC=10 signals "no more".
            fdc->resultBuf[0] = UPD765_ST0_IC_INVALID;
            fdc->resultLen = 1;
            fdc->resultPos = 0;
            fdc->phase = UPD765_PHASE_RESULT;
            fdc->rqm = true;
            fdc->dio = true;
            fdc->exm = false;
            fdc->cb = true;
            fdc->intPending = false;
            fdc->resultDelay = 4;
            break;
        }
        fdc->resultLen = 2;
        fdc->resultPos = 0;
        // SENSE INT STATUS enters result phase but does NOT generate a new
        // interrupt — it clears the existing one.  Don't use enterResult()
        // which sets intPending=true.
        fdc->phase = UPD765_PHASE_RESULT;
        fdc->rqm = true;
        fdc->dio = true;
        fdc->exm = false;
        fdc->cb = true;
        fdc->intPending = false;
        fdc->resultDelay = 4;
        break;

    // ----- SENSE DRIVE STATUS (0x04) -----
    case UPD765_CMD_SENSE_DRIVE_STATUS:
    {
        unit = fdc->cmdBuf[1] & 0x03;
        t_uPD765Drive *drv = &fdc->drive[unit];
        upd765_triggerLazyLoad(fdc, unit);  // Trigger load if not yet loaded.
        uint8_t st3 = unit & UPD765_ST3_US_MASK;
        if (fdc->cmdBuf[1] & 0x04) st3 |= UPD765_ST3_HD;  // Head from command.
        if (drv->diskLoaded)       st3 |= UPD765_ST3_RY;   // Drive ready.
        if (drv->cylinder == 0)    st3 |= UPD765_ST3_T0;
        if (drv->writeProtect)     st3 |= UPD765_ST3_WP;
        if (drv->heads > 1)        st3 |= UPD765_ST3_TS;   // Two-sided.
        fdc->resultBuf[0] = st3;
        fdc->resultLen = 1;
        fdc->resultPos = 0;
        upd765_enterResult(fdc);
        fdc->resultDelay = 4;   // Command→result delay.
        break;
    }

    // ----- RECALIBRATE (0x07) -----
    case UPD765_CMD_RECALIBRATE:
        unit = fdc->cmdBuf[1] & 0x03;
        fdc->drive[unit].cylinder = 0;
        fdc->drive[unit].pcn = 0;
        fdc->drive[unit].seekComplete = true;
        fdc->senseIntSt0[unit] = UPD765_ST0_SE | (unit & UPD765_ST0_US_MASK);
        fdc->senseIntPcn[unit] = 0;
        fdc->senseIntCount++;
        fdc->intPending = true;
        upd765_enterIdle(fdc);
        break;

    // ----- SEEK (0x0F) -----
    case UPD765_CMD_SEEK:
        unit = fdc->cmdBuf[1] & 0x03;
        fdc->drive[unit].cylinder = fdc->cmdBuf[2];
        fdc->drive[unit].pcn = fdc->cmdBuf[2];
        fdc->drive[unit].seekComplete = true;
        fdc->senseIntSt0[unit] = UPD765_ST0_SE | (unit & UPD765_ST0_US_MASK);
        fdc->senseIntPcn[unit] = fdc->cmdBuf[2];
        fdc->senseIntCount++;
        fdc->intPending = true;
        upd765_enterIdle(fdc);
        break;

    // ----- READ DATA (0x06) / READ DELETED DATA (0x0C) -----
    case UPD765_CMD_READ_DATA:
    case UPD765_CMD_READ_DELETED_DATA:
    {
        unit = fdc->cmdBuf[1] & 0x03;
        fdc->currentDrive = unit;
        t_uPD765Drive *drv = &fdc->drive[unit];
        upd765_triggerLazyLoad(fdc, unit);
        fdc->execCyl = fdc->cmdBuf[2];
        fdc->execHead = fdc->cmdBuf[3];
        fdc->execSector = fdc->cmdBuf[4];
        fdc->execSizeCode = fdc->cmdBuf[5];
        fdc->execEot = fdc->cmdBuf[6];
        fdc->execMultiTrack = (fdc->cmdFlags & UPD765_CMD_MT) != 0;

        drv->head = fdc->execHead;
        int secSize = 128 << fdc->execSizeCode;

        if (!drv->diskLoaded)
        {
            upd765_fillResult(fdc,
                UPD765_ST0_IC_ABNORMAL | UPD765_ST0_NR | (unit & UPD765_ST0_US_MASK),
                UPD765_ST1_MA, 0,
                fdc->execCyl, fdc->execHead, fdc->execSector, fdc->execSizeCode);
            upd765_enterResult(fdc);
            return;
        }

        // Find sector in disk image.
        uint32_t dataOff, dataLen;
        if (!upd765_findSector(drv, fdc->execCyl, fdc->execHead, fdc->execSector, &dataOff, &dataLen))
        {
            upd765_fillResult(fdc,
                UPD765_ST0_IC_ABNORMAL | (unit & UPD765_ST0_US_MASK) | (fdc->execHead ? UPD765_ST0_HD : 0),
                UPD765_ST1_ND, 0,
                fdc->execCyl, fdc->execHead, fdc->execSector, fdc->execSizeCode);
            upd765_enterResult(fdc);
            return;
        }

        // Copy sector data into transfer buffer.
        int copyLen = (int)dataLen < secSize ? (int)dataLen : secSize;
        if (dataOff + copyLen <= drv->diskSize)
            memcpy(fdc->dataBuf, drv->diskImage + dataOff, copyLen);
        else
            memset(fdc->dataBuf, 0xE5, copyLen);
        fdc->dataLen = copyLen;
        fdc->dataPos = 0;
        // Sector data loaded — trace is in the F: command trace (execCommand).

        // Enter execution phase — CPU reads data via readData().
        // Assert intPending so the PCW gate array can generate NMI.
        // CP/M's BIOS uses NMI-driven transfer: the NMI handler at F905h
        // polls MSR/EXM and reads the entire sector inside the handler,
        // then sends TC via OUT (F8h),05h.
        fdc->phase = UPD765_PHASE_EXECUTION;
        fdc->rqm = true;
        fdc->dio = true;   // FDC → CPU.
        fdc->exm = true;
        fdc->cb = true;
        fdc->intPending = true;
        break;
    }

    // ----- WRITE DATA (0x05) / WRITE DELETED DATA (0x09) -----
    case UPD765_CMD_WRITE_DATA:
    case UPD765_CMD_WRITE_DELETED_DATA:
    {
        unit = fdc->cmdBuf[1] & 0x03;
        fdc->currentDrive = unit;
        t_uPD765Drive *drv = &fdc->drive[unit];
        upd765_triggerLazyLoad(fdc, unit);
        fdc->execCyl = fdc->cmdBuf[2];
        fdc->execHead = fdc->cmdBuf[3];
        fdc->execSector = fdc->cmdBuf[4];
        fdc->execSizeCode = fdc->cmdBuf[5];
        fdc->execEot = fdc->cmdBuf[6];
        fdc->execMultiTrack = (fdc->cmdFlags & UPD765_CMD_MT) != 0;

        drv->head = fdc->execHead;

        if (!drv->diskLoaded)
        {
            upd765_fillResult(fdc,
                UPD765_ST0_IC_ABNORMAL | UPD765_ST0_NR | (unit & UPD765_ST0_US_MASK),
                UPD765_ST1_MA, 0,
                fdc->execCyl, fdc->execHead, fdc->execSector, fdc->execSizeCode);
            upd765_enterResult(fdc);
            return;
        }

        if (drv->writeProtect)
        {
            upd765_fillResult(fdc,
                UPD765_ST0_IC_ABNORMAL | (unit & UPD765_ST0_US_MASK),
                UPD765_ST1_NW, 0,
                fdc->execCyl, fdc->execHead, fdc->execSector, fdc->execSizeCode);
            upd765_enterResult(fdc);
            return;
        }

        fdc->dataLen = 128 << fdc->execSizeCode;
        fdc->dataPos = 0;

        // Enter execution phase — CPU writes data via writeData().
        // Assert intPending for NMI-driven transfer (same as READ DATA).
        fdc->phase = UPD765_PHASE_EXECUTION;
        fdc->rqm = true;
        fdc->dio = false;  // CPU → FDC.
        fdc->exm = true;
        fdc->intPending = true;
        fdc->cb = true;
        break;
    }

    // ----- READ ID (0x0A) -----
    case UPD765_CMD_READ_ID:
    {
        unit = fdc->cmdBuf[1] & 0x03;
        fdc->currentDrive = unit;
        t_uPD765Drive *drv = &fdc->drive[unit];
        upd765_triggerLazyLoad(fdc, unit);
        int head = (fdc->cmdBuf[1] >> 2) & 0x01;
        drv->head = head;

        // Simulate rotation: return the "next" sector under the head.
        fdc->rotationSector++;
        if (fdc->rotationSector > drv->sectorsPerTrack)
            fdc->rotationSector = 1;

        int cyl = drv->cylinder;
        uint8_t st0 = (unit & UPD765_ST0_US_MASK) | (head ? UPD765_ST0_HD : 0);

        if (!drv->diskLoaded)
            st0 |= UPD765_ST0_IC_ABNORMAL | UPD765_ST0_NR;

        upd765_fillResult(fdc, st0, 0, 0,
                          cyl, head, fdc->rotationSector, fdc->execSizeCode ? fdc->execSizeCode : 2);
        upd765_enterResult(fdc);
        fdc->resultDelay = 4;   // Command→result delay.
        break;
    }

    // ----- FORMAT TRACK (0x0D) -----
    case UPD765_CMD_FORMAT_TRACK:
    {
        unit = fdc->cmdBuf[1] & 0x03;
        fdc->currentDrive = unit;
        t_uPD765Drive *drv = &fdc->drive[unit];
        upd765_triggerLazyLoad(fdc, unit);
        fdc->execSizeCode = fdc->cmdBuf[2];
        int sc = fdc->cmdBuf[3];         // Sectors per track.
        // cmdBuf[4] = GPL, cmdBuf[5] = D (fill byte) — not needed for DSK images.

        // Expect SC × 4 bytes of C/H/R/N data from CPU.
        fdc->dataLen = sc * 4;
        fdc->dataPos = 0;

        if (drv->writeProtect || !drv->diskLoaded)
        {
            upd765_fillResult(fdc,
                UPD765_ST0_IC_ABNORMAL | (unit & UPD765_ST0_US_MASK),
                drv->writeProtect ? UPD765_ST1_NW : UPD765_ST1_MA, 0,
                drv->cylinder, drv->head, 0, fdc->execSizeCode);
            upd765_enterResult(fdc);
            return;
        }

        // Enter execution phase — CPU writes C/H/R/N × SC format data.
        fdc->phase = UPD765_PHASE_EXECUTION;
        fdc->rqm = true;
        fdc->dio = false;  // CPU → FDC.
        fdc->exm = true;
        fdc->cb = true;
        break;
    }

    default:
        // Unknown/unimplemented command — return invalid.
        fdc->resultBuf[0] = UPD765_ST0_IC_INVALID;
        fdc->resultLen = 1;
        fdc->resultPos = 0;
        upd765_enterResult(fdc);
        break;
    }
}

// ---------------------------------------------------------------------------
// Write sector data to disk image and queue write-back to SD card.
// ---------------------------------------------------------------------------
static void __func_in_RAM(upd765_writeSectorToImage)(t_uPD765 *fdc)
{
    t_uPD765Drive *drv = &fdc->drive[fdc->currentDrive];
    uint32_t dataOff, dataLen;
    if (!upd765_findSector(drv, fdc->execCyl, fdc->execHead, fdc->execSector, &dataOff, &dataLen))
    {
        upd765_fillResult(fdc,
            UPD765_ST0_IC_ABNORMAL | (fdc->currentDrive & UPD765_ST0_US_MASK),
            UPD765_ST1_ND, 0,
            fdc->execCyl, fdc->execHead, fdc->execSector, fdc->execSizeCode);
        upd765_enterResult(fdc);
        return;
    }

    int writeLen = fdc->dataPos < (int)dataLen ? fdc->dataPos : (int)dataLen;
    if (dataOff + writeLen <= drv->diskSize)
    {
        memcpy(drv->diskImage + dataOff, fdc->dataBuf, writeLen);

        // Queue write-back to SD card.
        drv->writePending = true;
        drv->pendingWriteId = fdc->nextRequestId++;
        t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = drv, .requestId = drv->pendingWriteId};
        strncpy(msg.sectorOp.filename, drv->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
        msg.sectorOp.offset = dataOff;
        msg.sectorOp.size = writeLen;
        msg.sectorOp.buffer = drv->diskImage + dataOff;
        if (!queue_try_add(fdc->requestQueue, &msg))
            debugf("uPD765: writeSector queue full!\r\n");
    }

    // Advance to next sector or complete.
    if (fdc->execSector < fdc->execEot)
    {
        fdc->execSector++;
        fdc->dataPos = 0;
        fdc->dataLen = 128 << fdc->execSizeCode;
        // Stay in EXECUTION phase for next sector.
    }
    else
    {
        // All sectors written — normal completion (TC simulated).
        upd765_fillResult(fdc,
            (fdc->currentDrive & UPD765_ST0_US_MASK) | (fdc->execHead ? UPD765_ST0_HD : 0),
            0, 0,
            fdc->execCyl, fdc->execHead, fdc->execSector + 1, fdc->execSizeCode);
        upd765_enterResult(fdc);
    }
}

// ---------------------------------------------------------------------------
// Format track: after receiving all C/H/R/N data, fill sectors with 0xE5.
// ---------------------------------------------------------------------------
static void __func_in_RAM(upd765_execFormatComplete)(t_uPD765 *fdc)
{
    int unit = fdc->currentDrive;
    t_uPD765Drive *drv = &fdc->drive[unit];
    int sc = fdc->dataPos / 4;
    int secSize = 128 << fdc->execSizeCode;
    int cyl = drv->cylinder;
    int head = drv->head;

    // For each sector in the format data, find and fill it.
    for (int s = 0; s < sc; s++)
    {
        int r = fdc->dataBuf[s * 4 + 2];  // Sector ID from format data.
        uint32_t dataOff, dataLen;
        if (upd765_findSector(drv, cyl, head, r, &dataOff, &dataLen))
        {
            int fillLen = (int)dataLen < secSize ? (int)dataLen : secSize;
            memset(drv->diskImage + dataOff, 0xE5, fillLen);
        }
    }

    // Queue full track write-back.
    int trackIdx = cyl * drv->heads + head;
    if (trackIdx < drv->totalTracks && trackIdx < UPD765_MAX_TRACKS)
    {
        uint32_t trackOff = drv->trackOffsets[trackIdx];
        uint32_t trackSz = drv->trackSizes[trackIdx];
        if (trackSz > 0 && trackOff + trackSz <= drv->diskSize)
        {
            drv->writePending = true;
            drv->pendingWriteId = fdc->nextRequestId++;
            t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = drv, .requestId = drv->pendingWriteId};
            strncpy(msg.sectorOp.filename, drv->filename, MAX_IC_FILENAME_LEN - 1);
            msg.sectorOp.offset = trackOff;
            msg.sectorOp.size = trackSz;
            msg.sectorOp.buffer = drv->diskImage + trackOff;
            if (!queue_try_add(fdc->requestQueue, &msg))
                debugf("uPD765: formatTrack queue full!\r\n");
        }
    }

    upd765_fillResult(fdc,
        (unit & UPD765_ST0_US_MASK) | (head ? UPD765_ST0_HD : 0),
        0, 0,
        cyl, head, sc > 0 ? fdc->dataBuf[(sc - 1) * 4 + 2] : 0, fdc->execSizeCode);
    upd765_enterResult(fdc);
}

// ---------------------------------------------------------------------------
// Data Register Write (Port 0x01) — Command/Data Input
// ---------------------------------------------------------------------------

void __func_in_RAM(upd765_writeData)(t_uPD765 *fdc, uint8_t val)
{
    fdcLog(fdc, 'W', val);

    switch (fdc->phase)
    {
    case UPD765_PHASE_IDLE:
    {
        // First byte: decode command.
        fdc->cmdBuf[0] = val;
        fdc->cmdFlags = val & 0xE0;  // MT, MF, SK.
        fdc->cmdPos = 1;

        // Look up command in decode table.
        fdc->currentCmd = UPD765_CMD_INVALID;
        for (int i = 0; i < (int)CMD_TABLE_SIZE; i++)
        {
            if ((val & cmdTable[i].mask) == cmdTable[i].value)
            {
                fdc->currentCmd = cmdTable[i].id;
                fdc->cmdLen = 1 + cmdTable[i].paramCount;
                break;
            }
        }

        if (fdc->currentCmd == UPD765_CMD_INVALID)
        {
            // Invalid command — return ST0 = 0x80.
            fdc->resultBuf[0] = UPD765_ST0_IC_INVALID;
            fdc->resultLen = 1;
            fdc->resultPos = 0;
            upd765_enterResult(fdc);
            return;
        }

        fdc->cb = true;
        fdc->dio = false;  // CPU → FDC for parameters.

        // If no parameters needed, execute immediately.
        if (fdc->cmdLen <= 1)
        {
            upd765_execCommand(fdc);
        }
        else
        {
            fdc->phase = UPD765_PHASE_COMMAND;
        }
        break;
    }

    case UPD765_PHASE_COMMAND:
        // Collect parameter bytes.
        if (fdc->cmdPos < UPD765_MAX_CMD_BYTES)
            fdc->cmdBuf[fdc->cmdPos] = val;
        fdc->cmdPos++;

        if (fdc->cmdPos >= fdc->cmdLen)
        {
            // All parameters received — execute command.
            upd765_execCommand(fdc);
        }
        break;

    case UPD765_PHASE_EXECUTION:
        // CPU writing data bytes (WRITE DATA or FORMAT TRACK).
        if (fdc->dataPos < (int)sizeof(fdc->dataBuf))
            fdc->dataBuf[fdc->dataPos] = val;
        fdc->dataPos++;

        if (fdc->currentCmd == UPD765_CMD_FORMAT_TRACK)
        {
            if (fdc->dataPos >= fdc->dataLen)
                upd765_execFormatComplete(fdc);
        }
        else
        {
            // WRITE DATA: sector complete?
            if (fdc->dataPos >= fdc->dataLen)
                upd765_writeSectorToImage(fdc);
        }
        break;

    case UPD765_PHASE_RESULT:
        // Spurious write during result phase — ignore.
        break;
    }
}

// ---------------------------------------------------------------------------
// Data Register Read (Port 0x01) — Data/Result Output
// ---------------------------------------------------------------------------

uint8_t __func_in_RAM(upd765_readData)(t_uPD765 *fdc)
{
    uint8_t val = 0xFF;

    switch (fdc->phase)
    {
    case UPD765_PHASE_EXECUTION:
    {
        // CPU reading data bytes (READ DATA).
        // If previous sector completed, advance now (deferred to allow TC between sectors).
        if (fdc->dataPos >= fdc->dataLen && fdc->dataLen > 0)
        {
            t_uPD765Drive *drv = &fdc->drive[fdc->currentDrive];
            if (fdc->execSector < fdc->execEot)
            {
                fdc->execSector++;
                uint32_t dataOff, dataLen;
                if (upd765_findSector(drv, fdc->execCyl, fdc->execHead, fdc->execSector, &dataOff, &dataLen))
                {
                    int secSize = 128 << fdc->execSizeCode;
                    int copyLen = (int)dataLen < secSize ? (int)dataLen : secSize;
                    if (dataOff + copyLen <= drv->diskSize)
                        memcpy(fdc->dataBuf, drv->diskImage + dataOff, copyLen);
                    else
                        memset(fdc->dataBuf, 0xE5, copyLen);
                    fdc->dataLen = copyLen;
                    fdc->dataPos = 0;
                    if (fdc->traceEnabled)
                    {
                        uint16_t csum = 0;
                        for (int j = 0; j < copyLen; j++) csum += fdc->dataBuf[j];
                        debugf("uPD765: RD C=%d H=%d R=%d off=%06X sum=%04X data=%02X %02X %02X %02X %02X %02X %02X %02X\r\n",
                               fdc->execCyl, fdc->execHead, fdc->execSector, dataOff, csum,
                               fdc->dataBuf[0], fdc->dataBuf[1], fdc->dataBuf[2], fdc->dataBuf[3],
                               fdc->dataBuf[4], fdc->dataBuf[5], fdc->dataBuf[6], fdc->dataBuf[7]);
                    }
                }
                else
                {
                    upd765_fillResult(fdc,
                        UPD765_ST0_IC_ABNORMAL | (fdc->currentDrive & UPD765_ST0_US_MASK) |
                        (fdc->execHead ? UPD765_ST0_HD : 0),
                        UPD765_ST1_ND, 0,
                        fdc->execCyl, fdc->execHead, fdc->execSector, fdc->execSizeCode);
                    upd765_enterResult(fdc);
                    break;
                }
            }
            else
            {
                // EOT reached — stay in execution and return padding bytes
                // (0x00) until the gate array asserts TC.  The PCW BIOS NMI
                // handler reads 6 extra bytes from port 0x01 after the sector
                // data (sector ID/CRC on real hardware).  If we enter result
                // here, those 6 reads consume result bytes → data corruption.
                val = 0x00;
                break;
            }
        }

        if (fdc->dataPos < fdc->dataLen)
        {
            val = fdc->dataBuf[fdc->dataPos++];
        }
        break;
    }

    case UPD765_PHASE_RESULT:
        if (fdc->resultPos < fdc->resultLen)
        {
            val = fdc->resultBuf[fdc->resultPos++];
            fdcLog(fdc, 'R', val);
        }

        if (fdc->resultPos >= fdc->resultLen)
        {
            // All result bytes read — return to idle, clear interrupt.
            fdc->intPending = false;
            upd765_enterIdle(fdc);
        }
        break;

    default:
        // Read during IDLE or COMMAND — return 0xFF.
        break;
    }

    return val;
}
