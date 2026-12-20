/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMsx2Disk.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - An MSX2's hard disk: a disk image on the SD card
//
//                  The image is a Sunrise IDE interface's drive in slot 1, its registers at 7C00-7EFF. It is
//                  for SymbOS, which needs MSX-DOS only to be loaded: a cartridge of ours (menu/msx2dos.asm)
//                  starts \SYMBOS\BOOT\SYM.COM, and its file calls come here. SYMBOS.CFG is read as if it were
//                  set to this interface, so that an image made for another can be used as it is.
//
//                  Any other MSX-DOS disk (a floppy's .dsk too) starts the program its AUTOEXEC.BAT runs, else
//                  the first .COM that is not COMMAND.COM, with MSX-DOS 1's FCB calls for its files, in the root.
//                  There is no MSX-DOS of its own: COMMAND.COM and BASIC do not run, unless the card has
//                  nextor.rom, Nextor for the Sunrise IDE (128K, NabuMSX.c pages it): it then starts all but SymbOS,
//                  by IDE alone, with its MSX-DOS 2, Disk BASIC and the folder as the slave.
//
//                  FAT12 and FAT16, with a partition table or without. A file can be written by the DOS calls
//                  only over itself. SymbOS writes sectors by IDE, whatever its file system does.
//
//                  All of its data are in PSRAM. Core 0 reads and writes the card; sectors read are kept, 8K
//                  at a time, those written are written through.
//
//                  The IDE slave is a folder of the card, read-only (NabuMsx2Fold.inl).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "intercore.h"
#include "Z80.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <strings.h>
#include <pico/stdlib.h>
#include "hardware/watchdog.h"
#include "pico/util/queue.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuMsx2Disk.h"
#include "drivers/NABU/NabuMsx2Dos.h"

#define DK_LINES            15
#define DK_LINE             8192
#define DK_SECS             (DK_LINE / 512)
#define DK_NONE             0xFFFFFFFFu
#define DK_PATH             128
#define DK_KERNEL           0xE004          // Where msx2dos.asm has DE, HL, BC.

// What Core 0 is to do.
#define DK_AGAIN_US         5000000

enum { DKJ_NONE = 0, DKJ_READ, DKJ_WRITE, DKJ_DOS };
enum { IDE_IDLE = 0, IDE_IN, IDE_OUT };

typedef struct
{
    uint32_t start, size;                   // First cluster, bytes.
} t_DkFile;

typedef struct
{
    char     path[DK_PATH];
    uint32_t sectors;                       // Of the image.
    // The file system.
    uint32_t part, fat, root, data;         // Sectors.
    uint32_t rootLen, clusters;
    uint32_t dir;                           // The start directory's first cluster, 0 = the root.
    uint8_t  spc, partNo;
    bool     fat16;
    bool     sym;                           // SymbOS, else boot is started with tail at 80h.
    char     boot[11];
    uint8_t  tail[64];
    uint16_t found;                         // Search first / next: the next entry.
    char     look[11];
    uint8_t  cfg[50];
    uint32_t secNo;                         // What is in sec.
    uint8_t  sec[512];
    // Jobs.
    volatile uint8_t job;
    volatile bool    jobOk;
    uint32_t jobId, jobSec, jobTime;
    uint8_t  dosFn, dosResult;
    uint16_t dosDe, dosHl, dosBc, dosDma;
    bool     dosBusy;
    // IDE.
    bool     ideOn;
    bool     fdOn, dev;                     // The folder is the slave; the slave is asked.
    uint32_t fdSectors;
    uint32_t iniLba;                        // SYMBOS.INI's first sector, whose drive iniSlot is made D:.
    int8_t   iniSlot;
    uint8_t  state, err, status, sc, sn, cl, ch, dh;
    uint32_t lba;
    int      left;                          // Sectors.
    uint16_t at;                            // The byte of buf.
    uint8_t  buf[512];
    // The sectors kept.
    uint32_t line[DK_LINES];
    int      next;
    uint32_t busyLine;
    uint64_t epoch, since;
} t_Msx2Disk;

#define DK(cpu)             ((t_Msx2Disk *)&(cpu)->_z80PSRAM->RAM[NABU_MSX2_DISK_BANK * MEMORY_PAGE_SIZE])
#define DK_CACHE(cpu, i)    (&(cpu)->_z80PSRAM->RAM[NABU_MSX2_DISK_BANK * MEMORY_PAGE_SIZE + DK_LINE * (1 + (i))])
_Static_assert(sizeof(t_Msx2Disk) <= DK_LINE, "the disk's data");

static t_Z80CPU *dkCpu;

#include "NabuMsx2Fold.inl"

static inline uint32_t dkSize(const t_Msx2Disk *d)
{
    return d->dev ? d->fdSectors : d->sectors;
}

