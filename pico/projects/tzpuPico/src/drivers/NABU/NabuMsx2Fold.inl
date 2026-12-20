/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMsx2Fold.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - An MSX2's second hard disk: a folder of the SD card
//
//                  The IDE slave of NabuMsx2Disk.c. When the disk is chosen, the folder beside its image that
//                  has the image's name (without its extension), or else the one named SymbOS, is made into
//                  a FAT16 disk: its folders, its files, and its .zip files as folders of what is in them.
//                  Only the directories and the FAT are kept (in PSRAM); a file's sectors are read from the
//                  card as they are asked for, a file in a .zip is unpacked when it is first read. Nothing
//                  can be written: its files are read-only.
//
//                  The disk has a FAT16 boot sector at sector 0, and in it a partition table whose four
//                  entries are that same sector: SymbOS can have it as partition 0 to 4.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "NabuZip.inl"

#define FD_TAG              0x80000000u     // A cache line of the folder's.
#define FD_SPC              2               // Sectors in a cluster.
#define FD_CLUSTER          (FD_SPC * 512)
#define FD_ROOT_ENTS        512
#define FD_ROOT_SECS        (FD_ROOT_ENTS * 32 / 512)
#define FD_MIN_CLUSTERS     4100            // FAT16 has 4085 or more.
#define FD_MAX_CLUSTERS     65000
#define FD_FILES_MAX        3000
#define FD_QUEUE_MAX        250
#define FD_DEPTH            8
#define FD_NAME_MAX         200
#define FD_ZIP_MAX          0x40000         // The biggest file in a .zip, and the .zip's packed one.
#define FD_DATE             (((2026 - 1980) << 9) | (1 << 5) | 1)

// Where things are, in NABU_MSX2_FOLDER_BANK's 1M.
#define FD_VOL              0x00000
#define FD_QUEUE            0x00400
#define FD_FILE             0x02000
#define FD_POOL             0x1A000
#define FD_POOL_SIZE        (FD_FAT - FD_POOL)
#define FD_FAT              0x30000
#define FD_DIRS             0x50000         // The root's 16K, then the other folders' clusters.
#define FD_DIRS_SIZE        (FD_SCR - FD_DIRS)
#define FD_SCR              0x70000         // A folder as it is made.
#define FD_SCR_ENTS         ((FD_LIST - FD_SCR) / 32)
#define FD_LIST             0x78000
#define FD_LIST_SIZE        0x2000
#define FD_ZDIR             0x7A000
#define FD_ZDIR_SIZE        0x6000
#define FD_ZIN              0x80000
#define FD_ZOUT             0xC0000
#define FD_AT(cpu, off)     (&(cpu)->_z80PSRAM->RAM[NABU_MSX2_FOLDER_BANK * MEMORY_PAGE_SIZE + (off)])

typedef struct
{
    uint32_t start, size;                   // First cluster (0: none), bytes.
    uint32_t dir, name;                     // In the pool: the folder (or .zip) on the card, its name there.
    uint32_t zipAt, packed;                 // In a .zip: its local header, its packed size.
    uint32_t ent;                           // Its entry, in FD_DIRS.
    uint8_t  method;                        // 0xFF: not in a .zip.
    uint8_t  pad[3];
} t_FdFile;

typedef struct
{
    uint32_t path;                          // In the pool.
    uint32_t patch;                         // Where its cluster goes in its parent's entry (FD_DIRS), or 0: the root.
    uint16_t parent;                        // Its parent's first cluster, 0 = the root.
    uint8_t  zip, depth;
    uint32_t size;                          // Of the .zip.
} t_FdQueued;

typedef struct
{
    uint32_t files, pool, queued;
    uint32_t dirNext;                       // The next folder's cluster.
    uint32_t clusters, fatSecs, sectors, rootLba, dataLba, fileFirst, fileEnd;
    int32_t  unpacked;                      // The file at FD_ZOUT, -1: none.
    bool     full;
} t_FdVol;

static t_FdVol *fdVol(t_Z80CPU *cpu)
{
    return (t_FdVol *)FD_AT(cpu, FD_VOL);
}

static t_FdFile *fdFiles(t_Z80CPU *cpu)
{
    return (t_FdFile *)FD_AT(cpu, FD_FILE);
}

