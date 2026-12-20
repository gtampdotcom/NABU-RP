/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCFDC.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual floppy interface for the BBC persona - the BBC glue around the host-independent
//                  chip models in drivers/I8271.c (Intel 8271) and drivers/WD177x.c (WD1770), selectable.
//
//                  8271 (Model B native): decoded at $FE80-$FE9F (mirrored every 8): +0 command/status,
//                  +1 parameter/result, +2 reset, +4 data (/DACK). INT drives /NMI; the DFS ROMs run
//                  their byte-transfer and completion handling in the NMI routine.
//                  1770 boards: a drive-control LATCH plus the chip's four registers. Acorn's Model B
//                  upgrade: latch $FE80 (b0/b1 drive select, b2 side, b3 density 1 = single, b5 /reset -
//                  DFS 2.26 writes $29/$2A/$2D/$2E, ADFS 1.30 $21/$22 + ORA #4 for side 1), chip
//                  $FE84-$FE87; the Master 128: latch $FE24 (b0/b1 drive select, b2 /reset, b3 double-step,
//                  b4 side, b5 density 1 = single - DFS 2.24 writes $25/$26/$35/$36, ADFS 1.50 $05/$06),
//                  chip $FE28-$FE2B mirrored to $FE2F; the Watford
//                  Electronics board: latch $FE80 (b0 density 1 = single, b1 side, b2 drive NUMBER),
//                  chip $FE84-$FE87. INTRQ and DRQ are ORed onto /NMI. The latch layouts were read out
//                  of the DFS ROMs written for each board (Acorn DFS 2.25, DFS 2.24/2.45 for the Master,
//                  Watford DDFS 1.50).
//
//                  This glue: (1) overlays the register window with FUNC entries that feed the chip
//                  model - WRITES ARE NEVER PASSED TO THE BUS: the machine has a real 8271 fitted which
//                  would act on the commands and raise real NMIs, and on a Model B host the Master's
//                  $FE24-$FE2F decodes to the VIDEO ULA; (2) turns the chip's interrupt lines into an
//                  NMI edge on the emulated 6502 through the core's device timer, so status and NMI
//                  change together one byte-time after the host consumed the previous byte; (3) provides
//                  the media: two two-sided drives backed by image files, served from the SD card
//                  through a direct-mapped PSRAM block cache with write-back (dirty blocks flushed 300ms
//                  after their last update - the deferred-schedule write policy at sector granularity,
//                  the same engine the virtual MMFS card uses).
//
//                  Media: each drive has two SIDES sourced from up to two FILES (the GUI's Side A and
//                  Side B slots). Side 0 is the A file; side 1 is the B file when present, else the second
//                  side of a two-sided A image, else absent (sector not found, as a real single-sided disc).
//                  Image geometries (all 256-byte sectors): DFS 10 sectors/track FM (SSD one side, DSD
//                  sides interleaved per track, MMB disc n at 8192 + n x 204800 of the bundle); DDFS/DDOS
//                  16 or 18 sectors/track MFM (size decides) one side or interleaved; ADFS 16 sectors/track
//                  MFM - S/M one side (40/80 tracks), L either interleaved (.adl) or side-after-side
//                  (.adf 640K). The kind is configured per slot or deduced from the extension and the file
//                  size (probed at mount on Core 0).
//
//                  Stack rule (as BBCCMT/BBCMMC): the FUNC handlers, the media callbacks and the fast
//                  tick run inside/beside m6502_run on Core 1 - no printing there; the poll reports.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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

#include "drivers/Acorn/BBCFDC.h"
#include "drivers/Acorn/AcornDisc.h"
#include "drivers/I8271.h"
#include "drivers/WD177x.h"

extern volatile uint8_t  g_m6502NmiPhysMask;     // M6502CPU.c: physical /NMI edges ignored (counted) while set.
extern volatile uint32_t g_m6502NmiMasked;
extern volatile uint8_t  g_servicesReady;        // M6502CPU.c: Core 0 services (ESP/SD link) are up.

// PSRAM block cache: 512K = 1024 x 512-byte slots, placed by the PSRAM arena at init (above the
// persona's slots, after whatever the cassette took). Uncached alias only (see BBCMMC).
#define FDC_CACHE_MAX    0x080000u
#define FDC_SLOTS        (FDC_CACHE_MAX / 512u)
static uint32_t s_fdcCacheBase = PSRAM_ARENA_BASE;   // RAM[] offset of slot 0 (PsramArena_Alloc in BBCFDC_Init).

#define FDC_FLUSH_SETTLE_MS 300u
#define FDC_TRACE_N         256

// Geometry constants.
#define FDC_SECTOR     256u
#define MMB_HEADER     8192u
#define MMB_DISC_BYTES 204800u

enum { IMG_NONE = 0, IMG_SSD, IMG_DSD, IMG_MMB, IMG_PAIR, IMG_ADF, IMG_ADL, IMG_DDS, IMG_DDD };
#define FDC_NO_SIDE 0xFF

// Geometry of one image file.
typedef struct
{
    uint8_t  type;           // IMG_* (IMG_NONE = slot empty).
    uint8_t  spt;            // sectors per track.
    uint8_t  mfm;            // 1 = MFM double density, 0 = FM.
    uint8_t  sidesInFile;    // 1 or 2.
    uint8_t  interleaved;    // 2 sides: 1 = track-interleaved (DSD/ADL), 0 = side-after-side (ADF L).
    uint8_t  tracks;         // 40 or 80.
    uint32_t base;           // byte offset of track 0 side 0 sector 0 (MMB disc).
    uint32_t ram;            // RAM disc: RAM[] offset of the image (0 = file-backed through the cache).
    uint32_t ramBytes;       // RAM disc: image bytes.
} t_FdcGeo;

// A drive has two SIDES, each sourced from one of up to two FILES (file index 0 = the side-A slot,
// 1 = the side-B slot). Side 0 comes from file 0; side 1 comes from file 1 when the B slot holds an
// image, else from the second side of file 0 when that is a two-sided image, else it is absent (a
// single-sided disc: the chip answers sector-not-found, as the real drive would). A B slot without
// an A gives a disc whose side 0 is absent. Cache keys carry a UNIT = drive*2 + file index, so the
// two files never share a key space.
typedef struct
{
    char     file[2][112];   // SD path per file index.
    char     spec[240];      // human-readable "a+b" summary for reports.
    uint8_t  type;           // summary for reports (IMG_NONE = no image at all; IMG_PAIR = both files).
    t_FdcGeo geo[2];         // per file index.
    uint8_t  sideFi[2];      // file index sourcing each side, FDC_NO_SIDE = absent.
    uint8_t  sideInFile[2];  // side within that file.
    uint8_t  sides;          // 2 when side 1 is present.
    uint8_t  writeProt;
    char     persist[2][112];       // RAM disc: SD file it is loaded from at mount and saved to on request ("" = none).
    uint8_t  ramDirty[2];           // RAM disc: written since the last load / save.
    t_CoreMsg rdMsg[2], wrMsg[2];   // intercore templates per file (filename filled at mount).
} t_FdcDrive;

static struct
{
    uint8_t    enable;
    uint8_t    speed;                  // 0 unthrottled, 1 mechanical timing.
    uint8_t    chipType, board;        // BBCFDC_CHIP_* / BBCFDC_BOARD_*.
    uint16_t   winBase, winEnd;        // overlaid SHEILA window.
    uint8_t    latch;                  // 1770 boards: last drive-control latch value.
    uint8_t    deviceMode;             // catalogue device: no window, no latch; lines via hook, selects via pins.
    void     (*lineHook)(void *ctx, uint8_t line, bool level); void *lineCtx;
    uint8_t    devReset;               // device mode: /RESET pin asserted.
    uint8_t    latchResetBit;          // latch bit that is /RESET (0 = reset asserted).
    t_FdcDrive drv[BBCFDC_DRIVES];
    t_I8271    chip;                   // 8271 instance.
    t_I8271Media media;
    t_WD177x   wd;                     // 1770 instance.
    t_WD177xMedia wdMedia;
    t_M6502CPU *cpu;
    // Block cache: tag = valid(31) dirty(30) unit(25:24) block(23:0).
    uint32_t tag[FDC_SLOTS];
    uint32_t dirtyMs[FDC_SLOTS];
    uint32_t dirtyCount, scanCursor;
    volatile uint8_t rdPending, wrPending;
    uint32_t rdSlot, rdKey, wrSlot, wrKey;
    uint32_t rdFailKey;                // last fetch that failed (served as a media error once).
    uint8_t  needResolve;              // images mounted before the SD link was up: re-probe sizes (a Core 0 job posted by the poll).
    volatile uint8_t remounting;       // the Core 0 remount job is running: sector lookups answer PENDING (the chip waits), no flushes.
    volatile uint8_t evResolved;       // the job finished - the poll reports the drives.
    uint8_t    evRamLoad; uint32_t evRamBytes; const char *evRamFile;   // RAM disc persist load, reported from the poll.
    // Pending format (Write Track): blocks of a track whose cache slot held another dirty block.
    uint8_t  fmtPending;               // count of blocks still to claim.
    uint32_t fmtKeys[16];
    uint8_t  fmtFill;
    uint32_t fmtRefused;               // last refused Write Track: drive/side/track/count/sizeCode/mfm (for the poll).
    // Reporting.
    uint32_t fetches, flushes, hits, errors, nmis, formats;
    volatile uint8_t evInit, evReadErr, evWriteErr, evMount, evReset, evFormat, evFormatRefused;
    uint8_t  evMountDrive;
    volatile uint16_t trHead, trTail;
    uint32_t *trace;                   // glue events: [31:24] kind [23:0] key - FDC_TRACE_N entries in the PSRAM arena.
    volatile uint8_t trace_on;
} s_fdc;

enum { FT_FETCH = 1, FT_FLUSH, FT_RDONE, FT_WDONE, FT_NMI, FT_LATCH, FT_FORMAT };

static inline uint64_t fdcNowUs(void)
{
    #ifndef BUILD_SIM
    uint32_t hi, lo;
    do { hi = timer_hw->timerawh; lo = timer_hw->timerawl; } while (timer_hw->timerawh != hi);
    return (((uint64_t) hi << 32) | lo);
    #else
    return (time_us_64());
    #endif
}

