/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCMMC.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual MMFS card for the BBC persona: an SD card behind the User Port.
//
//                  MMFS (the "User port connected, non-turbo" build) talks to its SD card through the
//                  User VIA ($FE60-$FE7F) in SPI mode with the card permanently selected:
//                    - SENDING a byte is bit-banged on port B, MSB first: ORB <- PB0 = data bit with
//                      PB1 (SCLK) low, then ORB <- the same with PB1 high. The card samples MOSI on
//                      the rising edge of PB1.
//                    - RECEIVING a byte uses the 6522 SHIFT REGISTER: the ROM puts the SR in mode 2
//                      (shift in under phi2, CB1 becomes the clock output and is wired to PB1/SCLK,
//                      which the ROM switches to an input), MISO arrives on CB2. Reading SR starts an
//                      8-clock burst, IFR bit 2 sets on completion, the ROM polls IFR, then reads SR -
//                      which both returns the byte and starts the next burst. MOSI (PB0) stays high so
//                      the card sees $FF during reads.
//                    - IER is written $1C (SR/CB1/CB2 interrupts DISABLED), so no interrupts are
//                      involved - everything is polled.
//                  The card side is the usual SPI subset: 80 dummy clocks, CMD0, CMD8 (SD v2 probe),
//                  ACMD41 (or CMD1 for MMC), CMD58 (OCR - the CCS bit selects block addressing),
//                  CMD16 (512), then single-block CMD17 reads and CMD24 writes only. MMFS finds its
//                  image by reading sector 0 (optional MBR), the FAT16/FAT32 boot sector, and the first
//                  16 root-directory entries for "BEEB    MMB", and takes the file's first cluster as a
//                  CONTIGUOUS run - it never walks the FAT.
//
//                  This driver virtualises exactly that:
//                    1. A PARTIAL User VIA overlay. Port B (ORB/DDRB), the shift register, the SR mode
//                       bits of ACR, and IFR/IER bit 2 are virtual. Everything else - port A (the
//                       printer), CA1/CA2, both timers, PCR and the other interrupt bits - passes
//                       through to the real VIA, because other software lives there. PORT B WRITES ARE
//                       NEVER PASSED TO THE BUS: the machine has a physical MMFS card on the user port,
//                       and a virtual write echoed onto PB0/PB1 would be executed by the real card too.
//                       The SR mode bits are masked off the ACR the real VIA sees, and IER bit 2 is
//                       masked, so the real chip never shifts or interrupts on our account.
//                    2. An SPI SD card state machine (idle/command/response/read/write/busy) that
//                       advertises an SDHC card, so MMFS addresses 512-byte blocks.
//                    3. A FAT16 FACADE: the card presents a synthetic boot sector, FAT and a root
//                       directory whose first entry is BEEB.MMB, contiguous from cluster 2. Blocks in
//                       the data area map straight onto byte offsets of the MMB file on the SD card -
//                       the MMB (up to 100MB for 511 discs) never has to fit in PSRAM.
//                    4. A direct-mapped PSRAM block cache with WRITE-BACK: data blocks are fetched with
//                       MSG_READ_SECTOR (one in flight), writes land in the cache and are flushed with
//                       MSG_WRITE_SECTOR after a short settle (the deferred-schedule behaviour of the
//                       Z80 floppy drivers, at sector granularity). Intercore traffic is issued from the
//                       VIA handlers and serviced by the fast tick; responses are PEEKED and only
//                       removed when they are ours, so the other drivers' responses are never disturbed.
//
//                  Stack rule (inherited from BBCCMT): the FUNC handlers and the fast tick run inside
//                  or just outside m6502_run on Core 1 - NO debugf there. They record events; the poll
//                  (top-level stack) reports them.
//
//                  DIRECTORY MODE (MMFS2 / MM32, Oct 2026). MMFS2 keeps no MMB: it wants a FAT32 card
//                  with the disc images as plain .SSD/.DSD files, in directories (*DDIR, *DCAT, *DIN
//                  <name>). Its MM32 code (mm32_init_dos) insists on 512-byte sectors, the root
//                  directory at cluster 2 and a FAT of 512..65535 sectors, walks REAL cluster chains
//                  (read_fat, fragments), reads 8.3 directory entries only (long-name, hidden, system
//                  and volume entries are skipped), decides SSD/DSD by the extension and never writes
//                  the FAT (lock/unlock/rename rewrite a directory sector). So when the configured
//                  path is a DIRECTORY rather than an .mmb file, the card is a FAT32 FACADE of that
//                  directory tree on the pico's SD card: a catalogue (PSRAM, built on Core 0 from the
//                  ESP32's paged listings) assigns every file and sub-directory a contiguous cluster
//                  run and an 8.3 name (Windows-style ~n when a long name has to be shortened), and
//                  Core 1 synthesises the boot sector, FSInfo, FAT and directory sectors from it on
//                  demand; file clusters map to byte offsets of the real file (read/written through
//                  the same block cache as the MMB). The geometry is FIXED (4K clusters, a 1024-sector
//                  FAT, root at cluster 2) so the LBA_FAT/LBA_DATA the ROM keeps in its workspace stay
//                  valid across a rescan. A BEEB.MMB in the root is listed first, so the original MMFS
//                  (which scans the first 16 root entries for it and takes it as contiguous) finds it
//                  on the same card: one card directory serves both ROM generations.
//
//                  TurboMMC writes: the "T" ROM builds send bytes with the shift register in MODE 6
//                  (CB2 = MOSI, 8 clocks on CB1 per SR write); the SR write path clocks those bits
//                  into the card. The PB2-4 buffer-select lines they drive are ignored (never passed
//                  to the bus).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//                  Oct 2026 v1.1 - Directory mode (FAT32 facade of an SD directory for MMFS2/MM32),
//                                  turbo (SR mode 6) writes, catalogue shell commands.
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

#include "drivers/Acorn/BBCMMC.h"
#include <ctype.h>

extern volatile uint8_t g_servicesReady;              // SD link up (M6502CPU.c POR supervisor).

// PSRAM block cache: 256K = 512 x 512-byte slots, direct-mapped by block number, placed by the
// PSRAM arena at init. Accessed through the uncached alias only (PSRAM_UNCACHED): Core 0 fills
// slots through the intercore messages and Core 1 serves them - one window, no coherence hazard,
// no cache pressure on the core-0 code lines (the BBCCMT lesson). A second 128K allocation holds
// the directory-mode CATALOGUE (1024 x 128-byte entries), same discipline.
#define MMC_CACHE_MAX    0x040000u
#define MMC_SLOTS        (MMC_CACHE_MAX / 512u)
#define MMC_CAT_MAX      0x020000u
#define MMC_CAT_ENTRIES  (MMC_CAT_MAX / 128u)
static uint32_t s_mmcCacheBase = PSRAM_ARENA_BASE;   // RAM[] offsets (PsramArena_Alloc in BBCMMC_Init).
static uint32_t s_mmcCatBase   = PSRAM_ARENA_BASE;

#define MMC_FLUSH_SETTLE_MS  300u    // a dirty block is written this long after its last update.
#define MMC_TRACE_N          256

// User VIA register offsets.
#define VIA_ORB   0x0
#define VIA_DDRB  0x2
#define VIA_SR    0xA
#define VIA_ACR   0xB
#define VIA_IFR   0xD
#define VIA_IER   0xE

// FAT16 facade geometry (512-byte sectors). The MMB is sized for the full 511-disc file so the FAT
// is valid whatever the real file's length; MMFS only ever uses the file's FIRST sector.
#define FAT_SPC          8u                                   // sectors per cluster (4K).
#define MMB_DISCS        511u
#define MMB_DISC_BYTES   204800u
#define MMB_BYTES        (8192u + MMB_DISCS * MMB_DISC_BYTES) // 104,665,088
#define FAT_CLUSTERS     ((MMB_BYTES + FAT_SPC * 512u - 1u) / (FAT_SPC * 512u))
#define FAT_SPF          (((FAT_CLUSTERS + 2u) * 2u + 511u) / 512u)
#define FAT_RESERVED     1u
#define FAT_ROOT_SECTORS 1u
#define FAT_FAT_SECTOR   FAT_RESERVED
#define FAT_ROOT_SECTOR  (FAT_RESERVED + FAT_SPF)
#define FAT_DATA_SECTOR  (FAT_ROOT_SECTOR + FAT_ROOT_SECTORS)
#define FAT_TOTAL        (FAT_DATA_SECTOR + FAT_CLUSTERS * FAT_SPC)

// FAT32 facade geometry (directory mode). FIXED: the ROM caches LBA_FAT/LBA_DATA across BREAK, so a
// rescan that changed them would strand it. 4K clusters; a 1024-sector FAT = 131,072 entries, which
// satisfies MM32's "FAT >= 512 sectors" test and holds 1024 images (an SSD is 50 clusters, a DSD 100).
#define F32_RESERVED     32u
#define F32_SPC          8u
#define F32_FAT_SECTORS  1024u
#define F32_FAT_SECTOR   F32_RESERVED
#define F32_DATA_SECTOR  (F32_RESERVED + F32_FAT_SECTORS)
#define F32_MAX_CLUSTERS (F32_FAT_SECTORS * 128u - 2u)      // clusters 2..131071.
#define F32_TOTAL        (F32_DATA_SECTOR + F32_MAX_CLUSTERS * F32_SPC)
#define F32_ROOT_CLUST   2u
#define F32_EOC          0x0FFFFFFFu
#define F32_SSD_BYTES    204800u
#define F32_DSD_BYTES    409600u

// Catalogue entry (PSRAM, 128 bytes). Entries are appended in scan order and clusters are handed out
// in the same order, so the table is sorted by cluster: Core 1 finds a block's owner by bisection.
// A directory's children are contiguous (childFirst..childFirst+childCount-1).
enum { MMC_KIND_OTHER = 0, MMC_KIND_SSD, MMC_KIND_DSD, MMC_KIND_MMB, MMC_KIND_DIR };
#define MMC_REL_LEN      96
typedef struct __attribute__((packed))
{
    char     rel[MMC_REL_LEN];        // path relative to the base directory ("" = the root).
    uint8_t  sname[11];               // 8.3 name, space padded, as the directory entry shows it.
    uint8_t  attr;                    // FAT attributes: 0x10 directory, 0x01 read-only, 0x20 archive.
    uint32_t clust;                   // first cluster of the run.
    uint32_t size;                    // file bytes (grows when the ROM writes past the end); 0 for a directory.
    uint16_t nclust;                  // clusters in the run.
    uint16_t parent;                  // containing directory's index (the root's is 0).
    uint16_t childFirst;              // directory: first child...
    uint16_t childCount;              // ...and how many.
    uint8_t  kind;                    // MMC_KIND_*.
    uint8_t  pad[3];
} t_MmcEnt;
_Static_assert(sizeof(t_MmcEnt) == 128, "catalogue entry must be 128 bytes");