static uint32_t fdPool(t_Z80CPU *cpu, const char *s)
{
    t_FdVol *v = fdVol(cpu);
    size_t   n = strlen(s) + 1;

    if (v->pool + n > FD_POOL_SIZE)
    {
        v->full = true;
        return 0;
    }
    uint32_t at = v->pool;
    memcpy(FD_AT(cpu, FD_POOL + at), s, n);
    v->pool += (uint32_t)n;
    return at;
}

static const char *fdStr(t_Z80CPU *cpu, uint32_t at)
{
    return (const char *)FD_AT(cpu, FD_POOL + at);
}

// A name of 8 and 3 that is not in the folder yet (its n entries at e).
static void fdShort(const char *name, uint8_t *out, const uint8_t *e, int n)
{
    static const char ok[] = "$%'-_@~`!(){}^#&";
    char        base[9], ext[4];
    int         nb = 0, ne = 0;
    const char *dot = strrchr(name, '.');

    while (*name == '.')
        name++;
    if (dot != NULL && dot <= name)
        dot = NULL;
    for (const char *p = name; *p != 0 && (dot == NULL || p < dot) && nb < 8; p++)
    {
        char c = (char)toupper((unsigned char)*p);
        if (c == ' ' || c == '.')
            continue;
        base[nb++] = (isalnum((unsigned char)c) && (unsigned char)c < 0x80) || strchr(ok, c) != NULL ? c : '_';
    }
    for (const char *p = dot != NULL ? dot + 1 : ""; *p != 0 && ne < 3; p++)
    {
        char c = (char)toupper((unsigned char)*p);
        if (c == ' ')
            continue;
        ext[ne++] = (isalnum((unsigned char)c) && (unsigned char)c < 0x80) || strchr(ok, c) != NULL ? c : '_';
    }
    if (nb == 0)
        base[nb++] = '_';
    for (int tries = 0; tries < 100; tries++)
    {
        memset(out, ' ', 11);
        if (tries == 0)
        {
            memcpy(out, base, (size_t)nb);
        }
        else
        {
            char tail[4];
            int  nt = snprintf(tail, sizeof(tail), "~%d", tries);
            int  keep = nb < 8 - nt ? nb : 8 - nt;
            memcpy(out, base, (size_t)keep);
            memcpy(out + keep, tail, (size_t)nt);
        }
        memcpy(out + 8, ext, (size_t)ne);
        bool taken = false;
        for (int i = 0; i < n && !taken; i++)
            taken = memcmp(e + i * 32, out, 11) == 0;
        if (!taken)
            return;
    }
}

static uint8_t *fdEntry(uint8_t *scr, int *n, const char *name, uint8_t attr)
{
    uint8_t *e = scr + *n * 32;

    memset(e, 0, 32);
    if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))
    {
        memset(e, ' ', 11);
        memcpy(e, name, strlen(name));
    }
    else
    {
        fdShort(name, e, scr, *n);
    }
    e[11] = attr;
    e[24] = (uint8_t)FD_DATE;
    e[25] = (uint8_t)(FD_DATE >> 8);
    (*n)++;
    return e;
}

static bool fdQueue(t_Z80CPU *cpu, const char *path, uint32_t patch, uint16_t parent, bool zip, uint8_t depth, uint32_t size)
{
    t_FdVol *v = fdVol(cpu);

    if (v->queued >= FD_QUEUE_MAX)
        return false;
    uint32_t at = fdPool(cpu, path);
    if (v->full)
        return false;
    t_FdQueued *q = (t_FdQueued *)FD_AT(cpu, FD_QUEUE) + v->queued++;
    q->path   = at;
    q->patch  = patch;
    q->parent = parent;
    q->zip    = zip;
    q->depth  = depth;
    q->size   = size;
    return true;
}

static t_FdFile *fdAddFile(t_Z80CPU *cpu, uint32_t dir, uint32_t size)
{
    t_FdVol *v = fdVol(cpu);

    if (v->files >= FD_FILES_MAX)
    {
        v->full = true;
        return NULL;
    }
    t_FdFile *f = &fdFiles(cpu)[v->files++];
    memset(f, 0, sizeof(*f));
    f->dir    = dir;
    f->size   = size;
    f->method = 0xFF;
    return f;
}

static bool fdIsZip(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && strcasecmp(name + n - 4, ".zip") == 0;
}

