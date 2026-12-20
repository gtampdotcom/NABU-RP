/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSci.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Sierra's SCI0 (EGA) and SCI1 (VGA) interpreter, for games such as Astro Chicken
//                  and Space Quest 1 VGA
//
//                  The formats and the drawing rules follow ScummVM's SCI engine (GPLv2 or later, by the
//                  ScummVM team), which is how they are known; the code is written for this machine.
//
//                  The resources stay on the SD card: sciHostRead() reads a piece of RESOURCE.MAP or a
//                  RESOURCE.00n, and what is unpacked is kept in a cache. The three screens (visual,
//                  priority, control) are 320x200 bytes each, given by the includer.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#include <ctype.h>
#include <math.h>

#ifndef SCI_BIG
#define SCI_BIG                                     // Big scratch tables: may be in slower memory.
#endif
#ifndef SCI_HOT
#define SCI_HOT
#endif

// From the includer.
static int sciHostRead(int vol, uint32_t at, void *buf, uint32_t len);     // vol -1: RESOURCE.MAP. Bytes read.
#define SCI_VOL_MSG     100                         // RESOURCE.MSG (SCI1.1's messages); vol -2: MESSAGE.MAP.
#define SCI_VOL_PATCH   0x1000                      // + a patch's place in sciPat: a file NNN.EXT.
static int sciHostDir(uint32_t start, char *buf, int len);              // The folder's listing ("size name" lines).
static void sciHostLog(const char *text);
// The game's own files (saved games, settings), by name in the game's folder. mode 0: read,
// 1: create (or empty) to write, 2: read and write an existing one. A handle >= 0, or -1.
static int     sciHostOpen(const char *name, int mode);
static int     sciHostFRead(int h, void *buf, uint32_t n);
static int     sciHostFWrite(int h, const void *buf, uint32_t n);
static int32_t sciHostFSeek(int h, int32_t off, int whence);          // whence as SEEK_SET/CUR/END
static void    sciHostFClose(int h);
static bool    sciHostFDelete(const char *name);
static void    sciHostPsg(int reg, int value);                       // The AY's register (cached by the host).
static void    sciHostPcm(const uint8_t *pcm, uint32_t len, uint32_t rate);  // 8-bit unsigned samples; NULL: stop.

#define SCI_W           320
#define SCI_H           200
#define SCI_WHITE       sciWhite
static int       sciWhite = 255;                    // 15 in an SCI0 game.
static uint8_t   sciVer = 1;                        // 0: SCI0 (EGA), 1: SCI1 (VGA).
static uint8_t   sciEgaPalNo;                       // SCI0: which of a picture's four palettes.

enum { SR_VIEW, SR_PIC, SR_SCRIPT, SR_TEXT, SR_SOUND, SR_MEMORY, SR_VOCAB, SR_FONT, SR_CURSOR, SR_PATCH,
       SR_MESSAGE = 15, SR_HEAP = 17, SR_TYPES = 18 };
static bool      sciV11;                            // SCI1.1: scripts with a heap apart (KQ6, SQ5, QfG3).

// The screens and the palette.
static uint8_t  *sciVis, *sciPri, *sciCtl;          // SCI_W x SCI_H each
static uint8_t   sciPal[256][3];
static bool      sciPalUsed[256];
static bool      sciPalNew;
static uint8_t   sciPalFlag[256];                   // The used flags of the system palette.
static uint16_t  sciPalStamp;                       // Bumped on each merge.
static uint8_t   sciBand[SCI_H];                    // The priority of each line.

// ---------------------------------------------------------------------------
// Resources
// ---------------------------------------------------------------------------
#define SCI_MAP_MAX     16384
#define SCI_CACHE_MAX   48
static SCI_BIG uint8_t sciMap[SCI_MAP_MAX];
static uint16_t  sciMapType[SR_TYPES + 1];          // Where each type starts in sciMap, 0: none.
static uint16_t  sciMapEnd[SR_TYPES];
static uint8_t  *sciPool;                           // The cache's memory, from the includer.
static uint32_t  sciPoolSize, sciPoolUsed;
typedef struct { uint8_t type, locked; uint16_t num; uint32_t len, used; uint8_t *p; } t_SciRes;
static t_SciRes  sciRes[SCI_CACHE_MAX];
static int       sciResCount;
static uint32_t  sciClock;
static uint8_t  *sciScratch;                        // 2 x 64K, for unpacking, from the includer.
static const char *sciErr;

static SCI_HOT uint16_t sciLe16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static SCI_HOT uint32_t sciLe32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static SCI_HOT void     sciPut16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static int sciMapLen;
static int sciMapEnt = 6, sciMsgEnt = 6;            // An entry's bytes: 6, or 5 in most SCI1.1 maps.
static int sciMsgAt = -1, sciMsgEnd;                 // MESSAGE.MAP's type 15 entries, after RESOURCE.MAP in sciMap.
static bool sciMap0;                                // The map is SCI0's: 6 bytes an entry, no types in front.
static int  sciVolShift = 26;                       // Where the volume is in an SCI0 map's offset: 26 or 28.
static int  sciPack1 = -1;                          // Packings numbered as SCI1's: 1 Huffman, 2 LZW1. -1: not known.

// An SCI0 map's entry: is there a resource of this id where it says, with this volume shift?
static SCI_HOT bool sciMapTry(int p, int shift)
{
    uint32_t o = sciLe32(sciMap + p + 2);
    uint8_t  h[2];
    return sciHostRead((int)(o >> shift), o & ((1u << shift) - 1), h, 2) == 2 && sciLe16(h) == sciLe16(sciMap + p);
}

static SCI_HOT bool sciMapLoad(void)
{
    int n = sciHostRead(-1, 0, sciMap, SCI_MAP_MAX);
    memset(sciMapType, 0, sizeof(sciMapType));
    if (n < 6)
        return false;
    sciMapLen = n;
    // SCI0: entries of 6 bytes (type << 11 | number, volume << 26 | offset), the last all FF. Early SCI1 games
    // (LSL1 VGA, SQ4, KQ5, Jones) have one too: they are VGA when there is a palette (type 11). The volume is
    // in the top 6 bits, or 4 (LSL1 VGA): the one that finds the resources.
    sciVer = 1;
    sciMap0 = false;
    sciPack1 = -1;
    if (n % 6 == 0 && n < SCI_MAP_MAX && sciLe32(sciMap + n - 4) == 0xFFFFFFFF && sciLe16(sciMap + n - 6) == 0xFFFF)
    {
        sciMap0 = true;
        sciVer  = 0;
        for (int p = 0; p + 6 <= n - 6; p += 6)
            if ((sciLe16(sciMap + p) >> 11) == 11)
                sciVer = 1;
        sciWhite = sciVer ? 255 : 15;
        int hit[2] = { 0, 0 };
        for (int p = 0, k = 0; p + 6 <= n - 6 && k < 8; p += 6 * 7, k++)
        {
            hit[0] += sciMapTry(p, 26);
            hit[1] += sciMapTry(p, 28);
        }
        sciVolShift = hit[1] > hit[0] ? 28 : 26;
        return true;
    }
    sciWhite = 255;
    sciPack1 = 1;
    int i = 0, last = -1;
    bool five = true;
    while (i + 3 <= n && sciMap[i] != 0xFF)
    {
        int t = sciMap[i] & 0x7F;
        if (last >= 0)
            sciMapEnd[last] = sciLe16(sciMap + i + 1);
        last = -1;
        if (t < SR_TYPES)
        {
            sciMapType[t] = sciLe16(sciMap + i + 1);
            last = t;
        }
        i += 3;
    }
    if (last >= 0 && i + 3 <= n)
        sciMapEnd[last] = sciLe16(sciMap + i + 1);
    // SCI1.1 has heaps (type 17). Most of its maps have entries of 5 bytes (number, offset / 2 in 3 bytes):
    // the sizes of the types' parts say which.
    sciV11 = sciMapType[SR_HEAP] != 0;
    for (int t = 0; t < SR_TYPES; t++)
        if (sciMapType[t] && (sciMapEnd[t] - sciMapType[t]) % 5)
            five = false;
    sciMapEnt = sciV11 && five ? 5 : 6;
    sciMsgAt = -1;
    if (sciV11)                                     // MESSAGE.MAP: its messages are in RESOURCE.MSG.
    {
        int at = (n + 1) & ~1, m = sciHostRead(-2, 0, sciMap + at, (uint32_t)(SCI_MAP_MAX - at));
        int mt = -1, me = -1, prev = -1;
        bool f5 = true;
        for (int j = 0; m > 3 && j + 3 <= m; j += 3)
        {
            int t = sciMap[at + j], o = sciLe16(sciMap + at + j + 1);
            if (prev == SR_MESSAGE)
                me = o;
            if (t == 0xFF)
                break;
            prev = t & 0x7F;
            if (prev == SR_MESSAGE)
                mt = o;
        }
        if (mt >= 0 && me > mt && at + me <= SCI_MAP_MAX)
        {
            f5 = (me - mt) % 5 == 0;
            sciMsgAt  = at + mt;
            sciMsgEnd = at + me;
            sciMsgEnt = f5 ? 5 : 6;
        }
    }
    return last >= 0 || sciMapType[SR_SCRIPT];
}