// What a card block maps to in directory mode.
enum { MAP_NONE = 0, MAP_VBR, MAP_FSINFO, MAP_ZERO, MAP_FAT, MAP_DIR, MAP_FILE };
typedef struct
{
    uint8_t  kind;
    uint8_t  sec;                     // sector within the cluster (data area).
    uint16_t ent;                     // owning catalogue entry (MAP_DIR/MAP_FILE).
    uint32_t clust;                   // cluster (data area) / FAT sector index (MAP_FAT).
    uint32_t ofs;                     // byte offset within the file (MAP_FILE) / entry index base (MAP_DIR).
} t_MmcMap;

static struct
{
    // Config.
    uint8_t  enable;
    uint8_t  format;                  // 0 auto (by extension), 1 MMB file, 2 directory.
    uint8_t  dirMode;                 // resolved: 1 = FAT32 facade of a directory (MMFS2), 0 = BEEB.MMB (FAT16).
    char     file[112];               // the MMB file, or the base directory (no trailing '/').
    uint8_t  baseLen;
    t_M6502CPU *cpu;
    // Catalogue (directory mode).
    volatile uint8_t catReady;        // Core 1 may use the table (ACMD41 stays idle until it is).
    volatile uint8_t needScan;        // the poll posts the scan job when the SD link is up and the cache is quiet.
    volatile uint8_t scanBusy;        // the scan job is running on Core 0.
    uint16_t catCount;                // entries in use.
    uint16_t catSkipped;              // entries the scan could not place (table full, path too long, cluster space).
    uint32_t catClusters;             // clusters handed out.
    uint32_t catDirs, catImages;      // directories / SSD+DSD images found.
    uint32_t catWrites;               // directory-sector writes applied (lock/unlock/rename - RAM only).
    uint32_t scanMs;                  // last scan duration.
    uint8_t  evScan;                  // report the scan result from the poll.
    // Virtual VIA state.
    uint8_t  orb, ddrb, sr, acr;      // acr = the ROM's view (SR mode bits live here, masked off the real chip).
    uint8_t  ifr2, ier2;              // virtual SR interrupt flag / enable.
    uint8_t  clk;                     // last PB1 level seen (edge detect).
    // SD card.
    uint8_t  state, next;
    uint8_t  cmd[6], cmdLen;
    uint8_t  idle, acmd, byteAddr;
    uint8_t  resp[24], respLen, respPos;
    uint32_t lba;
    uint16_t pos;
    uint8_t  crcLeft, busyLeft, token;
    uint8_t  misoShift, misoBits;     // output byte in flight (MSB first) and bits left in it.
    uint8_t  mosiShift, mosiBits;     // input byte being assembled.
    uint8_t *blk;                     // data block being served / filled.
    uint8_t  synth[512];              // synthetic (FAT facade) sector.
    uint8_t  wrbuf[512];              // incoming write data (committed to a slot at the CRC).
    // Cache.
    uint32_t tag[MMC_SLOTS];          // block number held (bit 31 = valid, bit 30 = dirty).
    uint32_t dirtyMs[MMC_SLOTS];      // last write time of a dirty slot.
    uint32_t dirtyCount;
    uint32_t scanCursor;
    // Intercore (one read + one write in flight at most).
    volatile uint8_t  rdPending;      // MSG_READ_SECTOR outstanding for rdSlot.
    volatile uint8_t  wrPending;      // MSG_WRITE_SECTOR outstanding for wrSlot.
    uint32_t rdSlot, rdLba, wrSlot, wrLba;
    uint8_t  rdFailed;                // last fetch failed: serve an error token.
    uint8_t  wrStall;                 // a commit is waiting for its slot to flush first.
    uint32_t stallLba;
    // Intercore message templates (filename filled at init - no string ops on the Core 1 hot path).
    t_CoreMsg rdMsg, wrMsg;
    // Statistics / deferred reporting.
    uint32_t cmds, reads, writes, hits, misses, flushes, errors;
    // Fetch latency (block requested -> in the cache, as the card's poll sees it): count, sum, worst, and
    // a histogram <1 ms / <5 ms / <20 ms / longer. Their sum is the time MMFS spent waiting on the SD card.
    uint32_t rdT0, latN, latSumUs, latMaxUs, latHist[4];
    volatile uint8_t evInit, evReadErr, evWriteErr;
    // Trace ring: [31:24] kind [23:16] a [15:0] b.
    volatile uint16_t trHead, trTail;
    uint32_t *trace;                  // MMC_TRACE_N entries in the PSRAM arena (on-chip RAM is full).
    volatile uint8_t trace_on;
} s_mmc;

// Trace kinds.
enum { TR_VW = 1, TR_VR, TR_CMD, TR_RESP, TR_FETCH, TR_FLUSH, TR_DONE };

static inline uint64_t mmcNowUs(void)
{
    #ifndef BUILD_SIM
    uint32_t hi, lo;
    do { hi = timer_hw->timerawh; lo = timer_hw->timerawl; } while (timer_hw->timerawh != hi);
    return (((uint64_t) hi << 32) | lo);
    #else
    return (time_us_64());
    #endif
}

static inline void __not_in_flash_func(mmcTrace)(uint8_t kind, uint8_t a, uint16_t b)
{
    if (!s_mmc.trace_on)
        return;
    uint16_t h = s_mmc.trHead;
    if (!s_mmc.trace) return;
    s_mmc.trace[h & (MMC_TRACE_N - 1)] = ((uint32_t) kind << 24) | ((uint32_t) a << 16) | b;
    s_mmc.trHead = h + 1;
}

static inline uint8_t *mmcSlotPtr(t_M6502CPU *cpu, uint32_t slot)
{
    return (PSRAM_UNCACHED(&cpu->_PSRAM->RAM[s_mmcCacheBase + slot * 512u]));
}

static inline t_MmcEnt *mmcEnt(uint32_t i)
{
    return ((t_MmcEnt *) PSRAM_UNCACHED(&s_mmc.cpu->_PSRAM->RAM[s_mmcCatBase + i * sizeof(t_MmcEnt)]));
}

// ---------------------------------------------------------------------------------------------------
// FAT16 facade - sectors below the data area are generated on demand.
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(put16)(uint8_t *p, uint16_t v) { p[0] = (uint8_t) v; p[1] = (uint8_t) (v >> 8); }
static void __not_in_flash_func(put32)(uint8_t *p, uint32_t v) { put16(p, (uint16_t) v); put16(p + 2, (uint16_t) (v >> 16)); }

static void __not_in_flash_func(mmcSynthMmbSector)(uint32_t lba, uint8_t *out)
{
    memset(out, 0, 512);
    if (lba == 0)
    {
        // Boot sector (no MBR - MMFS accepts a bare partition boot sector: EB .. 90, 512-byte sectors).
        out[0] = 0xEB; out[1] = 0x3C; out[2] = 0x90;
        memcpy(&out[3], "PICO6502", 8);
        put16(&out[11], 512);
        out[13] = FAT_SPC;
        put16(&out[14], FAT_RESERVED);
        out[16] = 1;                                  // one FAT.
        put16(&out[17], 16);                          // root entries (one sector).
        put16(&out[19], 0);                           // total sectors (16-bit) - 0: see offset 32.
        out[21] = 0xF8;
        put16(&out[22], (uint16_t) FAT_SPF);
        put16(&out[24], 32);                          // sectors per track (cosmetic).
        put16(&out[26], 2);                           // heads (cosmetic).
        put32(&out[28], 0);                           // hidden sectors.
        put32(&out[32], FAT_TOTAL);                   // total sectors (32-bit).
        out[36] = 0x80; out[38] = 0x29;               // drive number, extended boot signature.
        put32(&out[39], 0x50494336);                  // volume serial.
        memcpy(&out[43], "PICO6502   ", 11);
        memcpy(&out[54], "FAT16   ", 8);
        out[510] = 0x55; out[511] = 0xAA;
        return;
    }
    if (lba >= FAT_FAT_SECTOR && lba < FAT_ROOT_SECTOR)
    {
        // FAT: entry k lives at byte 2k. Cluster chain 2..last is contiguous, last = EOF.
        uint32_t firstEntry = (lba - FAT_FAT_SECTOR) * 256u;
        uint32_t last = 2u + FAT_CLUSTERS - 1u;
        for (uint32_t i = 0; i < 256u; i++)
        {
            uint32_t k = firstEntry + i;
            uint16_t v;
            if (k == 0)            v = 0xFFF8;
            else if (k == 1)       v = 0xFFFF;
            else if (k < last)     v = (uint16_t) (k + 1u);
            else if (k == last)    v = 0xFFFF;
            else                   v = 0x0000;
            put16(&out[i * 2u], v);
        }
        return;
    }
    if (lba == FAT_ROOT_SECTOR)
    {
        // Root directory: BEEB.MMB first (MMFS scans only the first 16 entries), then the label.
        memcpy(&out[0], "BEEB    MMB", 11);
        out[11] = 0x20;                               // archive - MMFS skips entries with attr & 0x0F.
        put16(&out[26], 2);                           // first cluster.
        put32(&out[28], MMB_BYTES);
        memcpy(&out[32], "PICO6502   ", 11);
        out[43] = 0x08;                               // volume label.
        return;
    }
}

// ---------------------------------------------------------------------------------------------------
// Directory mode: catalogue lookups (Core 1, RAM-resident) and the FAT32 facade sectors.
// ---------------------------------------------------------------------------------------------------
// Index of the entry whose run contains cluster c, else -1. The table is sorted by cluster.
static int __not_in_flash_func(mmcFindCluster)(uint32_t c)
{
    int lo = 0, hi = (int) s_mmc.catCount - 1;
    while (lo <= hi)
    {
        int mid = (lo + hi) >> 1;
        t_MmcEnt *p = mmcEnt((uint32_t) mid);
        if (c < p->clust)                     hi = mid - 1;
        else if (c >= p->clust + p->nclust)   lo = mid + 1;
        else                                  return (mid);
    }
    return (-1);
}

// Index of the first entry whose run ENDS after cluster c (contains c, or starts above it), else -1.
static int __not_in_flash_func(mmcFindClusterCeil)(uint32_t c)
{
    int lo = 0, hi = (int) s_mmc.catCount - 1, ans = -1;
    while (lo <= hi)
    {
        int mid = (lo + hi) >> 1;
        t_MmcEnt *p = mmcEnt((uint32_t) mid);
        if (p->clust + p->nclust > c) { ans = mid; hi = mid - 1; }
        else                            lo = mid + 1;
    }
    return (ans);
}

