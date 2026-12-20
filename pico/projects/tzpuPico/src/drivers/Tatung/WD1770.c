/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            WD1770.c
// Created:         Oct 2025
// Author(s):       Philip Smart
// Description:     WD1770 Floppy Disk Controller Emulation
//
//                  Full emulation of the WD1770 FDC for Tatung Einstein TC01 with support for:
//                  - Raw and Extended CPC .DSK formats
//                  - Async disk I/O via Pico inter-core queues
//                  - Z80-compatible register interface
//                  - Motor spin-up, index pulse, DRQ/INTRQ timing
//
//                  Open Source — Contributions Welcome!
//                  GitHub: https://github.com/your-repo-link-here
//
// Copyright:       (c) 2019-2025 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "hardware/xip_cache.h"
#include "debug.h"
#include "intercore.h"
#include "drivers/Tatung/WD1770.h"

// DRQ deferral counter: readSector sets to 1, first status read decrements
// to 0 (returns DRQ=0 so software sees the "seeking" state), second read
// finds counter=0 and asserts DRQ.  Separate from addressSector which is
// used by READ ADDRESS for sector rotation simulation.
static int fdcDrqDelay = 0;
static int fdcBusyDelay = 0;           // TYPE_I busy persistence: decrements on each status read

// FDC I/O trace ring buffer — enabled via debug shell "fdctrace on".
#define FDC_DBG_SZ 64
static struct { uint8_t port; uint8_t rw; uint8_t val; uint8_t st; } fdcDbg[FDC_DBG_SZ];
static int fdcDbgHead = 0;
static int fdcDbgCount = 0;
bool fdc1770DbgEnabled = false;
static int fdcStatusReadCount = 0;   // Diagnostic: count status reads for trace

static t_WD1770 *fdcDbgInstance = NULL;  // Saved for dump function.

static int wd1770_getD88TrackSectors(t_WD1770 *wd, int track, int head);

static void fdcLog(uint8_t port, uint8_t rw, uint8_t val, uint8_t st)
{
    if (!fdc1770DbgEnabled) return;
    fdcDbg[fdcDbgHead] = (typeof(fdcDbg[0])){port, rw, val, st};
    fdcDbgHead = (fdcDbgHead + 1) % FDC_DBG_SZ;
    fdcDbgCount++;
}

void WD1770_dumpLog(void)
{
    debugf("FDC log (%d entries, newest last):\r\n", fdcDbgCount > FDC_DBG_SZ ? FDC_DBG_SZ : fdcDbgCount);
    int start = fdcDbgCount > FDC_DBG_SZ ? fdcDbgHead : 0;
    int count = fdcDbgCount > FDC_DBG_SZ ? FDC_DBG_SZ : fdcDbgCount;
    for (int i = 0; i < count; i++)
    {
        int idx = (start + i) % FDC_DBG_SZ;
        const char *portName[] = {"CMD/ST", "TRACK ", "SECTOR", "DATA  ", "DRVSEL", "SIDE  ", "DDEN  "};
        int pn = fdcDbg[idx].port;
        debugf("  %s %s %02X", pn < 7 ? portName[pn] : "???",
               fdcDbg[idx].rw ? "RD" : "WR", fdcDbg[idx].val);
        if (pn == 0)
            debugf(" st=%02X", fdcDbg[idx].st);
        debugf("\r\n");
    }
    if (fdcDbgInstance)
    {
        t_WD1770 *wd = fdcDbgInstance;
        debugf("FDC state: trk=%d sec=%d head=%d motor=%d busy=%d drq=%d loaded=%d op=%d\r\n",
               wd->trackReg, wd->sectorReg, wd->currentHead, wd->motorOn,
               wd->busy, wd->drq, wd->diskLoaded, wd->currentOperation);
    }
}

// Log helpers for drive/side/dden ports — called from interface I/O handlers.
void WD1770_logDriveSel(uint8_t val) { fdcLog(4, 0, val, 0); }
void WD1770_logSideSel(uint8_t val)  { fdcLog(5, 0, val, 0); }
void WD1770_logDDENSel(uint8_t val)  { fdcLog(6, 0, val, 0); }

/**
 * @brief Compute CRC16-CCITT (used for future format support)
 * @param data Pointer to data
 * @param len Length of data
 * @return CRC16 value
 */
static uint16_t wd1770_crc16Ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    uint16_t poly = 0x1021;
    for (size_t i = 0; i < len; i++)
    {
        crc ^= ((uint16_t) data[i] << 8);
        for (int j = 0; j < 8; j++)
        {
            crc = (crc & 0x8000) ? (crc << 1) ^ poly : crc << 1;
        }
    }
    return crc;
}

/**
 * @brief Configure disk geometry based on machine type
 * @param wd Controller state
 * @param machineType EINSTEIN_TC01, etc.
 * @return true if valid geometry
 */
bool wd1770_setDiskSize(t_WD1770 *wd, int machineType)
{
    wd->machineType = machineType;
    wd->spinUpUs = SPIN_UP_US;  // Default spin-up time; overridden per-machine below if needed.
    switch (machineType)
    {
    case EINSTEIN_TC01:
        wd->cylinders = 40;
        wd->heads = 1;
        wd->sectorsPerTrack = 10;
        wd->sectorSize = 512;
        wd->sectorStart = 0;       // Einstein sectors are numbered 0-9
        wd->densityMfm = true;
        break;
    default:
        wd->cylinders = 40;
        wd->heads = 1;
        wd->sectorsPerTrack = 10;
        wd->sectorSize = 512;
        wd->sectorStart = 0;
        wd->densityMfm = true;
        break;
    }
    return (wd->cylinders != 0);
}

/**
 * @brief Calculate total disk image size in bytes
 * @param wd Controller state
 * @param machineType Machine type
 * @return Size in bytes
 */
int wd1770_getDiskSize(t_WD1770 *wd, int machineType)
{
    if (wd->cylinders == 0 && !wd1770_setDiskSize(wd, machineType))
        return 0;
    return wd->cylinders * wd->heads * wd->sectorsPerTrack * wd->sectorSize;
}

/**
 * @brief Get sectors and size for a specific track/head
 * @param wd Controller state
 * @param track Track number
 * @param head Head number
 * @param sectors Output: number of sectors
 * @param sectorSize Output: size of each sector
 */
void wd1770_getTrackParams(t_WD1770 *wd, int track, int head, int *sectors, int *sectorSize)
{
    if (wd->isExtendedDsk)
    {
        int idx = track * wd->heads + head;
        if (idx < wd->totalTracks && wd->trackSizes[idx] > 0)
        {
            uint8_t *tib = wd->diskImage + wd->trackOffsets[idx];
            if (strncmp((char *) tib, "Track-Info\r\n", 12) == 0)
            {
                *sectors = tib[0x15];
                *sectorSize = 128 << tib[0x18 + 3];
                return;
            }
        }
    }
    if (wd->isD88)
    {
        int nsec = wd1770_getD88TrackSectors(wd, track, head);
        if (nsec > 0)
        {
            *sectors = nsec;
            // Read sector size from first sector header's N field via physical mapping.
            int physIdx = track * wd->heads + head;
            int mapSize = wd->cylinders * wd->heads;
            if (wd->d88PhysMap && physIdx >= 0 && physIdx < mapSize && wd->d88PhysMap[physIdx] >= 0)
            {
                uint32_t trkOfs = wd->trackOffsets[wd->d88PhysMap[physIdx]];
                uint8_t N = wd->diskImage[trkOfs + 3];
                *sectorSize = 128 << N;
            }
            return;
        }
    }
    *sectors = wd->sectorsPerTrack;
    *sectorSize = wd->sectorSize;
}

/**
 * @brief Generate unique ID for async requests
 * @param wd Controller state
 * @return Request ID
 */
uint32_t wd1770_getNextRequestId(t_WD1770 *wd)
{
    uint32_t id = wd->nextRequestId++;
    if (wd->nextRequestId == 0)
        wd->nextRequestId = 1;
    return id;
}

