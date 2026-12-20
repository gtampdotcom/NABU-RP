/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            T3444M.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Toshiba T3444M / T3444A Floppy Disk Controller Emulation
//
//                  Register-level emulation of the Toshiba T3444M FDC used in the Sharp MZ-80FD /
//                  MZ-80FIO floppy disk interface for the MZ-80K/C/1200. Supports up to 4 drives.
//
//                  Each drive's disk-image backend (Extended CPC .DSK load, sector lookup and async
//                  SD I/O via the Pico inter-core queues) is a t_WD1773 instance. Only the T3444M
//                  register/command protocol and the host RQM handshake are implemented here.
//
// Credits:         T3444A/T3444M command set and status semantics cross-referenced against Takeda
//                  Toshiya's Common Source Code Project (t3444a.cpp / mz80fio.cpp, GPL) and the
//                  Sharp MZ-80FIO Boot ROM (FDIF.ROM) disassembly.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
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
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/T3444M.h"

// Reused from WD1773.c — these operate purely on the disk-image fields of t_WD1773.
extern bool wd1773_findSectorInD88(t_WD1773 *wd, int track, int head, int sectorId, uint32_t *dataOffset, uint32_t *dataLength, uint8_t *st1, uint8_t *st2);

// Debug trace toggle (shared concept with WD1773 fdctrace).
extern bool fdcDbgEnabled;

// The currently selected drive's disk backend.
static inline t_WD1773 *t3444m_cur(t_T3444M *t)
{
    return &t->drive[t->drvreg & (T3444M_MAX_DRIVES - 1)];
}

// ----------------------------------------------------------------------------------------------------
// Disk-image parsing.
//
// The MZ-80K Extended CPC .DSK images carry an UNRELIABLE track-size table in the file header
// (CPDRead writes 0x11 = 4352 bytes per track, but the real Track-Info blocks are 2304 bytes:
// a 256-byte header plus 16 x 128-byte sectors). We therefore ignore the header table and walk
// the actual "Track-Info\r\n" signatures to build the offset/size arrays. wd1773_findSectorInTrack()
// then works unchanged because it only indexes trackOffsets[track*heads+head] and walks the
// per-sector info list inside each block.
// ----------------------------------------------------------------------------------------------------
static bool t3444m_parseDsk(t_WD1773 *wd)
{
    uint8_t *img = wd->diskImage;

    if (img == NULL)
        return false;

    // Accept both Extended and standard CPC .DSK — both contain contiguous Track-Info blocks.
    bool isCpc = (strncmp((char *) img, "EXTENDED CPC DSK File", 21) == 0) ||
                 (strncmp((char *) img, "MV - CPCEMU", 11) == 0);
    if (!isCpc)
        return false;

    int heads = img[0x31] ? img[0x31] : 2;

    // First pass: count contiguous Track-Info blocks and validate they fit the image.
    uint32_t off   = 0x100;
    int      count = 0;
    while (off + 0x100 <= wd->diskSize)
    {
        if (strncmp((char *) (img + off), "Track-Info\r\n", 12) != 0)
            break;

        int      nsec = img[off + 0x15];
        uint32_t tot  = 0;
        for (int s = 0; s < nsec; s++)
        {
            uint8_t *info = img + off + 0x18 + s * 8;
            tot += (info[7] << 8) | info[6];
        }
        off += 0x100 + tot;
        count++;
    }
    if (count == 0)
        return false;

    wd->trackOffsets = calloc(count, sizeof(uint32_t));
    wd->trackSizes   = calloc(count, sizeof(uint32_t));
    if (!wd->trackOffsets || !wd->trackSizes)
    {
        free(wd->trackOffsets);
        free(wd->trackSizes);
        wd->trackOffsets = wd->trackSizes = NULL;
        return false;
    }

    // Second pass: record the offset and block size of each Track-Info block.
    off = 0x100;
    for (int i = 0; i < count; i++)
    {
        int      nsec = img[off + 0x15];
        uint32_t tot  = 0;
        for (int s = 0; s < nsec; s++)
        {
            uint8_t *info = img + off + 0x18 + s * 8;
            tot += (info[7] << 8) | info[6];
        }
        wd->trackOffsets[i] = off;
        wd->trackSizes[i]   = 0x100 + tot;
        off += 0x100 + tot;
    }

    wd->heads         = heads;
    wd->totalTracks   = count;
    wd->cylinders     = (count + heads - 1) / heads;
    wd->isExtendedDsk = true;
    wd->isD88         = false;

    debugf("T3444M:DSK cyl=%d heads=%d tracks=%d size=%d\r\n", wd->cylinders, wd->heads, wd->totalTracks, wd->diskSize);
    return true;
}