static uint8_t __not_in_flash_func(mmcMap)(uint32_t lba, t_MmcMap *m)
{
    m->kind = MAP_NONE; m->ent = 0; m->ofs = 0; m->clust = 0; m->sec = 0;
    if (lba == 0 || lba == 6)                       { m->kind = MAP_VBR;    return (m->kind); }
    if (lba == 1 || lba == 7)                       { m->kind = MAP_FSINFO; return (m->kind); }
    if (lba < F32_FAT_SECTOR)                       { m->kind = MAP_ZERO;   return (m->kind); }
    if (lba < F32_DATA_SECTOR)                      { m->kind = MAP_FAT; m->clust = lba - F32_FAT_SECTOR; return (m->kind); }
    if (!s_mmc.catReady)                            return (MAP_NONE);
    uint32_t rel = lba - F32_DATA_SECTOR;
    uint32_t c   = rel / F32_SPC + 2u;
    int e = mmcFindCluster(c);
    if (e < 0)
        return (MAP_NONE);
    t_MmcEnt *p = mmcEnt((uint32_t) e);
    m->ent   = (uint16_t) e;
    m->clust = c;
    m->sec   = (uint8_t) (rel % F32_SPC);
    m->ofs   = ((c - p->clust) * F32_SPC + m->sec) * 512u;
    m->kind  = (p->attr & 0x10) ? MAP_DIR : MAP_FILE;
    if (m->kind == MAP_DIR)
        m->ofs = ((c - p->clust) * F32_SPC + m->sec) * 16u;   // first directory-entry slot in this sector.
    return (m->kind);
}

// The catalogue entry occupying directory-entry slot 'idx' of directory 'd': the child index (>= 0),
// -2 for ".", -3 for "..", -4 for the volume label, -1 for nothing (end of directory).
static int __not_in_flash_func(mmcDirSlot)(uint32_t d, uint32_t idx)
{
    t_MmcEnt *p = mmcEnt(d);
    if (d != 0)
    {
        if (idx == 0) return (-2);
        if (idx == 1) return (-3);
        idx -= 2;
    }
    if (idx < p->childCount)
    {
        uint32_t ci = (uint32_t) p->childFirst + idx;
        return (ci < s_mmc.catCount ? (int) ci : -1);
    }
    if (d == 0 && idx == p->childCount)
        return (-4);
    return (-1);
}

static void __not_in_flash_func(mmcDirEntryBytes)(uint32_t d, int which, uint8_t *out)
{
    memset(out, 0, 32);
    if (which == -1)
        return;
    if (which == -4)
    {
        memcpy(out, "PICO6502   ", 11);
        out[11] = 0x08;
        return;
    }
    t_MmcEnt *p;
    uint32_t clust;
    if (which == -2)      { p = mmcEnt(d); memcpy(out, ".          ", 11); clust = p->clust; out[11] = 0x10; }
    else if (which == -3) { p = mmcEnt(d); memcpy(out, "..         ", 11); clust = (p->parent == 0) ? 0u : mmcEnt(p->parent)->clust; out[11] = 0x10; }
    else
    {
        p = mmcEnt((uint32_t) which);
        memcpy(out, p->sname, 11);
        out[11] = p->attr;
        clust   = p->clust;
        if (!(p->attr & 0x10))
            put32(&out[28], p->size);
    }
    put16(&out[16], 0x5341); put16(&out[18], 0x5341);     // 2021-10-01: a date the ROM never looks at.
    put16(&out[24], 0x5341);
    put16(&out[20], (uint16_t) (clust >> 16));
    put16(&out[26], (uint16_t) clust);
}

static void __not_in_flash_func(mmcSynthF32Sector)(const t_MmcMap *m, uint8_t *out)
{
    memset(out, 0, 512);
    switch (m->kind)
    {
        case MAP_VBR:
            out[0] = 0xEB; out[1] = 0x58; out[2] = 0x90;
            memcpy(&out[3], "PICO6502", 8);
            put16(&out[11], 512);
            out[13] = F32_SPC;
            put16(&out[14], F32_RESERVED);
            out[16] = 1;                                  // one FAT.
            put16(&out[17], 0);                           // root entries: 0 (FAT32).
            put16(&out[19], 0);
            out[21] = 0xF8;
            put16(&out[22], 0);                           // FAT16 sectors-per-FAT: 0.
            put16(&out[24], 32);
            put16(&out[26], 2);
            put32(&out[28], 0);
            put32(&out[32], F32_TOTAL);
            put32(&out[36], F32_FAT_SECTORS);             // FAT32 sectors per FAT.
            put16(&out[40], 0);                           // ext flags.
            put16(&out[42], 0);                           // FS version.
            put32(&out[44], F32_ROOT_CLUST);
            put16(&out[48], 1);                           // FSInfo sector.
            put16(&out[50], 6);                           // backup boot sector.
            out[64] = 0x80; out[66] = 0x29;
            put32(&out[67], 0x50494332);
            memcpy(&out[71], "PICO6502   ", 11);
            memcpy(&out[82], "FAT32   ", 8);
            out[510] = 0x55; out[511] = 0xAA;
            return;
        case MAP_FSINFO:
            put32(&out[0], 0x41615252);
            put32(&out[484], 0x61417272);
            put32(&out[488], 0xFFFFFFFFu);                // free count unknown.
            put32(&out[492], 0xFFFFFFFFu);
            out[510] = 0x55; out[511] = 0xAA;
            return;
        case MAP_FAT:
        {
            // 128 entries: walk the catalogue runs that cover them.
            uint32_t k0 = m->clust * 128u;
            int e = s_mmc.catReady ? mmcFindClusterCeil(k0) : -1;
            for (uint32_t i = 0; i < 128u; i++)
            {
                uint32_t k = k0 + i, v = 0;
                if (k == 0)        v = 0x0FFFFFF8u;
                else if (k == 1)   v = F32_EOC;
                else if (e >= 0)
                {
                    t_MmcEnt *p = mmcEnt((uint32_t) e);
                    while (k >= p->clust + p->nclust)
                    {
                        if (++e >= (int) s_mmc.catCount) { e = -1; break; }
                        p = mmcEnt((uint32_t) e);
                    }
                    if (e >= 0 && k >= p->clust)
                        v = (k == p->clust + p->nclust - 1u) ? F32_EOC : k + 1u;
                }
                put32(&out[i * 4u], v);
            }
            return;
        }
        case MAP_DIR:
            for (uint32_t i = 0; i < 16u; i++)
                mmcDirEntryBytes(m->ent, mmcDirSlot(m->ent, m->ofs + i), &out[i * 32u]);
            return;
        default:
            return;
    }
}

// Compose base/rel into a message filename (Core 1: no library string calls on PSRAM).
static void __not_in_flash_func(mmcFileName)(char *dst, const t_MmcEnt *p)
{
    uint32_t n = s_mmc.baseLen;
    memcpy(dst, s_mmc.file, n);
    dst[n++] = '/';
    for (uint32_t i = 0; i < MMC_REL_LEN && p->rel[i] && n < MAX_IC_FILENAME_LEN - 1u; i++)
        dst[n++] = p->rel[i];
    dst[n] = '\0';
}

// A directory sector written back by the ROM (lock/unlock/rename): take the attribute and name of
// every slot that maps to a catalogue entry. RAM only - the SD card's real names are untouched.
static void __not_in_flash_func(mmcApplyDirWrite)(const t_MmcMap *m, const uint8_t *in)
{
    for (uint32_t i = 0; i < 16u; i++)
    {
        int which = mmcDirSlot(m->ent, m->ofs + i);
        if (which < 0)
            continue;
        const uint8_t *e = &in[i * 32u];
        if (e[0] == 0x00 || e[0] == 0xE5)
            continue;
        t_MmcEnt *p = mmcEnt((uint32_t) which);
        p->attr = (uint8_t) ((p->attr & ~0x01u) | (e[11] & 0x01u));
        if (memcmp(p->sname, e, 11) != 0)
            memcpy(p->sname, e, 11);
    }
    s_mmc.catWrites++;
}

// ---------------------------------------------------------------------------------------------------
// Intercore: block fetch / flush. One read and one write may be outstanding. Responses are peeked and
// only removed when they belong to this driver (context == &s_mmc).
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(mmcDrain)(t_M6502CPU *cpu)
{
    t_CoreMsg rsp;
    while (queue_try_peek(&cpu->responseQueue, &rsp))
    {
        if (rsp.context != (void *) &s_mmc)
            return;                                   // not ours - leave it for its owner.
        queue_try_remove(&cpu->responseQueue, &rsp);
        if (rsp.type == MSG_READ_COMPLETE)
        {
            if (!s_mmc.rdPending)
                continue;
            s_mmc.rdPending = 0;
            {
                uint32_t us = time_us_32() - s_mmc.rdT0;
                s_mmc.latN++;
                s_mmc.latSumUs += us;
                if (us > s_mmc.latMaxUs) s_mmc.latMaxUs = us;
                s_mmc.latHist[us < 1000u ? 0 : us < 5000u ? 1 : us < 20000u ? 2 : 3]++;
            }
            if (rsp.response.success)
                s_mmc.tag[s_mmc.rdSlot] = 0x80000000u | s_mmc.rdLba;
            else
            {
                s_mmc.tag[s_mmc.rdSlot] = 0;
                s_mmc.rdFailed = 1;
                s_mmc.errors++;
                s_mmc.evReadErr = 1;
            }
            mmcTrace(TR_DONE, 'R', (uint16_t) s_mmc.rdLba);
        }
        else if (rsp.type == MSG_JOB_COMPLETE)
        {
            // The catalogue scan finished on Core 0: the table is usable from here on.
            s_mmc.scanBusy = 0;
            s_mmc.catReady = rsp.response.success ? 1u : 0u;
            s_mmc.evScan   = 1;
        }
        else if (rsp.type == MSG_WRITE_COMPLETE)
        {
            if (!s_mmc.wrPending)
                continue;
            s_mmc.wrPending = 0;
            if (!rsp.response.success)
            {
                s_mmc.errors++;
                s_mmc.evWriteErr = 1;
            }
            // The slot stays valid with its data; a successful write clears dirty.
            if (rsp.response.success && (s_mmc.tag[s_mmc.wrSlot] & 0x40000000u) &&
                (s_mmc.tag[s_mmc.wrSlot] & 0x3FFFFFFFu) == s_mmc.wrLba)
            {
                s_mmc.tag[s_mmc.wrSlot] &= ~0x40000000u;
                if (s_mmc.dirtyCount) s_mmc.dirtyCount--;
            }
            s_mmc.flushes++;
            mmcTrace(TR_DONE, 'W', (uint16_t) s_mmc.wrLba);
        }
    }
}