// A folder on the card: its entries at scr (where they are in it is kept). Files are listed, folders queued.
static int fdListDir(t_Z80CPU *cpu, const t_FdQueued *q, uint8_t *scr, int n)
{
    char    *buf = (char *)FD_AT(cpu, FD_LIST), first[48] = "";
    char     path[DK_PATH + FD_NAME_MAX + 2];
    uint32_t start = 0;
    const char *dir = fdStr(cpu, q->path);

    for (;;)
    {
        watchdog_update();
        int got = ESP_readDirAt(dir, start, buf, FD_LIST_SIZE);
        if (got <= 0)
            break;
        if (start != 0 && strncmp(first, buf, sizeof(first) - 1) == 0)
            break;                                  // An ESP32 without paging sends the first page again.
        snprintf(first, sizeof(first), "%s", buf);
        uint32_t lines = 0;
        for (char *p = buf; *p != 0;)
        {
            char *nl = strchr(p, '\n');
            if (nl == NULL)
                break;
            *nl = 0;
            lines++;
            char *line = p;
            p = nl + 1;
            char *cr = strchr(line, '\r');
            if (cr != NULL)
                *cr = 0;
            while (*line == ' ')
                line++;
            bool     isDir = strncmp(line, "<DIR>  ", 7) == 0;
            uint32_t size  = 0;
            char    *name  = line + 7;
            if (!isDir)
            {
                size = (uint32_t)strtoul(line, &name, 10);
                if (name == line || *name != ' ')
                    continue;
                name++;
            }
            if (name[0] == '.' || name[0] == 0 || strlen(name) > FD_NAME_MAX || strcasecmp(name, "System Volume Information") == 0)
                continue;
            if (n >= FD_SCR_ENTS || (q->patch == 0 && n >= FD_ROOT_ENTS))
                return n;
            snprintf(path, sizeof(path), "%s/%s", dir, name);
            if (strlen(path) >= DK_PATH)
                continue;
            bool zip = !isDir && fdIsZip(name);
            if (isDir || zip)
            {
                if (q->depth >= FD_DEPTH)
                    continue;
                char shown[FD_NAME_MAX + 1];
                snprintf(shown, sizeof(shown), "%.*s", zip ? (int)strlen(name) - 4 : (int)strlen(name), name);
                uint8_t *e = fdEntry(scr, &n, shown, 0x10);
                if (!fdQueue(cpu, path, (uint32_t)(e - scr) + 26, 0, zip, (uint8_t)(q->depth + 1), size))
                    n--;
                continue;
            }
            t_FdFile *f = fdAddFile(cpu, q->path, size);
            if (f == NULL)
                return n;
            f->name = fdPool(cpu, name);
            uint8_t *e = fdEntry(scr, &n, name, 0x01);
            f->ent  = (uint32_t)(e - scr);
            e[28]   = (uint8_t)size;
            e[29]   = (uint8_t)(size >> 8);
            e[30]   = (uint8_t)(size >> 16);
            e[31]   = (uint8_t)(size >> 24);
        }
        if (lines == 0)
            break;
        start += lines;
    }
    return n;
}


// What is in a .zip, its folders flattened.
static int fdListZip(t_Z80CPU *cpu, const t_FdQueued *q, uint8_t *scr, int n)
{
    uint8_t    *z    = FD_AT(cpu, FD_ZDIR);
    const char *path = fdStr(cpu, q->path);
    uint32_t    tail = q->size < 4096 ? q->size : 4096, cdAt = 0, cdLen = 0, files = 0;

    if (q->size < 22 || ESP_readFileAt(path, q->size - tail, z, tail) != (int)tail)
        return n;
    for (uint32_t i = tail - 22;; i--)
    {
        if (zip32(z + i) == 0x06054B50)
        {
            files = z[i + 10] | (z[i + 11] << 8);
            cdLen = zip32(z + i + 12);
            cdAt  = zip32(z + i + 16);
            break;
        }
        if (i == 0)
            return n;
    }
    if (cdLen == 0 || cdLen > FD_ZDIR_SIZE || cdAt + cdLen > q->size || ESP_readFileAt(path, cdAt, z, cdLen) != (int)cdLen)
        return n;
    for (uint32_t i = 0, at = 0; i < files && at + 46 <= cdLen && zip32(z + at) == 0x02014B50; i++)
    {
        int         len    = z[at + 28] | (z[at + 29] << 8);
        uint32_t    next   = at + 46 + (uint32_t)len + (z[at + 30] | (z[at + 31] << 8)) + (z[at + 32] | (z[at + 33] << 8));
        uint8_t     method = z[at + 10];
        uint32_t    packed = zip32(z + at + 20), size = zip32(z + at + 24), local = zip32(z + at + 42);
        bool        crypt  = (z[at + 8] & 1) != 0;
        const char *nm     = (const char *)z + at + 46;
        int         from   = 0;
        for (int k = 0; k < len; k++)
        {
            if (nm[k] == '/')
                from = k + 1;
        }
        int  nl = len - from;
        char name[FD_NAME_MAX + 1];
        at = next;
        if (next > cdLen || nl <= 0 || nl > FD_NAME_MAX || crypt || (method != 0 && method != 8) || size > FD_ZIP_MAX || packed > FD_ZIP_MAX)
            continue;
        if (n >= FD_SCR_ENTS)
            break;
        memcpy(name, nm + from, (size_t)nl);
        name[nl] = 0;
        t_FdFile *f = fdAddFile(cpu, q->path, size);
        if (f == NULL)
            break;
        f->zipAt  = local;
        f->packed = packed;
        f->method = method;
        uint8_t *e = fdEntry(scr, &n, name, 0x01);
        f->ent = (uint32_t)(e - scr);
        e[28]  = (uint8_t)size;
        e[29]  = (uint8_t)(size >> 8);
        e[30]  = (uint8_t)(size >> 16);
        e[31]  = (uint8_t)(size >> 24);
    }
    return n;
}