/**
 * @brief Process responses from Core 0 (SD card handler)
 * @param wd Controller state
 * @param responseQueue Queue from Core 0
 * @return Number of messages processed
 */
int wd1770_processDeviceResponses(t_WD1770 *wd, queue_t *responseQueue)
{
    int count = 0;
    t_CoreMsg msg;

    while (queue_try_remove(responseQueue, &msg))
    {
        if (msg.context != (void *) wd)
        {
            queue_add_blocking(responseQueue, &msg);
            break;
        }

        switch (msg.type)
        {
        case MSG_LOAD_COMPLETE:
            wd->opState.loadPending = false;
            wd->diskLoaded = msg.response.success;
            if (!msg.response.success)
            {
                if (fdc1770DbgEnabled) debugf("FDC:LOAD FAILED\r\n");
                wd1770_setStatusFlag(wd, WD1770_STATUS_CRC_ERROR);
            }
            else
            {
                // The disk image was loaded by Core 0 via SPI DMA, which writes
                // directly to PSRAM without updating Core 1's XIP cache.
                // xip_cache_invalidate_range does NOT work for PSRAM on RP2350.
                // Full cache flush: clean (write-back dirty lines including our
                // struct field writes) then invalidate (discard stale image data).
                wd->diskSize = msg.response.size;
                wd->diskImage = PSRAM_UNCACHED(wd->diskImage);
                xip_cache_clean_all();
                xip_cache_invalidate_all();
                wd->isExtendedDsk = wd1770_parseExtendedDsk(wd);
                if (!wd->isExtendedDsk)
                    wd->isExtendedDsk = wd1770_parseStandardDsk(wd);
                if (!wd->isExtendedDsk)
                    wd1770_parseD88(wd);
                if (fdc1770DbgEnabled) debugf("FDC:LOAD OK size=%d extDsk=%d d88=%d diskImg=%p\r\n", wd->diskSize, wd->isExtendedDsk, wd->isD88, wd->diskImage);

                // Dump track 0 sector IDs and first data byte (enabled via "fdctrace on").
                if (fdc1770DbgEnabled && wd->isExtendedDsk)
                {
                    int idx = 0;  // Track 0, head 0.
                    if (idx < wd->totalTracks && wd->trackSizes[idx] > 0)
                    {
                        uint8_t *tib = wd->diskImage + wd->trackOffsets[idx];
                        if (strncmp((char *)tib, "Track-Info\r\n", 12) == 0)
                        {
                            int nsec = tib[0x15];
                            uint32_t dOfs = wd->trackOffsets[idx] + 0x100;
                            debugf("FDC:T0 %d sectors:", nsec);
                            for (int s = 0; s < nsec && s < 16; s++)
                            {
                                uint8_t *si = tib + 0x18 + s * 8;
                                uint32_t secLen = (si[7] << 8) | si[6];
                                if (secLen == 0) secLen = 128 << (si[3] & 0x07);
                                debugf(" R%d[%02X]", si[2], wd->diskImage[dOfs]);
                                dOfs += secLen;
                            }
                            debugf("\r\n");
                        }
                    }
                }
                else if (fdc1770DbgEnabled && wd->isD88)
                {
                    int physIdx = 0;
                    int mapSize = wd->cylinders * wd->heads;
                    if (wd->d88PhysMap && physIdx < mapSize && wd->d88PhysMap[physIdx] >= 0)
                    {
                        uint32_t trkOfs = wd->trackOffsets[wd->d88PhysMap[physIdx]];
                        int nsec = wd1770_getD88TrackSectors(wd, 0, 0);
                        uint32_t secOfs = trkOfs;
                        debugf("FDC:T0 %d sectors:", nsec);
                        for (int s = 0; s < nsec && s < 16; s++)
                        {
                            if (secOfs + 16 > wd->diskSize) break;
                            uint8_t R = wd->diskImage[secOfs + 2];
                            uint16_t dSz = wd->diskImage[secOfs + 0x0E] | (wd->diskImage[secOfs + 0x0F] << 8);
                            debugf(" R%d[%02X]", R, wd->diskImage[secOfs + 16]);
                            secOfs += 16 + dSz;
                        }
                        debugf("\r\n");
                    }
                }
                else if (fdc1770DbgEnabled)
                {
                    // Raw format: show first byte of each sector on track 0.
                    int secs = wd->sectorsPerTrack;
                    int secSz = wd->sectorSize;
                    debugf("FDC:T0 raw %d sectors (start=%d):", secs, wd->sectorStart);
                    for (int s = 0; s < secs && s < 16; s++)
                    {
                        uint32_t off = s * secSz;
                        if (off < wd->diskSize)
                            debugf(" S%d[%02X]", wd->sectorStart + s, wd->diskImage[off]);
                    }
                    debugf("\r\n");
                }
            }
            wd->intrq = true;
            break;

        case MSG_WRITE_COMPLETE:
            if (msg.requestId == wd->opState.pendingWriteId)
            {
                wd->opState.writePending = false;
                // Don't propagate SD card write failures to the Z80 as FDC CRC errors.
                // The in-memory disk image is already updated (memcpy before IPC queue).
                // Setting CRC_ERROR here poisons the status register — the Z80 sees it
                // on the next unrelated read and reports a spurious !Y error.
                if (!msg.response.success)
                    debugf("WD1770: WriteSector IPC failed (SD persist error, in-memory OK)\r\n");
                wd->intrq = true;
            }
            break;

        case MSG_READ_COMPLETE:
            if (msg.requestId == wd->opState.pendingReadId)
            {
                wd->opState.readPending = false;
                if (!msg.response.success)
                    wd1770_setStatusFlag(wd, WD1770_STATUS_CRC_ERROR);
                wd->drq = true;
                wd->intrq = true;
            }
            break;

        default:
            break;
        }
        count++;
    }
    return count;
}

/**
 * @brief Process any pending responses
 * @param wd Controller state
 */
void wd1770_processResponses(t_WD1770 *wd)
{
    wd1770_processDeviceResponses(wd, wd->responseQueue);
}

/**
 * @brief Parse Extended CPC .DSK header and build track table
 * @param wd Controller state
 * @return true if valid extended format
 */
bool wd1770_parseExtendedDsk(t_WD1770 *wd)
{
    uint8_t *img = wd->diskImage;
    if (strncmp((char *) img, "EXTENDED CPC DSK File", 21) != 0)
        return false;

    wd->isExtendedDsk = true;
    wd->cylinders = img[0x30];
    wd->heads = img[0x31];
    wd->totalTracks = wd->cylinders * wd->heads;

    wd->trackSizes = calloc(wd->totalTracks, sizeof(uint32_t));
    wd->trackOffsets = calloc(wd->totalTracks, sizeof(uint32_t));
    if (!wd->trackSizes || !wd->trackOffsets)
    {
        wd->isExtendedDsk = false;
        free(wd->trackSizes);
        free(wd->trackOffsets);
        wd->trackSizes = wd->trackOffsets = NULL;
        return false;
    }

    memset(wd->trackSizes, 0, wd->totalTracks * sizeof(uint32_t));
    memset(wd->trackOffsets, 0, wd->totalTracks * sizeof(uint32_t));

    uint32_t offset = 0x100;
    for (int i = 0; i < wd->totalTracks; i++)
    {
        uint32_t size = img[0x34 + i] * 256;
        wd->trackSizes[i] = size;
        wd->trackOffsets[i] = offset;
        offset += size;
    }

    wd->diskSize = offset;
    if (fdc1770DbgEnabled) debugf("FDC:ExtDSK cyl=%d heads=%d tracks=%d size=%d\r\n", wd->cylinders, wd->heads, wd->totalTracks, offset);
    return true;
}