// ----------------------------------------------------------------------------------------------------
// Inter-core response processing — handle load/write completion for any of the drives.
// ----------------------------------------------------------------------------------------------------
void t3444m_processResponses(t_T3444M *t)
{
    queue_t  *rq = t->drive[0].responseQueue;
    t_CoreMsg msg;

    if (rq == NULL)
        return;

    while (queue_try_remove(rq, &msg))
    {
        // Find which drive this message is addressed to.
        t_WD1773 *wd = NULL;
        for (int d = 0; d < T3444M_MAX_DRIVES; d++)
        {
            if (msg.context == (void *) &t->drive[d])
            {
                wd = &t->drive[d];
                break;
            }
        }
        if (wd == NULL)
        {
            // Not ours — put it back for the owning driver and stop.
            queue_add_blocking(rq, &msg);
            break;
        }

        switch (msg.type)
        {
        case MSG_LOAD_COMPLETE:
            wd->opState.loadPending = false;
            wd->diskLoaded = msg.response.success;
            if (!msg.response.success)
            {
                debugf("T3444M:LOAD FAILED\r\n");
            }
            else
            {
                // The disk image was DMA'd into PSRAM by Core 0 without updating Core 1's XIP
                // cache. xip_cache_invalidate_range does not work for PSRAM on the RP2350, so
                // clean (write back our struct writes) then invalidate (discard stale image data).
                wd->diskSize  = msg.response.size;
                wd->diskImage = PSRAM_UNCACHED(wd->diskImage);
                xip_cache_clean_all();
                xip_cache_invalidate_all();

                // Free any stale format-tracking arrays from a previous image.
                if (wd->trackOffsets) { free(wd->trackOffsets); wd->trackOffsets = NULL; }
                if (wd->trackSizes)   { free(wd->trackSizes);   wd->trackSizes   = NULL; }
                wd->isExtendedDsk = false;
                wd->isD88         = false;

                if (!t3444m_parseDsk(wd))
                {
                    // Not a CPC .DSK — fall back to D88 then raw geometry.
                    if (!wd1773_parseD88(wd))
                    {
                        wd->isExtendedDsk = false;
                        wd->isD88         = false;
                    }
                }
                debugf("T3444M:LOAD OK size=%d extDsk=%d d88=%d img=%p\r\n", wd->diskSize, wd->isExtendedDsk, wd->isD88, wd->diskImage);
            }
            break;

        case MSG_WRITE_COMPLETE:
            if (msg.requestId == wd->opState.pendingWriteId)
            {
                wd->opState.writePending = false;
                if (!msg.response.success)
                    debugf("T3444M: WriteSector IPC failed (SD persist error, in-memory OK)\r\n");
            }
            break;

        default:
            break;
        }
    }
}

// ----------------------------------------------------------------------------------------------------
// Sector geometry helper — number of sectors and sector size for the current track/head.
// ----------------------------------------------------------------------------------------------------
static void t3444m_trackParams(t_T3444M *t, int *sectors, int *sectorSize)
{
    wd1773_getTrackParams(t3444m_cur(t), t->trkreg, t->sidereg, sectors, sectorSize);
}

