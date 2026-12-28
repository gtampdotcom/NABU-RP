/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuXtFs.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors
// Description:     NABU PC - a folder on the SD card as a DOS drive (NabuXt.c includes this).
//
//                  A folder named "share" beside the disk image the PC was started with is a drive of its own:
//                  the first letter DOS has free (D: with a hard disk, else C:). It is a network drive as DOS 4
//                  and later have them: DOS asks INT 2Fh (AH=11h) for each file and folder on it, and this
//                  answers in C (the INT 2Fh in the ROM is a call, 0F FF F0h, like the BIOS's).
//
//                  Nothing has to be run in DOS: the first program DOS starts (INT 21h AX=4B00h: the shell,
//                  after CONFIG.SYS) is held while the ROM asks DOS where its tables are (AH=30h, 52h, 5D06h);
//                  the drive is put in its table of drives, INT 2Fh taken over, and the program started.
//
//                  The card's names: an 8.3 name as it is; a longer one as Windows would make it, NAME~1.EXT, in
//                  the order of the folder. Files can be read, written, made and made longer; what the ESP32
//                  cannot do yet - delete, rename, make or remove a folder, shorten a file but to nothing - is
//                  "Access denied". The dates are the PC clock's (the ESP32's listing has none).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define FS_FILES        16                              // Open at once.
#define FS_FINDS        8                               // Folders being searched (FINDFIRST, FINDNEXT).
#define FS_ENTS         512                             // A folder's, at most.
#define FS_POOL         (24 * 1024)                     // Their names.
#define FS_FOLDER       "share"

typedef struct
{
    char      sfn[11];                                  // As in a directory entry: "NAME    EXT".
    uint8_t   attr;                                     // 10h a folder, 20h a file.
    uint32_t  size;
    uint16_t  name;                                     // The card's, in fsPool.
} t_FsEnt;

typedef struct
{
    bool      used;
    bool      fresh;                                    // Made (or to be emptied), not written yet.
    uint32_t  size;
    char      path[MAX_IC_FILENAME_LEN];
} t_FsFile;

static uint8_t    fsDrive;                              // 0 = A:.
static char       fsRoot[MAX_IC_FILENAME_LEN];
static uint32_t   fsSda, fsLol;                         // DOS's swappable data area, its list of lists.
static uint8_t    fsDosMajor;
static uint16_t   fsOldOff, fsOldSeg;                   // INT 2Fh before.
static uint16_t   fs2fAt, fsBootAt;                     // In the ROM.
#ifdef XTCPU_IS386                                     // NabuXt386.inl's registers, or NabuXtCpu.inl's.
#define FS_REGS           cRg
#else
#define FS_REGS           cR
#endif
static __typeof__(FS_REGS) fsSaveR;
static __typeof__(cS)      fsSaveS;
static uint16_t   fsSaveF, fsSaveIp;
static t_FsFile   fsFiles[FS_FILES];
static char       fsFind[FS_FINDS][MAX_IC_FILENAME_LEN];
static uint8_t    fsFindNext;
static t_FsEnt   *fsEnt;                                // PSRAM: the folder last listed.
static char      *fsPool;
static char       fsDir[MAX_IC_FILENAME_LEN];
static int        fsCount = -1;                         // Its entries; -1: none.

// ---------------------------------------------------------------------------
// The PC's memory.
// ---------------------------------------------------------------------------
static uint32_t fsLin(uint16_t seg, uint16_t off)
{
    return (((uint32_t)seg << 4) + off) & 0xFFFFF;
}

static uint16_t fsRd16(uint32_t a)
{
    return (uint16_t)(pcRead8(a & 0xFFFFF) | (pcRead8((a + 1) & 0xFFFFF) << 8));
}

static uint32_t fsRd32(uint32_t a)
{
    return fsRd16(a) | ((uint32_t)fsRd16(a + 2) << 16);
}

static void fsWr16(uint32_t a, uint16_t v)
{
    pcWrite8(a & 0xFFFFF, (uint8_t)v);
    pcWrite8((a + 1) & 0xFFFFF, (uint8_t)(v >> 8));
}

static void fsWr32(uint32_t a, uint32_t v)
{
    fsWr16(a, (uint16_t)v);
    fsWr16(a + 2, (uint16_t)(v >> 16));
}

static uint32_t fsFar(uint32_t a)                       // The far pointer at a.
{
    return fsLin(fsRd16(a + 2), fsRd16(a));
}