// ---------------------------------------------------------------------------
// File system (Core 0)
// ---------------------------------------------------------------------------
static const uint8_t *dkSector(t_Msx2Disk *d, uint32_t n)
{
    if (d->secNo != n)
    {
        d->secNo = DK_NONE;
        if (ESP_readFileAt(d->path, n * 512, d->sec, 512) != 512)
            return NULL;
        d->secNo = n;
    }
    return d->sec;
}

static uint32_t dkNext(t_Msx2Disk *d, uint32_t cluster)
{
    uint32_t at = d->fat16 ? cluster * 2 : cluster + cluster / 2;
    uint32_t v  = 0;

    for (uint32_t i = 0; i < 2; i++)
    {
        const uint8_t *s = dkSector(d, d->part + d->fat + (at + i) / 512);
        if (s == NULL)
            return 0xFFFF;
        v |= (uint32_t)s[(at + i) % 512] << (i * 8);
    }
    if (!d->fat16)
        v = (cluster & 1) ? v >> 4 : v & 0xFFF;
    return v < 2 || v >= d->clusters + 2 ? 0xFFFF : v;
}

// An entry of a directory: its name in 11 characters.
static bool dkFind(t_Msx2Disk *d, uint32_t dir, const char *name, t_DkFile *f, bool folder)
{
    uint32_t cluster = dir;

    for (uint32_t left = 4096;;)
    {
        uint32_t first = cluster == 0 ? d->part + d->root : d->part + d->data + (cluster - 2) * d->spc;
        uint32_t n     = cluster == 0 ? d->rootLen : d->spc;
        for (uint32_t i = 0; i < n; i++)
        {
            const uint8_t *s = dkSector(d, first + i);
            if (s == NULL || left-- == 0)
                return false;
            for (int e = 0; e < 512; e += 32)
            {
                if (s[e] == 0)
                    return false;
                if (s[e] == 0xE5 || (s[e + 11] & 0x08) || ((s[e + 11] & 0x10) != 0) != folder || memcmp(&s[e], name, 11) != 0)
                    continue;
                f->start = s[e + 26] | (s[e + 27] << 8);
                f->size  = s[e + 28] | (s[e + 29] << 8) | (s[e + 30] << 16) | ((uint32_t)s[e + 31] << 24);
                return folder || f->size == 0 || (f->start >= 2 && f->start < d->clusters + 2);
            }
        }
        if (cluster == 0)
            return false;
        cluster = dkNext(d, cluster);
        if (cluster == 0xFFFF)
            return false;
    }
}

// The root's entry n. False after the last.
static bool dkEntry(t_Msx2Disk *d, uint32_t n, uint8_t *e)
{
    if (n >= d->rootLen * 16)
        return false;
    const uint8_t *s = dkSector(d, d->part + d->root + n / 16);
    if (s == NULL || s[(n % 16) * 32] == 0)
        return false;
    memcpy(e, &s[(n % 16) * 32], 32);
    return true;
}

// The bytes of a file to or from a place in the Z80's memory, or (len <= 512) the buffer to. Returns how many.
static uint32_t dkFile(t_Msx2Disk *d, const t_DkFile *f, uint32_t pos, uint32_t len, uint8_t *to, uint16_t addr, bool write)
{
    uint32_t cluster = f->start, size = d->spc * 512u, done = 0;

    if (pos >= f->size)
        return 0;
    if (len > f->size - pos)
        len = f->size - pos;
    for (uint32_t i = 0; i < pos / size; i++)
    {
        cluster = dkNext(d, cluster);
        if (cluster == 0xFFFF)
            return 0;
    }
    while (done < len)
    {
        uint32_t sector = d->part + d->data + (cluster - 2) * d->spc + (pos % size) / 512;
        uint32_t off    = pos % 512, n = 512 - off;
        if (n > len - done)
            n = len - done;
        if (dkSector(d, sector) == NULL)
            break;
        for (uint32_t i = 0; i < n; i++)
        {
            uint8_t *p = to != NULL ? to + done + i : NabuMSX_Ram(dkCpu, (uint16_t)(addr + done + i));
            if (write)
                d->sec[off + i] = *p;
            else
                *p = d->sec[off + i];
        }
        if (write && !ESP_writeSector(d->path, (int)(sector * 512), d->sec, 512))
            break;
        done += n;
        pos  += n;
        if (pos % size == 0 && done < len)
        {
            cluster = dkNext(d, cluster);
            if (cluster == 0xFFFF)
                break;
        }
    }
    return done;
}

