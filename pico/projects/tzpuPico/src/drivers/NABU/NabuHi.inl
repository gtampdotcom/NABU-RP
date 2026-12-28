/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuHi.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A picture of 512x240 in 16 colours on an F18A
//
//                  After NabuPic.inl, whose picBuf it shows: a byte is two dots of 4 bits.
//
//                  The F18A is in its mode of 80x30 characters of 6x8 dots with two colours each, so that
//                  480 of the 512 dots are there. There are five tables of 255 patterns, for rows one below
//                  the other. Characters with two colours are exact. If there are more patterns than that,
//                  those with more colours are made coarser, as far as necessary.
//
//                  F18A VRAM:
//                    0000-095F  Names                     0C00-155F  Colours
//                    0960-099F  GPU program               0A00-0AFF  What changes at which line
//                    0B00-0B7F  Sprites, none             1800-3FFF  Five tables of patterns
//
//                  A PICO9918 has more RAM for its GPU, that has all patterns, and colours for every line
//                  of 6 dots. It copies those that are shown next (menu/mkhigpu.py). Cells that change go
//                  through a ring in VRAM.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUHI_INL
#define NABUHI_INL

#define HI_COLS             80
#define HI_ROWS             30
#define HI_PARTS            5
#define HI_LEVELS           9
#define HF_GPU              0x0960
#define HF_SPLIT            0x0A00
#define HF_SAT              0x0B00
#define HF_ATTR             0x0C00
#define HF_PAT              0x1800

#include "NabuHiGpu.h"
#define HS_CELLS            240                                 // In a frame, at most: fewer than the ring has,
                                                                // which the GPU empties in a frame.
#define HS_AGAIN            16                                  // Of those that did not change.
#define HS_BATCH            32

typedef struct { uint32_t a, b; } t_HiPat;                      // Lines 0-3 and 4-7, the first in the low byte.

#ifndef HI_FAR
#define HI_FAR                                                  // A plugin's: its big tables in PSRAM (hiEnter clears what must be).
#endif

static bool       hiOn;
static uint32_t   hiHash[HI_ROWS][HI_COLS] HI_FAR;
typedef struct
{
    t_HiPat cell[HI_ROWS][HI_COLS];
    uint8_t many[HI_ROWS][HI_COLS];
    t_HiPat set[256];
    uint8_t head[256], next[256];
} t_HiShare;
_Static_assert(sizeof(t_HiShare) <= sizeof(picShare), "too big");
#define HI_SHARE            ((t_HiShare *)&picShare)
#define hiCell              HI_SHARE->cell
#define hiMany              HI_SHARE->many
static uint8_t    hiAttr[HI_ROWS][HI_COLS] HI_FAR;
static uint8_t    hiFrom[HI_PARTS + 1];                         // The rows a part is for.
static int        hiLevel, hiTry;                               // The most that is necessary.
static uint8_t    hiLv[HI_PARTS];                               // And in this part.

// More than so many dots of other colours, then: 1 2x2 dots the same, 2 2x4, 3 all.
static const struct { uint8_t rest, how; } hiLevels[HI_LEVELS] = { { 99, 0 }, { 15, 1 }, { 9, 1 }, { 9, 2 }, { 4, 1 }, { 4, 2 }, { 0, 2 }, { 9, 3 }, { 0, 3 } };
static uint8_t    hiBorder;
static int        hiX;                                          // The first dot.
static uint8_t    hiNear[16][16];                               // Distance of colours, 0-255.
static uint16_t   hiPalSeen[16];

// Patterns.
static t_HiPat    hiPat[HI_PARTS][256] HI_FAR;
static uint8_t    hiHead[HI_PARTS][256] HI_FAR, hiNext[HI_PARTS][256] HI_FAR, hiBucket[HI_PARTS][256] HI_FAR;
static uint16_t   hiUsed[HI_PARTS][256] HI_FAR;
static uint8_t    hiHand[HI_PARTS];
static bool       hiValid[HI_PARTS][256] HI_FAR;
static uint16_t   hiFrame;
static int        hiFar;                                        // For the PC build's report.

static inline uint8_t hiSwap(uint8_t c)
{
    return c == 0 ? hiBorder : c == hiBorder ? 0 : c;
}