static inline uint32_t mmcSlotOf(uint32_t lba) { return (lba % MMC_SLOTS); }

static bool __not_in_flash_func(mmcIssueRead)(t_M6502CPU *cpu, uint32_t lba, uint32_t slot)
{
    t_CoreMsg msg = s_mmc.rdMsg;
    msg.requestId       = lba;
    msg.sectorOp.size   = 512;
    msg.sectorOp.buffer = mmcSlotPtr(cpu, slot);
    if (!s_mmc.dirMode)
        msg.sectorOp.offset = (lba - FAT_DATA_SECTOR) * 512u;
    else
    {
        t_MmcMap m;
        if (mmcMap(lba, &m) != MAP_FILE)
        {
            s_mmc.rdFailed = 1; s_mmc.errors++;
            return (false);
        }
        t_MmcEnt *p = mmcEnt(m.ent);
        if (m.ofs >= p->size)
        {
            // Past the file's end (a truncated image padded to its geometry): zeros, no SD read.
            memset(mmcSlotPtr(cpu, slot), 0, 512);
            s_mmc.tag[slot] = 0x80000000u | lba;
            s_mmc.hits++;
            return (true);
        }
        uint32_t len = p->size - m.ofs;
        if (len < 512u)
            memset(mmcSlotPtr(cpu, slot) + len, 0, 512u - len);   // a short tail block.
        else
            len = 512u;
        mmcFileName(msg.sectorOp.filename, p);
        msg.sectorOp.offset = m.ofs;
        msg.sectorOp.size   = len;
    }
    if (!queue_try_add(&cpu->requestQueue, &msg))
        return (false);
    s_mmc.rdPending = 1; s_mmc.rdSlot = slot; s_mmc.rdLba = lba;
    s_mmc.rdT0 = time_us_32();
    s_mmc.misses++;
    mmcTrace(TR_FETCH, 0, (uint16_t) lba);
    return (true);
}

static bool __not_in_flash_func(mmcIssueWrite)(t_M6502CPU *cpu, uint32_t slot)
{
    uint32_t lba = s_mmc.tag[slot] & 0x3FFFFFFFu;
    t_CoreMsg msg = s_mmc.wrMsg;
    msg.requestId       = lba;
    msg.sectorOp.size   = 512;
    msg.sectorOp.buffer = mmcSlotPtr(cpu, slot);
    if (!s_mmc.dirMode)
        msg.sectorOp.offset = (lba - FAT_DATA_SECTOR) * 512u;
    else
    {
        t_MmcMap m;
        if (mmcMap(lba, &m) != MAP_FILE)
        {
            // Nothing to write it to (catalogue rebuilt underneath): drop the dirty block.
            s_mmc.tag[slot] &= ~0x40000000u;
            if (s_mmc.dirtyCount) s_mmc.dirtyCount--;
            s_mmc.errors++;
            return (false);
        }
        mmcFileName(msg.sectorOp.filename, mmcEnt(m.ent));
        msg.sectorOp.offset = m.ofs;
    }
    if (!queue_try_add(&cpu->requestQueue, &msg))
        return (false);
    s_mmc.wrPending = 1; s_mmc.wrSlot = slot; s_mmc.wrLba = lba;
    mmcTrace(TR_FLUSH, 0, (uint16_t) lba);
    return (true);
}

// Start serving block 'lba' for a read: synthetic sectors are immediate, cached blocks are
// immediate, anything else is fetched (or, if its slot still holds a dirty block, waits for the
// flush the tick will issue).
static void __not_in_flash_func(mmcBeginRead)(t_M6502CPU *cpu, uint32_t lba)
{
    s_mmc.lba = lba;
    s_mmc.rdFailed = 0;
    if (!s_mmc.dirMode)
    {
        if (lba < FAT_DATA_SECTOR)
        {
            mmcSynthMmbSector(lba, s_mmc.synth);
            s_mmc.blk = s_mmc.synth;
            s_mmc.hits++;
            return;
        }
    }
    else
    {
        t_MmcMap m;
        uint8_t kind = mmcMap(lba, &m);
        if (kind == MAP_NONE)
        {
            s_mmc.rdFailed = 1;                       // unmapped block: data error token.
            s_mmc.blk = s_mmc.synth;
            s_mmc.errors++;
            return;
        }
        if (kind != MAP_FILE)
        {
            mmcSynthF32Sector(&m, s_mmc.synth);
            s_mmc.blk = s_mmc.synth;
            s_mmc.hits++;
            return;
        }
    }
    uint32_t slot = mmcSlotOf(lba);
    s_mmc.blk = mmcSlotPtr(cpu, slot);
    if ((s_mmc.tag[slot] & 0x80000000u) && (s_mmc.tag[slot] & 0x3FFFFFFFu) == lba)
    {
        s_mmc.hits++;
        return;                                       // cached.
    }
    // Different block in the slot: a dirty occupant must reach the card first (the tick flushes
    // it urgently); otherwise fetch now unless a read is already in flight.
    if (s_mmc.tag[slot] & 0x40000000u)
        return;                                       // RD_WAIT polls mmcBlockReady, which retries.
    if (!s_mmc.rdPending)
        mmcIssueRead(cpu, lba, slot);
}

// Is the block for the current read in the cache now? Retries the fetch if the slot has been freed.
static bool __not_in_flash_func(mmcBlockReady)(t_M6502CPU *cpu)
{
    if (s_mmc.blk == s_mmc.synth)
        return (true);
    mmcDrain(cpu);
    uint32_t slot = mmcSlotOf(s_mmc.lba);
    if ((s_mmc.tag[slot] & 0x80000000u) && (s_mmc.tag[slot] & 0x3FFFFFFFu) == s_mmc.lba)
        return (true);
    if (s_mmc.rdFailed)
        return (false);
    if (!(s_mmc.tag[slot] & 0x40000000u) && !s_mmc.rdPending)
        mmcIssueRead(cpu, s_mmc.lba, slot);           // slot was dirty earlier and is clean now.
    return (false);
}

// Commit a written block into its slot (write-allocate, no fetch - the block is wholly replaced).
// Returns false when the slot holds a DIFFERENT dirty block that has not been flushed yet: the card
// then reports busy and the commit is retried from the tick/handler until the flush lands.
static bool __not_in_flash_func(mmcCommitWrite)(t_M6502CPU *cpu)
{
    uint32_t lba = s_mmc.lba;
    if (!s_mmc.dirMode)
    {
        if (lba < FAT_DATA_SECTOR)
            return (true);                            // FAT/dir writes are accepted and ignored.
    }
    else
    {
        t_MmcMap m;
        uint8_t kind = mmcMap(lba, &m);
        if (kind == MAP_DIR)
        {
            mmcApplyDirWrite(&m, s_mmc.wrbuf);        // lock/unlock/rename.
            s_mmc.writes++;
            return (true);
        }
        if (kind != MAP_FILE)
        {
            s_mmc.errors++;                           // boot sector / FAT / unmapped: accepted, ignored.
            return (true);
        }
        t_MmcEnt *p = mmcEnt(m.ent);
        if (m.ofs + 512u > p->size)
            p->size = m.ofs + 512u;                   // the ROM wrote past the end: the file grows (the ESP32 extends it).
    }
    uint32_t slot = mmcSlotOf(lba);
    uint32_t held = s_mmc.tag[slot] & 0x3FFFFFFFu;
    if ((s_mmc.tag[slot] & 0x40000000u) && held != lba)
        return (false);                               // occupant dirty - must flush first.
    if ((s_mmc.tag[slot] & 0x40000000u) && held == lba && s_mmc.wrPending && s_mmc.wrSlot == slot)
        return (false);                               // the same block is mid-flight to the card.
    memcpy(mmcSlotPtr(cpu, slot), s_mmc.wrbuf, 512);
    if (!(s_mmc.tag[slot] & 0x40000000u))
        s_mmc.dirtyCount++;
    s_mmc.tag[slot]     = 0xC0000000u | lba;          // valid + dirty.
    s_mmc.dirtyMs[slot] = (uint32_t) (mmcNowUs() / 1000u);
    s_mmc.writes++;
    return (true);
}

// ---------------------------------------------------------------------------------------------------
// SD card (SPI mode) state machine, BIT-CLOCKED. MMFS is not byte-oriented on the receive side: its
// command-response wait (waitresp_up) toggles PB1 ONE clock at a time with the shift register in mode
// 0 and reads SR bit 0 after each clock - the 6522 still shifts CB2 into SR on CB1 edges in mode 0 -
// then clocks the remaining seven bits (UP_ReadBits7). So the card is modelled per clock: on each
// SCLK edge it presents the MSB of its current output byte and takes one MOSI bit. Byte windows are
// the card's own 8-clock groups (CS is permanently asserted). The window's output byte is decided at
// its first clock from the state the previous window left (sdOut); the window's MOSI byte is applied
// at its last clock (sdIn). That is exactly SPI's full-duplex timing.
// ---------------------------------------------------------------------------------------------------
enum { SD_IDLE = 0, SD_RESP, SD_RD_WAIT, SD_RD_DATA, SD_WR_TOKEN, SD_WR_DATA, SD_WR_CRC, SD_WR_RESP, SD_WR_BUSY };

static void __not_in_flash_func(sdPush)(uint8_t v) { if (s_mmc.respLen < sizeof(s_mmc.resp)) s_mmc.resp[s_mmc.respLen++] = v; }

