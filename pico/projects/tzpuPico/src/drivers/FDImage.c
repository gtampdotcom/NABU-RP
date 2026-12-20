/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            FDImage.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Floppy disc image media for the host-independent WD177x / WD279x chip model
//                  (drivers/WD177x.c) on the pico6809 - the media half of a virtual floppy controller,
//                  shared by the Dragon persona's DragonDOS interface and the WD2797 catalogue device
//                  (devices.c) an experimenter board wires up itself. The chip, its register window,
//                  its clock and its INTRQ / DRQ wiring stay with the owner; this is everything behind
//                  the chip's media callbacks:
//                    - up to 4 drives of disc images on the SD card: .vdk (12-byte+ "dk" header,
//                      cylinders at +8, heads at +9, write-protect +10 b0) and JVC/.dsk (header = size
//                      mod 256: sectors/track, heads, size code, first sector, all optional; default
//                      18/1/256/1). Sectors are laid out cylinder, head, sector;
//                    - each image read whole into its PSRAM slot (FDIMG_SLOT_SIZE) by a Core 0 job at
//                      boot; sector reads are served from there;
//                    - writes mark the sector dirty and the owner's poll writes it back with
//                      MSG_WRITE_SECTOR (the ESP32's WRS: an in-place write at a byte offset);
//                    - a Write Track beyond the image's last cylinder grows it (up to 80 cylinders; a
//                      1-head VDK grows to 2 heads with the file re-laid out), and the header is
//                      rewritten;
//                    - the web GUI Floppy menu: drive count, one slot per drive (an image carries both
//                      sides), the mounted names in the INF payload, and live disc changes (CHGD from the
//                      ESP32, FDImage_ChangeDisk on Core 0 with the CPU held).
//
//                  Stack rule: the media callbacks run inside m6809_run on Core 1 - no printing there;
//                  the poll reports.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write: the image layer of DragonDOS.c, made reusable, plus
//                                  web GUI disc changes.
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

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <hardware/watchdog.h>
#include "debug.h"
#include "M6809CPU.h"
#include "intercore.h"
#include "ESP.h"
#include "drivers/WD177x.h"
#include "drivers/FDImage.h"

static t_FDImage *s_active = NULL;                    // the instance the web GUI Floppy menu shows.

static inline t_M6809CPU *fiCpu(const t_FDImage *fi)
{
    return ((t_M6809CPU *) fi->cpu);
}

static inline uint8_t *fiImg(const t_FDImage *fi, int d)
{
    return (PSRAM_UNCACHED(&fiCpu(fi)->_PSRAM->RAM[fi->slot[d]]));
}

static inline uint32_t fiSectorIndex(const t_FDImgDrive *dv, uint8_t track, uint8_t side, uint8_t sec)
{
    return (((uint32_t) track * dv->heads + side) * dv->spt + (uint32_t) (sec - dv->first));
}

static inline uint32_t fiSectorBytes(const t_FDImgDrive *dv)
{
    return (128u << dv->sizeCode);
}

//-------------------------------------------------------------------------------------------------------
// Media callbacks (Core 1, inside m6809_run).
//-------------------------------------------------------------------------------------------------------
static bool __not_in_flash_func(fiReady)(void *ctx, uint8_t drive)
{
    t_FDImage *fi = (t_FDImage *) ctx;
    return (!fi->mounting && drive < fi->drives && fi->drv[drive].fmt != FDIMG_FMT_NONE);
}

static bool __not_in_flash_func(fiWp)(void *ctx, uint8_t drive)
{
    t_FDImage *fi = (t_FDImage *) ctx;
    if (drive >= fi->drives)
        return (false);
    return (fi->drv[drive].wp || fi->drv[drive].readOnly);
}

static bool __not_in_flash_func(fiTrack)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t *spt, uint8_t *sizeCode,
                                         uint8_t *firstSec, uint8_t *mfm)
{
    t_FDImage *fi = (t_FDImage *) ctx;
    if (!fiReady(ctx, drive))
        return (false);
    t_FDImgDrive *dv = &fi->drv[drive];
    if (track >= dv->cyls || side >= dv->heads)
        return (false);
    *spt = dv->spt; *sizeCode = dv->sizeCode; *firstSec = dv->first; *mfm = 1;
    return (true);
}