static inline uint32_t hiMix(const t_HiPat *p)
{
    uint32_t h = (p->a ^ 0x811C9DC5) * 0x9E3779B1u;
    h = ((h ^ (h >> 15)) ^ p->b) * 0x85EBCA6Bu;
    return (h ^ (h >> 13) ^ (h >> 24)) & 0xFF;
}

// The pattern and colours of 24 bytes.
static void __func_in_RAM(hiEncode)(const uint8_t *s, t_HiPat *pat, uint8_t *attr, uint8_t *many)
{
    uint8_t  count[16] = { 0 };
    int      one = -1, two = -1;

    for (int i = 0; i < 24; i++)
    {
        count[s[i] >> 4]++;
        count[s[i] & 15]++;
    }
    for (int c = 0; c < 16; c++)
    {
        if (count[c] > 0 && (one < 0 || count[c] > count[one]))
            one = c;
    }
    // The second: frequent, and far from the first.
    uint32_t best = 0;
    for (int c = 0; c < 16; c++)
    {
        uint32_t w = (uint32_t)count[c] * (1u + hiNear[c][one]);
        if (c != one && w > best)
        {
            best = w;
            two  = c;
        }
    }
    *many = (uint8_t)(48 - count[one] - (two >= 0 ? count[two] : 0));
    uint32_t side = 0;                                          // The colours that are the second.
    if (two >= 0)
    {
        for (int c = 0; c < 16; c++)
        {
            if (count[c] > 0 && c != one && (c == two || hiNear[c][two] < hiNear[c][one]))
                side |= 1u << c;
        }
    }
    uint32_t w[2] = { 0, 0 };
    for (int l = 0; l < 8; l++, s += 3)
    {
        uint32_t b = 0;
        for (int i = 0; i < 3; i++)
            b = (b << 2) | (((side >> (s[i] >> 4)) & 1) << 1) | ((side >> (s[i] & 15)) & 1);
        w[l >> 2] |= (b << 2) << ((l & 3) * 8);
    }
    if (two < 0)
        two = one;
    if (w[0] & 0x80)                                            // The first dot is always 0.
    {
        w[0] ^= 0xFCFCFCFC;
        w[1] ^= 0xFCFCFCFC;
        int t = one;
        one = two;
        two = t;
    }
    pat->a = w[0];
    pat->b = w[1];
    *attr  = (uint8_t)((two << 4) | one);
}

// Coarser: 2x2 dots the same, 2x4, nothing.
static uint32_t __func_in_RAM(hiHalf)(uint32_t v, int lines)
{
    uint32_t out = 0;

    for (int l = 0; l < 4; l += lines)
    {
        for (int x = 0; x < 3; x++)
        {
            uint32_t m = 0xC0u >> (x * 2), mask = 0;
            for (int i = 0; i < lines; i++)
                mask |= m << ((l + i) * 8);
            if (__builtin_popcount(v & mask) * 2 > __builtin_popcount(mask))
                out |= mask;
        }
    }
    return out;
}

static inline void hiShape(int level, int row, int c, t_HiPat *p, uint8_t *attr)
{
    *p    = hiCell[row][c];
    *attr = hiAttr[row][c];
    if (hiMany[row][c] <= hiLevels[level].rest)
        return;
    int how = hiLevels[level].how;
    if (how < 3)
    {
        p->a = hiHalf(p->a, how * 2);
        p->b = hiHalf(p->b, how * 2);
    }
    else
    {
        // All of it in the colour there is more of.
        if (__builtin_popcount(p->a) + __builtin_popcount(p->b) > 24)
            *attr = (uint8_t)((*attr >> 4) * 0x11);
        p->a = p->b = 0;
    }
}

// How many rows from row on have up to 255 patterns? With work, for 256 patterns.
static int __func_in_RAM(hiCount)(int level, int row)
{
    t_HiPat *set  = HI_SHARE->set;
    uint8_t *head = HI_SHARE->head, *next = HI_SHARE->next;
    int      n    = 0;

    memset(head, 0, 256);
    for (int r = row; r < HI_ROWS; r++)
    {
        for (int c = 0; c < HI_COLS; c++)
        {
            t_HiPat p;
            uint8_t a;
            hiShape(level, r, c, &p, &a);
            uint32_t h = hiMix(&p);
            int      i = head[h];
            while (i != 0 && (set[i].a != p.a || set[i].b != p.b))
                i = next[i];
            if (i != 0)
                continue;
            if (n == 255)
                return r - row;
            n++;
            set[n]  = p;
            next[n] = head[h];
            head[h] = (uint8_t)n;
        }
    }
    return HI_ROWS - row;
}