static void fsPut(uint32_t a, const char *s, int n)
{
    for (int i = 0; i < n; i++)
        pcWrite8((a + (uint32_t)i) & 0xFFFFF, (uint8_t)s[i]);
}

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------
static char fsUp(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
}

static bool fsValid(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c != 0 && strchr("!#$%&'()-@^_`{}~", c) != NULL);
}

// An 8.3 name already: its directory form.
static bool fsIs83(const char *n, char *out)
{
    const char *dot = strrchr(n, '.');
    int bl = dot != NULL ? (int)(dot - n) : (int)strlen(n);
    int el = dot != NULL ? (int)strlen(dot + 1) : 0;
    memset(out, ' ', 11);
    if (bl < 1 || bl > 8 || el > 3 || (dot != NULL && el == 0))
        return false;
    for (int i = 0; i < bl; i++)
        if (!fsValid(out[i] = fsUp(n[i])))
            return false;
    for (int i = 0; i < el; i++)
        if (!fsValid(out[8 + i] = fsUp(dot[1 + i])))
            return false;
    return true;
}

// A longer one: NAME~k.EXT.
static void fsMake83(const char *n, char *out, int k)
{
    char        base[8], num[8];
    int         bl = 0, el = 0;
    const char *dot = strrchr(n, '.');
    if (dot == n)
        dot = NULL;
    for (const char *p = n; *p != 0 && p != dot && bl < 6; p++)
    {
        char c = fsUp(*p);
        if (c != ' ' && c != '.')
            base[bl++] = fsValid(c) ? c : '_';
    }
    if (bl == 0)
        base[bl++] = '_';
    int nl = snprintf(num, sizeof(num), "~%d", k);
    if (bl + nl > 8)
        bl = 8 - nl;
    memset(out, ' ', 11);
    memcpy(out, base, (size_t)bl);
    memcpy(out + bl, num, (size_t)nl);
    if (dot != NULL)
        for (const char *p = dot + 1; *p != 0 && el < 3; p++)
            if (*p != ' ')
                out[8 + el++] = fsValid(fsUp(*p)) ? fsUp(*p) : '_';
}

// A name as DOS gives it (l characters of p), in directory form; * fills with ?.
static void fsFcb(const char *p, int l, char *out)
{
    int i = 0, o = 0;
    memset(out, ' ', 11);
    for (; i < l && p[i] != '.'; i++)
    {
        if (p[i] == '*')
            while (o < 8)
                out[o++] = '?';
        else if (o < 8)
            out[o++] = fsUp(p[i]);
    }
    if (i < l && p[i] == '.')
    {
        for (i++, o = 8; i < l; i++)
        {
            if (p[i] == '*')
                while (o < 11)
                    out[o++] = '?';
            else if (o < 11)
                out[o++] = fsUp(p[i]);
        }
    }
}

static bool fsMatch(const char *t, const char *sfn)
{
    for (int i = 0; i < 11; i++)
        if (t[i] != '?' && t[i] != sfn[i])
            return false;
    return true;
}