static void fdSet16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void fdChain(t_Z80CPU *cpu, uint32_t first, uint32_t count)
{
    uint8_t *fat = FD_AT(cpu, FD_FAT);

    for (uint32_t c = first; c < first + count; c++)
        fdSet16(fat + c * 2, c + 1 == first + count ? 0xFFFF : c + 1);
}

// The folder for the image at path: the one of its name, or SymbOS, beside it.
static bool fdFolder(const char *image, char *out, size_t len)
{
    const char *slash = strrchr(image, '/'), *dot = strrchr(image, '.');
    int         dir   = slash != NULL ? (int)(slash - image) : 0;
    uint32_t    size;
    bool        isDir = false;

    if (dot != NULL && (slash == NULL || dot > slash))
    {
        snprintf(out, len, "%.*s", (int)(dot - image), image);
        if (ESP_fileSize(out, &size, &isDir) && isDir)
            return true;
    }
    snprintf(out, len, "%.*s%sSymbOS", dir, image, dir > 0 ? "/" : "");
    isDir = false;
    return ESP_fileSize(out, &size, &isDir) && isDir;
}

// Core 0: the disk made of the folder, if there is one.
static void fdBuild(t_Z80CPU *cpu, t_Msx2Disk *d)
{
    t_FdVol *v   = fdVol(cpu);
    uint8_t *scr = FD_AT(cpu, FD_SCR), *dirs = FD_AT(cpu, FD_DIRS);
    char     folder[DK_PATH];

    d->fdOn = false;
    if (!fdFolder(d->path, folder, sizeof(folder)))
        return;
    memset(v, 0, sizeof(*v));
    v->unpacked = -1;
    v->dirNext  = 2;
    memset(dirs, 0, FD_DIRS_SIZE);
    memset(FD_AT(cpu, FD_FAT), 0, FD_DIRS - FD_FAT);
    (void)fdQueue(cpu, folder, 0, 0, false, 0, 0);

    for (uint32_t qi = 0; qi < v->queued; qi++)
    {
        t_FdQueued q  = ((t_FdQueued *)FD_AT(cpu, FD_QUEUE))[qi];
        uint32_t   f0 = v->files, q0 = v->queued, base = 0, first = 0;
        int        n  = 0;

        if (qi == 0)
        {
            memset(scr, 0, 32);
            memcpy(scr, "SD CARD    ", 11);
            scr[11] = 0x08;
            n = 1;
        }
        else
        {
            (void)fdEntry(scr, &n, ".", 0x10);
            (void)fdEntry(scr, &n, "..", 0x10);
        }
        n = q.zip ? fdListZip(cpu, &q, scr, n) : fdListDir(cpu, &q, scr, n);
        if (qi != 0)
        {
            uint32_t need = ((uint32_t)n * 32 + FD_CLUSTER - 1) / FD_CLUSTER;
            if (FD_ROOT_ENTS * 32 + (v->dirNext - 2 + need) * FD_CLUSTER > FD_DIRS_SIZE)
            {
                dirs[q.patch - 26] = 0xE5;          // No room: it is not there.
                v->files  = f0;
                v->queued = q0;
                v->full   = true;
                continue;
            }
            first = v->dirNext;
            base  = FD_ROOT_ENTS * 32 + (first - 2) * FD_CLUSTER;
            v->dirNext += need;
            fdChain(cpu, first, need);
            fdSet16(scr + 26, first);               // .
            fdSet16(scr + 32 + 26, q.parent);       // ..
            fdSet16(dirs + q.patch, first);
        }
        memcpy(dirs + base, scr, (size_t)n * 32);
        for (uint32_t i = f0; i < v->files; i++)
            fdFiles(cpu)[i].ent += base;
        for (uint32_t i = q0; i < v->queued; i++)
        {
            t_FdQueued *c = (t_FdQueued *)FD_AT(cpu, FD_QUEUE) + i;
            c->patch += base;
            c->parent = (uint16_t)first;
        }
    }

    // The files' clusters, one after the other.
    uint32_t next = v->fileFirst = v->dirNext;
    for (uint32_t i = 0; i < v->files; i++)
    {
        t_FdFile *f    = &fdFiles(cpu)[i];
        uint32_t  need = (f->size + FD_CLUSTER - 1) / FD_CLUSTER;
        f->start = next;
        if (need == 0)
            continue;
        if (next + need > FD_MAX_CLUSTERS + 2)
        {
            dirs[f->ent] = 0xE5;
            f->size = 0;
            v->full = true;
            continue;
        }
        fdChain(cpu, next, need);
        fdSet16(dirs + f->ent + 26, next);
        next += need;
    }
    v->fileEnd  = next;
    v->clusters = next - 2 + 64 > FD_MIN_CLUSTERS ? next - 2 + 64 : FD_MIN_CLUSTERS;
    if (v->clusters > FD_MAX_CLUSTERS)
        v->clusters = FD_MAX_CLUSTERS;
    fdSet16(FD_AT(cpu, FD_FAT), 0xFFF8);
    fdSet16(FD_AT(cpu, FD_FAT + 2), 0xFFFF);
    v->fatSecs   = ((v->clusters + 2) * 2 + 511) / 512;
    v->rootLba   = 1 + 2 * v->fatSecs;
    v->dataLba   = v->rootLba + FD_ROOT_SECS;
    v->sectors   = v->dataLba + v->clusters * FD_SPC;
    d->fdSectors = v->sectors;
    d->fdOn      = true;
    debugf("NabuMsx2Disk: folder %s, %lu files, %lu folders, %luK%s\r\n", folder, (unsigned long)v->files, (unsigned long)v->queued - 1,
           (unsigned long)((next - 2) * FD_CLUSTER / 1024), v->full ? ", not all of it" : "");
}