static int __not_in_flash_func(fiSector)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec, bool forWrite, uint8_t **ptr)
{
    t_FDImage *fi = (t_FDImage *) ctx;
    if (fi->mounting)
        return (WD177X_MEDIA_PENDING);
    if (!fiReady(ctx, drive))
        return (WD177X_MEDIA_NOTFOUND);
    t_FDImgDrive *dv = &fi->drv[drive];
    if (track >= dv->cyls || side >= dv->heads || sec < dv->first || sec >= dv->first + dv->spt)
        return (WD177X_MEDIA_NOTFOUND);
    uint32_t idx = fiSectorIndex(dv, track, side, sec);
    *ptr = fiImg(fi, drive) + dv->hdr + idx * fiSectorBytes(dv);
    if (forWrite) dv->writes++; else dv->reads++;
    return (WD177X_MEDIA_READY);
}

static void __not_in_flash_func(fiDirtyIdx)(t_FDImgDrive *dv, uint32_t idx)
{
    if (idx >= FDIMG_MAX_SECTORS)
        return;
    if (!(dv->dirty[idx >> 3] & (1u << (idx & 7))))
    {
        dv->dirty[idx >> 3] |= (uint8_t) (1u << (idx & 7));
        dv->dirtyCount++;
    }
}

static void __not_in_flash_func(fiDirty)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec)
{
    t_FDImage *fi = (t_FDImage *) ctx;
    if (drive >= fi->drives)
        return;
    t_FDImgDrive *dv = &fi->drv[drive];
    fiDirtyIdx(dv, fiSectorIndex(dv, track, side, sec));
}

// Re-lay a one-head image out as two heads (each cylinder's side 1 follows its side 0), in place from
// the top down. Every sector becomes dirty (the file is rewritten).
static bool fiGrowHeads(t_FDImgDrive *dv, uint8_t *img)
{
    uint32_t trk = (uint32_t) dv->spt * fiSectorBytes(dv);
    if (dv->hdr + (uint32_t) dv->cyls * 2u * trk > FDIMG_SLOT_SIZE)
        return (false);
    for (int c = (int) dv->cyls - 1; c >= 0; c--)
    {
        memmove(img + dv->hdr + (uint32_t) c * 2u * trk, img + dv->hdr + (uint32_t) c * trk, trk);
        memset(img + dv->hdr + ((uint32_t) c * 2u + 1u) * trk, 0, trk);
    }
    memset(dv->dirty, 0, sizeof(dv->dirty));
    dv->dirtyCount = 0;
    dv->heads = 2;
    for (uint32_t i = 0; i < (uint32_t) dv->cyls * 2u * dv->spt; i++)
        fiDirtyIdx(dv, i);
    dv->hdrDirty = 1;
    return (true);
}

// Write Track: the track must match the image's geometry (DragonDOS / OS-9 format 18 x 256 MFM); a
// track past the last cylinder (or side 1 of a one-head VDK) grows the image.
static bool __not_in_flash_func(fiFormat)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t count, const uint8_t *ids,
                                          uint8_t sizeCode, uint8_t fill, uint8_t mfm)
{
    t_FDImage *fi = (t_FDImage *) ctx;
    (void) ids;
    if (!fiReady(ctx, drive) || !mfm)
        return (false);
    t_FDImgDrive *dv = &fi->drv[drive];
    uint8_t *img = fiImg(fi, drive);
    if (count != dv->spt || sizeCode != dv->sizeCode || track >= FDIMG_MAX_CYLS || side > 1)
        return (false);
    if (side >= dv->heads)
    {
        if (dv->fmt != FDIMG_FMT_VDK || !fiGrowHeads(dv, img))
            return (false);
    }
    if (track >= dv->cyls)
    {
        uint32_t have = dv->hdr + (uint32_t) dv->cyls * dv->heads * dv->spt * fiSectorBytes(dv);
        uint32_t need = dv->hdr + (uint32_t) (track + 1u) * dv->heads * dv->spt * fiSectorBytes(dv);
        if (need > FDIMG_SLOT_SIZE)
            return (false);
        memset(img + have, 0, need - have);
        dv->cyls  = (uint8_t) (track + 1u);
        dv->bytes = need;
        dv->hdrDirty = 1;
    }
    for (uint8_t s = 0; s < dv->spt; s++)
    {
        uint32_t idx = fiSectorIndex(dv, track, side, (uint8_t) (dv->first + s));
        memset(img + dv->hdr + idx * fiSectorBytes(dv), fill, fiSectorBytes(dv));
        fiDirtyIdx(dv, idx);
    }
    dv->formats++;
    return (true);
}