// Patch files (NNN.EXT, SCI1.1): found in the folder at the start; they come before the volumes.
#define SCI_PATS        320
typedef struct { uint16_t num; uint8_t type, skip; uint32_t size; } t_SciPat;
static SCI_BIG t_SciPat sciPat[SCI_PATS];
static int       sciPatN;
static const char sciPatExt[SR_TYPES][4] = { "V56", "P56", "SCR", "TEX", "SND", "", "VOC", "FON", "CUR", "PAT", "BIT", "PAL",
                                             "CDA", "AUD", "SYN", "MSG", "MAP", "HEP" };

static void sciPatScan(void)
{
    static SCI_BIG char dir[4096];
    sciPatN = 0;
    if (!sciV11)
        return;
    for (uint32_t start = 0; sciPatN < SCI_PATS; )
    {
        static char first[24];
        int n = sciHostDir(start, dir, (int)sizeof(dir) - 1), lines = 0;
        if (n <= 0)
            break;
        dir[n] = 0;
        if (start && strncmp(first, dir, sizeof(first) - 1) == 0)
            break;                                  // An ESP32 without paging sends the first page again.
        snprintf(first, sizeof(first), "%s", dir);
        for (char *p = dir, *nl; *p && (nl = strchr(p, '\n')) != NULL; p = nl + 1)
        {
            *nl = 0;
            lines++;
            char *line = p, *name;
            while (*line == ' ')
                line++;
            uint32_t size = (uint32_t)strtoul(line, &name, 10);
            if (name == line || *name != ' ')
                continue;
            name++;
            char *dot = strchr(name, '.'), *e;
            if (dot == NULL || dot == name || strlen(dot) < 4)
                continue;
            unsigned long num = strtoul(name, &e, 10);
            if (e != dot || num > 65535 || size < 2)
                continue;
            for (int t = 0; t < SR_TYPES; t++)
                if (sciPatExt[t][0] && strncasecmp(dot + 1, sciPatExt[t], 3) == 0 && (dot[4] == 0 || dot[4] == '\r') && sciPatN < SCI_PATS)
                {
                    // Its header: the type, then how much more; SCI1.1's views, pictures and palettes say it at 3,
                    // after more of their own (as ScummVM's processPatch).
                    uint8_t h[4];
                    sciPat[sciPatN].num = (uint16_t)num; sciPat[sciPatN].type = (uint8_t)t; sciPat[sciPatN].size = size;
                    sciPat[sciPatN].skip = 0;
                    if (t != 13 && sciHostRead(SCI_VOL_PATCH + sciPatN, 0, h, 4) == 4 && (h[0] & 0x7F) == t)
                    {
                        int k = t == SR_VIEW || t == SR_PIC ? 2 + h[3] + 24 : t == 11 ? 2 + h[3] + 2 : 2 + h[1];
                        sciPat[sciPatN].skip = (uint8_t)(k > 255 ? 255 : k);
                    }
                    sciPatN++;
                }
        }
        if (lines == 0)
            break;
        start += (uint32_t)lines;
    }
    char msg[40];
    snprintf(msg, sizeof(msg), "patch files %d", sciPatN);
    sciHostLog(msg);
}

static int sciPatFind(int type, int num)
{
    for (int i = sciPatN - 1; i >= 0; i--)
        if (sciPat[i].type == type && sciPat[i].num == num)
            return i;
    return -1;
}

// DCL (PKWARE's implode), as SCI1.1 packs: bits from the low end; 0 a byte (or in mode 1 a Huffman code
// for one), 1 a copy: its length and how far back, both Huffman codes and bits. As ScummVM's dcl.cpp.
#include "NabuSciD.inl"
typedef struct { const uint8_t *src; uint32_t len, at, bits; int n; } t_SciBits;

static uint32_t sciDclGet(t_SciBits *b, int n)
{
    while (b->n < n)
    {
        b->bits |= (uint32_t)(b->at < b->len ? b->src[b->at] : 0) << b->n;
        b->at++;
        b->n += 8;
    }
    uint32_t v = b->bits & ((1u << n) - 1);
    b->bits >>= n;
    b->n -= n;
    return v;
}

static int sciDclTree(t_SciBits *b, const uint16_t (*t)[2])
{
    int pos = 0;
    for (int k = 0; k < 64 && t[pos][0] != 0xFFFF; k++)
        pos = sciDclGet(b, 1) ? t[pos][1] : t[pos][0];
    return t[pos][1];
}

static uint32_t sciDcl(const uint8_t *src, uint32_t srcLen, uint8_t *dst, uint32_t dstLen)
{
    t_SciBits b = { src, srcLen, 0, 0, 0 };
    int mode = (int)sciDclGet(&b, 8), dt = (int)sciDclGet(&b, 8);
    uint32_t out = 0;
    if (mode > 1 || dt < 4 || dt > 6)
        return 0;
    while (out < dstLen && b.at <= srcLen + 4)
    {
        if (sciDclGet(&b, 1))
        {
            int v = sciDclTree(&b, sciDclLen);
            uint32_t ln = v < 8 ? (uint32_t)v + 2 : 8u + (1u << (v - 7)) + sciDclGet(&b, v - 7);
            if (ln == 519)
                break;
            v = sciDclTree(&b, sciDclDist);
            uint32_t off = (ln == 2 ? ((uint32_t)v << 2) | sciDclGet(&b, 2) : ((uint32_t)v << dt) | sciDclGet(&b, dt)) + 1;
            if (off > out || ln > dstLen - out)
                return 0;
            for (; ln; ln--, out++)
                dst[out] = dst[out - off];
        }
        else
            dst[out++] = (uint8_t)(mode ? sciDclTree(&b, sciDclAscii) : (int)sciDclGet(&b, 8));
    }
    return out;
}

static SCI_HOT bool sciFind(int type, int num, int *vol, uint32_t *at)
{
    if (sciMap0)
    {
        uint16_t id = (uint16_t)((type << 11) | num);
        for (int p = 0; p + 6 <= sciMapLen; p += 6)
        {
            if (sciLe16(sciMap + p) == id && sciLe32(sciMap + p + 2) != 0xFFFFFFFF)
            {
                uint32_t o = sciLe32(sciMap + p + 2);
                *vol = (int)(o >> sciVolShift);
                *at  = o & ((1u << sciVolShift) - 1);
                return true;
            }
        }
        return false;
    }
    if (type >= SR_TYPES)
        return false;
    bool found = false;
    for (int k = 0; k < 2 && !found; k++)
    {
        int from = sciMapType[type], to = sciMapEnd[type], e = sciMapEnt;
        if (k == 1)                                 // then MESSAGE.MAP's
        {
            if (type != SR_MESSAGE || sciMsgAt < 0)
                break;
            from = sciMsgAt; to = sciMsgEnd; e = sciMsgEnt;
        }
        if (from == 0)
            continue;
        for (int p = from; p + e <= to; p += e)     // The last of a number is the one (SCI1.1).
        {
            if (sciLe16(sciMap + p) != num)
                continue;
            if (e == 5)
            {
                *vol = k ? SCI_VOL_MSG : 0;
                *at  = (uint32_t)(sciMap[p + 2] | (sciMap[p + 3] << 8) | (sciMap[p + 4] << 16)) << 1;
            }
            else
            {
                uint32_t o = sciLe32(sciMap + p + 2);
                *vol = k ? SCI_VOL_MSG : (int)(o >> 28);
                *at  = o & 0x0FFFFFFF;
            }
            found = true;
            if (!sciV11)
                break;
        }
    }
    return found;
}