static void fdBoot(const t_FdVol *v, uint8_t *b)
{
    memset(b, 0, 512);
    b[0] = 0xEB;
    b[1] = 0x3C;
    b[2] = 0x90;
    memcpy(b + 3, "NABU SD ", 8);
    b[12] = 2;
    b[13] = FD_SPC;
    b[14] = 1;
    b[16] = 2;
    fdSet16(b + 17, FD_ROOT_ENTS);
    if (v->sectors < 0x10000)
        fdSet16(b + 19, v->sectors);
    b[21] = 0xF8;
    fdSet16(b + 22, v->fatSecs);
    b[24] = 63;
    b[26] = 16;
    for (int i = 0; i < 4; i++)
        b[32 + i] = v->sectors < 0x10000 ? 0 : (uint8_t)(v->sectors >> (i * 8));
    b[36] = 0x80;
    b[38] = 0x29;
    memcpy(b + 39, "NABU", 4);
    memcpy(b + 43, "SD CARD    FAT16   ", 19);
    for (int p = 0; p < 4; p++)                     // Partitions 1-4: this one.
    {
        uint8_t *e = b + 0x1BE + p * 16;
        e[4] = 0x06;
        for (int i = 0; i < 4; i++)
            e[12 + i] = (uint8_t)(v->sectors >> (i * 8));
    }
    b[510] = 0x55;
    b[511] = 0xAA;
}