/**
 * @brief Parse D88 disk image and convert to raw flat format in-place.
 *
 * D88 is a standard disk image format used by various Japanese computer emulators.
 * It stores a 688-byte (0x2B0) file header followed by per-sector headers
 * interleaved with sector data.
 *
 * D88 Header (688 bytes):
 *   0x00-0x10 : Disk name (17 bytes, null-terminated)
 *   0x11-0x19 : Reserved
 *   0x1A      : Write protect (0x00 = normal, non-zero = protected)
 *   0x1B      : Media type (0x00=2D, 0x10=2DD, 0x20=2HD)
 *   0x1C-0x1F : Disk size in bytes (LE, total file size)
 *   0x20-0x2AF: Track offset table (164 DWORDs, 0 if unformatted)
 *
 * D88 Sector Header (16 bytes per sector):
 *   0x00 : C (cylinder)
 *   0x01 : H (head)
 *   0x02 : R (sector ID, 1-based)
 *   0x03 : N (size code: bytes = 128 << N)
 *   0x04 : Sectors in track (LE word)
 *   0x06 : Density (0x00=MFM, 0x40=FM)
 *   0x07 : Deleted mark (0x00=normal, 0x10=deleted)
 *   0x08 : FDC status
 *   0x09-0x0D: Reserved
 *   0x0E : Actual data size (LE word)
 *
 * After parsing, sector data is placed into the flat raw layout that
 * the WD1770 raw-format read/write code expects. Since D88 data always
 * starts at offset 0x2B0 and raw offsets start at 0, the in-place
 * conversion is safe (destination is always below source).
 *
 * @param wd Controller state (diskImage contains the loaded D88 file)
 * @return true if valid D88 format was detected and converted
 */
bool wd1770_parseD88(t_WD1770 *wd)
{
    uint8_t *img = wd->diskImage;
    uint32_t fileSize = wd->diskSize;

    // D88 header is 0x2B0 bytes; reject anything too small.
    if (fileSize <= 0x2B0)
        return false;

    // First track offset must equal header size (0x2B0).
    uint32_t firstTrackOfs = img[0x20] | (img[0x21] << 8) | (img[0x22] << 16) | (img[0x23] << 24);
    if (firstTrackOfs != 0x2B0)
        return false;

    // Disk size field must match loaded file size.
    uint32_t headerDiskSize = img[0x1C] | (img[0x1D] << 8) | (img[0x1E] << 16) | (img[0x1F] << 24);
    if (headerDiskSize != fileSize)
        return false;

    // Count tracks from the offset table.
    int totalTracks = 0;
    for (int i = 0; i < 164; i++)
    {
        int o = 0x20 + i * 4;
        uint32_t tOfs = img[o] | (img[o + 1] << 8) | (img[o + 2] << 16) | (img[o + 3] << 24);
        if (tOfs != 0)
            totalTracks = i + 1;
    }
    if (totalTracks == 0)
        return false;

    // Write protect flag.
    wd->writeProtect = (img[0x1A] != 0);

    // Update geometry from actual track count.
    int cylinders = (totalTracks + wd->heads - 1) / wd->heads;
    if (cylinders > 0)
        wd->cylinders = cylinders;
    wd->totalTracks = totalTracks;

    // Allocate and populate track offset array from the D88 header.
    // Keep the D88 data in-place — NO raw conversion.  Sector lookups
    // are done at read time by walking the D88 sector headers.
    wd->trackOffsets = calloc(totalTracks, sizeof(uint32_t));
    if (!wd->trackOffsets)
        return false;
    for (int i = 0; i < totalTracks; i++)
    {
        int o = 0x20 + i * 4;
        wd->trackOffsets[i] = img[o] | (img[o + 1] << 8) | (img[o + 2] << 16) | (img[o + 3] << 24);
    }

    // Build physical (C,H) → D88 track index mapping.
    //
    // Two strategies:
    // 1. INDEX-BASED: d88PhysMap[i] = i (identity). Used for standard/contiguous
    //    disks where D88 index order matches physical cylinder*heads+head.
    //    Handles disks with swapped H fields in sector headers (e.g. MS-DOS).
    //
    // 2. HEADER-BASED: d88PhysMap uses C/H from each track's first sector header.
    //    Used for sparse/non-standard disks (copy-protected, gaps in track table)
    //    where D88 indices don't correspond to physical positions (e.g. Balloon Fight).
    //
    // Detection: if the track offset table has gaps (zero entries between non-zero
    // entries), the disk is sparse → use header-based. Otherwise → index-based.
    int mapSize = wd->cylinders * wd->heads;
    wd->d88PhysMap = malloc(mapSize * sizeof(int));
    if (!wd->d88PhysMap)
    {
        free(wd->trackOffsets);
        wd->trackOffsets = NULL;
        return false;
    }
    for (int i = 0; i < mapSize; i++)
        wd->d88PhysMap[i] = -1;

    // Detect sparse track layout (gaps in the track offset table).
    bool isSparse = false;
    bool seenNonZero = false;
    for (int i = totalTracks - 1; i >= 0; i--)
    {
        if (wd->trackOffsets[i] != 0)
            seenNonZero = true;
        else if (seenNonZero)
        {
            isSparse = true;
            break;
        }
    }

    if (isSparse)
    {
        // Header-based mapping: read C/H from each track's first sector header.
        for (int i = 0; i < totalTracks; i++)
        {
            uint32_t tOfs = wd->trackOffsets[i];
            if (tOfs == 0 || tOfs + 16 > fileSize)
                continue;
            uint8_t hdrC = img[tOfs];
            uint8_t hdrH = img[tOfs + 1];
            int physIdx = hdrC * wd->heads + hdrH;
            if (physIdx >= 0 && physIdx < mapSize)
                wd->d88PhysMap[physIdx] = i;
        }
    }
    else
    {
        // Index-based mapping: D88 index order is the physical order.
        // Sector header C/H may be swapped (e.g. MS-DOS) — ignore them.
        for (int i = 0; i < totalTracks && i < mapSize; i++)
        {
            if (wd->trackOffsets[i] != 0)
                wd->d88PhysMap[i] = i;
        }
    }

    wd->isD88 = true;

    if (fdc1770DbgEnabled) debugf("D88: %d tracks (%d cyl x %d heads), native format (%s)\r\n",
           totalTracks, wd->cylinders, wd->heads,
           isSparse ? "header-mapped" : "index-mapped");

    return true;
}

/**
 * @brief Parse standard CPC .DSK header ("MV - CPC") and build track table.
 *
 * Standard DSK is identical to Extended DSK except all tracks have the same
 * fixed size (stored in the disk header at offset 0x32-0x33) instead of
 * per-track sizes.  The Track-Info block and sector info entries use the
 * same format, so the existing findSectorInTrack logic works unchanged.
 *
 * @param wd Controller state
 * @return true if valid standard DSK format
 */
bool wd1770_parseStandardDsk(t_WD1770 *wd)
{
    uint8_t *img = wd->diskImage;
    if (strncmp((char *)img, "MV - CPC", 8) != 0)
        return false;

    wd->cylinders = img[0x30];
    wd->heads = img[0x31];
    wd->totalTracks = wd->cylinders * wd->heads;
    uint32_t trackSize = img[0x32] | (img[0x33] << 8);

    if (trackSize == 0 || wd->totalTracks == 0)
        return false;

    wd->trackSizes = calloc(wd->totalTracks, sizeof(uint32_t));
    wd->trackOffsets = calloc(wd->totalTracks, sizeof(uint32_t));
    if (!wd->trackSizes || !wd->trackOffsets)
    {
        free(wd->trackSizes);
        free(wd->trackOffsets);
        wd->trackSizes = wd->trackOffsets = NULL;
        return false;
    }

    uint32_t offset = 0x100;
    for (int i = 0; i < wd->totalTracks; i++)
    {
        wd->trackSizes[i] = trackSize;
        wd->trackOffsets[i] = offset;
        offset += trackSize;
    }

    wd->diskSize = offset;
    wd->isExtendedDsk = true;  // Reuse Track-Info sector lookup path.
    if (fdc1770DbgEnabled) debugf("FDC:StdDSK cyl=%d heads=%d trkSz=%d size=%d\r\n",
           wd->cylinders, wd->heads, trackSize, offset);
    return true;
}