//-------------------------------------------------------------------------------------------------------
// Mounting (Core 0: SD access).
//-------------------------------------------------------------------------------------------------------
// Size and header of the image, then the whole file into the drive's PSRAM slot. The drive is empty on
// any failure.
static void fiMountDrive(t_FDImage *fi, int d)
{
    static uint8_t hdr[256] __attribute__((aligned(4)));
    t_FDImgDrive *dv = &fi->drv[d];
    dv->fmt = FDIMG_FMT_NONE;
    memset(dv->dirty, 0, sizeof(dv->dirty));
    dv->dirtyCount = 0; dv->hdrDirty = 0; dv->scan = 0;
    if (!dv->file[0] || d >= fi->drives)
        return;
    uint32_t size = 0; bool isDir = false;
    if (!ESP_fileSize(dv->file, &size, &isDir) || isDir || size == 0)
    {
        debugf("%s: drive %d: '%s' not found - drive empty\r\n", fi->tag, d + 1, dv->file);
        return;
    }
    uint32_t h = size < sizeof(hdr) ? size : sizeof(hdr);
    if (ESP_readFileAt(dv->file, 0, hdr, h) != (int) h)
    {
        debugf("%s: drive %d: '%s' unreadable\r\n", fi->tag, d + 1, dv->file);
        return;
    }
    uint8_t fmt;
    dv->spt = 18; dv->heads = 1; dv->sizeCode = 1; dv->first = 1; dv->wp = 0;
    if (h >= 12 && hdr[0] == 'd' && hdr[1] == 'k')
    {
        fmt       = FDIMG_FMT_VDK;
        dv->hdr   = (uint16_t) (hdr[2] | (hdr[3] << 8));
        dv->cyls  = hdr[8];
        dv->heads = hdr[9] ? hdr[9] : 1;
        dv->wp    = hdr[10] & 1;
        if (dv->hdr < 12 || (hdr[11] & 7))
        {
            debugf("%s: drive %d: '%s' is a compressed or bad VDK - drive empty\r\n", fi->tag, d + 1, dv->file);
            return;
        }
    }
    else
    {
        fmt     = FDIMG_FMT_JVC;
        dv->hdr = (uint16_t) (size % 256u);
        if (dv->hdr >= 1) dv->spt      = hdr[0];
        if (dv->hdr >= 2) dv->heads    = hdr[1];
        if (dv->hdr >= 3) dv->sizeCode = hdr[2] & 3;
        if (dv->hdr >= 4) dv->first    = hdr[3];
        if (dv->spt == 0 || dv->heads == 0 || dv->heads > 2)
        {
            debugf("%s: drive %d: '%s' has a bad JVC header - drive empty\r\n", fi->tag, d + 1, dv->file);
            return;
        }
        dv->cyls = (uint8_t) ((size - dv->hdr) / ((uint32_t) dv->spt * dv->heads * fiSectorBytes(dv)));
    }
    if (dv->heads > 2) dv->heads = 2;
    if (dv->cyls > FDIMG_MAX_CYLS) dv->cyls = FDIMG_MAX_CYLS;
    uint32_t want = dv->hdr + (uint32_t) dv->cyls * dv->heads * dv->spt * fiSectorBytes(dv);
    if (want > FDIMG_SLOT_SIZE || (uint32_t) dv->heads * dv->spt * dv->cyls > FDIMG_MAX_SECTORS)
    {
        debugf("%s: drive %d: '%s' is too large (%lu bytes) - drive empty\r\n", fi->tag, d + 1, dv->file, (unsigned long) want);
        return;
    }
    uint8_t *img = fiImg(fi, d);
    memset(img, 0, want);
    uint32_t rd = size < want ? size : want, pos = 0;
    while (pos < rd)
    {
        uint32_t n = rd - pos; if (n > 8192u) n = 8192u;    // one SD link burst.
        if (ESP_readFileAt(dv->file, pos, img + pos, n) != (int) n)
            break;
        pos += n;
        watchdog_update();
    }
    dv->bytes = want;
    __dmb();
    dv->fmt = fmt;
    debugf("%s: drive %d: '%s' %s, %u cyl x %u head x %u x %u%s, %lu bytes loaded\r\n", fi->tag, d + 1, dv->file,
           fmt == FDIMG_FMT_VDK ? "VDK" : "JVC", dv->cyls, dv->heads, dv->spt, (unsigned) fiSectorBytes(dv),
           (dv->wp || dv->readOnly) ? ", write-protected" : "", (unsigned long) pos);
}