static void __not_in_flash_func(sdExecute)(t_M6502CPU *cpu)
{
    uint8_t  idx = (uint8_t) (s_mmc.cmd[0] & 0x3F);
    uint32_t arg = ((uint32_t) s_mmc.cmd[1] << 24) | ((uint32_t) s_mmc.cmd[2] << 16) |
                   ((uint32_t) s_mmc.cmd[3] << 8) | s_mmc.cmd[4];
    uint8_t  r1  = s_mmc.idle ? 0x01 : 0x00;
    s_mmc.respLen = 0; s_mmc.respPos = 0;
    s_mmc.next = SD_IDLE;
    s_mmc.cmds++;
    mmcTrace(TR_CMD, idx, (uint16_t) arg);
    sdPush(0xFF);                                     // NCR: one byte of bus turnaround.
    // Directory mode: the card stays "initialising" (ACMD41/CMD1 answer idle, which the ROM polls
    // without limit) until the catalogue is built - exactly a slow card coming up.
    bool busyInit = s_mmc.dirMode && !s_mmc.catReady;
    if (s_mmc.acmd)
    {
        s_mmc.acmd = 0;
        if (idx == 41) { if (!busyInit) s_mmc.idle = 0; sdPush(busyInit ? 0x01 : 0x00); goto done; }     // ACMD41: card ready.
    }
    switch (idx)
    {
        case 0:  s_mmc.idle = 1; s_mmc.byteAddr = 0; sdPush(0x01); break;        // GO_IDLE.
        case 1:  if (!busyInit) s_mmc.idle = 0; sdPush(busyInit ? 0x01 : 0x00); break;   // SEND_OP_COND (MMC).
        case 8:  sdPush(0x01); sdPush(0x00); sdPush(0x00); sdPush(0x01);          // SEND_IF_COND: R7 echo.
                 sdPush((uint8_t) arg); break;
        case 9:                                                                   // SEND_CSD (v2 CSD).
        {
            static const uint8_t csd[16] = {0x40, 0x0E, 0x00, 0x32, 0x5B, 0x59, 0x00, 0x00,
                                            0x00, 0x00, 0x7F, 0x80, 0x0A, 0x40, 0x00, 0x01};
            sdPush(r1); sdPush(0xFE);
            for (int i = 0; i < 16; i++) sdPush(csd[i]);
            sdPush(0xFF); sdPush(0xFF);
            break;
        }
        case 10:                                                                  // SEND_CID.
        {
            static const uint8_t cid[16] = {0x50, 0x49, 0x43, 'P', 'C', '6', '5', '0',
                                            '2', 0x10, 0x00, 0x00, 0x00, 0x01, 0x0A, 0x01};
            sdPush(r1); sdPush(0xFE);
            for (int i = 0; i < 16; i++) sdPush(cid[i]);
            sdPush(0xFF); sdPush(0xFF);
            break;
        }
        case 12: sdPush(0xFF); sdPush(r1); break;                                 // STOP_TRANSMISSION.
        case 13: sdPush(r1); sdPush(0x00); break;                                 // SEND_STATUS (R2).
        case 16: sdPush(r1); break;                                               // SET_BLOCKLEN.
        case 17:                                                                  // READ_SINGLE_BLOCK.
            sdPush(r1);
            if (!s_mmc.idle)
            {
                mmcBeginRead(cpu, s_mmc.byteAddr ? (arg >> 9) : arg);
                s_mmc.next = SD_RD_WAIT;
                s_mmc.reads++;
            }
            break;
        case 24:                                                                  // WRITE_BLOCK.
            sdPush(r1);
            if (!s_mmc.idle)
            {
                s_mmc.lba  = s_mmc.byteAddr ? (arg >> 9) : arg;
                s_mmc.next = SD_WR_TOKEN;
            }
            break;
        case 55: s_mmc.acmd = 1; sdPush(r1); break;                               // APP_CMD.
        case 58: sdPush(r1); sdPush(0xC0); sdPush(0xFF); sdPush(0x80); sdPush(0x00); break;  // OCR: ready, CCS=1.
        case 59: sdPush(r1); break;                                               // CRC_ON_OFF.
        default: sdPush((uint8_t) (r1 | 0x04)); break;                            // illegal command.
    }
done:
    s_mmc.state = SD_RESP;
}

// A command byte arriving in any state aborts what the card was doing (MMFS retries that way).
static inline bool __not_in_flash_func(sdCmdStart)(uint8_t mosi)
{
    if ((mosi & 0xC0) != 0x40)
        return (false);
    s_mmc.state = SD_IDLE; s_mmc.cmdLen = 0;
    s_mmc.cmd[s_mmc.cmdLen++] = mosi;
    return (true);
}

// Output byte for the window that is starting (no state change).
static uint8_t __not_in_flash_func(sdOut)(t_M6502CPU *cpu)
{
    switch (s_mmc.state)
    {
        case SD_RESP:    return (s_mmc.resp[s_mmc.respPos]);
        case SD_RD_WAIT:
            if (s_mmc.rdFailed)             { s_mmc.token = 0x08; return (0x08); }   // data error token: out of range.
            if (mmcBlockReady(cpu))         { s_mmc.token = 0xFE; return (0xFE); }   // data token.
            s_mmc.token = 0xFF;
            return (0xFF);                                                         // busy fetching.
        case SD_RD_DATA: return (s_mmc.pos < 512 ? s_mmc.blk[s_mmc.pos] : 0xFF);  // data, then CRC filler.
        case SD_WR_RESP: return (0x05);                                            // data accepted.
        case SD_WR_BUSY:
            if (s_mmc.wrStall) { mmcDrain(cpu); if (mmcCommitWrite(cpu)) s_mmc.wrStall = 0; }
            return ((s_mmc.wrStall || s_mmc.busyLeft) ? 0x00 : 0xFF);
        default:         return (0xFF);
    }
}

// Input byte for the window that just ended: advance the state.
static void __not_in_flash_func(sdIn)(t_M6502CPU *cpu, uint8_t mosi)
{
    switch (s_mmc.state)
    {
        case SD_RESP:
            mmcTrace(TR_RESP, s_mmc.resp[s_mmc.respPos], 0);
            if (++s_mmc.respPos >= s_mmc.respLen)
            {
                s_mmc.state = s_mmc.next;
                s_mmc.pos   = 0;
            }
            return;
        case SD_RD_WAIT:
            if (sdCmdStart(mosi))
                return;
            if (s_mmc.token == 0xFE)      { s_mmc.state = SD_RD_DATA; s_mmc.pos = 0; s_mmc.crcLeft = 2; }
            else if (s_mmc.token == 0x08) { s_mmc.state = SD_IDLE; }
            return;
        case SD_RD_DATA:
            if (s_mmc.pos < 512)          s_mmc.pos++;
            else if (--s_mmc.crcLeft == 0) s_mmc.state = SD_IDLE;
            return;
        case SD_WR_TOKEN:
            if (mosi == 0xFE)             { s_mmc.state = SD_WR_DATA; s_mmc.pos = 0; }
            else                          sdCmdStart(mosi);
            return;
        case SD_WR_DATA:
            s_mmc.wrbuf[s_mmc.pos++] = mosi;
            if (s_mmc.pos >= 512)         { s_mmc.state = SD_WR_CRC; s_mmc.crcLeft = 2; }
            return;
        case SD_WR_CRC:
            if (--s_mmc.crcLeft == 0)
            {
                s_mmc.wrStall = mmcCommitWrite(cpu) ? 0 : 1;
                s_mmc.state   = SD_WR_RESP;
            }
            return;
        case SD_WR_RESP:
            s_mmc.state = SD_WR_BUSY; s_mmc.busyLeft = 2;
            return;
        case SD_WR_BUSY:
            if (s_mmc.wrStall)            return;
            if (s_mmc.busyLeft)           { s_mmc.busyLeft--; return; }
            s_mmc.state = SD_IDLE;
            sdCmdStart(mosi);                         // a command may ride the first idle window.
            return;
        case SD_IDLE:
        default:
            if (s_mmc.cmdLen == 0)
            {
                sdCmdStart(mosi);
                return;
            }
            s_mmc.cmd[s_mmc.cmdLen++] = mosi;
            if (s_mmc.cmdLen >= 6)
            {
                s_mmc.cmdLen = 0;
                sdExecute(cpu);
            }
            return;
    }
}

// One SCLK: present the MSB of the current output byte, take one MOSI bit. Returns the MISO bit.
static inline uint8_t __not_in_flash_func(sdClock)(t_M6502CPU *cpu, uint8_t mosiBit)
{
    if (s_mmc.misoBits == 0)
    {
        s_mmc.misoShift = sdOut(cpu);
        s_mmc.misoBits  = 8;
    }
    uint8_t bit = (uint8_t) (s_mmc.misoShift >> 7);
    s_mmc.misoShift = (uint8_t) (s_mmc.misoShift << 1);
    s_mmc.misoBits--;
    s_mmc.mosiShift = (uint8_t) ((s_mmc.mosiShift << 1) | (mosiBit & 1u));
    if (++s_mmc.mosiBits >= 8)
    {
        s_mmc.mosiBits = 0;
        sdIn(cpu, s_mmc.mosiShift);
    }
    return (bit);
}

// The VIA's view of one clock: CB2 (MISO) shifts into SR on every CB1 edge - in mode 0 too (the
// quirk MMFS relies on) - and MOSI is PB0's level (an input PB0 reads high).
static inline void __not_in_flash_func(viaClock)(t_M6502CPU *cpu)
{
    uint8_t mosi = (uint8_t) ((s_mmc.ddrb & 0x01) ? (s_mmc.orb & 0x01) : 0x01);
    uint8_t bit  = sdClock(cpu, mosi);
    s_mmc.sr = (uint8_t) ((s_mmc.sr << 1) | bit);
}