// LZW. SCI1's: MSB first, the code grows one code early. SCI0's (lsb): LSB first, on time.
static SCI_HOT uint32_t sciLzw(const uint8_t *src, uint32_t srcLen, uint8_t *dst, uint32_t dstLen, bool lsb)
{
    static SCI_BIG uint16_t off[4096], len[4096];
    uint32_t bits = 0, in = 0, out = 0;
    int      nbits = 0, width = 9, size = 258, early = lsb ? 0 : 1, limit = 512 - early;

    for (;;)
    {
        int code;
        while (nbits <= 24)
        {
            uint32_t b = in < srcLen ? src[in] : 0;
            bits |= lsb ? b << nbits : b << (24 - nbits);
            in++;
            nbits += 8;
        }
        if (lsb)
        {
            code = (int)(bits & ((1u << width) - 1));
            bits >>= width;
        }
        else
        {
            code = (int)(bits >> (32 - width));
            bits <<= width;
        }
        nbits -= width;
        if (code >= size || code == 257 || in > srcLen + 4)
            break;
        if (code == 256)
        {
            width = 9; size = 258; limit = 512 - early;
            continue;
        }
        uint32_t start = out;
        if (code < 256)
        {
            if (out < dstLen)
                dst[out++] = (uint8_t)code;
        }
        else
        {
            for (int i = 0; i < len[code] && out < dstLen; i++)
                dst[out] = dst[off[code] + i], out++;
        }
        if (out >= dstLen)
            break;
        if (size >= 4096)
            continue;
        if (size == limit && width < 12)
        {
            width++;
            limit = (1 << width) - early;
        }
        off[size] = (uint16_t)start;
        len[size] = (uint16_t)(out - start + 1);
        size++;
    }
    return out;
}

// A cel kept as RLE codes and pixels apart, back as one stream.
static SCI_HOT void sciRle(const uint8_t **rle, const uint8_t **pix, uint8_t *dst, int size)
{
    const uint8_t *r = *rle, *p = *pix;
    int pos = 0;
    while (pos < size)
    {
        uint8_t b = *r++;
        *dst++ = b;
        pos++;
        if ((b & 0xC0) <= 0x40)
        {
            memcpy(dst, p, b);
            p += b; dst += b; pos += b;
        }
        else if ((b & 0xC0) == 0x80)
        {
            *dst++ = *p++;
            pos++;
        }
    }
    *rle = r;
    *pix = p;
}

static SCI_HOT void sciRleSkip(const uint8_t **rle, int size)
{
    const uint8_t *r = *rle;
    int pos = 0;
    while (pos < size)
    {
        uint8_t b = *r++;
        pos++;
        if ((b & 0xC0) <= 0x40)
            pos += b;
        else if ((b & 0xC0) == 0x80)
            pos++;
    }
    *rle = r;
}

static SCI_HOT uint32_t sciHuffBits(const uint8_t *src, uint32_t len, uint32_t *in, uint32_t *bits, int *nbits, int n)
{
    if (*nbits < n)
        while (*nbits <= 24)
        {
            *bits |= (uint32_t)(*in < len ? src[*in] : 0) << (24 - *nbits);
            (*in)++;
            *nbits += 8;
        }
    uint32_t r = *bits >> (32 - n);
    *bits <<= n;
    *nbits -= n;
    return r;
}

// SCI0's Huffman: a tree of nodes (value, two 4-bit steps), MSB first.
static SCI_HOT uint32_t sciHuff(const uint8_t *src, uint32_t srcLen, uint8_t *dst, uint32_t dstLen)
{
    if (srcLen < 2)
        return 0;
    int            nodes = src[0];
    uint16_t       term = (uint16_t)(src[1] | 0x100);
    const uint8_t *tree = src + 2;
    uint32_t       in = 2u + 2u * nodes, out = 0, bits = 0;
    int            nbits = 0;
#define SCI_HBIT(n)  (sciHuffBits(src, srcLen, &in, &bits, &nbits, (n)))
    while (out < dstLen && in <= srcLen + 4)
    {
        const uint8_t *node = tree;
        uint16_t       c;
        for (;;)
        {
            if (node[1] == 0)
            {
                c = (uint16_t)(node[0] | (node[1] << 8));
                break;
            }
            int next;
            if (SCI_HBIT(1))
            {
                next = node[1] & 0x0F;
                if (next == 0)
                {
                    c = (uint16_t)(SCI_HBIT(8) | 0x100);
                    break;
                }
            }
            else
                next = node[1] >> 4;
            node += next << 1;
        }
        if (c == term)
            break;
        dst[out++] = (uint8_t)c;
    }
#undef SCI_HBIT
    return out;
}

// An SCI0 view as an SCI1 one: the same but for the cels, whose header is a byte shorter and whose pixels are
// bytes of run << 4 | colour. Into dst (max bytes); its size, 0 if it does not fit.
static SCI_HOT uint32_t sciUnView0(const uint8_t *src, uint32_t len, uint8_t *dst, uint32_t max)
{
    int loops = src[0];
    uint32_t w = 8u + 2u * loops;
    if (len < w || w > max)
        return 0;
    memcpy(dst, src, 8);
    dst[1] = 0;
    for (int l = 0; l < loops; l++)
    {
        uint16_t from = sciLe16(src + 8 + 2 * l);
        // A loop that another uses too (mirrors): its place once.
        int same = -1;
        for (int k = 0; k < l; k++)
            if (sciLe16(src + 8 + 2 * k) == from)
                same = k;
        if (same >= 0)
        {
            memcpy(dst + 8 + 2 * l, dst + 8 + 2 * same, 2);
            continue;
        }
        if (from + 4u > len)
            return 0;
        int n = sciLe16(src + from);
        uint32_t loopAt = w;
        if (w + 4u + 2u * n > max)
            return 0;
        sciPut16(dst + 8 + 2 * l, (uint16_t)loopAt);
        sciPut16(dst + w, (uint16_t)n);
        sciPut16(dst + w + 2, 0);
        w += 4u + 2u * n;
        for (int c = 0; c < n; c++)
        {
            uint16_t at = sciLe16(src + from + 4 + 2 * c);
            if (at + 7u > len || w + 8u > max)
                return 0;
            sciPut16(dst + loopAt + 4 + 2 * c, (uint16_t)w);
            memcpy(dst + w, src + at, 7);
            dst[w + 7] = 0;
            int cw = sciLe16(src + at), ch = sciLe16(src + at + 2);
            w += 8;
            const uint8_t *r = src + at + 7;
            int px = 0, total = cw * ch;
            while (px < total && r < src + len)
            {
                int run = *r >> 4, col = *r & 15;
                r++;
                if (run == 0)
                    continue;
                if (w + 2 > max)
                    return 0;
                dst[w++] = (uint8_t)(0x80 | run);
                dst[w++] = (uint8_t)col;
                px += run;
            }
        }
    }
    if (w > 0xFFFF)
        return 0;
    return w;
}

static SCI_HOT void sciUnView(const uint8_t *src, uint8_t *dst)
{
    const uint8_t *s = src + 2, *celLen = src + sciLe16(src) + 2;
    uint8_t  loops = *s++, headers = *s++;
    uint16_t mirror = sciLe16(s), version = sciLe16(s + 2), palAt = sciLe16(s + 4);
    int      cels = sciLe16(s + 6);
    s += 8;
    const uint8_t *celCount = s;
    s += headers;
    const uint8_t *rle = celLen + 2 * cels, *pix = rle;
    for (int i = 0; i < cels; i++)
        sciRleSkip(&pix, sciLe16(celLen + 2 * i));
    uint8_t *w = dst;
    *w++ = loops; *w++ = 0x80;
    sciPut16(w, mirror); sciPut16(w + 2, version); sciPut16(w + 4, palAt); w += 6;
    uint8_t *loopAt = w;
    w += 2 * loops;
    int li = 0, ci = 0;
    for (int l = 0; l < loops; l++, loopAt += 2)
    {
        if (mirror & (1 << l))
        {
            memcpy(loopAt, loopAt - 2, 2);
            continue;
        }
        sciPut16(loopAt, (uint16_t)(w - dst));
        int n = celCount[li++];
        *w++ = (uint8_t)n; w[0] = w[1] = w[2] = 0; w += 3;
        int at = (int)(w - dst) + 2 * n;
        for (int c = 0; c < n; c++)
        {
            sciPut16(w, (uint16_t)at); w += 2;
            at += 8 + sciLe16(celLen + 2 * (ci + c));
        }
        for (int c = 0; c < n; c++)
        {
            memcpy(w, s, 7); s += 7; w += 7; *w++ = 0;
            int size = sciLe16(celLen + 2 * (ci + c));
            sciRle(&rle, &pix, w, size);
            w += size;
        }
        ci += n;
    }
    if (palAt)
    {
        *w++ = 'P'; *w++ = 'A'; *w++ = 'L';
        for (int i = 0; i < 256; i++)
            *w++ = (uint8_t)i;
        memcpy(w, s - 4, 4 + 1024);
    }
}