static void fiMountJob(void *ctx)
{
    t_FDImage *fi = (t_FDImage *) ctx;
    for (int d = 0; d < fi->drives; d++)
        fiMountDrive(fi, d);
    // The drives are Core 1's from here (the response only tidies the queue up).
    __dmb();
    fi->mounting = 0;
    fi->mounted  = 1;
    if (g_m6809StartHold)
        g_m6809StartHold--;
}

//-------------------------------------------------------------------------------------------------------
// The web GUI: one Floppy-menu slot per drive, showing the image mounted there.
//-------------------------------------------------------------------------------------------------------
static void fiNameHook(int slot, char *buf, int len)
{
    t_FDImage *fi = s_active;
    buf[0] = '\0';
    if (fi && slot >= 0 && slot < fi->drives && fi->drv[slot].fmt != FDIMG_FMT_NONE)
    {
        strncpy(buf, fi->drv[slot].file, (size_t) len - 1);
        buf[len - 1] = '\0';
    }
}

//-------------------------------------------------------------------------------------------------------
// Configuration.
//-------------------------------------------------------------------------------------------------------
void FDImage_Setup(t_FDImage *fi, void *cpu, const char *tag, uint8_t drives, const uint32_t *slotOfs, t_WD177x *wd)
{
    memset(fi, 0, sizeof(*fi));
    fi->tag = tag;
    fi->cpu = cpu;
    fi->wd  = wd;
    for (int d = 0; d < FDIMG_DRIVES; d++)
    {
        fi->slot[d] = (d < drives && slotOfs) ? slotOfs[d] : FDIMG_NO_SLOT;
        if (fi->slot[d] != FDIMG_NO_SLOT)
            fi->drives = (uint8_t) (d + 1);
    }
}

void FDImage_SetFile(t_FDImage *fi, int drive, const char *file, bool readOnly)
{
    if (drive < 0 || drive >= FDIMG_DRIVES)
        return;
    strncpy(fi->drv[drive].file, file ? file : "", sizeof(fi->drv[drive].file) - 1);
    fi->drv[drive].file[sizeof(fi->drv[drive].file) - 1] = '\0';
    fi->drv[drive].readOnly = readOnly ? 1 : 0;
}

void FDImage_Media(t_FDImage *fi, t_WD177xMedia *media)
{
    media->ctx            = fi;
    media->ready          = fiReady;
    media->writeProtected = fiWp;
    media->track          = fiTrack;
    media->sector         = fiSector;
    media->dirty          = fiDirty;
    media->format         = fiFormat;
}

int FDImage_Images(const t_FDImage *fi)
{
    int n = 0;
    for (int d = 0; d < fi->drives; d++)
        if (fi->drv[d].file[0]) n++;
    return (n);
}

bool FDImage_Mounting(const t_FDImage *fi)
{
    return (fi->mounting != 0);
}

// Mount the images on Core 0 (the SD link is not Core 1's, and not up yet at boot). The CPU start waits
// for the job (g_m6809StartHold), so the machine never boots past an empty drive.
bool FDImage_StartMount(t_FDImage *fi)
{
    if (!FDImage_Images(fi))
        return (true);
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = fi;
    msg.jobOp.fn  = fiMountJob;
    msg.jobOp.ctx = fi;
    fi->mounting  = 1;
    if (!queue_try_add(&fiCpu(fi)->requestQueue, &msg))
    {
        fi->mounting = 0;
        return (false);
    }
    fi->jobsQueued++;
    g_m6809StartHold++;
    return (true);
}