// ---------------------------------------------------------------------------------------------------
// User VIA overlay ($FE60-$FE7F). Port B, the shift register and the SR interrupt are virtual; the
// rest passes through to the real VIA.
// ---------------------------------------------------------------------------------------------------
static uint8_t *__not_in_flash_func(bbcUserViaFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t reg = (uint8_t) (addr & 0x0F);
    if (read)
    {
        switch (reg)
        {
            case VIA_ORB:
            {
                // Outputs read back the latch, inputs read high (pull-ups; nothing virtual drives them).
                uint8_t v = (uint8_t) ((s_mmc.orb & s_mmc.ddrb) | (uint8_t) ~s_mmc.ddrb);
                mmcTrace(TR_VR, reg, v);
                return ((uint8_t *)(uintptr_t) v);
            }
            case VIA_DDRB:
                return ((uint8_t *)(uintptr_t) s_mmc.ddrb);
            case VIA_SR:
            {
                // Mode 2 (shift in under phi2): the read returns the byte the LAST burst shifted in,
                // clears the flag and starts the next 8-clock burst - which completes at once here.
                uint8_t v = s_mmc.sr;
                s_mmc.ifr2 = 0;
                if ((s_mmc.acr & 0x1C) == 0x08)
                {
                    for (int i = 0; i < 8; i++)
                        viaClock(cpu);
                    s_mmc.ifr2 = 1;
                }
                mmcTrace(TR_VR, reg, v);
                return ((uint8_t *)(uintptr_t) v);
            }
            case VIA_ACR:
                return ((uint8_t *)(uintptr_t) s_mmc.acr);
            case VIA_IFR:
            {
                // Real flags and the real summary bit (its SR flag can never set - mode masked), plus
                // the virtual SR flag; the summary bit only joins in if the ROM enabled it (it does not).
                uint8_t v = (uint8_t) (M6502CPU_readPhysicalMem(cpu, addr) & 0xFB);
                if (s_mmc.ifr2)
                    v |= (uint8_t) (0x04 | (s_mmc.ier2 ? 0x80 : 0x00));
                return ((uint8_t *)(uintptr_t) v);
            }
            case VIA_IER:
            {
                uint8_t p = (uint8_t) (M6502CPU_readPhysicalMem(cpu, addr) & 0x7B);
                return ((uint8_t *)(uintptr_t) (uint8_t) (0x80 | p | (s_mmc.ier2 ? 0x04 : 0x00)));
            }
            default:
                return ((uint8_t *)(uintptr_t) M6502CPU_readPhysicalMem(cpu, addr));
        }
    }
    switch (reg)
    {
        case VIA_ORB:
        {
            // Bit-bang: on a rising edge of PB1 (an output) the card samples PB0, MSB first.
            // NEVER passed to the bus - the real MMFS card is on the user port.
            uint8_t prevClk = s_mmc.clk;
            s_mmc.orb = data;
            uint8_t clk = (uint8_t) ((s_mmc.ddrb & 0x02) ? ((data >> 1) & 1u) : 1u);
            s_mmc.clk = clk;
            mmcTrace(TR_VW, reg, data);
            if (clk && !prevClk && (s_mmc.ddrb & 0x02))
                viaClock(cpu);                        // one SCLK: card takes PB0, SR takes MISO.
            return (NULL);
        }
        case VIA_DDRB:
            s_mmc.ddrb = data;
            if (!(data & 0x02))                       // PB1 an input (SR mode): the bit-bang clock idles high.
                s_mmc.clk = 1;
            else
                s_mmc.clk = (uint8_t) ((s_mmc.orb >> 1) & 1u);
            mmcTrace(TR_VW, reg, data);
            return (NULL);
        case VIA_SR:
            s_mmc.sr = data;
            s_mmc.ifr2 = 0;
            if ((s_mmc.acr & 0x1C) == 0x18)
            {
                // Mode 6 (shift out under phi2): CB1 clocks 8 times, CB2 carries the byte MSB first -
                // the TurboMMC write path (its buffers put CB2 on MOSI). MISO is discarded.
                for (int i = 7; i >= 0; i--)
                    sdClock(cpu, (uint8_t) ((data >> i) & 1u));
                s_mmc.ifr2 = 1;
            }
            mmcTrace(TR_VW, reg, data);
            return (NULL);
        case VIA_ACR:
            s_mmc.acr = data;
            if ((data & 0x1C) != 0x08)
                s_mmc.ifr2 = 0;
            M6502CPU_writePhysicalMem(cpu, addr, (uint8_t) (data & ~0x1C));   // real SR stays disabled.
            mmcTrace(TR_VW, reg, data);
            return (NULL);
        case VIA_IFR:
            if (data & 0x04)
                s_mmc.ifr2 = 0;
            M6502CPU_writePhysicalMem(cpu, addr, (uint8_t) (data & ~0x04));
            return (NULL);
        case VIA_IER:
            if (data & 0x04)
                s_mmc.ier2 = (uint8_t) ((data & 0x80) ? 1 : 0);
            M6502CPU_writePhysicalMem(cpu, addr, (uint8_t) (data & ~0x04));   // real SR interrupt never enabled.
            return (NULL);
        default:
            M6502CPU_writePhysicalMem(cpu, addr, data);
            return (NULL);
    }
}

uint8_t *__not_in_flash_func(BBCMMC_ViaAccess)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return (bbcUserViaFunc(cpu, read, addr, data));
}

// ---------------------------------------------------------------------------------------------------
// Fast tick (Core 1, every slice): drain responses, flush settled dirty blocks, urgent flushes for a
// stalled read/commit. RAM-resident; no printing.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(BBCMMC_FastTick)(t_M6502CPU *cpu)
{
    if (!s_mmc.enable)
        return;
    if (s_mmc.rdPending || s_mmc.wrPending || s_mmc.scanBusy)
        mmcDrain(cpu);
    if (s_mmc.wrPending || s_mmc.dirtyCount == 0)
        return;
    // Urgent: a read or a commit is waiting on the dirty occupant of its slot.
    uint32_t want = 0xFFFFFFFFu;
    if (s_mmc.state == SD_RD_WAIT && s_mmc.blk != s_mmc.synth)
        want = mmcSlotOf(s_mmc.lba);
    else if (s_mmc.state == SD_WR_BUSY && s_mmc.wrStall)
        want = mmcSlotOf(s_mmc.lba);
    if (want != 0xFFFFFFFFu && (s_mmc.tag[want] & 0x40000000u))
    {
        mmcIssueWrite(cpu, want);
        return;
    }
    // Deferred: scan a few slots per tick for blocks dirty longer than the settle time.
    uint32_t nowMs = (uint32_t) (mmcNowUs() / 1000u);
    for (int n = 0; n < 32; n++)
    {
        uint32_t slot = s_mmc.scanCursor;
        s_mmc.scanCursor = (slot + 1u) % MMC_SLOTS;
        if ((s_mmc.tag[slot] & 0x40000000u) && (nowMs - s_mmc.dirtyMs[slot]) >= MMC_FLUSH_SETTLE_MS)
        {
            mmcIssueWrite(cpu, slot);
            return;
        }
    }
}

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void BBCMMC_SetConfig(uint8_t enable, const char *mmbFile, uint8_t format)
{
    s_mmc.enable = enable;
    s_mmc.format = format;
    if (mmbFile && mmbFile[0])
    {
        strncpy(s_mmc.file, mmbFile, sizeof(s_mmc.file) - 1);
        s_mmc.file[sizeof(s_mmc.file) - 1] = '\0';
    }
    else
        strcpy(s_mmc.file, "mmb/BEEB.MMB");
    // Trailing '/' = a directory, and never part of a path we compose.
    size_t n = strlen(s_mmc.file);
    bool slash = false;
    while (n > 1 && s_mmc.file[n - 1] == '/') { s_mmc.file[--n] = '\0'; slash = true; }
    if (format == 1)      s_mmc.dirMode = 0;
    else if (format == 2) s_mmc.dirMode = 1;
    else                  s_mmc.dirMode = (slash || n < 4 || strcasecmp(&s_mmc.file[n - 4], ".mmb") != 0) ? 1 : 0;
    s_mmc.baseLen = (uint8_t) n;
}

// ---------------------------------------------------------------------------------------------------
// Directory mode: the catalogue scan (Core 0, from the poll or the shell). Pages the ESP32's listing
// of the base directory and, breadth-first, of every sub-directory; sorts each directory's children
// (an MMB first, then directories, then files, by name); gives every entry an 8.3 name and a cluster
// run. Scratch space is the block cache, which is invalidated anyway.
// ---------------------------------------------------------------------------------------------------
static int mmcCmpName(const char *a, const char *b)
{
    for (;; a++, b++)
    {
        int ca = toupper((unsigned char) *a), cb = toupper((unsigned char) *b);
        if (ca != cb || ca == 0)
            return (ca - cb);
    }
}

static const char *mmcBaseName(const t_MmcEnt *p)
{
    const char *n = p->rel, *s = strrchr(p->rel, '/');
    return (s ? s + 1 : n);
}

// Sort key: 0 MMB, 1 directory, 2 file.
static int mmcSortClass(const t_MmcEnt *p) { return (p->kind == MMC_KIND_MMB ? 0 : (p->attr & 0x10) ? 1 : 2); }

static int mmcCmpEnt(const t_MmcEnt *a, const t_MmcEnt *b)
{
    int ca = mmcSortClass(a), cb = mmcSortClass(b);
    if (ca != cb)
        return (ca - cb);
    return (mmcCmpName(mmcBaseName(a), mmcBaseName(b)));
}

static void mmcSortChildren(uint32_t first, uint32_t count)
{
    // Comb sort in place (128-byte entries in PSRAM; a temp in SRAM).
    static t_MmcEnt ta, tb;
    uint32_t gap = count;
    bool swapped = true;
    while (gap > 1 || swapped)
    {
        gap = (gap * 10u) / 13u;
        if (gap < 1) gap = 1;
        swapped = false;
        for (uint32_t i = 0; i + gap < count; i++)
        {
            t_MmcEnt *pa = mmcEnt(first + i), *pb = mmcEnt(first + i + gap);
            memcpy(&ta, pa, sizeof(ta)); memcpy(&tb, pb, sizeof(tb));
            if (mmcCmpEnt(&ta, &tb) > 0)
            {
                memcpy(pa, &tb, sizeof(tb)); memcpy(pb, &ta, sizeof(ta));
                swapped = true;
            }
        }
    }
}

static bool mmcShortChar(int c)
{
    if (c >= 'A' && c <= 'Z') return (true);
    if (c >= '0' && c <= '9') return (true);
    return (strchr("!#$%&'()-@^_`{}~", c) != NULL);
}

// 8.3 name for 'name': uppercase, invalid characters -> '_', spaces and extra dots dropped; 'lossy'
// says the long name could not be represented as-is (Windows then appends ~n, and so do we).
static void mmcShortName(const char *name, uint8_t out[11], bool *lossy)
{
    memset(out, ' ', 11);
    *lossy = false;
    const char *dot = strrchr(name, '.');
    if (dot == name) dot = NULL;                       // ".name": no extension.
    size_t stemLen = dot ? (size_t) (dot - name) : strlen(name);
    int n = 0;
    for (size_t i = 0; i < stemLen; i++)
    {
        int c = toupper((unsigned char) name[i]);
        if (c == ' ' || c == '.') { *lossy = true; continue; }
        if (!mmcShortChar(c))     { *lossy = true; c = '_'; }
        if (n < 8) out[n++] = (uint8_t) c; else *lossy = true;
    }
    if (n == 0) { out[0] = '_'; *lossy = true; }
    if (dot)
    {
        int m = 0;
        for (const char *e = dot + 1; *e; e++)
        {
            int c = toupper((unsigned char) *e);
            if (c == ' ' || c == '.') { *lossy = true; continue; }
            if (!mmcShortChar(c))     { *lossy = true; c = '_'; }
            if (m < 3) out[8 + m++] = (uint8_t) c; else *lossy = true;
        }
        if (stemLen != strlen(name) - strlen(dot))
            *lossy = true;
    }
}

static bool mmcShortTaken(uint32_t first, uint32_t upto, const uint8_t sn[11])
{
    for (uint32_t i = first; i < upto; i++)
        if (memcmp(mmcEnt(i)->sname, sn, 11) == 0)
            return (true);
    return (false);
}