static SCI_HOT void sciUnPic(const uint8_t *src, uint8_t *dst, int size)
{
    const uint8_t *s = src;
    uint8_t *w = dst;
    *w++ = 0xFE; *w++ = 0x02;
    for (int i = 0; i < 256; i++)
        *w++ = (uint8_t)i;
    memset(w, 0, 4); w += 4;
    uint16_t celSize = sciLe16(s), opAt = sciLe16(s + 2), pixSize = sciLe16(s + 4);
    s += 6;
    const uint8_t *head = s;
    s += 7;
    memcpy(w, s, 1024); s += 1024; w += 1024;
    if (opAt != 1286)
    {
        memcpy(w, s, opAt - 1286u);
        s += opAt - 1286; w += opAt - 1286;
    }
    int post = opAt + 15 + celSize;
    if (size != post)
    {
        memcpy(dst + post, s, (size_t)(size - post));
        s += size - post;
    }
    *w++ = 0xFE; *w++ = 0x01;
    w[0] = w[1] = w[2] = 0; w += 3;
    sciPut16(w, (uint16_t)(8 + celSize)); w += 2;
    memcpy(w, head, 7); w += 7; *w++ = 0;
    const uint8_t *rle = s + pixSize;
    sciRle(&rle, &s, w, celSize);
}

// SCI1.1's cels keep the run codes and the colours apart (rp, lp; lp 0: together, rp 0: no runs): as one
// stream, as SCI1's, at d + w. The new w, 0 when it does not fit.
static uint32_t sciRle11(const uint8_t *s, uint32_t len, uint32_t rp, uint32_t lp, uint32_t total, uint8_t *d, uint32_t w, uint32_t max)
{
    uint32_t px = 0;
    if (rp == 0)                                    // Not packed: copy runs of up to 127.
    {
        while (px < total)
        {
            uint32_t n = total - px > 127 ? 127 : total - px;
            if (lp + n > len || w + 1 + n > max)
                return 0;
            d[w++] = (uint8_t)(n >= 64 ? 0x40 | (n - 64) : n);
            memcpy(d + w, s + lp, n);
            w += n; lp += n; px += n;
        }
        return w;
    }
    while (px < total)
    {
        if (rp >= len || w + 2 > max)
            return 0;
        uint8_t b = s[rp++];
        uint32_t run = b & 0x3F, mode = b & 0xC0;
        if (mode == 0x40)
            run += 64;
        d[w++] = b;
        if (mode == 0 || mode == 0x40)
        {
            uint32_t *q = lp ? &lp : &rp;
            if (*q + run > len || w + run > max)
                return 0;
            memcpy(d + w, s + *q, run);
            w += run; *q += run;
        }
        else if (mode == 0x80)
        {
            uint32_t *q = lp ? &lp : &rp;
            if (*q >= len)
                return 0;
            d[w++] = s[(*q)++];
        }
        px += run;
    }
    return w;
}

// An SCI1.1 view as an SCI1 one: loops of a size, each with its cels' place; a mirrored loop names the loop it
// shows. Its palette goes after the cels.
static uint32_t sciUnView11(const uint8_t *s, uint32_t len, uint8_t *d, uint32_t max)
{
    if (len < 16)
        return 0;
    uint32_t hs = sciLe16(s) + 2u, pal = sciLe32(s + 8), ls = s[12], cs = s[13];
    int      loops = s[2];
    uint32_t w = 8u + 2u * loops;
    if (loops == 0 || ls < 16 || cs < 32 || hs + (uint32_t)loops * ls > len || w > max)
        return 0;
    memset(d, 0, w);
    d[0] = (uint8_t)loops;
    d[1] = 0x80;
    uint16_t mirror = 0;
    int      root[256];
    for (int l = 0; l < loops; l++)
    {
        const uint8_t *L = s + hs + l * ls;
        int r = l;
        for (int k = 0; k < loops && L[0] != 255; k++)
        {
            r = L[0];
            if (r >= loops)
                return 0;
            L = s + hs + r * ls;
        }
        root[l] = r;
        if (r != l)
        {
            if (l < 16)
                mirror |= (uint16_t)(1u << l);
            continue;
        }
        uint32_t n = L[2], cd = sciLe32(L + 12), loopAt = w;
        if (w + 4 + 2 * n > max || cd + n * cs > len)
            return 0;
        sciPut16(d + 8 + 2 * l, (uint16_t)loopAt);
        sciPut16(d + w, (uint16_t)n);
        sciPut16(d + w + 2, 0);
        w += 4 + 2 * n;
        for (uint32_t c = 0; c < n; c++)
        {
            const uint8_t *C = s + cd + c * cs;
            int cw = sciLe16(C), ch = sciLe16(C + 2), dx = (int16_t)sciLe16(C + 4), dy = (int16_t)sciLe16(C + 6);
            if (dy < 0)
                dy += 255;                          // as Sierra's getCelRect
            if (w + 8 > max || w > 0xFFFF)
                return 0;
            sciPut16(d + loopAt + 4 + 2 * c, (uint16_t)w);
            sciPut16(d + w, (uint16_t)cw);
            sciPut16(d + w + 2, (uint16_t)ch);
            d[w + 4] = (uint8_t)(dx < -128 ? -128 : dx > 127 ? 127 : dx);
            d[w + 5] = (uint8_t)(dy > 255 ? 255 : dy);
            d[w + 6] = C[8];
            d[w + 7] = 0;
            w = sciRle11(s, len, sciLe32(C + 24), sciLe32(C + 28), (uint32_t)cw * (uint32_t)ch, d, w + 8, max);
            if (w == 0)
                return 0;
        }
    }
    for (int l = 0; l < loops; l++)
        if (root[l] != l)
            memcpy(d + 8 + 2 * l, d + 8 + 2 * root[l], 2);
    sciPut16(d + 2, mirror);
    if (pal && pal + 37 <= len)
    {
        uint32_t n = len - pal > 1100 ? 1100 : len - pal;
        if (w + n > max || w > 0xFFFF)
            return 0;
        sciPut16(d + 6, (uint16_t)w);
        memcpy(d + w, s + pal, n);
        w += n;
    }
    return w;
}

static bool sciPalFromData(const uint8_t *d, uint32_t len, uint8_t *buf);

// An SCI1.1 picture as an SCI1 one: its bands, its palette, its cel at 0, 0, then its lines and fills.
static uint32_t sciUnPic11(const uint8_t *s, uint32_t len, uint8_t *d, uint32_t max)
{
    if (len < 72 || max < 1400)
        return 0;
    uint32_t vec = sciLe32(s + 16), pal = sciLe32(s + 28), ch = sciLe32(s + 32), w = 0;
    d[w++] = 0xFE; d[w++] = 4;
    for (int b = 0; b < 14; b++)
        d[w++] = (uint8_t)sciLe16(s + 40 + 2 * b);
    if (pal && pal < len)
    {
        memset(d + w + 2, 0, 260);                   // A palette with no colours is left out (Pepper's 99).
        if (sciPalFromData(s + pal, len - pal, d + w + 262))
        {
            d[w] = 0xFE; d[w + 1] = 2;
            w += 262 + 1024;
        }
    }
    if (s[4] && ch + 32 <= len)
    {
        d[w++] = 0xFE; d[w++] = 1; d[w++] = 0; d[w++] = 0; d[w++] = 0;
        uint32_t sizeAt = w;
        int cw = sciLe16(s + ch), chh = sciLe16(s + ch + 2);
        if (w + 10 > max)
            return 0;
        w += 2;
        sciPut16(d + w, (uint16_t)cw);
        sciPut16(d + w + 2, (uint16_t)chh);
        d[w + 4] = d[w + 5] = 0;
        d[w + 6] = 255;
        d[w + 7] = 0;
        uint32_t e = sciRle11(s, len, sciLe32(s + ch + 24), sciLe32(s + ch + 28), (uint32_t)cw * (uint32_t)chh, d, w + 8, max);
        if (e == 0 || e - w > 0xFFFF)
            return 0;
        sciPut16(d + sizeAt, (uint16_t)(e - w));
        w = e;
    }
    if (vec && vec < len)
    {
        if (w + (len - vec) + 1 > max)
            return 0;
        memcpy(d + w, s + vec, len - vec);
        w += len - vec;
    }
    if (w + 1 > max)
        return 0;
    d[w++] = 0xFF;
    return w;
}