/**
 * @brief Find sector in extended track
 * @return true if found
 */
bool wd1770_findSectorInTrack(t_WD1770 *wd, int track, int head, int sectorId, uint32_t *dataOffset, uint32_t *dataLength, uint8_t *st1, uint8_t *st2)
{
    int idx = track * wd->heads + head;
    if (idx >= wd->totalTracks || wd->trackSizes[idx] == 0)
        return false;

    uint8_t *tib = wd->diskImage + wd->trackOffsets[idx];
    if (strncmp((char *) tib, "Track-Info\r\n", 12) != 0)
        return false;

    uint8_t num = tib[0x15];
    uint32_t data = wd->trackOffsets[idx] + 0x100;

    // Match on sector ID only.  The Track-Info block is already indexed by
    // (track * heads + head), so we are searching within the correct physical
    // track data.  The sector info fields info[0] (C) and info[1] (H) record
    // whatever the FDC wrote during formatting — on CP/M disks the H field is
    // deliberately swapped relative to the physical head select, causing a
    // strict three-field match to fail.  Matching on sector ID alone is safe
    // because sector IDs are unique within a single track.
    for (int s = 0; s < num; s++)
    {
        uint8_t *info = tib + 0x18 + s * 8;
        // In Extended DSK, bytes 6-7 give the actual data length stored in the
        // image.  In Standard DSK ("MV - CPC"), bytes 6-7 are unused (zero) —
        // derive the sector size from the N field (128 << N) instead.
        uint32_t secLen = (info[7] << 8) | info[6];
        if (secLen == 0)
            secLen = 128 << (info[3] & 0x07);
        if (info[2] == sectorId)
        {
            *dataOffset = data;
            *dataLength = secLen;
            *st1 = info[4];
            *st2 = info[5];
            return true;
        }
        data += secLen;
    }
    return false;
}

/**
 * @brief Find a sector in a D88 track by walking the sector headers.
 *
 * D88 stores per-sector headers (16 bytes each) interleaved with sector data.
 * Each header: C(1), H(1), R(1), N(1), nsec(2), density(1), deleted(1),
 *              status(1), reserved(5), dataSize(2).
 * Sector data follows immediately after each header.
 *
 * @return true if sector found, with dataOffset/dataLength/st1/st2 populated.
 */
bool wd1770_findSectorInD88(t_WD1770 *wd, int track, int head, int sectorId, uint32_t *dataOffset, uint32_t *dataLength, uint8_t *st1, uint8_t *st2)
{
    // Use physical mapping: FDC track register = cylinder, head = selected head.
    // d88PhysMap translates (cyl*heads+head) to the actual D88 track index.
    int physIdx = track * wd->heads + head;
    int mapSize = wd->cylinders * wd->heads;
    if (!wd->d88PhysMap || physIdx < 0 || physIdx >= mapSize)
        return false;
    int idx = wd->d88PhysMap[physIdx];
    if (idx < 0 || idx >= wd->totalTracks || wd->trackOffsets[idx] == 0)
        return false;

    uint32_t fileSize = wd->diskSize;  // For D88, diskSize = original file size.
    uint8_t *img = wd->diskImage;
    uint32_t trkOfs = wd->trackOffsets[idx];
    if (trkOfs >= fileSize)
        return false;

    // Read sector count from first sector header.
    uint16_t nsec = img[trkOfs + 4] | (img[trkOfs + 5] << 8);

    // Walk through all sectors in this track.
    uint32_t secOfs = trkOfs;
    for (int s = 0; s < nsec; s++)
    {
        if (secOfs + 16 > fileSize)
            break;

        uint8_t *hdr = img + secOfs;
        uint8_t R = hdr[2];
        uint8_t N = hdr[3];
        uint16_t dataSize = hdr[0x0E] | (hdr[0x0F] << 8);

        if (R == sectorId)
        {
            *dataOffset = secOfs + 16;
            *dataLength = dataSize;
            *st1 = hdr[8];   // FDC status from D88 header.
            *st2 = 0;
            (void)N;          // Size code available if needed.
            return true;
        }

        secOfs += 16 + dataSize;
    }
    return false;  // Sector not found → Record Not Found.
}

/**
 * @brief Get the number of sectors in a D88 track (for READ ADDRESS rotation).
 */
static int wd1770_getD88TrackSectors(t_WD1770 *wd, int track, int head)
{
    // Use physical mapping to find the D88 track index.
    int physIdx = track * wd->heads + head;
    int mapSize = wd->cylinders * wd->heads;
    if (!wd->d88PhysMap || physIdx < 0 || physIdx >= mapSize)
        return 0;
    int idx = wd->d88PhysMap[physIdx];
    if (idx < 0 || idx >= wd->totalTracks || wd->trackOffsets[idx] == 0)
        return 0;
    uint8_t *img = wd->diskImage;
    uint32_t trkOfs = wd->trackOffsets[idx];
    if (trkOfs >= wd->diskSize)
        return 0;
    return img[trkOfs + 4] | (img[trkOfs + 5] << 8);
}

/**
 * @brief Initialize FDC and queue disk load
 */
bool wd1770_init(t_WD1770 *wd, queue_t *req, queue_t *resp, const char *filename, uint8_t *img, uint32_t bufSize, int type)
{
    if (wd->cylinders == 0)
        wd1770_setDiskSize(wd, type);

    wd->requestQueue = req;
    wd->responseQueue = resp;
    wd->diskImage = img;
    wd->diskBufSize = bufSize;
    wd->currentTrack = 0;
    wd->currentHead = 0;
    wd->direction = 1;
    wd->trackReg = 0;
    wd->sectorReg = 1;         // WD1770 Master Reset loads Sector Register with 0x01 per datasheet.
    wd->nextRequestId = 1;
    wd->motorOn = false;
    wd->diskLoaded = false;
    wd->motorStartTime = get_absolute_time();
    wd->lastRotation = get_absolute_time();
    wd->lastByteTime = get_absolute_time();
    wd->machineType = type;
    wd->opState.loadPending = wd->opState.writePending = wd->opState.readPending = false;
    wd->filename = strdup(filename);
    fdcDbgInstance = wd;  // Save for WD1770_dumpLog.
    wd->diskSize = wd1770_getDiskSize(wd, type);

    if (bufSize < wd->diskSize || wd->diskSize == 0)
        return false;

    if (strlen(filename))
    {
        wd->opState.loadPending = true;
        t_CoreMsg msg = {.type = MSG_LOAD_FLOPPYDISK, .context = wd};
        snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, "%s", filename);
        msg.fileOp.buffer = img;
        msg.fileOp.size = bufSize;  // Use full buffer size to allow Extended CPC DSK files (larger than raw disk size due to Track-Info headers).
        msg.fileOp.diskNo = 0;
        queue_add_blocking(req, &msg);
    }
    else
    {
        wd->diskLoaded = true;
    }
    return true;
}

/**
 * @brief Free extended DSK resources
 */
void wd1770_cleanup(t_WD1770 *wd)
{
    if (wd->trackOffsets)
    {
        free(wd->trackOffsets);
        wd->trackOffsets = NULL;
    }
    if (wd->d88PhysMap)
    {
        free(wd->d88PhysMap);
        wd->d88PhysMap = NULL;
    }
    if (wd->trackSizes)
    {
        free(wd->trackSizes);
        wd->trackSizes = NULL;
    }
    wd->isExtendedDsk = false;
}

/**
 * @brief Load new disk image
 */