void FDImage_Publish(t_FDImage *fi)
{
    t_M6809CPU *cpu = fiCpu(fi);
    s_active              = fi;
    cpu->floppyDriveCount = fi->drives;               // INF payload: the web GUI shows the Floppy menu...
    cpu->floppySides      = 1;                        // ...one slot per drive (an image holds both sides)...
    g_floppyNameHook      = fiNameHook;               // ...with the mounted image names.
}

t_FDImage *FDImage_Active(void)
{
    return (s_active);
}

//-------------------------------------------------------------------------------------------------------
// Write-back and reporting (owner's poll, Core 1).
//-------------------------------------------------------------------------------------------------------
bool FDImage_Response(t_FDImage *fi, const t_CoreMsg *rsp)
{
    if (rsp->context != (void *) fi)
        return (false);
    if (rsp->type == MSG_WRITE_COMPLETE)
    {
        if (fi->inflight) fi->inflight--;
        uint8_t d = (uint8_t) (rsp->requestId >> 24);
        if (d < FDIMG_DRIVES)
        {
            if (rsp->response.success) fi->drv[d].wbDone++;
            else                       fi->drv[d].wbFail++;
        }
    }
    return (true);                                    // MSG_JOB_COMPLETE: the job itself handed the drives over.
}

static bool fiWriteBack(t_FDImage *fi, int d, uint32_t ofs, uint32_t len, uint32_t tag)
{
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type            = MSG_WRITE_SECTOR;
    msg.context         = fi;
    msg.requestId       = ((uint32_t) d << 24) | (tag & 0xFFFFFFu);
    strncpy(msg.sectorOp.filename, fi->drv[d].file, MAX_IC_FILENAME_LEN - 1);
    msg.sectorOp.offset = ofs;
    msg.sectorOp.size   = len;
    msg.sectorOp.buffer = fiImg(fi, d) + ofs;
    if (!queue_try_add(&fiCpu(fi)->requestQueue, &msg))
        return (false);
    fi->inflight++;
    fi->drv[d].wbSent++;
    return (true);
}

void FDImage_Poll(t_FDImage *fi)
{
    if (fi->mounted)
    {
        fi->mounted = 0;
        debugf("%s: images mounted\r\n", fi->tag);
    }
    if (fi->mounting)
        return;
    // Write back, never in the middle of a command (the sector may still be filling).
    if (!fi->wd || fi->wd->phase == WD177X_PH_IDLE)
    {
        for (int d = 0; d < fi->drives; d++)
        {
            t_FDImgDrive *dv = &fi->drv[d];
            if (dv->fmt == FDIMG_FMT_NONE || dv->readOnly)
                continue;
            if (dv->hdrDirty && fi->inflight < FDIMG_WB_INFLIGHT)
            {
                uint8_t *img = fiImg(fi, d);
                if (dv->fmt == FDIMG_FMT_VDK) { img[8] = dv->cyls; img[9] = dv->heads; }
                if (dv->fmt == FDIMG_FMT_VDK && fiWriteBack(fi, d, 0, 12, 0xFFFFFF))
                    dv->hdrDirty = 0;
                else if (dv->fmt != FDIMG_FMT_VDK)
                    dv->hdrDirty = 0;                 // JVC: the size alone carries the cylinders.
            }
            uint32_t total = (uint32_t) dv->cyls * dv->heads * dv->spt;
            for (uint32_t n = 0; n < total && dv->dirtyCount && fi->inflight < FDIMG_WB_INFLIGHT; n++)
            {
                uint32_t idx = (dv->scan + n) % total;
                if (!(dv->dirty[idx >> 3] & (1u << (idx & 7))))
                    continue;
                uint32_t ssz = fiSectorBytes(dv);
                if (!fiWriteBack(fi, d, dv->hdr + idx * ssz, ssz, idx))
                    break;
                dv->dirty[idx >> 3] &= (uint8_t) ~(1u << (idx & 7));
                dv->dirtyCount--;
                dv->scan = (uint16_t) ((idx + 1) % total);
            }
        }
    }
    if (fi->wd && fi->wd->cmdCount != fi->lastCmdCount && fi->wd->phase == WD177X_PH_IDLE)
    {
        fi->lastCmdCount = fi->wd->cmdCount;
        for (int d = 0; d < fi->drives; d++)
        {
            t_FDImgDrive *dv = &fi->drv[d];
            if (dv->fmt == FDIMG_FMT_NONE || (dv->reads | dv->writes | dv->formats) == 0)
                continue;
            debugf("%s:   drive %d: %lu rd %lu wr, %lu tracks formatted, %u cyl x %u head, write-back %lu/%lu%s\r\n", fi->tag, d + 1,
                   (unsigned long) dv->reads, (unsigned long) dv->writes, (unsigned long) dv->formats, dv->cyls, dv->heads,
                   (unsigned long) dv->wbDone, (unsigned long) dv->wbSent, dv->wbFail ? " (FAILURES)" : "");
        }
    }
}