// ----------------------------------------------------------------------------------------------------
// Locate the byte offset and length of (trkreg, sidereg, secreg) in the current drive's image.
// ----------------------------------------------------------------------------------------------------
static bool t3444m_locateSector(t_T3444M *t, uint32_t *off, uint32_t *len)
{
    t_WD1773 *wd = t3444m_cur(t);
    uint8_t   st1, st2;

    if (wd->isExtendedDsk)
        return wd1773_findSectorInTrack(wd, t->trkreg, t->sidereg, t->secreg, off, len, &st1, &st2);

    if (wd->isD88)
        return wd1773_findSectorInD88(wd, t->trkreg, t->sidereg, t->secreg, off, len, &st1, &st2);

    // Raw flat image.
    int spt = wd->sectorsPerTrack;
    int ss  = wd->sectorSize;
    if (t->secreg < 1 || t->secreg > spt || t->trkreg >= wd->cylinders)
        return false;
    uint32_t o = (uint32_t) (t->trkreg * wd->heads + t->sidereg) * (spt * ss) + (uint32_t) (t->secreg - 1) * ss;
    if (o + ss > wd->diskSize)
        return false;
    *off = o;
    *len = ss;
    return true;
}

// Load the current sector into the transfer buffer. Returns a T3444M result code.
static uint8_t t3444m_loadSector(t_T3444M *t)
{
    t_WD1773 *wd = t3444m_cur(t);
    uint32_t  off, len;

    wd->currentHead = t->sidereg;
    if (!t3444m_locateSector(t, &off, &len))
        return T3444M_STA_ID_MISSING;

    int copy = (len > MAX_SECTOR_SIZE) ? MAX_SECTOR_SIZE : (int) len;
    memcpy(wd->buffer, wd->diskImage + off, copy);
    t->sectorSize = copy;
    t->index      = 0;
    if (fdcDbgEnabled)
        debugf("T3444M:RD drv%d T%d S%d H%d off=%06X len=%d\r\n", t->drvreg, t->trkreg, t->secreg, t->sidereg, off, copy);
    return T3444M_STA_SUCCESS;
}

// Persist the transfer buffer to the current sector and queue the SD write. Returns a result code.
static uint8_t t3444m_storeSector(t_T3444M *t)
{
    t_WD1773 *wd = t3444m_cur(t);
    uint32_t  off, len;

    if (wd->writeProtect)
        return T3444M_STA_CMD_ERROR;

    wd->currentHead = t->sidereg;
    if (!t3444m_locateSector(t, &off, &len))
        return T3444M_STA_ID_MISSING;

    int writeSize = (t->sectorSize < (int) len) ? t->sectorSize : (int) len;
    memcpy(wd->diskImage + off, wd->buffer, writeSize);

    wd->opState.pendingWriteId = wd1773_getNextRequestId(wd);
    wd->opState.writePending   = true;

    t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = wd, .requestId = wd->opState.pendingWriteId};
    strncpy(msg.sectorOp.filename, wd->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
    msg.sectorOp.offset = off;
    msg.sectorOp.size   = writeSize;
    msg.sectorOp.buffer = wd->diskImage + off;
    queue_add_blocking(wd->requestQueue, &msg);

    if (fdcDbgEnabled)
        debugf("T3444M:WR drv%d T%d S%d H%d off=%06X len=%d\r\n", t->drvreg, t->trkreg, t->secreg, t->sidereg, off, writeSize);
    return T3444M_STA_SUCCESS;
}

// Format the current track from the staged sector-ID list. On a pre-formatted .DSK image we cannot
// re-create the Track-Info structure, so we blank the data of every sector named in the ID list and
// persist it. This satisfies disk-init/format utilities for images that already contain the tracks.
static void t3444m_formatTrack(t_T3444M *t)
{
    t_WD1773 *wd = t3444m_cur(t);

    if (wd->writeProtect)
    {
        t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        return;
    }

    for (int i = 0; i < T3444M_SECTORS_IN_TRACK; i++)
    {
        uint8_t R = t->sectorId[i * 4 + 2];   // sector ID (R) field
        if (R == 0)
            continue;
        uint8_t  savedSec = t->secreg;
        t->secreg = R;
        uint32_t off, len;
        if (t3444m_locateSector(t, &off, &len))
        {
            memset(wd->diskImage + off, 0xE5, len);
            wd->opState.pendingWriteId = wd1773_getNextRequestId(wd);
            wd->opState.writePending   = true;
            t_CoreMsg msg = {.type = MSG_WRITE_SECTOR, .context = wd, .requestId = wd->opState.pendingWriteId};
            strncpy(msg.sectorOp.filename, wd->filename, MAX_IC_FILENAME_LEN - 1);
        msg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
            msg.sectorOp.offset = off;
            msg.sectorOp.size   = len;
            msg.sectorOp.buffer = wd->diskImage + off;
            queue_add_blocking(wd->requestQueue, &msg);
        }
        t->secreg = savedSec;
    }
    debugf("T3444M:FORMAT drv%d T%d H%d\r\n", t->drvreg, t->trkreg, t->sidereg);
}