void wd1770_changeDisk(t_WD1770 *wd, const char *name, int diskNo)
{
    // Update the filename so WriteSector targets the correct DSK file.
    if (wd->filename)
        free((void *) wd->filename);
    wd->filename = strdup(name);

    // Mark the disk as unloaded and free stale format tracking arrays
    // so the parsers start fresh for the new image.
    wd->diskLoaded = false;
    wd->isExtendedDsk = false;
    wd->isD88 = false;
    if (wd->trackOffsets) { free(wd->trackOffsets); wd->trackOffsets = NULL; }
    if (wd->d88PhysMap)  { free(wd->d88PhysMap);  wd->d88PhysMap  = NULL; }
    if (wd->trackSizes)  { free(wd->trackSizes);  wd->trackSizes  = NULL; }
    wd->totalTracks = 0;
    wd->opState.loadPending = true;

    // Queue the load request to Core 0.
    t_CoreMsg msg = {.type = MSG_LOAD_FLOPPYDISK, .context = wd};
    strncpy(msg.fileOp.filename, name, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
    msg.fileOp.buffer = PSRAM_CACHED(wd->diskImage);  // DMA uses cached alias
    msg.fileOp.size = wd->diskBufSize;
    msg.fileOp.diskNo = diskNo;
    // Use non-blocking add — queue_add_blocking from Core 0 to Core 0's
    // own queue hangs if the queue is full (nobody else is draining it).
    if (!queue_try_add(wd->requestQueue, &msg))
    {
        // Queue full — disk change will be lost. Shouldn't happen normally.
    }
}

/**
 * @brief Select head
 */
void __not_in_flash_func(wd1770_setHead)(t_WD1770 *wd, uint8_t head)
{
    wd->currentHead = head & 1;
}

/**
 * @brief Set density mode
 */
void __not_in_flash_func(wd1770_setDensity)(t_WD1770 *wd, uint8_t single)
{
    wd->densityMfm = !single;
}

/**
 * @brief Set internal status flag
 */
void wd1770_setStatusFlag(t_WD1770 *wd, uint8_t flag)
{
    wd->statusFlags |= flag;
}

/**
 * @brief Clear all internal status flags
 */
void wd1770_clearStatusFlags(t_WD1770 *wd)
{
    wd->statusFlags = 0;
}

/**
 * @brief Build status register value
 */
uint8_t wd1770_getStatus(t_WD1770 *wd)
{
    wd1770_processResponses(wd);

    uint8_t st = wd->statusFlags & ~WD1770_STATUS_NOT_READY;  // Mask out stale NOT_READY — computed live below.

    if (wd->busy)
        st |= WD1770_STATUS_BUSY;
    // Write Protect is only reported for TYPE_I commands and TYPE_II/III
    // WRITE commands.  For TYPE_II READ commands, bit 6 means "Write Fault"
    // (or Record Type on some variants) and must be 0 — otherwise the
    // software may reject the read as an error.
    if (wd->writeProtect &&
        (wd->lastCommandType == TYPE_I ||
         wd->currentOperation == OP_WRITE_SECTOR ||
         wd->currentOperation == OP_WRITE_TRACK))
    {
        st |= WD1770_STATUS_WRITE_PROTECT;
    }
    if (wd->drq)
        st |= WD1770_STATUS_DRQ;

    // WD1770: bit 7 = MOTOR ON for ALL command types (TYPE_I, II, III).
    // Set when the drive motor is spinning (i.e. disk is loaded and ready).
    // This differs from the WD1773 which uses NOT_READY for TYPE_II/III.
    // The Einstein MOS checks (status & 0xBF) == 0x80 after READ SECTOR —
    // if MOTOR_ON is not set, the MOS treats the read as failed ("Bad Data!").
    bool ready = wd->diskLoaded && !wd->opState.loadPending && !wd->opState.readPending;
    if (ready)
        st |= 0x80;  // MOTOR ON

    if (wd->lastCommandType == TYPE_I)
    {
        // WD1770: HEAD_LOADED reflects actual head position, which is loaded
        // whenever the motor is spinning — regardless of the h command bit.
        // (The h bit only controls whether the head stays loaded AFTER the
        // command completes, not whether it is loaded during execution.)
        // The Einstein MOS checks (status & 0xB9) == 0xA0 after SEEK,
        // requiring HEAD_LOADED even when h=0.
        if (ready)
            st |= WD1770_STATUS_HEAD_LOADED;
        if (wd->currentTrack == 0)
            st |= WD1770_STATUS_TRACK0;
        uint64_t t = absolute_time_diff_us(wd->lastRotation, get_absolute_time());
        if (t >= ROTATION_US)
        {
            wd->lastRotation = get_absolute_time();
            t = 0;
        }
        if (t < PULSE_WIDTH_US && ready)
            st |= WD1770_STATUS_DRQ;
    }
    return st;
}

/**
 * @brief Read FDC register (Z80 view)
 */
uint8_t __not_in_flash_func(wd1770_read)(t_WD1770 *wd, uint8_t offset)
{
    wd1770_processResponses(wd);
    uint8_t val = 0;

    switch (offset)
    {
    case 0:
    {
        wd->intrq = false;
        val = wd1770_getStatus(wd);
        if (fdc1770DbgEnabled && fdcStatusReadCount < 30)
        {
            debugf("FDC:ST[%d] val=%02X busy=%d drq=%d op=%d\r\n",
                   fdcStatusReadCount, val, wd->busy, wd->drq, wd->currentOperation);
            fdcStatusReadCount++;
        }
        // After a TYPE_I command completes, busy is left true so that the
        // first status read reports BUSY=1 (software polls for command
        // acceptance).  Now that the status has been read once, clear busy
        // and assert INTRQ to signal completion — matching real FDC timing
        // where BUSY is visible for a few microseconds after the command.
        // Simulate DRQ delay: real FDC asserts DRQ after a seek/rotation
        // delay, not immediately.  Some FDC polling code has TWO phases:
        //   Phase 1: loop while DRQ bit=0 (waits for DRQ CLEAR)
        //   Phase 2: poll until DRQ active, then read data register
        // The first status read after a read command MUST return DRQ=0 so
        // Phase 1 can exit.  DRQ is then asserted for subsequent reads
        // so Phase 2 finds data ready.  We use addressSector as a one-shot
        // counter: readSector sets it to 1, first status read decrements to 0
        // (returning DRQ=0), second status read sees counter=0 and asserts DRQ.
        if (wd->busy && !wd->drq && wd->bufferSize > 0 && fdcDrqDelay == 0 &&
            (wd->currentOperation == OP_READ_SECTOR || wd->currentOperation == OP_READ_TRACK ||
             wd->currentOperation == OP_READ_ADDRESS))
        {
            wd->drq = true;
            wd->lastByteTime = get_absolute_time();
        }
        if (fdcDrqDelay > 0)
            fdcDrqDelay--;

        if (wd->busy && wd->lastCommandType == TYPE_I && wd->currentOperation == OP_NONE)
        {
            // Simulate seek time: keep BUSY for several status reads.
            // Real RESTORE takes 6-300ms (step rate × track count).
            // Software expects BUSY to persist — instant clear looks like a failure.
            if (fdcBusyDelay > 0)
            {
                fdcBusyDelay--;
            }
            else
            {
                wd->busy = false;
                wd->intrq = true;
            }
        }
        break;
    }
    case 1:
        val = wd->trackReg;
        break;
    case 2:
        if (wd->currentOperation == OP_READ_SECTOR && (wd->command & WD1770_CMD_MULTIPLE))
        {
            wd->sectorReg++;
            wd1770_setStatusFlag(wd, WD1770_STATUS_LOST_DATA);
            wd1770_readSector(wd);
        }
        val = wd->sectorReg;
        break;
    case 3:
        if (wd->drq)
        {
            wd->dataReg = wd->buffer[wd->bufferPos++];
            wd->lastByteTime = get_absolute_time();
            if (wd->bufferPos >= wd->bufferSize)
            {
                wd->drq = false;
                if (wd->currentOperation == OP_READ_TRACK || wd->currentOperation == OP_READ_ADDRESS)
                {
                    wd->busy = false;
                    wd->intrq = true;
                    wd->currentOperation = OP_NONE;
                }
                else if (wd->currentOperation == OP_READ_SECTOR)
                {
                    if (wd->command & WD1770_CMD_MULTIPLE)
                    {
                        wd->sectorReg++;
                        wd1770_readSector(wd);
                    }
                    else
                    {
                        wd->busy = false;
                        wd->intrq = true;
                        wd->currentOperation = OP_NONE;
                    }
                }
            }
            val = wd->dataReg;
        }
        else
        {
            if (wd->currentOperation != OP_NONE)
                wd1770_setStatusFlag(wd, WD1770_STATUS_LOST_DATA);
        }
        break;
    }
    fdcLog(offset, 1, val, offset == 0 ? val : 0);
    return val;
}

/**
 * @brief Write FDC register (Z80 view)
 */
void __not_in_flash_func(wd1770_write)(t_WD1770 *wd, uint8_t offset, uint8_t val)
{
    fdcLog(offset, 0, val, 0);
    wd1770_processResponses(wd);

    switch (offset)
    {
    case 0:
        wd->command = val;
        wd->intrq = false;
        wd->busy = true;
        wd->drq = false;
        wd1770_clearStatusFlags(wd);
        fdcStatusReadCount = 0;  // Reset status trace for new command
        // Command type classification — must match original WD1770 datasheet.
        if ((val & 0x80) == 0x00)
            wd->lastCommandType = TYPE_I;
        else if ((val & 0xE0) == 0x80 || (val & 0xE0) == 0xA0)
            wd->lastCommandType = TYPE_II;
        else if ((val & 0xF0) == 0xC0 || (val & 0xF0) == 0xE0 || (val & 0xF0) == 0xF0)
            wd->lastCommandType = TYPE_III;
        else
            wd->lastCommandType = TYPE_IV;
        wd1770_executeCommand(wd);
        break;
    case 1:
        wd->trackReg = val;
        break;
    case 2:
        wd->sectorReg = val;
        break;
    case 3:
        if (wd->currentOperation == OP_WRITE_TRACK || wd->currentOperation == OP_WRITE_SECTOR)
        {
            if (wd->drq)
            {
                wd->buffer[wd->bufferPos++] = val;
                if (wd->bufferPos >= wd->bufferSize)
                {
                    wd->drq = false;
                    if (wd->currentOperation == OP_WRITE_TRACK)
                        wd1770_writeTrack(wd);
                    else
                    {
                        wd1770_writeSector(wd);
                        if (wd->command & WD1770_CMD_MULTIPLE)
                        {
                            wd->sectorReg++;
                            wd->bufferPos = 0;
                            wd->drq = true;
                        }
                        else
                        {
                            wd->busy = false;
                            wd->intrq = true;
                            wd->currentOperation = OP_NONE;
                        }
                    }
                }
            }
            else
                wd1770_setStatusFlag(wd, WD1770_STATUS_LOST_DATA);
        }
        else
            wd->dataReg = val;
        break;
    }
}

/**
 * @brief Execute current command
 */
void wd1770_executeCommand(t_WD1770 *wd)
{
    uint8_t cmd = wd->command;
    {
        static const char *typeNames[] = {"?", "I", "II", "III", "IV"};
        int ti = wd->lastCommandType;
        if (fdc1770DbgEnabled) debugf("FDC:CMD %02X type=%s T%02d H%d S%02d st=%02X\r\n",
               cmd, (ti >= 0 && ti <= 4) ? typeNames[ti] : "?",
               wd->trackReg, wd->currentHead, wd->sectorReg,
               wd1770_getStatus(wd));
    }

    if (!wd->diskLoaded)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_NOT_READY);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    switch (wd->lastCommandType)
    {
    case TYPE_I:
    {
        bool update = (cmd & WD1770_CMD_UPDATE_TRACK);
        bool load = (cmd & WD1770_CMD_HEAD_LOAD);
        bool verify = (cmd & WD1770_CMD_VERIFY);
        // WD1770: V=1 (verify) auto-loads the head for ID field read,
        // even if h=0.  h controls whether the head STAYS loaded after.
        wd->headLoaded = load || verify;

        if ((cmd & 0xF0) == WD1770_CMD_RESTORE)
        {
            wd->currentTrack = 0;
            wd->trackReg = 0;  // RESTORE always sets Track Register to 0 per WD1770 datasheet.
        }
        else if ((cmd & 0xF0) == WD1770_CMD_SEEK)
        {
            wd->currentTrack = wd->dataReg;
            wd->trackReg = wd->dataReg;  // SEEK always updates Track Register per WD1770 datasheet.
        }
        else if ((cmd & 0xE0) == WD1770_CMD_STEP)
            wd->currentTrack += wd->direction;
        else if ((cmd & 0xE0) == WD1770_CMD_STEP_IN)
        {
            wd->direction = 1;
            wd->currentTrack++;
        }
        else if ((cmd & 0xE0) == WD1770_CMD_STEP_OUT)
        {
            wd->direction = -1;
            wd->currentTrack--;
        }

        if (wd->currentTrack < 0)
            wd->currentTrack = 0;
        if (wd->currentTrack >= wd->cylinders)
            wd->currentTrack = wd->cylinders - 1;
        // U flag (WD1770_CMD_UPDATE_TRACK) only applies to STEP/STEP-IN/STEP-OUT commands.
        if (update && (cmd & 0xE0) >= WD1770_CMD_STEP)
            wd->trackReg = wd->currentTrack;
        if (verify && wd->trackReg != wd->currentTrack)
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);

        // Simulate seek time: keep BUSY for several status reads.
        // On real hardware, BUSY persists for the duration of head movement
        // (6-300ms).  Software that polls immediately after RESTORE/SEEK
        // expects several reads with BUSY=1 before BUSY clears.
        // 8 reads gives the appearance of a non-trivial seek time.
        fdcBusyDelay = 8;
        wd->currentOperation = OP_NONE;
        break;
    }
    case TYPE_II:
        wd->bufferPos = 0;
        if ((cmd & 0x20) == 0)
        {
            wd->currentOperation = OP_READ_SECTOR;
            wd1770_readSector(wd);
        }
        else
        {
            wd->currentOperation = OP_WRITE_SECTOR;
            int s, sz;
            wd1770_getTrackParams(wd, wd->trackReg, wd->currentHead, &s, &sz);
            wd->bufferSize = sz;
            wd->drq = true;
        }
        break;
    case TYPE_III:
        wd->bufferPos = 0;
        if ((cmd & 0xF0) == WD1770_CMD_READ_ADDRESS)
        {
            wd->currentOperation = OP_READ_ADDRESS;
            wd1770_readAddress(wd);
        }
        else if ((cmd & 0xF0) == WD1770_CMD_READ_TRACK)
        {
            wd->currentOperation = OP_READ_TRACK;
            wd1770_readTrack(wd);
        }
        else if ((cmd & 0xF0) == WD1770_CMD_WRITE_TRACK)
        {
            wd->currentOperation = OP_WRITE_TRACK;
            int s, sz;
            wd1770_getTrackParams(wd, wd->trackReg, wd->currentHead, &s, &sz);
            wd->bufferSize = s * sz;
            wd->drq = true;
        }
        break;
    case TYPE_IV:
        wd->busy = false;
        wd->drq = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        break;
    }
}

