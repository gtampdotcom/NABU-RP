// NabuTiDisk.inl - the TI Disk Controller for NabuTi.c, in the plugin: its own ROM (the user's), an FD1771 and three
// drives with sector images (.dsk, as V9T9, MAME and TOSEC have them: 40 tracks of 9 sectors, the second side from the
// inside out). The controller holds the CPU until there is a byte, so here there always is one.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define TD_AT(cpu)      (NMSX_CART(cpu) + 0x3C0000)     // After TI_LZW: the ROM, then the disks.
#define TD_ONE          0x2D000u                        // A disk, two sides: 184,320 bytes
#define TD_MAX          (0x2000 + 3 * TD_ONE)
#define TD_RAW          3125                            // A track's bytes, single density
#define TD_SLOW         __attribute__((noinline, optimize("Os")))

typedef struct
{
    uint8_t *d;                                         // NULL: none
    uint32_t size;
    bool     protect, whole;                            // whole: its file has to be written all of it
    uint8_t  dirty[10];                                 // Tracks to write
    char     path[MAX_IC_FILENAME_LEN + 8];             // Where it is saved
    char     name[40];
} t_TdDisk;
static t_TdDisk       tdDisk[3];
static const uint8_t *tdRom;                            // NULL: no controller
static bool           tdPage, tdOne, tdUnsaved;         // tdOne: the last command was one that moves the head
static uint8_t        tdSelect, tdSide, tdHeads[3], tdTrack, tdSector, tdData, tdStatus, tdCmd, tdIds, tdIndex, tdQuiet;
static int8_t         tdDir = 1;
static uint16_t       tdPos, tdLen;
static uint8_t        tdBuf[TD_RAW];

static int tdDrive(void)                                // -1: none, or none but one
{
    return tdSelect == 1 ? 0 : tdSelect == 2 ? 1 : tdSelect == 4 ? 2 : -1;
}

static t_TdDisk *tdNow(void)
{
    int n = tdDrive();
    return n < 0 || tdDisk[n].d == NULL ? NULL : &tdDisk[n];
}

#define TD_HEAD         tdHeads[tdDrive() < 0 ? 0 : tdDrive()]

static void tdReset(void)
{
    tdPage = false;
    tdOne  = true;
    tdSelect = tdSide = tdTrack = tdSector = tdData = tdStatus = tdCmd = 0;
    tdPos = tdLen = 0;
}

// CRU 1100h, 8 bits
static TD_SLOW void tdCruOut(int bit, bool v)
{
    if (bit == 0)
        tdPage = v;
    else if (bit >= 4 && bit <= 6)
        tdSelect = (uint8_t)(v ? tdSelect | (1 << (bit - 4)) : tdSelect & ~(1 << (bit - 4)));
    else if (bit == 7)
        tdSide = v;
}

static TD_SLOW int tdCruIn(int bit)
{
    return bit == 0 ? tdOne && (tdStatus & 0x20) : bit <= 3 ? (tdSelect >> (bit - 1)) & 1 : bit == 6 ? 1 : bit == 7 ? tdSide : 0;
}

// Where track t's (this side's) sector s is in the image.
static uint32_t tdNumber(int t, int s)
{
    return (uint32_t)((tdSide ? 79 - t : t) * 9 + s);
}

// Under the head. -1: it is not there.
static int tdFind(int s)
{
    t_TdDisk *d = tdNow();
    if (d == NULL || TD_HEAD > 39 || s > 8)
        return -1;
    uint32_t n = tdNumber(TD_HEAD, s);
    return (n + 1) * 256 <= d->size ? (int)n : -1;
}

static void tdPut(uint32_t n, const uint8_t *from)
{
    t_TdDisk *d = tdNow();
    if (d == NULL || n >= 720)
        return;
    if ((n + 1) * 256 > d->size)                        // It gets longer.
    {
        uint32_t size = n < 360 ? TD_ONE / 2 : TD_ONE;
        memset(d->d + d->size, 0, size - d->size);
        d->size  = size;
        d->whole = true;
    }
    memcpy(d->d + n * 256, from, 256);
    d->dirty[n / 9 >> 3] |= (uint8_t)(1 << (n / 9 & 7));
    tdUnsaved = true;
    tdQuiet   = 0;
}

static void tdLoad(void)
{
    int n = tdFind(tdSector);
    if (tdTrack != TD_HEAD || n < 0)
    {
        tdStatus = 0x10;
        return;
    }
    memcpy(tdBuf, tdNow()->d + (uint32_t)n * 256, 256);
    tdPos = 0;
    tdLen = 256;
}