static uint8_t *sciAlloc(uint32_t len);

// A resource unpacked into from (size bytes): kept in the cache.
static uint8_t *sciKeep(int type, int num, const uint8_t *from, uint32_t size, uint32_t *len)
{
    uint8_t *q = sciAlloc(size);
    if (q == NULL)
    {
        sciErr = "out of memory";
        return NULL;
    }
    memcpy(q, from, size);
    t_SciRes *r = &sciRes[sciResCount++];
    r->type = (uint8_t)type; r->num = (uint16_t)num; r->len = size; r->p = q; r->locked = 0; r->used = ++sciClock;
    if (len)
        *len = size;
    return q;
}

// Room in the cache for len bytes: the oldest unlocked go, then it is packed down.
static SCI_HOT uint8_t *sciAlloc(uint32_t len)
{
    len = (len + 3) & ~3u;
    while (sciPoolUsed + len > sciPoolSize || sciResCount >= SCI_CACHE_MAX)
    {
        int old = -1;
        for (int i = 0; i < sciResCount; i++)
            if (!sciRes[i].locked && (old < 0 || sciRes[i].used < sciRes[old].used))
                old = i;
        if (old < 0)
            return NULL;
        sciRes[old] = sciRes[--sciResCount];
        // Pack: move each, in address order, down.
        uint32_t at = 0;
        for (;;)
        {
            int next = -1;
            for (int i = 0; i < sciResCount; i++)
                if ((uint32_t)(sciRes[i].p - sciPool) >= at && (next < 0 || sciRes[i].p < sciRes[next].p))
                    next = i;
            if (next < 0)
                break;
            uint32_t l = (sciRes[next].len + 3) & ~3u;
            if (sciRes[next].p != sciPool + at)
            {
                if (sciRes[next].locked)
                {
                    at = (uint32_t)(sciRes[next].p - sciPool) + l;
                    continue;
                }
                memmove(sciPool + at, sciRes[next].p, sciRes[next].len);
                sciRes[next].p = sciPool + at;
            }
            at += l;
        }
        sciPoolUsed = at;
    }
    uint8_t *p = sciPool + sciPoolUsed;
    sciPoolUsed += len;
    return p;
}

// A resource, unpacked, or NULL. It may move or go when another is loaded, unless locked.
static SCI_HOT uint8_t *sciLoad(int type, int num, uint32_t *len)
{
    for (int i = 0; i < sciResCount; i++)
    {
        if (sciRes[i].type == type && sciRes[i].num == num)
        {
            sciRes[i].used = ++sciClock;
            if (len)
                *len = sciRes[i].len;
            return sciRes[i].p;
        }
    }
    int      vol;
    uint32_t at;
    uint8_t  head[9];
    int      hl = sciMap0 ? 8 : 9;                      // SCI0's map: no type byte in front.
    uint32_t packed, size;
    int      method, pat = sciPatN ? sciPatFind(type, num) : -1;
    uint8_t *raw = sciScratch, *mid = sciScratch + 0x10000;
    if (pat >= 0 && sciPat[pat].size > sciPat[pat].skip && sciPat[pat].size - sciPat[pat].skip <= 0xFFFF)
    {
        vol    = SCI_VOL_PATCH + pat;
        at     = sciPat[pat].skip;
        hl     = 0;
        packed = size = sciPat[pat].size - sciPat[pat].skip;
        method = 0;
    }
    else
    {
        if (!sciFind(type, num, &vol, &at) || sciHostRead(vol, at, head, (uint32_t)hl) != hl)
            return NULL;
        packed = sciLe16(head + hl - 6) - (sciV11 ? 0u : 4u);    // SCI1.1's is the packed data's own size.
        size   = sciLe16(head + hl - 4);
        method = sciLe16(head + hl - 2);
    }
    if (packed > 0xFFFF || size == 0)
        return NULL;
    if (sciHostRead(vol, at + (uint32_t)hl, raw, packed) != (int)packed)
        return NULL;
    if (sciV11 && (type == SR_VIEW || type == SR_PIC) && (method == 0 || (method >= 18 && method <= 20)))
    {
        if (method == 0)
            memcpy(mid, raw, size);
        else if (sciDcl(raw, packed, mid, size) != size)
        {
            sciErr = "bad DCL";
            return NULL;
        }
        size = type == SR_VIEW ? sciUnView11(mid, size, raw, 0x10000) : sciUnPic11(mid, size, raw, 0x10000);
        if (size == 0)
        {
            sciErr = type == SR_VIEW ? "bad view" : "bad picture";
            return NULL;
        }
        return sciKeep(type, num, raw, size, len);
    }
    if (method >= 18 && method <= 20)               // SCI1.1's DCL: as it is, in its own formats.
    {
        uint8_t *p = sciAlloc(size);
        if (p == NULL)
        {
            sciErr = "out of memory";
            return NULL;
        }
        if (sciDcl(raw, packed, p, size) != size)
        {
            sciPoolUsed -= (size + 3) & ~3u;
            sciErr = "bad DCL";
            return NULL;
        }
        t_SciRes *r = &sciRes[sciResCount++];
        r->type = (uint8_t)type; r->num = (uint16_t)num; r->len = size; r->p = p; r->locked = 0; r->used = ++sciClock;
        if (len)
            *len = size;
        return p;
    }
    if (sciPack1 < 0)                               // The first: which numbering unpacks it all.
    {
        if (method >= 3)
            sciPack1 = 1;
        else if (method == 1)
            sciPack1 = sciLzw(raw, packed, mid, size, true) != size;
        else if (method == 2)
            sciPack1 = sciLzw(raw, packed, mid, size, false) == size;
    }
    if (sciPack1 && method == 1)                    // Huffman, either way unpacked in mid
        method = 2 + 0x100;
    else if (sciPack1 && method == 2)
        method = 2 + 0x200;                         // LZW1
    if (sciVer == 0)
    {
        // Unpacked into mid; a view is then made an SCI1 one, in raw.
        if (method == 0)
            memcpy(mid, raw, size);
        else if (method == 1)
            sciLzw(raw, packed, mid, size, true);
        else if (method == 2 || method == 0x102)
            sciHuff(raw, packed, mid, size);
        else if (method == 0x202)
            sciLzw(raw, packed, mid, size, false);
        else
        {
            sciErr = "unknown packing";
            return NULL;
        }
        const uint8_t *from = mid;
        if (type == SR_VIEW)
        {
            size = sciUnView0(mid, size, raw, 0x10000);
            if (size == 0)
            {
                sciErr = "bad view";
                return NULL;
            }
            from = raw;
        }
        uint8_t *q = sciAlloc(size);
        if (q == NULL)
        {
            sciErr = "out of memory";
            return NULL;
        }
        memcpy(q, from, size);
        t_SciRes *r = &sciRes[sciResCount++];
        r->type = (uint8_t)type; r->num = (uint16_t)num; r->len = size; r->p = q; r->locked = 0; r->used = ++sciClock;
        if (len)
            *len = size;
        return q;
    }
    uint8_t *p = sciAlloc(size);
    if (p == NULL)
    {
        sciErr = "out of memory";
        return NULL;
    }
    if (method == 0)
        memcpy(p, raw, size);
    else if (method == 2 || method == 0x202)
        sciLzw(raw, packed, p, size, false);
    else if (method == 0x102)
        sciHuff(raw, packed, p, size);
    else if (method == 3 || method == 4)
    {
        sciLzw(raw, packed, mid, size, false);
        if (method == 3)
            sciUnView(mid, p);
        else
            sciUnPic(mid, p, (int)size);
    }
    else
    {
        sciPoolUsed -= (size + 3) & ~3u;
        sciErr = "unknown packing";
        return NULL;
    }
    t_SciRes *r = &sciRes[sciResCount++];
    r->type = (uint8_t)type; r->num = (uint16_t)num; r->len = size; r->p = p; r->locked = 0; r->used = ++sciClock;
    if (len)
        *len = size;
    return p;
}