static inline void __not_in_flash_func(fdcTrace)(uint8_t kind, uint32_t key)
{
    if (!s_fdc.trace_on)
        return;
    uint16_t h = s_fdc.trHead;
    if (!s_fdc.trace) return;
    s_fdc.trace[h & (FDC_TRACE_N - 1)] = ((uint32_t) kind << 24) | (key & 0x00FFFFFFu);
    s_fdc.trHead = h + 1;
}

static inline uint8_t *fdcSlotPtr(uint32_t slot)
{
    return (PSRAM_UNCACHED(&s_fdc.cpu->_PSRAM->RAM[s_fdcCacheBase + slot * 512u]));
}

static inline uint32_t fdcKey(uint8_t unit, uint32_t block) { return (((uint32_t) unit << 24) | (block & 0x00FFFFFFu)); }
static inline uint32_t fdcSlotOf(uint32_t key) { return (key % FDC_SLOTS); }

// Sector -> (unit, byte offset in that unit's file). False when the drive/side cannot hold it.
static inline bool __not_in_flash_func(fdcLocate)(uint8_t drive, uint8_t side, uint8_t track, uint8_t sec, uint8_t *unit, uint32_t *ofs)
{
    if (drive >= BBCFDC_DRIVES)
        return (false);
    t_FdcDrive *d = &s_fdc.drv[drive];
    if (d->type == IMG_NONE || side >= 2)
        return (false);
    uint8_t fi = d->sideFi[side];
    if (fi == FDC_NO_SIDE)
        return (false);                               // this side has no image.
    const t_FdcGeo *g = &d->geo[fi];
    if (track >= g->tracks || sec >= g->spt)
        return (false);
    uint32_t trackIdx = g->interleaved ? ((uint32_t) track * g->sidesInFile + d->sideInFile[side])
                                       : ((uint32_t) d->sideInFile[side] * g->tracks + track);
    *unit = (uint8_t) (drive * 2u + fi);
    *ofs  = g->base + trackIdx * (uint32_t) g->spt * FDC_SECTOR + (uint32_t) sec * FDC_SECTOR;
    return (true);
}

// Geometry of the side under the head (for the chips' track/geometry callbacks).
static inline const t_FdcGeo *__not_in_flash_func(fdcSideGeo)(uint8_t drive, uint8_t side)
{
    if (drive >= BBCFDC_DRIVES || side >= 2)
        return (NULL);
    t_FdcDrive *d = &s_fdc.drv[drive];
    if (d->type == IMG_NONE || d->sideFi[side] == FDC_NO_SIDE)
        return (NULL);
    return (&d->geo[d->sideFi[side]]);
}

// ---------------------------------------------------------------------------------------------------
// Intercore: one block read and one block write in flight; responses peeked, ours removed.
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(fdcDrain)(void)
{
    t_CoreMsg rsp;
    while (queue_try_peek(&s_fdc.cpu->responseQueue, &rsp))
    {
        if (rsp.context != (void *) &s_fdc)
            return;
        queue_try_remove(&s_fdc.cpu->responseQueue, &rsp);
        if (rsp.type == MSG_READ_COMPLETE)
        {
            if (!s_fdc.rdPending) continue;
            s_fdc.rdPending = 0;
            if (rsp.response.success)
                s_fdc.tag[s_fdc.rdSlot] = 0x80000000u | s_fdc.rdKey;
            else
            {
                s_fdc.tag[s_fdc.rdSlot] = 0;
                s_fdc.rdFailKey = s_fdc.rdKey | 0x80000000u;
                s_fdc.errors++;
                s_fdc.evReadErr = 1;
            }
            fdcTrace(FT_RDONE, s_fdc.rdKey);
        }
        else if (rsp.type == MSG_WRITE_COMPLETE)
        {
            if (!s_fdc.wrPending) continue;
            s_fdc.wrPending = 0;
            if (!rsp.response.success) { s_fdc.errors++; s_fdc.evWriteErr = 1; }
            if (rsp.response.success && (s_fdc.tag[s_fdc.wrSlot] & 0x40000000u) &&
                (s_fdc.tag[s_fdc.wrSlot] & 0x03FFFFFFu) == s_fdc.wrKey)
            {
                s_fdc.tag[s_fdc.wrSlot] &= ~0x40000000u;
                if (s_fdc.dirtyCount) s_fdc.dirtyCount--;
            }
            s_fdc.flushes++;
            fdcTrace(FT_WDONE, s_fdc.wrKey);
        }
        else if (rsp.type == MSG_JOB_COMPLETE)      // the boot-time remount (Core 0) is done.
        {
            s_fdc.remounting = 0;
            s_fdc.evResolved = 1;
        }
    }
}

static bool __not_in_flash_func(fdcIssueRead)(uint32_t key, uint32_t slot)
{
    uint8_t u = (uint8_t) ((key >> 24) & 3u);
    t_CoreMsg msg = s_fdc.drv[u >> 1].rdMsg[u & 1];
    msg.requestId       = key;
    msg.sectorOp.offset = (key & 0x00FFFFFFu) * 512u;
    msg.sectorOp.size   = 512;
    msg.sectorOp.buffer = fdcSlotPtr(slot);
    if (!queue_try_add(&s_fdc.cpu->requestQueue, &msg))
        return (false);
    s_fdc.rdPending = 1; s_fdc.rdSlot = slot; s_fdc.rdKey = key;
    s_fdc.fetches++;
    fdcTrace(FT_FETCH, key);
    return (true);
}

static bool __not_in_flash_func(fdcIssueWrite)(uint32_t slot)
{
    uint32_t key = s_fdc.tag[slot] & 0x03FFFFFFu;
    uint8_t  u   = (uint8_t) ((key >> 24) & 3u);
    t_CoreMsg msg = s_fdc.drv[u >> 1].wrMsg[u & 1];
    msg.requestId       = key;
    msg.sectorOp.offset = (key & 0x00FFFFFFu) * 512u;
    msg.sectorOp.size   = 512;
    msg.sectorOp.buffer = fdcSlotPtr(slot);
    if (!queue_try_add(&s_fdc.cpu->requestQueue, &msg))
        return (false);
    s_fdc.wrPending = 1; s_fdc.wrSlot = slot; s_fdc.wrKey = key;
    fdcTrace(FT_FLUSH, key);
    return (true);
}

// Is this block part of a format still waiting for its cache slot?
static inline bool __not_in_flash_func(fdcFormatPending)(uint32_t key)
{
    for (uint8_t i = 0; i < s_fdc.fmtPending; i++)
        if (s_fdc.fmtKeys[i] == key)
            return (true);
    return (false);
}

// Claim a cache slot for a freshly formatted block (no read needed: the whole block is rewritten).
// False when the slot holds another block that is dirty - it must be flushed first.
static bool __not_in_flash_func(fdcClaimFormatted)(uint32_t key, uint8_t fill)
{
    uint32_t slot = fdcSlotOf(key);
    bool sameKey  = (s_fdc.tag[slot] & 0x03FFFFFFu) == key && (s_fdc.tag[slot] & 0x80000000u);
    if (!sameKey && (s_fdc.tag[slot] & 0x40000000u))
        return (false);
    if (s_fdc.rdPending && s_fdc.rdSlot == slot)
        return (false);                               // a fetch is landing there: let it finish.
    memset(fdcSlotPtr(slot), fill, 512);
    if (!(sameKey && (s_fdc.tag[slot] & 0x40000000u)))
        s_fdc.dirtyCount++;
    s_fdc.tag[slot]     = 0xC0000000u | key;
    s_fdc.dirtyMs[slot] = (uint32_t) (fdcNowUs() / 1000u);
    return (true);
}

// ---------------------------------------------------------------------------------------------------
// Media: shared sector cache access for both chips.
// ---------------------------------------------------------------------------------------------------
// Sector -> file offset -> 512-byte block in the cache. PENDING while fetching (or while the slot's
// dirty occupant is being flushed); the chip retries from its tick.
static int __not_in_flash_func(fdcSectorPtr)(uint8_t drive, uint8_t side, uint8_t track, uint8_t sec, uint8_t **ptr)
{
    uint8_t  unit; uint32_t ofs;
    if (s_fdc.remounting)
    {
        fdcDrain();                                   // the job's completion comes this way too.
        if (s_fdc.remounting)
            return (I8271_MEDIA_PENDING);             // the images are being (re)mounted on Core 0: wait, as for a cache miss.
    }
    if (!fdcLocate(drive, side, track, sec, &unit, &ofs))
        return (I8271_MEDIA_NOTFOUND);
    {
        const t_FdcGeo *g = &s_fdc.drv[drive].geo[unit & 1u];
        if (g->ram)                                   // RAM disc: the image itself, no cache, never pending.
        {
            s_fdc.hits++;
            *ptr = PSRAM_UNCACHED(&s_fdc.cpu->_PSRAM->RAM[g->ram + (ofs % g->ramBytes)]);
            return (I8271_MEDIA_READY);
        }
    }
    uint32_t key   = fdcKey(unit, ofs / 512u);
    uint32_t slot  = fdcSlotOf(key);
    fdcDrain();
    if (s_fdc.fmtPending && fdcFormatPending(key))
        return (I8271_MEDIA_PENDING);                 // being formatted: the tick claims it.
    if ((s_fdc.tag[slot] & 0x80000000u) && (s_fdc.tag[slot] & 0x03FFFFFFu) == key)
    {
        s_fdc.hits++;
        *ptr = fdcSlotPtr(slot) + (ofs & 511u);
        return (I8271_MEDIA_READY);
    }
    if (s_fdc.rdFailKey == (key | 0x80000000u))
    {
        s_fdc.rdFailKey = 0;                          // report once, then allow a retry.
        return (I8271_MEDIA_ERROR);
    }
    if (s_fdc.tag[slot] & 0x40000000u)
        return (I8271_MEDIA_PENDING);                 // dirty occupant: the tick flushes it first.
    if (!s_fdc.rdPending)
        fdcIssueRead(key, slot);
    return (I8271_MEDIA_PENDING);
}