static int tdFill(int n, int v, int count)
{
    while (count-- > 0 && n < TD_RAW)
        tdBuf[n++] = (uint8_t)v;
    return n;
}

static void tdReadTrack(void)
{
    int n = tdFill(0, 0xFF, 16);
    for (int s = 0; s < 9; s++)
    {
        int l = tdFind(s);
        n = tdFill(tdFill(n, 0, 6), 0xFE, 1);
        n = tdFill(tdFill(tdFill(tdFill(n, TD_HEAD, 1), tdSide, 1), s, 1), 1, 1);
        n = tdFill(tdFill(tdFill(tdFill(n, 0, 2), 0xFF, 11), 0, 6), 0xFB, 1);
        for (int i = 0; i < 256; i++)
            n = tdFill(n, l < 0 ? 0xE5 : tdNow()->d[l * 256 + i], 1);
        n = tdFill(tdFill(n, 0, 2), 0xFF, 45);
    }
    tdFill(n, 0xFF, TD_RAW);
}

// A track as it is written: FE, its track, side, sector, length; then FB and the data.
static void tdFormat(void)
{
    int s = -1;
    for (int i = 0; i + 5 < TD_RAW; i++)
    {
        if (tdBuf[i] == 0xFE && tdBuf[i + 1] == TD_HEAD)
        {
            s  = tdBuf[i + 3];
            i += 5;
        }
        else if (tdBuf[i] >= 0xF8 && tdBuf[i] <= 0xFB && s >= 0)
        {
            if (s < 9 && i + 256 < TD_RAW)
                tdPut(tdNumber(TD_HEAD, s), tdBuf + i + 1);
            i += 256;
            s  = -1;
        }
    }
}

static TD_SLOW void tdCommand(uint8_t c)
{
    t_TdDisk *d = tdNow();
    tdPos = tdLen = 0;
    tdCmd = c;
    if (c < 0x80)
    {
        int head = TD_HEAD;
        tdOne    = true;
        tdStatus = (c & 8) ? 0x20 : 0;
        if (c < 0x10)
            head = tdTrack = 0;
        else if (c < 0x20)
        {
            tdDir   = tdData < tdTrack ? -1 : 1;
            head   += tdData - tdTrack;
            tdTrack = tdData;
        }
        else
        {
            if (c >= 0x40)
                tdDir = c >= 0x60 ? -1 : 1;
            head += tdDir;
            if (c & 0x10)
                tdTrack = (uint8_t)(tdTrack + tdDir);
        }
        TD_HEAD = (uint8_t)(head < 0 ? 0 : head > 43 ? 43 : head);
        if (c & 4)
            tdStatus |= (uint8_t)(0x20 | (tdFind(0) < 0 || TD_HEAD != tdTrack ? 0x10 : 0));
        return;
    }
    if ((c & 0xF0) == 0xD0)
    {
        tdOne    = true;
        tdStatus = 0x20;
        return;
    }
    tdOne    = false;
    tdStatus = 0;
    if (c < 0xA0)
        tdLoad();
    else if (c < 0xC0)
    {
        if (d != NULL && d->protect)
            tdStatus = 0x40;
        else if (tdTrack != TD_HEAD || tdFind(tdSector) < 0)
            tdStatus = 0x10;
        else
            tdLen = 256;
    }
    else if (c < 0xE0)                                  // Read Address: the next sector's
    {
        if (tdFind(0) < 0)
        {
            tdStatus = 0x10;
            return;
        }
        tdIds    = (uint8_t)((tdIds + 1) % 9);
        tdBuf[0] = TD_HEAD;
        tdBuf[1] = tdSide;
        tdBuf[2] = tdIds;
        tdBuf[3] = 1;
        tdBuf[4] = tdBuf[5] = 0;
        tdSector = TD_HEAD;
        tdLen    = 6;
    }
    else if (d == NULL || TD_HEAD > 39)
        tdStatus = 0x10;
    else if (c >= 0xF0 && d->protect)
        tdStatus = 0x40;
    else
    {
        if (c < 0xF0)
            tdReadTrack();
        tdLen = TD_RAW;
    }
}

static uint8_t tdRead(void)
{
    if (tdLen == 0 || (tdCmd & 0xE0) == 0xA0 || tdCmd >= 0xF0)
        return tdData;
    tdData = tdBuf[tdPos++];
    if (tdPos == tdLen)
    {
        tdLen = 0;
        if ((tdCmd & 0xF0) == 0x90)                     // More than one
        {
            tdSector++;
            tdLoad();
        }
    }
    return tdData;
}

