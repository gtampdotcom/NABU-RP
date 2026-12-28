// NabuZxDisk.inl - the Beta 128 disk interface with TR-DOS disks (.trd, .scl, .fdi), as many Spectrums in the East had it: its
// WD1793 and its port FF. The disk is in memory; it is always ready, and has no time of its own.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define BD_SIZE         (160 * 4096)                    // 80 tracks of 2 sides, 16 sectors of 256.
static uint8_t       *bdImg;                            // NULL: no disk.
static struct
{
    uint8_t  track, sector, data, status, sys, head;    // head: where it is.
    int8_t   dir;
    uint8_t  type;                                      // Of the last command: 1: status I.
    bool     intrq, drq, write, many, fmt, moves;       // moves: a command of the head's is not done before due.
    int64_t  due;
    uint16_t left, at;
    uint8_t *p, buf[6];
    uint8_t  turn, asked;                               // asked: how often, since the last byte.
} bd;
static uint32_t       bdReads;

typedef struct { char name[9]; uint8_t entry; } t_BdFile;
#define BD_FILES        64
static t_BdFile       bdFile[BD_FILES];                 // Its BASIC programs.
static int            bdFiles;
static bool           bdBoot;                           // One of them is "boot".

static void bdCatalogue(void)
{
    bdFiles = 0;
    bdBoot  = false;
    for (int i = 0; bdImg != NULL && i < 128 && bdFiles < BD_FILES; i++)
    {
        const uint8_t *e = bdImg + i * 16;
        if (e[0] == 0)
            break;
        if (e[0] == 1 || e[8] != 'B')
            continue;
        t_BdFile *f = &bdFile[bdFiles++];
        int       n = 8;
        for (int k = 0; k < 8; k++)
            f->name[k] = e[k] >= 32 && e[k] < 127 ? (char)e[k] : '.';
        while (n > 0 && f->name[n - 1] == ' ')
            n--;
        f->name[n] = 0;
        f->entry   = (uint8_t)i;
        if (memcmp(e, "boot    ", 8) == 0)              // The first in the list.
        {
            t_BdFile x = bdFile[0];
            bdFile[0] = *f;
            *f = x;
            bdBoot = true;
        }
    }
}

// The files into a disk's image at to (BD_SIZE). False: it is none.
static bool bdTrd(const uint8_t *p, uint32_t n, uint8_t *to)
{
    if (n < 0x900 || p[0x8E7] != 0x10)
        return false;
    n = n > BD_SIZE ? BD_SIZE : n;
    memmove(to, p, n);
    memset(to + n, 0, BD_SIZE - n);
    return true;
}
static bool bdScl(const uint8_t *p, uint32_t n, uint8_t *to)
{
    if (n < 9 || memcmp(p, "SINCLAIR", 8) != 0)
        return false;
    int      files = p[8] > 128 ? 128 : p[8];
    uint32_t from = 9u + p[8] * 14u, at = 16;           // at: in sectors.
    memset(to, 0, BD_SIZE);
    if (from > n)
        return false;
    for (int i = 0; i < files; i++)
    {
        uint8_t       *e = to + i * 16;
        const uint8_t *d = p + 9 + i * 14;
        uint32_t       size = d[13] * 256u;
        memcpy(e, d, 14);
        e[14] = at & 15;
        e[15] = (uint8_t)(at >> 4);
        if (from < n && at * 256 + size <= BD_SIZE)
            memcpy(to + at * 256, p + from, size < n - from ? size : n - from);
        from += size;
        at   += d[13];
    }
    uint8_t *s = to + 0x800;
    uint32_t left = at < 2560 ? 2560 - at : 0;
    s[0xE1] = at & 15;
    s[0xE2] = (uint8_t)(at >> 4);
    s[0xE3] = 0x16;
    s[0xE4] = (uint8_t)files;
    s[0xE5] = (uint8_t)left;
    s[0xE6] = (uint8_t)(left >> 8);
    s[0xE7] = 0x10;
    memset(s + 0xEA, ' ', 9);
    memcpy(s + 0xF5, "disk    ", 8);
    return true;
}
static bool bdFdi(const uint8_t *p, uint32_t n, uint8_t *to)
{
#define FD16(a) ((uint32_t)(p[a] | (p[(a) + 1] << 8)))
    if (n < 14 || memcmp(p, "FDI", 3) != 0)
        return false;
    uint32_t cyls = FD16(4), heads = FD16(6), data = FD16(10), h = 14 + FD16(12);
    memset(to, 0, BD_SIZE);
    for (uint32_t t = 0; t < cyls * heads && h + 7 <= n; t++)
    {
        uint32_t base = FD16(h) | (FD16(h + 2) << 16), k = p[h + 6];
        h += 7;
        for (; k > 0 && h + 7 <= n; k--, h += 7)
        {
            uint32_t from = data + base + FD16(h + 5), c = p[h], s = p[h + 2], where = ((c * 2 + (heads > 1 ? t % heads : 0)) * 16 + s - 1) * 256;
            if (p[h + 3] == 1 && s >= 1 && s <= 16 && where + 256 <= BD_SIZE && from + 256 <= n)
                memcpy(to + where, p + from, 256);
        }
    }
    return to[0x8E7] == 0x10;
#undef FD16
}

static void bdPower(void)
{
    memset(&bd, 0, sizeof(bd));
    bd.dir    = 1;
    bd.sector = 1;
    bd.type   = 1;
}

static bool bdHere(void) { return bdImg != NULL && (bd.sys & 3) == 0; }
static uint8_t *bdSector(int s)
{
    int t = bd.head * 2 + ((bd.sys & 0x10) ? 0 : 1);
    return bdHere() && s >= 1 && s <= 16 && t < 160 ? bdImg + (t * 16 + s - 1) * 256 : NULL;
}