static void __not_in_flash_func(fdcMarkDirty)(uint8_t drive, uint8_t side, uint8_t track, uint8_t sec)
{
    uint8_t  unit; uint32_t ofs;
    if (!fdcLocate(drive, side, track, sec, &unit, &ofs))
        return;
    if (s_fdc.drv[drive].geo[unit & 1u].ram)
    {
        s_fdc.drv[drive].ramDirty[unit & 1u] = 1;    // RAM disc: nothing to flush, remembered for the save.
        return;
    }
    uint32_t key  = fdcKey(unit, ofs / 512u);
    uint32_t slot = fdcSlotOf(key);
    if ((s_fdc.tag[slot] & 0x03FFFFFFu) != key || !(s_fdc.tag[slot] & 0x80000000u))
        return;                                       // cannot happen: the chip wrote into a mapped sector.
    if (!(s_fdc.tag[slot] & 0x40000000u))
        s_fdc.dirtyCount++;
    s_fdc.tag[slot]    |= 0x40000000u;
    s_fdc.dirtyMs[slot] = (uint32_t) (fdcNowUs() / 1000u);
}

// NMI edge on the emulated 6502 (always at an instruction boundary: the callers run from the device
// timer fire or the bus handler).
static inline void __not_in_flash_func(fdcNmi)(uint8_t tag)
{
    s_fdc.cpu->_M6502.nmiEdge = 1;
    s_fdc.nmis++;
    fdcTrace(FT_NMI, tag);
}

// ---------------------------------------------------------------------------------------------------
// 8271 media callbacks.
// ---------------------------------------------------------------------------------------------------
static bool __not_in_flash_func(mediaReady)(void *ctx, uint8_t drive)
{
    (void) ctx;
    return (drive < BBCFDC_DRIVES && s_fdc.drv[drive].type != IMG_NONE);
}

static bool __not_in_flash_func(mediaWriteProtected)(void *ctx, uint8_t drive)
{
    (void) ctx;
    return (drive < BBCFDC_DRIVES && s_fdc.drv[drive].writeProt);
}

static bool __not_in_flash_func(mediaGeometry)(void *ctx, uint8_t drive, uint8_t *sides, uint8_t *spt, uint8_t *sizeCode, uint8_t *tracks)
{
    (void) ctx;
    const t_FdcGeo *g = fdcSideGeo(drive, 0);
    if (g == NULL) g = fdcSideGeo(drive, 1);
    if (g == NULL || g->mfm)
        return (false);                               // the 8271 is FM only: a double-density image has no readable IDs.
    *sides = s_fdc.drv[drive].sides; *spt = g->spt; *sizeCode = 1; *tracks = g->tracks;
    return (true);
}

static int __not_in_flash_func(mediaSector)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec, bool forWrite, uint8_t **ptr)
{
    (void) ctx; (void) forWrite;
    const t_FdcGeo *g = fdcSideGeo(drive, side);
    if (g == NULL || g->mfm)
        return (I8271_MEDIA_NOTFOUND);                // FM-only chip: a double-density side has no readable IDs.
    return (fdcSectorPtr(drive, side, track, sec, ptr));
}

static void __not_in_flash_func(mediaDirty)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec)
{
    (void) ctx;
    fdcMarkDirty(drive, side, track, sec);
}

// Byte timer: the chip has the next data request / completion ready; it must appear one byte time
// later (64us at 125kbit/s FM = 128 cycles at 2MHz) - after the DFS's NMI handler has returned,
// never inside it (the chip's register access happens IN that handler; an immediate edge nested
// NMIs until the stack was gone), and with status and INT changing TOGETHER (a completion status
// visible before its NMI let the DFS main loop run ahead of the handler). The core's device timer
// counts emulated cycles and calls back at an instruction boundary.
#define FDC_BYTE_CYCLES 128u
static void __not_in_flash_func(mediaArm)(void *ctx)
{
    t_M6502CPU *cpu = (t_M6502CPU *) ctx;
    cpu->_M6502.devDelay = FDC_BYTE_CYCLES;
}

static void __not_in_flash_func(fdcDevTimer)(void *context)
{
    (void) context;
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
        wd177x_fire(&s_fdc.wd);                       // status + DRQ/INTRQ now, atomically.
    else
        i8271_fire(&s_fdc.chip);                      // status + INT now, atomically.
}

static void __not_in_flash_func(mediaSetInt)(void *ctx, bool level)
{
    (void) ctx;
    if (s_fdc.lineHook) { s_fdc.lineHook(s_fdc.lineCtx, BBCFDC_LINE_INT, level); if (level) s_fdc.nmis++; return; }
    if (level)
        fdcNmi(s_fdc.chip.status);
}

static uint64_t __not_in_flash_func(mediaNowUs)(void *ctx) { (void) ctx; return (fdcNowUs()); }

// ---------------------------------------------------------------------------------------------------
// WD1770 media callbacks.
// ---------------------------------------------------------------------------------------------------
static bool __not_in_flash_func(wdTrack)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t *spt, uint8_t *sizeCode,
                                         uint8_t *firstSec, uint8_t *mfm)
{
    (void) ctx;
    const t_FdcGeo *g = fdcSideGeo(drive, side);
    if (g == NULL || track >= g->tracks)
        return (false);
    *spt = g->spt; *sizeCode = 1; *firstSec = 0; *mfm = g->mfm;
    return (true);
}

static int __not_in_flash_func(wdSector)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec, bool forWrite, uint8_t **ptr)
{
    (void) ctx; (void) forWrite;
    return (fdcSectorPtr(drive, side, track, sec, ptr));   // same answer codes (READY/PENDING/NOTFOUND/ERROR).
}

// Write Track decoded: the track's sectors are rewritten with the fill byte. Only a layout the image
// can hold is accepted (same sector count and size); the whole track is a run of complete 512-byte
// blocks, so each is claimed in the cache outright (no read) - blocks whose slot is busy are finished
// from the fast tick, and read as PENDING meanwhile.
static bool __not_in_flash_func(wdFormat)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t count, const uint8_t *ids,
                                          uint8_t sizeCode, uint8_t fill, uint8_t mfm)
{
    (void) ctx; (void) ids;
    const t_FdcGeo *g = fdcSideGeo(drive, side);
    if (g == NULL || track >= g->tracks || count != g->spt || sizeCode != 1 || (mfm ? 1 : 0) != (g->mfm ? 1 : 0) ||
        s_fdc.drv[drive].writeProt || s_fdc.fmtPending)
    {
        s_fdc.fmtRefused = ((uint32_t) drive << 28) | ((uint32_t) side << 24) | ((uint32_t) track << 16) | ((uint32_t) count << 8) |
                           ((uint32_t) sizeCode << 4) | ((uint32_t) (mfm ? 1 : 0) << 1) | (g ? 1u : 0u);
        s_fdc.evFormatRefused = 1;
        return (false);
    }
    uint8_t unit; uint32_t ofs;
    if (!fdcLocate(drive, side, track, 0, &unit, &ofs))
        return (false);
    if (g->ram)                                       // RAM disc: the track is filled in place.
    {
        memset(PSRAM_UNCACHED(&s_fdc.cpu->_PSRAM->RAM[g->ram + (ofs % g->ramBytes)]), fill, (size_t) g->spt * FDC_SECTOR);
        s_fdc.drv[drive].ramDirty[unit & 1u] = 1;
        s_fdc.formats++;
        s_fdc.evFormat = 1;
        fdcTrace(FT_FORMAT, ((uint32_t) drive << 20) | ((uint32_t) side << 16) | ((uint32_t) track << 8) | count);
        return (true);
    }
    uint32_t blocks = ((uint32_t) g->spt * FDC_SECTOR) / 512u;
    uint8_t  pend   = 0;
    s_fdc.fmtFill = fill;
    for (uint32_t b = 0; b < blocks && b < 16u; b++)
    {
        uint32_t key = fdcKey(unit, ofs / 512u + b);
        if (!fdcClaimFormatted(key, fill))
            s_fdc.fmtKeys[pend++] = key;
    }
    s_fdc.fmtPending = pend;
    s_fdc.formats++;
    s_fdc.evFormat = 1;
    fdcTrace(FT_FORMAT, ((uint32_t) drive << 20) | ((uint32_t) side << 16) | ((uint32_t) track << 8) | count);
    return (true);
}

static void __not_in_flash_func(wdSetIntrq)(void *ctx, bool level)
{
    (void) ctx;
    if (s_fdc.lineHook) { s_fdc.lineHook(s_fdc.lineCtx, BBCFDC_LINE_INT, level); if (level) s_fdc.nmis++; return; }
    if (level)
        fdcNmi(0x80 | s_fdc.wd.status);
}

static void __not_in_flash_func(wdSetDrq)(void *ctx, bool level)
{
    (void) ctx;
    if (s_fdc.lineHook) { s_fdc.lineHook(s_fdc.lineCtx, BBCFDC_LINE_DRQ, level); if (level) s_fdc.nmis++; return; }
    if (level)
        fdcNmi(0x40 | s_fdc.wd.status);
}

// Byte timer in microseconds (FM 64 / MFM 32) -> emulated cycles at the 2MHz host clock.
static void __not_in_flash_func(wdArm)(void *ctx, uint16_t us)
{
    t_M6502CPU *cpu = (t_M6502CPU *) ctx;
    uint32_t cycles = (uint32_t) us * 2u;
    cpu->_M6502.devDelay = (t_Mc16) (cycles < 16u ? 16u : cycles);
}

// ---------------------------------------------------------------------------------------------------
// Register window overlays.
// ---------------------------------------------------------------------------------------------------
static uint8_t *__not_in_flash_func(bbcFdcFunc8271)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu;
    uint8_t reg = (uint8_t) (addr & 7);
    if (read)
        return ((uint8_t *)(uintptr_t) i8271_read(&s_fdc.chip, reg));
    i8271_write(&s_fdc.chip, reg, data);              // never passed to the bus (real 8271 fitted).
    return (NULL);
}