static void tdWritten(uint8_t b)
{
    tdData = b;
    if (tdLen == 0 || !((tdCmd & 0xE0) == 0xA0 || tdCmd >= 0xF0))
        return;
    tdBuf[tdPos++] = b;
    if (tdPos < tdLen)
        return;
    tdLen = 0;
    if (tdCmd >= 0xF0)
    {
        tdFormat();
        return;
    }
    int n = tdFind(tdSector);
    if (n >= 0)
        tdPut((uint32_t)n, tdBuf);
    if (tdCmd & 0x10)
    {
        tdSector++;
        tdPos = 0;
        if (tdFind(tdSector) >= 0)
            tdLen = 256;
        else
            tdStatus = 0x10;
    }
}

// 4000h-5FFFh. The FD1771's bus is upside down.
static TD_SLOW uint16_t tdWord(uint16_t a)
{
    if (!tdPage)
        return 0;
    a &= 0x1FFE;
    if (a < 0x1FF0)
        return be16(tdRom + a);
    uint8_t v = 0;
    switch ((a >> 1) & 7)
    {
        case 0:
            if (!tdOne)
                v = (uint8_t)(tdStatus | (tdLen > 0 ? 3 : 0));      // Busy, a byte wanted.
            else
            {
                tdIndex ^= 2;
                v = (uint8_t)((tdStatus & 0x38) | (tdNow() != NULL ? (tdNow()->protect ? 0x40 : 0) | tdIndex : 0) | (TD_HEAD == 0 ? 4 : 0));
            }
            break;
        case 1: v = tdTrack; break;
        case 2: v = tdSector; break;
        case 3: v = tdRead(); break;
    }
    return (uint16_t)((uint8_t)~v << 8 | 0xFF);
}

static TD_SLOW void tdWrite(uint16_t a, uint8_t b)
{
    if (!tdPage || (a & 0x1FF9) < 0x1FF8 || (a & 1))
        return;
    b = (uint8_t)~b;
    switch ((a >> 1) & 3)
    {
        case 0: tdCommand(b); break;
        case 1: tdTrack = b; break;
        case 2: tdSector = b; break;
        case 3: tdWritten(b); break;
    }
}

// ---- the files ----
// What was written goes to the card: half a second after the last of it, a track a frame; or all of it now.
static TD_SLOW void tdSave(bool all)
{
    if (!tdUnsaved || (tdQuiet < 255 && ++tdQuiet < 30 && !all))
        return;
    for (int n = 0; n < 3; n++)
    {
        t_TdDisk *d = &tdDisk[n];
        if (d->d == NULL)
            continue;
        for (uint32_t t = 0; t < 80; t++)
        {
            if (!(d->dirty[t >> 3] & (1 << (t & 7))))
                continue;
            uint32_t at = t * 2304, len = d->size - at < 2304 ? d->size - at : 2304;
            bool     ok;
            if (d->whole)
            {
                ok = napp->sdWrite(d->path, d->d, d->size);
                memset(d->dirty, 0, sizeof(d->dirty));
                d->whole = false;
            }
            else
            {
                ok = NAPP_HAS(napp, sdWriteAt) && napp->sdWriteAt(d->path, at, d->d + at, len);
                d->dirty[t >> 3] &= (uint8_t)~(1 << (t & 7));
            }
            debugf("TI disk %d: track %lu saved to %s: %s\r\n", n + 1, (unsigned long)t, d->path, ok ? "ok" : "failed");
            if (!ok)                                    // The TI is told from now on: write protected.
                d->protect = true;
            if (!all)
                return;                                 // The next one in the next frame.
        }
    }
    tdUnsaved = false;
}