static void mmcAssignShortNames(uint32_t first, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        t_MmcEnt *p = mmcEnt(first + i);
        uint8_t sn[11];
        bool lossy;
        mmcShortName(mmcBaseName(p), sn, &lossy);
        if (lossy || mmcShortTaken(first, first + i, sn))
        {
            uint8_t base[8];
            memcpy(base, sn, 8);
            for (uint32_t n = 1; n < 100000u; n++)
            {
                char tail[8];
                int tl = snprintf(tail, sizeof(tail), "~%lu", (unsigned long) n);
                int keep = 8 - tl;
                for (int k = 0; k < keep; k++)
                    if (base[k] == ' ') { keep = k; break; }
                memset(sn, ' ', 8);
                memcpy(sn, base, (size_t) keep);
                memcpy(sn + keep, tail, (size_t) tl);
                if (!mmcShortTaken(first, first + i, sn))
                    break;
            }
        }
        memcpy(p->sname, sn, 11);
    }
}

static uint8_t mmcKindOf(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return (MMC_KIND_OTHER);
    if (strcasecmp(dot, ".ssd") == 0) return (MMC_KIND_SSD);
    if (strcasecmp(dot, ".dsd") == 0) return (MMC_KIND_DSD);
    if (strcasecmp(dot, ".mmb") == 0) return (MMC_KIND_MMB);
    return (MMC_KIND_OTHER);
}

// List one directory (entry 'd') into new entries appended at the end of the table.
static void mmcScanDir(uint32_t d)
{
    char path[MAX_IC_FILENAME_LEN];
    t_MmcEnt *pd = mmcEnt(d);
    if (pd->rel[0]) snprintf(path, sizeof(path), "%s/%s", s_mmc.file, pd->rel);
    else            snprintf(path, sizeof(path), "%s", s_mmc.file);
    char *buf = (char *) mmcSlotPtr(s_mmc.cpu, 0);                   // 8K scratch in the (invalidated) cache.
    const int bufLen = 8192;
    uint32_t first = s_mmc.catCount, start = 0;
    char prevFirst[128] = "";
    for (int page = 0; page < 64; page++)
    {
        int len = ESP_readDirAt(path, start, buf, bufLen);
        if (len <= 0)
            break;
        uint32_t lines = 0;
        char *ln = buf;
        bool repeat = false;
        while (*ln)
        {
            char *nl = strchr(ln, '\n');
            if (nl) *nl = '\0';
            // "  <DIR>  name" / "  %7ld name".
            char *q = ln;
            while (*q == ' ') q++;
            bool isDir = false;
            uint32_t size = 0;
            if (strncmp(q, "<DIR>", 5) == 0) { isDir = true; q += 5; }
            else                              { size = (uint32_t) strtoul(q, &q, 10); }
            while (*q == ' ') q++;
            const char *name = q;
            if (lines == 0)
            {
                if (page > 0 && strcmp(name, prevFirst) == 0) { repeat = true; break; }   // an ESP32 without paging.
                strncpy(prevFirst, name, sizeof(prevFirst) - 1);
            }
            lines++;
            if (name[0] && name[0] != '.')
            {
                size_t relLen = strlen(pd->rel) + (pd->rel[0] ? 1 : 0) + strlen(name);
                if (s_mmc.catCount >= MMC_CAT_ENTRIES || relLen >= MMC_REL_LEN ||
                    s_mmc.baseLen + 1u + relLen >= MAX_IC_FILENAME_LEN)
                    s_mmc.catSkipped++;
                else
                {
                    t_MmcEnt e;
                    memset(&e, 0, sizeof(e));
                    if (pd->rel[0]) snprintf(e.rel, sizeof(e.rel), "%s/%s", pd->rel, name);
                    else            snprintf(e.rel, sizeof(e.rel), "%s", name);
                    e.parent = (uint16_t) d;
                    e.attr   = isDir ? 0x10 : 0x20;
                    e.kind   = isDir ? MMC_KIND_DIR : mmcKindOf(name);
                    e.size   = isDir ? 0 : size;
                    memcpy(mmcEnt(s_mmc.catCount), &e, sizeof(e));
                    s_mmc.catCount++;
                    if (isDir) s_mmc.catDirs++;
                    else if (e.kind == MMC_KIND_SSD || e.kind == MMC_KIND_DSD) s_mmc.catImages++;
                }
            }
            if (!nl) break;
            ln = nl + 1;
        }
        if (repeat || lines == 0)
            break;
        start += lines;
        if (len < bufLen / 2)
            break;                                    // a short page: the listing is complete.
    }
    uint32_t count = s_mmc.catCount - first;
    mmcSortChildren(first, count);
    mmcAssignShortNames(first, count);
    pd = mmcEnt(d);
    pd->childFirst = (uint16_t) first;
    pd->childCount = (uint16_t) count;
}

// The scan proper. Runs on CORE 0 as a MSG_CORE0_JOB (SPI transfers, hundreds of milliseconds for a
// big tree - never on the emulation core: the first version ran it from the poll and stalled the
// 6502 for the whole scan). The poster has already taken the card out of service (catReady = 0)
// with the block cache quiescent, so the table and the cache are ours here.
static void mmcScanJob(void *ctx)
{
    (void) ctx;
    uint64_t t0 = mmcNowUs();
    memset(s_mmc.tag, 0, sizeof(s_mmc.tag));
    s_mmc.dirtyCount = 0;
    s_mmc.catCount = 0; s_mmc.catSkipped = 0; s_mmc.catDirs = 0; s_mmc.catImages = 0; s_mmc.catClusters = 0;
    // The root.
    t_MmcEnt root;
    memset(&root, 0, sizeof(root));
    root.attr = 0x10; root.kind = MMC_KIND_DIR; root.clust = F32_ROOT_CLUST;
    memcpy(mmcEnt(0), &root, sizeof(root));
    s_mmc.catCount = 1;
    // Breadth-first: every directory entry, in table order, lists its children at the table's end.
    for (uint32_t i = 0; i < s_mmc.catCount; i++)
        if (mmcEnt(i)->attr & 0x10)
            mmcScanDir(i);
    // Cluster runs, in table order (so the table is cluster-sorted).
    uint32_t c = F32_ROOT_CLUST;
    uint32_t i;
    for (i = 0; i < s_mmc.catCount; i++)
    {
        t_MmcEnt *p = mmcEnt(i);
        uint32_t bytes;
        if (p->attr & 0x10) bytes = ((uint32_t) p->childCount + (i ? 2u : 1u)) * 32u;
        else if (p->kind == MMC_KIND_SSD) bytes = p->size > F32_SSD_BYTES ? p->size : F32_SSD_BYTES;
        else if (p->kind == MMC_KIND_DSD) bytes = p->size > F32_DSD_BYTES ? p->size : F32_DSD_BYTES;
        else bytes = p->size;
        uint32_t n = (bytes + F32_SPC * 512u - 1u) / (F32_SPC * 512u);
        if (n == 0) n = 1;
        if (c + n > F32_ROOT_CLUST + F32_MAX_CLUSTERS || n > 0xFFFFu)
            break;                                    // out of cluster space: the rest is dropped.
        p->clust  = c;
        p->nclust = (uint16_t) n;
        c += n;
    }
    if (i < s_mmc.catCount)
    {
        s_mmc.catSkipped += (uint16_t) (s_mmc.catCount - i);
        s_mmc.catCount = (uint16_t) i;
    }
    s_mmc.catClusters = c - F32_ROOT_CLUST;
    s_mmc.scanMs = (uint32_t) ((mmcNowUs() - t0) / 1000u);
}

// Post the scan to Core 0. Only when nothing is in flight and no block is dirty (dirty blocks name
// LBAs of the OLD catalogue); otherwise the poll tries again next time - the fast tick flushes
// within 300 ms. The card reports "initialising" (ACMD41 idle) and unmapped data meanwhile.
static bool mmcPostScan(t_M6502CPU *cpu)
{
    if (s_mmc.scanBusy || s_mmc.rdPending || s_mmc.wrPending || s_mmc.dirtyCount)
        return (false);
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = &s_mmc;
    msg.jobOp.fn  = mmcScanJob;
    msg.jobOp.ctx = &s_mmc;
    s_mmc.catReady = 0;
    if (!queue_try_add(&cpu->requestQueue, &msg))
        return (false);
    s_mmc.scanBusy = 1;
    return (true);
}

uint8_t BBCMMC_Enabled(void) { return (s_mmc.enable); }