// The 1770 board latch: drive select, side, density, /reset - layout per board.
static void __not_in_flash_func(fdcLatchWrite)(uint8_t v)
{
    uint8_t prev = s_fdc.latch;
    s_fdc.latch  = v;
    fdcTrace(FT_LATCH, v);
    if (s_fdc.board == BBCFDC_BOARD_WATFORD)
    {
        wd177x_setDrive(&s_fdc.wd, (uint8_t) ((v >> 2) & 1));
        wd177x_setSide(&s_fdc.wd, (uint8_t) ((v >> 1) & 1));
        wd177x_setDensity(&s_fdc.wd, (uint8_t) ((v & 1) ^ 1));        // 1 = single density (DDFS 1.50 code).
        return;                                       // no reset line in this latch.
    }
    uint8_t drive = (v & 0x01) ? 0 : (v & 0x02) ? 1 : s_fdc.wd.drive;
    wd177x_setDrive(&s_fdc.wd, drive);
    if (s_fdc.board == BBCFDC_BOARD_MASTER)
    {
        wd177x_setSide(&s_fdc.wd, (uint8_t) ((v >> 4) & 1));
        wd177x_setDensity(&s_fdc.wd, (uint8_t) (((v >> 5) & 1) ^ 1));  // b5: 1 = single density.
    }
    else
    {
        wd177x_setSide(&s_fdc.wd, (uint8_t) ((v >> 2) & 1));
        wd177x_setDensity(&s_fdc.wd, (uint8_t) (((v >> 3) & 1) ^ 1));  // b3: 1 = single density.
    }
    // /RESET: asserted while the bit is low; the chip restarts when it rises.
    uint8_t rb = s_fdc.latchResetBit;
    if (rb && (!(v & rb) || (!(prev & rb) && (v & rb))))
        wd177x_reset(&s_fdc.wd);
}

static uint8_t *__not_in_flash_func(bbcFdcFunc1770)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu;
    bool isLatch = (s_fdc.board == BBCFDC_BOARD_MASTER) ? (addr < 0xFE28) : ((addr & 0x04) == 0);
    if (isLatch)
    {
        // The drive-control latch is WRITE-ONLY on every board: a read sees the floating data bus, which
        // on the BBC holds the address high byte ($FE). Acorn DFS 2.2x/ADFS 1.3x probe for the board by
        // reading it and requiring the drive-select bits non-zero - a stored-value readback of 0 makes
        // them conclude there is no controller and stay silent.
        if (read)
            return ((uint8_t *)(uintptr_t) 0xFE);
        fdcLatchWrite(data);                          // never passed to the bus (Video ULA / real 8271 there).
        return (NULL);
    }
    uint8_t reg = (uint8_t) (addr & 3);
    if (read)
        return ((uint8_t *)(uintptr_t) wd177x_read(&s_fdc.wd, reg));
    wd177x_write(&s_fdc.wd, reg, data);
    return (NULL);
}

// ---------------------------------------------------------------------------------------------------
// Fast tick: chip timing/pending media, response drain, deferred + urgent flushes, pending formats.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(BBCFDC_FastTick)(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_fdc.enable)
        return;
    if (s_fdc.rdPending || s_fdc.wrPending || s_fdc.remounting)
        fdcDrain();
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
        wd177x_tick(&s_fdc.wd);
    else
        i8271_tick(&s_fdc.chip);
    if (s_fdc.wrPending || s_fdc.remounting)        // remounting: the drive tables are Core 0's for the moment.
        return;
    // Pending format blocks: flush the slot's dirty occupant, then claim.
    if (s_fdc.fmtPending)
    {
        uint32_t key  = s_fdc.fmtKeys[0];
        if (fdcClaimFormatted(key, s_fdc.fmtFill))
        {
            for (uint8_t i = 1; i < s_fdc.fmtPending; i++) s_fdc.fmtKeys[i - 1] = s_fdc.fmtKeys[i];
            s_fdc.fmtPending--;
        }
        else if (!s_fdc.rdPending)
        {
            uint32_t slot = fdcSlotOf(key);
            if (s_fdc.tag[slot] & 0x40000000u)
                fdcIssueWrite(slot);
        }
        return;
    }
    if (s_fdc.dirtyCount == 0)
        return;
    // Urgent: the chip is waiting on a sector whose slot holds a dirty block of another sector.
    uint8_t  cd, cs, ct, cn; bool waiting;
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
    {
        waiting = (s_fdc.wd.phase != WD177X_PH_IDLE) && s_fdc.wd.waitingMedia;
        cd = s_fdc.wd.drive; cs = s_fdc.wd.side; ct = s_fdc.wd.headTrack[s_fdc.wd.drive];
        cn = (s_fdc.wd.phase == WD177X_PH_READTRACK) ? (uint8_t) (s_fdc.wd.firstSec + s_fdc.wd.rtSec) : s_fdc.wd.sector;
    }
    else
    {
        waiting = (s_fdc.chip.phase != I8271_PH_IDLE) && s_fdc.chip.sectorPtr == NULL;
        cd = s_fdc.chip.drive; cs = s_fdc.chip.side; ct = s_fdc.chip.track; cn = s_fdc.chip.sector;
    }
    if (waiting && !s_fdc.rdPending)
    {
        uint8_t unit; uint32_t ofs;
        if (fdcLocate(cd, cs, ct, cn, &unit, &ofs))
        {
            uint32_t key  = fdcKey(unit, ofs / 512u);
            uint32_t slot = fdcSlotOf(key);
            if ((s_fdc.tag[slot] & 0x40000000u) && (s_fdc.tag[slot] & 0x03FFFFFFu) != key)
            {
                fdcIssueWrite(slot);
                return;
            }
        }
    }
    // Deferred: a few slots per tick, blocks dirty longer than the settle time.
    uint32_t nowMs = (uint32_t) (fdcNowUs() / 1000u);
    for (int n = 0; n < 32; n++)
    {
        uint32_t slot = s_fdc.scanCursor;
        s_fdc.scanCursor = (slot + 1u) % FDC_SLOTS;
        if ((s_fdc.tag[slot] & 0x40000000u) && (nowMs - s_fdc.dirtyMs[slot]) >= FDC_FLUSH_SETTLE_MS)
        {
            fdcIssueWrite(slot);
            return;
        }
    }
}

// ---------------------------------------------------------------------------------------------------
// Images.
// ---------------------------------------------------------------------------------------------------
static uint8_t s_kinds[4];                            // config "type" per slot.
static const char *s_cfgFiles[4];
static char s_cfgStore[4][120];

// Size class of an image, probed on Core 0 by reading blocks at the geometry thresholds, ascending
// (there is no size query on the SD link): the first miss ends it, so a file costs one silent failed
// read. Returns the largest threshold the file reaches, 0 when unreadable.
static uint32_t fdcProbeSize(const char *file)
{
    static const uint32_t marks[] = {102400u, 163840u, 204800u, 327680u, 368640u, 409600u, 655360u, 737280u};
    static uint8_t probe[512] __attribute__((aligned(4)));
    if (!g_servicesReady)
    {
        s_fdc.needResolve = 1;                        // link not up yet (boot): defaults now, re-probe from the poll.
        return (0);
    }
    uint32_t size = 0;
    for (unsigned i = 0; i < sizeof(marks) / sizeof(marks[0]); i++)
    {
        if (ESP_probeSector(file, (int) (marks[i] - 512u), probe, 512) != 512)
            break;
        size = marks[i];
    }
    return (size);
}

// Does this kind need the file size to settle its geometry? (SSD/DSD/MMB/ADL are fixed.)
static inline bool fdcKindNeedsSize(uint8_t kind)
{
    return (kind == BBCFDC_KIND_AUTO || kind == BBCFDC_KIND_ADF || kind == BBCFDC_KIND_DDS || kind == BBCFDC_KIND_DDD);
}