// Which part for which rows. The next level if there is no room.
static bool hiDivide(int level)
{
    int     row = 0;
    uint8_t from[HI_PARTS + 1];

    for (int p = 0; p < HI_PARTS; p++)
    {
        from[p] = (uint8_t)row;
        if (row < HI_ROWS)
        {
            int n = hiCount(level, row);
            if (n == 0)
                n = 1;                                          // More than 255 in one row cannot be.
            row += n;
        }
    }
    if (row < HI_ROWS && level < HI_LEVELS - 1)
        return false;
    from[HI_PARTS] = HI_ROWS;
    memcpy(hiFrom, from, sizeof(hiFrom));
    return true;
}

// The level of a part, one of those.
static bool hiFit(int p, int from, int to)
{
    for (int l = from; l <= to; l++)
    {
        hiLv[p] = (uint8_t)l;
        if (hiFrom[p] >= HI_ROWS || hiFrom[p] + hiCount(l, hiFrom[p]) >= hiFrom[p + 1])
            return true;
    }
    return false;
}

static uint8_t __func_in_RAM(hiName)(t_Z80CPU *cpu, int part, const t_HiPat *p)
{
    uint32_t h = hiMix(p);
    int      n = hiHead[part][h];

    while (n != 0 && (hiPat[part][n].a != p->a || hiPat[part][n].b != p->b))
        n = hiNext[part][n];
    if (n == 0)
    {
        for (int pass = 0; pass < 2 && n == 0; pass++)
        {
            for (int i = 0; i < 256; i++)
            {
                int c = ++hiHand[part];
                if (c == 0 || hiUsed[part][c] == hiFrame || (pass == 0 && hiUsed[part][c] == (uint16_t)(hiFrame - 1)))
                    continue;
                n = c;
                break;
            }
        }
        if (n == 0)
        {
            hiFar++;
            return 1;
        }
        if (hiValid[part][n])
        {
            uint8_t *at = &hiHead[part][hiBucket[part][n]];
            while (*at != n)
                at = &hiNext[part][*at];
            *at = hiNext[part][n];
        }
        hiValid[part][n]  = true;
        hiPat[part][n]    = *p;
        hiBucket[part][n] = (uint8_t)h;
        hiNext[part][n]   = hiHead[part][h];
        hiHead[part][h]   = (uint8_t)n;
        uint8_t b[8];
        memcpy(b, &p->a, 4);
        memcpy(b + 4, &p->b, 4);
        f18Put(cpu, (uint32_t)(HF_PAT + part * 0x800 + n * 8), b, 8);
    }
    hiUsed[part][n] = hiFrame;
    return (uint8_t)n;
}

static bool       hiStream, hiShown;                            // A PICO9918. The picture is there.
static uint8_t    hiTail;                                       // The next block.
static int        hiNextRow, hiAgain;

// Six dots: the pattern, and its colours. If there are more than two, the best two.
static uint8_t __func_in_RAM(hiStrip)(const uint8_t *s, uint8_t *attr)
{
    uint8_t p[6] = { (uint8_t)(s[0] >> 4), (uint8_t)(s[0] & 15), (uint8_t)(s[1] >> 4), (uint8_t)(s[1] & 15), (uint8_t)(s[2] >> 4), (uint8_t)(s[2] & 15) };
    int     a = p[0], b = p[0], i;

    for (i = 1; i < 6; i++)
    {
        if (p[i] == a || p[i] == b)
            continue;
        if (b != a)
            break;
        b = p[i];
    }
    if (i < 6)
    {
        int best = 0x7FFFFFFF;
        for (int x = 0; x < 5; x++)
        {
            for (int y = x + 1; y < 6; y++)
            {
                int sum = 0;
                if (p[x] == p[y])
                    continue;
                for (int k = 0; k < 6; k++)
                {
                    int d = hiNear[p[k]][p[x]], e = hiNear[p[k]][p[y]];
                    sum += d < e ? d : e;
                }
                if (sum < best)
                {
                    best = sum;
                    a    = p[x];
                    b    = p[y];
                }
            }
        }
    }
    uint32_t bits = 0;
    for (i = 0; i < 6; i++)
        bits = (bits << 1) | (p[i] != a && (p[i] == b || hiNear[p[i]][b] < hiNear[p[i]][a]));
    *attr = (uint8_t)((hiSwap((uint8_t)b) << 4) | hiSwap((uint8_t)a));
    return (uint8_t)(bits << 2);
}

