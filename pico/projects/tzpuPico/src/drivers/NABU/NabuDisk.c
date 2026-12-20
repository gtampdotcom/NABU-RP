/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuDisk.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The floppy and hard disk option cards, their disk images on the SD card
//
//                  The cards go in the option slots that no physical card has (one whose port xF reads other
//                  than FFh): the floppy card in the first free one of slots 1-4, the hard disk card in 2, 1, 3, 4,
//                  as MAME's -option1 fdc -option2 hdd. The boot ROM and the BIOSes look for them in every slot.
//
//                  The floppy card is a WD2797 at x0-x3 of its slot (C0-C3 in slot 1), its drive select at xF
//                  (bit 1 drive A, bit 2 B), xF reads 10h. Its disks are .img files as MAME has them: 5 sectors of 1024 bytes
//                  a track, numbered from 1; 40 tracks single sided (200K), double sided (400K), or 80 tracks
//                  double sided (800K, 3.5"). The disk parameter block that MAME puts before the first sector of
//                  track 0 is there to be read by READ TRACK (the BIOSes look for it). A floppy is read whole
//                  into PSRAM; the sectors written go to the card after, by Core 0.
//
//                  The hard disk card is a WD1000 at x0-x7 of its slot (D0-D7 in slot 2), xF reads E8h. Its disk is a CHD
//                  as MAME makes it: version 5, uncompressed, its geometry in the GDDD metadata. Its hunks are
//                  kept, 16 at a time; a sector written goes to the card at once (busy meanwhile), into a new
//                  hunk at the end of the file if its hunk has none yet, as MAME does.
//
//                  No interrupts: the NABU's BIOSes and its IPL ROM wait on the status.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "intercore.h"
#include <string.h>
#include <stdio.h>
#include <strings.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "hardware/xip_cache.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuDisk.h"

#define ND_PATH             MAX_IC_FILENAME_LEN
#define ND_SEC              1024                // A floppy's sector,
#define ND_SECS             5                   // a track's.
#define ND_TRACK_LEN        6250                // Bytes of a track (MFM, 300 rpm).
#define ND_REV_US           200000              // A turn of the disk,
#define ND_INDEX_US         4000                // its index hole.
#define ND_TAIL_READS       3                   // status reads still busy after a transfer's last byte (its CRC).
#define ND_ID_US            2000                // READ ADDRESS: the next ID's coming by, after the command or a select.
#define ND_LOST_US          2000                // READ ADDRESS: its bytes not taken in this long: Lost Data.
#define ND_STEP_US          200                 // A head step, as it is seen (quicker than a drive).
#define ND_LINES            16                  // The hunks of the hard disk kept.
#define ND_NONE             0xFFFFFFFFu
#define ND_FD_BANKS         13                  // 832K: the biggest floppy.
#define ND_MAP_BANKS        3                   // 48K hunks.

// Where its things are in PSRAM: what is to stay over a reset (the paths) after the menu's ROM, in its bank;
// the rest where only the consoles go.
#define ND_STATE_OFF        0x8000
#define ND_FD_BANK_A        (NABU_MSX_CART_BANK)                    // 25-37
#define ND_MAP_BANK         (NABU_MSX_CART_BANK + ND_FD_BANKS)      // 38-40
#define ND_FD_BANK_B        (ND_MAP_BANK + ND_MAP_BANKS)            // 41-53
#define ND_LINE_BANK        (NABU_MSX_BIOS_BANK)                    // 24

enum { NDF_IDLE = 0, NDF_READ, NDF_WRITE, NDF_ADDR, NDF_RTRACK, NDF_WTRACK };
enum { NDH_IDLE = 0, NDH_IN, NDH_OUT, NDH_FORMAT };
enum { NDJ_NONE = 0, NDJ_HREAD, NDJ_HWRITE, NDJ_FLUSH };

typedef struct
{
    uint32_t size;                              // Of the image, 0 = none.
    uint8_t  tracks, heads, fmt;
    uint8_t  pos;                               // The head's track.
    uint8_t  next;                              // READ ADDRESS: the sector under the head.
    uint8_t  dirty[(80 * 2 * ND_SECS + 7) / 8];
} t_NdFloppy;

typedef struct
{
    char       path[NDISK_DRIVES][ND_PATH];
    bool       on;
    bool       probed;                          // The slots, since the reset:
    uint8_t    slots;                           // those with a physical card (bit 0 = slot 1, at C0),
    uint8_t    ids[4];                          // what their xF read.
    uint8_t    fdcPort, hddPort;                // Our cards' (C0, D0, E0, F0), 0 = none.
    // The floppy card.
    t_NdFloppy fd[2];
    int8_t     sel;                             // The drive, -1 = none.
    uint8_t    cmd, status, track, sector, data;
    bool       typeOne;                         // The status is a type I command's.
    uint8_t    tail, tailStatus;                // After the last byte: status reads still busy (the CRC), then this.
    uint32_t   idAt;                            // READ ADDRESS: when its ID comes by (DRQ).
    bool       idWait;                          // READ ADDRESS: no drive selected, waiting for one.
    bool       head, seekErr;
    int8_t     dir;
    uint8_t    state, side;
    uint32_t   busyUntil;
    uint32_t   at, len;                         // Of the transfer.
    uint8_t    addr[6];
    uint8_t    wtSync, wtMode, wtId[4];
    uint16_t   wtCnt;
    bool       flush;                           // Sectors to write to the card.
    // The hard disk card.
    bool       hdOn;
    uint32_t   hunks, hunkBytes, mapOff, fileSize;
    uint16_t   cyls;
    uint8_t    heads, secs;
    uint8_t    hErr, hSc, hSn, hCl, hCh, hSdh, hCmd, hStatus, hState;
    uint32_t   hLba;
    uint16_t   hAt;
    uint8_t    hBuf[512];
    bool       hWantRead, hWantWrite;
    uint32_t   line[ND_LINES];
    int        nextLine, busyLine;
    // Core 0's jobs.
    volatile uint8_t job;
    volatile bool    jobOk;
    uint32_t   jobId, jobHunk, jobLba;
    uint8_t    trackBuf[ND_TRACK_LEN];
    uint8_t    zero[512];                       // A new hunk's other sectors.
} t_NabuDisk;