// The partition that begins at this sector. False: it has no file system of ours.
static bool dkMount(t_Msx2Disk *d, uint32_t part, uint8_t no)
{
    const uint8_t *s = dkSector(d, part);

    if (s == NULL || s[11] != 0 || s[12] != 2 || s[13] == 0 || s[16] == 0 || s[16] > 2)
        return false;
    uint32_t total = s[19] | (s[20] << 8), perFat = s[22] | (s[23] << 8);
    if (total == 0)
        total = s[32] | (s[33] << 8) | (s[34] << 16) | ((uint32_t)s[35] << 24);
    d->part    = part;
    d->partNo  = no;
    d->spc     = s[13];
    d->fat     = s[14] | (s[15] << 8);
    d->root    = d->fat + s[16] * perFat;
    d->rootLen = ((s[17] | (s[18] << 8)) + 15) / 16;
    d->data    = d->root + d->rootLen;
    if (perFat == 0 || d->rootLen == 0 || total <= d->data)
        return false;
    d->clusters = (total - d->data) / d->spc;
    d->fat16    = d->clusters >= 4085;
    return true;
}

// Where SYM.COM is.
static bool dkStart(t_Msx2Disk *d)
{
    t_DkFile f;

    d->dir = 0;
    if (dkFind(d, 0, "SYMBOS     ", &f, true))
    {
        uint32_t dir = f.start;
        if (dkFind(d, dir, "BOOT       ", &f, true))
            dir = f.start;
        if (dkFind(d, dir, "SYM     COM", &f, false))
        {
            d->dir = dir;
            return true;
        }
    }
    return dkFind(d, 0, "SYM     COM", &f, false);
}

// A line of AUTOEXEC.BAT: a program on the disk, and what follows it. MODE and what is in COMMAND.COM are
// not there, so they are passed by.
static bool dkLine(t_Msx2Disk *d, const uint8_t *l, uint32_t len)
{
    char     name[11];
    t_DkFile f;
    uint32_t i = 0, k = 0;

    while (i < len && (l[i] == ' ' || l[i] == '\t'))
        i++;
    if (i + 1 < len && l[i + 1] == ':')
        i += 2;
    memset(name, ' ', sizeof(name));
    while (i < len && l[i] != ' ' && l[i] != '\t' && l[i] != '/' && l[i] != '.')
    {
        if (k < 8)
            name[k++] = (char)toupper(l[i]);
        i++;
    }
    if (i < len && l[i] == '.')
    {
        if (i + 3 >= len || strncasecmp((const char *)&l[i + 1], "COM", 3) != 0)
            return false;
        i += 4;
    }
    if (k == 0 || memcmp(name, "MODE    ", 8) == 0 || memcmp(name, "COMMAND", 7) == 0)
        return false;
    memcpy(&name[8], "COM", 3);
    if (!dkFind(d, 0, name, &f, false))
        return false;
    memcpy(d->boot, name, sizeof(name));
    uint32_t n = len - i < sizeof(d->tail) - 2 ? len - i : sizeof(d->tail) - 2;
    d->tail[0] = (uint8_t)n;
    memcpy(&d->tail[1], &l[i], n);
    d->tail[1 + n] = '\r';
    return true;
}

// What AUTOEXEC.BAT runs, else the first program that is not MSX-DOS's.
static bool dkAuto(t_Msx2Disk *d)
{
    t_DkFile f;
    uint8_t  bat[512];

    d->dir = 0;
    memset(d->tail, 0, sizeof(d->tail));
    d->tail[1] = '\r';
    if (dkFind(d, 0, "AUTOEXECBAT", &f, false))
    {
        uint32_t n = dkFile(d, &f, 0, sizeof(bat), bat, 0, false);
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t e = i;
            while (e < n && bat[e] != '\r' && bat[e] != '\n' && bat[e] != 0x1A)
                e++;
            if (dkLine(d, &bat[i], e - i))
                return true;
            if (e < n && bat[e] == 0x1A)
                break;
            i = e;
        }
    }
    uint8_t e[32];
    for (uint32_t k = 0; dkEntry(d, k, e); k++)
    {
        if (e[0] != 0xE5 && (e[11] & 0x18) == 0 && memcmp(&e[8], "COM", 3) == 0 && memcmp(e, "COMMAND", 7) != 0)
        {
            memcpy(d->boot, e, sizeof(d->boot));
            return true;
        }
    }
    return false;
}

static void dkIniFind(t_Msx2Disk *d);