static const uint8_t *tdInZip(const uint8_t *zip, uint32_t size)    // Its first .dsk. NULL: none.
{
    int            files;
    const uint8_t *dir = zipDir(zip, size, &files);
    for (int i = 0; dir != NULL && i < files && dir + 46 <= zip + size && zip32(dir) == 0x02014B50; i++)
    {
        int len = dir[28] | (dir[29] << 8);
        if (dir + 46 + len > zip + size)
            break;
        if (len > 4 && strncasecmp((const char *)dir + 46 + len - 4, ".dsk", 4) == 0)
            return dir;
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    return NULL;
}

// The disk in path into drive n ("" none). NULL: done. *is false: a zip without one.
static TD_SLOW const char *tdInsert(t_Z80CPU *cpu, int n, const char *path, bool *is)
{
    t_TdDisk   *d = &tdDisk[n];
    uint8_t    *raw = TI_RAW(cpu), *to = TD_AT(cpu) + 0x2000 + (uint32_t)n * TD_ONE;
    const char *base = strrchr(path, '/'), *ext = strrchr(path, '.');
    bool        zip = tiExt(path, "zip"), dir = false;
    uint32_t    have = 0;

    *is = true;
    tdSave(true);
    if (path[0] == '\0')
    {
        d->d = NULL;
        return NULL;
    }
    int size = tiReadFile(path, raw, TI_RAW_MAX + 1);
    if (size <= 0)
        return "File not found";
    const uint8_t *ent = NULL;
    if (zip)
    {
        ent = tdInZip(raw, (uint32_t)size);
        if (ent == NULL)
        {
            *is = false;
            return "No disk in the zip";
        }
        have = (uint32_t)size;
        size = (int)zip32(ent + 24);
    }
    if (tdRom == NULL)
        return "Disks need disk.bin";
    if (size == 368640)
        return "Double density: not for TI's card";
    if (size <= 0 || size > (int)TD_ONE || size % 256 != 0)
        return "Not a TI-99 disk";
    d->d = NULL;
    if (zip && !zipRead(raw, have, "", zip32(ent + 16), to, (uint32_t)size))
        return "Cannot unpack the zip";
    if (!zip)
        memcpy(to, raw, (size_t)size);
    snprintf(d->path, sizeof(d->path), "%s", path);
    memset(d->dirty, 0, sizeof(d->dirty));
    d->whole = d->protect = false;
    if (zip)                                            // What was written before is in a file beside it, .sav.
    {
        strcpy(d->path + strlen(d->path) - 4, ".sav");
        d->whole = !(napp->sdSize(d->path, &have, &dir) && !dir && have > 0 && have <= TD_ONE && have % 256 == 0 &&
                     napp->sdRead(d->path, 0, to, have) == (int)have);
        if (!d->whole)
            size = (int)have;
    }
    base = base != NULL ? base + 1 : path;
    snprintf(d->name, sizeof(d->name), "%.*s", (int)(ext - base), base);
    for (int i = 0; i < 3; i++)                         // The same file twice would lose what one of them writes.
        if (i != n && tdDisk[i].d != NULL && strcmp(tdDisk[i].path, d->path) == 0)
            tdDisk[i].d = NULL;
    d->size = (uint32_t)size;
    d->d    = to;
    debugf("TI disk %d: %s, %d sectors%s\r\n", n + 1, d->path, size / 256, d->whole ? ", as in the zip" : "");
    return NULL;
}

static bool tdHas(const char *name)                     // Disk 1, a file in its catalogue.
{
    const uint8_t *p = tdDisk[0].d;
    size_t         l = strlen(name);
    if (p == NULL || tdDisk[0].size < 512)
        return false;
    for (int i = 0; i < 128; i++)
    {
        uint32_t s = (uint32_t)(p[256 + 2 * i] << 8 | p[257 + 2 * i]);
        if (s == 0 || (s + 1) * 256 > tdDisk[0].size)
            return false;
        if (memcmp(p + s * 256, name, l) == 0 && (l == 10 || p[s * 256 + l] == ' '))
            return true;
    }
    return false;
}

// The controller's ROM: disk.bin, or MAME's two halves. near: as the console's ROMs are looked for.
static TD_SLOW void tdStart(t_Z80CPU *cpu, const char *near)
{
    uint8_t *to = TD_AT(cpu);
    memset(tdDisk, 0, sizeof(tdDisk));
    memset(tdHeads, 0, sizeof(tdHeads));
    tdUnsaved = false;
    tdRom     = NULL;
    if (nfwBanks * MEMORY_PAGE_SIZE < (uint32_t)(to - nfwPsram.RAM) + TD_MAX)
        return;
    if ((tiReadUp(near, NabuMenu_StartDir(), "disk.bin", to, 0x2001) == 0x2000 ||
         (tiReadUp(near, NabuMenu_StartDir(), "fdc_dsr.u26", to, 0x1001) == 0x1000 &&
          tiReadUp(near, NabuMenu_StartDir(), "fdc_dsr.u27", to + 0x1000, 0x1001) == 0x1000)) && to[0] == 0xAA)
        tdRom = to;
    debugf("TI disk: controller %s\r\n", tdRom != NULL ? "there" : "not there");
}