void FDImage_Status(const t_FDImage *fi)
{
    for (int d = 0; d < fi->drives; d++)
    {
        const t_FDImgDrive *dv = &fi->drv[d];
        if (!dv->file[0])
        {
            debugf("  drive %d: (empty)\r\n", d + 1);
            continue;
        }
        debugf("  drive %d: %s %s %u/%u/%u, %lu rd %lu wr %lu fmt, %u dirty, write-back %lu/%lu (%lu failed)\r\n", d + 1, dv->file,
               dv->fmt == FDIMG_FMT_VDK ? "VDK" : dv->fmt == FDIMG_FMT_JVC ? "JVC" : "not mounted", dv->cyls, dv->heads, dv->spt,
               (unsigned long) dv->reads, (unsigned long) dv->writes, (unsigned long) dv->formats, dv->dirtyCount,
               (unsigned long) dv->wbDone, (unsigned long) dv->wbSent, (unsigned long) dv->wbFail);
    }
}

//-------------------------------------------------------------------------------------------------------
// Disc change (web GUI / debug shell). Core 0, Core 1 held, the inter-core request queue drained by the
// caller (a queued write-back points into the image about to be replaced). The outgoing image's dirty
// sectors are written here, synchronously, before the new one is read over it.
//-------------------------------------------------------------------------------------------------------
void FDImage_ChangeDisk(t_FDImage *fi, int drive, const char *file)
{
    if (!fi || drive < 0 || drive >= fi->drives)
    {
        debugf("%s: no drive %d\r\n", fi ? fi->tag : "FDImage", drive + 1);
        return;
    }
    t_FDImgDrive *dv = &fi->drv[drive];
    if (dv->fmt != FDIMG_FMT_NONE && !dv->readOnly)
    {
        uint8_t *img = fiImg(fi, drive);
        uint32_t ssz = fiSectorBytes(dv), total = (uint32_t) dv->cyls * dv->heads * dv->spt, failed = 0;
        if (dv->hdrDirty && dv->fmt == FDIMG_FMT_VDK)
        {
            img[8] = dv->cyls; img[9] = dv->heads;
            if (!ESP_writeSector(dv->file, 0, img, 12)) failed++;
        }
        for (uint32_t idx = 0; idx < total && dv->dirtyCount; idx++)
        {
            if (!(dv->dirty[idx >> 3] & (1u << (idx & 7))))
                continue;
            if (!ESP_writeSector(dv->file, (int) (dv->hdr + idx * ssz), img + dv->hdr + idx * ssz, (int) ssz)) failed++;
            dv->dirtyCount--;
            if ((idx & 63) == 0) watchdog_update();
        }
        if (failed)
            debugf("%s: drive %d: %lu sector(s) of '%s' could not be written back\r\n", fi->tag, drive + 1, (unsigned long) failed, dv->file);
    }
    // A command running on that drive is abandoned and the head is re-homed, as on a real drive swap.
    if (fi->wd)
    {
        if (fi->wd->drive == drive && fi->wd->phase != WD177X_PH_IDLE)
            wd177x_reset(fi->wd);
        fi->wd->headTrack[drive] = 0;
    }
    dv->reads = dv->writes = dv->formats = 0;
    FDImage_SetFile(fi, drive, file, dv->readOnly);
    fiMountDrive(fi, drive);
    if (!dv->file[0])
        debugf("%s: drive %d ejected\r\n", fi->tag, drive + 1);
}