const char *NabuMsx2Disk_Check(t_Z80CPU *cpu, const char *path, uint8_t *cart, bool *nextor)
{
    t_Msx2Disk *d = DK(cpu);
    t_DkFile    f;
    uint8_t     table[64];
    uint32_t    size = 0;
    bool        isDir = false, found = false, any = false, synced;

    dkCpu = cpu;
    memset(d, 0, sizeof(*d));
    d->secNo = DK_NONE;
    for (int i = 0; i < DK_LINES; i++)
        d->line[i] = DK_NONE;
    d->next = 0;
    if (strlen(path) >= DK_PATH)
        return "Path too long";
    strcpy(d->path, path);
    if (!ESP_fileSize(path, &size, &isDir) || isDir || size < 512)
        return "File not found";
    d->sectors = size / 512;
    const uint8_t *s = dkSector(d, 0);
    if (s == NULL)
        return "Cannot read the disk";
    memcpy(table, &s[0x1BE], 64);
    for (int i = 0; i < 4 && !found && s[510] == 0x55 && s[511] == 0xAA; i++)
    {
        const uint8_t *p     = &table[i * 16];
        uint32_t       begin = p[8] | (p[9] << 8) | (p[10] << 16) | ((uint32_t)p[11] << 24);
        if (p[4] == 0 || begin == 0 || begin >= d->sectors || !dkMount(d, begin, (uint8_t)(i + 1)))
            continue;
        any   = true;
        found = dkStart(d);
    }
    if (!found && !any && dkMount(d, 0, 0))
    {
        any   = true;
        found = dkStart(d);
    }
    d->sym = found;
    *nextor = *nextor && !found;
    if (!*nextor && !found && any)
        found = dkAuto(d);
    if (!found && !*nextor)
        return any ? "No program on it to start" : "No FAT12 or FAT16 disk";
    if (d->sym && !dkFind(d, d->dir, "-IDSUNRIDRV", &f, false))
        return "Its -IDSUNRI.DRV is missing";
    if (!d->sym && !*nextor)
    {
        int len = 8;
        while (len > 1 && d->boot[len - 1] == ' ')
            len--;
        debugf("NabuMsx2Disk: starts %.*s.COM\r\n", len, d->boot);
    }

    // SYMBOS.CFG, for this interface in slot 1.
    memset(d->cfg, 0, sizeof(d->cfg));
    d->cfg[1]    = 2;
    d->cfg[0x2F] = 'C';
    d->cfg[0x31] = d->partNo;
    if (dkFind(d, d->dir, "SYMBOS  CFG", &f, false) && f.size == sizeof(d->cfg))
    {
        (void)dkFile(d, &f, 0, sizeof(d->cfg), table, 0, false);
        memcpy(d->cfg, table, sizeof(d->cfg));
    }
    d->cfg[0] = 1;
    memcpy(&d->cfg[2], "Sunrise IDE  ", 13);
    memcpy(&d->cfg[0x0F], "-IDSUNRI", 8);
    d->cfg[0x17] = 0xFF;                                // No second driver.
    d->cfg[0x31] = d->partNo;

    if (!ESP_getTime(&d->epoch, &synced) || !synced)
        d->epoch = 0;
    d->since = time_us_64();

    fdBuild(cpu, d);
    dkIniFind(d);
    if (!*nextor)
    {
        memset(cart, 0xFF, NMSX2_DISK_CART);
        memcpy(cart, nabuMsx2Dos, sizeof(nabuMsx2Dos));
    }
    d->status = 0x50;
    return NULL;
}

// ---------------------------------------------------------------------------
// Jobs
// ---------------------------------------------------------------------------
// SYMBOS.INI's drives: if none is D: or the slave, the first free one is the folder, D:, as SymbOS reads it, by DOS
// or by IDE. (Saved by its control panel, it is then in the file.)
#define DK_INI_DRIVES       8               // 8 of 16 bytes: letter, driver, slave + partition, 0, name.

static void __func_in_RAM(dkIniEntry)(uint8_t *e)
{
    memset(e, 0, 16);
    e[0] = 'D';
    e[2] = 0x11;                                        // The slave, partition 1.
    memcpy(&e[4], "SD Card", 7);
}

static bool dkFindIni(t_Msx2Disk *d, t_DkFile *f)
{
    t_DkFile up;

    return dkFind(d, d->dir, "SYMBOS  INI", f, false) ||
           (dkFind(d, d->dir, "..         ", &up, true) && dkFind(d, up.start, "SYMBOS  INI", f, false)) ||
           dkFind(d, 0, "SYMBOS  INI", f, false);
}

static void dkIniFind(t_Msx2Disk *d)
{
    uint8_t  ini[DK_INI_DRIVES + 8 * 16];
    t_DkFile f;

    d->iniLba  = DK_NONE;
    d->iniSlot = -1;
    if (!d->fdOn || !dkFindIni(d, &f) || f.start < 2 || dkFile(d, &f, 0, sizeof(ini), ini, 0, false) != sizeof(ini))
        return;
    for (int i = 7; i >= 0; i--)
    {
        const uint8_t *e = &ini[DK_INI_DRIVES + i * 16];
        if (e[0] == 'D' || e[0] == 'd' || (e[0] != 0 && (e[2] & 0x10)))
        {
            d->iniSlot = -1;
            return;
        }
        if (e[0] == 0)
            d->iniSlot = (int8_t)i;
    }
    d->iniLba = d->part + d->data + (f.start - 2) * d->spc;
    if (d->iniSlot >= 0)
        debugf("NabuMsx2Disk: drive D: is the folder\r\n");
}