// ----------------------------------------------------------------------------------------------------
// Public API.
// ----------------------------------------------------------------------------------------------------
bool t3444m_init(t_T3444M *t, queue_t *requestQueue, queue_t *responseQueue, char *const diskNames[], int numDrives, uint8_t *diskBuf, uint32_t bufPerDrive, int machineType)
{
    if (numDrives > T3444M_MAX_DRIVES)
        numDrives = T3444M_MAX_DRIVES;

    bool any = false;
    for (int d = 0; d < T3444M_MAX_DRIVES; d++)
    {
        memset(&t->drive[d], 0, sizeof(t_WD1773));

        // Drives beyond numDrives, or with no buffer, are left empty (not ready).
        if (d >= numDrives || diskBuf == NULL)
            continue;

        // Tag the drive with its number so the load request (and the ESP32's per-drive image
        // tracking / Actions menu) records the image against the correct drive.
        t->drive[d].diskNo = d;

        const char *name = (diskNames && diskNames[d]) ? diskNames[d] : "";
        if (wd1773_init(&t->drive[d], requestQueue, responseQueue, name, diskBuf + (uint32_t) d * bufPerDrive, bufPerDrive, machineType))
        {
            any = true;
            // An empty drive (no image filename) must report "not ready" — wd1773_init marks a
            // file-less drive as loaded, but here it means no disk is inserted in that drive.
            if (name[0] == '\0')
                t->drive[d].diskLoaded = false;
        }
    }

    t->status     = T3444M_STA_FDC_READY | T3444M_STA_SUCCESS;
    t->cmdreg     = 0;
    t->trkreg     = 0;
    t->secreg     = 1;
    t->datareg    = 0;
    t->drvreg     = 0;
    t->sidereg    = 0;
    t->timerflag  = false;
    t->index      = 0;
    t->sectorSize = 128;
    t->rqm        = false;
    t->nowSearch  = false;
    t->motorOn    = false;
    t->tnd        = true;     // terminate active by default (matches T3444A power-on)
    for (int i = 0; i < 4; i++)
        t->trackPos[i] = 0;

    return any;
}

int t3444m_getDiskSize(t_T3444M *t, int machineType)
{
    return wd1773_getDiskSize(&t->drive[0], machineType);
}

void t3444m_changeDisk(t_T3444M *t, const char *newFilename, int diskNo)
{
    if (diskNo < 0 || diskNo >= T3444M_MAX_DRIVES)
        return;

    // Reuse the WD1773 async change/load plumbing; our processResponses re-parses on completion.
    wd1773_changeDisk(&t->drive[diskNo], newFilename, diskNo);

    // If the changed disk is the active drive, abort any in-flight transfer.
    if (diskNo == (t->drvreg & (T3444M_MAX_DRIVES - 1)))
    {
        t->status    = T3444M_STA_FDC_READY | T3444M_STA_SUCCESS;
        t->rqm       = false;
        t->nowSearch = false;
        t->index     = 0;
    }
}

// ----------------------------------------------------------------------------------------------------
// Command processing.
// ----------------------------------------------------------------------------------------------------
static void t3444m_startRead(t_T3444M *t)
{
    uint8_t r = t3444m_loadSector(t);
    if (r != T3444M_STA_SUCCESS)
    {
        t->status = T3444M_STA_FDC_READY | r;
        t->rqm    = false;
        return;
    }
    t->status = T3444M_STA_SUCCESS;   // busy (FDC_READY clear), data being transferred
    t->rqm    = true;                 // first byte ready
}

static void t3444m_startWrite(t_T3444M *t)
{
    int spt, ss;
    t3444m_trackParams(t, &spt, &ss);
    t->sectorSize = ss;
    t->index      = 0;
    t->status     = T3444M_STA_SUCCESS;   // busy
    t->rqm        = true;                 // request first byte
}