static SCI_HOT void sciLock(int type, int num, bool on)
{
    for (int i = 0; i < sciResCount; i++)
        if (sciRes[i].type == type && sciRes[i].num == num)
            sciRes[i].locked = on;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
#define SM_VIS          1
#define SM_PRI          2
#define SM_CTL          4

typedef struct { int16_t top, left, bottom, right; } t_SciRect;
static t_SciRect sciPicPort = { 10, 0, 200, 320 };   // The picture's place on the screen.

static SCI_HOT uint8_t sciMask(int color, int pri, int ctl)
{
    return (uint8_t)((color != 255 ? SM_VIS : 0) | (pri != 255 ? SM_PRI : 0) | (ctl != 255 ? SM_CTL : 0));
}

static SCI_HOT void sciPutPixel(int x, int y, uint8_t mask, int color, int pri, int ctl)
{
    int o = y * SCI_W + x;
    if (mask & SM_VIS) sciVis[o] = (uint8_t)color;
    if (mask & SM_PRI) sciPri[o] = (uint8_t)pri;
    if (mask & SM_CTL) sciCtl[o] = (uint8_t)ctl;
}

static SCI_HOT void sciLine(int left, int top, int right, int bottom, int color, int pri, int ctl)
{
    uint8_t mask = sciMask(color, pri, ctl);
    left   = left < 0 ? 0 : left > SCI_W - 1 ? SCI_W - 1 : left;
    right  = right < 0 ? 0 : right > SCI_W - 1 ? SCI_W - 1 : right;
    top    = top < 0 ? 0 : top > SCI_H - 1 ? SCI_H - 1 : top;
    bottom = bottom < 0 ? 0 : bottom > SCI_H - 1 ? SCI_H - 1 : bottom;
    if (top == bottom)
    {
        if (right < left) { int t = left; left = right; right = t; }
        for (int i = left; i <= right; i++)
            sciPutPixel(i, top, mask, color, pri, ctl);
        return;
    }
    if (left == right)
    {
        if (top > bottom) { int t = top; top = bottom; bottom = t; }
        for (int i = top; i <= bottom; i++)
            sciPutPixel(left, i, mask, color, pri, ctl);
        return;
    }
    int dy = bottom - top, dx = right - left;
    int sy = dy < 0 ? -1 : 1, sx = dx < 0 ? -1 : 1;
    dy = (dy < 0 ? -dy : dy) << 1;
    dx = (dx < 0 ? -dx : dx) << 1;
    sciPutPixel(left, top, mask, color, pri, ctl);
    sciPutPixel(right, bottom, mask, color, pri, ctl);
    if (dx > dy)
    {
        int f = dy - (dx >> 1);
        while (left != right)
        {
            if (f >= 0) { top += sy; f -= dx; }
            left += sx; f += dy;
            sciPutPixel(left, top, mask, color, pri, ctl);
        }
    }
    else
    {
        int f = dx - (dy >> 1);
        while (top != bottom)
        {
            if (f >= 0) { left += sx; f -= dy; }
            top += sy; f += dx;
            sciPutPixel(left, top, mask, color, pri, ctl);
        }
    }
}

// SCI0: a picture's pixel is two colours, dithered (low nibble, and the two nibbles xored): which one is seen.
static SCI_HOT int sciSeen(int x, int y)
{
    int c = sciVis[y * SCI_W + x];
    if (sciVer == 0)
        c = ((x ^ y) & 1) ? (c ^ (c >> 4)) & 15 : c & 15;
    return c;
}

static SCI_HOT bool sciFillMatch(int x, int y, uint8_t mask, int color, int pri, int ctl)
{
    int o = y * SCI_W + x;
    if (mask & SM_VIS) return sciSeen(x, y) == color;
    if (mask & SM_PRI) return sciPri[o] == pri;
    return sciCtl[o] == ctl;
}

static SCI_HOT void sciFill(int x, int y, int color, int pri, int ctl)
{
    static SCI_BIG int16_t stack[2048][2];
    int     sp = 0;
    uint8_t mask = sciMask(color, pri, ctl), match;
    int     px = x + sciPicPort.left, py = y + sciPicPort.top;
    if (px < 0 || px >= SCI_W || py < 0 || py >= SCI_H)
        return;
    int o = py * SCI_W + px;
    int sCol = sciSeen(px, py), sPri = sciPri[o], sCtl = sciCtl[o];

    if (mask & SM_VIS)
    {
        if (color == SCI_WHITE || sCol != SCI_WHITE)
            return;
    }
    else if (mask & SM_PRI)
    {
        if (pri == 0 || sPri != 0)
            return;
    }
    else if (mask & SM_CTL)
    {
        if (ctl == 0 || sCtl != 0)
            return;
    }
    if ((mask & SM_VIS) && sCol == color) mask &= ~SM_VIS;
    if ((mask & SM_PRI) && sPri == pri)   mask &= ~SM_PRI;
    if ((mask & SM_CTL) && sCtl == ctl)   mask &= ~SM_CTL;
    if (!mask)
        return;
    match = (mask & SM_VIS) ? SM_VIS : (mask & SM_PRI) ? SM_PRI : SM_CTL;
    int bl = sciPicPort.left, bt = sciPicPort.top, br = sciPicPort.right - 1, bb = sciPicPort.bottom - 1;
    stack[sp][0] = (int16_t)px; stack[sp][1] = (int16_t)py; sp++;
    while (sp)
    {
        sp--;
        px = stack[sp][0]; py = stack[sp][1];
        if (!sciFillMatch(px, py, match, sCol, sPri, sCtl))
            continue;
        sciPutPixel(px, py, mask, color, pri, ctl);
        int l = px, r = px;
        while (l > bl && sciFillMatch(l - 1, py, match, sCol, sPri, sCtl))
            sciPutPixel(--l, py, mask, color, pri, ctl);
        while (r < br && sciFillMatch(r + 1, py, match, sCol, sPri, sCtl))
            sciPutPixel(++r, py, mask, color, pri, ctl);
        bool a = false, b = false;
        for (; l <= r; l++)
        {
            if (py > bt && sciFillMatch(l, py - 1, match, sCol, sPri, sCtl))
            {
                if (!a && sp < 2048) { stack[sp][0] = (int16_t)l; stack[sp][1] = (int16_t)(py - 1); sp++; a = true; }
            }
            else
                a = false;
            if (py < bb && sciFillMatch(l, py + 1, match, sCol, sPri, sCtl))
            {
                if (!b && sp < 2048) { stack[sp][0] = (int16_t)l; stack[sp][1] = (int16_t)(py + 1); sp++; b = true; }
            }
            else
                b = false;
        }
    }
}

static uint8_t sciCircles[8][30] = {
    { 0x01 },
    { 0x72, 0x02 },
    { 0xCE, 0xF7, 0x7D, 0x0E },
    { 0x1C, 0x3E, 0x7F, 0x7F, 0x7F, 0x3E, 0x1C, 0x00 },
    { 0x38, 0xF8, 0xF3, 0xDF, 0x7F, 0xFF, 0xFD, 0xF7, 0x9F, 0x3F, 0x38 },
    { 0x70, 0xC0, 0x1F, 0xFE, 0xE3, 0x3F, 0xFF, 0xF7, 0x7F, 0xFF, 0xE7, 0x3F, 0xFE, 0xC3, 0x1F, 0xF8, 0x00 },
    { 0xF0, 0x01, 0xFF, 0xE1, 0xFF, 0xF8, 0x3F, 0xFF, 0xDF, 0xFF, 0xF7, 0xFF, 0xFD, 0x7F, 0xFF, 0x9F, 0xFF, 0xE3, 0xFF, 0xF0, 0x1F, 0xF0, 0x01 },
    { 0xE0, 0x03, 0xF8, 0x0F, 0xFC, 0x1F, 0xFE, 0x3F, 0xFE, 0x3F, 0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0x7F, 0xFF, 0x7F, 0xFE, 0x3F, 0xFE, 0x3F, 0xFC, 0x1F, 0xF8, 0x0F, 0xE0, 0x03 }
};
// The textures as bits, bit 0 first, twice so that they need not wrap.
static uint8_t sciTexBits[32] = {
    0x04, 0x29, 0x40, 0x24, 0x09, 0x41, 0x25, 0x45, 0x41, 0x90, 0x50, 0x44, 0x48, 0x08, 0x42, 0x28,
    0x89, 0x52, 0x89, 0x88, 0x10, 0x48, 0xA4, 0x08, 0x44, 0x15, 0x28, 0x24, 0x00, 0x0A, 0x24, 0x20 };
static uint8_t sciTexAt[128] = {
    0x00, 0x18, 0x30, 0xc4, 0xdc, 0x65, 0xeb, 0x48, 0x60, 0xbd, 0x89, 0x04, 0x0a, 0xf4, 0x7d, 0x6d,
    0x85, 0xb0, 0x8e, 0x95, 0x1f, 0x22, 0x0d, 0xdf, 0x2a, 0x78, 0xd5, 0x73, 0x1c, 0xb4, 0x40, 0xa1,
    0xb9, 0x3c, 0xca, 0x58, 0x92, 0x34, 0xcc, 0xce, 0xd7, 0x42, 0x90, 0x0f, 0x8b, 0x7f, 0x32, 0xed,
    0x5c, 0x9d, 0xc8, 0x99, 0xad, 0x4e, 0x56, 0xa6, 0xf7, 0x68, 0xb7, 0x25, 0x82, 0x37, 0x3a, 0x51,
    0x69, 0x26, 0x38, 0x52, 0x9e, 0x9a, 0x4f, 0xa7, 0x43, 0x10, 0x80, 0xee, 0x3d, 0x59, 0x35, 0xcf,
    0x79, 0x74, 0xb5, 0xa2, 0xb1, 0x96, 0x23, 0xe0, 0xbe, 0x05, 0xf5, 0x6e, 0x19, 0xc5, 0x66, 0x49,
    0xf0, 0xd1, 0x54, 0xa9, 0x70, 0x4b, 0xa4, 0xe2, 0xe6, 0xe5, 0xab, 0xe4, 0xd2, 0xaa, 0x4c, 0xe3,
    0x06, 0x6f, 0xc6, 0x4a, 0x75, 0xa3, 0x97, 0xe1, 0, 0, 0, 0, 0, 0, 0, 0 };

static SCI_HOT bool sciTex(int bit)
{
    bit %= 255;                                     // The 256th bit is not used: it repeats after 255.
    return (sciTexBits[bit >> 3] >> (bit & 7)) & 1;
}

static SCI_HOT void sciBoxPixel(int x, int y, uint8_t mask, int color, int pri, int ctl)
{
    if (x < 0 || y < 0 || y >= SCI_H)
        return;
    if (x < SCI_W)
        sciPutPixel(x, y, mask, color, pri, ctl);
    else if (y < SCI_H - 1)
        sciPutPixel(0, y + 1, mask, color, pri, ctl);
}

static SCI_HOT void sciPattern(int x, int y, int color, int pri, int ctl, int code, int texture)
{
    int size = code & 7;
    int l = x - size, t = y - size, w = 2 * size + 2, h = 2 * size + 1;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    l += sciPicPort.left;
    t += sciPicPort.top;
    if (l + w > SCI_W + 1) l = SCI_W + 1 - w;
    if (t + h > SCI_H)     t = SCI_H - h;
    uint8_t mask = sciMask(color, pri, ctl);
    int     bit = sciTexAt[texture & 127];
    if (code & 0x10)
    {
        for (int yy = t; yy < t + h; yy++)
            for (int xx = l; xx < l + w; xx++)
                if (!(code & 0x20) || sciTex(bit++))
                    sciBoxPixel(xx, yy, mask, color, pri, ctl);
        return;
    }
    const uint8_t *c = sciCircles[size];
    uint8_t bits = *c;
    int     no = 0;
    for (int yy = t; yy < t + h; yy++)
    {
        for (int xx = l; xx < l + w; xx++)
        {
            if (no == 8) { bits = *++c; no = 0; }
            if (bits & 1)
            {
                bool on = !(code & 0x20) || sciTex(bit++);
                if (on && xx >= 0 && xx < SCI_W && yy >= 0 && yy < SCI_H)
                    sciPutPixel(xx, yy, mask, color, pri, ctl);
            }
            no++;
            bits >>= 1;
        }
    }
}

// A picture's palette, 256 x (used, r, g, b): forced over colours 1..254 (SCI1 merging).
static SCI_HOT void sciPalSet(const uint8_t *p)
{
    for (int i = 1; i < 255; i++)
    {
        const uint8_t *c = p + 4 * i;
        if (c[0])
        {
            sciPal[i][0] = c[1]; sciPal[i][1] = c[2]; sciPal[i][2] = c[3];
            sciPalFlag[i] = c[0];
            sciPalUsed[i] = true;
        }
    }
    sciPalStamp++;
    sciPalNew = true;
}

static int sciBandTop, sciBandBottom;

static SCI_HOT void sciBandsEq(int top, int bottom)
{
    // 14 bands from top to bottom, with Sierra's sums.
    int32_t size = ((bottom - top) * 2000) / 14;
    int     y;
    sciBandTop    = top;
    sciBandBottom = bottom;
    for (y = 0; y < top && y < SCI_H; y++)
        sciBand[y] = 0;
    for (; y < bottom && y < SCI_H; y++)
        sciBand[y] = (uint8_t)(1 + ((y - top) * 2000) / size);
    for (; y < SCI_H; y++)
        sciBand[y] = 14;
    if (sciBandBottom >= SCI_H)
        sciBandBottom = SCI_H - 1;
}

static SCI_HOT void sciBandsList(const uint8_t *p)
{
    int y = 0;
    for (int b = 0; b < 14; b++)
        for (; y < p[b] && y < SCI_H; y++)
            sciBand[y] = (uint8_t)b;
    for (; y < SCI_H; y++)
        sciBand[y] = 14;
}

// A cel of a picture: priority 0, all but white drawn.
static SCI_HOT void sciPicCel(const uint8_t *head, int dx, int dy)
{
    int w = sciLe16(head), h = sciLe16(head + 2);
    const uint8_t *r = head + 8;
    int left = sciPicPort.left + dx, top = sciPicPort.top + dy;
    int n = 0, total = w * h;
    while (n < total)
    {
        uint8_t b = *r++;
        int run = b & 0x3F, mode = b & 0xC0;
        if (mode == 0x40) { run += 64; mode = 0; }
        for (int i = 0; i < run && n < total; i++, n++)
        {
            int c;
            if (mode == 0)          c = *r++;
            else if (mode == 0x80)  c = *r;
            else                    c = -1;
            int x = left + n % w, y = top + n / w;
            if (c >= 0 && c != SCI_WHITE && x < SCI_W && y < SCI_H && sciPri[y * SCI_W + x] == 0)
                sciPutPixel(x, y, SM_VIS | SM_PRI, c, 0, 0);
        }
        if (mode == 0)
            ; // the bytes were taken
        else if (mode == 0x80)
            r++;
        if (mode == 0 && n >= total)
            break;
    }
}

static SCI_HOT void sciAbs(const uint8_t *d, int *at, int *x, int *y)
{
    uint8_t p = d[(*at)++];
    *x = d[(*at)++] + ((p & 0xF0) << 4);
    *y = d[(*at)++] + ((p & 0x0F) << 8);
}

static SCI_HOT void sciRel(const uint8_t *d, int *at, int *x, int *y)
{
    uint8_t p = d[(*at)++];
    *x += (p & 0x80) ? -((p >> 4) & 7) : (p >> 4);
    *y += (p & 0x08) ? -(p & 7) : (p & 7);
}

static SCI_HOT void sciRelMed(const uint8_t *d, int *at, int *x, int *y)
{
    uint8_t p = d[(*at)++];
    *y += (p & 0x80) ? -(p & 0x7F) : p;
    p = d[(*at)++];
    *x += (p & 0x80) ? -(128 - (p & 0x7F)) : p;
}

// Draws picture n. clear: white first, as when it is not added to the one there.
static SCI_HOT bool sciDrawPic(int n, bool clear)
{
    uint32_t len;
    uint8_t *d = sciLoad(SR_PIC, n, &len);
    if (d == NULL)
        return false;
    if (clear)
    {
        for (int y = sciPicPort.top; y < sciPicPort.bottom; y++)
        {
            memset(sciVis + y * SCI_W, SCI_WHITE, SCI_W);
            memset(sciPri + y * SCI_W, 0, SCI_W);
            memset(sciCtl + y * SCI_W, 0, SCI_W);
        }
    }
    sciLock(SR_PIC, n, true);
    int color = 0, pri = 255, ctl = 255, x = 0, y = 0, ox, oy, code = 0, tex = 0, at = 0;
    static const uint8_t egaDefault[40] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x88,
        0x88, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x88, 0x88, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe, 0xff,
        0x08, 0x19, 0x2a, 0x3b, 0x4c, 0x5d, 0x6e, 0x88 };
    uint8_t ega[4][40];
    if (sciVer == 0)
        for (int i = 0; i < 4; i++)
            memcpy(ega[i], egaDefault, 40);
    int egaNo = sciEgaPalNo & 3;
    while ((uint32_t)at < len)
    {
        int op = d[at++];
        switch (op)
        {
        case 0xF0:
            color = d[at++];
            if (sciVer == 0)                            // Two colours, as the screen keeps them.
            {
                color = ega[egaNo][color % 40];
                color = (color ^ (color << 4)) & 0xFF;
            }
            break;
        case 0xF1: color = 255; break;
        case 0xF2: pri = d[at++] & 15; break;
        case 0xF3: pri = 255; break;
        case 0xFB: ctl = d[at++] & 15; break;
        case 0xFC: ctl = 255; break;
        case 0xF7:
        case 0xF5:
        case 0xF6:
            sciAbs(d, &at, &x, &y);
            while (d[at] < 0xF0)
            {
                ox = x; oy = y;
                if (op == 0xF7)      sciRel(d, &at, &x, &y);
                else if (op == 0xF5) sciRelMed(d, &at, &x, &y);
                else                 sciAbs(d, &at, &x, &y);
                sciLine(ox + sciPicPort.left, oy + sciPicPort.top, x + sciPicPort.left, y + sciPicPort.top, color, pri, ctl);
            }
            break;
        case 0xF8:
            while (d[at] < 0xF0)
            {
                sciAbs(d, &at, &x, &y);
                sciFill(x, y, color, pri, ctl);
            }
            break;
        case 0xF9: code = d[at++]; break;
        case 0xF4:
        case 0xFD:
        case 0xFA:
            if (op != 0xFA)
            {
                if (code & 0x20) tex = (d[at++] >> 1) & 0x7F;
                sciAbs(d, &at, &x, &y);
                sciPattern(x, y, color, pri, ctl, code, tex);
            }
            while (d[at] < 0xF0)
            {
                if (code & 0x20) tex = (d[at++] >> 1) & 0x7F;
                if (op == 0xF4)      sciRel(d, &at, &x, &y);
                else if (op == 0xFD) sciRelMed(d, &at, &x, &y);
                else                 sciAbs(d, &at, &x, &y);
                sciPattern(x, y, color, pri, ctl, code, tex);
            }
            break;
        case 0xFE:
            if (sciVer == 0)
            {
                switch (d[at++])
                {
                case 0:
                    while (d[at] < 0xF0)
                    {
                        int i = d[at++];
                        if (i < 160)
                            ega[i / 40][i % 40] = d[at];
                        at++;
                    }
                    break;
                case 1:
                {
                    int i = d[at++] & 3;
                    memcpy(ega[i], d + at, 40);
                    at += 40;
                    break;
                }
                case 2: at += 41; break;
                case 3: case 5: at++; break;
                case 4: case 6: break;
                case 7:                                 // A cel: the size says how far to skip.
                    sciAbs(d, &at, &x, &y);
                    at += 2 + sciLe16(d + at);
                    break;
                case 8:
                    sciBandsList(d + at);
                    at += 14;
                    break;
                default:
                    sciLock(SR_PIC, n, false);
                    sciErr = "bad picture op";
                    return false;
                }
                break;
            }
            switch (d[at++])
            {
            case 0:
                while (d[at] < 0xF0) at++;
                break;
            case 1:
            {
                sciAbs(d, &at, &x, &y);
                int size = sciLe16(d + at);
                at += 2;
                sciPicCel(d + at, x, y);
                at += size;
                break;
            }
            case 2:
                at += 256 + 4;
                sciPalSet(d + at);
                at += 1024;
                break;
            case 3:
                sciBandsEq(sciLe16(d + at), sciLe16(d + at + 2));
                at += 4;
                break;
            case 4:
                sciBandsList(d + at);
                at += 14;
                break;
            default:
                sciLock(SR_PIC, n, false);
                sciErr = "bad picture op";
                return false;
            }
            break;
        case 0xFF:
            sciLock(SR_PIC, n, false);
            return true;
        default:
            sciLock(SR_PIC, n, false);
            sciErr = "bad picture";
            return false;
        }
    }
    sciLock(SR_PIC, n, false);
    return true;
}