static void hiStreamEnter(t_Z80CPU *cpu)
{
    uint8_t name[HI_COLS], zero = 0;

    for (int r = 0; r < HI_ROWS; r++)
    {
        for (int c = 0; c < HI_COLS; c++)
            name[c] = (uint8_t)(c + (r & 1) * 128);
        f18Put(cpu, (uint32_t)(r * HI_COLS), name, HI_COLS);
    }
    f18Put(cpu, HS_GPU, hiGpu, sizeof(hiGpu));
    f18Put(cpu, HS_TAIL, &zero, 1);
    f18RegNow(cpu, 3, HS_ATTR >> 6);
    f18RegNow(cpu, 4, HS_PAT >> 11);
    f18RegNow(cpu, 5, HS_SAT >> 7);
    hiTail    = 0;
    hiNextRow = 0;
    hiShown   = false;
    f18RegNow(cpu, 50, 0x42);
    f18RegNow(cpu, 54, HS_START >> 8);
    f18RegNow(cpu, 55, HS_START & 0xFF);
}

// What the GPU wrote f18Put does not know of.
static void hiStreamLeave(t_Z80CPU *cpu)
{
    static const struct { uint16_t at, len; } part[] = { { HS_ATTR, 2400 }, { HS_PAT, 2048 }, { HS_ATTR2, 2400 } };
    uint8_t zero[32] = { 0 };

    for (int i = 0; i < 3; i++)
    {
        memset(&phys[part[i].at], 0xFF, part[i].len);
        for (int k = 0; k < part[i].len; k += 32)
            f18Put(cpu, (uint32_t)(part[i].at + k), zero, 32);
    }
}

static void __func_in_RAM(hiStreamShow)(t_Z80CPU *cpu)
{
    int  cells = 0, batch = 0, row = hiNextRow;
    bool full = false;

    for (int i = 0; i < HS_AGAIN; i++)
    {
        hiHash[hiAgain / HI_COLS][hiAgain % HI_COLS] = 0;
        hiAgain = (hiAgain + 1) % (HI_ROWS * HI_COLS);
    }
    for (int k = 0; k < HI_ROWS && !full; k++, row = row == HI_ROWS - 1 ? 0 : row + 1)
    {
        const uint8_t *s = &picBuf[row * 8][hiX >> 1];
        hiNextRow = row;
        for (int c = 0; c < HI_COLS; c++, s += 3)
        {
            uint32_t h = 0x811C9DC5, w;
            for (int l = 0; l < 8; l++)
            {
                w = s[l * 256] | (s[l * 256 + 1] << 8) | ((uint32_t)s[l * 256 + 2] << 16);
                h = (h ^ w) * 0x9E3779B1u;
                h ^= h >> 15;
            }
            h |= 1;
            if (h == hiHash[row][c])
                continue;
            if (cells == HS_CELLS)
            {
                full = true;
                break;
            }
            cells++;
            hiHash[row][c] = h;
            uint32_t to = (uint32_t)hiRows[row] + (uint32_t)c * 8, co = (uint32_t)(HS_COLOUR + row * 640 + c);
            uint8_t  block[20] = { (uint8_t)(to >> 8), (uint8_t)to, (uint8_t)(co >> 8), (uint8_t)co };
            for (int l = 0; l < 8; l++)
                block[4 + l] = hiStrip(&s[l * 256], &block[12 + l]);
            f18Put(cpu, (uint32_t)(HS_RING + hiTail * 20), block, 20);
            hiTail++;
            if (++batch == HS_BATCH)
            {
                batch = 0;
                f18Put(cpu, HS_TAIL, &hiTail, 1);
            }
        }
    }
    if (batch > 0)
        f18Put(cpu, HS_TAIL, &hiTail, 1);
    if (!full && !hiShown)
    {
        hiShown = true;
        f18RegNow(cpu, 1, 0xD0);
    }
}