/**
 * @brief Read one sector
 */
void wd1770_readSector(t_WD1770 *wd)
{
    if (fdc1770DbgEnabled) debugf("FDC:RD T%02d H%d S%02d (trk=%d)\r\n", wd->trackReg, wd->currentHead, wd->sectorReg, wd->currentTrack);

    // D88 native format: look up sector directly from D88 headers.
    if (wd->isD88)
    {
        uint32_t dataOffset, dataLength;
        uint8_t st1, st2;
        if (!wd1770_findSectorInD88(wd, wd->trackReg, wd->currentHead, wd->sectorReg, &dataOffset, &dataLength, &st1, &st2))
        {
            if (fdc1770DbgEnabled) debugf("FDC:RD RNF d88 T%d H%d S%d\r\n", wd->trackReg, wd->currentHead, wd->sectorReg);
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        int copySize = (dataLength > MAX_SECTOR_SIZE) ? MAX_SECTOR_SIZE : dataLength;
        memcpy(wd->buffer, wd->diskImage + dataOffset, copySize);
        if (fdc1770DbgEnabled) debugf("FDC:RD OK d88 off=%06X len=%d\r\n", dataOffset, copySize);
        wd->bufferPos = 0;
        wd->bufferSize = copySize;
        wd->drq = false;  // DRQ deferred: first status read returns DRQ=0, second asserts DRQ
        fdcDrqDelay = 1;
        return;
    }

    // Raw flat format.
    if (!wd->isExtendedDsk)
    {
        int sectors = wd->sectorsPerTrack;
        int sectorSize = wd->sectorSize;
        if (wd->sectorReg < wd->sectorStart || wd->sectorReg >= wd->sectorStart + sectors || wd->trackReg >= wd->cylinders)
        {
            if (fdc1770DbgEnabled) debugf("FDC:RD RNF raw S%d (range %d-%d) T%d>=%d\r\n", wd->sectorReg, wd->sectorStart, wd->sectorStart + sectors - 1, wd->trackReg, wd->cylinders);
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        uint32_t offset = (wd->trackReg * wd->heads + wd->currentHead) * (sectors * sectorSize) + (wd->sectorReg - wd->sectorStart) * sectorSize;
        if (offset + sectorSize > wd->diskSize)
        {
            if (fdc1770DbgEnabled) debugf("FDC:RD RNF raw off=%06X > diskSz=%d\r\n", offset, wd->diskSize);
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        memcpy(wd->buffer, wd->diskImage + offset, sectorSize);
        if (fdc1770DbgEnabled) debugf("FDC:RD OK raw off=%06X len=%d\r\n", offset, sectorSize);
        wd->bufferPos = 0;
        wd->bufferSize = sectorSize;
        wd->drq = false;  // DRQ deferred: first status read returns DRQ=0, second asserts DRQ
        fdcDrqDelay = 1;
        return;
    }

    uint32_t dataOffset, dataLength;
    uint8_t st1, st2;
    if (!wd1770_findSectorInTrack(wd, wd->trackReg, wd->currentHead, wd->sectorReg, &dataOffset, &dataLength, &st1, &st2))
    {
        if (fdc1770DbgEnabled) debugf("FDC:RD RNF ext T%d H%d S%d\r\n", wd->trackReg, wd->currentHead, wd->sectorReg);
        wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    if (st1 & 0x08 || st2 & 0x08)
        wd1770_setStatusFlag(wd, WD1770_STATUS_CRC_ERROR);
    if (st1 & 0x10 || st2 & 0x10)
        wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);

    memcpy(wd->buffer, wd->diskImage + dataOffset, dataLength);
    if (fdc1770DbgEnabled) debugf("FDC:RD OK off=%06X len=%d b0=%02X\r\n", dataOffset, dataLength, wd->buffer[0]);
    wd->bufferPos = 0;
    wd->bufferSize = dataLength;
    wd->drq = false;  // DRQ deferred: first status read returns DRQ=0, second asserts DRQ
    fdcDrqDelay = 1;
    wd->lastByteTime = get_absolute_time();
}

/**
 * @brief Write one sector
 */
void wd1770_writeSector(t_WD1770 *wd)
{
    if (wd->writeProtect)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_WRITE_PROTECT);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    // D88 native format: find sector and write data in-place.
    if (wd->isD88)
    {
        uint32_t dataOffset, dataLength;
        uint8_t st1, st2;
        if (!wd1770_findSectorInD88(wd, wd->trackReg, wd->currentHead, wd->sectorReg, &dataOffset, &dataLength, &st1, &st2))
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        int writeSize = (wd->bufferSize < (int)dataLength) ? wd->bufferSize : (int)dataLength;
        memcpy(wd->diskImage + dataOffset, wd->buffer, writeSize);

        wd->opState.pendingWriteId = wd1770_getNextRequestId(wd);
        wd->opState.writePending = true;

        t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = wd, .requestId = wd->opState.pendingWriteId};
        strncpy(msg.sectorOp.filename, wd->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
        msg.sectorOp.offset = dataOffset;
        msg.sectorOp.size = writeSize;
        msg.sectorOp.buffer = wd->diskImage + dataOffset;
        queue_add_blocking(wd->requestQueue, &msg);
        return;
    }

    if (!wd->isExtendedDsk)
    {
        int sectors = wd->sectorsPerTrack;
        int sectorSize = wd->sectorSize;
        if (wd->writeProtect)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_WRITE_PROTECT);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }
        if (wd->sectorReg < wd->sectorStart || wd->sectorReg >= wd->sectorStart + sectors || wd->trackReg >= wd->cylinders)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        uint32_t offset = (wd->trackReg * wd->heads + wd->currentHead) * (sectors * sectorSize) + (wd->sectorReg - wd->sectorStart) * sectorSize;
        if (offset + sectorSize > wd->diskSize)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        memcpy(wd->diskImage + offset, wd->buffer, sectorSize);

        wd->opState.pendingWriteId = wd1770_getNextRequestId(wd);
        wd->opState.writePending = true;

        t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = wd, .requestId = wd->opState.pendingWriteId};
        strncpy(msg.sectorOp.filename, wd->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
        msg.sectorOp.offset = offset;
        msg.sectorOp.size = sectorSize;
        msg.sectorOp.buffer = wd->diskImage + offset;
        queue_add_blocking(wd->requestQueue, &msg);
        return;
    }

    uint32_t dataOffset, dataLength;
    uint8_t st1, st2;
    if (!wd1770_findSectorInTrack(wd, wd->trackReg, wd->currentHead, wd->sectorReg, &dataOffset, &dataLength, &st1, &st2))
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    if (wd->writeProtect)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_WRITE_PROTECT);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    if (wd->bufferSize != dataLength)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_LOST_DATA);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    memcpy(wd->diskImage + dataOffset, wd->buffer, dataLength);

    wd->opState.pendingWriteId = wd1770_getNextRequestId(wd);
    wd->opState.writePending = true;

    t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = wd, .requestId = wd->opState.pendingWriteId};
    strncpy(msg.sectorOp.filename, wd->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
    msg.sectorOp.offset = dataOffset;
    msg.sectorOp.size = dataLength;
    msg.sectorOp.buffer = wd->diskImage + dataOffset;
    queue_add_blocking(wd->requestQueue, &msg);
}