// ---------------------------------------------------------------------------
// Views
// ---------------------------------------------------------------------------
typedef struct { int w, h, dx, dy, key; bool mirror; const uint8_t *rle; } t_SciCel;

static SCI_HOT int sciLoops(const uint8_t *v) { return v ? v[0] : 0; }

static SCI_HOT int sciCels(const uint8_t *v, int loop)
{
    if (v == NULL || v[0] == 0)
        return 0;
    if (loop >= v[0]) loop = v[0] - 1;
    if (loop < 0) loop = 0;
    return sciLe16(v + sciLe16(v + 8 + 2 * loop));
}

static SCI_HOT bool sciCel(const uint8_t *v, int loop, int cel, t_SciCel *c)
{
    if (v == NULL || v[0] == 0)
        return false;
    if (loop >= v[0]) loop = v[0] - 1;
    if (loop < 0) loop = 0;
    const uint8_t *l = v + sciLe16(v + 8 + 2 * loop);
    int n = sciLe16(l);
    if (n == 0)
        return false;
    if (cel >= n) cel = n - 1;
    if (cel < 0) cel = 0;
    const uint8_t *h = v + sciLe16(l + 4 + 2 * cel);
    c->w = sciLe16(h); c->h = sciLe16(h + 2);
    c->dx = (int8_t)h[4]; c->dy = h[5]; c->key = h[6];
    c->mirror = (sciLe16(v + 2) >> loop) & 1;
    if (c->mirror)                                  // Mirrored loops displace the other way.
        c->dx = (int16_t)-c->dx;
    c->rle = h + 8;
    return true;
}