static void hiEnter(t_Z80CPU *cpu)
{
    uint8_t gpu[sizeof(picGpu)], sat[128], first[9] = { 0xFF, 0, 0, 0, HF_PAT >> 11, 0x90, 0x40, 0, 0xFF };

#ifdef PIC_BIG
    picBigLeave(cpu);
#endif
    f18Reg(cpu, 31, 0);                                 // NabuPic.inl's mask.
    hiOn = true;
    memset(hiHash, 0, sizeof(hiHash));
    memset(hiHead, 0, sizeof(hiHead));
    memset(hiValid, 0, sizeof(hiValid));
    memset(hiUsed, 0, sizeof(hiUsed));
    memset(hiPalSeen, 0xFF, sizeof(hiPalSeen));
    hiFrame = 1000;
    hiLevel = hiTry = 0;
    memset(hiLv, 0, sizeof(hiLv));
    f18RegNow(cpu, 7, 0);
    for (int i = 0; i <= HI_PARTS; i++)
        hiFrom[i] = (uint8_t)(i * HI_ROWS / HI_PARTS);

    f18RegNow(cpu, 15, 1);
    hiStream = (Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0xF8) == 0xE8;
    f18RegNow(cpu, 15, 0);
    f18RegNow(cpu, 50, 0);
    f18RegNow(cpu, 1, 0x90);
    f18RegNow(cpu, 0, 0x04);                                    // 80 columns.
    f18RegNow(cpu, 2, 0);
    f18RegNow(cpu, 3, HF_ATTR >> 6);
    f18RegNow(cpu, 4, HF_PAT >> 11);
    f18RegNow(cpu, 5, HF_SAT >> 7);
    f18RegNow(cpu, 49, 0x40);                                   // 30 rows.
    f18RegNow(cpu, 29, 0);
    f18RegNow(cpu, 27, 0);
    f18RegNow(cpu, 28, 0);
    f18RegNow(cpu, 24, 0);
    for (int i = 0; i < 128; i += 4)
    {
        sat[i]     = 240;
        sat[i + 1] = sat[i + 2] = 0;
        sat[i + 3] = 0x10;
    }
    f18Put(cpu, hiStream ? HS_SAT : HF_SAT, sat, sizeof(sat));
    if (hiStream)
    {
        hiStreamEnter(cpu);
        return;
    }
    memcpy(gpu, picGpu, sizeof(gpu));
    gpu[sizeof(gpu) - 4] = HF_SPLIT >> 8;
    gpu[sizeof(gpu) - 3] = HF_SPLIT & 0xFF;
    f18Put(cpu, HF_GPU, gpu, sizeof(gpu));
    f18Put(cpu, HF_SPLIT, first, sizeof(first));
    f18RegNow(cpu, 50, 0x42);                                   // Attributes by place, and the GPU.
    f18RegNow(cpu, 54, (HF_GPU + PIC_GPU_START) >> 8);
    f18RegNow(cpu, 55, (HF_GPU + PIC_GPU_START) & 0xFF);
}

static void hiLeave(t_Z80CPU *cpu)
{
    if (!hiOn)
        return;
    hiOn = false;
    picForget();
    f18RegNow(cpu, 50, 0);
    if (hiStream)
        hiStreamLeave(cpu);
    picRegs(cpu);
}