void t3444m_writeCommand(t_T3444M *t, uint8_t cmd)
{
    t3444m_processResponses(t);

    t->cmdreg    = cmd & 0x0F;
    t->status    = 0;      // FDC busy (FDC_READY clear)
    t->rqm       = false;
    t->nowSearch = false;

    t_WD1773 *cur = t3444m_cur(t);
    bool ready = cur->diskLoaded && t->motorOn;

    if (fdcDbgEnabled)
        debugf("T3444M:CMD %X drv=%d trk=%d side=%d sec=%d ready=%d\r\n", t->cmdreg, t->drvreg, t->trkreg, t->sidereg, t->secreg, ready);

    switch (t->cmdreg)
    {
    case T3444M_CMD_SEEK_ZERO:
        t->trackPos[t->drvreg & 3] = 0;
        t->trkreg = 0;
        t->status = T3444M_STA_FDC_READY | T3444M_STA_SUCCESS;
        break;

    case T3444M_CMD_SENSE_DRV_STAT:
        if (!ready)
            t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        else
        {
            t->trkreg = t->trackPos[t->drvreg & 3];
            t->status = T3444M_STA_FDC_READY | T3444M_STA_SUCCESS;
        }
        break;

    case T3444M_CMD_SEEK:
        if (!ready)
            t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        else if (t->trkreg > 34)
            t->status = T3444M_STA_FDC_READY | T3444M_STA_SEEK_ERROR;
        else
        {
            t->trackPos[t->drvreg & 3] = t->trkreg;
            t->status = T3444M_STA_FDC_READY | T3444M_STA_SUCCESS;
        }
        break;

    case T3444M_CMD_SEEK_READ:
        if (ready && t->trkreg <= 34)
            t->trackPos[t->drvreg & 3] = t->trkreg;
        // fall through
    case T3444M_CMD_READ:
        if (!ready)
            t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        else
            t3444m_startRead(t);
        break;

    case T3444M_CMD_SEEK_WRITE:
    case T3444M_CMD_SEEK_WRITE_DDM:
        if (ready && t->trkreg <= 34)
            t->trackPos[t->drvreg & 3] = t->trkreg;
        // fall through
    case T3444M_CMD_WRITE:
    case T3444M_CMD_WRITE_DDM:
        if (!ready)
            t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        else if (cur->writeProtect)
            t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        else
            t3444m_startWrite(t);
        break;

    case T3444M_CMD_SEEK_WRITE_ID:
        if (ready && t->trkreg <= 34)
            t->trackPos[t->drvreg & 3] = t->trkreg;
        // fall through
    case T3444M_CMD_WRITE_ID:
        if (!ready || cur->writeProtect)
            t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        else
        {
            t->index  = 0;
            t->status = T3444M_STA_SUCCESS;   // busy, receiving 16x4 ID bytes
            t->rqm    = true;
        }
        break;

    default:
        t->status = T3444M_STA_FDC_READY | T3444M_STA_CMD_ERROR;
        break;
    }
}

void t3444m_writeTrack(t_T3444M *t, uint8_t val)
{
    t->trkreg    = val & 0x7F;
    t->timerflag = (val & 0x80) != 0;
}

void t3444m_writeSector(t_T3444M *t, uint8_t val)
{
    t->secreg  = val & 0x7F;
    t->sidereg = (val >> 7) & 1;   // T3444M: side select on bit7 of the sector register.
}