/**
 * @brief Read entire track
 */
void wd1770_readTrack(t_WD1770 *wd)
{
    // D88 native format: gather all sector data from the D88 track.
    if (wd->isD88)
    {
        int idx = wd->trackReg * wd->heads + wd->currentHead;
        if (idx >= wd->totalTracks || wd->trackOffsets[idx] == 0)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        uint8_t *img = wd->diskImage;
        uint32_t trkOfs = wd->trackOffsets[idx];
        int nsec = wd1770_getD88TrackSectors(wd, wd->trackReg, wd->currentHead);
        uint32_t secOfs = trkOfs;
        int total = 0;

        for (int s = 0; s < nsec; s++)
        {
            if (secOfs + 16 > wd->diskSize) break;
            uint16_t dSz = img[secOfs + 0x0E] | (img[secOfs + 0x0F] << 8);
            int copySize = dSz;
            if (total + copySize > MAX_TRACK_SIZE) copySize = MAX_TRACK_SIZE - total;
            if (copySize > 0)
                memcpy(wd->buffer + total, img + secOfs + 16, copySize);
            total += copySize;
            secOfs += 16 + dSz;
        }

        wd->bufferPos = 0;
        wd->bufferSize = total;
        wd->drq = false;  // DRQ deferred
        fdcDrqDelay = 1;
        return;
    }

    if (!wd->isExtendedDsk)
    {
        if (wd->trackReg >= wd->cylinders)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        int sectors, sectorSize;
        wd1770_getTrackParams(wd, wd->trackReg, wd->currentHead, &sectors, &sectorSize);
        uint32_t offset = (wd->trackReg * wd->heads + wd->currentHead) * (sectors * sectorSize);
        uint32_t size = sectors * sectorSize;

        if (offset + size > wd->diskSize)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        memcpy(wd->buffer, wd->diskImage + offset, size);
        wd->bufferPos = 0;
        wd->bufferSize = size;
        wd->drq = false;  // DRQ deferred
        fdcDrqDelay = 1;
        return;
    }

    int idx = wd->trackReg * wd->heads + wd->currentHead;
    if (idx >= wd->totalTracks || wd->trackSizes[idx] == 0)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    uint32_t tibOffset = wd->trackOffsets[idx];
    uint8_t *tib = wd->diskImage + tibOffset;
    if (strncmp((char *) tib, "Track-Info\r\n", 12) != 0)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    uint32_t dataStart = tibOffset + 0x100;
    uint32_t dataSize = wd->trackSizes[idx] - 0x100;

    memcpy(wd->buffer, wd->diskImage + dataStart, dataSize);
    wd->bufferPos = 0;
    wd->bufferSize = dataSize;
    wd->drq = false;  // DRQ deferred
    fdcDrqDelay = 1;
}