// colours: 16 of them, 0RGB. pan: the dot that must be seen, or -1.
static void __func_in_RAM(hiShow)(t_Z80CPU *cpu, const uint16_t *colours, uint8_t border, int first, int pan)
{
    bool     changed = false;
    uint16_t pal[16];
    uint8_t  split[HI_PARTS * 8 + 1];

    if (!hiOn)
    {
        hiEnter(cpu);
        hiX = first >= 0 ? first : 0;
    }
    if (first >= 0)
        hiX = first;
    else if (pan >= 0 && pan < 48)
        hiX = 0;
    else if (pan >= 456)
        hiX = 30;                                               // Five characters.
    if (memcmp(hiPalSeen, colours, sizeof(hiPalSeen)) != 0)
    {
        memcpy(hiPalSeen, colours, sizeof(hiPalSeen));
        for (int a = 0; a < 16; a++)
        {
            for (int b = 0; b < 16; b++)
            {
                int d = picDist(colours[a], colours[b]) >> 3;
                hiNear[a][b] = (uint8_t)(d > 255 ? 255 : d);
            }
        }
        memset(hiHash, 0, sizeof(hiHash));
    }
    // Colour 0 is what register 7 has, the border's: the two change places.
    border &= 15;
    if (border != hiBorder)
    {
        hiBorder = border;
        changed  = true;
        if (hiStream)
            memset(hiHash, 0, sizeof(hiHash));
    }
    memcpy(pal, colours, sizeof(pal));
    pal[0]      = colours[border];
    pal[border] = colours[0];
    f18Palette(cpu, pal, 16);
    if (hiStream)
    {
        hiStreamShow(cpu);
        return;
    }
    for (int row = 0; row < HI_ROWS; row++)
    {
        const uint8_t *s = &picBuf[row * 8][hiX >> 1];
        for (int c = 0; c < HI_COLS; c++, s += 3)
        {
            uint8_t  cell[24];
            uint32_t h = 0x811C9DC5, w;
            for (int l = 0; l < 8; l++)
            {
                w = s[l * 256] | (s[l * 256 + 1] << 8) | ((uint32_t)s[l * 256 + 2] << 16);
                h = (h ^ w) * 0x9E3779B1u;
                h ^= h >> 15;
            }
            h |= 1;
            if (h == hiHash[row][c])
                continue;
            hiHash[row][c] = h;
            changed = true;
            for (int l = 0; l < 8; l++)
            {
                cell[l * 3]     = s[l * 256];
                cell[l * 3 + 1] = s[l * 256 + 1];
                cell[l * 3 + 2] = s[l * 256 + 2];
            }
            hiEncode(cell, &hiCell[row][c], &hiAttr[row][c], &hiMany[row][c]);
        }
    }
    if (!changed)
        return;

    // Does it still fit? Now and then: would it be better finer?
    bool fits = true, finer = --hiTry <= 0;
    for (int p = 0; p < HI_PARTS && fits; p++)
        fits = hiFit(p, hiLv[p], hiLevel);
    if (!fits)
    {
        while (!hiDivide(hiLevel))
            hiLevel++;
        finer = true;
    }
    else if (finer && hiLevel > 0 && hiDivide(hiLevel - 1))
        hiLevel--;
    if (finer)
    {
        hiTry = 30;
        for (int p = 0; p < HI_PARTS; p++)
            (void)hiFit(p, 0, HI_LEVELS - 1);
    }

    hiFrame++;
    hiFar = 0;
    for (int p = 0; p < HI_PARTS; p++)
    {
        // Those that are there already must not be given away.
        for (int pass = 0; pass < 2; pass++)
        {
            for (int row = hiFrom[p]; row < hiFrom[p + 1]; row++)
            {
                uint8_t name[HI_COLS], attr[HI_COLS];
                for (int c = 0; c < HI_COLS; c++)
                {
                    t_HiPat pat;
                    hiShape(hiLv[p], row, c, &pat, &attr[c]);
                    if (pass == 0)
                    {
                        int n = hiHead[p][hiMix(&pat)];
                        while (n != 0 && (hiPat[p][n].a != pat.a || hiPat[p][n].b != pat.b))
                            n = hiNext[p][n];
                        if (n != 0)
                            hiUsed[p][n] = hiFrame;
                        continue;
                    }
                    name[c] = hiName(cpu, p, &pat);
                    attr[c] = (uint8_t)((hiSwap(attr[c] >> 4) << 4) | hiSwap(attr[c] & 15));
                }
                if (pass == 1)
                {
                    f18Put(cpu, (uint32_t)(row * HI_COLS), name, HI_COLS);
                    f18Put(cpu, (uint32_t)(HF_ATTR + row * HI_COLS), attr, HI_COLS);
                }
            }
        }
    }
    int n = 0;
    for (int p = 0; p < HI_PARTS; p++)
    {
        if (hiFrom[p] >= HI_ROWS || (p > 0 && hiFrom[p] == hiFrom[p - 1]))
            continue;
        uint8_t now[8] = { (uint8_t)(hiFrom[p] * 8 - 1), 0, 0, 0, (uint8_t)((HF_PAT >> 11) + p), 0xD0, 0x00, 0 };
        memcpy(&split[n * 8], now, 8);
        n++;
    }
    split[n * 8] = 0xFF;                                        // No line.
    f18Put(cpu, HF_SPLIT, split, (uint32_t)(n * 8 + 1));
}

#endif  // NABUHI_INL
