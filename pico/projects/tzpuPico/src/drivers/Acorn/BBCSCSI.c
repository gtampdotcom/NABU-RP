/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCSCSI.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual Acorn SCSI host adapter on the 1 MHz bus (FRED $FC40-
//                  $FC43) with up to four Winchester images on the SD card, as ADFS 1.30 (Model B,
//                  1770) and ADFS 1.50 (Master) drive them: drives :0-:3 are SCSI LUNs 0-3 of one
//                  target. The images are BeebEm's scsiN.dat convention - raw 256-byte sectors - with
//                  an optional 22-byte .dsc of mode-select parameters beside each; without a .dsc the
//                  geometry is synthesised from the file size. A .adl-named hard disc image from the
//                  archives (20MbHDD.adl etc.) is the same thing.
//
//                  Register model: $FC40 = the data bus (write: latch a byte onto it, read: the bus, or the
//                  latch when the target drives nothing - the ADFS presence test writes $5A/$A5 and reads
//                  them back); $FC41 = status (b7 C/D, b6 I/O, b5 REQ, b4 interrupt flag, b1 BSY, b0 MSG);
//                  $FC42 write = assert SEL (the latched byte is the target ID); $FC43 write = interrupt
//                  enable (b0). Phases: bus free -> selection -> command (6- or 10-byte CDB) -> data in/
//                  out -> status -> message -> bus free, as the Acorn host adapter sequences them. REQ
//                  is the only timing the ADFS driver watches: it polls $FC41 before every data byte,
//                  so a sector not yet in the cache simply holds REQ low until Core 0 has fetched it -
//                  the ROM waits as it would for a real seek. Commands: Test Unit Ready, Request
//                  Sense, Format Unit, Read(6), Write(6), Seek, Translate, Mode Select, Mode Sense,
//                  Start/Stop, Verify.
//
//                  Storage: a PSRAM block cache (512-byte blocks = two ADFS sectors = one SD sector,
//                  direct-mapped, write-back with a settle delay, from the PSRAM arena) filled and
//                  flushed by Core 0 through the intercore sector messages, exactly as BBCFDC; Format
//                  Unit, the .dsc store and the image sizing are Core 0 jobs (MSG_CORE0_JOB). Nothing
//                  here blocks Core 1.
//
//                  Second front end ("chip": "ide"): the 8-bit IDE interface of J.G. Harston's BBC IDE
//                  board and RetroClinic's CompactFlash kits - the ATA task file at $FC40-$FC47 (data,
//                  error/features, sector count, sector number, cylinder low/high, drive/head, status/
//                  command; $FC48-$FC4F alias it, A3 is not decoded) as ADFS 1.33/1.53 IDE and JGH's
//                  HDInit drive it: CHS with the geometry the ROM programs (Initialize Device
//                  Parameters, 4 heads x 64 sectors), one 256-byte ADFS sector per IDE sector (the
//                  8-bit path carries the low byte of each word), ADFS drives :0/:1 on device 0 and
//                  :2/:3 on device 1 with the drive's low bit in cylinder bit 13 - the same images and
//                  cache behind it. Commands: Read/Write Sectors, Read Verify, Identify, Initialize
//                  Device Parameters, Set Features, Recalibrate, Seek, Flush, NOP; the rest abort.
// Credits:         Register and command behaviour after the Acorn SCSI host adapter / Adaptec ACB-4000
//                  and BeebEm's hard disc emulation (the scsiN.dat/.dsc convention).
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
// Public License for more details.
//
// You should have received a copy of the GNU General Public License along with this program. If not,
// see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "drivers/Acorn/BBCSCSI.h"
#include "drivers/Acorn/AcornDisc.h"
#include "psramArena.h"

extern volatile uint8_t g_servicesReady;              // M6502CPU.c: Core 0 services (ESP/SD link) are up.

#define SCSI_SECTOR          256u
#define SCSI_BLOCK           512u                     // cache block: two ADFS sectors, one SD sector.
#define SCSI_SLOTS_MAX       1024u                    // 512 KB of cache at most (the tag arrays are sized for it).
#define SCSI_CACHE_DEF_KB    128u
#define SCSI_CACHE_MIN_KB    64u
#define SCSI_FLUSH_SETTLE_MS 300u
#define SCSI_TRACE_N         256
#define SCSI_DSC_LEN         22u
#define SCSI_FMT_SECTORS     8u                       // Format Unit zero-fill burst (4 KB per SPI transaction).
#define SCSI_FMT_CHUNK       (128u * 1024u)           // Format Unit: bytes zeroed per Core 0 job - between chunks Core 0 serves the other drivers.
#define SCSI_LBA_MAX         0x200000u                // Read/Write(6) carry a 21-bit LBA: 512 MB of 256-byte sectors.

// IDE front end: status and error register bits (ATA).
#define IDE_ST_ERR  0x01
#define IDE_ST_DRQ  0x08
#define IDE_ST_DSC  0x10
#define IDE_ST_DRDY 0x40
#define IDE_ST_BSY  0x80
#define IDE_ER_AMNF 0x01
#define IDE_ER_ABRT 0x04
#define IDE_ER_IDNF 0x10
#define IDE_ER_UNC  0x40

// $FC41 status bits.
#define ST_MSG 0x01
#define ST_BSY 0x02
#define ST_IRQ 0x10
#define ST_REQ 0x20
#define ST_IO  0x40
#define ST_CD  0x80

// Phases. PH_BUSY: a Core 0 job (Format Unit, .dsc store) is running for the current command - BSY
// stays up, REQ stays down, the status phase follows its completion.
enum { PH_BUSFREE = 0, PH_COMMAND, PH_DATAIN, PH_DATAOUT, PH_STATUS, PH_MESSAGE, PH_BUSY };

// Request Sense byte 0 (the ADFS "Disc error NN" number).
#define SENSE_NONE     0x00
#define SENSE_NOTREADY 0x04
#define SENSE_DATAERR  0x11
#define SENSE_WRPROT   0x17
#define SENSE_BADCMD   0x20
#define SENSE_BADLBA   0x21

// Core 0 jobs.
enum { JOB_NONE = 0, JOB_MOUNT, JOB_FORMAT, JOB_DSC };

// Trace kinds.
enum { ST_CMD = 1, ST_STATUS, ST_FETCH, ST_FLUSH, ST_RDONE, ST_WDONE, ST_JOB, ST_SEL, ST_WR, ST_RD, ST_ATA, ST_LBA };   // WR/RD: register-level ([15:8] reg, [7:0] byte). ATA: [23:16] command [15:8] count [7:0] drive; LBA: the block.

typedef struct
{
    char      file[112];                 // SD path of the image ("" = no drive).
    char      dsc[112];                  // its .dsc beside it.
    uint8_t   present;                   // sized and readable.
    uint8_t   readOnly;
    uint8_t   dscValid;
    uint8_t   probed;                    // sized by probe reads (the ESP32 predates IPCF_CMD_STAT).
    uint32_t  sectors;                   // 256-byte sectors in the image file (grows as writes extend it).
    uint32_t  capacity;                  // sectors the drive reports: the free-space map's disc size or the .dsc geometry when larger than the file.
    uint8_t   dscData[SCSI_DSC_LEN];
    uint32_t  ram;                       // RAM disc: RAM[] offset of the image (0 = file-backed through the cache).
    uint32_t  ramBytes;                  // RAM disc: image bytes ("ram:<size>").
    char      persist[112];              // RAM disc: SD file loaded at mount / written on save ("" = none).
    uint8_t   ramDirty;                  // RAM disc: written since the last load / save.
    uint8_t   ramLoadState;              // RAM disc: persist load result for the report (1 ok, 2 partial, 3 absent).
    uint32_t  ramLoaded;
    t_CoreMsg rdMsg, wrMsg;              // intercore templates (filename filled at config).
} t_ScsiDrive;

static struct
{
    uint8_t     enable;
    uint8_t     ide;                     // front end: 0 = Acorn SCSI host adapter, 1 = 8-bit IDE task file.
    uint8_t     real;                    // deck mode: 1 = real passthrough - the window is left to the host's own hardware (web GUI toggle).
    uint8_t     rdDrop;                  // a block fetch in flight belongs to a drive being swapped: discard its completion.
    uint32_t    cacheKB;
    t_M6502CPU *cpu;
    t_ScsiDrive drv[BBCSCSI_DRIVES];
    // IDE task file: [1] features, [2] sector count, [3] sector number, [4]/[5] cylinder, [6] drive/head.
    uint8_t  ideReg[8], ideErr, ideCmd, ideHeads, ideSpt;
    uint32_t ideCmds;
    // Adapter.
    uint8_t  phase, bsy, msg, cd, io, req, irqFlag, irqEn;
    uint8_t  cdb[10], cdbLen, cdbCount, lun, cmd;
    uint8_t  buf[SCSI_SECTOR];           // the byte stream of the current phase (one sector at a time).
    uint16_t len, ofs;
    uint32_t lba, blocks;                // Read6/Write6: current sector and sectors still to move.
    uint8_t  statusByte, messageByte;
    uint8_t  lastWrite;                  // the data latch: reads outside a data-in phase return it (the ADFS presence test).
    uint8_t  senseCode;
    uint32_t senseLba;
    uint8_t  waitRd, waitWr;             // the current sector load / commit is waiting on the cache.
    // Block cache: tag = valid(31) dirty(30) lun(25:24) block(23:0).
    uint32_t cacheBase, slots;
    uint32_t tag[SCSI_SLOTS_MAX];
    uint32_t dirtyMs[SCSI_SLOTS_MAX];
    uint32_t dirtyCount, scanCursor;
    volatile uint8_t rdPending, wrPending;
    uint32_t rdSlot, rdKey, wrSlot, wrKey, rdFailKey;
    // Core 0 jobs.
    volatile uint8_t jobBusy;
    uint8_t  jobKind, jobLun;
    volatile uint8_t jobOk;
    uint8_t  needMount;
    volatile uint8_t anyPresent;         // at least one image mounted: until then the adapter is absent (see scsiReadData).
    uint32_t fmtDone;                    // Format Unit progress (sectors zeroed) for the report.
    uint32_t fmtPos, fmtBytes;           // Format Unit: next byte to zero, image extent - the job runs a chunk at a time.
    volatile uint8_t fmtPending;         // the next chunk could not be posted (queue full): the fast tick retries.
    // Reporting.
    uint32_t cmds, reads, writes, fetches, flushes, hits, errors, zeroFills;
    uint32_t opHist[12];                 // by command: TUR, RS, FMT, RD, WR, SEEK, TRANS, MSEL, MSENSE, SS, VERIFY, other.
    volatile uint8_t evInit, evMount, evReadErr, evWriteErr, evFormat, evReset, evBadCmd, evJobFail;
    uint8_t  evBadOp;
    volatile uint16_t trHead, trTail;
    uint32_t *trace;                     // [31:24] kind [23:0] value - SCSI_TRACE_N entries in the PSRAM arena (on-chip RAM is full).
    volatile uint8_t trace_on;
    uint8_t  trLastPhase, trStatusN, trDataN;   // per phase: status reads and data-register accesses traced so far.
} s_scsi;

// ---------------------------------------------------------------------------------------------------
// Helpers.
// ---------------------------------------------------------------------------------------------------
static bool __not_in_flash_func(scsiPostJob)(uint8_t kind, uint8_t lun, void (*fn)(void *));
static void scsiFormatJob(void *ctx);

static inline uint64_t scsiNowUs(void)
{
    #ifndef BUILD_SIM
    return (time_us_64());
    #else
    return (to_us_since_boot(get_absolute_time()));
    #endif
}

static inline void __not_in_flash_func(scsiTrace)(uint8_t kind, uint32_t val)
{
    if (!s_scsi.trace_on) return;
    if (!s_scsi.trace) return;
    s_scsi.trace[s_scsi.trHead & (SCSI_TRACE_N - 1)] = ((uint32_t) kind << 24) | (val & 0x00FFFFFFu);
    s_scsi.trHead++;
}

static inline uint8_t *scsiSlotPtr(uint32_t slot)
{
    return (PSRAM_UNCACHED(&s_scsi.cpu->_PSRAM->RAM[s_scsi.cacheBase + slot * SCSI_BLOCK]));
}

// REQ, and the interrupt that follows it: the adapter's IRQ latch raises the host's /IRQ whenever REQ
// is asserted and interrupts are enabled; the status register's bit 4 shows the same.
static inline void __not_in_flash_func(scsiSetReq)(uint8_t on)
{
    s_scsi.req     = on;
    s_scsi.irqFlag = (uint8_t) (on && s_scsi.irqEn);
    g_m6502BusIrq  = (uint8_t) ((g_m6502BusIrq & ~0x01u) | (s_scsi.irqFlag ? 0x01u : 0u));   // bit 0 of the bus-devices IRQ word (the printer has bit 1).
}

static inline uint32_t scsiKey(uint8_t lun, uint32_t block) { return (((uint32_t) lun << 24) | (block & 0x00FFFFFFu)); }
static inline uint32_t scsiSlotOf(uint32_t key)             { return (key % s_scsi.slots); }

static uint8_t scsiOpIndex(uint8_t op)
{
    switch (op)
    {
        case 0x00: return (0);  case 0x03: return (1);  case 0x04: return (2);  case 0x08: return (3);
        case 0x0A: return (4);  case 0x0B: return (5);  case 0x0F: return (6);  case 0x15: return (7);
        case 0x1A: return (8);  case 0x1B: return (9);  case 0x2F: return (10); default:   return (11);
    }
}

// ---------------------------------------------------------------------------------------------------
// Intercore: block fetch / flush and the Core 0 jobs. One read and one write outstanding; responses
// are peeked and only removed when they belong to this driver.
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(scsiDrain)(void)
{
    t_CoreMsg rsp;
    while (queue_try_peek(&s_scsi.cpu->responseQueue, &rsp))
    {
        if (rsp.context != (void *) &s_scsi)
            return;
        queue_try_remove(&s_scsi.cpu->responseQueue, &rsp);
        if (rsp.type == MSG_READ_COMPLETE)
        {
            if (!s_scsi.rdPending) continue;
            s_scsi.rdPending = 0;
            if (s_scsi.rdDrop)                        // the drive was swapped while this fetch ran: the block is stale.
            {
                s_scsi.rdDrop = 0;
                s_scsi.tag[s_scsi.rdSlot] = 0;
                continue;
            }
            if (rsp.response.success)
                s_scsi.tag[s_scsi.rdSlot] = 0x80000000u | s_scsi.rdKey;
            else
            {
                s_scsi.tag[s_scsi.rdSlot] = 0;
                s_scsi.rdFailKey = s_scsi.rdKey | 0x80000000u;
                s_scsi.errors++;
                s_scsi.evReadErr = 1;
            }
            scsiTrace(ST_RDONE, s_scsi.rdKey);
        }
        else if (rsp.type == MSG_WRITE_COMPLETE)
        {
            if (!s_scsi.wrPending) continue;
            s_scsi.wrPending = 0;
            if (!rsp.response.success) { s_scsi.errors++; s_scsi.evWriteErr = 1; }
            else
            {
                t_ScsiDrive *d = &s_scsi.drv[(s_scsi.wrKey >> 24) & 3u];
                uint32_t end = ((s_scsi.wrKey & 0x00FFFFFFu) + 1u) * 2u;   // the file now reaches the end of this block.
                if (end > d->sectors) d->sectors = end;
            }
            if (rsp.response.success && (s_scsi.tag[s_scsi.wrSlot] & 0x40000000u) &&
                (s_scsi.tag[s_scsi.wrSlot] & 0x03FFFFFFu) == s_scsi.wrKey)
            {
                s_scsi.tag[s_scsi.wrSlot] &= ~0x40000000u;
                if (s_scsi.dirtyCount) s_scsi.dirtyCount--;
            }
            s_scsi.flushes++;
            scsiTrace(ST_WDONE, s_scsi.wrKey);
        }
        else if (rsp.type == MSG_JOB_COMPLETE)
        {
            s_scsi.jobBusy = 0;
            scsiTrace(ST_JOB, ((uint32_t) s_scsi.jobKind << 8) | s_scsi.jobOk);
            if (s_scsi.jobKind == JOB_MOUNT)
            {
                uint8_t any = 0;
                for (uint8_t lun = 0; lun < BBCSCSI_DRIVES; lun++)
                    if (s_scsi.drv[lun].present) any = 1;
                s_scsi.anyPresent = any;
                s_scsi.evMount = 1;
            }
            else if (s_scsi.jobKind == JOB_FORMAT && s_scsi.jobOk && s_scsi.fmtPos < s_scsi.fmtBytes && s_scsi.phase == PH_BUSY)
            {
                // More to zero: the next chunk queues behind whatever the other drivers posted meanwhile.
                if (!scsiPostJob(JOB_FORMAT, s_scsi.jobLun, scsiFormatJob))
                    s_scsi.fmtPending = 1;
                continue;
            }
            else if (s_scsi.phase == PH_BUSY)        // Format Unit / Mode Select: the command's status phase now.
            {
                if (s_scsi.jobKind == JOB_FORMAT) s_scsi.evFormat = 1;
                s_scsi.statusByte  = (uint8_t) ((s_scsi.lun << 5) | (s_scsi.jobOk ? 0x00 : 0x02));
                s_scsi.messageByte = 0;
                if (!s_scsi.jobOk) { s_scsi.senseCode = SENSE_DATAERR; s_scsi.senseLba = 0; s_scsi.evJobFail = 1; }
                s_scsi.phase = PH_STATUS; s_scsi.cd = 1; s_scsi.io = 1; s_scsi.msg = 0;
                scsiSetReq(1);
            }
            s_scsi.jobKind = JOB_NONE;
        }
    }
}

static bool __not_in_flash_func(scsiIssueRead)(uint32_t key, uint32_t slot)
{
    uint8_t   lun = (uint8_t) ((key >> 24) & 3u);
    if ((key & 0x00FFFFFFu) * SCSI_BLOCK >= s_scsi.drv[lun].sectors * SCSI_SECTOR)
    {
        // Beyond the file: an unwritten sector of a sparse image is zeros - filled here, no SD read.
        memset(scsiSlotPtr(slot), 0, SCSI_BLOCK);
        s_scsi.tag[slot] = 0x80000000u | key;
        s_scsi.zeroFills++;
        scsiTrace(ST_FETCH, key);
        return (true);
    }
    t_CoreMsg msg = s_scsi.drv[lun].rdMsg;
    msg.requestId       = key;
    msg.sectorOp.offset = (key & 0x00FFFFFFu) * SCSI_BLOCK;
    msg.sectorOp.size   = SCSI_BLOCK;
    msg.sectorOp.buffer = scsiSlotPtr(slot);
    if (!queue_try_add(&s_scsi.cpu->requestQueue, &msg))
        return (false);
    s_scsi.rdPending = 1; s_scsi.rdSlot = slot; s_scsi.rdKey = key;
    s_scsi.fetches++;
    scsiTrace(ST_FETCH, key);
    return (true);
}

static bool __not_in_flash_func(scsiIssueWrite)(uint32_t slot)
{
    uint32_t  key = s_scsi.tag[slot] & 0x03FFFFFFu;
    uint8_t   lun = (uint8_t) ((key >> 24) & 3u);
    t_CoreMsg msg = s_scsi.drv[lun].wrMsg;
    msg.requestId       = key;
    msg.sectorOp.offset = (key & 0x00FFFFFFu) * SCSI_BLOCK;
    msg.sectorOp.size   = SCSI_BLOCK;
    msg.sectorOp.buffer = scsiSlotPtr(slot);
    if (!queue_try_add(&s_scsi.cpu->requestQueue, &msg))
        return (false);
    s_scsi.wrPending = 1; s_scsi.wrSlot = slot; s_scsi.wrKey = key;
    scsiTrace(ST_FLUSH, key);
    return (true);
}

// The 256-byte sector 'lba' of drive 'lun' in the cache: 1 = ready (*ptr), 0 = pending (a fetch or a
// flush of the slot's dirty occupant is in flight - ask again), -1 = the fetch failed (reported once).
static int __not_in_flash_func(scsiSectorPtr)(uint8_t lun, uint32_t lba, uint8_t **ptr)
{
    if (s_scsi.drv[lun].ram)                          // RAM disc: the image itself, no cache, never pending.
    {
        t_ScsiDrive *d = &s_scsi.drv[lun];
        s_scsi.hits++;
        *ptr = PSRAM_UNCACHED(&s_scsi.cpu->_PSRAM->RAM[d->ram + ((lba * SCSI_SECTOR) % d->ramBytes)]);
        return (1);
    }
    uint32_t key  = scsiKey(lun, lba >> 1);
    uint32_t slot = scsiSlotOf(key);
    scsiDrain();
    if ((s_scsi.tag[slot] & 0x80000000u) && (s_scsi.tag[slot] & 0x03FFFFFFu) == key)
    {
        s_scsi.hits++;
        *ptr = scsiSlotPtr(slot) + (lba & 1u) * SCSI_SECTOR;
        return (1);
    }
    if (s_scsi.rdFailKey == (key | 0x80000000u))
    {
        s_scsi.rdFailKey = 0;
        return (-1);
    }
    if (s_scsi.tag[slot] & 0x40000000u)               // dirty occupant: flush it first.
    {
        if (!s_scsi.wrPending)
            scsiIssueWrite(slot);
        return (0);
    }
    if (!s_scsi.rdPending)
        scsiIssueRead(key, slot);
    return (0);
}

static void __not_in_flash_func(scsiMarkDirty)(uint8_t lun, uint32_t lba)
{
    if (s_scsi.drv[lun].ram) { s_scsi.drv[lun].ramDirty = 1; return; }
    uint32_t key  = scsiKey(lun, lba >> 1);
    uint32_t slot = scsiSlotOf(key);
    if ((s_scsi.tag[slot] & 0x03FFFFFFu) != key || !(s_scsi.tag[slot] & 0x80000000u))
        return;
    if (!(s_scsi.tag[slot] & 0x40000000u))
        s_scsi.dirtyCount++;
    s_scsi.tag[slot]    |= 0x40000000u;
    s_scsi.dirtyMs[slot] = (uint32_t) (scsiNowUs() / 1000u);
}

// Drop every cached block of a drive (Format Unit, remount). Dirty blocks are abandoned: the image
// is being rewritten anyway.
static void scsiInvalidateDrive(uint8_t lun)
{
    for (uint32_t s = 0; s < s_scsi.slots; s++)
        if ((s_scsi.tag[s] & 0x80000000u) && ((s_scsi.tag[s] >> 24) & 3u) == lun)
        {
            if (s_scsi.tag[s] & 0x40000000u && s_scsi.dirtyCount) s_scsi.dirtyCount--;
            s_scsi.tag[s] = 0;
        }
}

// ---------------------------------------------------------------------------------------------------
// Core 0 jobs (SD/SPI work). Posted from the fast tick or the poll; the completion is drained above.
// ---------------------------------------------------------------------------------------------------
// Size by probing when the ESP32 cannot answer IPCF_CMD_STAT (firmware before 3.86 says "Unknown binary
// cmd opcode: 16"): one 512-byte read at the start decides presence, then the end is found by doubling
// and bisection - 512-byte granularity, about 40 silent reads for a 1 GB image, capped at 1 GB (ADFS
// addresses 512 MB). Returns 0 when the file is absent.
static uint32_t scsiProbeSize(const char *file)
{
    static uint8_t probe[512] __attribute__((aligned(4)));
    if (ESP_probeSector(file, 0, probe, 512) != 512)
        return (0);
    uint32_t lo = 512u, hi = 1024u;                   // lo: the file reaches it; hi: it does not (once found).
    while (hi <= 0x40000000u && ESP_probeSector(file, (int) (hi - 512u), probe, 512) == 512)
    {
        lo = hi; hi <<= 1;
    }
    if (hi > 0x40000000u)
        return (lo);
    while (hi - lo > 512u)
    {
        uint32_t mid = (lo + ((hi - lo) / 2u)) & ~511u;
        if (ESP_probeSector(file, (int) (mid - 512u), probe, 512) == 512) lo = mid; else hi = mid;
    }
    return (lo);
}

// Size and open one drive (Core 0: the SD calls block). Shared by the mount job and a web GUI image swap.
static void scsiMountLun(uint8_t lun)
{
    {
        t_ScsiDrive *d = &s_scsi.drv[lun];
        d->present = 0; d->sectors = 0; d->capacity = 0; d->dscValid = 0;
        if (!d->file[0])
            return;
        if (d->ramBytes)                              // RAM disc: formatted empty, then the persist file over it when present.
        {
            if (!d->ram) return;                      // no PSRAM for it (the arena said so at init).
            uint8_t *img = PSRAM_UNCACHED(&s_scsi.cpu->_PSRAM->RAM[d->ram]);
            d->sectors = d->capacity = d->ramBytes / SCSI_SECTOR;
            d->probed = 0; d->ramDirty = 0;           // present only once the persist file is in (below): no half-loaded disc.
            memset(img, 0, d->ramBytes);
            {
                char title[20];
                AcornDisc_RamTitle(d->persist, title, sizeof(title));
                AcornDisc_BlankAdfs(img, d->sectors, title, 0, (uint32_t) (scsiNowUs() & 0xFFFFu));
            }
            if (d->persist[0])
            {
                uint32_t size = 0; bool isDir = false;
                if (ESP_fileSize(d->persist, &size, &isDir) && !isDir && size > 0)
                {
                    if (size > d->ramBytes) size = d->ramBytes;
                    uint32_t pos = 0;
                    while (pos < size)
                    {
                        uint32_t n = size - pos; if (n > 8192u) n = 8192u;   // one SD link burst (IPCF_MAX_PAYLOAD).
                        if (ESP_readFileAt(d->persist, pos, img + pos, n) != (int) n) break;
                        pos += n;
                        watchdog_update();
                    }
                    d->ramLoaded = pos; d->ramLoadState = (pos == size) ? 1u : 2u;
                }
                else
                    d->ramLoadState = 3u;
                if (ESP_readFileAt(d->dsc, 0, d->dscData, SCSI_DSC_LEN) == (int) SCSI_DSC_LEN)
                    d->dscValid = 1;
            }
            d->present = 1;
            return;
        }
        uint32_t size = 0; bool isDir = false;
        d->probed = 0;
        if (!ESP_fileSize(d->file, &size, &isDir))
        {
            size = scsiProbeSize(d->file);            // no STAT (ESP32 firmware before 3.86) or absent: probe reads decide.
            d->probed = 1;
            isDir = false;
        }
        if (isDir || size < SCSI_SECTOR)
            return;
        d->sectors = size / SCSI_SECTOR;
        d->present = 1;
        if (ESP_readFileAt(d->dsc, 0, d->dscData, SCSI_DSC_LEN) == (int) SCSI_DSC_LEN)
            d->dscValid = 1;
        // "Working" images (RetroClinic, BeebEm) hold only the sectors ADFS has used; the free-space
        // map (sector 0, &FC-&FE = disc size in sectors) declares the whole disc. The drive reports that
        // size: the tail beyond the file reads as zeros (no SD traffic) and a write there extends the
        // file - the ESP32 writes with "r+" and FatFs grows the file to the offset (the gap's content is
        // whatever the card held; ADFS never reads a sector it has not written). The .dsc geometry
        // (cylinders x heads x 33) counts likewise.
        d->capacity = d->sectors;
        {
            static uint8_t sec0[SCSI_SECTOR] __attribute__((aligned(4)));
            if (ESP_readFileAt(d->file, 0, sec0, SCSI_SECTOR) == (int) SCSI_SECTOR)
            {
                uint32_t fsm = (uint32_t) sec0[0xFC] | ((uint32_t) sec0[0xFD] << 8) | ((uint32_t) sec0[0xFE] << 16);
                if (fsm > d->capacity && fsm <= SCSI_LBA_MAX) d->capacity = fsm;
            }
            if (d->dscValid)
            {
                uint32_t geo = (((uint32_t) d->dscData[13] << 8) | d->dscData[14]) * (uint32_t) d->dscData[15] * 33u;
                if (geo > d->capacity && geo <= SCSI_LBA_MAX) d->capacity = geo;
            }
        }
        // A file ending mid-block (odd sector count) defeats the 512-byte sector service: round it up
        // with one zero sector now (writable images), so the last real sector stays readable. A
        // read-only odd image loses the read of its final sector.
        if ((d->sectors & 1u) && !d->readOnly)
        {
            static uint8_t zero[SCSI_SECTOR] __attribute__((aligned(4)));
            memset(zero, 0, sizeof(zero));
            if (ESP_writeSector(d->file, (int) (d->sectors * SCSI_SECTOR), zero, (int) SCSI_SECTOR))
                d->sectors++;
        }
    }
}

static void scsiMountJob(void *ctx)
{
    (void) ctx;
    for (uint8_t lun = 0; lun < BBCSCSI_DRIVES; lun++)
        scsiMountLun(lun);
    s_scsi.jobOk = 1;
}

static void scsiFormatJob(void *ctx)
{
    (void) ctx;
    static uint8_t zeros[SCSI_FMT_SECTORS * 512u] __attribute__((aligned(4)));
    t_ScsiDrive *d = &s_scsi.drv[s_scsi.jobLun];
    memset(zeros, 0, sizeof(zeros));
    // One chunk per job: a 40 MB image is 320 jobs, and between them Core 0 serves the floppy, the
    // MMC, Econet and the ESP32 poll - a single job zeroing the whole image starved them for minutes.
    uint32_t end = s_scsi.fmtPos + SCSI_FMT_CHUNK;
    if (end > s_scsi.fmtBytes) end = s_scsi.fmtBytes;
    while (s_scsi.fmtPos < end)
    {
        uint32_t n = (end - s_scsi.fmtPos) / 512u;
        if (n > SCSI_FMT_SECTORS) n = SCSI_FMT_SECTORS;
        if (n == 0) break;
        if (!ESP_writeBurstSectors(d->file, (int) s_scsi.fmtPos, zeros, (int) n))
        {
            s_scsi.jobOk = 0;
            return;
        }
        s_scsi.fmtPos += n * 512u;
        s_scsi.fmtDone = s_scsi.fmtPos / SCSI_SECTOR;
        watchdog_update();
    }
    s_scsi.jobOk = 1;
}

static void scsiDscJob(void *ctx)
{
    (void) ctx;
    t_ScsiDrive *d = &s_scsi.drv[s_scsi.jobLun];
    s_scsi.jobOk = ESP_writeFile(d->dsc, d->dscData, (int) SCSI_DSC_LEN) ? 1u : 0u;
}

static bool __not_in_flash_func(scsiPostJob)(uint8_t kind, uint8_t lun, void (*fn)(void *))
{
    if (s_scsi.jobBusy)
        return (false);
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = &s_scsi;
    msg.jobOp.fn  = fn;
    msg.jobOp.ctx = &s_scsi;
    if (!queue_try_add(&s_scsi.cpu->requestQueue, &msg))
        return (false);
    s_scsi.jobBusy = 1; s_scsi.jobKind = kind; s_scsi.jobLun = lun; s_scsi.jobOk = 0;
    return (true);
}

// ---------------------------------------------------------------------------------------------------
// The adapter: phases.
// ---------------------------------------------------------------------------------------------------
static inline void __not_in_flash_func(scsiBusFree)(void)
{
    s_scsi.phase = PH_BUSFREE;
    s_scsi.bsy = 0; s_scsi.msg = 0; s_scsi.cd = 0; s_scsi.io = 0;
    scsiSetReq(0);
    s_scsi.waitRd = 0; s_scsi.waitWr = 0;
}

static inline void __not_in_flash_func(scsiStatusPhase)(void)
{
    s_scsi.phase = PH_STATUS; s_scsi.cd = 1; s_scsi.io = 1; s_scsi.msg = 0;
    s_scsi.waitRd = 0; s_scsi.waitWr = 0;
    scsiSetReq(1);
    scsiTrace(ST_STATUS, s_scsi.statusByte);
}

static inline void __not_in_flash_func(scsiGood)(void)
{
    s_scsi.statusByte = (uint8_t) (s_scsi.lun << 5); s_scsi.messageByte = 0;
    scsiStatusPhase();
}

static inline void __not_in_flash_func(scsiCheck)(uint8_t code, uint32_t lba)
{
    s_scsi.senseCode = code; s_scsi.senseLba = lba;
    s_scsi.statusByte = (uint8_t) ((s_scsi.lun << 5) | 0x02); s_scsi.messageByte = 0;
    s_scsi.errors++;
    scsiStatusPhase();
}

static inline void __not_in_flash_func(scsiDataIn)(uint16_t len)
{
    s_scsi.phase = PH_DATAIN; s_scsi.cd = 0; s_scsi.io = 1; s_scsi.msg = 0; s_scsi.ofs = 0; s_scsi.len = len;
    scsiSetReq(1);
}

static inline void __not_in_flash_func(scsiDataOut)(uint16_t len)
{
    s_scsi.phase = PH_DATAOUT; s_scsi.cd = 0; s_scsi.io = 0; s_scsi.msg = 0; s_scsi.ofs = 0; s_scsi.len = len;
    scsiSetReq(1);
}

static inline void __not_in_flash_func(scsiBusy)(void)
{
    s_scsi.phase = PH_BUSY; s_scsi.cd = 1; s_scsi.io = 0; s_scsi.msg = 0;
    scsiSetReq(0);
}

// Read6: bring the current sector into the stream buffer, or wait for it (REQ low).
static void __not_in_flash_func(scsiLoadSector)(void)
{
    uint8_t *p;
    int r = scsiSectorPtr(s_scsi.lun, s_scsi.lba, &p);
    if (r == 1)
    {
        memcpy(s_scsi.buf, p, SCSI_SECTOR);
        s_scsi.waitRd = 0;
        scsiDataIn(SCSI_SECTOR);
    }
    else if (r == 0)
    {
        s_scsi.phase = PH_DATAIN; s_scsi.cd = 0; s_scsi.io = 1; s_scsi.msg = 0; s_scsi.ofs = 0; s_scsi.len = SCSI_SECTOR;
        scsiSetReq(0); s_scsi.waitRd = 1;
    }
    else
        scsiCheck(SENSE_DATAERR, s_scsi.lba);
}

// Write6: the stream buffer holds a complete sector - merge it into its cache block (fetched first
// when absent: the other half of the block must survive), or wait for the block.
static void __not_in_flash_func(scsiCommitSector)(void)
{
    uint8_t *p;
    int r = scsiSectorPtr(s_scsi.lun, s_scsi.lba, &p);
    if (r == 1)
    {
        memcpy(p, s_scsi.buf, SCSI_SECTOR);
        scsiMarkDirty(s_scsi.lun, s_scsi.lba);
        s_scsi.waitWr = 0;
        s_scsi.writes++;
        if (--s_scsi.blocks == 0)
            scsiGood();
        else
        {
            s_scsi.lba++;
            s_scsi.ofs = 0; scsiSetReq(1);
        }
    }
    else if (r == 0)
    {
        scsiSetReq(0); s_scsi.waitWr = 1;
    }
    else
        scsiCheck(SENSE_DATAERR, s_scsi.lba);
}

static inline uint32_t scsiCdbLba(void)
{
    return (((uint32_t) (s_scsi.cdb[1] & 0x1F) << 16) | ((uint32_t) s_scsi.cdb[2] << 8) | s_scsi.cdb[3]);
}

// The CDB is complete: run the command.
static void __not_in_flash_func(scsiExecute)(void)
{
    s_scsi.cmd = s_scsi.cdb[0];
    s_scsi.lun = (uint8_t) ((s_scsi.cdb[1] >> 5) & 3u);   // LUNs 4-7 fold onto 0-3 (one target, four drives).
    t_ScsiDrive *d = &s_scsi.drv[s_scsi.lun];
    s_scsi.cmds++;
    s_scsi.opHist[scsiOpIndex(s_scsi.cmd)]++;
    scsiTrace(ST_CMD, ((uint32_t) s_scsi.cmd << 16) | ((uint32_t) s_scsi.lun << 8) | s_scsi.cdb[4]);
    switch (s_scsi.cmd)
    {
        case 0x00:                                    // Test Unit Ready.
            if (d->present) scsiGood(); else scsiCheck(SENSE_NOTREADY, 0);
            break;
        case 0x03:                                    // Request Sense: 4 bytes (or as asked).
        {
            uint16_t n = s_scsi.cdb[4] ? s_scsi.cdb[4] : 4;
            if (n > SCSI_SECTOR) n = SCSI_SECTOR;
            memset(s_scsi.buf, 0, n);
            s_scsi.buf[0] = s_scsi.senseCode;
            s_scsi.buf[1] = (uint8_t) ((s_scsi.senseLba >> 16) & 0x1F);
            s_scsi.buf[2] = (uint8_t) (s_scsi.senseLba >> 8);
            s_scsi.buf[3] = (uint8_t) s_scsi.senseLba;
            s_scsi.senseCode = SENSE_NONE; s_scsi.senseLba = 0;
            s_scsi.statusByte = (uint8_t) (s_scsi.lun << 5); s_scsi.messageByte = 0;
            scsiDataIn(n);
            break;
        }
        case 0x04:                                    // Format Unit: zero the image (Core 0).
            if (!d->present)        { scsiCheck(SENSE_NOTREADY, 0); break; }
            if (d->readOnly)        { scsiCheck(SENSE_WRPROT, 0); break; }
            scsiInvalidateDrive(s_scsi.lun);
            if (d->ram)                               // RAM disc: zeroed in place, done.
            {
                memset(PSRAM_UNCACHED(&s_scsi.cpu->_PSRAM->RAM[d->ram]), 0, d->ramBytes);
                d->ramDirty = 1; s_scsi.fmtDone = d->sectors; s_scsi.jobLun = s_scsi.lun; s_scsi.evFormat = 1;
                scsiGood();
                break;
            }
            s_scsi.fmtPos = 0; s_scsi.fmtBytes = d->sectors * SCSI_SECTOR; s_scsi.fmtDone = 0; s_scsi.fmtPending = 0;
            if (scsiPostJob(JOB_FORMAT, s_scsi.lun, scsiFormatJob))
                scsiBusy();
            else
                scsiCheck(SENSE_DATAERR, 0);
            break;
        case 0x08:                                    // Read(6).
        {
            uint32_t lba = scsiCdbLba(), n = s_scsi.cdb[4] ? s_scsi.cdb[4] : 256u;
            if (!d->present)                 { scsiCheck(SENSE_NOTREADY, 0); break; }
            if (lba + n > d->capacity)       { scsiCheck(SENSE_BADLBA, lba); break; }
            s_scsi.lba = lba; s_scsi.blocks = n;
            s_scsi.statusByte = (uint8_t) (s_scsi.lun << 5); s_scsi.messageByte = 0;
            s_scsi.reads++;
            scsiLoadSector();
            break;
        }
        case 0x0A:                                    // Write(6).
        {
            uint32_t lba = scsiCdbLba(), n = s_scsi.cdb[4] ? s_scsi.cdb[4] : 256u;
            if (!d->present)                 { scsiCheck(SENSE_NOTREADY, 0); break; }
            if (d->readOnly)                 { scsiCheck(SENSE_WRPROT, lba); break; }
            // A writable image grows under a write beyond its declared size: Acorn's HDINIT lays the
            // free-space map and root directory onto a blank drive without a Mode Select, and a fresh
            // image file may be smaller than those seven sectors. The size the map declares takes over
            // at the next mount. Read-only images and the 2^21-block address space stay hard limits.
            if (lba + n > d->capacity)
            {
                if (d->ram || lba + n > SCSI_LBA_MAX)  { scsiCheck(SENSE_BADLBA, lba); break; }   // a RAM disc has its size.
                d->capacity = lba + n;
            }
            s_scsi.lba = lba; s_scsi.blocks = n;
            s_scsi.statusByte = (uint8_t) (s_scsi.lun << 5); s_scsi.messageByte = 0;
            scsiDataOut(SCSI_SECTOR);
            break;
        }
        case 0x05:                                    // Check Track Format (ACB-4000): is the track holding this block
        {                                             // formatted? HDINIT's Size/Investigate probe the disc's extent with it,
            uint32_t lba = scsiCdbLba();              // expecting Good inside and "illegal block address" beyond.
            if (!d->present)                 { scsiCheck(SENSE_NOTREADY, 0); break; }
            if (lba >= d->capacity)          { scsiCheck(SENSE_BADLBA, lba); break; }
            scsiGood();
            break;
        }
        case 0x01:                                    // Rezero Unit (ACB-4000): the heads to track 0.
        case 0x06:                                    // Format Track / Format Bad Track (ACB-4000): an image has no track
        case 0x07:                                    // structure to lay down; the sectors keep their contents.
        case 0x0B:                                    // Seek.
        case 0x1B:                                    // Start/Stop Unit.
            if (d->present) scsiGood(); else scsiCheck(SENSE_NOTREADY, 0);
            break;
        case 0x0D:                                    // Translate (ACB-4000 opcode) and
        case 0x0F:                                    // Translate (as BeebEm/ADFS use it): the LBA back, low byte first.
            s_scsi.buf[0] = s_scsi.cdb[3]; s_scsi.buf[1] = s_scsi.cdb[2]; s_scsi.buf[2] = (uint8_t) (s_scsi.cdb[1] & 0x1F); s_scsi.buf[3] = 0;
            s_scsi.statusByte = (uint8_t) (s_scsi.lun << 5); s_scsi.messageByte = 0;
            scsiDataIn(4);
            break;
        case 0x15:                                    // Mode Select: the geometry block follows (22 bytes).
        {
            uint16_t n = s_scsi.cdb[4] ? s_scsi.cdb[4] : SCSI_DSC_LEN;
            if (!d->present)  { scsiCheck(SENSE_NOTREADY, 0); break; }
            if (n > SCSI_SECTOR) n = SCSI_SECTOR;
            s_scsi.statusByte = (uint8_t) (s_scsi.lun << 5); s_scsi.messageByte = 0;
            scsiDataOut(n);
            break;
        }
        case 0x1A:                                    // Mode Sense: the geometry block.
        {
            uint16_t n = s_scsi.cdb[4] ? s_scsi.cdb[4] : SCSI_DSC_LEN;
            if (!d->present)  { scsiCheck(SENSE_NOTREADY, 0); break; }
            if (n > SCSI_SECTOR) n = SCSI_SECTOR;
            memset(s_scsi.buf, 0, n);
            if (d->dscValid)
                memcpy(s_scsi.buf, d->dscData, SCSI_DSC_LEN < n ? SCSI_DSC_LEN : n);
            else
            {
                // Synthesised from the image size: block descriptor (256-byte blocks), then the
                // drive parameters as the Acorn utilities keep them - 4 heads, 33 sectors per track,
                // cylinders to cover the image.
                uint32_t cyl = (d->capacity + (4u * 33u) - 1u) / (4u * 33u);
                uint8_t t[SCSI_DSC_LEN] = {0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 4, 0, 0, 0, 0, 0, 1};
                t[13] = (uint8_t) (cyl >> 8); t[14] = (uint8_t) cyl;
                memcpy(s_scsi.buf, t, SCSI_DSC_LEN < n ? SCSI_DSC_LEN : n);
            }
            s_scsi.statusByte = (uint8_t) (s_scsi.lun << 5); s_scsi.messageByte = 0;
            scsiDataIn(n);
            break;
        }
        case 0x2F:                                    // Verify (ACB-4000, ten-byte CDB): the range exists. The block address
        {                                             // is bytes 2-5, the count bytes 7-8 with 0 meaning 65536. Acorn's
                                                      // SuperForm verifies the disc in 65536-block steps from 0 and stops at
                                                      // the first "illegal block address", whose sense address must be the
                                                      // first block past the end (it also accepts any address beyond the size).
            uint32_t lba = ((uint32_t) s_scsi.cdb[2] << 24) | ((uint32_t) s_scsi.cdb[3] << 16) |
                           ((uint32_t) s_scsi.cdb[4] << 8)  |  (uint32_t) s_scsi.cdb[5];
            uint32_t n   = ((uint32_t) s_scsi.cdb[7] << 8)  |  (uint32_t) s_scsi.cdb[8];
            if (n == 0) n = 65536u;
            if (!d->present)                 { scsiCheck(SENSE_NOTREADY, 0); break; }
            if (lba >= d->capacity)          { scsiCheck(SENSE_BADLBA, lba & (SCSI_LBA_MAX - 1u)); break; }
            if (lba + n > d->capacity)       { scsiCheck(SENSE_BADLBA, d->capacity); break; }
            scsiGood();
            break;
        }
        default:
            s_scsi.evBadCmd = 1; s_scsi.evBadOp = s_scsi.cmd;
            scsiCheck(SENSE_BADCMD, 0);
            break;
    }
}

// Data register read ($FC40).
static uint8_t __not_in_flash_func(scsiReadData)(void)
{
    uint8_t v = 0xFF;
    switch (s_scsi.phase)
    {
        case PH_DATAIN:
            if (!s_scsi.req)                          // sector not here yet: the ROM should not be reading.
                return (0xFF);
            v = s_scsi.buf[s_scsi.ofs++];
            if (s_scsi.ofs >= s_scsi.len)
            {
                if (s_scsi.cmd == 0x08 && s_scsi.blocks > 1)
                {
                    s_scsi.blocks--; s_scsi.lba++;
                    scsiLoadSector();                 // next sector (REQ drops while it is fetched).
                }
                else
                    scsiStatusPhase();
            }
            break;
        case PH_STATUS:
            v = s_scsi.statusByte;
            s_scsi.phase = PH_MESSAGE; s_scsi.msg = 1; s_scsi.cd = 1; s_scsi.io = 1; scsiSetReq(1);
            break;
        case PH_MESSAGE:
            v = s_scsi.messageByte;
            scsiBusFree();
            break;
        default:                                      // bus free, selection, command, data out, busy: the latch.
            // With no image mounted the adapter is absent: the latch does not read back, so the ADFS
            // presence test ($5A/$A5) fails and the ROM falls back to the floppy. A real adapter with its
            // drive missing passes the test and ADFS then waits for ever on Test Unit Ready.
            v = s_scsi.anyPresent ? s_scsi.lastWrite : 0xFF;
            break;
    }
    return (v);
}

// Data bus write ($FC40): the byte is latched onto the bus. In bus free that is all (the ADFS presence
// test writes $5A and $A5 and reads them back); in the command phase it is a CDB byte, in data out a
// data byte.
static void __not_in_flash_func(scsiWriteData)(uint8_t v)
{
    s_scsi.lastWrite = v;
    switch (s_scsi.phase)
    {
        case PH_COMMAND:
            if (s_scsi.cdbCount == 0)
                s_scsi.cdbLen = (v < 0x20) ? 6 : 10;
            if (s_scsi.cdbCount < sizeof(s_scsi.cdb))
                s_scsi.cdb[s_scsi.cdbCount] = v;
            s_scsi.cdbCount++;
            if (s_scsi.cdbCount >= s_scsi.cdbLen)
                scsiExecute();
            break;
        case PH_DATAOUT:
            if (!s_scsi.req)
                return;
            s_scsi.buf[s_scsi.ofs++] = v;
            if (s_scsi.ofs >= s_scsi.len)
            {
                if (s_scsi.cmd == 0x0A)
                    scsiCommitSector();
                else if (s_scsi.cmd == 0xFE)          // IDE dummy sector after a failed write: dropped, ERR kept.
                    scsiStatusPhase();
                else if (s_scsi.cmd == 0x15)          // Mode Select: keep and store the geometry.
                {
                    t_ScsiDrive *d = &s_scsi.drv[s_scsi.lun];
                    memcpy(d->dscData, s_scsi.buf, SCSI_DSC_LEN);
                    d->dscValid = 1;
                    // HDINIT's geometry takes effect now (not at the next mount): the drive grows to
                    // cylinders x heads x 33 when that exceeds the file, writes there extend the file.
                    {
                        uint32_t geo = (((uint32_t) d->dscData[13] << 8) | d->dscData[14]) * (uint32_t) d->dscData[15] * 33u;
                        if (geo > d->capacity && geo <= SCSI_LBA_MAX) d->capacity = geo;
                    }
                    if (d->ram && !d->persist[0])
                        scsiGood();                   // a RAM disc with nowhere to persist keeps its geometry in RAM.
                    else if (scsiPostJob(JOB_DSC, s_scsi.lun, scsiDscJob))
                        scsiBusy();
                    else
                        scsiGood();                   // kept in RAM; the file waits for the next Mode Select.
                }
                else
                    scsiGood();
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------------------------------
// SEL asserted ($FC42 write): in bus free the latched byte is the target ID and the (one) target
// answers with BSY and asks for the command bytes. Elsewhere it is ignored.
static void __not_in_flash_func(scsiSelect)(void)
{
    if (s_scsi.phase != PH_BUSFREE || !s_scsi.anyPresent)
        return;
    scsiTrace(ST_SEL, s_scsi.lastWrite);
    s_scsi.bsy = 1; s_scsi.phase = PH_COMMAND; s_scsi.cd = 1; s_scsi.io = 0; s_scsi.msg = 0;
    s_scsi.cdbCount = 0; s_scsi.cdbLen = 6;
    scsiSetReq(1);
}

// ---------------------------------------------------------------------------------------------------
// The IDE front end: the ATA task file over the same phase engine. A command runs as a SCSI Read(6)/
// Write(6) would (PH_DATAIN/PH_DATAOUT with REQ = DRQ, a sector fetch = BSY) and ends in PH_STATUS,
// which here is simply "idle, command complete" (DRDY|DSC, ERR when it failed).
// ---------------------------------------------------------------------------------------------------
static inline uint8_t __not_in_flash_func(ideStatusByte)(void)
{
    if (!s_scsi.anyPresent)                           // no image: the interface is absent - ADFS's presence test
        return (0xFF);                                // (status + 1 == 0) fails and it keeps to the floppy.
    switch (s_scsi.phase)
    {
        case PH_DATAIN:
        case PH_DATAOUT: return (s_scsi.req ? (uint8_t) (IDE_ST_DRDY | IDE_ST_DSC | IDE_ST_DRQ | ((s_scsi.statusByte & 0x02) ? IDE_ST_ERR : 0))
                                            : (uint8_t) (IDE_ST_BSY | IDE_ST_DRDY | IDE_ST_DSC));
        case PH_BUSY:    return (IDE_ST_BSY | IDE_ST_DRDY | IDE_ST_DSC);
        case PH_STATUS:
        case PH_MESSAGE: return ((s_scsi.statusByte & 0x02) ? (uint8_t) (IDE_ST_DRDY | IDE_ST_DSC | IDE_ST_ERR) : (uint8_t) (IDE_ST_DRDY | IDE_ST_DSC));
        default:         return (IDE_ST_DRDY | IDE_ST_DSC);
    }
}

// The error register: the command's own code, else the engine's sense translated (a sector fetch that
// failed, an address beyond the disc). ADFS maps IDNF to "Sector not found" (&10), UNC to "Data CRC
// error" (&11), ABRT to "Abort" (&2F).
static inline uint8_t __not_in_flash_func(ideErrorByte)(void)
{
    if (s_scsi.ideErr) return (s_scsi.ideErr);
    if (!(s_scsi.statusByte & 0x02)) return (0);
    switch (s_scsi.senseCode)
    {
        case SENSE_BADLBA:  return (IDE_ER_IDNF);
        case SENSE_DATAERR: return (IDE_ER_UNC);
        default:            return (IDE_ER_ABRT);
    }
}

static inline void __not_in_flash_func(ideDone)(uint8_t err)
{
    s_scsi.ideErr = err;
    s_scsi.statusByte = err ? 0x02 : 0x00; s_scsi.messageByte = 0;
    if (err) s_scsi.errors++;
    s_scsi.phase = PH_STATUS; s_scsi.cd = 1; s_scsi.io = 1; s_scsi.msg = 0;
    s_scsi.waitRd = 0; s_scsi.waitWr = 0;
    scsiSetReq(0);
    scsiTrace(ST_STATUS, ((uint32_t) ideStatusByte() << 8) | err);
}

// A failed Read/Write Sectors answers as the drives of the day did: ERR together with DRQ and a dummy
// sector behind it. JGH's HDInit and the IDE ADFS wait for DRQ before they look at ERR (HDInit's
// "Scan for size" reads past the end on purpose), so ERR alone would hold them for ever.
static void __not_in_flash_func(ideFailXfer)(uint8_t err, bool out)
{
    s_scsi.ideErr = err; s_scsi.errors++;
    s_scsi.statusByte = 0x02; s_scsi.messageByte = 0;
    memset(s_scsi.buf, 0, SCSI_SECTOR);
    s_scsi.cmd = 0xFE;                                // a transfer with no sector behind it.
    scsiTrace(ST_STATUS, ((uint32_t) (IDE_ST_DRDY | IDE_ST_DSC | IDE_ST_DRQ | IDE_ST_ERR) << 8) | err);
    if (out) scsiDataOut(SCSI_SECTOR); else scsiDataIn(SCSI_SECTOR);
}

// Identify Device: 256 words; the 8-bit path delivers the low byte of each, which is what JGH's
// HDInit reads (its display shows the high bytes as dots). ATA strings are byte-swapped per word.
// Geometry 16 heads x 16 sectors: HDInit rebuilds the size from the low bytes it can see on the
// assumption of 256 sectors per cylinder (cylinder low byte = capacity bits 8-15), so any other
// geometry shows a wrong size (16 x 63 made a 40 MB image read as 42.1 MB).
static void ideIdentify(uint8_t drive)
{
    static uint16_t w[256];
    t_ScsiDrive *d = &s_scsi.drv[drive];
    uint32_t cap = d->present ? d->capacity : 0u;
    uint32_t cyl = cap / (16u * 16u);
    if (cyl > 65535u) cyl = 65535u;
    if (cap && cyl == 0) cyl = 1;
    memset(w, 0, sizeof(w));
    w[0] = 0x045A; w[1] = (uint16_t) cyl; w[3] = cap ? 16 : 0; w[6] = cap ? 16 : 0;
    w[20] = 3; w[21] = 0; w[22] = 4; w[47] = 0x8001; w[49] = 0x0200; w[51] = 0x0200; w[53] = 0x0001;
    w[54] = (uint16_t) cyl; w[55] = w[3]; w[56] = w[6]; w[57] = (uint16_t) cap; w[58] = (uint16_t) (cap >> 16);
    w[60] = (uint16_t) cap; w[61] = (uint16_t) (cap >> 16);
    char serial[21], model[41];
    snprintf(serial, sizeof(serial), "%-20s", d->present ? "PICO6502-IDE" : "NO-IMAGE");
    snprintf(model, sizeof(model), "%-40s", d->present ? "pico6502 virtual IDE drive" : "pico6502 (no image mounted)");
    for (int i = 0; i < 10; i++) w[10 + i] = (uint16_t) (((uint8_t) serial[2 * i] << 8) | (uint8_t) serial[2 * i + 1]);
    for (int i = 0; i < 4; i++)  w[23 + i] = (uint16_t) ((i == 0 ? ('1' << 8) | '.' : i == 1 ? ('0' << 8) | '0' : (' ' << 8) | ' '));
    for (int i = 0; i < 20; i++) w[27 + i] = (uint16_t) (((uint8_t) model[2 * i] << 8) | (uint8_t) model[2 * i + 1]);
    for (int i = 0; i < 256; i++) s_scsi.buf[i] = (uint8_t) (w[i] & 0xFF);
}

// Command register written: decode the task file and run the command. A command arriving while a
// transfer is open abandons it (ADFS issues every sector twice and re-seeks each time).
static void __not_in_flash_func(ideExecute)(uint8_t cmd)
{
    if (s_scsi.phase != PH_BUSFREE)
        scsiBusFree();
    s_scsi.ideCmd = cmd; s_scsi.ideErr = 0; s_scsi.senseCode = SENSE_NONE; s_scsi.statusByte = 0;
    s_scsi.cmds++; s_scsi.ideCmds++;
    uint8_t  dh  = s_scsi.ideReg[6];
    uint32_t cyl = (uint32_t) s_scsi.ideReg[4] | ((uint32_t) s_scsi.ideReg[5] << 8);
    uint32_t n   = s_scsi.ideReg[2] ? s_scsi.ideReg[2] : 256u;
    uint32_t full;
    if (dh & 0x40)                                    // LBA mode: 28 bits.
        full = ((uint32_t) (dh & 0x0F) << 24) | (cyl << 8) | s_scsi.ideReg[3];
    else                                              // CHS with the programmed geometry (ADFS: 4 x 64).
    {
        uint32_t sec = s_scsi.ideReg[3] ? (uint32_t) s_scsi.ideReg[3] - 1u : 0u;
        full = (cyl * s_scsi.ideHeads + (dh & 0x0F)) * s_scsi.ideSpt + sec;
    }
    // ADFS drives: device bit 4 selects drives 0-1 or 2-3, the next block-address bits above the
    // 21-bit disc pick within the pair (JGH's four-drives-on-one-device setting uses two bits).
    uint8_t  drive = (uint8_t) ((((dh >> 4) & 1u) * 2u + ((full >> 21) & 3u)) & 3u);
    uint32_t lba   = full & (SCSI_LBA_MAX - 1u);
    s_scsi.lun = drive;
    t_ScsiDrive *d = &s_scsi.drv[drive];
    scsiTrace(ST_ATA, ((uint32_t) cmd << 16) | ((n & 0xFF) << 8) | drive);
    scsiTrace(ST_LBA, lba);
    switch (cmd)
    {
        case 0x20: case 0x21:                         // Read Sectors.
        case 0x40: case 0x41:                         // Read Verify Sectors (no data phase, so no dummy sector).
            if (!d->present || lba + n > d->capacity)
            {
                if (cmd >= 0x40) ideDone(IDE_ER_IDNF); else ideFailXfer(IDE_ER_IDNF, false);
                break;
            }
            if (cmd >= 0x40)                 { ideDone(0); break; }
            s_scsi.lba = lba; s_scsi.blocks = n; s_scsi.cmd = 0x08;
            s_scsi.reads++;
            scsiLoadSector();
            break;
        case 0x30: case 0x31:                         // Write Sectors.
            if (!d->present)                 { ideFailXfer(IDE_ER_IDNF, true); break; }
            if (d->readOnly)                 { ideFailXfer(IDE_ER_ABRT, true); break; }
            if (lba + n > d->capacity)       // a writable image grows (see Write(6)); a RAM disc has its size.
            {
                if (d->ram || lba + n > SCSI_LBA_MAX)  { ideFailXfer(IDE_ER_IDNF, true); break; }
                d->capacity = lba + n;
            }
            s_scsi.lba = lba; s_scsi.blocks = n; s_scsi.cmd = 0x0A;
            scsiDataOut(SCSI_SECTOR);
            break;
        case 0x91:                                    // Initialize Device Parameters: sectors/track, heads.
            s_scsi.ideSpt   = s_scsi.ideReg[3] ? s_scsi.ideReg[3] : 256u;
            s_scsi.ideHeads = (uint8_t) ((dh & 0x0F) + 1u);
            ideDone(0);
            break;
        case 0xEC:                                    // Identify Device: 256 bytes of data in.
            ideIdentify(drive);
            s_scsi.cmd = 0xEC;
            scsiDataIn(SCSI_SECTOR);
            break;
        case 0x90:                                    // Execute Diagnostics: device 0 passed.
            ideDone(0); s_scsi.ideErr = 0x01;
            break;
        case 0x00:                                    // NOP, Recalibrate, Seek, power modes, Flush Cache, Set Features,
        case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:   // Device Reset: nothing to do.
        case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F:
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
        case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE5: case 0xE6: case 0xE7: case 0xEA: case 0xEF: case 0x08:
            ideDone(0);
            break;
        default:
            s_scsi.evBadCmd = 1; s_scsi.evBadOp = cmd;
            ideDone(IDE_ER_ABRT);
            break;
    }
}

// Task file window ($FC40-$FC4F, the upper eight aliasing) - Core 1 bus handler.
static uint8_t *__not_in_flash_func(bbcIdeFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu;
    uint8_t reg = (uint8_t) (addr & 7);
    if (read)
    {
        uint8_t v;
        switch (reg)
        {
            // The data register outside a transfer reads as nothing: an IDE board has no latch, so the SCSI
            // ADFS presence test ($5A/$A5 written and read back) fails and that ROM keeps to the floppy
            // instead of waiting for ever on a SCSI selection the task file cannot answer.
            case 0:  v = (s_scsi.phase == PH_DATAIN) ? scsiReadData() : (s_scsi.anyPresent ? 0x00 : 0xFF); break;
            case 1:  v = s_scsi.anyPresent ? ideErrorByte() : 0xFF; break;
            case 7:  v = ideStatusByte(); break;
            default: v = s_scsi.anyPresent ? s_scsi.ideReg[reg] : 0xFF; break;
        }
        if (s_scsi.trace_on)
        {
            if (s_scsi.phase != s_scsi.trLastPhase) { s_scsi.trLastPhase = s_scsi.phase; s_scsi.trStatusN = 0; s_scsi.trDataN = 0; }
            if ((reg == 7 && s_scsi.trStatusN++ < 4) || (reg == 0 && s_scsi.trDataN++ < 4) || (reg != 0 && reg != 7))
                scsiTrace(ST_RD, ((uint32_t) reg << 8) | v);
        }
        return ((uint8_t *)(uintptr_t) v);
    }
    if (s_scsi.trace_on)
    {
        if (s_scsi.phase != s_scsi.trLastPhase) { s_scsi.trLastPhase = s_scsi.phase; s_scsi.trStatusN = 0; s_scsi.trDataN = 0; }
        if (reg != 0 || s_scsi.phase != PH_DATAOUT || s_scsi.trDataN++ < 4)
            scsiTrace(ST_WR, ((uint32_t) reg << 8) | data);
    }
    if (!s_scsi.anyPresent)                           // absent interface: writes go nowhere.
        return (NULL);
    switch (reg)
    {
        case 0:
            if (s_scsi.phase == PH_DATAOUT) scsiWriteData(data);
            else s_scsi.lastWrite = data;
            break;
        case 7:  ideExecute(data); break;
        default: s_scsi.ideReg[reg] = data; break;
    }
    return (NULL);
}

// Register window ($FC40-$FC43) - Core 1 bus handler. Nothing is passed to the bus: a real adapter at
// these addresses would be idle.
// ---------------------------------------------------------------------------------------------------
static uint8_t *__not_in_flash_func(bbcScsiFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu;
    uint8_t reg = (uint8_t) (addr & 3);
    if (read)
    {
        uint8_t v = 0xFF;
        if (reg == 0)
            v = scsiReadData();
        else if (reg == 1)
            v = (uint8_t) ((s_scsi.cd ? ST_CD : 0) | (s_scsi.io ? ST_IO : 0) | (s_scsi.req ? ST_REQ : 0) |
                           (s_scsi.irqFlag ? ST_IRQ : 0) | (s_scsi.bsy ? ST_BSY : 0) | (s_scsi.msg ? ST_MSG : 0));
        if (s_scsi.trace_on)                          // the first 4 status reads and 4 data bytes of each phase: a 256-byte
        {                                             // sector would otherwise flood the ring and bury the SEL/CMD/STAT entries.
            if (s_scsi.phase != s_scsi.trLastPhase) { s_scsi.trLastPhase = s_scsi.phase; s_scsi.trStatusN = 0; s_scsi.trDataN = 0; }
            if ((reg == 1 && s_scsi.trStatusN++ < 4) || (reg == 0 && s_scsi.trDataN++ < 4) || reg > 1)
                scsiTrace(ST_RD, ((uint32_t) reg << 8) | v);
        }
        return ((uint8_t *)(uintptr_t) v);
    }
    if (s_scsi.trace_on)
    {
        if (s_scsi.phase != s_scsi.trLastPhase) { s_scsi.trLastPhase = s_scsi.phase; s_scsi.trStatusN = 0; s_scsi.trDataN = 0; }
        if (reg != 0 || s_scsi.phase != PH_DATAOUT || s_scsi.trDataN++ < 4)
            scsiTrace(ST_WR, ((uint32_t) reg << 8) | data);
    }
    switch (reg)
    {
        case 0:  scsiWriteData(data); break;          // the data bus.
        case 1:  break;
        case 2:  scsiSelect(); break;                 // assert SEL.
        case 3:                                       // interrupt enable flag (bit 0): /IRQ follows REQ while set.
            s_scsi.irqEn = (uint8_t) (data & 1u);
            scsiSetReq(s_scsi.req);
            break;
        default: break;
    }
    return (NULL);
}

// ---------------------------------------------------------------------------------------------------
// Fast tick (Core 1): drains, completes pending transfers, flushes dirty blocks after they settle.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(BBCSCSI_FastTick)(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_scsi.enable)
        return;
    if (s_scsi.rdPending || s_scsi.wrPending || s_scsi.jobBusy)
        scsiDrain();
    if (s_scsi.fmtPending && !s_scsi.jobBusy)
    {
        if (s_scsi.phase != PH_BUSY || scsiPostJob(JOB_FORMAT, s_scsi.jobLun, scsiFormatJob))
            s_scsi.fmtPending = 0;                    // posted - or the host reset mid-format: abandoned.
    }
    if (s_scsi.waitRd && s_scsi.phase == PH_DATAIN)
        scsiLoadSector();
    if (s_scsi.waitWr && s_scsi.phase == PH_DATAOUT)
        scsiCommitSector();
    if (s_scsi.wrPending || s_scsi.dirtyCount == 0)
        return;
    // Settled dirty blocks go back to the image one at a time; a block the ROM is waiting on
    // (scsiSectorPtr found a dirty occupant) was already issued there.
    uint32_t nowMs = (uint32_t) (scsiNowUs() / 1000u);
    for (uint32_t n = 0; n < s_scsi.slots; n++)
    {
        uint32_t s = s_scsi.scanCursor;
        s_scsi.scanCursor = (s + 1u) % s_scsi.slots;
        if ((s_scsi.tag[s] & 0xC0000000u) == 0xC0000000u && (uint32_t) (nowMs - s_scsi.dirtyMs[s]) >= SCSI_FLUSH_SETTLE_MS)
        {
            scsiIssueWrite(s);
            return;
        }
    }
}

// The task file after a reset: the ATA signature (count 1, sector 1, cylinder 0), JGH's geometry.
static void ideReset(void)
{
    memset(s_scsi.ideReg, 0, sizeof(s_scsi.ideReg));
    s_scsi.ideReg[2] = 1; s_scsi.ideReg[3] = 1;
    s_scsi.ideErr = 0; s_scsi.ideCmd = 0;
    s_scsi.ideHeads = 4; s_scsi.ideSpt = 64;
}

// ---------------------------------------------------------------------------------------------------
// Configuration and lifecycle.
// ---------------------------------------------------------------------------------------------------
void BBCSCSI_SetConfig(uint8_t enable, uint32_t cacheKB)
{
    s_scsi.enable  = enable;
    s_scsi.cacheKB = cacheKB ? cacheKB : SCSI_CACHE_DEF_KB;
}

void BBCSCSI_SetChip(uint8_t ide)
{
    s_scsi.ide = ide ? 1u : 0u;
}

void BBCSCSI_SetDrive(uint8_t lun, const char *file, uint8_t readOnly)
{
    if (lun >= BBCSCSI_DRIVES) return;
    t_ScsiDrive *d = &s_scsi.drv[lun];
    memset(d->file, 0, sizeof(d->file));
    memset(d->dsc, 0, sizeof(d->dsc));
    memset(d->persist, 0, sizeof(d->persist));
    d->ramBytes = 0;
    if (file && file[0])
    {
        strncpy(d->file, file, sizeof(d->file) - 1);
        // "ram:<size>[:<persist>]": a disc in PSRAM (sized and formatted at init; the region is allocated
        // there, or by ChangeDrive). Its .dsc, when it has somewhere to live, sits beside the persist file.
        uint32_t ramBytes; char persist[112];
        if (AcornDisc_ParseRam(d->file, &ramBytes, persist, sizeof(persist)))
        {
            if (ramBytes > SCSI_LBA_MAX * SCSI_SECTOR) ramBytes = SCSI_LBA_MAX * SCSI_SECTOR;
            d->ramBytes = ramBytes;
            strncpy(d->persist, persist, sizeof(d->persist) - 1);
            if (d->persist[0]) strncpy(d->dsc, d->persist, sizeof(d->dsc) - 1);
        }
        else
            strncpy(d->dsc, d->file, sizeof(d->dsc) - 1);
        if (d->dsc[0])
        {
            ESP_replaceExt(d->dsc, sizeof(d->dsc), "dsc");
            if (strcmp(d->dsc, d->persist[0] ? d->persist : d->file) == 0)   // no extension to replace: append one.
            {
                size_t l = strlen(d->dsc);
                if (l + 4 < sizeof(d->dsc)) strcpy(d->dsc + l, ".dsc");
            }
        }
    }
    d->readOnly = readOnly;
}

// PSRAM for a RAM disc slot (init and ChangeDrive): from the pool, so a slot swapped back and forth
// reuses its region. Failure leaves the slot absent with the arena's message.
static void scsiRamAlloc(uint8_t lun)
{
    t_ScsiDrive *d = &s_scsi.drv[lun];
    d->ram = 0;
    if (!d->ramBytes) return;
    static const char *const ownerName[4] = { "BBC-SCSI RAM disc :0", "BBC-SCSI RAM disc :1", "BBC-SCSI RAM disc :2", "BBC-SCSI RAM disc :3" };
    uint32_t at = PsramArena_PoolAlloc(d->ramBytes, ownerName[lun & 3]);   // a literal: the arena keeps the pointer (see BBCFDC.c).
    if (at == PSRAM_ARENA_FAIL) { d->ramBytes = 0; return; }
    d->ram = at;
}

uint8_t BBCSCSI_RamCount(void)
{
    uint8_t n = 0;
    if (!s_scsi.enable) return (0);
    for (uint8_t lun = 0; lun < BBCSCSI_DRIVES; lun++)
        if (s_scsi.drv[lun].ram && s_scsi.drv[lun].present) n++;
    return (n);
}

int BBCSCSI_RamSave(void)
{
    int n = 0;
    if (!s_scsi.enable) return (0);
    for (uint8_t lun = 0; lun < BBCSCSI_DRIVES; lun++)
    {
        t_ScsiDrive *d = &s_scsi.drv[lun];
        if (!d->ram || !d->present || !d->persist[0]) continue;
        if (!d->ramDirty) { debugf("BBC SCSI: RAM disc :%u unchanged - '%s' not rewritten\n", lun, d->persist); continue; }
        watchdog_update();
        if (ESP_writeFile(d->persist, PSRAM_UNCACHED(&s_scsi.cpu->_PSRAM->RAM[d->ram]), (int) d->ramBytes))
        {
            d->ramDirty = 0; n++;
            debugf("BBC SCSI: RAM disc :%u saved to '%s' (%lu KB)\n", lun, d->persist, (unsigned long) (d->ramBytes / 1024u));
        }
        else
            debugf("BBC SCSI: RAM disc :%u - save to '%s' FAILED\n", lun, d->persist);
        watchdog_update();
    }
    return (n);
}

void BBCSCSI_Remap(t_M6502CPU *cpu)
{
    if (!s_scsi.enable)
        return;
    // The $FC00-$FDFF block (FRED and JIM) is physical until a device lives in it: promote it to a
    // per-byte PTR block, every other byte still the bus, our four registers the handler.
    if (((cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFC00;
        for (uint32_t a = 0xFC00; a <= 0xFDFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    // Real passthrough (web GUI "HD Unit: Real"): the whole window is the host's own 1 MHz bus hardware,
    // so every byte goes back to physical and the handlers come off.
    for (uint32_t a = 0xFC40; a <= 0xFC4F; a++)
    {
        bool ours = !s_scsi.real && (a <= (s_scsi.ide ? 0xFC4Fu : 0xFC43u));   // the IDE board does not decode A3: $FC48-$FC4F alias.
        cpu->_PSRAM->memPtr[a] = ours ? ((MEMBANK_TYPE_FUNC << 24) | 0xFC00) : ((MEMBANK_TYPE_PHYSICAL << 24) | a);
        M6502_SET_MEMIO(cpu, a, ours ? (s_scsi.ide ? bbcIdeFunc : bbcScsiFunc) : NULL);
    }
}

// Deck mode from the web GUI: real = the host's own Winchester hardware answers the window, the virtual
// drives are inert (their images stay mounted and come back untouched when switched to virtual again).
void BBCSCSI_SetReal(t_M6502CPU *cpu, uint8_t real)
{
    if (!s_scsi.enable)
        return;
    s_scsi.real = real ? 1u : 0u;
    g_hdMode    = s_scsi.real;
    scsiBusFree();
    BBCSCSI_Remap(cpu);
    debugf("BBC %s: unit %s\n", s_scsi.ide ? "IDE" : "SCSI", s_scsi.real ? "REAL - $FC40 window passed to the host's hardware" : "VIRTUAL - SD images");
}

uint8_t BBCSCSI_Real(void) { return (s_scsi.real); }

// Image swap from the web GUI (Core 0, the 6502 held): the drive's dirty blocks go to its old image,
// its cache entries are dropped, the new file is sized and mounted. "" empties the slot.
void BBCSCSI_ChangeDrive(t_M6502CPU *cpu, int lun, const char *file)
{
    (void) cpu;
    if (!s_scsi.enable || lun < 0 || lun >= BBCSCSI_DRIVES)
        return;
    if (s_scsi.jobBusy)
    {
        debugf("BBC SCSI: drive :%d busy (format / geometry store running) - image change refused, try again shortly\n", lun);
        return;
    }
    t_ScsiDrive *d = &s_scsi.drv[lun];
    for (uint32_t s = 0; s < s_scsi.slots; s++)
    {
        if (!(s_scsi.tag[s] & 0x80000000u) || ((s_scsi.tag[s] >> 24) & 3u) != (uint32_t) lun)
            continue;
        if ((s_scsi.tag[s] & 0x40000000u) && d->present)
        {
            uint32_t block = s_scsi.tag[s] & 0x00FFFFFFu;
            if (!ESP_writeSector(d->file, (int) (block * SCSI_BLOCK), scsiSlotPtr(s), (int) SCSI_BLOCK))
                debugf("BBC SCSI: drive :%d flush of block %lu to '%s' failed\n", lun, (unsigned long) block, d->file);
            if (s_scsi.dirtyCount) s_scsi.dirtyCount--;
        }
        s_scsi.tag[s] = 0;
    }
    if (s_scsi.rdPending && ((s_scsi.rdKey >> 24) & 3u) == (uint32_t) lun) s_scsi.rdDrop = 1;
    if (s_scsi.rdFailKey && ((s_scsi.rdFailKey >> 24) & 3u) == (uint32_t) lun) s_scsi.rdFailKey = 0;
    if (s_scsi.phase != PH_BUSFREE && s_scsi.lun == (uint8_t) lun)
        scsiBusFree();                                // a command in flight on this drive is abandoned.
    if (d->ram) { PsramArena_PoolFree(d->ram); d->ram = 0; }   // a RAM disc going away: its region back to the pool.
    BBCSCSI_SetDrive((uint8_t) lun, file, 0);
    scsiRamAlloc((uint8_t) lun);
    strncpy(d->rdMsg.sectorOp.filename, d->file, MAX_IC_FILENAME_LEN - 1);
    d->rdMsg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
    strncpy(d->wrMsg.sectorOp.filename, d->file, MAX_IC_FILENAME_LEN - 1);
    d->wrMsg.sectorOp.filename[MAX_IC_FILENAME_LEN - 1] = '\0';
    scsiMountLun((uint8_t) lun);
    {
        uint8_t any = 0;
        for (uint8_t l = 0; l < BBCSCSI_DRIVES; l++)
            if (s_scsi.drv[l].present) any = 1;
        s_scsi.anyPresent = any;
    }
    if (!d->file[0])
        debugf("BBC SCSI: drive :%d <- (empty)\n", lun);
    else if (!d->present)
        debugf("BBC SCSI: drive :%d <- '%s' is missing or unreadable - the drive reads as absent\n", lun, d->file);
    else
        debugf("BBC SCSI: drive :%d <- '%s' (%lu sectors in the file, %lu KB disc%s)\n", lun, d->file,
               (unsigned long) d->sectors, (unsigned long) (d->capacity / 4u), d->readOnly ? ", read-only" : "");
}

// INF: the image configured for each ADFS drive slot (web GUI "Hard Disc" menu rows).
static void scsiNameHook(int slot, char *buf, int len)
{
    if (slot < 0 || slot >= BBCSCSI_DRIVES || len <= 0) return;
    strncpy(buf, s_scsi.drv[slot].file, (size_t) len - 1);
    buf[len - 1] = '\0';
}

void BBCSCSI_Init(t_M6502CPU *cpu)
{
    if (!s_scsi.enable)
        return;
    s_scsi.cpu = cpu;
    for (uint8_t lun = 0; lun < BBCSCSI_DRIVES; lun++)   // RAM discs first: the cache takes what they leave.
        scsiRamAlloc(lun);
    // Cache from the arena: what was asked for, trimmed to what is left (at least the minimum).
    {
        uint32_t want = s_scsi.cacheKB * 1024u;
        if (want > SCSI_SLOTS_MAX * SCSI_BLOCK) want = SCSI_SLOTS_MAX * SCSI_BLOCK;
        uint32_t room = PsramArena_Largest() & ~(PSRAM_ARENA_ALIGN - 1u);
        if (want > room) want = room;
        if (want < SCSI_CACHE_MIN_KB * 1024u)
        {
            debugf("BBC SCSI: %lu KB of PSRAM left for the cache (%lu KB minimum) - interface disabled; disable another interface or shrink its cache\n",
                   (unsigned long) (room / 1024u), (unsigned long) SCSI_CACHE_MIN_KB);
            s_scsi.enable = 0;
            return;
        }
        uint32_t at = PsramArena_Alloc(want, "BBC-SCSI block cache");
        if (at == PSRAM_ARENA_FAIL) { s_scsi.enable = 0; return; }
        s_scsi.cacheBase = at;
        uint32_t tr = PsramArena_Alloc(SCSI_TRACE_N * sizeof(uint32_t), "BBC-SCSI trace ring");
        s_scsi.trace = (tr == PSRAM_ARENA_FAIL) ? NULL : (uint32_t *) PSRAM_UNCACHED(&cpu->_PSRAM->RAM[tr]);
        s_scsi.slots     = want / SCSI_BLOCK;
    }
    for (uint8_t lun = 0; lun < BBCSCSI_DRIVES; lun++)
    {
        t_ScsiDrive *d = &s_scsi.drv[lun];
        memset(&d->rdMsg, 0, sizeof(d->rdMsg));
        d->rdMsg.type = MSG_READ_SECTOR; d->rdMsg.context = &s_scsi;
        strncpy(d->rdMsg.sectorOp.filename, d->file, MAX_IC_FILENAME_LEN - 1);
        d->wrMsg = d->rdMsg; d->wrMsg.type = MSG_WRITE_SECTOR;
    }
    memset(s_scsi.tag, 0, sizeof(s_scsi.tag));
    s_scsi.dirtyCount = 0; s_scsi.rdPending = 0; s_scsi.wrPending = 0; s_scsi.rdFailKey = 0; s_scsi.jobBusy = 0;
    s_scsi.needMount = 1;                             // sized from the poll once the SD link is up (Core 0 job).
    scsiBusFree();
    s_scsi.irqEn = 0;
    ideReset();
    s_scsi.real = 0; s_scsi.rdDrop = 0;
    BBCSCSI_Remap(cpu);
    g_hdNameHook = scsiNameHook;                      // web GUI "Hard Disc" menu: names, slot count, mode, controller.
    g_hdDrives   = BBCSCSI_DRIVES;
    g_hdMode     = 0;
    g_hdChip     = s_scsi.ide;
    s_scsi.evInit = 1;
}

void BBCSCSI_HostReset(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_scsi.enable)
        return;
    scsiBusFree();                                    // the adapter is on /RES; the cache and a running job are not.
    s_scsi.irqEn = 0;
    ideReset();
    s_scsi.fmtPending = 0;                            // a format in progress ends with its current chunk.
    s_scsi.evReset = 1;
}

uint8_t BBCSCSI_Enabled(void) { return (s_scsi.enable); }

// ---------------------------------------------------------------------------------------------------
// Poll (Core 1, top-level stack): the Core 0 job posts and the reporting.
// ---------------------------------------------------------------------------------------------------
static void scsiReportDrives(void)
{
    for (uint8_t lun = 0; lun < BBCSCSI_DRIVES; lun++)
    {
        t_ScsiDrive *d = &s_scsi.drv[lun];
        if (!d->file[0])
            continue;
        if (d->present && d->ram)
        {
            debugf("BBC SCSI: drive :%u = RAM disc, %lu KB in PSRAM%s%s%s\n", lun, (unsigned long) (d->ramBytes / 1024u),
                   d->persist[0] ? " - persist '" : " (not persisted)", d->persist[0] ? d->persist : "", d->persist[0] ? "'" : "");
            if (d->ramLoadState == 1)      debugf("BBC SCSI:   loaded from the persist file (%lu bytes)\n", (unsigned long) d->ramLoaded);
            else if (d->ramLoadState == 2) debugf("BBC SCSI:   persist load stopped after %lu bytes - the rest is blank\n", (unsigned long) d->ramLoaded);
            else if (d->ramLoadState == 3) debugf("BBC SCSI:   persist file not found - formatted empty; a save creates it\n");
            d->ramLoadState = 0;
            continue;
        }
        if (d->present)
            debugf("BBC SCSI: drive :%u = '%s' (%lu sectors, %lu KB%s%s%s)\n", lun, d->file, (unsigned long) d->sectors,
                   (unsigned long) (d->sectors / 4u), d->readOnly ? ", read-only" : "", d->dscValid ? ", .dsc" : ", geometry synthesised",
                   d->probed ? ", sized by probing - update the ESP32 firmware (no STAT command)" : "");
        if (d->present && d->capacity > d->sectors)
            debugf("BBC SCSI:   the disc is %lu sectors (%lu KB) by its free-space map / .dsc: the tail reads as zeros and the file grows on write\n",
                   (unsigned long) d->capacity, (unsigned long) (d->capacity / 4u));
        if (!d->present)
            debugf("BBC SCSI: drive :%u = '%s' NOT FOUND or empty\n", lun, d->file);
    }
    if (!s_scsi.anyPresent)
        debugf("BBC %s: no image mounted - the interface is hidden (presence test fails, ADFS uses the floppy)\n", s_scsi.ide ? "IDE" : "SCSI");
}

void BBCSCSI_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_scsi.enable)
        return;
    if (s_scsi.evInit)
    {
        s_scsi.evInit = 0;
        if (s_scsi.ide)
            debugf("BBC IDE: virtual 8-bit IDE interface at $FC40-$FC47 (JGH / RetroClinic; ADFS 1.33/1.53 IDE drives :0-:3 - :0,:1 device 0, :2,:3 device 1), %lu-block cache\n", (unsigned long) s_scsi.slots);
        else
            debugf("BBC SCSI: virtual Acorn SCSI host adapter at $FC40-$FC43 (ADFS Winchester :0-:3), %lu-block cache\n", (unsigned long) s_scsi.slots);
    }
    if (s_scsi.needMount && g_servicesReady && scsiPostJob(JOB_MOUNT, 0, scsiMountJob))
        s_scsi.needMount = 0;
    if (s_scsi.evMount)
    {
        s_scsi.evMount = 0;
        scsiReportDrives();
    }
    if (s_scsi.evReset)   { s_scsi.evReset = 0;   debugf("BBC SCSI: adapter reset by the host\n"); }
    if (s_scsi.evFormat)  { s_scsi.evFormat = 0;  debugf("BBC SCSI: drive :%u formatted (%lu sectors zeroed)\n", s_scsi.jobLun, (unsigned long) s_scsi.fmtDone); }
    if (s_scsi.evJobFail) { s_scsi.evJobFail = 0; debugf("BBC SCSI: SD write failed during Format Unit / Mode Select on drive :%u\n", s_scsi.jobLun); }
    if (s_scsi.evBadCmd)  { s_scsi.evBadCmd = 0;  debugf(s_scsi.ide ? "BBC IDE: unsupported ATA command $%02X - aborted\n" : "BBC SCSI: unsupported command $%02X - check condition returned\n", s_scsi.evBadOp); }
    if (s_scsi.evReadErr)
    {
        s_scsi.evReadErr = 0;
        debugf("BBC SCSI: block read failed - drive :%u offset %lu ('%s' present and long enough?)\n",
               (unsigned) ((s_scsi.rdKey >> 24) & 3u), (unsigned long) ((s_scsi.rdKey & 0x00FFFFFFu) * SCSI_BLOCK), s_scsi.drv[(s_scsi.rdKey >> 24) & 3u].file);
    }
    if (s_scsi.evWriteErr)
    {
        s_scsi.evWriteErr = 0;
        debugf("BBC SCSI: block write failed - drive :%u offset %lu\n", (unsigned) ((s_scsi.wrKey >> 24) & 3u), (unsigned long) ((s_scsi.wrKey & 0x00FFFFFFu) * SCSI_BLOCK));
    }
    if (s_scsi.trace_on)
    {
        static const char *kn[] = {"?", "CMD", "STAT", "FETCH", "FLUSH", "RDONE", "WDONE", "JOB", "SEL", "WR", "RD", "ATA", "LBA"};
        char line[120]; int ll = 0;
        if ((uint16_t) (s_scsi.trHead - s_scsi.trTail) > SCSI_TRACE_N)
        {
            debugf("SCSI: [trace overflow - %u entries lost]\n", (unsigned) ((uint16_t) (s_scsi.trHead - s_scsi.trTail) - SCSI_TRACE_N));
            s_scsi.trTail = (uint16_t) (s_scsi.trHead - SCSI_TRACE_N);
        }
        while (s_scsi.trTail != s_scsi.trHead)
        {
            uint32_t e = s_scsi.trace[s_scsi.trTail & (SCSI_TRACE_N - 1)];
            s_scsi.trTail++;
            uint8_t k = (uint8_t) (e >> 24);
            ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %s:%06lX", k < 13 ? kn[k] : "?", (unsigned long) (e & 0x00FFFFFFu));
            if (ll > 90) { debugf("SCSI:%s\n", line); ll = 0; line[0] = '\0'; }
        }
        if (ll > 0) debugf("SCSI:%s\n", line);
    }
}

// ---------------------------------------------------------------------------------------------------
// Debug shell.
// ---------------------------------------------------------------------------------------------------
void BBCSCSI_DbgStatus(void)
{
    if (!s_scsi.enable)
    {
        debugf("BBC SCSI: interface not enabled\n");
        return;
    }
    static const char *pn[] = {"bus free", "command", "data in", "data out", "status", "message", "busy (Core 0 job)"};
    debugf("BBC %s: unit %s\n", s_scsi.ide ? "IDE" : "SCSI", s_scsi.real ? "REAL (passthrough - the host's hardware answers $FC40)" : "VIRTUAL (SD images)");
    scsiReportDrives();
    if (s_scsi.ide)
        debugf("BBC IDE: task file - count $%02X sector $%02X cylinder $%02X%02X drive/head $%02X, status $%02X error $%02X, last command $%02X, geometry %u heads x %u sectors, %lu ATA commands\n",
               s_scsi.ideReg[2], s_scsi.ideReg[3], s_scsi.ideReg[5], s_scsi.ideReg[4], s_scsi.ideReg[6], ideStatusByte(), ideErrorByte(), s_scsi.ideCmd,
               s_scsi.ideHeads, s_scsi.ideSpt, (unsigned long) s_scsi.ideCmds);
    debugf("BBC SCSI: phase %s, cmd $%02X lun %u lba %lu blocks %lu ofs %u/%u, REQ %u BSY %u C/D %u I/O %u MSG %u IRQ %u (enabled %u), sense $%02X\n",
           pn[s_scsi.phase <= PH_BUSY ? s_scsi.phase : 0], s_scsi.cmd, s_scsi.lun, (unsigned long) s_scsi.lba, (unsigned long) s_scsi.blocks,
           s_scsi.ofs, s_scsi.len, s_scsi.req, s_scsi.bsy, s_scsi.cd, s_scsi.io, s_scsi.msg, s_scsi.irqFlag, s_scsi.irqEn, s_scsi.senseCode);
    debugf("BBC SCSI: %lu commands - TUR %lu sense %lu format %lu read %lu write %lu seek %lu translate %lu modesel %lu modesense %lu start/stop %lu verify %lu other %lu\n",
           (unsigned long) s_scsi.cmds, (unsigned long) s_scsi.opHist[0], (unsigned long) s_scsi.opHist[1], (unsigned long) s_scsi.opHist[2],
           (unsigned long) s_scsi.opHist[3], (unsigned long) s_scsi.opHist[4], (unsigned long) s_scsi.opHist[5], (unsigned long) s_scsi.opHist[6],
           (unsigned long) s_scsi.opHist[7], (unsigned long) s_scsi.opHist[8], (unsigned long) s_scsi.opHist[9], (unsigned long) s_scsi.opHist[10],
           (unsigned long) s_scsi.opHist[11]);
    debugf("BBC SCSI: cache %lu slots, %lu hits / %lu fetches (%lu zero-filled beyond the file), %lu sectors written, %lu dirty, %lu flushed, %lu errors%s%s%s\n",
           (unsigned long) s_scsi.slots, (unsigned long) s_scsi.hits, (unsigned long) s_scsi.fetches, (unsigned long) s_scsi.zeroFills, (unsigned long) s_scsi.writes,
           (unsigned long) s_scsi.dirtyCount, (unsigned long) s_scsi.flushes, (unsigned long) s_scsi.errors,
           s_scsi.rdPending ? " [read in flight]" : "", s_scsi.wrPending ? " [write in flight]" : "", s_scsi.jobBusy ? " [Core 0 job running]" : "");
}

// bbc scsi dump <drive> <sector>: the sector as the ROM reads it - from the cache when its block is
// there (dirty = not yet on the card), else from the image. Sectors 0 and 1 are checked as ADFS checks
// its free-space map at a SAVE (the running sum with carry over bytes &FE..&00 must land in byte &FF).
void BBCSCSI_DbgDump(uint8_t lun, uint32_t lba)
{
    static uint8_t sec[SCSI_SECTOR] __attribute__((aligned(4)));
    if (!s_scsi.enable)                      { debugf("BBC SCSI: interface not enabled\n"); return; }
    if (lun >= BBCSCSI_DRIVES || !s_scsi.drv[lun].present) { debugf("BBC SCSI: drive :%u has no image\n", lun); return; }
    t_ScsiDrive *d    = &s_scsi.drv[lun];
    uint32_t     key  = scsiKey(lun, lba >> 1), slot = scsiSlotOf(key);
    const char  *src;
    if (d->ram)
    {
        if (lba >= d->sectors) { debugf("BBC SCSI: sector %lu is beyond the RAM disc\n", (unsigned long) lba); return; }
        memcpy(sec, PSRAM_UNCACHED(&s_scsi.cpu->_PSRAM->RAM[d->ram + lba * SCSI_SECTOR]), SCSI_SECTOR);
        src = d->ramDirty ? "the RAM disc (changed since the last save)" : "the RAM disc";
    }
    else if ((s_scsi.tag[slot] & 0x80000000u) && (s_scsi.tag[slot] & 0x03FFFFFFu) == key)
    {
        memcpy(sec, scsiSlotPtr(slot) + (lba & 1u) * SCSI_SECTOR, SCSI_SECTOR);
        src = (s_scsi.tag[slot] & 0x40000000u) ? "the cache (DIRTY - not yet written to the card)" : "the cache (clean)";
    }
    else if (lba >= d->sectors)
    {
        memset(sec, 0, SCSI_SECTOR);
        src = "beyond the file (zeros)";
    }
    else if (ESP_readFileAt(d->file, lba * SCSI_SECTOR, sec, SCSI_SECTOR) != (int) SCSI_SECTOR)
    {
        debugf("BBC SCSI: read of '%s' at %lu failed\n", d->file, (unsigned long) (lba * SCSI_SECTOR));
        return;
    }
    else
        src = "the image file";
    debugf("BBC SCSI: drive :%u sector %lu ($%06lX) from %s - '%s', %lu sectors in the file, capacity %lu\n",
           lun, (unsigned long) lba, (unsigned long) lba, src, d->file, (unsigned long) d->sectors, (unsigned long) d->capacity);
    for (uint32_t i = 0; i < SCSI_SECTOR; i += 16)
    {
        char line[96]; int ll = snprintf(line, sizeof(line), "  %02lX:", (unsigned long) i);
        for (uint32_t j = 0; j < 16; j++) ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %02X", sec[i + j]);
        ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, "  ");
        for (uint32_t j = 0; j < 16; j++) ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, "%c", (sec[i + j] >= 0x20 && sec[i + j] < 0x7F) ? sec[i + j] : '.');
        debugf("%s\n", line);
    }
    if (lba < 2)
    {
        uint32_t a = 0xFF;                        // ADFS: A=&FF, C=0, then ADC of bytes &FE down to &00.
        for (int i = 0xFE; i >= 0; i--) a = (a & 0xFFu) + sec[i] + (a >> 8);
        a &= 0xFFu;
        debugf("  ADFS free-space map sector %lu: checksum byte &FF = $%02X, ADFS computes $%02X - %s\n",
               (unsigned long) lba, sec[0xFF], (unsigned) a, (a == sec[0xFF]) ? "GOOD" : "BAD (ADFS says 'Bad FS map')");
        if (lba == 0)
            debugf("  first free space at sector &%06lX, disc size &%06lX sectors (%lu KB)\n",
                   (unsigned long) (sec[0] | (sec[1] << 8) | (sec[2] << 16)),
                   (unsigned long) (sec[0xFC] | (sec[0xFD] << 8) | (sec[0xFE] << 16)),
                   (unsigned long) ((sec[0xFC] | (sec[0xFD] << 8) | (sec[0xFE] << 16)) / 4u));
        else
            debugf("  first free length &%06lX sectors, disc id $%02X%02X, boot option %u, map end pointer &%02X (%u entries)\n",
                   (unsigned long) (sec[0] | (sec[1] << 8) | (sec[2] << 16)), sec[0xFC], sec[0xFB], sec[0xFD], sec[0xFE], sec[0xFE] / 3u);
    }
}

void BBCSCSI_DbgTrace(int on)
{
    s_scsi.trace_on = (uint8_t) (on != 0);
    s_scsi.trTail = s_scsi.trHead;
    debugf("BBC SCSI: trace %s\n", on ? "ON (selection, commands, status, fetch/flush, jobs)" : "off");
}