/**
 * @brief Write entire track (format)
 */
void wd1770_writeTrack(t_WD1770 *wd)
{
    if (wd->writeProtect || wd->bufferPos != wd->bufferSize)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_WRITE_PROTECT | WD1770_STATUS_LOST_DATA);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    if (!wd->isExtendedDsk)
    {
        if (wd->trackReg >= wd->cylinders)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        int sectors, sectorSize;
        wd1770_getTrackParams(wd, wd->trackReg, wd->currentHead, &sectors, &sectorSize);
        uint32_t offset = (wd->trackReg * wd->heads + wd->currentHead) * (sectors * sectorSize);
        uint32_t size = sectors * sectorSize;

        if (offset + size > wd->diskSize)
        {
            wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
            wd->busy = false;
            wd->intrq = true;
            wd->currentOperation = OP_NONE;
            return;
        }

        memcpy(wd->diskImage + offset, wd->buffer, size);

        wd->opState.pendingWriteId = wd1770_getNextRequestId(wd);
        wd->opState.writePending = true;

        t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = wd, .requestId = wd->opState.pendingWriteId};
        strncpy(msg.sectorOp.filename, wd->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
        msg.sectorOp.offset = offset;
        msg.sectorOp.size = size;
        msg.sectorOp.buffer = wd->diskImage + offset;
        queue_add_blocking(wd->requestQueue, &msg);

        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    int idx = wd->trackReg * wd->heads + wd->currentHead;
    if (idx >= wd->totalTracks || wd->trackSizes[idx] == 0)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_SEEK_ERROR);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    uint32_t dataStart = wd->trackOffsets[idx] + 0x100;
    uint32_t dataSize = wd->trackSizes[idx] - 0x100;

    if (wd->bufferSize != dataSize)
    {
        wd1770_setStatusFlag(wd, WD1770_STATUS_LOST_DATA);
        wd->busy = false;
        wd->intrq = true;
        wd->currentOperation = OP_NONE;
        return;
    }

    memcpy(wd->diskImage + dataStart, wd->buffer, dataSize);

    wd->opState.pendingWriteId = wd1770_getNextRequestId(wd);
    wd->opState.writePending = true;

    t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = wd, .requestId = wd->opState.pendingWriteId};
    strncpy(msg.sectorOp.filename, wd->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
    msg.sectorOp.offset = dataStart;
    msg.sectorOp.size = dataSize;
    msg.sectorOp.buffer = wd->diskImage + dataStart;
    queue_add_blocking(wd->requestQueue, &msg);

    wd->busy = false;
    wd->intrq = true;
    wd->currentOperation = OP_NONE;
}

/**
 * @brief Read Address (6-byte ID record)
 *
 * On real hardware, READ ADDRESS reads whichever sector ID field is currently
 * passing under the head.  We simulate disk rotation by cycling through the
 * sectors sequentially.  For Extended DSK images the actual C/H/R/N values
 * are read from the Track-Info sector descriptors so that non-standard sector
 * IDs (e.g. CP/M disks using IDs 11-20) and per-sector size codes are
 * reported correctly.
 */
void wd1770_readAddress(t_WD1770 *wd)
{
    int sectors, sectorSize;
    wd1770_getTrackParams(wd, wd->trackReg, wd->currentHead, &sectors, &sectorSize);

    // Advance simulated rotation index.
    wd->addressSector++;
    if (wd->addressSector < 1 || wd->addressSector > sectors)
        wd->addressSector = 1;

    if (wd->isExtendedDsk)
    {
        // Read actual C/H/R/N from the Track-Info sector descriptor.
        int idx = wd->trackReg * wd->heads + wd->currentHead;
        if (idx < wd->totalTracks && wd->trackSizes[idx] != 0)
        {
            uint8_t *tib = wd->diskImage + wd->trackOffsets[idx];
            int s = wd->addressSector - 1;  // 0-based index into sector info
            if (s < tib[0x15])
            {
                uint8_t *info = tib + 0x18 + s * 8;
                wd->buffer[0] = info[0];    // C — cylinder from sector ID
                wd->buffer[1] = info[1];    // H — head from sector ID
                wd->buffer[2] = info[2];    // R — sector ID
                wd->buffer[3] = info[3];    // N — size code
                wd->buffer[4] = 0;          // CRC1
                wd->buffer[5] = 0;          // CRC2

                // Per WD1770 datasheet: C value is written into the Sector Register.
                wd->sectorReg = info[0];

                wd->bufferPos = 0;
                wd->bufferSize = 6;
                wd->drq = true;
                return;
            }
        }
    }

    // D88 native format: read actual C/H/R/N from D88 sector headers.
    if (wd->isD88)
    {
        int idx = wd->trackReg * wd->heads + wd->currentHead;
        if (idx < wd->totalTracks && wd->trackOffsets[idx] != 0)
        {
            uint8_t *img = wd->diskImage;
            uint32_t trkOfs = wd->trackOffsets[idx];
            int nsec = wd1770_getD88TrackSectors(wd, wd->trackReg, wd->currentHead);

            // Re-clamp addressSector for this track's actual sector count.
            if (wd->addressSector < 1 || wd->addressSector > nsec)
                wd->addressSector = 1;

            // Walk to the Nth sector header.
            uint32_t secOfs = trkOfs;
            for (int s = 0; s < wd->addressSector - 1 && s < nsec; s++)
            {
                uint16_t dSz = img[secOfs + 0x0E] | (img[secOfs + 0x0F] << 8);
                secOfs += 16 + dSz;
            }
            if (secOfs + 16 <= wd->diskSize)
            {
                uint8_t *hdr = img + secOfs;
                wd->buffer[0] = hdr[0];     // C
                wd->buffer[1] = hdr[1];     // H
                wd->buffer[2] = hdr[2];     // R
                wd->buffer[3] = hdr[3];     // N
                wd->buffer[4] = 0;          // CRC1
                wd->buffer[5] = 0;          // CRC2
                wd->sectorReg = hdr[0];     // Per WD1770 datasheet.
                wd->bufferPos = 0;
                wd->bufferSize = 6;
                wd->drq = true;
                return;
            }
        }
    }

    // Raw format or fallback: synthesise ID using sectorStart.
    wd->buffer[0] = wd->trackReg;           // C — cylinder
    wd->buffer[1] = wd->currentHead;        // H — head
    wd->buffer[2] = wd->sectorStart + (wd->addressSector - 1);  // R — sector ID (sectorStart-based)
    wd->buffer[3] = sectorSize == 128 ? 0 : (sectorSize == 256 ? 1 : (sectorSize == 512 ? 2 : 3));
    wd->buffer[4] = 0;  // CRC1
    wd->buffer[5] = 0;  // CRC2

    // Per WD1770 datasheet: "The Track Address of the ID field is written
    // into the Sector Register" — i.e., the C value, NOT the R value.
    wd->sectorReg = wd->trackReg;

    wd->bufferPos = 0;
    wd->bufferSize = 6;
    wd->drq = false;  // DRQ deferred
    fdcDrqDelay = 1;
}