// One file of a drive: "x.ssd", "x.dsd", "x.adf", "x.adl", "bundle.mmb:<disc>". 'kind' forces the
// image kind (archives name their files freely - ACORN3_A.BBC); AUTO = by extension and size.
// RAM disc: "ram:<size>[:<persist>]". The geometry follows the explicit kind, else the size class
// (160K = ADFS S, 320K = ADFS M, 640K = ADFS L [.adf persist = side after side, else interleaved],
// 200K = SSD, 400K = DSD, 360K/720K = DDFS 18-sector; anything else DFS by size). The region comes
// from the arena pool (reused when the slot is swapped back and forth), is formatted empty, then
// overwritten with the persist file when that exists.
static void fdcMountRam(t_FdcDrive *d, uint8_t fi, uint8_t kind, uint32_t bytes, const char *persist)
{
    t_FdcGeo *g = &d->geo[fi];
    const char *pext = persist[0] ? strrchr(persist, '.') : NULL;
    if (kind == BBCFDC_KIND_AUTO)
    {
        if      (bytes == 163840u || bytes == 327680u) kind = BBCFDC_KIND_ADF;
        else if (bytes == 655360u)                     kind = (pext && strcasecmp(pext, ".adf") == 0) ? BBCFDC_KIND_ADF : BBCFDC_KIND_ADL;
        else if (bytes == 368640u)                     kind = BBCFDC_KIND_DDS;
        else if (bytes == 737280u)                     kind = BBCFDC_KIND_DDD;
        else if (bytes >= 409600u)                     kind = BBCFDC_KIND_DSD;
        else                                           kind = BBCFDC_KIND_SSD;
    }
    g->tracks = 80; g->sidesInFile = 1; g->interleaved = 0; g->base = 0; g->spt = 10; g->mfm = 0;
    switch (kind)
    {
        case BBCFDC_KIND_DSD: g->type = IMG_DSD; g->sidesInFile = 2; g->interleaved = 1; break;
        case BBCFDC_KIND_ADF: g->type = IMG_ADF; g->spt = 16; g->mfm = 1;
                              if (bytes >= 655360u) { g->sidesInFile = 2; g->interleaved = 0; } else if (bytes <= 163840u) g->tracks = 40;
                              break;
        case BBCFDC_KIND_ADL: g->type = IMG_ADL; g->spt = 16; g->mfm = 1; g->sidesInFile = 2; g->interleaved = 1; break;
        case BBCFDC_KIND_DDS: g->type = IMG_DDS; g->spt = (bytes >= 368640u) ? 18 : 16; g->mfm = 1; break;
        case BBCFDC_KIND_DDD: g->type = IMG_DDD; g->spt = (bytes >= 737280u) ? 18 : 16; g->mfm = 1; g->sidesInFile = 2; g->interleaved = 1; break;
        default:              g->type = IMG_SSD; if (bytes <= 102400u) g->tracks = 40; break;
    }
    g->ramBytes = (uint32_t) g->tracks * g->spt * FDC_SECTOR * g->sidesInFile;
    // The arena keeps the owner POINTER (no RAM for copies): a literal, never a stack buffer - the map
    // once printed stack garbage here. The report shows the size itself.
    uint32_t at = PsramArena_PoolAlloc(g->ramBytes, "BBC-FDC RAM disc");
    if (at == PSRAM_ARENA_FAIL)
    {
        memset(g, 0, sizeof(*g));                     // no room: the slot stays empty (the arena said why).
        return;
    }
    g->ram = at;
    strncpy(d->persist[fi], persist, sizeof(d->persist[fi]) - 1);
    d->persist[fi][sizeof(d->persist[fi]) - 1] = '\0';
    uint8_t *img = PSRAM_UNCACHED(&s_fdc.cpu->_PSRAM->RAM[at]);
    memset(img, 0, g->ramBytes);
    char title[20];
    AcornDisc_RamTitle(persist, title, sizeof(title));
    if (g->mfm && (g->type == IMG_ADF || g->type == IMG_ADL))
        AcornDisc_BlankAdfs(img, g->ramBytes / FDC_SECTOR, title, 0, (uint32_t) (fdcNowUs() & 0xFFFFu));
    else
    {
        uint32_t perSide = (uint32_t) g->tracks * g->spt;
        AcornDisc_BlankDfs(img, perSide, title);
        if (g->sidesInFile == 2)                      // side 1's catalogue: interleaved = track 0 side 1 follows track 0 side 0.
            AcornDisc_BlankDfs(img + (g->interleaved ? (uint32_t) g->spt * FDC_SECTOR : perSide * FDC_SECTOR), perSide, title);
    }
    d->ramDirty[fi] = 0;
    if (persist[0])
    {
        if (!g_servicesReady)
        {
            s_fdc.needResolve = 1;                    // link not up yet (boot): the poll remounts and loads.
            return;
        }
        uint32_t size = 0; bool isDir = false;
        if (ESP_fileSize(persist, &size, &isDir) && !isDir && size > 0)
        {
            if (size > g->ramBytes) size = g->ramBytes;
            uint32_t pos = 0;
            while (pos < size)
            {
                uint32_t n = size - pos; if (n > 8192u) n = 8192u;   // one SD link burst (IPCF_MAX_PAYLOAD).
                if (ESP_readFileAt(persist, pos, img + pos, n) != (int) n) break;
                pos += n;
                watchdog_update();
            }
            s_fdc.evRamLoad = (pos == size) ? 1u : 2u; s_fdc.evRamBytes = pos; s_fdc.evRamFile = d->persist[fi];
        }
        else
        {
            s_fdc.evRamLoad = 3u; s_fdc.evRamFile = d->persist[fi];   // absent: the blank stays, the save creates it.
        }
    }
}

static void fdcMountFile(t_FdcDrive *d, uint8_t fi, const char *spec, uint8_t kind)
{
    t_FdcGeo *g = &d->geo[fi];
    memset(g, 0, sizeof(*g));
    strncpy(d->file[fi], spec, sizeof(d->file[fi]) - 1);
    {
        uint32_t ramBytes; char persist[112];
        if (AcornDisc_ParseRam(spec, &ramBytes, persist, sizeof(persist)))
        {
            fdcMountRam(d, fi, kind, ramBytes, persist);
            return;
        }
    }
    char *colon = strrchr(d->file[fi], ':');
    const char *ext = strrchr(d->file[fi], '.');
    bool mmbByExt = colon && colon > d->file[fi] && ext && ext < colon && strncasecmp(ext, ".mmb", 4) == 0;
    uint32_t disc = 0;
    if (kind == BBCFDC_KIND_MMB || (kind == BBCFDC_KIND_AUTO && mmbByExt))
    {
        if (colon && colon > d->file[fi] && (!ext || ext < colon)) { disc = (uint32_t) strtoul(colon + 1, NULL, 10); *colon = '\0'; }
        kind = BBCFDC_KIND_MMB;
    }
    // Size class (Core 0, synchronous): decides sides / sectors-per-track where the kind leaves it open.
    uint32_t size = fdcKindNeedsSize(kind) ? fdcProbeSize(d->file[fi]) : 0;
    if (kind == BBCFDC_KIND_AUTO)
    {
        if (ext && strcasecmp(ext, ".adl") == 0)                                  kind = BBCFDC_KIND_ADL;
        else if (ext && (strcasecmp(ext, ".adf") == 0 || strcasecmp(ext, ".adm") == 0 || strcasecmp(ext, ".ads") == 0))
                                                                                  kind = BBCFDC_KIND_ADF;
        else if (ext && strcasecmp(ext, ".dsd") == 0)                             kind = (size >= 655360u) ? BBCFDC_KIND_DDD : BBCFDC_KIND_DSD;
        else if (ext && strcasecmp(ext, ".ssd") == 0)                             kind = (size >= 327680u) ? BBCFDC_KIND_DDS : BBCFDC_KIND_SSD;
        else if (size >= 655360u)                                                 kind = BBCFDC_KIND_DDD;
        else if (size >= 409600u)                                                 kind = BBCFDC_KIND_DSD;
        else if (size >= 327680u)                                                 kind = BBCFDC_KIND_DDS;
        else                                                                      kind = BBCFDC_KIND_SSD;
    }
    g->tracks = 80; g->sidesInFile = 1; g->interleaved = 0; g->base = 0; g->spt = 10; g->mfm = 0;
    switch (kind)
    {
        case BBCFDC_KIND_MMB: g->type = IMG_MMB; g->base = MMB_HEADER + disc * MMB_DISC_BYTES; break;
        case BBCFDC_KIND_DSD: g->type = IMG_DSD; g->sidesInFile = 2; g->interleaved = 1; break;
        case BBCFDC_KIND_ADF:
            g->type = IMG_ADF; g->spt = 16; g->mfm = 1;
            if (size >= 655360u) { g->sidesInFile = 2; g->interleaved = 0; }      // L, side after side.
            else if (size > 0 && size <= 163840u) g->tracks = 40;                 // S.
            break;
        case BBCFDC_KIND_ADL: g->type = IMG_ADL; g->spt = 16; g->mfm = 1; g->sidesInFile = 2; g->interleaved = 1; break;
        case BBCFDC_KIND_DDS: g->type = IMG_DDS; g->spt = (size >= 368640u) ? 18 : 16; g->mfm = 1; break;
        case BBCFDC_KIND_DDD: g->type = IMG_DDD; g->spt = (size >= 737280u) ? 18 : 16; g->mfm = 1; g->sidesInFile = 2; g->interleaved = 1; break;
        default:              g->type = IMG_SSD; break;
    }
    memset(&d->rdMsg[fi], 0, sizeof(d->rdMsg[fi]));
    d->rdMsg[fi].type = MSG_READ_SECTOR; d->rdMsg[fi].context = &s_fdc;
    strncpy(d->rdMsg[fi].sectorOp.filename, d->file[fi], MAX_IC_FILENAME_LEN - 1);
    d->wrMsg[fi] = d->rdMsg[fi]; d->wrMsg[fi].type = MSG_WRITE_SECTOR;
}

// Mount a drive from its two slots: side A image (a / ka) and side B image (b / kb), either empty.
static void fdcMountSides(uint8_t drive, const char *a, uint8_t ka, const char *b, uint8_t kb)
{
    t_FdcDrive *d = &s_fdc.drv[drive];
    for (uint8_t fi = 0; fi < 2; fi++)                // a RAM disc going away hands its region back to the pool.
        if (d->geo[fi].ram) PsramArena_PoolFree(d->geo[fi].ram);
    memset(d, 0, sizeof(*d));
    d->sideFi[0] = d->sideFi[1] = FDC_NO_SIDE;
    bool haveA = a && a[0], haveB = b && b[0];
    if (!haveA && !haveB)
        return;                                       // empty drive (type IMG_NONE).
    snprintf(d->spec, sizeof(d->spec), "%s%s%s", haveA ? a : "", haveB ? "+" : "", haveB ? b : "");
    if (haveA)
    {
        fdcMountFile(d, 0, a, ka);
        d->sideFi[0] = 0; d->sideInFile[0] = 0;
        if (d->geo[0].sidesInFile == 2) { d->sideFi[1] = 0; d->sideInFile[1] = 1; }   // the file's own side 1...
    }
    if (haveB)
    {
        fdcMountFile(d, 1, b, kb);                    // ...unless the B slot holds an image: it IS side 1
        d->sideFi[1] = 1; d->sideInFile[1] = 0;       // (a two-sided file placed in B contributes its side 0).
    }
    d->sides = (d->sideFi[1] != FDC_NO_SIDE) ? 2 : 1;
    d->type  = (haveA && haveB) ? IMG_PAIR : haveA ? d->geo[0].type : d->geo[1].type;
}

static const char *fdcTypeName(uint8_t t)
{
    switch (t)
    {
        case IMG_SSD:  return ("SSD");
        case IMG_DSD:  return ("DSD");
        case IMG_MMB:  return ("MMB disc");
        case IMG_PAIR: return ("two side files");
        case IMG_ADF:  return ("ADFS");
        case IMG_ADL:  return ("ADFS L");
        case IMG_DDS:  return ("DD one side");
        case IMG_DDD:  return ("DD two sides");
        default:       return ("empty");
    }
}