static void dkIniDrive(t_Msx2Disk *d, uint32_t at, uint32_t n)
{
    uint8_t e[16];
    int     from = DK_INI_DRIVES + d->iniSlot * 16;

    if (d->iniSlot < 0)
        return;
    dkIniEntry(e);
    for (uint32_t i = 0; i < n; i++)
    {
        if ((int)(at + i) >= from && (int)(at + i) < from + 16)
            *NabuMSX_Ram(dkCpu, (uint16_t)(d->dosDma + i)) = e[at + i - (uint32_t)from];
    }
}

static uint8_t dkDos(t_Msx2Disk *d)
{
    t_DkFile f;
    char     name[11];
    uint16_t fcb = d->dosDe;

    switch (d->dosFn)
    {
        case 0xF0:                                      // The program.
            if (!dkFind(d, d->dir, d->sym ? "SYM     COM" : d->boot, &f, false))
                return 1;
            if (!d->sym)
            {
                for (int i = 0; i < 0x80; i++)          // Its FCBs, empty, and what follows it.
                    *NabuMSX_Ram(dkCpu, (uint16_t)(0x5C + i)) = (i % 16 >= 1 && i % 16 <= 11 && i < 0x20) ? ' ' : 0;
                for (int i = 0; i < (int)sizeof(d->tail); i++)
                    *NabuMSX_Ram(dkCpu, (uint16_t)(0x80 + i)) = d->tail[i];
            }
            return dkFile(d, &f, 0, 0xC000, NULL, fcb, false) == f.size ? 0 : 1;

        case 0x0D:                                      // Reset.
        case 0x19:                                      // Drive A:.
            return 0;

        case 0x0E:                                      // Select: one drive.
            return 1;

        case 0x18:                                      // Drives: A:.
            d->dosHl = 1;
            return 0;

        case 0x11:                                      // Search first and next, '?' any.
        case 0x12:
        {
            uint8_t e[32];
            if (d->dosFn == 0x11)
            {
                for (int i = 0; i < 11; i++)
                    d->look[i] = (char)toupper(*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 1 + i)));
                d->found = 0;
            }
            while (dkEntry(d, d->found++, e))
            {
                int i = 0;
                while (i < 11 && (d->look[i] == '?' || d->look[i] == (char)e[i]))
                    i++;
                if (e[0] == 0xE5 || (e[11] & 0x18) || i < 11)
                    continue;
                *NabuMSX_Ram(dkCpu, d->dosDma) = 0;
                for (i = 0; i < 32; i++)
                    *NabuMSX_Ram(dkCpu, (uint16_t)(d->dosDma + 1 + i)) = e[i];
                return 0;
            }
            d->found--;
            return 0xFF;
        }
    }
    for (int i = 0; i < 11; i++)
        name[i] = (char)*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 1 + i));
    bool cfg = d->sym && memcmp(name, "SYMBOS  CFG", 11) == 0;
    if (!dkFind(d, d->dir, name, &f, false) && !cfg)
    {
        // What is not in the start directory may be a level up, as SYMBOS.INI.
        t_DkFile up;
        if (!dkFind(d, d->dir, "..         ", &up, true) || !dkFind(d, up.start, name, &f, false))
        {
            if (!dkFind(d, 0, name, &f, false))
            {
                debugf("NabuMsx2Disk: no file '%.11s'\r\n", name);
                return 0xFF;
            }
        }
    }
    if (cfg)
        f.size = sizeof(d->cfg);

    switch (d->dosFn)
    {
        case 0x0F:                                      // Open.
        case 0x16:                                      // Create: it must be there.
            for (int i = 12; i < 36; i++)
            {
                if (i != 14 && i != 15)
                    *NabuMSX_Ram(dkCpu, (uint16_t)(fcb + i)) = i >= 16 && i < 20 ? (uint8_t)(f.size >> ((i - 16) * 8)) : 0;
            }
            return 0;

        case 0x10:                                      // Close.
            return 0;

        case 0x14:                                      // Read: the next record, or the random one.
        case 0x21:
        {
            uint8_t *b  = NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 12));
            uint32_t at = d->dosFn == 0x14 ? (uint32_t)b[0] * 128 + *NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 32))
                                           : (uint32_t)*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 33)) | (*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 34)) << 8) |
                                             ((uint32_t)*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 35)) << 16);
            uint32_t n  = cfg ? 0 : dkFile(d, &f, at * 128, 128, NULL, d->dosDma, false);
            for (uint32_t i = n; i < 128; i++)
                *NabuMSX_Ram(dkCpu, (uint16_t)(d->dosDma + i)) = 0;
            if (n == 0)
                return 1;
            if (d->dosFn == 0x14)
                at++;
            b[0] = (uint8_t)(at / 128);
            *NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 32)) = (uint8_t)(at % 128);
            return 0;
        }

        case 0x23:                                      // Size, in records, as the random record.
        case 0x24:                                      // The random record where reading is.
        {
            uint32_t at = d->dosFn == 0x23 ? (f.size + 127) / 128
                                           : (uint32_t)*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 12)) * 128 + *NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 32));
            for (int i = 0; i < 3; i++)
                *NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 33 + i)) = (uint8_t)(at >> (i * 8));
            return 0;
        }

        case 0x26:                                      // Write and read, HL records.
        case 0x27:
        {
            uint32_t rec = *NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 14)) | (*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 15)) << 8), at = 0, n;
            for (int i = 0; i < 4; i++)
                at |= (uint32_t)*NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 33 + i)) << (i * 8);
            if (rec == 0)
                rec = 128;
            at *= rec;
            uint32_t len = rec * d->dosHl;
            if (cfg)
            {
                for (n = 0; d->dosFn == 0x27 && n < len && at + n < sizeof(d->cfg); n++)
                    *NabuMSX_Ram(dkCpu, (uint16_t)(d->dosDma + n)) = d->cfg[at + n];
            }
            else
            {
                n = dkFile(d, &f, at, len, NULL, d->dosDma, d->dosFn == 0x26);
                if (d->dosFn == 0x27 && d->fdOn && memcmp(name, "SYMBOS  INI", 11) == 0 && at < DK_INI_DRIVES + 8 * 16)
                    dkIniDrive(d, at, n);
            }
            d->dosHl = (uint16_t)(n / rec);
            at = at / rec + n / rec;
            for (int i = 0; i < 4; i++)
                *NabuMSX_Ram(dkCpu, (uint16_t)(fcb + 33 + i)) = (uint8_t)(at >> (i * 8));
            return n == len ? 0 : 1;
        }
    }
    debugf("NabuMsx2Disk: DOS function %02X is not there\r\n", d->dosFn);
    return 0xFF;
}