#define ND(cpu)             ((t_NabuDisk *)&(cpu)->_z80PSRAM->RAM[NABU_MENU_BANK * MEMORY_PAGE_SIZE + ND_STATE_OFF])
#define ND_IMG(cpu, d)      (&(cpu)->_z80PSRAM->RAM[((d) ? ND_FD_BANK_B : ND_FD_BANK_A) * MEMORY_PAGE_SIZE])
#define ND_MAP(cpu)         ((uint32_t *)&(cpu)->_z80PSRAM->RAM[ND_MAP_BANK * MEMORY_PAGE_SIZE])
#define ND_LINE(cpu, d, i)  (&(cpu)->_z80PSRAM->RAM[ND_LINE_BANK * MEMORY_PAGE_SIZE + (i) * (d)->hunkBytes])
_Static_assert(sizeof(t_NabuDisk) <= MEMORY_PAGE_SIZE - ND_STATE_OFF, "the disks' state");
_Static_assert(ND_FD_BANK_B + ND_FD_BANKS <= MEMORY_PAGE_BANKS, "the floppies");

static t_Z80CPU *ndCpu;

// The disk parameter block of each size, as MAME writes it before the first sector of track 0.
static const uint8_t ndDpb[3][18] = {
    {0x00, 0x28, 0x00, 0x03, 0x07, 0x00, 0xC2, 0x00, 0x5F, 0x00, 0xE0, 0x00, 0x00, 0x18, 0x01, 0x00, 0x03, 0x07},
    {0x01, 0x28, 0x00, 0x04, 0x0F, 0x01, 0xC4, 0x00, 0xBF, 0x00, 0xE0, 0x00, 0x00, 0x30, 0x01, 0x00, 0x03, 0x07},
    {0x02, 0x28, 0x00, 0x04, 0x0F, 0x00, 0x8C, 0x01, 0x7F, 0x01, 0xFC, 0x00, 0x00, 0x61, 0x01, 0x00, 0x03, 0x07},
};

static bool ndExt(const char *path, const char *ext)
{
    const char *dot = strrchr(path, '.');
    return dot != NULL && strcasecmp(dot, ext) == 0;
}

bool NabuDisk_IsImage(const char *path)
{
    return ndExt(path, ".img") || ndExt(path, ".chd");
}

bool NabuDisk_IsHard(const char *path)
{
    return ndExt(path, ".chd");
}

const char *NabuDisk_Path(t_Z80CPU *cpu, int drive)
{
    return ND(cpu)->path[drive];
}

void NabuDisk_SetPath(t_Z80CPU *cpu, int drive, const char *path)
{
    snprintf(ND(cpu)->path[drive], ND_PATH, "%s", path);
}

void NabuDisk_Init(t_Z80CPU *cpu)
{
    memset(ND(cpu), 0, sizeof(t_NabuDisk));
    ndCpu = cpu;
}

bool NabuDisk_On(t_Z80CPU *cpu)
{
    return ND(cpu)->on;
}

static uint32_t ndNow(void)
{
    return (uint32_t)time_us_64();
}

static uint16_t ndCrc(uint16_t crc, uint8_t b)
{
    crc ^= (uint16_t)b << 8;
    for (int i = 0; i < 8; i++)
        crc = crc & 0x8000 ? (uint16_t)(crc << 1) ^ 0x1021 : (uint16_t)(crc << 1);
    return crc;
}