// Geometry summary for reports: "10x256 FM, 80 tracks, 2 sides".
static const char *fdcGeoText(const t_FdcDrive *d, char *buf, size_t len)
{
    const t_FdcGeo *g = (d->sideFi[0] != FDC_NO_SIDE) ? &d->geo[d->sideFi[0]] : (d->sideFi[1] != FDC_NO_SIDE) ? &d->geo[d->sideFi[1]] : NULL;
    if (g == NULL) { buf[0] = '\0'; return (buf); }
    snprintf(buf, len, "%ux256 %s, %u tracks, %u side%s%s", g->spt, g->mfm ? "MFM" : "FM", g->tracks, d->sides, d->sides == 1 ? "" : "s",
             g->ram ? ", RAM disc" : "");
    return (buf);
}

uint8_t BBCFDC_RamCount(void)
{
    uint8_t n = 0;
    if (!s_fdc.enable) return (0);
    for (int i = 0; i < BBCFDC_DRIVES; i++)
        for (uint8_t fi = 0; fi < 2; fi++)
            if (s_fdc.drv[i].geo[fi].ram) n++;
    return (n);
}

int BBCFDC_RamSave(void)
{
    int n = 0;
    if (!s_fdc.enable) return (0);
    for (int i = 0; i < BBCFDC_DRIVES; i++)
        for (uint8_t fi = 0; fi < 2; fi++)
        {
            t_FdcDrive *d = &s_fdc.drv[i]; t_FdcGeo *g = &d->geo[fi];
            if (!g->ram || !d->persist[fi][0]) continue;
            if (!d->ramDirty[fi]) { debugf("BBC FDC: RAM disc drive %d side %c unchanged - '%s' not rewritten\n", i, fi ? 'B' : 'A', d->persist[fi]); continue; }
            watchdog_update();
            if (ESP_writeFile(d->persist[fi], PSRAM_UNCACHED(&s_fdc.cpu->_PSRAM->RAM[g->ram]), (int) g->ramBytes))
            {
                d->ramDirty[fi] = 0; n++;
                debugf("BBC FDC: RAM disc drive %d side %c saved to '%s' (%lu KB)\n", i, fi ? 'B' : 'A', d->persist[fi], (unsigned long) (g->ramBytes / 1024u));
            }
            else
                debugf("BBC FDC: RAM disc drive %d side %c - save to '%s' FAILED\n", i, fi ? 'B' : 'A', d->persist[fi]);
            watchdog_update();
        }
    return (n);
}

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
static void fdcApplyConfig(void)
{
    fdcMountSides(0, s_cfgFiles[0], s_kinds[0], s_cfgFiles[1], s_kinds[1]);
    fdcMountSides(1, s_cfgFiles[2], s_kinds[2], s_cfgFiles[3], s_kinds[3]);
}

// Core 0 job: the boot-time remount. The driver initialised before the SD link was up, so the image
// sizes (geometry) and the RAM disc persist files could not be read; this probes and loads them with
// the 6502 running - it used to run from the poll on the emulation core and froze the machine for
// the whole of it (12 s with a 400K RAM disc). Sector lookups answer PENDING meanwhile.
static void fdcResolveJob(void *ctx)
{
    (void) ctx;
    fdcApplyConfig();
}

// INF payload name hook: web-GUI slot (0 = d0 A, 1 = d1 A, 2 = d0 B, 3 = d1 B) -> config slot
// (drive*2 + side). Core 0, called from ESP_sendVersionInfo.
static void fdcNameHook(int slot, char *buf, int len)
{
    int idx = ((slot & 1) * 2) + (slot >> 1);
    strncpy(buf, s_cfgStore[idx], len - 1);
    buf[len - 1] = '\0';
}

void BBCFDC_SetChip(uint8_t chip, uint8_t board)
{
    s_fdc.chipType = (chip == BBCFDC_CHIP_1770) ? BBCFDC_CHIP_1770 : BBCFDC_CHIP_8271;
    s_fdc.board    = (board == BBCFDC_BOARD_MASTER || board == BBCFDC_BOARD_WATFORD) ? board : BBCFDC_BOARD_ACORN;
}

void BBCFDC_SetConfig(uint8_t enable, const char *d0a, const char *d0b, const char *d1a, const char *d1b)
{
    const char *in[4] = {d0a, d0b, d1a, d1b};
    s_fdc.enable = enable;
    for (int i = 0; i < 4; i++)
    {
        strncpy(s_cfgStore[i], in[i] ? in[i] : "", sizeof(s_cfgStore[i]) - 1);
        s_cfgStore[i][sizeof(s_cfgStore[i]) - 1] = '\0';
        s_cfgFiles[i] = s_cfgStore[i];
        s_kinds[i] = BBCFDC_KIND_AUTO;
    }
    // Mounting (size probes over the SD link) happens in BBCFDC_Init, once the services are up.
}

void BBCFDC_SetConfigKinds(const uint8_t kinds[4])
{
    for (int i = 0; i < 4; i++)
        s_kinds[i] = (uint8_t) (kinds[i] <= BBCFDC_KIND_MAX ? kinds[i] : BBCFDC_KIND_AUTO);
}

void BBCFDC_SetSpeed(uint8_t speed) { s_fdc.speed = speed ? 1 : 0; }

uint8_t BBCFDC_Enabled(void) { return (s_fdc.enable); }
uint8_t BBCFDC_MasterFdc(void) { return (s_fdc.enable && s_fdc.chipType == BBCFDC_CHIP_1770 && s_fdc.board == BBCFDC_BOARD_MASTER); }