static void bdDone(uint8_t status)
{
    bd.status = status;
    bd.drq    = false;
    bd.left   = 0;
    bd.intrq  = true;
}

static void bdNext(void)                                // The sector bd.sector, to read or to write.
{
    bd.p = bdSector(bd.sector);
    if (bd.p == NULL || bd.track != bd.head)
    {
        bdDone(0x10);                                   // Not found.
        return;
    }
    bdReads++;
    bd.at     = 0;
    bd.left   = 256;
    bd.drq    = true;
    bd.status = 1;
}

static void bdCommand(uint8_t c)
{
    uint8_t was = bd.head;
    bd.moves = false;
    if ((c & 0xF0) == 0xD0)
    {
        bd.drq  = false;
        bd.left = 0;
        bd.type = 1;
        bd.status = 0;
        bd.intrq  = (c & 8) != 0;
        return;
    }
    bd.intrq = bd.drq = bd.fmt = false;
    bd.asked = 0;
    if (c < 0x80)
    {
        bd.type   = 1;
        bd.status = 0;
        switch (c >> 5)
        {
            case 0:
                if (c & 0x10)                           // Seek.
                {
                    bd.head  = bd.data > 85 ? 85 : bd.data;
                    bd.dir   = bd.data >= bd.track ? 1 : -1;
                    bd.track = bd.data;
                }
                else
                {
                    bd.head = bd.track = 0;
                    bd.dir  = -1;
                }
                break;
            default:
                if ((c >> 5) >= 2)
                    bd.dir = (c >> 5) == 2 ? 1 : -1;
                if (bd.dir > 0 ? bd.head < 85 : bd.head > 0)
                    bd.head = (uint8_t)(bd.head + bd.dir);
                if (c & 0x10)
                    bd.track = (uint8_t)(bd.track + bd.dir);
                break;
        }
        bd.moves = true;                                // (Programs look at the status first, and then wait for the end.)
        bd.due   = zxTime() + 300 + abs(bd.head - was) * 200;
        return;
    }
    bd.type = 2;
    if (!bdHere())
    {
        bdDone(0x80);
        return;
    }
    if (c < 0xC0)
    {
        bd.write = (c & 0x20) != 0;
        bd.many  = (c & 0x10) != 0;
        bdNext();
        return;
    }
    bd.write = bd.many = false;
    if ((c & 0xF0) == 0xC0)                             // Read an address.
    {
        bd.turn   = (uint8_t)((bd.turn & 15) + 1);
        bd.buf[0] = bd.head;
        bd.buf[1] = 0;
        bd.buf[2] = bd.turn;
        bd.buf[3] = 1;
        bd.buf[4] = bd.buf[5] = 0;
        bd.p      = bd.buf;
        bd.at     = 0;
        bd.left   = 6;
        bd.drq    = true;
        bd.status = 1;
        return;
    }
    if ((c & 0xF0) == 0xF0)                             // Write a track: it is formatted; the sectors are there anyway.
    {
        bd.fmt    = bd.write = true;
        bd.left   = 6250;
        bd.drq    = true;
        bd.status = 1;
        return;
    }
    bdDone(0x10);
}

static uint8_t bdIn(uint8_t port)
{
    if (bd.moves && zxTime() >= bd.due)
    {
        bd.moves = false;
        bd.intrq = true;
    }
    // Nobody brings or takes the byte: the chip gives up. TR-DOS itself needs that: its seek with a B of its own can be a "write a track".
    if (bd.drq && ((port & 0x80) || (port & 0x60) == 0) && ++bd.asked > 100)
        bdDone(4);
    if (port & 0x80)
        return (uint8_t)((bd.intrq ? 0x80 : 0) | (bd.drq ? 0x40 : 0) | 0x3F);
    switch ((port >> 5) & 3)
    {
        case 0:
            bd.intrq = false;
            if (bd.type == 1)
                return (uint8_t)((bdHere() ? 0 : 0x80) | (bd.moves ? 1 : 0) | 0x20 | (bd.head == 0 ? 4 : 0) | (bdHere() && (++bd.turn & 15) == 0 ? 2 : 0));
            return (uint8_t)(bd.status | (bd.drq ? 2 : 0));
        case 1: return bd.track;
        case 2: return bd.sector;
        default:
            bd.asked = 0;
            if (bd.drq && !bd.write)
            {
                bd.data = bd.p[bd.at++];
                if (--bd.left == 0)
                {
                    if (bd.many && bd.sector < 16)
                    {
                        bd.sector++;
                        bdNext();
                    }
                    else
                    {
                        if (bd.many)
                            bd.sector++;
                        bdDone(bd.many ? 0x10 : 0);
                    }
                }
            }
            return bd.data;
    }
}

static void bdOut(uint8_t port, uint8_t v)
{
    if (port & 0x80)
    {
        if (!(v & 4) && (bd.sys & 4))
            bdPower();
        bd.sys = v;
        return;
    }
    switch ((port >> 5) & 3)
    {
        case 0: bdCommand(v); break;
        case 1: bd.track = v; break;
        case 2: bd.sector = v; break;
        default:
            bd.data  = v;
            bd.asked = 0;
            if (bd.drq && bd.write)
            {
                if (!bd.fmt)
                    bd.p[bd.at++] = v;
                if (--bd.left == 0)
                {
                    if (bd.many && bd.sector < 16)
                    {
                        bd.sector++;
                        bdNext();
                    }
                    else
                        bdDone(0);
                }
            }
            break;
    }
}