// ---------------------------------------------------------------------------
// The card: Core 0's jobs (NabuXt.c's).
// ---------------------------------------------------------------------------
static void fsAdd(char *line, int *pool)
{
    char    *q = line, *name;
    uint32_t size = 0;
    bool     dir;

    while (*q == ' ')
        q++;
    dir = strncmp(q, "<DIR>", 5) == 0;
    if (dir && strlen(q) <= 7)
        return;
    if (dir)
        name = q + 7;
    else
    {
        size = strtoul(q, &name, 10);
        if (*name == ' ')
            name++;
    }
    if (*name == 0 || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return;
    int l = (int)strlen(name) + 1;
    if (fsCount >= FS_ENTS || *pool + l > FS_POOL)
        return;
    t_FsEnt *e = &fsEnt[fsCount++];
    memcpy(fsPool + *pool, name, (size_t)l);
    e->name = (uint16_t)*pool;
    e->attr = dir ? 0x10 : 0x20;
    e->size = size;
    *pool += l;
}

static bool fsTaken(const char *sfn, int n)
{
    for (int i = 0; i < n; i++)
        if (!(fsEnt[i].attr & 0x80) && memcmp(fsEnt[i].sfn, sfn, 11) == 0)
            return true;
    return false;
}

// The folder's entries, with their short names.
static bool __attribute__((noinline)) fsList(const char *dir)
{
    if (fsCount >= 0 && strcmp(fsDir, dir) == 0)
        return true;
    fsCount = 0;
    int      pool = 0;
    uint32_t start = 0;
    for (;;)
    {
        pcJob.op  = PJ_DIR;
        snprintf(pcJob.path, sizeof(pcJob.path), "%s", dir);
        pcJob.at  = start;
        pcJob.len = 8191;
        pcJob.buf = hdBuf;
        if (!pcJobDo())
        {
            if (start == 0)
            {
                fsCount = -1;
                return false;
            }
            break;
        }
        if (pcJob.got <= 0)
            break;
        hdBuf[pcJob.got < 8191 ? pcJob.got : 8191] = 0;
        int   lines = 0;
        char *p     = (char *)hdBuf;
        for (char *e; (e = strchr(p, '\n')) != NULL; p = e + 1)
        {
            *e = 0;
            lines++;
            fsAdd(p, &pool);
        }
        if (lines == 0)
            break;
        start += (uint32_t)lines;
    }
    for (int i = 0; i < fsCount; i++)                    // 8.3 names first: the others must not take them.
        if (!fsIs83(fsPool + fsEnt[i].name, fsEnt[i].sfn))
            fsEnt[i].attr |= 0x80;
    for (int i = 0; i < fsCount; i++)
    {
        if (!(fsEnt[i].attr & 0x80))
            continue;
        for (int k = 1; k < 10000; k++)
        {
            fsMake83(fsPool + fsEnt[i].name, fsEnt[i].sfn, k);
            if (!fsTaken(fsEnt[i].sfn, fsCount))
                break;
        }
        fsEnt[i].attr &= 0x7F;
    }
    snprintf(fsDir, sizeof(fsDir), "%s", dir);
    return true;
}

static int fsLook(const char *sfn)
{
    for (int i = 0; i < fsCount; i++)
        if (memcmp(fsEnt[i].sfn, sfn, 11) == 0)
            return i;
    return -1;
}

// A path as DOS has it ("D:\GAMES\README.TXT") to the card's: 0, or DOS's error: 2 not there (sd: as it would be),
// 3 a folder on the way is not there. attr, size: what was found (10h for the drive's top).
static int __attribute__((noinline)) fsResolve(const char *fn, char *sd, uint8_t *attr, uint32_t *size, char *sfn)
{
    const char *p = fn + 2;
    snprintf(sd, MAX_IC_FILENAME_LEN, "%s", fsRoot);
    *attr = 0x10;
    *size = 0;
    if (sfn != NULL)
        memset(sfn, ' ', 11);
    while (*p == '\\')
        p++;
    while (*p != 0)
    {
        const char *e = strchr(p, '\\');
        int         l = e != NULL ? (int)(e - p) : (int)strlen(p), at = (int)strlen(sd);
        bool        last = e == NULL || e[1] == 0;
        char        want[11];
        fsFcb(p, l, want);
        if (sfn != NULL)
            memcpy(sfn, want, 11);
        if (!fsList(sd))
            return 3;
        int i = fsLook(want);
        if (i < 0)
        {
            if (!last || at + 1 + l >= MAX_IC_FILENAME_LEN)
                return 3;
            snprintf(sd + at, (size_t)(MAX_IC_FILENAME_LEN - at), "/%.*s", l, p);
            return 2;
        }
        if (!last && !(fsEnt[i].attr & 0x10))
            return 3;
        if (at + 1 + (int)strlen(fsPool + fsEnt[i].name) >= MAX_IC_FILENAME_LEN)
            return 3;
        snprintf(sd + at, (size_t)(MAX_IC_FILENAME_LEN - at), "/%s", fsPool + fsEnt[i].name);
        *attr = fsEnt[i].attr;
        *size = fsEnt[i].size;
        if (e == NULL)
            break;
        p = e + 1;
    }
    return 0;
}

// The first name in DOS's swappable data area (SDA + 9Eh), or the second (+ 11Eh).
static void fsName(char *out, int second)
{
    uint32_t a = fsSda + (second ? 0x11E : 0x9E);
    int      i = 0;
    for (; i < 127 && pcRead8((a + (uint32_t)i) & 0xFFFFF) != 0; i++)
        out[i] = (char)pcRead8((a + (uint32_t)i) & 0xFFFFF);
    out[i] = 0;
}

static bool fsJobWrite(const char *path, uint32_t at, uint32_t len, bool whole)
{
    pcJob.op  = whole ? PJ_WFILE : PJ_WRITE;
    snprintf(pcJob.path, sizeof(pcJob.path), "%s", path);
    pcJob.at  = at;
    pcJob.len = len;
    pcJob.buf = hdBuf;
    fsCount   = -1;                                     // Sizes have changed.
    return pcJobDo();
}

// ---------------------------------------------------------------------------
// INT 2Fh
// ---------------------------------------------------------------------------
static void fsOk(void)
{
    cF &= (uint16_t)~F_CF;
    biosFlags();
}

static void fsErr(uint16_t code)
{
    AX  = code;
    cF |= F_CF;
    biosFlags();
}

static void fsStamp(uint16_t *time, uint16_t *date)     // Now, by the PC's clock; else 1 January 2026.
{
    if (pcEpoch == 0)
    {
        *time = 0;
        *date = (uint16_t)((46 << 9) | (1 << 5) | 1);
        return;
    }
    uint64_t t   = pcEpoch + pcCycles / 4772727u;
    uint32_t sod = (uint32_t)(t % 86400u);
    int32_t  z   = (int32_t)(t / 86400u) + 719468, era = z / 146097;
    uint32_t doe = (uint32_t)(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp  = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    uint32_t y   = yoe + (uint32_t)era * 400 + (m <= 2);
    *time = (uint16_t)(((sod / 3600) << 11) | ((sod / 60 % 60) << 5) | (sod % 60 / 2));
    *date = (uint16_t)(((y < 1980 ? 0 : y - 1980) << 9) | (m << 5) | d);
}

static t_FsFile *fsSftFile(uint32_t sft)
{
    uint16_t slot = fsRd16(sft + 0x0B);
    return slot < FS_FILES && fsFiles[slot].used ? &fsFiles[slot] : NULL;
}

// A file opened: its slot, and DOS's system file table entry for it.
static bool fsOpen(uint32_t sft, const char *path, uint16_t mode, uint32_t size, bool fresh, const char *sfn)
{
    int slot = 0;
    while (slot < FS_FILES && fsFiles[slot].used)
        slot++;
    if (slot >= FS_FILES)
        return false;
    t_FsFile *f = &fsFiles[slot];
    f->used  = true;
    f->fresh = fresh;
    f->size  = size;
    snprintf(f->path, sizeof(f->path), "%s", path);

    uint16_t time, date;
    fsStamp(&time, &date);
    fsWr16(sft + 0x02, (uint16_t)(mode & 0x7F));
    pcWrite8(sft + 0x04, 0x20);
    fsWr16(sft + 0x05, (uint16_t)(0x8040 | fsDrive));   // Remote; not written yet.
    fsWr32(sft + 0x07, 0);
    fsWr16(sft + 0x0B, (uint16_t)slot);
    fsWr16(sft + 0x0D, time);
    fsWr16(sft + 0x0F, date);
    fsWr32(sft + 0x11, size);
    fsWr32(sft + 0x15, 0);
    fsWr16(sft + 0x19, 0xFFFF);
    fsWr32(sft + 0x1B, 0);
    pcWrite8(sft + 0x1F, 0xFF);
    fsPut(sft + 0x20, sfn, 11);
    return true;
}

// The next entry from index i that the search takes: the SDB in the DTA, and the entry DOS copies from (SDA + 1B3h).
static bool fsFound(int slot, int i, const char *tmpl, uint8_t attr)
{
    uint32_t dta = fsFar(fsSda + 0x0C);
    if (!fsList(fsFind[slot]))
        return false;
    for (; i < fsCount; i++)
    {
        t_FsEnt *e = &fsEnt[i];
        if (((e->attr & 0x10) && !(attr & 0x10)) || !fsMatch(tmpl, e->sfn))
            continue;
        uint16_t time, date;
        fsStamp(&time, &date);
        pcWrite8(dta, (uint8_t)(0x80 | fsDrive));
        fsPut(dta + 1, tmpl, 11);
        pcWrite8(dta + 12, attr);
        fsWr16(dta + 13, (uint16_t)i);
        fsWr16(dta + 15, (uint16_t)slot);
        fsWr32(dta + 17, 0);
        uint32_t f = fsSda + 0x1B3;
        fsPut(f, e->sfn, 11);
        pcWrite8(f + 11, e->attr);
        for (int k = 12; k < 22; k++)
            pcWrite8(f + (uint32_t)k, 0);
        fsWr16(f + 22, time);
        fsWr16(f + 24, date);
        fsWr16(f + 26, 0);
        fsWr32(f + 28, (e->attr & 0x10) ? 0 : e->size);
        return true;
    }
    return false;
}

static void fsFindFirst(const char *fn)
{
    uint8_t  attr = pcRead8(fsSda + 0x24D), a;
    uint32_t size;
    char     dir[128], tmpl[11], path[MAX_IC_FILENAME_LEN];
    snprintf(dir, sizeof(dir), "%s", fn);
    char *last = strrchr(dir, '\\');
    if (last == NULL)
    {
        fsErr(3);
        return;
    }
    fsFcb(last + 1, (int)strlen(last + 1), tmpl);
    *last = 0;
    if (attr == 0x08)                                   // The volume label: the folder's name.
    {
        uint32_t dta = fsFar(fsSda + 0x0C), f = fsSda + 0x1B3;
        char     label[11];
        const char *n = strrchr(fsRoot, '/') != NULL ? strrchr(fsRoot, '/') + 1 : fsRoot;
        memset(label, ' ', 11);
        for (int i = 0; i < 11 && n[i] != 0; i++)
            label[i] = fsUp(n[i]);
        pcWrite8(dta, (uint8_t)(0x80 | fsDrive));
        fsPut(dta + 1, tmpl, 11);
        pcWrite8(dta + 12, attr);
        fsWr16(dta + 13, 0);
        fsWr16(dta + 15, 0xFFFF);                       // Nothing after it.
        fsPut(f, label, 11);
        pcWrite8(f + 11, 0x08);
        for (int k = 12; k < 32; k++)
            pcWrite8(f + (uint32_t)k, 0);
        fsOk();
        return;
    }
    int r = fsResolve(dir, path, &a, &size, NULL);
    if (r != 0 || !(a & 0x10))
    {
        fsErr(3);
        return;
    }
    int slot = 0;
    while (slot < FS_FINDS && strcmp(fsFind[slot], path) != 0)
        slot++;
    if (slot >= FS_FINDS)
    {
        slot = fsFindNext;
        fsFindNext = (uint8_t)((fsFindNext + 1) % FS_FINDS);
        snprintf(fsFind[slot], sizeof(fsFind[slot]), "%s", path);
    }
    if (fsFound(slot, 0, tmpl, attr))
        fsOk();
    else
        fsErr(0x12);
}

static void fsFindNextOne(void)
{
    uint32_t dta = fsFar(fsSda + 0x0C);
    char     tmpl[11];
    uint16_t slot = fsRd16(dta + 15);
    if (slot >= FS_FINDS)
    {
        fsErr(0x12);
        return;
    }
    for (int i = 0; i < 11; i++)
        tmpl[i] = (char)pcRead8(dta + 1 + (uint32_t)i);
    if (fsFound(slot, fsRd16(dta + 13) + 1, tmpl, pcRead8(dta + 12)))
        fsOk();
    else
        fsErr(0x12);
}

static void fsRead(uint32_t sft)
{
    t_FsFile *f = fsSftFile(sft);
    if (f == NULL)
    {
        fsErr(6);
        return;
    }
    uint32_t pos = fsRd32(sft + 0x15), dta = fsFar(fsSda + 0x0C), want = CX, done = 0;
    want = pos >= f->size ? 0 : want > f->size - pos ? f->size - pos : want;
    while (done < want)
    {
        uint32_t n = want - done > 8192 ? 8192 : want - done;
        pcJob.op  = PJ_READ;
        snprintf(pcJob.path, sizeof(pcJob.path), "%s", f->path);
        pcJob.at  = pos + done;
        pcJob.len = n;
        pcJob.buf = hdBuf;
        if (!pcJobDo() || pcJob.got <= 0)
            break;
        for (int i = 0; i < pcJob.got; i++)
            pcWrite8((dta + done + (uint32_t)i) & 0xFFFFF, hdBuf[i]);
        done += (uint32_t)pcJob.got;
        if ((uint32_t)pcJob.got < n)
            break;
    }
    fsWr32(sft + 0x15, pos + done);
    CX = (uint16_t)done;
    fsOk();
}

static void fsWrite(uint32_t sft)
{
    t_FsFile *f = fsSftFile(sft);
    if (f == NULL)
    {
        fsErr(6);
        return;
    }
    uint32_t pos = fsRd32(sft + 0x15), dta = fsFar(fsSda + 0x0C), n = CX, done = 0;
    bool     ok = true;
    if (n == 0)                                         // To pos: only to nothing can it be made shorter.
    {
        if (pos == 0 && f->size > 0)
        {
            ok = fsJobWrite(f->path, 0, 0, true);
            f->size = 0;
        }
        fsWr32(sft + 0x11, f->size);
        CX = 0;
        if (ok)
            fsOk();
        else
            fsErr(5);
        return;
    }
    if (f->fresh)                                       // The first bytes: the file is made, or emptied.
    {
        if (pos == 0)
        {
            done = n > 8192 ? 8192 : n;
            for (uint32_t i = 0; i < done; i++)
                hdBuf[i] = pcRead8((dta + i) & 0xFFFFF);
            ok = fsJobWrite(f->path, 0, done, true);
        }
        else
        {
            uint32_t z = pos > 8192 ? 8192 : pos;
            memset(hdBuf, 0, 8192);
            ok = fsJobWrite(f->path, 0, z, true);
            for (uint32_t o = z; ok && o < pos; o += 512)
                ok = fsJobWrite(f->path, o, pos - o > 512 ? 512 : pos - o, false);
        }
        f->fresh = false;
        f->size  = ok ? pos + done : 0;
    }
    while (ok && done < n)
    {
        uint32_t k = n - done > 512 ? 512 : n - done;
        for (uint32_t i = 0; i < k; i++)
            hdBuf[i] = pcRead8((dta + done + i) & 0xFFFFF);
        if (!(ok = fsJobWrite(f->path, pos + done, k, false)))
            break;
        done += k;
    }
    if (!ok && done == 0)
    {
        pcLog("NabuXt: %s could not be written", f->path);
        fsErr(5);
        return;
    }
    pos += done;
    if (pos > f->size)
        f->size = pos;
    fsWr32(sft + 0x11, f->size);
    fsWr32(sft + 0x15, pos);
    fsWr16(sft + 0x05, (uint16_t)(fsRd16(sft + 0x05) & ~0x40));
    CX = (uint16_t)done;
    fsOk();
}

// Open (1116h), create (1117h), or either (112Eh).
static void fsOpenCall(uint8_t fn, uint32_t sft)
{
    char     name[128], path[MAX_IC_FILENAME_LEN], sfn[11];
    uint8_t  attr;
    uint32_t size;
    fsName(name, 0);
    int r = fsResolve(name, path, &attr, &size, sfn);
    if (r == 3 || (r == 0 && (attr & 0x10)))
    {
        fsErr(r == 3 ? 3 : 5);
        return;
    }
    uint16_t mode, how = 0;
    bool     fresh;
    if (fn == 0x16)                                     // The mode is on the stack, over INT 2Fh's.
    {
        if (r != 0)
        {
            fsErr(2);
            return;
        }
        mode  = fsRd16(fsLin(cS[S_SS], (uint16_t)(SP + 6)));
        fresh = false;
    }
    else if (fn == 0x17)
    {
        mode  = 2;
        fresh = true;
    }
    else
    {
        uint16_t act = fsRd16(fsSda + 0x2DD);
        mode = fsRd16(fsSda + 0x2E1);
        if (r == 0 && (act & 0x0F) == 1)
            fresh = false, how = 1;
        else if (r == 0 && (act & 0x0F) == 2)
            fresh = true, how = 3;
        else if (r != 0 && (act & 0xF0) == 0x10)
            fresh = true, how = 2;
        else
        {
            fsErr(r == 0 ? 80 : 2);
            return;
        }
    }
    if (!fsOpen(sft, path, mode, fresh ? 0 : size, fresh, sfn))
    {
        fsErr(4);
        return;
    }
    if (fn == 0x2E)
        CX = how;
    fsOk();
}

static void fsClose(uint32_t sft)
{
    t_FsFile *f = fsSftFile(sft);
    uint16_t  n = fsRd16(sft);
    if (n > 0)
        fsWr16(sft, --n);
    if (f != NULL && n == 0)
    {
        if (f->fresh)                                   // Made, nothing written: an empty file.
            fsJobWrite(f->path, 0, 0, true);
        f->used = false;
    }
    fsOk();
}

static bool fsMine(uint8_t fn)
{
    uint32_t a;
    switch (fn)
    {
    case 0x06: case 0x07: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x21:      // A file of DOS's tables.
    {
        uint16_t d = fsRd16(fsLin(cS[S_ES], DI) + 5);
        return (d & 0x8000) && (d & 0x3F) == fsDrive;
    }
    case 0x0C:                                          // ES:DI the drive's entry in DOS's table of drives.
        a = fsLin(cS[S_ES], DI);
        break;
    case 0x1C:                                          // The search, in the DTA.
        return pcRead8(fsFar(fsSda + 0x0C)) == (0x80 | fsDrive);
    case 0x01: case 0x03: case 0x05: case 0x0E: case 0x0F: case 0x11: case 0x13: case 0x16: case 0x17:
    case 0x1B: case 0x2E:
        a = fsSda + 0x9E;
        break;
    default:
        return false;
    }
    return fsUp((char)pcRead8(a)) == 'A' + fsDrive && pcRead8(a + 1) == ':';
}

static void fs2f(void)
{
    uint8_t fn = AL;
    if (xms2f())
        return;
    if (!fsOn || AH != 0x11 || !fsMine(fn))
    {
        cIp      = fsOldOff;                            // To what was there before: as if it had been called.
        cS[S_CS] = fsOldSeg;
        return;
    }
    uint32_t sft = fsLin(cS[S_ES], DI);
    char     name[128], path[MAX_IC_FILENAME_LEN];
    uint8_t  attr;
    uint32_t size;
    switch (fn)
    {
    case 0x05:                                          // CHDIR
        fsName(name, 0);
        if (fsResolve(name, path, &attr, &size, NULL) == 0 && (attr & 0x10))
            fsOk();
        else
            fsErr(3);
        break;
    case 0x06: fsClose(sft); break;
    case 0x07: case 0x0A: case 0x0B: fsOk(); break;     // Commit, lock, unlock.
    case 0x08: fsRead(sft); break;
    case 0x09: fsWrite(sft); break;
    case 0x0C:                                          // Free space: as a big disk's, half of it free.
        AX = 0xF840;
        BX = 0xFFFF;
        CX = 512;
        DX = 0x8000;
        fsOk();
        break;
    case 0x0E:                                          // SETATTR: taken.
    case 0x0F:                                          // GETATTR
    {
        fsName(name, 0);
        int r = fsResolve(name, path, &attr, &size, NULL);
        if (r != 0)
        {
            fsErr((uint16_t)r);
            break;
        }
        if (fn == 0x0F)
        {
            uint16_t time, date;
            fsStamp(&time, &date);
            AX = attr;
            BX = (uint16_t)(size >> 16);
            DI = (uint16_t)size;
            CX = time;
            DX = date;
        }
        fsOk();
        break;
    }
    case 0x16: case 0x17: case 0x2E: fsOpenCall(fn, sft); break;
    case 0x1B: fsName(name, 0); fsFindFirst(name); break;
    case 0x1C: fsFindNextOne(); break;
    case 0x21:                                          // Seek from the end: CX:DX from it.
    {
        t_FsFile *f = fsSftFile(sft);
        if (f == NULL)
        {
            fsErr(6);
            break;
        }
        int64_t p = (int64_t)f->size + (int32_t)(((uint32_t)CX << 16) | DX);
        if (p < 0)
            p = 0;
        fsWr32(sft + 0x15, (uint32_t)p);
        DX = (uint16_t)((uint32_t)p >> 16);
        AX = (uint16_t)p;
        fsOk();
        break;
    }
    default:                                            // Delete, rename, folders: not with the ESP32's commands.
        fsErr(5);
        break;
    }
}

// ---------------------------------------------------------------------------
// Into DOS: as it starts its first program.
// ---------------------------------------------------------------------------
static bool fsHook(void)                                // INT 21h AX=4B00h: held; the ROM asks DOS.
{
    fsArmed = false;
    memcpy(fsSaveR, FS_REGS, sizeof(fsSaveR));
    memcpy(fsSaveS, cS, sizeof(fsSaveS));
    fsSaveF  = cF;
    fsSaveIp = cIp0;
    cS[S_CS] = PC_ROM_SEG;
    cIp      = fsBootAt;
    return true;
}

static void fsResume(void)                              // The INT 21h again.
{
    memcpy(FS_REGS, fsSaveR, sizeof(fsSaveR));
    memcpy(cS, fsSaveS, sizeof(fsSaveS));
    cF  = fsSaveF;
    cIp = fsSaveIp;
}

static void fsBootStep(uint8_t n)
{
    if (n == CB_FS1)                                    // AH=30h: AL the version.
    {
        fsDosMajor = AL;
        return;
    }
    if (n == CB_FS2)                                    // AH=52h: ES:BX the list of lists.
    {
        fsLol = fsLin(cS[S_ES], BX);
        emDevice(fsLol);                                // EMMXXXX0 (NabuXtMem.inl).
        fsOldOff = fsRd16(0x2F * 4);
        fsOldSeg = fsRd16(0x2F * 4 + 2);
        fsWr16(0x2F * 4, fs2fAt);
        fsWr16(0x2F * 4 + 2, PC_ROM_SEG);
        if (fsHave && (fsDosMajor < 4 || fsDosMajor == 0xFF))
            pcLog("NabuXt: %s is not a drive: DOS %u, before 4", fsRoot, fsDosMajor);
        if (!fsHave || fsDosMajor < 4 || fsDosMajor == 0xFF)
            fsResume();
        return;
    }
    fsSda = fsLin(cS[S_DS], SI);                        // AX=5D06h: DS:SI the swappable data area.
    uint32_t cds  = fsFar(fsLol + 0x16);
    uint8_t  last = pcRead8(fsLol + 0x21);
    int      d    = 2;
    while (d < last && (fsRd16(cds + (uint32_t)d * 0x58 + 0x43) & 0xC000) != 0)
        d++;
    if (fsRd16(fsLol + 0x18) == 0xFFFF || d >= last || d >= 26)
    {
        pcLog("NabuXt: %s is not a drive: no letter free (LASTDRIVE)", fsRoot);
        fsResume();
        return;
    }
    uint32_t c = cds + (uint32_t)d * 0x58;
    for (int i = 0; i < 67; i++)
        pcWrite8(c + (uint32_t)i, 0);
    pcWrite8(c, (uint8_t)('A' + d));
    pcWrite8(c + 1, ':');
    pcWrite8(c + 2, '\\');
    fsWr16(c + 0x43, 0xC000);                           // A network drive, there.
    fsWr16(c + 0x4F, 2);
    fsDrive  = (uint8_t)d;
    fsOn     = true;
    fsCount  = -1;
    memset(fsFiles, 0, sizeof(fsFiles));
    memset(fsFind, 0, sizeof(fsFind));
    char text[MAX_IC_FILENAME_LEN + 32];
    snprintf(text, sizeof(text), "%c: is the SD card's %s\r\n", 'A' + d, fsRoot);
    pcText(text);
    pcLog("NabuXt: %c: is %s (DOS %u)", 'A' + d, fsRoot, fsDosMajor);
    fsResume();
}

// INT 2Fh is taken with no folder too: XMS's.
// The ROM's part: INT 2Fh, and the questions to DOS.
static void fsRom(void)
{
    const uint8_t i2f[] = { 0x0F, 0xFF, CB_FS, 0xCF };
    fs2fAt = romPut(i2f, sizeof(i2f));
    const uint8_t boot[] = { 0xB4, 0x30, 0xCD, 0x21, 0x0F, 0xFF, CB_FS1,            // MOV AH,30h; INT 21h
                             0xB4, 0x52, 0xCD, 0x21, 0x0F, 0xFF, CB_FS2,            // MOV AH,52h; INT 21h
                             0xB8, 0x06, 0x5D, 0xCD, 0x21, 0x0F, 0xFF, CB_FS3,      // MOV AX,5D06h; INT 21h
                             0xF4 };
    fsBootAt = romPut(boot, sizeof(boot));
}

// The folder, beside the disk image (path).
static void fsStart(const char *path, uint8_t *mem)
{
    const char *slash = strrchr(path, '/');
    int         dir   = slash != NULL ? (int)(slash - path) + 1 : 0;
    fsEnt   = (t_FsEnt *)(mem + 0x402000);
    fsPool  = (char *)(mem + 0x406000);
    fsCount = -1;
    fsOn    = false;
    snprintf(fsRoot, sizeof(fsRoot), "%.*s%s", dir, path, FS_FOLDER);
    pcJob.op = PJ_STAT;
    snprintf(pcJob.path, sizeof(pcJob.path), "%s", fsRoot);
    fsHave = pcJobDo() && pcJob.at != 0;
    if (fsHave)
        debugf("NabuXt: %s will be a drive\r\n", fsRoot);
}