void BBCMMC_Remap(t_M6502CPU *cpu)
{
    if (!s_mmc.enable)
        return;
    if (((cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFE00;
        for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = 0xFE60; a <= 0xFE7F; a++)
    {
        cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, bbcUserViaFunc);
    }
    g_qBufLen = 0;                    // stream barrier: the region's meaning just changed.
}

void BBCMMC_Init(t_M6502CPU *cpu)
{
    if (!s_mmc.enable)
        return;
    s_mmc.cpu = cpu;
    {
        uint32_t at = PsramArena_Alloc(MMC_CACHE_MAX, "BBC-MMC block cache");
        uint32_t ct = s_mmc.dirMode ? PsramArena_Alloc(MMC_CAT_MAX, "BBC-MMC catalogue") : at;
        if (at == PSRAM_ARENA_FAIL || ct == PSRAM_ARENA_FAIL)
        {
            debugf("BBC MMC: no PSRAM for the card cache - interface disabled\n");
            s_mmc.enable = 0;
            return;
        }
        s_mmcCacheBase = at;
        {
            uint32_t tr = PsramArena_Alloc(MMC_TRACE_N * sizeof(uint32_t), "BBC-MMC trace ring");
            s_mmc.trace = (tr == PSRAM_ARENA_FAIL) ? NULL : (uint32_t *) PSRAM_UNCACHED(&cpu->_PSRAM->RAM[tr]);
        }
        s_mmcCatBase   = ct;
    }
    s_mmc.catReady = 0; s_mmc.catCount = 0;
    s_mmc.needScan = s_mmc.dirMode ? 1 : 0;          // built from the poll once the SD link is up.
    // Power-on VIA state: port B inputs, latch 0, SR idle; card in SPI idle until CMD0.
    s_mmc.orb = 0; s_mmc.ddrb = 0; s_mmc.sr = 0; s_mmc.acr = 0; s_mmc.ifr2 = 0; s_mmc.ier2 = 0;
    s_mmc.clk = 1; s_mmc.misoBits = 0; s_mmc.mosiBits = 0; s_mmc.misoShift = 0xFF;
    s_mmc.state = SD_IDLE; s_mmc.cmdLen = 0; s_mmc.idle = 1; s_mmc.acmd = 0; s_mmc.byteAddr = 0;
    s_mmc.blk = s_mmc.synth;
    memset(s_mmc.tag, 0, sizeof(s_mmc.tag));
    s_mmc.dirtyCount = 0; s_mmc.rdPending = 0; s_mmc.wrPending = 0;
    memset(&s_mmc.rdMsg, 0, sizeof(s_mmc.rdMsg));
    s_mmc.rdMsg.type = MSG_READ_SECTOR; s_mmc.rdMsg.context = &s_mmc;
    strncpy(s_mmc.rdMsg.sectorOp.filename, s_mmc.file, MAX_IC_FILENAME_LEN - 1);
    s_mmc.wrMsg = s_mmc.rdMsg; s_mmc.wrMsg.type = MSG_WRITE_SECTOR;
    BBCMMC_Remap(cpu);
    s_mmc.evInit = 1;
}

void BBCMMC_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    if (s_mmc.evInit)
    {
        s_mmc.evInit = 0;
        if (s_mmc.dirMode)
            debugf("BBC MMC: virtual MMFS card on the User Port - directory '%s' as a FAT32 card (MMFS2 .ssd/.dsd tree; an MMB in it serves MMFS too), %lu-block cache\n",
                   s_mmc.file, (unsigned long) MMC_SLOTS);
        else
            debugf("BBC MMC: virtual MMFS card on the User Port - '%s' as BEEB.MMB (FAT16 facade, %lu-block cache)\n",
                   s_mmc.file, (unsigned long) MMC_SLOTS);
    }
    if (s_mmc.needScan && g_servicesReady && mmcPostScan(cpu))
        s_mmc.needScan = 0;
    if (s_mmc.evScan)
    {
        s_mmc.evScan = 0;
        debugf("BBC MMC: catalogue of '%s': %u entries (%lu directories, %lu disc images), %lu clusters, %u skipped, %lu ms\n",
               s_mmc.file, (unsigned) (s_mmc.catCount ? s_mmc.catCount - 1u : 0u), (unsigned long) s_mmc.catDirs,
               (unsigned long) s_mmc.catImages, (unsigned long) s_mmc.catClusters, (unsigned) s_mmc.catSkipped,
               (unsigned long) s_mmc.scanMs);
        if (s_mmc.catCount <= 1)
            debugf("BBC MMC: nothing listed - is '%s' a directory on the SD card?\n", s_mmc.file);
    }
    if (s_mmc.evReadErr)
    {
        s_mmc.evReadErr = 0;
        debugf("BBC MMC: block read failed (MMB offset %lu) - is '%s' on the card and long enough?\n",
               (unsigned long) ((s_mmc.rdLba - FAT_DATA_SECTOR) * 512u), s_mmc.file);
    }
    if (s_mmc.evWriteErr)
    {
        s_mmc.evWriteErr = 0;
        debugf("BBC MMC: block write failed (MMB offset %lu)\n", (unsigned long) ((s_mmc.wrLba - FAT_DATA_SECTOR) * 512u));
    }
    if (s_mmc.trace_on)
    {
        uint16_t h = s_mmc.trHead;
        if ((uint16_t) (h - s_mmc.trTail) > MMC_TRACE_N)
            s_mmc.trTail = (uint16_t) (h - MMC_TRACE_N);
        int n = 0; char line[100]; int ll = 0;
        while (s_mmc.trTail != h && n < 48)
        {
            uint32_t e = s_mmc.trace[s_mmc.trTail & (MMC_TRACE_N - 1)];
            s_mmc.trTail++;
            uint8_t kind = (uint8_t) (e >> 24), a = (uint8_t) (e >> 16); uint16_t b = (uint16_t) e;
            switch (kind)
            {
                case TR_VW:    ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " w%X=%02X", a, b); break;
                case TR_VR:    ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " r%X:%02X", a, b); break;
                case TR_CMD:   ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " CMD%u(%04X)", a, b); break;
                case TR_RESP:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " >%02X", a); break;
                case TR_FETCH: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " FETCH%u", b); break;
                case TR_FLUSH: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " FLUSH%u", b); break;
                case TR_DONE:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %cDONE%u", a, b); break;
                default: break;
            }
            if (ll > 80) { debugf("MMC:%s\n", line); ll = 0; line[0] = '\0'; }
            n++;
        }
        if (ll > 0)
            debugf("MMC:%s\n", line);
    }
}

void BBCMMC_DbgStatus(void)
{
    if (!s_mmc.enable)
    {
        debugf("BBC MMC: interface not enabled\n");
        return;
    }
    static const char *stName[] = {"idle", "response", "read-wait", "read-data", "write-token", "write-data", "write-crc", "write-resp", "write-busy"};
    debugf("BBC MMC: '%s' (%s) card %s%s, VIA orb=%02X ddrb=%02X acr=%02X sr=%02X ifr2=%u\n", s_mmc.file,
           s_mmc.dirMode ? "directory, FAT32 facade" : "MMB, FAT16 facade",
           stName[s_mmc.state <= SD_WR_BUSY ? s_mmc.state : 0], s_mmc.idle ? " (SPI idle - not initialised yet)" : "",
           s_mmc.orb, s_mmc.ddrb, s_mmc.acr, s_mmc.sr, s_mmc.ifr2);
    if (s_mmc.dirMode)
        debugf("BBC MMC: catalogue %s: %u entries (%lu dirs, %lu images), %lu clusters, %u skipped, %lu dir-sector writes (RAM only)%s\n",
               s_mmc.catReady ? "ready" : (s_mmc.needScan ? "pending" : "NOT built"),
               (unsigned) (s_mmc.catCount ? s_mmc.catCount - 1u : 0u), (unsigned long) s_mmc.catDirs, (unsigned long) s_mmc.catImages,
               (unsigned long) s_mmc.catClusters, (unsigned) s_mmc.catSkipped, (unsigned long) s_mmc.catWrites,
               s_mmc.catReady ? "" : " - 'bbc mmc rescan' rebuilds it");
    debugf("BBC MMC: %lu commands, %lu reads, %lu writes, cache %lu hits / %lu misses, %lu dirty, %lu flushed, %lu errors%s%s\n",
           (unsigned long) s_mmc.cmds, (unsigned long) s_mmc.reads, (unsigned long) s_mmc.writes,
           (unsigned long) s_mmc.hits, (unsigned long) s_mmc.misses, (unsigned long) s_mmc.dirtyCount,
           (unsigned long) s_mmc.flushes, (unsigned long) s_mmc.errors,
           s_mmc.rdPending ? " [read in flight]" : "", s_mmc.wrPending ? " [write in flight]" : "");
    if (s_mmc.latN)
        debugf("BBC MMC: %lu block fetches, avg %lu us, worst %lu us, total wait %lu ms (<1ms %lu, <5ms %lu, <20ms %lu, >=20ms %lu) - 'ipcstat' splits the SPI side\n",
               (unsigned long) s_mmc.latN, (unsigned long) (s_mmc.latSumUs / s_mmc.latN), (unsigned long) s_mmc.latMaxUs,
               (unsigned long) (s_mmc.latSumUs / 1000u), (unsigned long) s_mmc.latHist[0], (unsigned long) s_mmc.latHist[1],
               (unsigned long) s_mmc.latHist[2], (unsigned long) s_mmc.latHist[3]);
}

// bbc mmc clear - zero the fetch-latency counters (with 'ipcstat clear', before a timed run).
void BBCMMC_DbgClearStats(void)
{
    s_mmc.latN = s_mmc.latSumUs = s_mmc.latMaxUs = 0;
    memset(s_mmc.latHist, 0, sizeof(s_mmc.latHist));
    s_mmc.hits = s_mmc.misses = 0;
}

// bbc mmc rescan - rebuild the catalogue (Core 0; the card answers "initialising" meanwhile).
void BBCMMC_DbgRescan(void)
{
    if (!s_mmc.enable || !s_mmc.dirMode)
    {
        debugf("BBC MMC: not in directory mode\n");
        return;
    }
    s_mmc.needScan = 1;              // the poll posts it to Core 0 once the cache is quiet; the result prints from the poll.
    debugf("BBC MMC: rescan requested - the card reads as initialising until the new catalogue is in\n");
}

// bbc mmc dir [<dos path>] - the catalogue as the ROM sees it (8.3 names), with the SD names.
void BBCMMC_DbgDir(const char *sub)
{
    if (!s_mmc.enable || !s_mmc.dirMode || !s_mmc.catReady)
    {
        debugf("BBC MMC: no catalogue (directory mode only, after the scan)\n");
        return;
    }
    // Find the directory: match 'sub' against the rel path (case-insensitive), "" = root.
    uint32_t d = 0;
    if (sub && sub[0])
    {
        while (*sub == '/') sub++;
        size_t sl = strlen(sub);
        while (sl && sub[sl - 1] == '/') sl--;
        bool found = false;
        for (uint32_t i = 1; i < s_mmc.catCount && !found; i++)
        {
            t_MmcEnt *p = mmcEnt(i);
            if ((p->attr & 0x10) && strlen(p->rel) == sl && strncasecmp(p->rel, sub, sl) == 0) { d = i; found = true; }
        }
        if (!found)
        {
            debugf("BBC MMC: no directory '%s' in the catalogue\n", sub);
            return;
        }
    }
    t_MmcEnt *pd = mmcEnt(d);
    debugf("BBC MMC: /%s - %u entries, cluster %lu\n", pd->rel, (unsigned) pd->childCount, (unsigned long) pd->clust);
    static const char *kindName[] = {"", "SSD", "DSD", "MMB", "DIR"};
    for (uint32_t i = 0; i < pd->childCount; i++)
    {
        uint32_t ci = (uint32_t) pd->childFirst + i;
        if (ci >= s_mmc.catCount) break;
        t_MmcEnt *p = mmcEnt(ci);
        char sn[13];
        memcpy(sn, p->sname, 8); sn[8] = '.'; memcpy(sn + 9, p->sname + 8, 3); sn[12] = '\0';
        debugf("  %-12s %c%c %-3s %9lu  clust %6lu x%-4u  %s\n", sn, (p->attr & 0x10) ? 'D' : '-', (p->attr & 0x01) ? 'L' : '-',
               kindName[p->kind <= MMC_KIND_DIR ? p->kind : 0], (unsigned long) p->size, (unsigned long) p->clust,
               (unsigned) p->nclust, mmcBaseName(p));
    }
}

void BBCMMC_DbgTrace(int on)
{
    s_mmc.trace_on = (uint8_t) (on != 0);
    s_mmc.trTail = s_mmc.trHead;
    debugf("BBC MMC: trace %s\n", on ? "ON (w<reg>=val VIA write, r<reg>:val VIA read, CMDn(arg), >resp, FETCH/FLUSH/DONE blocks)" : "off");
}