static void dkJob(void *ctx)
{
    t_Msx2Disk *d = ctx;

    switch (d->job)
    {
        case DKJ_READ:
        {
            uint8_t *to = DK_CACHE(dkCpu, d->busyLine);
            if (d->jobSec & FD_TAG)
            {
                d->jobOk = fdLine(dkCpu, d->jobSec & ~FD_TAG, to);
                break;
            }
            int      n  = ESP_readFileAt(d->path, d->jobSec * 512, to, DK_LINE);
            if (n > 0 && n < DK_LINE)
                memset(to + n, 0, (size_t)(DK_LINE - n));
            d->jobOk = n > 0;
            break;
        }
        case DKJ_WRITE:
            d->jobOk = ESP_writeSector(d->path, (int)(d->jobSec * 512), d->buf, 512);
            break;

        case DKJ_DOS:
            d->dosResult = dkDos(d);
            d->jobOk     = true;
            break;
    }
    __dmb();
}

static bool dkQueue(t_Z80CPU *cpu, t_Msx2Disk *d, uint8_t job)
{
    t_CoreMsg msg;

    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = d;
    msg.requestId = ++d->jobId;
    msg.jobOp.fn  = dkJob;
    msg.jobOp.ctx = d;
    d->job     = job;
    d->jobTime = (uint32_t)time_us_64();
    d->jobOk   = false;
    __dmb();
    if (!queue_try_add(&cpu->requestQueue, &msg))
    {
        d->job = DKJ_NONE;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// IDE (Core 1)
// ---------------------------------------------------------------------------
static void dkFail(t_Msx2Disk *d, uint8_t err)
{
    d->state  = IDE_IDLE;
    d->err    = err;
    d->status = 0x51;
}

// The next sector to read: from what is kept, or the card.
static void __func_in_RAM(dkFetch)(t_Z80CPU *cpu, t_Msx2Disk *d)
{
    if (d->lba >= dkSize(d))
    {
        dkFail(d, 0x10);
        return;
    }
    uint32_t first = (d->lba & ~(uint32_t)(DK_SECS - 1)) | (d->dev ? FD_TAG : 0);
    for (int i = 0; i < DK_LINES; i++)
    {
        if (d->line[i] == first)
        {
            memcpy(d->buf, DK_CACHE(cpu, i) + (d->lba & (DK_SECS - 1)) * 512, 512);
            if (d->lba == d->iniLba && !d->dev && d->iniSlot >= 0)
                dkIniEntry(&d->buf[DK_INI_DRIVES + d->iniSlot * 16]);
            d->at     = 0;
            d->state  = IDE_IN;
            d->status = 0x58;
            return;
        }
    }
    d->status   = 0x80;
    d->busyLine = (uint32_t)d->next;
    d->next     = (d->next + 1) % DK_LINES;
    d->line[d->busyLine] = DK_NONE;
    d->jobSec   = first;
    if (!dkQueue(cpu, d, DKJ_READ))
        dkFail(d, 0x40);
}

// Has Core 0 done it?
static void __func_in_RAM(dkPoll)(t_Z80CPU *cpu, t_Msx2Disk *d)
{
    t_CoreMsg msg;

    if (d->job == DKJ_NONE)
        return;
    if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE || msg.context != d)
    {
        // No answer, as after a loaded state: it can be done again.
        if ((uint32_t)time_us_64() - d->jobTime > DK_AGAIN_US)
        {
            uint8_t again = d->job;
            if (!dkQueue(cpu, d, again))
            {
                d->job     = again;
                d->jobTime = (uint32_t)time_us_64();
            }
        }
        return;
    }
    queue_try_remove(&cpu->responseQueue, &msg);
    if (msg.requestId != d->jobId)
        return;
    __dmb();
    uint8_t job = d->job;
    d->job = DKJ_NONE;
    if (job == DKJ_DOS)
    {
        uint8_t *hl = NabuMSX_Ram(cpu, DK_KERNEL + 2);
        hl[0] = (uint8_t)d->dosHl;
        hl[1] = (uint8_t)(d->dosHl >> 8);
        d->dosBusy = false;
        return;
    }
    if (!d->jobOk)
    {
        debugf("NabuMsx2Disk: sector %lu cannot be %s\r\n", (unsigned long)d->jobSec, job == DKJ_READ ? "read" : "written");
        dkFail(d, 0x40);
        return;
    }
    if (job == DKJ_READ)
    {
        d->line[d->busyLine] = d->jobSec;
        dkFetch(cpu, d);
        return;
    }
    // Written.
    d->lba++;
    if (--d->left > 0)
    {
        d->at     = 0;
        d->status = 0x58;
    }
    else
    {
        d->state  = IDE_IDLE;
        d->status = 0x50;
    }
}

static void dkAddr(t_Msx2Disk *d)
{
    if (d->dh & 0x40)
        d->lba = d->sn | (d->cl << 8) | (d->ch << 16) | ((uint32_t)(d->dh & 15) << 24);
    else
        d->lba = ((uint32_t)(d->cl | (d->ch << 8)) * 16 + (d->dh & 15)) * 63 + d->sn - 1;
}

static void dkIdentify(t_Msx2Disk *d)
{
    uint8_t *b   = d->buf;
    uint32_t cyl = dkSize(d) / (16 * 63);
    const char *model = d->dev ? "NABU SD CARD FOLDER" : "NABU SD CARD IMAGE";

    memset(b, 0, 512);
    b[0]  = 0x40;
    b[2]  = (uint8_t)cyl;
    b[3]  = (uint8_t)(cyl >> 8);
    b[6]  = 16;
    b[12] = 63;
    memset(&b[20], ' ', 20);
    memset(&b[46], ' ', 8);
    memset(&b[54], ' ', 40);
    for (int i = 0; model[i] != 0; i++)
        b[54 + (i ^ 1)] = (uint8_t)model[i];
    b[99] = 2;                                          // LBA.
    for (int i = 0; i < 4; i++)
        b[120 + i] = (uint8_t)(dkSize(d) >> (i * 8));
    d->at     = 0;
    d->left   = 1;
    d->lba    = DK_NONE;                                // No sector.
    d->state  = IDE_IN;
    d->status = 0x58;
}

static void dkCommand(t_Z80CPU *cpu, t_Msx2Disk *d, uint8_t cmd)
{
    d->err    = 0;
    d->state  = IDE_IDLE;
    d->status = 0x50;
    d->left   = d->sc == 0 ? 256 : d->sc;
    d->dev    = (d->dh & 0x10) != 0;
    if (d->dev && (!d->fdOn || cmd == 0x30 || cmd == 0x31))     // No slave; it is not written.
    {
        dkFail(d, d->fdOn ? 0x40 : 0x04);
        return;
    }
    switch (cmd)
    {
        case 0x20:
        case 0x21:
            dkAddr(d);
            dkFetch(cpu, d);
            break;

        case 0x30:
        case 0x31:
            dkAddr(d);
            d->at     = 0;
            d->state  = IDE_OUT;
            d->status = 0x58;
            break;

        case 0xEC:
            dkIdentify(d);
            break;

        case 0xF8:                                      // The last sector.
        {
            uint32_t last = dkSize(d) - 1;
            d->sn = (uint8_t)last;
            d->cl = (uint8_t)(last >> 8);
            d->ch = (uint8_t)(last >> 16);
            d->dh = (uint8_t)((d->dh & 0xF0) | ((last >> 24) & 15));
            break;
        }

        case 0x90:                                      // Diagnostics: passed, and the signature of a disk.
            d->err = 0x01;
            d->sc  = d->sn = 1;
            d->cl  = d->ch = 0;
            d->dh  = 0;
            break;

        case 0x40:
        case 0x41:
        case 0x70:
        case 0x91:
        case 0xE0:
        case 0xE1:
        case 0xE2:
        case 0xE3:
        case 0xE7:
        case 0xEF:
            break;

        default:
            if ((cmd & 0xF0) != 0x10)
                dkFail(d, 0x04);
            break;
    }
}

uint8_t __func_in_RAM(NabuMsx2Disk_Read)(t_Z80CPU *cpu, uint16_t addr)
{
    t_Msx2Disk *d = DK(cpu);

    if (addr < 0x7E00)
    {
        if (d->state != IDE_IN || !(d->status & 0x08))
            return 0xFF;
        uint8_t v = d->buf[d->at++];
        if (d->at == 512)
        {
            d->state  = IDE_IDLE;
            d->status = 0x50;
            d->lba++;
            if (--d->left > 0)
                dkFetch(cpu, d);
        }
        return v;
    }
    switch (addr & 15)
    {
        case 1:
            return d->err;
        case 2:
            return d->sc;
        case 3:
            return d->sn;
        case 4:
            return d->cl;
        case 5:
            return d->ch;
        case 6:
            return d->dh;
        case 7:
        case 14:
            dkPoll(cpu, d);
            return (d->dh & 0x10) && !d->fdOn && !(d->status & 0x01) ? 0x00 : d->status;
    }
    return 0xFF;
}

void __func_in_RAM(NabuMsx2Disk_Write)(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    t_Msx2Disk *d = DK(cpu);

    if (addr < 0x7E00)
    {
        if (d->state != IDE_OUT || !(d->status & 0x08))
            return;
        d->buf[d->at++] = data;
        if (d->at < 512)
            return;
        if (d->lba >= d->sectors)
        {
            dkFail(d, 0x10);
            return;
        }
        for (int i = 0; i < DK_LINES; i++)
        {
            if (d->line[i] == (d->lba & ~(uint32_t)(DK_SECS - 1)))
                memcpy(DK_CACHE(cpu, i) + (d->lba & (DK_SECS - 1)) * 512, d->buf, 512);
        }
        d->status = 0x80;
        d->jobSec = d->lba;
        if (!dkQueue(cpu, d, DKJ_WRITE))
            dkFail(d, 0x40);
        return;
    }
    if ((addr & 15) == 14)
    {
        if (data & 0x04)                                // Reset.
        {
            d->state  = IDE_IDLE;
            d->status = 0x50;
            d->err    = 1;
            d->sc     = d->sn = 1;
            d->cl     = d->ch = d->dh = 0;
        }
        return;
    }
    if (d->status & 0x80)
        return;
    switch (addr & 15)
    {
        case 2:
            d->sc = data;
            break;
        case 3:
            d->sn = data;
            break;
        case 4:
            d->cl = data;
            break;
        case 5:
            d->ch = data;
            break;
        case 6:
            d->dh = data;
            break;
        case 7:
            dkCommand(cpu, d, data);
            break;
    }
}

// ---------------------------------------------------------------------------
// The rest
// ---------------------------------------------------------------------------
uint8_t NabuMsx2Disk_Dos(t_Z80CPU *cpu, bool read, uint8_t data)
{
    t_Msx2Disk *d = DK(cpu);

    if (read)
    {
        dkPoll(cpu, d);
        return d->dosBusy ? 0xFF : d->dosResult == 0xFF ? 0xFE : d->dosResult;
    }
    if (d->dosBusy || d->job != DKJ_NONE)
        return 0xFF;
    const uint8_t *p = NabuMSX_Ram(cpu, DK_KERNEL);
    d->dosFn     = data;
    d->dosDe     = (uint16_t)(p[0] | (p[1] << 8));
    d->dosHl     = (uint16_t)(p[2] | (p[3] << 8));
    d->dosBc     = (uint16_t)(p[4] | (p[5] << 8));
    d->dosResult = 0;
    if (data == 0x1A)
    {
        d->dosDma = d->dosDe;
        return 0xFF;
    }
    d->dosBusy = true;
    if (!dkQueue(cpu, d, DKJ_DOS))
    {
        d->dosBusy   = false;
        d->dosResult = 1;
    }
    return 0xFF;
}

void NabuMsx2Disk_Drop(t_Z80CPU *cpu)
{
    t_CoreMsg msg;

    if (queue_try_peek(&cpu->responseQueue, &msg) && msg.type == MSG_JOB_COMPLETE && msg.context == DK(cpu))
        queue_try_remove(&cpu->responseQueue, &msg);
}

uint64_t NabuMsx2Disk_Time(t_Z80CPU *cpu)
{
    t_Msx2Disk *d = DK(cpu);

    return d->epoch + (time_us_64() - d->since) / 1000000;
}

bool NabuMsx2Disk_SymbOS(t_Z80CPU *cpu)
{
    return DK(cpu)->sym;
}

void NabuMsx2Disk_Log(t_Z80CPU *cpu)
{
    const t_Msx2Disk *d = DK(cpu);
    debugf("NabuMsx2Disk: job %u, %lu done, drive %u, sector %lu, %d left, state %u, status %02X, error %02X\r\n", d->job, (unsigned long)d->jobId,
           d->dev, (unsigned long)d->lba, d->left, d->state, d->status, d->err);
}