void t3444m_writeData(t_T3444M *t, uint8_t val)
{
    t->datareg = val;

    if (!(t->motorOn && t->rqm && !t->nowSearch))
        return;

    if (t->cmdreg == T3444M_CMD_WRITE || t->cmdreg == T3444M_CMD_WRITE_DDM)
    {
        // Lazy advance: if the previous sector buffer is full (and already persisted), move to the
        // next sector before accepting this byte. As with reads, this avoids a premature
        // LAST_SECTOR when the host writes a full track and then terminates via TND.
        if (t->index >= t->sectorSize)
        {
            int spt, ss;
            t3444m_trackParams(t, &spt, &ss);
            if (t->secreg < spt)
            {
                t->secreg++;
                t->sectorSize = ss;
                t->index      = 0;
            }
            else
            {
                t->status = T3444M_STA_FDC_READY | T3444M_STA_LAST_SECTOR;
                t->rqm    = false;
                return;
            }
        }

        t3444m_cur(t)->buffer[t->index++] = val;

        // Sector buffer full — persist it now. Terminate if the host has already asserted TND;
        // otherwise wait for the next byte (lazy advance) or a TND pulse.
        if (t->index >= t->sectorSize)
        {
            uint8_t r = t3444m_storeSector(t);
            if (r != T3444M_STA_SUCCESS)
            {
                t->status = T3444M_STA_FDC_READY | r;
                t->rqm    = false;
            }
            else if (t->tnd)
            {
                t->status |= T3444M_STA_FDC_READY;
                t->rqm     = false;
            }
        }
    }
    else if (t->cmdreg == T3444M_CMD_WRITE_ID)
    {
        if (t->index < T3444M_SECTORS_IN_TRACK * 4)
            t->sectorId[t->index++] = val;

        if (t->index >= T3444M_SECTORS_IN_TRACK * 4)
        {
            t3444m_formatTrack(t);
            if ((t->status & 0x0F) == 0 || t->status == 0)   // not already an error from format
                t->status = T3444M_STA_FDC_READY | T3444M_STA_SUCCESS;
            else
                t->status |= T3444M_STA_FDC_READY;
            t->rqm = false;
        }
    }
}

uint8_t t3444m_readData(t_T3444M *t)
{
    if (!(t->motorOn && t->rqm && !t->nowSearch))
        return t->datareg;

    if (t->cmdreg != T3444M_CMD_READ && t->cmdreg != T3444M_CMD_SEEK_READ)
        return t->datareg;

    // If the current sector is exhausted, advance to the next sector only now that the host is
    // actually requesting another byte (lazy advance). Advancing eagerly on the previous byte
    // would assert LAST_SECTOR after a full-track read, before the host can terminate the command
    // via TND — which the FDIF boot ROM treats as an error and retries forever.
    if (t->index >= t->sectorSize)
    {
        int spt, ss;
        t3444m_trackParams(t, &spt, &ss);
        if (t->secreg < spt)
        {
            t->secreg++;
            uint8_t r = t3444m_loadSector(t);   // resets index to 0
            if (r != T3444M_STA_SUCCESS)
            {
                t->status = T3444M_STA_FDC_READY | r;
                t->rqm    = false;
                return t->datareg;
            }
        }
        else
        {
            // Host is genuinely reading past the last sector of the track.
            t->status = T3444M_STA_FDC_READY | T3444M_STA_LAST_SECTOR;
            t->rqm    = false;
            return t->datareg;
        }
    }

    t->datareg = t3444m_cur(t)->buffer[t->index++];
    return t->datareg;
}

uint8_t t3444m_readStatusF9(t_T3444M *t)
{
    t3444m_processResponses(t);

    uint8_t v = 0;
    if (t3444m_cur(t)->diskLoaded && t->motorOn)
        v |= 0x04;                              // DRDY — drive ready
    if (t->status & T3444M_STA_FDC_READY)
        v |= 0x02;                              // CRDY — command ready (FDC idle)
    if (t->rqm)
        v |= 0x01;                              // RQM  — data byte ready
    return v;
}

uint8_t t3444m_readResultFA(t_T3444M *t)
{
    t3444m_processResponses(t);
    return (uint8_t) ((t->status & 0x0F) << 4);
}

void t3444m_selectF8(t_T3444M *t, uint16_t addr)
{
    uint8_t sel = (uint8_t) (addr >> 8);   // A8-A15 carry the drive/motor/tnd select.

    if (sel & 0x04)                        // bit2: drive-select enable
        t->drvreg = sel & 0x03;
    t->motorOn = (sel & 0x08) != 0;        // bit3: motor / drive on

    bool newTnd = (sel & 0x10) != 0;       // bit4 (A12): terminate
    t->tnd = newTnd;

    // Host asserted terminate mid-transfer (the read/write loop reads its desired count then
    // pulses TND): complete the current operation, preserving the result code.
    if (newTnd && t->rqm && !(t->status & T3444M_STA_FDC_READY))
    {
        t->status |= T3444M_STA_FDC_READY;
        t->rqm     = false;
    }
}