static uint32_t ndBe(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// ---------------------------------------------------------------------------
// Mounting (Core 0)
// ---------------------------------------------------------------------------
static const char *ndMountFloppy(t_Z80CPU *cpu, t_NabuDisk *d, int n)
{
    t_NdFloppy *f = &d->fd[n];
    uint32_t    size;
    bool        isDir;

    memset(f, 0, sizeof(*f));
    if (d->path[n][0] == '\0')
        return NULL;
    if (!ESP_fileSize(d->path[n], &size, &isDir) || isDir)
        return "Floppy image not found";
    if (size != 40 * ND_SECS * ND_SEC && size != 80 * ND_SECS * ND_SEC && size != 160 * ND_SECS * ND_SEC)
        return "Not a NABU floppy (200K/400K/800K)";
    if (ESP_readFileAt(d->path[n], 0, ND_IMG(cpu, n), size) != (int)size)
        return "Cannot read the floppy image";
    f->size   = size;
    f->fmt    = size == 40 * ND_SECS * ND_SEC ? 0 : size == 80 * ND_SECS * ND_SEC ? 1 : 2;
    f->tracks = f->fmt == 2 ? 80 : 40;
    f->heads  = f->fmt == 0 ? 1 : 2;
    f->next   = 1;
    return NULL;
}

static const char *ndMountHard(t_Z80CPU *cpu, t_NabuDisk *d)
{
    uint8_t  h[0x7C];
    uint8_t  meta[16 + 64];
    bool     isDir;

    d->hdOn = false;
    if (d->path[NDISK_HARD][0] == '\0')
        return NULL;
    if (!ESP_fileSize(d->path[NDISK_HARD], &d->fileSize, &isDir) || isDir)
        return "Hard disk image not found";
    if (ESP_readFileAt(d->path[NDISK_HARD], 0, h, sizeof(h)) != (int)sizeof(h) || memcmp(h, "MComprHD", 8) != 0)
        return "Not a CHD";
    if (ndBe(&h[12]) != 5)
        return "CHD: only version 5";
    for (int i = 0; i < 4; i++)
        if (ndBe(&h[16 + i * 4]) != 0)
            return "CHD is compressed (chdman -c none)";
    for (int i = 0x68; i < 0x7C; i++)
        if (h[i] != 0)
            return "CHD has a parent";
    uint32_t logical = ndBe(&h[0x24]), metaOff = ndBe(&h[0x34]);
    d->mapOff    = ndBe(&h[0x2C]);
    d->hunkBytes = ndBe(&h[0x38]);
    if (ndBe(&h[0x20]) != 0 || ndBe(&h[0x28]) != 0 || ndBe(&h[0x30]) != 0 || d->hunkBytes < 512 ||
        d->hunkBytes % 512 != 0 || d->hunkBytes * ND_LINES > MEMORY_PAGE_SIZE || ndBe(&h[0x3C]) != 512)
        return "CHD: not a disk of 512 byte sectors";
    d->hunks = (logical + d->hunkBytes - 1) / d->hunkBytes;
    if (d->hunks * 4 > ND_MAP_BANKS * MEMORY_PAGE_SIZE)
        return "CHD too big (192M limit)";
    // The geometry.
    d->cyls = 0;
    while (metaOff != 0 && metaOff < d->fileSize)
    {
        memset(meta, 0, sizeof(meta));
        if (ESP_readFileAt(d->path[NDISK_HARD], metaOff, meta, sizeof(meta) - 1) < 16)
            break;
        if (memcmp(meta, "GDDD", 4) == 0)
        {
            unsigned c, hd, s, b;
            if (sscanf((const char *)&meta[16], "CYLS:%u,HEADS:%u,SECS:%u,BPS:%u", &c, &hd, &s, &b) == 4 && b == 512 &&
                c > 0 && c < 65536 && hd > 0 && hd <= 8 && s > 0 && s <= 255)
            {
                d->cyls  = (uint16_t)c;
                d->heads = (uint8_t)hd;
                d->secs  = (uint8_t)s;
            }
            break;
        }
        metaOff = ndBe(&meta[12]);
    }
    if (d->cyls == 0)
        return "CHD has no hard disk geometry";
    uint32_t *map = ND_MAP(cpu);
    if (ESP_readFileAt(d->path[NDISK_HARD], d->mapOff, (uint8_t *)map, d->hunks * 4) != (int)(d->hunks * 4))
        return "Cannot read the CHD";
    for (uint32_t i = 0; i < d->hunks; i++)
        map[i] = ndBe((const uint8_t *)&map[i]);
    for (int i = 0; i < ND_LINES; i++)
        d->line[i] = ND_NONE;
    d->nextLine = 0;
    d->hdOn     = true;
    return NULL;
}

// Core 1: the physical cards, read as the IPL ROM does (their port xF).
static void ndProbe(t_Z80CPU *cpu, t_NabuDisk *d)
{
    uint8_t id[4];

    d->slots = 0;
    for (int s = 0; s < 4; s++)
    {
        id[s] = d->ids[s] = Z80CPU_readPhysicalIO(cpu, (uint16_t)(0xCF + s * 0x10));
        if (id[s] != 0xFF)
            d->slots |= (uint8_t)(1 << s);
    }
    d->probed = true;
    if (d->slots != 0)
        debugf("NabuDisk: option slots %02X %02X %02X %02X\r\n", id[0], id[1], id[2], id[3]);
}

const uint8_t *NabuDisk_Slots(t_Z80CPU *cpu)
{
    t_NabuDisk *d = ND(cpu);

    if (!d->probed && !d->on)
        ndProbe(cpu, d);
    return d->ids;
}

static uint8_t ndFreeSlot(uint8_t *used, const uint8_t order[4])
{
    for (int i = 0; i < 4; i++)
        if ((*used & (1 << order[i])) == 0)
        {
            *used |= (uint8_t)(1 << order[i]);
            return (uint8_t)(0xC0 + order[i] * 0x10);
        }
    return 0;
}

static const char *ndPlace(t_NabuDisk *d)
{
    static const uint8_t fdcOrder[4] = {0, 1, 2, 3}, hddOrder[4] = {1, 0, 2, 3};
    uint8_t used = d->slots;

    d->fdcPort = (d->fd[0].size != 0 || d->fd[1].size != 0) ? ndFreeSlot(&used, fdcOrder) : 0;
    d->hddPort = d->hdOn ? ndFreeSlot(&used, hddOrder) : 0;
    if ((d->fdcPort == 0 && (d->fd[0].size != 0 || d->fd[1].size != 0)) || (d->hddPort == 0 && d->hdOn))
        return "No free option slot";
    return NULL;
}

const char *NabuDisk_Mount(t_Z80CPU *cpu)
{
    t_NabuDisk *d = ND(cpu);
    const char *err;

    ndCpu = cpu;
    d->on = false;
    if ((err = ndMountFloppy(cpu, d, 0)) != NULL || (err = ndMountFloppy(cpu, d, 1)) != NULL ||
        (err = ndMountHard(cpu, d)) != NULL || (err = ndPlace(d)) != NULL)
    {
        debugf("NabuDisk: %s\r\n", err);
        return err;
    }
    debugf("NabuDisk: A %s, B %s, hard disk %s\r\n", d->fd[0].size ? d->path[0] : "-", d->fd[1].size ? d->path[1] : "-",
           d->hdOn ? d->path[NDISK_HARD] : "-");
    debugf("NabuDisk: floppy card %02X, hard disk card %02X\r\n", d->fdcPort, d->hddPort);
    return NULL;
}

// ---------------------------------------------------------------------------
// Core 0's jobs
// ---------------------------------------------------------------------------
static bool ndWriteFloppySec(t_Z80CPU *cpu, t_NabuDisk *d, int n, uint32_t s)
{
    uint8_t *p = ND_IMG(cpu, n) + s * ND_SEC;
    return ESP_writeSector(d->path[n], (int)(s * ND_SEC), p, 512) &&
           ESP_writeSector(d->path[n], (int)(s * ND_SEC + 512), p + 512, 512);
}

void NabuDisk_Flush(t_Z80CPU *cpu)
{
    t_NabuDisk *d = ND(cpu);

    for (int n = 0; n < 2; n++)
    {
        t_NdFloppy *f = &d->fd[n];
        for (uint32_t s = 0; f->size != 0 && s < f->size / ND_SEC; s++)
        {
            if (!(f->dirty[s / 8] & (1 << (s % 8))))
                continue;
            f->dirty[s / 8] &= (uint8_t)~(1 << (s % 8));
            __dmb();
            if (!ndWriteFloppySec(cpu, d, n, s))
                debugf("NabuDisk: cannot write sector %lu of %s\r\n", (unsigned long)s, d->path[n]);
        }
    }
}

static bool ndHardWrite(t_Z80CPU *cpu, t_NabuDisk *d)
{
    uint32_t       sph  = d->hunkBytes / 512;
    uint32_t       hunk = d->jobLba / sph;
    uint32_t      *map  = ND_MAP(cpu);
    const char    *path = d->path[NDISK_HARD];

    if (map[hunk] == 0)
    {
        // A hunk at the end of the file, as MAME adds them: zeros, the sector, then the map.
        uint32_t at = (d->fileSize + d->hunkBytes - 1) / d->hunkBytes;
        for (uint32_t i = 0; i < sph; i++)
            if (!ESP_writeSector(path, (int)(at * d->hunkBytes + i * 512), i == d->jobLba % sph ? d->hBuf : d->zero, 512))
                return false;
        uint8_t be[4] = {(uint8_t)(at >> 24), (uint8_t)(at >> 16), (uint8_t)(at >> 8), (uint8_t)at};
        if (!ESP_writeSector(path, (int)(d->mapOff + hunk * 4), be, 4))
            return false;
        map[hunk]   = at;
        d->fileSize = (at + 1) * d->hunkBytes;
        return true;
    }
    return ESP_writeSector(path, (int)(map[hunk] * d->hunkBytes + (d->jobLba % sph) * 512), d->hBuf, 512);
}

static void ndJob(void *ctx)
{
    t_NabuDisk *d = ctx;
    t_Z80CPU   *cpu = ndCpu;

    switch (d->job)
    {
        case NDJ_HREAD:
        {
            uint8_t  *to  = ND_LINE(cpu, d, d->busyLine);
            uint32_t  at  = ND_MAP(cpu)[d->jobHunk];
            if (at == 0)
            {
                memset(to, 0, d->hunkBytes);
                d->jobOk = true;
            }
            else
                d->jobOk = ESP_readFileAt(d->path[NDISK_HARD], at * d->hunkBytes, to, d->hunkBytes) == (int)d->hunkBytes;
            break;
        }
        case NDJ_HWRITE:
            d->jobOk = ndHardWrite(cpu, d);
            break;

        case NDJ_FLUSH:
            NabuDisk_Flush(cpu);
            d->jobOk = true;
            break;
    }
    __dmb();
}

static bool ndQueue(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t job)
{
    t_CoreMsg msg;

    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = d;
    msg.requestId = ++d->jobId;
    msg.jobOp.fn  = ndJob;
    msg.jobOp.ctx = d;
    d->job   = job;
    d->jobOk = false;
    __dmb();
    if (!queue_try_add(&cpu->requestQueue, &msg))
    {
        d->job = NDJ_NONE;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The hard disk card (Core 1)
// ---------------------------------------------------------------------------
#define HS_ERR  0x01
#define HS_DRQ  0x08
#define HS_SC   0x10
#define HS_RDY  0x40
#define HS_BSY  0x80

static bool hdReady(t_NabuDisk *d)
{
    return d->hdOn && (d->hSdh & 0x18) == 0;
}

static void hdEnd(t_NabuDisk *d, uint8_t err)
{
    d->hState  = NDH_IDLE;
    d->hErr    = err;
    d->hStatus = (uint8_t)((hdReady(d) ? HS_RDY | HS_SC : 0) | (err ? HS_ERR : 0));
}

// The sector of the task file, or false (ID not found).
static bool hdLba(t_NabuDisk *d)
{
    uint16_t cyl  = (uint16_t)(d->hCl | d->hCh << 8);
    uint8_t  head = d->hSdh & 7;
    if (cyl >= d->cyls || head >= d->heads || d->hSn >= d->secs)
        return false;
    d->hLba = ((uint32_t)cyl * d->heads + head) * d->secs + d->hSn;
    return true;
}

// The sector, from what is kept, or a job to read its hunk.
static void hdFetch(t_Z80CPU *cpu, t_NabuDisk *d)
{
    uint32_t sph  = d->hunkBytes / 512;
    uint32_t hunk = d->hLba / sph;
    for (int i = 0; i < ND_LINES; i++)
    {
        if (d->line[i] == hunk)
        {
            memcpy(d->hBuf, ND_LINE(cpu, d, i) + (d->hLba % sph) * 512, 512);
            d->hAt     = 0;
            d->hState  = NDH_IN;
            d->hStatus = HS_RDY | HS_SC | HS_DRQ;
            return;
        }
    }
    d->hStatus   = HS_BSY;
    d->hWantRead = true;
}

static void hdCommand(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t cmd)
{
    d->hCmd = cmd;
    d->hErr = 0;
    if (!hdReady(d))
    {
        hdEnd(d, 0x04);                                 // Aborted.
        return;
    }
    switch (cmd >> 4)
    {
        case 0x1:                                       // Restore, seek.
        case 0x7:
            hdEnd(d, 0);
            break;

        case 0x2:                                       // Read a sector.
            if (!hdLba(d))
                hdEnd(d, 0x10);
            else
                hdFetch(cpu, d);
            break;

        case 0x3:                                       // Write one: its data first.
        case 0x5:                                       // Format a track: an interleave table first.
            d->hAt     = 0;
            d->hState  = (cmd >> 4) == 3 ? NDH_OUT : NDH_FORMAT;
            d->hStatus = HS_RDY | HS_SC | HS_DRQ;
            break;

        default:
            hdEnd(d, 0x04);
            break;
    }
}

// A sector written: into what is kept, then the card.
static void hdWritten(t_Z80CPU *cpu, t_NabuDisk *d)
{
    uint32_t sph = d->hunkBytes / 512;
    for (int i = 0; i < ND_LINES; i++)
        if (d->line[i] == d->hLba / sph)
            memcpy(ND_LINE(cpu, d, i) + (d->hLba % sph) * 512, d->hBuf, 512);
    d->hStatus    = HS_BSY;
    d->hWantWrite = true;
}

// The next sector of a format: zeros.
static void hdFormatNext(t_Z80CPU *cpu, t_NabuDisk *d)
{
    if (d->hSc == 0)
    {
        hdEnd(d, 0);
        return;
    }
    d->hSc--;
    if (!hdLba(d))
    {
        hdEnd(d, 0x10);
        return;
    }
    memset(d->hBuf, 0, sizeof(d->hBuf));
    d->hSn++;
    hdWritten(cpu, d);
}

static uint8_t hdRead(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t reg)
{
    if ((d->hStatus & HS_BSY) && reg != 7)
        return d->hStatus;
    switch (reg)
    {
        case 0:
            if (d->hState != NDH_IN)
                return 0;
            {
                uint8_t v = d->hBuf[d->hAt++];
                if (d->hAt >= 512)
                    hdEnd(d, 0);
                return v;
            }
        case 1: return d->hErr;
        case 2: return d->hSc;
        case 3: return d->hSn;
        case 4: return d->hCl;
        case 5: return d->hCh;
        case 6: return d->hSdh;
        default:
            (void)cpu;
            return d->hStatus;
    }
}

static void hdWrite(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t reg, uint8_t data)
{
    switch (reg)
    {
        case 0:
            if (d->hState != NDH_OUT && d->hState != NDH_FORMAT)
                break;
            d->hBuf[d->hAt++] = data;
            if (d->hAt < 512)
                break;
            if (d->hState == NDH_FORMAT)
            {
                d->hSn = 0;
                hdFormatNext(cpu, d);
            }
            else if (!hdLba(d))
                hdEnd(d, 0x10);
            else
                hdWritten(cpu, d);
            break;
        case 1: break;                                  // Write precompensation.
        case 2: d->hSc = data; break;
        case 3: d->hSn = data; break;
        case 4: d->hCl = data; break;
        case 5: d->hCh = data; break;
        case 6:
            d->hSdh = data;
            if (!(d->hStatus & HS_BSY))
                d->hStatus = (uint8_t)((d->hStatus & ~(HS_RDY | HS_SC)) | (hdReady(d) ? HS_RDY | HS_SC : 0));
            break;
        default:
            hdCommand(cpu, d, data);
            break;
    }
}

// ---------------------------------------------------------------------------
// The floppy card (Core 1)
// ---------------------------------------------------------------------------
#define FS_BUSY 0x01
#define FS_DRQ  0x02
#define FS_INDEX 0x02
#define FS_TRK0 0x04
#define FS_LOST 0x04
#define FS_RNF  0x10
#define FS_SEEK 0x10
#define FS_HEAD 0x20

static t_NdFloppy *fdDrive(t_NabuDisk *d)
{
    return d->sel >= 0 && d->fd[d->sel].size != 0 ? &d->fd[d->sel] : NULL;
}

static void fdEnd(t_NabuDisk *d, uint8_t status)
{
#ifdef NDISK_TRACE
    debugf("FDC end %02X status %02X at %lu trk %u sec %u pos %u\n", d->cmd, status, (unsigned long)d->at, d->track, d->sector, d->sel >= 0 ? d->fd[d->sel].pos : 99);
#endif
    d->state  = NDF_IDLE;
    d->status = status;
    d->tail   = 0;
}

// The end of a transfer, at its last byte: busy a little longer, DRQ off, as the chip is while it handles the CRC.
static void fdEndTail(t_NabuDisk *d, uint8_t status)
{
    fdEnd(d, status);
    d->status     = FS_BUSY;
    d->tail       = ND_TAIL_READS;
    d->tailStatus = status;
}

// READ ADDRESS: DRQ once its ID has come by (none while no drive is selected), Lost Data if its bytes are not taken.
static void fdAddrTick(t_NabuDisk *d)
{
    if (d->state != NDF_ADDR || d->idWait || d->at != 0)
        return;
    uint32_t now = ndNow();
    if ((int32_t)(now - d->idAt) < 0)
        return;
    if ((int32_t)(now - d->idAt) > ND_LOST_US)
        fdEnd(d, FS_LOST);
    else
        d->status = FS_BUSY | FS_DRQ;
}

static uint8_t fdStatus(t_NabuDisk *d)
{
    if (!d->typeOne)
    {
        fdAddrTick(d);
        if (d->tail != 0 && --d->tail == 0)
            d->status = d->tailStatus;
        return d->status;
    }
    t_NdFloppy *f    = fdDrive(d);
    uint8_t     s    = d->seekErr ? FS_SEEK : 0;
    uint32_t    now  = ndNow();
    if ((int32_t)(d->busyUntil - now) > 0)
        s |= FS_BUSY;
    if (d->head)
        s |= FS_HEAD;
    if (d->sel >= 0 && d->fd[d->sel].pos == 0)
        s |= FS_TRK0;
    if (f != NULL && now % ND_REV_US < ND_INDEX_US)
        s |= FS_INDEX;
    return s;
}

// The image's sector, NULL = not found.
static uint8_t *fdSector(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t track, uint8_t side, uint8_t sec)
{
    t_NdFloppy *f = fdDrive(d);
    if (f == NULL || f->pos != track || f->pos >= f->tracks || side >= f->heads || sec < 1 || sec > ND_SECS)
        return NULL;
    return ND_IMG(cpu, d->sel) + (((uint32_t)track * f->heads + side) * ND_SECS + sec - 1) * ND_SEC;
}

static void fdDirty(t_NabuDisk *d, const uint8_t *p, t_Z80CPU *cpu)
{
    uint32_t s = (uint32_t)(p - ND_IMG(cpu, d->sel)) / ND_SEC;
    d->fd[d->sel].dirty[s / 8] |= (uint8_t)(1 << (s % 8));
    d->flush = true;
}

// What READ TRACK reads: MAME's track, the disk parameter block first on track 0, side 0.
static void fdMakeTrack(t_Z80CPU *cpu, t_NabuDisk *d)
{
    t_NdFloppy *f = fdDrive(d);
    uint8_t    *t = d->trackBuf;
    uint32_t    n = 0;

    memset(t, 0x4E, ND_TRACK_LEN);
    if (f == NULL || f->pos >= f->tracks || d->side >= f->heads)
        return;
    if (f->pos == 0 && d->side == 0)
    {
        t[n++] = 0x21;
        t[n++] = 0xA1;
        n += 12;
        t[n++] = 0x19;
        t[n++] = 0x0F;
        t[n++] = 0x2D;
        t[n++] = 0x1A;
        memcpy(&t[n], ndDpb[f->fmt], 18);
        n += 18;
    }
    n += 32;
    for (uint8_t s = 1; s <= ND_SECS; s++)
    {
        uint16_t crc = 0xFFFF;
        memset(&t[n], 0, 12);
        n += 12;
        uint8_t id[8] = {0xA1, 0xA1, 0xA1, 0xFE, f->pos, d->side, s, 3};
        for (int i = 0; i < 8; i++)
            crc = ndCrc(crc, t[n++] = id[i]);
        t[n++] = (uint8_t)(crc >> 8);
        t[n++] = (uint8_t)crc;
        n += 22;
        memset(&t[n], 0, 12);
        n += 12;
        crc = 0xFFFF;
        static const uint8_t dam[4] = {0xA1, 0xA1, 0xA1, 0xFB};
        for (int i = 0; i < 4; i++)
            crc = ndCrc(crc, t[n++] = dam[i]);
        const uint8_t *p = ND_IMG(cpu, d->sel) + (((uint32_t)f->pos * f->heads + d->side) * ND_SECS + s - 1) * ND_SEC;
        for (int i = 0; i < ND_SEC; i++)
            crc = ndCrc(crc, t[n++] = p[i]);
        t[n++] = (uint8_t)(crc >> 8);
        t[n++] = (uint8_t)crc;
        n += 40;
    }
}

// A byte of WRITE TRACK: the sectors' data go where their IDs say.
static void fdTrackByte(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t b)
{
    if (d->wtMode == 1)                                 // An ID.
    {
        d->wtId[d->wtCnt++] = b;
        if (d->wtCnt == 4)
            d->wtMode = 0;
        return;
    }
    if (d->wtMode == 2)                                 // A sector's data.
    {
        uint8_t *p = d->wtId[3] == 3 ? fdSector(cpu, d, d->wtId[0], d->wtId[1], d->wtId[2]) : NULL;
        if (p != NULL)
        {
            p[d->wtCnt] = b;
            if (d->wtCnt == ND_SEC - 1)
                fdDirty(d, p, cpu);
        }
        if (++d->wtCnt >= (128u << (d->wtId[3] & 3)))
            d->wtMode = 0;
        return;
    }
    if (b == 0xF5)
    {
        d->wtSync++;
        return;
    }
    if (d->wtSync > 0 && b == 0xFE)
    {
        d->wtMode = 1;
        d->wtCnt  = 0;
    }
    else if (d->wtSync > 0 && (b == 0xFB || b == 0xF8))
    {
        d->wtMode = 2;
        d->wtCnt  = 0;
    }
    d->wtSync = 0;
}

static void fdTypeOne(t_NabuDisk *d, uint8_t cmd)
{
    t_NdFloppy *f     = d->sel >= 0 ? &d->fd[d->sel] : NULL;
    int         steps = 0;
    uint8_t     maxPos = f != NULL && f->size != 0 ? (uint8_t)(f->tracks + 1) : 81;

    d->typeOne = true;
    d->seekErr = false;
    d->head    = (cmd & 0x08) != 0;
    if ((cmd & 0xF0) == 0x00)                           // Restore.
    {
        steps = f != NULL ? f->pos : 0;
        if (f != NULL)
            f->pos = 0;
        d->track = 0;
    }
    else if ((cmd & 0xF0) == 0x10)                      // Seek: to the data register's track.
    {
        int to = d->data;
        steps = to - d->track;
        d->dir = steps < 0 ? -1 : 1;
        if (f != NULL)
        {
            int pos = f->pos + steps;
            f->pos = (uint8_t)(pos < 0 ? 0 : pos > maxPos ? maxPos : pos);
        }
        d->track = (uint8_t)to;
        if (steps < 0)
            steps = -steps;
    }
    else                                                // Step, in, out.
    {
        if ((cmd & 0xE0) == 0x40)
            d->dir = 1;
        else if ((cmd & 0xE0) == 0x60)
            d->dir = -1;
        if (f != NULL)
        {
            int pos = f->pos + d->dir;
            f->pos = (uint8_t)(pos < 0 ? 0 : pos > maxPos ? maxPos : pos);
        }
        if (cmd & 0x10)
            d->track = (uint8_t)(d->track + d->dir);
        steps = 1;
    }
    if (cmd & 0x04)                                     // Verify: an ID of the track there.
    {
        t_NdFloppy *g = fdDrive(d);
        d->seekErr = g == NULL || g->pos >= g->tracks || g->pos != d->track;
        d->head    = true;
    }
    d->busyUntil = ndNow() + 100 + (uint32_t)steps * ND_STEP_US;
}

static void fdCommand(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t cmd)
{
    if ((cmd & 0xF0) == 0xD0)                           // Force interrupt.
    {
        if (d->tail != 0)
            d->status = d->tailStatus, d->tail = 0;
        if (d->state != NDF_IDLE || (!d->typeOne && (d->status & FS_BUSY)))
            fdEnd(d, (uint8_t)(d->status & ~(FS_BUSY | FS_DRQ)));
        else
            d->typeOne = true;
        d->busyUntil = ndNow();
        return;
    }
    if (d->state != NDF_IDLE)
        return;                                         // Busy: only a force interrupt.
    d->cmd = cmd;
#ifdef NDISK_TRACE
    debugf("FDC cmd %02X trk %u sec %u data %u sel %d pos %u\n", cmd, d->track, d->sector, d->data, d->sel, d->sel >= 0 ? d->fd[d->sel].pos : 99);
#endif
    if (!(cmd & 0x80))
    {
        fdTypeOne(d, cmd);
        return;
    }
    d->typeOne = false;
    d->head    = true;
    d->side    = (cmd >> 1) & 1;
    t_NdFloppy *f = fdDrive(d);
    switch (cmd & 0xF0)
    {
        case 0x80:                                      // Read sectors.
        case 0x90:
        case 0xA0:                                      // Write sectors.
        case 0xB0:
            if (fdSector(cpu, d, d->track, d->side, d->sector) == NULL)
            {
                fdEnd(d, FS_RNF);
                return;
            }
            d->state  = cmd & 0x20 ? NDF_WRITE : NDF_READ;
            d->at     = 0;
            d->len    = ND_SEC;
            d->status = FS_BUSY | FS_DRQ;
            break;

        case 0xC0:                                      // Read an address: the next sector's ID.
        {
            if (f == NULL || f->pos >= f->tracks || d->side >= f->heads)
            {
                fdEnd(d, FS_RNF);
                return;
            }
            uint16_t crc = 0xFFFF;
            uint8_t  id[8] = {0xA1, 0xA1, 0xA1, 0xFE, f->pos, d->side, f->next, 3};
            for (int i = 0; i < 8; i++)
                crc = ndCrc(crc, id[i]);
            memcpy(d->addr, &id[4], 4);
            d->addr[4] = (uint8_t)(crc >> 8);
            d->addr[5] = (uint8_t)crc;
            f->next    = (uint8_t)(f->next % ND_SECS + 1);
            d->sector  = f->pos;                        // As the WD279x does.
            d->state   = NDF_ADDR;
            d->at      = 0;
            d->len     = 6;
            d->status  = FS_BUSY;                       // DRQ when the ID comes by.
            d->idAt    = ndNow() + ND_ID_US;
            d->idWait  = false;
            break;
        }
        case 0xE0:                                      // Read a track.
            fdMakeTrack(cpu, d);
            d->state  = NDF_RTRACK;
            d->at     = 0;
            d->len    = ND_TRACK_LEN;
            d->status = f != NULL ? FS_BUSY | FS_DRQ : FS_BUSY;
            if (f == NULL)
                fdEnd(d, 0);
            break;

        case 0xF0:                                      // Write a track (format).
            if (f == NULL || f->pos >= f->tracks || d->side >= f->heads)
            {
                fdEnd(d, FS_RNF);
                return;
            }
            d->state  = NDF_WTRACK;
            d->at     = 0;
            d->len    = ND_TRACK_LEN;
            d->wtSync = d->wtMode = 0;
            d->status = FS_BUSY | FS_DRQ;
            break;
    }
}

static uint8_t fdReadData(t_Z80CPU *cpu, t_NabuDisk *d)
{
    switch (d->state)
    {
        case NDF_READ:
        {
            const uint8_t *p = fdSector(cpu, d, d->track, d->side, d->sector);
            if (p == NULL)
            {
                fdEnd(d, FS_RNF);
                return d->data;
            }
            d->data = p[d->at];
            break;
        }
        case NDF_ADDR:
            fdAddrTick(d);
            if (d->state != NDF_ADDR || !(d->status & FS_DRQ))
                return d->data;                         // Not yet (or lost).
            d->data = d->addr[d->at];
            break;
        case NDF_RTRACK:
            d->data = d->trackBuf[d->at];
            break;
        default:
            return d->data;
    }
    if (++d->at < d->len)
        return d->data;
    if (d->state == NDF_READ && (d->cmd & 0x10) && fdSector(cpu, d, d->track, d->side, (uint8_t)(d->sector + 1)) != NULL)
    {
        d->sector++;                                    // Multiple: the next.
        d->at = 0;
        return d->data;
    }
    fdEndTail(d, d->state == NDF_READ && (d->cmd & 0x10) ? FS_RNF : 0);
    return d->data;
}

static void fdWriteData(t_Z80CPU *cpu, t_NabuDisk *d, uint8_t data)
{
    d->data = data;
    if (d->state == NDF_WRITE)
    {
        uint8_t *p = fdSector(cpu, d, d->track, d->side, d->sector);
        if (p == NULL)
        {
            fdEnd(d, FS_RNF);
            return;
        }
        p[d->at] = data;
        if (++d->at < d->len)
            return;
        fdDirty(d, p, cpu);
        if ((d->cmd & 0x10) && fdSector(cpu, d, d->track, d->side, (uint8_t)(d->sector + 1)) != NULL)
        {
            d->sector++;
            d->at = 0;
            return;
        }
        fdEndTail(d, d->cmd & 0x10 ? FS_RNF : 0);
    }
    else if (d->state == NDF_WTRACK)
    {
        fdTrackByte(cpu, d, data);
        if (++d->at >= d->len)
            fdEndTail(d, 0);
    }
}

// ---------------------------------------------------------------------------
// The ports, the jobs' answers (Core 1)
// ---------------------------------------------------------------------------
void NabuDisk_PollCB(t_Z80CPU *cpu)
{
    t_NabuDisk *d = ND(cpu);
    t_CoreMsg   msg;

    if (!d->probed && !d->on)
        ndProbe(cpu, d);
    if (d->job != NDJ_NONE)
    {
        if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE || msg.context != d)
            return;
        queue_try_remove(&cpu->responseQueue, &msg);
        if (msg.requestId != d->jobId)
            return;
        __dmb();
        uint8_t job = d->job;
        d->job = NDJ_NONE;
        if (job == NDJ_HREAD)
        {
            d->line[d->busyLine] = d->jobOk ? d->jobHunk : ND_NONE;
            if (!d->jobOk)
                hdEnd(d, 0x40);
            else if (d->hState == NDH_IDLE && (d->hStatus & HS_BSY))
                hdFetch(cpu, d);
        }
        else if (job == NDJ_HWRITE)
        {
            if (!d->jobOk)
                hdEnd(d, 0x40);
            else if (d->hState == NDH_FORMAT)
                hdFormatNext(cpu, d);
            else
                hdEnd(d, 0);
        }
    }
    if (d->hWantRead)
    {
        d->hWantRead = false;
        d->busyLine  = d->nextLine;
        d->nextLine  = (d->nextLine + 1) % ND_LINES;
        d->line[d->busyLine] = ND_NONE;
        d->jobHunk   = d->hLba / (d->hunkBytes / 512);
        if (!ndQueue(cpu, d, NDJ_HREAD))
            d->hWantRead = true;
    }
    else if (d->hWantWrite)
    {
        d->hWantWrite = false;
        d->jobLba     = d->hLba;
        if (!ndQueue(cpu, d, NDJ_HWRITE))
            d->hWantWrite = true;
    }
    else if (d->flush)
    {
        d->flush = false;
        if (!ndQueue(cpu, d, NDJ_FLUSH))
            d->flush = true;
    }
}

uint8_t NabuDisk_IO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_NabuDisk *d    = ND(cpu);
    uint8_t     port = (uint8_t)addr;
    uint8_t     reg  = port & 0x0F;

    if ((port & 0xF0) == d->hddPort)
    {
        if (reg == 0x0F)
            return read ? NDISK_HDD_ID : 0;
        if (reg > 7)
            return 0xFF;
        if (!read)
        {
            hdWrite(cpu, d, reg, data);
            return 0;
        }
        if (reg == 7 && (d->hStatus & HS_BSY))
            NabuDisk_PollCB(cpu);
        return hdRead(cpu, d, reg);
    }
    if (reg == 0x0F)
    {
        if (read)
            return NDISK_FDC_ID;
        d->sel = data & 4 ? 1 : data & 2 ? 0 : -1;
        if (d->state == NDF_ADDR && !(d->status & FS_DRQ))
        {
            if (d->sel < 0)
                d->idWait = true;                       // No drive: no ID comes by.
            else if (d->idWait)
            {
                d->idWait = false;
                d->idAt   = ndNow() + ND_ID_US;
            }
        }
        return 0;
    }
    if (read)
    {
        switch (reg)
        {
            case 0: return fdStatus(d);
            case 1: return d->track;
            case 2: return d->sector;
            case 3: return fdReadData(cpu, d);
            default: return 0xFF;
        }
    }
    switch (reg)
    {
        case 0: fdCommand(cpu, d, data); break;
        case 1: if (d->state == NDF_IDLE) d->track = data; break;
        case 2: if (d->state == NDF_IDLE) d->sector = data; break;
        case 3: fdWriteData(cpu, d, data); break;
    }
    return 0;
}

void NabuDisk_Start(t_Z80CPU *cpu)
{
    t_NabuDisk *d = ND(cpu);

    ndCpu = cpu;
    (void)ndPlace(d);                                   // As the mount had them; one without a slot stays out.
    d->state = NDF_IDLE;
    d->status = 0;
    d->typeOne = true;
    d->sel = -1;
    d->track = d->sector = d->data = 0;
    d->busyUntil = ndNow();
    d->hState = NDH_IDLE;
    d->hSdh = 0x20;
    d->hWantRead = d->hWantWrite = false;
    hdEnd(d, 0);
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;
        if ((d->fdcPort != 0 && (port & 0xF0) == d->fdcPort) || (d->hddPort != 0 && (port & 0xF0) == d->hddPort))
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuDisk_IO;
    }
    __dsb();
    xip_cache_clean_all();                              // As in NabuPC_Init.
    d->on = d->fdcPort != 0 || d->hddPort != 0;
}

void NabuDisk_Stop(t_Z80CPU *cpu)
{
    t_NabuDisk *d = ND(cpu);

    d->probed = false;                                  // Again, while the menu runs.
    if (!d->on)
        return;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        if (cpu->_z80PSRAM->ioPtr[idx] == (t_MemoryFunc)NabuDisk_IO)
            cpu->_z80PSRAM->ioPtr[idx] = NULL;
    __dsb();
    xip_cache_clean_all();
    d->on = false;
}