void BBCFDC_Remap(t_M6502CPU *cpu)
{
    if (!s_fdc.enable)
        return;
    if (((cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFE00;
        for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = s_fdc.winBase; a <= s_fdc.winEnd; a++)
    {
        cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, (s_fdc.chipType == BBCFDC_CHIP_1770) ? bbcFdcFunc1770 : bbcFdcFunc8271);
    }
    g_qBufLen = 0;
}

void BBCFDC_Init(t_M6502CPU *cpu)
{
    if (!s_fdc.enable)
        return;
    s_fdc.cpu = cpu;
    fdcApplyConfig();                                 // mounts (probes image sizes over the SD link).
    // 8271 media.
    s_fdc.media.ctx            = cpu;
    s_fdc.media.ready          = mediaReady;
    s_fdc.media.writeProtected = mediaWriteProtected;
    s_fdc.media.geometry       = mediaGeometry;
    s_fdc.media.sector         = mediaSector;
    s_fdc.media.dirty          = mediaDirty;
    s_fdc.media.setInt         = mediaSetInt;
    s_fdc.media.nowUs          = mediaNowUs;
    s_fdc.media.arm            = mediaArm;
    // 1770 media.
    s_fdc.wdMedia.ctx            = cpu;
    s_fdc.wdMedia.ready          = mediaReady;
    s_fdc.wdMedia.writeProtected = mediaWriteProtected;
    s_fdc.wdMedia.track          = wdTrack;
    s_fdc.wdMedia.sector         = wdSector;
    s_fdc.wdMedia.dirty          = mediaDirty;
    s_fdc.wdMedia.format         = wdFormat;
    s_fdc.wdMedia.setIntrq       = wdSetIntrq;
    s_fdc.wdMedia.setDrq         = wdSetDrq;
    s_fdc.wdMedia.nowUs          = mediaNowUs;
    s_fdc.wdMedia.arm            = wdArm;
    cpu->_M6502.devTimer         = fdcDevTimer;
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
    {
        wd177x_init(&s_fdc.wd, &s_fdc.wdMedia, WD177X_1770, s_fdc.speed);
        if (s_fdc.board == BBCFDC_BOARD_MASTER)
        {
            s_fdc.winBase       = 0xFE24;
            s_fdc.winEnd        = 0xFE2F;
            s_fdc.latchResetBit = 0x04;
        }
        else
        {
            s_fdc.winBase       = 0xFE80;
            s_fdc.winEnd        = 0xFE9F;
            s_fdc.latchResetBit = (s_fdc.board == BBCFDC_BOARD_ACORN) ? 0x20 : 0x00;
        }
        s_fdc.latch = 0;
    }
    else
    {
        i8271_init(&s_fdc.chip, &s_fdc.media, 5, s_fdc.speed);   // BBC: side select = DCO bit 5.
        s_fdc.winBase = 0xFE80; s_fdc.winEnd = 0xFE9F;
    }
    {
        uint32_t at = PsramArena_Alloc(FDC_CACHE_MAX, "BBC-FDC block cache");
        if (at == PSRAM_ARENA_FAIL)
        {
            debugf("BBC FDC: no PSRAM for the block cache - interface disabled\n");
            s_fdc.enable = 0;
            return;
        }
        s_fdcCacheBase = at;
        uint32_t tr = PsramArena_Alloc(FDC_TRACE_N * sizeof(uint32_t), "BBC-FDC trace ring");
        s_fdc.trace = (tr == PSRAM_ARENA_FAIL) ? NULL : (uint32_t *) PSRAM_UNCACHED(&cpu->_PSRAM->RAM[tr]);
    }
    memset(s_fdc.tag, 0, sizeof(s_fdc.tag));
    s_fdc.dirtyCount = 0; s_fdc.rdPending = 0; s_fdc.wrPending = 0; s_fdc.rdFailKey = 0; s_fdc.fmtPending = 0;
    cpu->floppyDriveCount = BBCFDC_DRIVES;        // INF payload: the web GUI shows the Floppy menu...
    cpu->floppySides      = 2;                    // ...with Side A / Side B slots per drive.
    g_floppyNameHook      = fdcNameHook;          // ...showing the mounted image names.
    if (!s_fdc.deviceMode)
    {
        g_m6502NmiPhysMask = 1;                   // the virtual controller owns /NMI: the real chip's line is noise.
        BBCFDC_Remap(cpu);                        // device mode: the framework decodes the registers, pins select drives.
    }
    s_fdc.evInit = 1;
}

void BBCFDC_DeviceAttach(void (*lineHook)(void *ctx, uint8_t line, bool level), void *ctx)
{
    s_fdc.deviceMode = 1;
    s_fdc.lineHook   = lineHook;
    s_fdc.lineCtx    = ctx;
}

uint8_t BBCFDC_DeviceMode(void) { return (s_fdc.deviceMode); }

uint8_t __not_in_flash_func(BBCFDC_DeviceAccess)(t_M6502CPU *cpu, bool read, uint8_t reg, uint8_t data)
{
    (void) cpu;
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
    {
        if (read) return (wd177x_read(&s_fdc.wd, (uint8_t) (reg & 3)));
        wd177x_write(&s_fdc.wd, (uint8_t) (reg & 3), data);
        return (0);
    }
    if (read) return (i8271_read(&s_fdc.chip, (uint8_t) (reg & 7)));
    i8271_write(&s_fdc.chip, (uint8_t) (reg & 7), data);
    return (0);
}

// Device mode drive control, from the netlist pins: the real board's latch, as wires.
void __not_in_flash_func(BBCFDC_DeviceSelect)(uint8_t drive, uint8_t side, uint8_t mfm, uint8_t resetAsserted)
{
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
    {
        wd177x_setDrive(&s_fdc.wd, (uint8_t) (drive & 1));
        wd177x_setSide(&s_fdc.wd, (uint8_t) (side & 1));
        wd177x_setDensity(&s_fdc.wd, (uint8_t) (mfm & 1));
        if (resetAsserted && !s_fdc.devReset) wd177x_reset(&s_fdc.wd);   // /RESET going active restarts the chip.
    }
    else if (resetAsserted && !s_fdc.devReset)
        i8271_reset(&s_fdc.chip);
    s_fdc.devReset = resetAsserted;
}

// Host reset (BREAK): the controller's reset pin is on /RES, so the chip forgets any command in
// flight (a byte waiting across a BREAK would otherwise be served to the freshly booted DFS as the
// first byte of its first read). The cache and the mounted images are untouched.
void BBCFDC_HostReset(t_M6502CPU *cpu)
{
    if (!s_fdc.enable)
        return;
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
    {
        wd177x_reset(&s_fdc.wd);
        s_fdc.latch = 0;
    }
    else
    {
        i8271_reset(&s_fdc.chip);
        s_fdc.chip.curTrack[0] = 0; s_fdc.chip.curTrack[1] = 0;
    }
    cpu->_M6502.devDelay = 0;
    s_fdc.evReset = 1;
}

// Core 0, 6502 held: flush the outgoing image's dirty blocks synchronously, drop its cache, then
// update that drive's side slot (A or B) and kind and remount the drive.
void BBCFDC_ChangeDisk(t_M6502CPU *cpu, int drive, const char *file, int side, uint8_t kind)
{
    (void) cpu;
    if (!s_fdc.enable || drive < 0 || drive >= BBCFDC_DRIVES)
        return;
    t_FdcDrive *d = &s_fdc.drv[drive];
    for (uint32_t slot = 0; slot < FDC_SLOTS; slot++)
    {
        uint8_t unit = (uint8_t) ((s_fdc.tag[slot] >> 24) & 3u);
        if (!(s_fdc.tag[slot] & 0x80000000u) || (unit >> 1) != (uint8_t) drive)
            continue;
        if ((s_fdc.tag[slot] & 0x40000000u) && d->type != IMG_NONE)
        {
            uint32_t block = s_fdc.tag[slot] & 0x00FFFFFFu;
            if (!ESP_writeSector(d->file[unit & 1], (int) (block * 512u), fdcSlotPtr(slot), 512))
                debugf("BBC FDC: drive %d flush of block %lu failed\n", drive, (unsigned long) block);
            if (s_fdc.dirtyCount) s_fdc.dirtyCount--;
        }
        s_fdc.tag[slot] = 0;
    }
    s_fdc.fmtPending = 0;
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
    {
        if (s_fdc.wd.drive == drive && s_fdc.wd.phase != WD177X_PH_IDLE)
            wd177x_reset(&s_fdc.wd);                  // a command mid-flight on this drive is abandoned.
        s_fdc.wd.headTrack[drive] = 0;
    }
    else
    {
        if (s_fdc.chip.drive == drive && s_fdc.chip.phase != I8271_PH_IDLE)
            i8271_reset(&s_fdc.chip);
        s_fdc.chip.curTrack[drive] = 0;
    }
    {
        int slot = drive * 2 + (side ? 1 : 0);
        strncpy(s_cfgStore[slot], file ? file : "", sizeof(s_cfgStore[slot]) - 1);
        s_cfgStore[slot][sizeof(s_cfgStore[slot]) - 1] = '\0';
        s_cfgFiles[slot] = s_cfgStore[slot];
        s_kinds[slot] = (uint8_t) (kind <= BBCFDC_KIND_MAX ? kind : BBCFDC_KIND_AUTO);
        fdcMountSides((uint8_t) drive, s_cfgFiles[drive * 2], s_kinds[drive * 2], s_cfgFiles[drive * 2 + 1], s_kinds[drive * 2 + 1]);
    }
    char gt[64];
    debugf("BBC FDC: drive %d side %c <- %s%s%s (drive now %s%s%s)\n", drive, side ? 'B' : 'A',
           (file && file[0]) ? "'" : "", (file && file[0]) ? file : "(empty)", (file && file[0]) ? "'" : "",
           d->type == IMG_NONE ? "empty" : d->spec, d->type == IMG_NONE ? "" : "; ", d->type == IMG_NONE ? "" : fdcGeoText(d, gt, sizeof(gt)));
}

// ---------------------------------------------------------------------------------------------------
// Reporting (Core 0 / top-level stack).
// ---------------------------------------------------------------------------------------------------
static void fdcReportDrives(const char *prefix)
{
    char gt[64];
    for (int i = 0; i < BBCFDC_DRIVES; i++)
    {
        if (s_fdc.drv[i].type == IMG_NONE)
            debugf("%s drive %d = (empty)\n", prefix, i);
        else
            debugf("%s drive %d = '%s' (%s: %s)\n", prefix, i, s_fdc.drv[i].spec, fdcTypeName(s_fdc.drv[i].type),
                   fdcGeoText(&s_fdc.drv[i], gt, sizeof(gt)));
    }
}

void BBCFDC_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    bool chipIdle = (s_fdc.chipType == BBCFDC_CHIP_1770) ? (s_fdc.wd.phase == WD177X_PH_IDLE) : (s_fdc.chip.phase == I8271_PH_IDLE);
    if (s_fdc.needResolve && g_servicesReady && !s_fdc.evInit && chipIdle && !s_fdc.remounting)
    {
        // Boot-time mounts could not probe the image sizes (the SD link comes up after the driver
        // init): remount with the sizes known - on Core 0 (fdcResolveJob), the 6502 keeps running.
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &s_fdc;
        msg.jobOp.fn  = fdcResolveJob;
        msg.jobOp.ctx = &s_fdc;
        s_fdc.remounting = 1;                         // before the post: the tick sees it first.
        if (queue_try_add(&s_fdc.cpu->requestQueue, &msg))
            s_fdc.needResolve = 0;
        else
            s_fdc.remounting = 0;                     // queue full: next poll.
    }
    if (s_fdc.evResolved)
    {
        s_fdc.evResolved = 0;
        if (s_fdc.needResolve == 0)
        {
            debugf("BBC FDC: image geometry resolved\n");
            fdcReportDrives("BBC FDC:");
        }
    }
    if (s_fdc.evRamLoad)
    {
        uint8_t ev = s_fdc.evRamLoad; s_fdc.evRamLoad = 0;
        if (ev == 1)      debugf("BBC FDC: RAM disc loaded from '%s' (%lu bytes)\n", s_fdc.evRamFile, (unsigned long) s_fdc.evRamBytes);
        else if (ev == 2) debugf("BBC FDC: RAM disc load from '%s' stopped after %lu bytes - the rest is blank\n", s_fdc.evRamFile, (unsigned long) s_fdc.evRamBytes);
        else              debugf("BBC FDC: RAM disc persist file '%s' not found - formatted empty; a save creates it\n", s_fdc.evRamFile);
    }
    if (s_fdc.evInit)
    {
        s_fdc.evInit = 0;
        if (s_fdc.deviceMode)
            debugf("BBC FDC: virtual %s as a catalogue device (registers decoded by the device framework, drive lines are pins; %s timing), %lu-block cache\n",
                   s_fdc.chipType == BBCFDC_CHIP_1770 ? "WD1770" : "8271", s_fdc.speed ? "mechanical" : "unthrottled", (unsigned long) FDC_SLOTS);
        else if (s_fdc.chipType == BBCFDC_CHIP_1770)
            debugf("BBC FDC: virtual WD1770 (%s board: latch $%04X, registers $%04X-$%04X; %s timing), %lu-block cache - physical /NMI edges masked\n",
                   s_fdc.board == BBCFDC_BOARD_MASTER ? "Master 128" : s_fdc.board == BBCFDC_BOARD_WATFORD ? "Watford Model B" : "Acorn Model B", s_fdc.winBase,
                   s_fdc.board == BBCFDC_BOARD_MASTER ? 0xFE28 : 0xFE84, s_fdc.board == BBCFDC_BOARD_MASTER ? 0xFE2B : 0xFE87,
                   s_fdc.speed ? "mechanical" : "unthrottled", (unsigned long) FDC_SLOTS);
        else
            debugf("BBC FDC: virtual 8271 at $FE80 (%s timing), %lu-block cache - physical /NMI edges masked\n",
                   s_fdc.speed ? "mechanical" : "unthrottled", (unsigned long) FDC_SLOTS);
        fdcReportDrives("BBC FDC:");
    }
    if (s_fdc.evReset)
    {
        s_fdc.evReset = 0;
        debugf("BBC FDC: %s reset by the host\n", s_fdc.chipType == BBCFDC_CHIP_1770 ? "1770" : "8271");
    }
    if (s_fdc.evFormatRefused)
    {
        s_fdc.evFormatRefused = 0;
        uint32_t r = s_fdc.fmtRefused;
        const t_FdcGeo *g = fdcSideGeo((uint8_t) (r >> 28), (uint8_t) ((r >> 24) & 1));
        debugf("BBC FDC: Write Track REFUSED - drive %lu side %lu track %lu: %lu sectors of size code %lu in %s; image holds %u x 256 %s, %u tracks%s\n",
               (unsigned long) (r >> 28), (unsigned long) ((r >> 24) & 1), (unsigned long) ((r >> 16) & 0xFF), (unsigned long) ((r >> 8) & 0xFF),
               (unsigned long) ((r >> 4) & 0xF), (r & 2) ? "MFM" : "FM", g ? g->spt : 0, g ? (g->mfm ? "MFM" : "FM") : "-", g ? g->tracks : 0,
               (r & 1) ? "" : " (no image on that side)");
    }
    if (s_fdc.evFormat)
    {
        s_fdc.evFormat = 0;
        debugf("BBC FDC: track formatted (drive %u side %u track %u, fill $%02X) - %lu tracks so far\n",
               s_fdc.wd.drive, s_fdc.wd.side, s_fdc.wd.headTrack[s_fdc.wd.drive], s_fdc.fmtFill, (unsigned long) s_fdc.formats);
    }
    if (s_fdc.evReadErr)
    {
        s_fdc.evReadErr = 0;
        debugf("BBC FDC: block read failed - drive %u offset %lu ('%s' present and long enough?)\n",
               (unsigned) (((s_fdc.rdKey >> 24) & 3u) >> 1), (unsigned long) ((s_fdc.rdKey & 0x00FFFFFFu) * 512u),
               s_fdc.drv[((s_fdc.rdKey >> 24) & 3u) >> 1].file[(s_fdc.rdKey >> 24) & 1u]);
    }
    if (s_fdc.evWriteErr)
    {
        s_fdc.evWriteErr = 0;
        debugf("BBC FDC: block write failed - drive %u offset %lu\n",
               (unsigned) (((s_fdc.wrKey >> 24) & 3u) >> 1), (unsigned long) ((s_fdc.wrKey & 0x00FFFFFFu) * 512u));
    }
    if (s_fdc.trace_on)
    {
        char line[100]; int ll = 0; int n = 0;
        if (s_fdc.chipType == BBCFDC_CHIP_1770)
        {
            t_WD177x *c = &s_fdc.wd;
            uint16_t h = c->trHead;
            if ((uint16_t) (h - c->trTail) > 256) c->trTail = (uint16_t) (h - 256);
            while (c->trTail != h && n < 48)
            {
                uint32_t e = c->trace[c->trTail & 255]; c->trTail++;
                uint8_t kind = (uint8_t) (e >> 24), a = (uint8_t) (e >> 16); uint16_t b = (uint16_t) e;
                switch (kind)
                {
                    case WD177X_TR_CMD:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " CMD%02X(t%02X s%02X)", a, b >> 8, b & 0xFF); break;
                    case WD177X_TR_STATUS:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, b ? " st?%02X" : " st=%02X", a); break;
                    case WD177X_TR_REG_WR:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %c=%02X",
                                                           a == 1 ? 'T' : a == 2 ? 'S' : 'D', b & 0xFF); break;
                    case WD177X_TR_DATA_RD: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " r%02X", a); break;
                    case WD177X_TR_DATA_WR: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " w%02X", a); break;
                    case WD177X_TR_INTRQ:   ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " INTRQ%u(%02X)", a, b); break;
                    case WD177X_TR_DRQ:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " DRQ%u", a); break;
                    case WD177X_TR_PHASE:   ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " [%s]", wd177x_phaseName(a)); break;
                    case WD177X_TR_ERR:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " ERR=%02X/%02X", a, b & 0xFF); break;
                    case WD177X_TR_SEL:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %s=%u", a == 0 ? "drv" : a == 1 ? "side" : "mfm", b); break;
                    default: break;
                }
                if (ll > 80) { debugf("FDC:%s\n", line); ll = 0; line[0] = '\0'; }
                n++;
            }
        }
        else
        {
            t_I8271 *c = &s_fdc.chip;
            uint16_t h = c->trHead;
            if ((uint16_t) (h - c->trTail) > 256) c->trTail = (uint16_t) (h - 256);
            while (c->trTail != h && n < 48)
            {
                uint32_t e = c->trace[c->trTail & 255]; c->trTail++;
                uint8_t kind = (uint8_t) (e >> 24), a = (uint8_t) (e >> 16); uint16_t b = (uint16_t) e;
                switch (kind)
                {
                    case I8271_TR_CMD:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " CMD%02X", a); break;
                    case I8271_TR_PARAM:   ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " p%u=%02X", b, a); break;
                    case I8271_TR_RESULT:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " RES=%02X", a); break;
                    case I8271_TR_STATUS:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " st:%02X", a); break;
                    case I8271_TR_DATA_RD: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " r%02X", a); break;
                    case I8271_TR_DATA_WR: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " w%02X", a); break;
                    case I8271_TR_INT:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " INT%u(%02X)", a, b); break;
                    case I8271_TR_PHASE:   ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " [%s]", i8271_phaseName(a)); break;
                    case I8271_TR_ERR:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " ERR=%02X", a); break;
                    default: break;
                }
                if (ll > 80) { debugf("FDC:%s\n", line); ll = 0; line[0] = '\0'; }
                n++;
            }
        }
        if (ll > 0) debugf("FDC:%s\n", line);
        uint16_t h = s_fdc.trHead;
        if ((uint16_t) (h - s_fdc.trTail) > FDC_TRACE_N) s_fdc.trTail = (uint16_t) (h - FDC_TRACE_N);
        n = 0; ll = 0;
        while (s_fdc.trTail != h && n < 32)
        {
            uint32_t e = s_fdc.trace[s_fdc.trTail & (FDC_TRACE_N - 1)]; s_fdc.trTail++;
            static const char *kn[] = {"?", "FETCH", "FLUSH", "RDONE", "WDONE", "NMI", "LATCH", "FORMAT"};
            uint8_t kind = (uint8_t) (e >> 24);
            ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %s:%lX", kn[kind < 8 ? kind : 0], (unsigned long) (e & 0x00FFFFFFu));
            if (ll > 80) { debugf("FDC-IO:%s\n", line); ll = 0; line[0] = '\0'; }
            n++;
        }
        if (ll > 0) debugf("FDC-IO:%s\n", line);
    }
}