// Where cel's box is, for a thing at x, y (its feet), z up.
static SCI_HOT t_SciRect sciCelRect(const t_SciCel *c, int x, int y, int z)
{
    t_SciRect r;
    r.left   = (int16_t)(x + c->dx - (c->w >> 1));
    r.right  = (int16_t)(r.left + c->w);
    r.bottom = (int16_t)(y + c->dy - z + 1);
    r.top    = (int16_t)(r.bottom - c->h);
    return r;
}

// One row of a cel unpacked at a time would need state; a cel is at most 320 wide, so whole rows go in row[].
static SCI_HOT void sciCelDraw(const t_SciCel *c, int left, int top, int pri, const t_SciRect *clip)
{
    static uint8_t row[SCI_W + 128];
    const uint8_t *r = c->rle;
    uint8_t mask = pri > 15 ? SM_VIS : SM_VIS | SM_PRI;
    int     run = 0, mode = 0, fill = 0;
    for (int y = 0; y < c->h; y++)
    {
        for (int x = 0; x < c->w; x++)
        {
            if (run == 0)
            {
                uint8_t b = *r++;
                run = b & 0x3F; mode = b & 0xC0;
                if (mode == 0x40) { run += 64; mode = 0; }
                if (mode == 0x80) fill = *r++;
                if (run == 0) { x--; continue; }
            }
            int col = mode == 0 ? *r++ : mode == 0x80 ? fill : c->key;
            if (x < (int)sizeof(row))
                row[x] = (uint8_t)col;
            run--;
        }
        int yy = top + y;
        if (yy < clip->top || yy >= clip->bottom)
            continue;
        for (int x = 0; x < c->w; x++)
        {
            int xx = left + x;
            if (xx < clip->left || xx >= clip->right)
                continue;
            uint8_t col = row[c->mirror ? c->w - 1 - x : x];
            int o = yy * SCI_W + xx;
            if (col != c->key && pri >= sciPri[o])
            {
                sciVis[o] = col;
                if (mask & SM_PRI)
                    sciPri[o] = (uint8_t)pri;
            }
        }
    }
}


#include "NabuSciVm.inl"
#include "NabuSciK.inl"