// The file whose data a sector is, and where in it.
static t_FdFile *fdWhere(t_Z80CPU *cpu, uint32_t lba, uint32_t *pos)
{
    const t_FdVol *v = fdVol(cpu);

    if (lba < v->dataLba)
        return NULL;
    uint32_t c = (lba - v->dataLba) / FD_SPC + 2;
    if (c < v->fileFirst || c >= v->fileEnd || v->files == 0)
        return NULL;
    t_FdFile *files = fdFiles(cpu);
    uint32_t  lo = 0, hi = v->files;                // The last that starts at or before c.
    while (hi - lo > 1)
    {
        uint32_t mid = (lo + hi) / 2;
        if (files[mid].start <= c)
            lo = mid;
        else
            hi = mid;
    }
    t_FdFile *f = &files[lo];
    if (f->start > c || c >= f->start + (f->size + FD_CLUSTER - 1) / FD_CLUSTER)
        return NULL;
    *pos = (c - f->start) * FD_CLUSTER + ((lba - v->dataLba) % FD_SPC) * 512;
    return f;
}

// A file of a .zip, unpacked at FD_ZOUT.
static bool fdUnpack(t_Z80CPU *cpu, t_FdFile *f)
{
    t_FdVol *v  = fdVol(cpu);
    int32_t  no = (int32_t)(f - fdFiles(cpu));
    uint8_t  h[30];

    if (v->unpacked == no)
        return true;
    v->unpacked = -1;
    const char *zip = fdStr(cpu, f->dir);
    if (ESP_readFileAt(zip, f->zipAt, h, 30) != 30 || zip32(h) != 0x04034B50)
        return false;
    uint32_t at = f->zipAt + 30 + (h[26] | (h[27] << 8)) + (h[28] | (h[29] << 8));
    uint8_t *in = FD_AT(cpu, FD_ZIN), *out = FD_AT(cpu, FD_ZOUT);
    if (f->packed > 0 && ESP_readFileAt(zip, at, in, f->packed) != (int)f->packed)
        return false;
    if (f->method == 0)
    {
        if (f->packed != f->size)
            return false;
        memcpy(out, in, f->size);
    }
    else if (!zipInflate(in, f->packed, out, f->size))
    {
        debugf("NabuMsx2Disk: cannot unpack a file of %s\r\n", zip);
        return false;
    }
    v->unpacked = no;
    return true;
}

// Core 0: DK_SECS sectors of the folder's disk.
static bool fdLine(t_Z80CPU *cpu, uint32_t first, uint8_t *out)
{
    const t_FdVol *v = fdVol(cpu);
    char           path[DK_PATH + FD_NAME_MAX + 2];

    for (int i = 0; i < DK_SECS;)
    {
        uint32_t  lba = first + (uint32_t)i, pos;
        uint8_t  *b   = out + i * 512;
        t_FdFile *f   = fdWhere(cpu, lba, &pos);
        if (f != NULL)
        {
            int run = 1;
            for (uint32_t p2; i + run < DK_SECS && fdWhere(cpu, lba + (uint32_t)run, &p2) == f && p2 == pos + (uint32_t)run * 512;)
                run++;
            uint32_t want = pos >= f->size ? 0 : f->size - pos;
            if (want > (uint32_t)run * 512)
                want = (uint32_t)run * 512;
            memset(b, 0, (size_t)run * 512);
            if (want > 0)
            {
                if (f->method != 0xFF)
                {
                    if (!fdUnpack(cpu, f))
                        return false;
                    memcpy(b, FD_AT(cpu, FD_ZOUT) + pos, want);
                }
                else
                {
                    snprintf(path, sizeof(path), "%s/%s", fdStr(cpu, f->dir), fdStr(cpu, f->name));
                    if (ESP_readFileAt(path, pos, b, want) != (int)want)
                        return false;
                }
            }
            i += run;
            continue;
        }
        if (lba == 0)
            fdBoot(v, b);
        else if (lba < v->rootLba)
            memcpy(b, FD_AT(cpu, FD_FAT) + ((lba - 1) % v->fatSecs) * 512, 512);
        else if (lba < v->dataLba)
            memcpy(b, FD_AT(cpu, FD_DIRS) + (lba - v->rootLba) * 512, 512);
        else if ((lba - v->dataLba) / FD_SPC + 2 < v->fileFirst)
            memcpy(b, FD_AT(cpu, FD_DIRS) + FD_ROOT_ENTS * 32 + (lba - v->dataLba) * 512, 512);
        else
            memset(b, 0, 512);
        i++;
    }
    return true;
}