void BBCFDC_DbgStatus(void)
{
    if (!s_fdc.enable)
    {
        debugf("BBC FDC: interface not enabled\n");
        return;
    }
    fdcReportDrives("BBC FDC:");
    if (s_fdc.chipType == BBCFDC_CHIP_1770)
    {
        t_WD177x *c = &s_fdc.wd;
        debugf("BBC FDC: WD1770 (%s board) %s, status=%02X track=%02X sector=%02X data=%02X cmd=%02X, latch=%02X -> drive %u side %u %s, "
               "heads %u/%u, motor %s; %lu commands, %lu INTRQ, %lu DRQ, %lu NMIs, %lu errors, %lu formats\n",
               s_fdc.board == BBCFDC_BOARD_MASTER ? "Master" : s_fdc.board == BBCFDC_BOARD_WATFORD ? "Watford" : "Acorn",
               wd177x_phaseName(c->phase), c->status, c->track, c->sector, c->data, c->cmd,
               s_fdc.latch, c->drive, c->side, c->mfm ? "MFM" : "FM", c->headTrack[0], c->headTrack[1], c->motorOn ? "on" : "off",
               (unsigned long) c->cmdCount, (unsigned long) c->intrqs, (unsigned long) c->drqs, (unsigned long) s_fdc.nmis,
               (unsigned long) c->errors, (unsigned long) s_fdc.formats);
        debugf("BBC FDC: commands by type: restore %lu seek %lu step %lu/%lu/%lu read %lu/%lu write %lu/%lu readaddr %lu readtrack %lu "
               "writetrack %lu (completed %lu) forceint %lu; RNF %lu\n",
               (unsigned long) c->cmdHist[0], (unsigned long) c->cmdHist[1], (unsigned long) (c->cmdHist[2] + c->cmdHist[3]),
               (unsigned long) (c->cmdHist[4] + c->cmdHist[5]), (unsigned long) (c->cmdHist[6] + c->cmdHist[7]),
               (unsigned long) c->cmdHist[8], (unsigned long) c->cmdHist[9], (unsigned long) c->cmdHist[0xA], (unsigned long) c->cmdHist[0xB],
               (unsigned long) c->cmdHist[0xC], (unsigned long) c->cmdHist[0xE], (unsigned long) c->cmdHist[0xF], (unsigned long) c->formats,
               (unsigned long) c->cmdHist[0xD], (unsigned long) c->rnf);
    }
    else
    {
        t_I8271 *c = &s_fdc.chip;
        debugf("BBC FDC: 8271 %s, status=%02X result=%02X cmd=%02X drive %u side %u dco=%02X, heads %u/%u, %lu commands, %lu NMIs, %lu errors\n",
               i8271_phaseName(c->phase), c->status, c->result, c->cmd, c->drive, c->side, c->dco, c->curTrack[0], c->curTrack[1],
               (unsigned long) c->cmdCount, (unsigned long) s_fdc.nmis, (unsigned long) c->errors);
    }
    debugf("BBC FDC: cache %lu hits / %lu fetches, %lu dirty, %lu flushed, %lu I/O errors%s%s%s, %lu physical NMI edge(s) masked\n",
           (unsigned long) s_fdc.hits, (unsigned long) s_fdc.fetches, (unsigned long) s_fdc.dirtyCount,
           (unsigned long) s_fdc.flushes, (unsigned long) s_fdc.errors,
           s_fdc.rdPending ? " [read in flight]" : "", s_fdc.wrPending ? " [write in flight]" : "",
           s_fdc.fmtPending ? " [format pending]" : "", (unsigned long) g_m6502NmiMasked);
}

void BBCFDC_DbgTrace(int on)
{
    s_fdc.trace_on = (uint8_t) (on != 0);
    s_fdc.chip.trace_on = s_fdc.trace_on;
    s_fdc.wd.trace_on   = s_fdc.trace_on;
    s_fdc.trTail = s_fdc.trHead;
    s_fdc.chip.trTail = s_fdc.chip.trHead;
    s_fdc.wd.trTail   = s_fdc.wd.trHead;
    debugf("BBC FDC: trace %s\n", on ? "ON (chip events; FDC-IO fetch/flush/NMI/latch/format)" : "off");
}
