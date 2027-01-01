/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuPic.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Any picture of 256x240 on an F18A
//
//                  Included by the systems that draw their picture in memory. A pixel is the number of a
//                  colour, PIC_COLOURS of them, whose RGB can change at any time.
//
//                  The F18A shows it as tiles of 4 colours, each of one of 16 palettes. Which palettes
//                  there are is found out from the picture, and again when it does not fit them any more.
//                  A palette's colour is the mean of those that it stands for, so that fading costs only
//                  the palette. Tiles that are the same have one name; if there are more than 255, the
//                  rows below use the next of three tables of patterns.
//
//                  Every line has a place that scrolls: hs (0-255) and v. Tiles are cut out along with
//                  it, so that a background that scrolls stays the same tiles.
//
//                  F18A VRAM:
//                    0000-03BF  Names                     0400-07BF  Their attributes
//                    0800-0ABF  More names (22 rows)      0C00-0EBF  Their attributes
//                    03C0-03FF  GPU program               0AC0-0BBF  What changes at which line
//                    0F80-0FFF  Sprites, none
//                    1000-3FFF  Three tables of patterns, two planes
//
//                  If there are too many tiles for that (PIC_BIG), a PICO9918's GPU has them all in RAM of
//                  its own, and copies those of the rows that come next (menu/mkhigpu.py).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUPIC_INL
#define NABUPIC_INL

#ifndef PIC_COLOURS
#define PIC_COLOURS         512
#define PIC_PIX             uint16_t
#endif
#define PIC_LINES           240
#ifndef PIC_PALS
#ifdef PIC_SPRITES
#define PIC_PALS            12                                  // The last four are the sprites' two.
#else
#define PIC_PALS            16
#endif
#endif
#define PIC_PARTS           3
#define PIC_SPLITS          31
#define PIC_POOL            6000
#define PIC_MEMBERS         1500
#define PIC_UNKNOWN         0x7FFF
#define PF_GPU              0x03C0
#define PF_SPLIT            0x0AC0
#define PF_SAT              0x0F80
#define PF_PAT              0x1000
#define PF_PLANE            0x0800
#ifdef PIC_MARGIN
#define PF_MASK             0x0DC0                              // 2 bytes a line: the last 8 rows of the second names' attributes, and on to PF_SAT.
#define PIC_MASK_LINES      ((PF_SAT - PF_MASK) / 2)
#endif

typedef struct { uint8_t hs; bool on; int16_t v; } t_PicLine;
typedef struct { uint8_t from, count, hs, page; int16_t vs; } t_PicSeg;
typedef struct { uint16_t idx; uint8_t pal, k; uint32_t weight; } t_PicMember;

#if defined(PIC_OUT) && defined(NABU_HOST)
static int        picOutHow;                                    // A test's (picOut).
static int        picOutEvery;                                  // NABU_PICEVERY: a picture each so many frames.
#define PIC_OLD_WAY         (picOutHow == 3)
#else
#define PIC_OLD_WAY         0
#endif

static PIC_PIX    picBuf[PIC_LINES][256];
static uint16_t   picRgb[PIC_COLOURS];                          // 0RGB.
static bool       picRgbNew;                                    // Set it when they change.
static t_PicLine  picLine[PIC_LINES];
static uint16_t   picBorder;                                    // The border's colour, a number.
#ifdef PIC_MARGIN
// Lines whose left 8 dots are the border's (a V9958's mask for a smooth scroll). The F18A's bitmap layer covers them, as
// NabuNes.c's: the tiles have what scrolls under it and stay the same, and need no colour for it.
static bool       picMaskCan;                                   // It may: else the driver draws the border there.
static uint8_t    picMaskTop, picMaskN;
#endif

// Palettes.
static uint16_t   picPal[64];
static struct
{
    uint16_t dist[PIC_PALS][PIC_COLOURS];                       // Distance << 2, and which of the four. Bit 15: a member.
    uint16_t tab[256][PIC_PALS];                                // Distance << 2, and which.
    uint32_t hash[PIC_PARTS][256];                              // Names.
    uint8_t  head[PIC_PARTS][256], next[PIC_PARTS][256];
    uint16_t used[PIC_PARTS][256], slotErr[PIC_PARTS][256], mean[PIC_PARTS][256];
#if PIC_PALS < 16
    uint16_t spare[16 - PIC_PALS][PIC_COLOURS + 256];           // As big as with 16, for NabuHi.inl.
#endif
} picShare __attribute__((aligned(4)));                         // NabuHi.inl has it in its time.
#define picNear             picShare.dist
#define picTab              picShare.tab
#define picHash             picShare.hash
#define picHead             picShare.head
#define picNext             picShare.next
#define picUsed             picShare.used
#define picSlotErr          picShare.slotErr
#define picMean             picShare.mean
static t_PicMember *picMember;
static int        picMembers;
static bool       picDesign;                                    // The palettes must be found.
static int        picWait;                                      // Pictures until they may be again.
static uint32_t   picErr0, picSpread0, picSpread;
static int        picStill, picPlain;                           // Pictures since the colours changed. Those that scroll nothing.
static uint32_t   picErr;

// Names.
static uint8_t    picPalOf[PIC_PARTS][256];
static int        picCount[PIC_PARTS], picHand[PIC_PARTS];
static uint16_t   picFrame;
static int        picFull;                                      // Pictures since there were too many tiles, down from 120.
static int        picSegs, picPart, picDesigns, picFar;         // For the PC build's report.
#ifdef PIC_REUSE
// A name's pattern: its hash, and a sketch of it (the colour of every other pixel, every other line, 2 bits each).
// A tile takes the name of one that has its pattern, with its own palette: the palette is the position's.
static uint32_t   picPatHash[PIC_PARTS][256], picPatSketch[PIC_PARTS][256];
static uint8_t    picNewPal;                                    // picNewName's palette for the position.
static uint32_t   picNewErr;                                    // And how far its pattern is from the tile.
static int        picShared;                                    // For the PC build's report.
#endif
#ifdef PIC_KEEP
// Tiles the driver says must have names of their own (by the name table's row and column): they have them first;
// when there are too few, the others take the nearest pattern of one in this picture.
static uint32_t   picKeep[30];                                  // Bit c: column c.
static bool       picKeepOn;
static int        picKeepFar;                                   // Kept tiles that had no name (the PC build's report).
#endif

// Finding the palettes.
static struct { uint16_t idx; uint8_t count; } *picPool;
static struct { uint16_t from; uint8_t n, pal; } *picCell;
static uint32_t   *picSeen, *picCellErr;
static uint16_t   picWish[PIC_COLOURS];                         // A colour's place in picTab.
static uint16_t   picTabIdx[256];

static inline int picDist(uint16_t a, uint16_t b)
{
    int r = (a >> 8) - (b >> 8), g = ((a >> 4) & 15) - ((b >> 4) & 15), l = (a & 15) - (b & 15);
    return 3 * r * r + 4 * g * g + 2 * l * l;
}

static uint16_t __func_in_RAM(picNearest)(const uint16_t *pal, uint16_t rgb)
{
    int best = 0x7FFF, at = 0;

    for (int k = 0; k < 4; k++)
    {
        int d = picDist(pal[k], rgb);
        if (d < best)
        {
            best = d;
            at   = k;
        }
    }
    return (uint16_t)((best << 2) | at);
}

// ---------------------------------------------------------------------------
// Palettes
// ---------------------------------------------------------------------------
// The colours as they are now.
static void __func_in_RAM(picColours)(t_Z80CPU *cpu)
{
    if (picRgbNew)
    {
        picRgbNew = false;
        uint32_t r[64], g[64], b[64], n[64];
        memset(r, 0, sizeof(r));
        memset(g, 0, sizeof(g));
        memset(b, 0, sizeof(b));
        memset(n, 0, sizeof(n));
        for (int i = 0; i < picMembers; i++)
        {
            const t_PicMember *m = &picMember[i];
            int      at = m->pal * 4 + m->k;
            uint16_t v  = picRgb[m->idx];
            r[at] += (v >> 8) * m->weight;
            g[at] += ((v >> 4) & 15) * m->weight;
            b[at] += (v & 15) * m->weight;
            n[at] += m->weight;
        }
        for (int i = 0; i < 64; i++)
        {
            if (n[i] > 0)
                picPal[i] = (uint16_t)((((r[i] + n[i] / 2) / n[i]) << 8) | (((g[i] + n[i] / 2) / n[i]) << 4) | ((b[i] + n[i] / 2) / n[i]));
        }
        // What is near what. The members stay where they are.
        uint64_t spread = 0, all = 1;
        for (int p = 0; p < PIC_PALS; p++)
        {
            uint16_t *d = picNear[p];
            for (int i = 0; i < PIC_COLOURS; i++)
            {
                if (!(d[i] & 0x8000))
                    d[i] = PIC_UNKNOWN;
            }
        }
        for (int i = 0; i < picMembers; i++)
        {
            const t_PicMember *m = &picMember[i];
            int d = picDist(picPal[m->pal * 4 + m->k], picRgb[m->idx]);
            picNear[m->pal][m->idx] = (uint16_t)(0x8000 | (d << 2) | m->k);
            spread += (uint32_t)d * m->weight;
            all    += m->weight;
        }
        uint32_t s = (uint32_t)(spread * 16 / all);
        picSpread = s;
        picStill  = 0;
        if (s < picSpread0)
            picSpread0 = s;
        if (s > picSpread0 + picSpread0 / 2 + 8)
            picDesign = true;
    }
    if (picStill < 100 && ++picStill == 5 && picSpread > picSpread0 + picSpread0 / 8 + 1)
        picDesign = true;                               // Faded in.
    f18Palette(cpu, picPal, 64);
    int best = 0x7FFF, at = 0;
    for (int i = 0; i < 16; i++)
    {
        int d = picDist(picPal[i], picRgb[picBorder]);
        if (d < best)
        {
            best = d;
            at   = i;
        }
    }
    f18Reg(cpu, 7, (uint8_t)at);
}

static void picJoin(int p, int k, uint16_t idx, uint32_t weight)
{
    if (picMembers == PIC_MEMBERS)
    {
        picDesign = true;
        return;
    }
    t_PicMember *m = &picMember[picMembers++];
    m->idx    = idx;
    m->pal    = (uint8_t)p;
    m->k      = (uint8_t)k;
    m->weight = weight;
    picNear[p][idx] |= 0x8000;
}

// The four colours of a cell, to begin a palette with: the most frequent, and those that are far from it.
static void picSeed(int cell, uint16_t *pal)
{
    const int from = picCell[cell].from, n = picCell[cell].n;

    for (int k = 0; k < 4; k++)
    {
        uint32_t best = 0;
        int      at   = from;
        for (int i = from; i < from + n; i++)
        {
            uint16_t v = picRgb[picPool[i].idx];
            uint32_t w = picPool[i].count;
            if (k > 0)
            {
                int d = 0x7FFF;
                for (int j = 0; j < k; j++)
                {
                    int e = picDist(pal[j], v);
                    if (e < d)
                        d = e;
                }
                w *= (uint32_t)d;
            }
            if (w > best)
            {
                best = w;
                at   = i;
            }
        }
        pal[k] = picRgb[picPool[at].idx];
    }
}

// Finds 16 palettes for the cells' colours.
static void picFind(int cells)
{
    uint32_t *err = picCellErr;
    int      pals = 1, colours = 0;

    memset(picWish, 0xFF, sizeof(picWish));
    for (int c = 0; c < cells; c++)
    {
        for (int i = picCell[c].from; i < picCell[c].from + picCell[c].n; i++)
        {
            uint16_t idx = picPool[i].idx;
            if (picWish[idx] != 0xFFFF)
                continue;
            for (int j = 0; j < colours && picWish[idx] == 0xFFFF; j++)     // The same RGB, or no room.
            {
                if (picRgb[picTabIdx[j]] == picRgb[idx])
                    picWish[idx] = (uint16_t)j;
            }
            if (picWish[idx] != 0xFFFF)
                continue;
            if (colours == 256)
            {
                int best = 0x7FFF;
                for (int j = 0; j < colours; j++)
                {
                    int d = picDist(picRgb[picTabIdx[j]], picRgb[idx]);
                    if (d < best)
                    {
                        best         = d;
                        picWish[idx] = (uint16_t)j;
                    }
                }
                continue;
            }
            picTabIdx[colours] = idx;
            picWish[idx]       = (uint16_t)colours++;
        }
    }
    picSeed(0, &picPal[0]);
    for (int round = 0; round < 14; round++)
    {
        for (int j = 0; j < colours; j++)
        {
            for (int p = 0; p < pals; p++)
                picTab[j][p] = picNearest(&picPal[p * 4], picRgb[picTabIdx[j]]);
        }
        // Which palette a cell has.
        for (int c = 0; c < cells; c++)
        {
            uint32_t best = 0xFFFFFFFF;
            for (int p = 0; p < pals; p++)
            {
                uint32_t e = 0;
                for (int i = picCell[c].from; i < picCell[c].from + picCell[c].n; i++)
                    e += (uint32_t)(picTab[picWish[picPool[i].idx]][p] >> 2) * picPool[i].count;
                if (e < best)
                {
                    best           = e;
                    picCell[c].pal = (uint8_t)p;
                }
            }
            err[c] = best;
        }
        if (round == 13)
            break;
        // Colours are the means.
        uint32_t r[64], g[64], b[64], n[64];
        memset(r, 0, sizeof(r));
        memset(g, 0, sizeof(g));
        memset(b, 0, sizeof(b));
        memset(n, 0, sizeof(n));
        for (int c = 0; c < cells; c++)
        {
            int p = picCell[c].pal;
            for (int i = picCell[c].from; i < picCell[c].from + picCell[c].n; i++)
            {
                int      at = p * 4 + (picTab[picWish[picPool[i].idx]][p] & 3);
                uint16_t v  = picRgb[picPool[i].idx];
                uint32_t d  = picTab[picWish[picPool[i].idx]][p] >> 2;
                uint32_t w  = picPool[i].count * (16 + (d > 112 ? 112 : d));    // What is far off counts more.
                r[at] += (v >> 8) * w;
                g[at] += ((v >> 4) & 15) * w;
                b[at] += (v & 15) * w;
                n[at] += w;
            }
        }
        for (int p = 0; p < pals; p++)
        {
            for (int k = p * 4; k < p * 4 + 4; k++)
            {
                if (n[k] > 0)
                {
                    picPal[k] = (uint16_t)((((r[k] + n[k] / 2) / n[k]) << 8) | (((g[k] + n[k] / 2) / n[k]) << 4) | ((b[k] + n[k] / 2) / n[k]));
                    continue;
                }
                // Not used: the colour that fits worst in this palette.
                uint32_t worst = 0;
                for (int c = 0; c < cells; c++)
                {
                    if (picCell[c].pal != p)
                        continue;
                    for (int i = picCell[c].from; i < picCell[c].from + picCell[c].n; i++)
                    {
                        uint32_t w = (uint32_t)(picTab[picWish[picPool[i].idx]][p] >> 2) * picPool[i].count;
                        if (w > worst)
                        {
                            worst     = w;
                            picPal[k] = picRgb[picPool[i].idx];
                        }
                    }
                }
            }
        }
        // More palettes, from the cells that fit worst, or instead of those that nobody has.
        if (round < 9)
        {
            uint32_t have[PIC_PALS];
            int      to = round < 4 ? (pals * 2 < PIC_PALS ? pals * 2 : PIC_PALS) : pals;
            memset(have, 0, sizeof(have));
            for (int c = 0; c < cells; c++)
                have[picCell[c].pal]++;
            for (int p = 0; p < to; p++)
            {
                if (p < pals && have[p] > 0)
                    continue;
                uint32_t worst = 0;
                int      at    = -1;
                for (int c = 0; c < cells; c++)
                {
                    if (err[c] > worst)
                    {
                        worst = err[c];
                        at    = c;
                    }
                }
                if (at < 0)
                {
                    if (p >= pals)
                        memcpy(&picPal[p * 4], &picPal[0], 8);
                    continue;
                }
                picSeed(at, &picPal[p * 4]);
                for (int c = 0; c < cells; c++)         // Those like it are done with.
                {
                    uint32_t e = 0;
                    if (err[c] == 0)
                        continue;
                    for (int i = picCell[c].from; i < picCell[c].from + picCell[c].n; i++)
                        e += (uint32_t)(picNearest(&picPal[p * 4], picRgb[picPool[i].idx]) >> 2) * picPool[i].count;
                    if (e < err[c])
                        err[c] = e;
                }
            }
            pals = to;
        }
    }
    // The border's colour must be one of the first 16.
    int near0 = 0x7FFF, first = 0;
    for (int i = 0; i < PIC_PALS * 4; i++)
    {
        int d = picDist(picPal[i], picRgb[picBorder]);
        if (d < near0)
        {
            near0 = d;
            first = i >> 2;
        }
    }
    for (int k = 0; k < 4; k++)
    {
        uint16_t v = picPal[k];
        picPal[k]  = picPal[first * 4 + k];
        picPal[first * 4 + k] = v;
    }
    for (int c = 0; c < cells; c++)
        picCell[c].pal = picCell[c].pal == 0 ? (uint8_t)first : picCell[c].pal == first ? 0 : picCell[c].pal;
    // Who is whose.
    picMembers = 0;
    for (int p = 0; p < PIC_PALS; p++)
    {
#ifndef NABU_HOST
        static uint32_t weight[PIC_COLOURS] __attribute__((section(".psram.pic")));   // Not in SRAM, which is full.
#else
        static uint32_t weight[PIC_COLOURS];
#endif
        memset(weight, 0, sizeof(weight));
        for (int c = 0; c < cells; c++)
        {
            if (picCell[c].pal != p)
                continue;
            for (int i = picCell[c].from; i < picCell[c].from + picCell[c].n; i++)
                weight[picPool[i].idx] += picPool[i].count;
        }
        for (int i = 0; i < PIC_COLOURS; i++)
        {
            picNear[p][i] = PIC_UNKNOWN;
            if (weight[i] > 0)
            {
                picNear[p][i] = picNearest(&picPal[p * 4], picRgb[i]);
                picJoin(p, picNear[p][i] & 3, (uint16_t)i, weight[i]);
            }
        }
    }
    picSpread0 = 0xFFFFFFFF;
    picErr0    = 0xFFFFFFFF;
    picRgbNew  = true;
    picDesign  = false;
    picWait    = 20;
    picDesigns++;
    // All patterns are to be made anew.
    memset(picHead, 0, sizeof(picHead));
    memset(picHash, 0, sizeof(picHash));
    memset(picNext, 0, sizeof(picNext));
#ifdef PIC_DEFER
    for (int p = 0; p < PIC_PARTS; p++)                 // What the screen shows still is (picNewName).
        for (int c = 0; c < 256; c++)
            if (PIC_OLD_WAY || picUsed[p][c] != (uint16_t)(picFrame - 1))
                picUsed[p][c] = 0;
#else
    memset(picUsed, 0, sizeof(picUsed));
#endif
}

// ---------------------------------------------------------------------------
// Tiles
// ---------------------------------------------------------------------------
// The pixels of a place: pointers to its 8 lines. x: the place's left, its right may be at the line's other end.
static uint32_t __func_in_RAM(picGather)(const PIC_PIX *const *row, int x, uint16_t *cell)
{
    uint32_t h = 0x811C9DC5;

    for (int l = 0; l < 8; l++, cell += 8)
    {
        const PIC_PIX *s = row[l];
        if (x <= 248)
        {
            for (int i = 0; i < 8; i++)
                cell[i] = s[x + i];
        }
        else
        {
            int n = 256 - x;
            for (int i = 0; i < n; i++)
                cell[i] = s[x + i];
            for (int i = n; i < 8; i++)
                cell[i] = s[i - n];
        }
        for (int i = 0; i < 4; i++)
        {
            uint32_t w;
            memcpy(&w, &cell[i * 2], 4);
            h  = (h ^ w) * 0x9E3779B1u;
            h ^= h >> 15;
        }
    }
    return h == 0 ? 1 : h;
}

static inline int picFindName(int part, uint32_t h)
{
    int n = picHead[part][h & 0xFF];

    while (n != 0 && picHash[part][n] != h)
        n = picNext[part][n];
    return n;
}

// Its colours and how often they are there.
static int __func_in_RAM(picCountUp)(const uint16_t *cell, uint16_t *idx, uint8_t *count)
{
    int n = 0, at = 0;

    for (int i = 0; i < 64; i++)
    {
        uint16_t v = cell[i];
        if (n > 0 && idx[at] == v)
        {
            count[at]++;
            continue;
        }
        for (at = 0; at < n && idx[at] != v; at++)
            ;
        if (at == n)
        {
            idx[n]     = v;
            count[n++] = 0;
        }
        count[at]++;
    }
    return n;
}


// The best palette, and the pattern in it.
static int __attribute__((noinline)) __func_in_RAM(picConvert)(const uint16_t *cell, const uint16_t *idx, const uint8_t *count, int n, uint8_t *pat, uint32_t *err)
{
    uint32_t best = 0xFFFFFFFF;
    int      pal  = 0;

    for (int p = 0; p < PIC_PALS; p++)
    {
        uint32_t e = 0;
        for (int i = 0; i < n; i++)
        {
            uint16_t d = picNear[p][idx[i]];
            if (d == PIC_UNKNOWN)
                d = picNear[p][idx[i]] = picNearest(&picPal[p * 4], picRgb[idx[i]]);
            d = (uint16_t)((d & 0x7FFF) >> 2);
            e += (uint32_t)d * count[i];
        }
        if (e < best)
        {
            best = e;
            pal  = p;
        }
    }
    for (int i = 0; i < n; i++)
    {
        if (!(picNear[pal][idx[i]] & 0x8000))
            picJoin(pal, picNear[pal][idx[i]] & 3, idx[i], 1);
    }
    const uint16_t *nearest = picNear[pal];
    for (int l = 0; l < 8; l++, cell += 8)
    {
        uint32_t p0 = 0, p1 = 0;
        for (int i = 0; i < 8; i++)
        {
            uint32_t k = nearest[cell[i]];
            p0 = (p0 << 1) | (k & 1);
            p1 = (p1 << 1) | ((k >> 1) & 1);
        }
        pat[l]     = (uint8_t)p0;
        pat[l + 8] = (uint8_t)p1;
    }
    *err = best;
    return pal;
}

#ifdef PIC_KEEP
static int picLendName(int part, const uint16_t *cell)
{
    uint16_t idx[64];
    uint8_t  count[64], pat[16];
    uint32_t best, sketch = 0;
    int      n = picCountUp(cell, idx, count), name = 0, d0 = 0x7FFF;
    picNewPal = (uint8_t)picConvert(cell, idx, count, n, pat, &best);
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++)
            sketch = (sketch << 2) | (uint32_t)(((pat[y * 2] >> (7 - x * 2)) & 1) | (((pat[8 + y * 2] >> (7 - x * 2)) & 1) << 1));
    for (int c = 1; c < 256; c++)
    {
        if (picUsed[part][c] != picFrame || picHash[part][c] == 0)
            continue;
        uint32_t x = picPatSketch[part][c] ^ sketch;
        x = (x | (x >> 1)) & 0x55555555u;
        int d = __builtin_popcount(x);
        if (d < d0)
        {
            d0   = d;
            name = c;
        }
    }
    picFar++;
    return name == 0 ? 1 : name;
}
#endif

static uint32_t picTaken __attribute__((unused));          // For the log: names taken that the screen still shows.
static int __func_in_RAM(picNewName)(t_Z80CPU *cpu, int part, uint32_t h, const uint16_t *cell)
{
    uint16_t idx[64], mean;
    uint8_t  count[64], pat[16];
    int      n = picCountUp(cell, idx, count), name = 0, pal = 0;
    uint32_t best = 0xFFFFFFFF, r = 0, g = 0, b = 0;

    for (int i = 0; i < n; i++)
    {
        uint16_t v = picRgb[idx[i]];
        r += (v >> 8) * count[i];
        g += ((v >> 4) & 15) * count[i];
        b += (v & 15) * count[i];
    }
    mean = (uint16_t)(((r >> 6) << 8) | ((g >> 6) << 4) | (b >> 6));
#ifdef PIC_REUSE
    pal = picConvert(cell, idx, count, n, pat, &best);
    picNewPal = (uint8_t)pal;
    picNewErr = best;
    uint32_t ph = 2166136261u, sketch = 0;
    for (int i = 0; i < 16; i++)
        ph = (ph ^ pat[i]) * 16777619u;
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++)
            sketch = (sketch << 2) | (uint32_t)(((pat[y * 2] >> (7 - x * 2)) & 1) | (((pat[8 + y * 2] >> (7 - x * 2)) & 1) << 1));
    for (int c = 1; c < 256; c++)
    {
        if (picHash[part][c] != 0 && picPatHash[part][c] == ph)
        {
            picShared++;
            return c;
        }
    }
#endif

    // One that was not in this picture, better not in the last either.
    for (int pass = 0; pass < 2 && name == 0; pass++)
    {
        for (int i = 0; i < 256; i++)
        {
            int c = picHand[part] = (picHand[part] + 1) & 0xFF;
            if (c == 0 || picUsed[part][c] == picFrame || (pass == 0 && picUsed[part][c] == (uint16_t)(picFrame - 1)))
                continue;
            name = c;
            if (pass == 1)
                picTaken++;
            break;
        }
    }
    if (name == 0)                                      // None left: the one that looks most like it.
    {
        int d0 = 0x7FFF;
#ifdef PIC_REUSE
        for (int c = 1; c < 256; c++)                   // The pattern most like it, in its own palette.
        {
            uint32_t x = picPatSketch[part][c] ^ sketch;
            x = (x | (x >> 1)) & 0x55555555u;
            int d = __builtin_popcount(x);
            if (picHash[part][c] != 0 && d < d0)
            {
                d0   = d;
                name = c;
            }
        }
        if (name == 0)
            name = 1;
        picFar++;
        return name;
#endif
        for (int c = 1; c < 256; c++)
        {
#ifdef PIC_SPRITES
            if (part == 2 && !(c & 0x40))                       // The sprites' patterns are there.
                continue;
#endif
            int d = picDist(picMean[part][c], mean);
            if (d < d0)
            {
                d0   = d;
                name = c;
            }
        }
        picFar++;
        return name;
    }

#ifndef PIC_REUSE
    pal = picConvert(cell, idx, count, n, pat, &best);
#else
    picPatHash[part][name]   = ph;
    picPatSketch[part][name] = sketch;
#endif
    if (picHash[part][name] != 0)
    {
        uint8_t *p = &picHead[part][picHash[part][name] & 0xFF];
        while (*p != name)
            p = &picNext[part][*p];
        *p = picNext[part][name];
    }
    picHash[part][name]    = h;
    picNext[part][name]    = picHead[part][h & 0xFF];
    picHead[part][h & 0xFF] = (uint8_t)name;
    picPalOf[part][name]   = (uint8_t)pal;
    picSlotErr[part][name] = (uint16_t)(best > 0xFFFF ? 0xFFFF : best);
    picMean[part][name]    = mean;
    uint32_t at = (uint32_t)(PF_PAT + part * 0x1000 + name * 8);
#ifdef PIC_DEFER
    bool later = f18QOn;
    if (!PIC_OLD_WAY && picUsed[part][name] != (uint16_t)(picFrame - 1))   // The screen has none of it: now.
        f18QOn = false;
#endif
    f18Put(cpu, at, pat, 8);
    f18Put(cpu, at + PF_PLANE, &pat[8], 8);
#ifdef PIC_DEFER
    f18QOn = later;
#endif
    return name;
}

// The lines of the buffer that a row of the F18A's shows of a piece. Where it shows none, one that it does.
static bool __func_in_RAM(picRow)(const t_PicSeg *s, int row, const PIC_PIX **line)
{
    int some = -1;

    for (int l = 0; l < 8; l++)
    {
        int y = row * 8 + l - s->vs;
        if (y < 0)
            y += 240;
        line[l] = NULL;
        if (y >= s->from && y < s->from + s->count)
        {
            line[l] = picBuf[y];
            if (some < 0)
                some = l;
        }
    }
    if (some < 0)
        return false;
    for (int l = 0; l < 8; l++)
    {
        if (line[l] == NULL)
            line[l] = line[some];
        else
            some = l;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
// The pieces that scroll together, and where the F18A has them. False: there is no room.
static int __func_in_RAM(picPieces)(t_PicSeg *seg, bool plain)
{
    uint32_t used[2] = { 0, 0x3FC00000 };
#ifdef PIC_MARGIN
    if (picMaskN != 0)
        used[1] = 0x3FFFC000;                                   // PF_MASK.
#endif
    int      segs = 0;

    for (int y = 0; y < PIC_LINES; y++)
    {
        uint8_t hs = plain || !picLine[y].on ? 0 : picLine[y].hs;
        int     v  = plain || !picLine[y].on ? y : picLine[y].v;
        if (segs > 0 && seg[segs - 1].hs == hs && seg[segs - 1].vs + y == v)
        {
            seg[segs - 1].count++;
            continue;
        }
        if (segs == PIC_SPLITS)
            return 0;
        seg[segs].from  = (uint8_t)y;
        seg[segs].count = 1;
        seg[segs].hs    = hs;
        seg[segs].vs    = (int16_t)(v - y);
        segs++;
    }
#ifdef PIC_LARGE_FIRST                                  // The largest has the first place: 29 rows that scroll need the 30.
    uint32_t placed = 0;
    for (int n = 0; n < segs; n++)
    {
        int i = -1;
        for (int j = 0; j < segs; j++)
            if (!((placed >> j) & 1) && (i < 0 || seg[j].count > seg[i].count))
                i = j;
        placed |= 1u << i;
#else
    for (int i = 0; i < segs; i++)
    {
#endif
        t_PicSeg *s = &seg[i];
        int  v0 = s->vs + s->from + 3840, rows = ((v0 & 7) + s->count + 7) >> 3, first = (v0 >> 3) % 30, found = -1;
        if (rows > 30)
            rows = 30;
#ifdef PIC_LARGE_FIRST                                  // The others have the second, and stay there: the first lines' place, written in the blank, is
        for (int q = n > 0; q >= 0 && found < 0; q--)   // too late for the frame that follows (the GPU takes it as the blank starts).
        {
            int page = n > 0 ? q : 0;
#else
        for (int page = 0; page < 2 && found < 0; page++)
        {
#endif
            for (int k = 0; k < 30 && found < 0; k++)
            {
                int  r = (first + k) % 30;
                bool ok = true;
                for (int j = 0; j < rows && ok; j++)
                    ok = !((used[page] >> ((r + j) % 30)) & 1);
                if (ok)
                {
                    found   = r;
                    s->page = (uint8_t)page;
                    for (int j = 0; j < rows; j++)
                        used[page] |= 1u << ((r + j) % 30);
                }
            }
        }
        if (found < 0)
            return 0;
        s->vs = (int16_t)((found * 8 + (v0 & 7) - s->from + 480) % 240);
    }
    return segs;
}

#ifdef PIC_SPRITES
// ---------------------------------------------------------------------------
// Sprites of their own
// ---------------------------------------------------------------------------
// What the system's sprites draw is not put into the picture but kept here, by the line: then the tiles
// have only the background's colours. The boxes that the sprites were in, cut into 16x16, are the F18A's
// sprites (ECM 3), of 7 colours from one of two palettes, 48-55 and 56-63: a sprite's colours go together
// into one of them, or it is two sprites, one of each. What is too far from both, or one too many, is
// drawn into the picture.
//
// Sprite patterns, planes 1K apart: 3000-31FF, 3400-35FF, 3800-39FF, where the third table of tiles has
// only names 40-7F and C0-FF then. Or 2000-29FF with the PICO9918's tiles.
#define PS_CHUNKS           600
#define PS_BOXES            64
#define PS_SLOTS            16
#define PS_AGE              120                                 // Pictures that a colour no sprite has keeps its place.
#define PS_FAR              24                                  // picDist() that is too far off.
#define PS_SMALL            0x3000
#define PS_LARGE            0x2000

typedef struct { uint16_t next; uint8_t col, mask; PIC_PIX px[8]; } t_PicChunk;
typedef struct { int16_t x; uint8_t y0, y1, size; uint32_t key; } t_PicBox;

static t_PicChunk psChunk[PS_CHUNKS];
static uint16_t   psHead[PIC_LINES];
static int        psChunks, psBoxes;
static t_PicBox   psBox[PS_BOXES];
static uint32_t   psSlotHash[PS_SLOTS];
static uint16_t   psSlotUsed[PS_SLOTS];
static bool       psSlotValid[PS_SLOTS];
static uint16_t   psPal[2][8], psPalSeen[2][8];                 // 0xFFFF: free. Entry 0 is see through.
static uint16_t   psFrame;
static uint32_t   psBase = PS_SMALL;
static int        psShown, psDrawn;                             // Sprites, and boxes drawn into the picture.
#ifdef NABU_HOST
static PIC_PIX    psHostPix[PIC_LINES][256];                    // What the sprites show, for the PC build's picture.
static bool       psHostOn[PIC_LINES][256];
#endif

static void picSprForget(uint32_t base)
{
    psBase = base;
    memset(psSlotValid, 0, sizeof(psSlotValid));
}

static void picSprClear(void)
{
    memset(psHead, 0xFF, sizeof(psHead));
    psChunks = psBoxes = 0;
}

// A line starts. At line 0, nothing is kept for any.
static void __func_in_RAM(picSprLine)(int y)
{
    if (y == 0)
        picSprClear();
}

// A sprite's dot of the picture at line y.
static void __func_in_RAM(picSprPut)(int y, int x, PIC_PIX v)
{
    uint16_t at = psHead[y];
    uint8_t  col = (uint8_t)(x >> 3);

    while (at != 0xFFFF && psChunk[at].col != col)
        at = psChunk[at].next;
    if (at == 0xFFFF)
    {
        if (psChunks == PS_CHUNKS)
        {
            picBuf[y][x] = v;
            return;
        }
        at = (uint16_t)psChunks++;
        psChunk[at].next = psHead[y];
        psChunk[at].col  = col;
        psChunk[at].mask = 0;
        psHead[y] = at;
    }
    psChunk[at].mask |= (uint8_t)(0x80 >> (x & 7));
    psChunk[at].px[x & 7] = v;
}

// The box that a sprite is in at line y: key says which it is, the same in the lines after.
static void __func_in_RAM(picSprBox)(int y, int x, int size, uint32_t key)
{
    for (int i = psBoxes - 1; i >= 0 && i >= psBoxes - 16; i--)
    {
        t_PicBox *b = &psBox[i];
        if (b->key == key && b->y1 == y - 1 && y - b->y0 < b->size)
        {
            b->y1 = (uint8_t)y;
            return;
        }
    }
    if (psBoxes == PS_BOXES)
        return;
    t_PicBox *b = &psBox[psBoxes++];
    b->x    = (int16_t)x;
    b->y0   = b->y1 = (uint8_t)y;
    b->size = (uint8_t)size;
    b->key  = key;
}

// All that is kept goes into the picture.
static void __func_in_RAM(picSprFlatten)(void)
{
    for (int y = 0; y < PIC_LINES; y++)
    {
        for (uint16_t at = psHead[y]; at != 0xFFFF; at = psChunk[at].next)
        {
            t_PicChunk *c = &psChunk[at];
            for (int k = 0; k < 8; k++)
            {
                if (c->mask & (0x80 >> k))
                    picBuf[y][c->col * 8 + k] = c->px[k];
            }
            c->mask = 0;
        }
    }
}

// The colours of a box's dots (also those that another box has), and how many of each.
static int __func_in_RAM(picSprBoxColours)(const t_PicBox *b, uint16_t *rgb, uint16_t *count)
{
    int n = 0;

    for (int y = b->y0; y <= b->y1; y++)
    {
        for (uint16_t at = psHead[y]; at != 0xFFFF; at = psChunk[at].next)
        {
            const t_PicChunk *c = &psChunk[at];
            int d = c->col * 8 - b->x;
            if (d <= -8 || d >= b->size)
                continue;
            for (int k = 0; k < 8; k++)
            {
                if (!(c->mask & (0x80 >> k)) || d + k < 0 || d + k >= b->size)
                    continue;
                uint16_t v = picRgb[c->px[k]];
                int      i = 0;
                while (i < n && rgb[i] != v)
                    i++;
                if (i == n)
                {
                    if (n == 16)
                        continue;
                    rgb[n]     = v;
                    count[n++] = 0;
                }
                count[i]++;
            }
        }
    }
    return n;
}

// Can palette p's entry k be given to another colour? If no sprite has had it for a while: giving away
// those that only this picture does not have makes more go into the picture, not fewer.
static inline bool picSprFree(int p, int k)
{
    return psPal[p][k] == 0xFFFF || (uint16_t)(psFrame - psPalSeen[p][k]) > PS_AGE;
}

// Puts colour v into palette p. False: no room.
static bool __func_in_RAM(picSprAdd)(int p, uint16_t v)
{
    int k, old = 0;

    for (k = 1; k < 8; k++)
    {
        if (psPal[p][k] == v)
        {
            psPalSeen[p][k] = psFrame;
            return true;
        }
    }
    for (k = 1; k < 8; k++)                             // A free one, else the one not wanted for longest.
    {
        if (psPal[p][k] == 0xFFFF)
        {
            old = k;
            break;
        }
        if (picSprFree(p, k) && (old == 0 || (uint16_t)(psFrame - psPalSeen[p][k]) > (uint16_t)(psFrame - psPalSeen[p][old])))
            old = k;
    }
    if (old == 0)
        return false;
    psPal[p][old]     = v;
    psPalSeen[p][old] = psFrame;
    return true;
}

// The palettes: a box's colours go into the one that has most of them or room for them, what does not
// fit there into the other. Colours stay where they are while sprites have them, so that most patterns
// stay the same.
static void __func_in_RAM(picSprColours)(void)
{
    for (int b = 0; b < psBoxes; b++)                   // Those that are there and still wanted.
    {
        uint16_t rgb[16], count[16];
        int      n = picSprBoxColours(&psBox[b], rgb, count);
        for (int i = 0; i < n; i++)
        {
            for (int p = 0; p < 2; p++)
            {
                for (int k = 1; k < 8; k++)
                {
                    if (psPal[p][k] == rgb[i])
                        psPalSeen[p][k] = psFrame;
                }
            }
        }
    }
    for (int b = 0; b < psBoxes; b++)
    {
        uint16_t rgb[16], count[16];
        int      n = picSprBoxColours(&psBox[b], rgb, count), best = 0, bestOver = 99, bestMiss = 99;
        if (n == 0)
            continue;
        for (int p = 0; p < 2; p++)
        {
            int miss = 0, free = 0;
            for (int k = 1; k < 8; k++)
                free += picSprFree(p, k);
            for (int i = 0; i < n; i++)
            {
                int k = 1;
                while (k < 8 && psPal[p][k] != rgb[i])
                    k++;
                miss += k == 8;
            }
            int over = miss > free ? miss - free : 0;
            if (over < bestOver || (over == bestOver && miss < bestMiss))
            {
                best     = p;
                bestOver = over;
                bestMiss = miss;
            }
        }
        for (;;)                                        // The most frequent first.
        {
            int i = -1;
            for (int j = 0; j < n; j++)
            {
                if (count[j] > 0 && (i < 0 || count[j] > count[i]))
                    i = j;
            }
            if (i < 0)
                break;
            count[i] = 0;
            if (!picSprAdd(best, rgb[i]))               // Else the other, where the sprite is cut in two.
                (void)picSprAdd(best ^ 1, rgb[i]);
        }
    }
}

// Palette p's entry for a colour, and how far off it is.
static int __func_in_RAM(picSprEntry)(int p, uint16_t v, int *far)
{
    int best = 1, d0 = 0x7FFF;

    for (int k = 1; k < 8; k++)
    {
        if (psPal[p][k] == 0xFFFF)
            continue;
        if (psPal[p][k] == v)
            return k;
        int d = picDist(psPal[p][k], v);
        if (d < d0)
        {
            d0   = d;
            best = k;
        }
    }
    if (d0 > *far)
        *far = d0;
    return best;
}

// A sprite of palette pal for the dots of mask[] (px[] has their numbers). False: no room.
static bool __func_in_RAM(picSprOne)(t_Z80CPU *cpu, PIC_PIX px[16][16], const uint16_t *mask, int h, int pal, int x0, int y0, uint8_t *sat, int *nsat)
{
    uint8_t out[3][32];
    int     slot = -1;

    if (*nsat == 32)
        return false;
    memset(out, 0, sizeof(out));
    for (int r = 0; r < h; r++)
    {
        for (int x = 0; x < 16; x++)
        {
            if (!(mask[r] & (0x8000 >> x)))
                continue;
            int     unused = 0;
            uint8_t e = (uint8_t)picSprEntry(pal, picRgb[px[r][x]], &unused), bit = (uint8_t)(0x80 >> (x & 7));
            int     w = r + ((x & 8) << 1);
            if (e & 1) out[0][w] |= bit;
            if (e & 2) out[1][w] |= bit;
            if (e & 4) out[2][w] |= bit;
        }
    }
    uint32_t hash = 2166136261u;
    const uint8_t *all = (const uint8_t *)out;
    for (int e = 0; e < 96; e++)
        hash = (hash ^ all[e]) * 16777619u;
    for (int s = 0; s < PS_SLOTS && slot < 0; s++)
    {
        if (psSlotValid[s] && psSlotHash[s] == hash)
            slot = s;
    }
    if (slot < 0)
    {
        uint16_t age = 0;
        for (int s = 0; s < PS_SLOTS; s++)
        {
            uint16_t a = psSlotValid[s] ? (uint16_t)(psFrame - psSlotUsed[s]) : 0xFFFF;
            if (a > age)
            {
                age  = a;
                slot = s;
            }
        }
        if (slot < 0)
            return false;
#ifdef PIC_DEFER
        bool later = f18QOn;
        if (!psSlotValid[slot] || psSlotUsed[slot] != (uint16_t)(psFrame - 1))
            f18QOn = false;
#endif
        psSlotValid[slot] = true;
        psSlotHash[slot]  = hash;
        for (int p = 0; p < 3; p++)
            f18Put(cpu, psBase + (uint32_t)p * 0x400 + (uint32_t)slot * 32, out[p], 32);
#ifdef PIC_DEFER
        f18QOn = later;
#endif
    }
    psSlotUsed[slot] = psFrame;
    uint8_t *e = &sat[*nsat * 4];
    e[0] = (uint8_t)y0;
    e[1] = (uint8_t)(x0 < 0 ? x0 + 32 : x0);
    e[2] = (uint8_t)(slot * 4);
    e[3] = (uint8_t)(0x10 | ((6 + pal) << 1) | (x0 < 0 ? 0x80 : 0));
    (*nsat)++;
    return true;
}

// The F18A's sprites for the picture, before the tiles are made of it.
static void __func_in_RAM(picSprites)(t_Z80CPU *cpu)
{
    uint8_t sat[128];
    int     nsat = 0;

    psFrame++;
    picSprColours();
    psShown = psDrawn = 0;
#ifdef NABU_HOST
    memset(psHostOn, 0, sizeof(psHostOn));
#endif
    for (int b = 0; b < psBoxes; b++)
    {
        const t_PicBox *box = &psBox[b];
        for (int by = 0; by < box->size && box->y0 + by <= box->y1; by += 16)
        {
            for (int bx = 0; bx < box->size; bx += 16)
            {
                PIC_PIX  px[16][16];
                uint16_t rows[16], part[2][16];
                int      x0 = box->x + bx, y0 = box->y0 + by, h = box->y1 - y0 + 1, dots = 0;
                if (h > 16)
                    h = 16;
                if (x0 < -32 || x0 > 255)
                    continue;
                memset(rows, 0, sizeof(rows));
                for (int r = 0; r < h; r++)
                {
                    for (uint16_t at = psHead[y0 + r]; at != 0xFFFF; at = psChunk[at].next)
                    {
                        t_PicChunk *c = &psChunk[at];
                        int d = c->col * 8 - x0;
                        if (c->mask == 0 || d <= -8 || d >= 16)
                            continue;
                        for (int k = 0; k < 8; k++)
                        {
                            int x = d + k;
                            if (!(c->mask & (0x80 >> k)) || x < 0 || x >= 16)
                                continue;
                            c->mask &= (uint8_t)~(0x80 >> k);
                            px[r][x] = c->px[k];
                            rows[r] |= (uint16_t)(0x8000 >> x);
                            dots++;
                        }
                    }
                }
                if (dots == 0)
                    continue;
                // One palette if it has them all, else each dot in the one that has it.
                int far1[2] = { 0, 0 }, far = 0, pal = 0;
                for (int r = 0; r < h; r++)
                {
                    for (int x = 0; x < 16; x++)
                    {
                        if (!(rows[r] & (0x8000 >> x)))
                            continue;
                        uint16_t v = picRgb[px[r][x]];
                        int      f[2] = { 0, 0 };
                        for (int p = 0; p < 2; p++)
                        {
                            (void)picSprEntry(p, v, &f[p]);
                            if (f[p] > far1[p])
                                far1[p] = f[p];
                        }
                    }
                }
                pal = far1[1] < far1[0] ? 1 : 0;
                bool split = far1[pal] > PS_FAR;
                memset(part, 0, sizeof(part));
                if (split)
                {
                    for (int r = 0; r < h; r++)
                    {
                        for (int x = 0; x < 16; x++)
                        {
                            if (!(rows[r] & (0x8000 >> x)))
                                continue;
                            int f[2] = { 0, 0 };
                            for (int p = 0; p < 2; p++)
                                (void)picSprEntry(p, picRgb[px[r][x]], &f[p]);
                            int q = f[1] < f[0] ? 1 : 0;
                            part[q][r] |= (uint16_t)(0x8000 >> x);
                            if (f[q] > far)
                                far = f[q];
                        }
                    }
                }
                else
                {
                    far = far1[pal];
                    memcpy(part[pal], rows, sizeof(rows));
                }
                bool ok = far <= PS_FAR;
                if (ok)
                {
                    int used = nsat;
                    for (int p = 0; p < 2 && ok; p++)
                    {
                        bool any = false;
                        for (int r = 0; r < h; r++)
                            any = any || part[p][r] != 0;
                        if (any)
                            ok = picSprOne(cpu, px, part[p], h, p, x0, y0, sat, &nsat);
                    }
                    if (!ok)
                        nsat = used;                    // Not half of it.
                }
                if (!ok)                                // Into the picture.
                {
                    for (int r = 0; r < h; r++)
                    {
                        for (int x = 0; x < 16; x++)
                        {
                            if ((rows[r] & (0x8000 >> x)) && x0 + x >= 0 && x0 + x < 256)
                                picBuf[y0 + r][x0 + x] = px[r][x];
                        }
                    }
                    psDrawn++;
                    continue;
                }
#ifdef NABU_HOST
                for (int r = 0; r < h; r++)
                {
                    for (int x = 0; x < 16; x++)
                    {
                        if ((rows[r] & (0x8000 >> x)) && x0 + x >= 0 && x0 + x < 256)
                        {
                            psHostOn[y0 + r][x0 + x]  = true;
                            psHostPix[y0 + r][x0 + x] = px[r][x];
                        }
                    }
                }
#endif
                psShown++;
            }
        }
    }
    picSprFlatten();                                    // Outside the boxes.
    for (int i = nsat * 4; i < 128; i += 4)
    {
        sat[i]     = 240;
        sat[i + 1] = sat[i + 2] = 0;
        sat[i + 3] = 0x10;
    }
    f18Put(cpu, PF_SAT, sat, 128);
    for (int p = 0; p < 2; p++)
    {
        for (int k = 0; k < 8; k++)
            picPal[48 + p * 8 + k] = psPal[p][k] == 0xFFFF ? 0 : psPal[p][k];
    }
}
#endif

static const uint8_t picGpu[] = {                       // As NabuNes.c's.
    0x04, 0xC1, 0xD0, 0x60, 0x70, 0x00, 0x02, 0x81, 0xEF, 0x00, 0x14, 0x14, 0x94, 0x81, 0x16, 0x10, 0xC0, 0xC2, 0x05, 0x83,
    0xD8, 0x33, 0x60, 0x1B, 0xD8, 0x33, 0x60, 0x1C, 0xD8, 0x33, 0x60, 0x02, 0xD8, 0x33, 0x60, 0x04, 0xD8, 0x33, 0x60, 0x01,
    0xD8, 0x33, 0x60, 0x1D, 0x02, 0x22, 0x00, 0x08, 0x03, 0x40, 0x10, 0xE6, 0x02, 0x02, PF_SPLIT >> 8, PF_SPLIT & 0xFF, 0x10, 0xEB
};
#define PIC_GPU_START       0x34

#ifdef NAPP_PLUGIN
// ---------------------------------------------------------------------------
// A TMS9918A (a plugin's, when there is no F18A or PICO9918): the picture as Graphics II (NabuG2.inl). picTmsTop and
// picTmsH are the lines of picBuf that are the picture (a driver's, before its first picture, or as it changes): 192
// or fewer are shown as they are, in the middle, more are made 192. Its work is NabuPic's (bank 0), which a TMS9918A
// does not need.
// ---------------------------------------------------------------------------
#include "NabuG2.inl"
#define PIC_TMS
static bool      picTms;
static int       picTmsTop = 0, picTmsH = PIC_LINES;
#ifdef PIC_TMS_ROWS
static uint8_t   picTmsRow[192];                        // The driver says which line of picBuf each of the 192 is.
#endif

static void __func_in_RAM(picTmsShow)(t_Z80CPU *cpu)
{
    uint8_t idx[PIC_COLOURS], line[256];
    int     top = picTmsTop, h = picTmsH < 1 ? 1 : picTmsH, off = h < 192 ? (192 - h) / 2 : 0;

    for (int i = 0; i < PIC_COLOURS; i++)
        idx[i] = g2Near(picRgb[i]);
    picRgbNew = false;
    for (int y = 0; y < 192; y++)
    {
        int sy = h <= 192 ? y - off : y * h / 192;
#ifdef PIC_TMS_ROWS
        sy = picTmsRow[y] - top;
#endif
        if (sy < 0 || sy >= h || top + sy >= PIC_LINES)
            memset(line, 1, sizeof(line));
        else
        {
            const PIC_PIX *src = picBuf[top + sy];
            for (int x = 0; x < 256; x++)
                line[x] = idx[src[x] % PIC_COLOURS];
        }
        g2Put(y, line);
    }
    g2Shown(cpu);
}
#endif

#ifdef PIC_BIG
static void picBigLeave(t_Z80CPU *cpu);
#endif

// The F18A's registers, the GPU's program and the first line's.
static void picRegs(t_Z80CPU *cpu)
{
    uint8_t sat[128];

#ifdef PIC_TMS
    if (picTms)
    {
        g2Start(cpu);
        return;
    }
#endif
    f18Unlock(cpu);
    f18RegNow(cpu, 1, 0x80);
    f18RegNow(cpu, 15, 0);
    f18RegNow(cpu, 48, 1);
    f18RegNow(cpu, 0, 0x00);
    f18RegNow(cpu, 2, 0);
    f18RegNow(cpu, 3, 0x0400 >> 6);
    f18RegNow(cpu, 4, PF_PAT >> 11);
    f18RegNow(cpu, 5, PF_SAT >> 7);
#ifdef PIC_SPRITES
    f18RegNow(cpu, 6, PS_SMALL >> 11);
    picSprForget(PS_SMALL);
    memset(psPal, 0xFF, sizeof(psPal));
    picSprClear();
#else
    f18RegNow(cpu, 6, 0);
#endif
    f18RegNow(cpu, 7, 0);
    for (uint8_t r = 24; r <= 28; r++)
        f18RegNow(cpu, r, 0);
    f18RegNow(cpu, 29, 0x40);                           // Tile planes 2K apart, sprites' 1K.
#ifdef PIC_SPRITES
    f18RegNow(cpu, 30, 31);
#else
    f18RegNow(cpu, 30, 4);
#endif
    f18RegNow(cpu, 31, 0);
    f18RegNow(cpu, 49, 0x6B);                           // 30 rows, ECM 2 tiles.
    f18RegNow(cpu, 51, 32);
    for (int i = 0; i < 128; i += 4)
    {
        sat[i]     = 240;
        sat[i + 1] = sat[i + 2] = 0;
        sat[i + 3] = 0x10;
    }
    f18Put(cpu, PF_SAT, sat, 128);
    f18Put(cpu, PF_GPU, picGpu, sizeof(picGpu));
    f18RegNow(cpu, 50, 0x43);                           // GPU at every line, attributes by place.
    uint8_t first[9] = { 0xFF, 0, 0, 0, PF_PAT >> 11, 0x80, 0x40, 0, 0xFF };
    f18Put(cpu, PF_SPLIT, first, 9);
    f18RegNow(cpu, 54, (PF_GPU + PIC_GPU_START) >> 8);
    f18RegNow(cpu, 55, (PF_GPU + PIC_GPU_START) & 0xFF);
}

// Colours and names from the start.
static void picForget(void)
{
    memset(picHash, 0, sizeof(picHash));
    memset(picHead, 0, sizeof(picHead));
    memset(picNext, 0, sizeof(picNext));
    memset(picUsed, 0, sizeof(picUsed));
    memset(picMean, 0, sizeof(picMean));
    memset(picHand, 0, sizeof(picHand));
    for (int p = 0; p < PIC_PALS; p++)
    {
        for (int i = 0; i < PIC_COLOURS; i++)
            picNear[p][i] = PIC_UNKNOWN;
    }
    picMembers = 0;
    picDesign  = true;
    picWait    = 0;
    picFrame   = 1000;
    picErr0    = picSpread0 = 0xFFFFFFFF;
    picRgbNew  = true;
    picDesigns = picStill = picPlain = picFull = 0;
    picSpread  = 0;
}

#ifdef PIC_HEAL
static uint16_t picHealAt;                              // Where picHeal() is.
#endif

static void picStart(t_Z80CPU *cpu)
{
    // Little used: in PSRAM. There are no programs from the HCCA now.
    uint8_t *work = &cpu->_z80PSRAM->RAM[NABU_HCCA_BANK * MEMORY_PAGE_SIZE];
    picMember = (void *)work;
    picPool   = (void *)(work + PIC_MEMBERS * 8);
    picCell   = (void *)(work + PIC_MEMBERS * 8 + PIC_POOL * 4);
    picSeen   = (void *)(work + PIC_MEMBERS * 8 + PIC_POOL * 4 + 960 * 4);
    picCellErr = picSeen + 960;
#ifdef PIC_TMS
    picTms = !NabuF18A_Present(cpu);
    if (picTms)
        g2Init(work);
#endif

#ifdef PIC_DEFER
    f18QLen = 0;
    f18QOn  = false;
#endif
    memset(phys, 0, 0x4000);                            // Its size: phys is a pointer in a plugin (napp_fw.h).
#ifdef PIC_HEAL
    picHealAt = 0;
#endif
    memset(physRegKnown, 0, sizeof(physRegKnown));
    memset(physPal, 0xFF, sizeof(physPal));
    memset(picBuf, 0, sizeof(picBuf));
    memset(picLine, 0, sizeof(picLine));
    memset(picPal, 0, sizeof(picPal));
    picForget();

    picRegs(cpu);
}

#ifdef PIC_BIG
#include "NabuBigGpu.h"
#define BIG_CELLS           400                                 // In a picture, at most.
#define BIG_AGAIN           8                                   // Of those that did not change.
#define BIG_SPARE           24                                  // Names of a table that are not needed, for picBigFew().
static bool       picBig, picBigNew, picBigShown;
static int        picBigMore, picBigSeen = -1, picBigHold, picBigNext, picBigAgain, picBigTry;
static uint8_t    picBigTail;
typedef struct { uint32_t hash[960]; } t_PicBig;                // Where picHash, picHead and picNext are. picFind() clears them.
_Static_assert(sizeof(t_PicBig) <= sizeof(picShare.hash) + sizeof(picShare.head) + sizeof(picShare.next), "too big");
#define bigHash             (((t_PicBig *)(void *)&picShare.hash)->hash)
#define bigErr              (&picShare.used[0][0])              // And picSlotErr.

static bool picBigCan(t_Z80CPU *cpu)
{
    f18RegNow(cpu, 15, 1);
    uint8_t id = Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    f18RegNow(cpu, 15, 0);
    return (id & 0xF8) == 0xE8;
}

static void picBigEnter(t_Z80CPU *cpu)
{
    uint8_t name[32], zero[32] = { 0 };

    if (!picBigCan(cpu))
    {
        picBigHold = 1 << 30;
        return;
    }
    f18RegNow(cpu, 50, 0);
    f18RegNow(cpu, 1, 0x80);
    for (int row = 0; row < 30; row++)
    {
        for (int c = 0; c < 32; c++)
            name[c] = (uint8_t)((row & 7) * 32 + c);
        f18Put(cpu, row * 32u, name, 32);
        f18Put(cpu, 0x400 + row * 32u, zero, 32);
    }
    f18Put(cpu, PB_GPU, bigGpu, sizeof(bigGpu));
    f18Put(cpu, PB_TAIL, zero, 1);
    f18RegNow(cpu, 27, 0);
    f18RegNow(cpu, 28, 0);
    f18RegNow(cpu, 2, 0);
    f18RegNow(cpu, 3, 0x0400 >> 6);
    f18RegNow(cpu, 4, PB_PAT >> 11);
    f18RegNow(cpu, 29, 0x40);
#ifdef PIC_SPRITES
    f18RegNow(cpu, 6, PS_LARGE >> 11);
    picSprForget(PS_LARGE);
#endif
    f18RegNow(cpu, 50, 0x43);
    f18RegNow(cpu, 54, PB_START >> 8);
    f18RegNow(cpu, 55, PB_START & 0xFF);
    memset(&picShare.hash, 0, sizeof(t_PicBig));
    memset(bigErr, 0, 960 * 2);
    picBig     = picBigNew = true;
    picBigTail = 0;
    picBigNext = picBigMore = 0;
    picBigTry  = 64;
}

static void picBigLeave(t_Z80CPU *cpu)
{
    uint8_t zero[32] = { 0 };

    if (!picBig)
        return;
    picBig = false;
    f18RegNow(cpu, 50, 0);
    memset(&phys[PB_PAT], 0xFF, 0x1000);                        // What the GPU wrote.
    for (int k = 0; k < 0x1000; k += 32)
        f18Put(cpu, (uint32_t)(PB_PAT + k), zero, 32);
    picForget();
    picRegs(cpu);
}

#ifdef PIC_HEAL
// A real F18A has been seen to miss a write now and then (Gauntlet's panel, on hardware). f18Put() writes only
// what differs from phys[], so what it missed would stay wrong for good. PIC_HEAL bytes of VRAM are written
// again from phys[] every picture: all 16K in 16384 / PIC_HEAL pictures, and then the palette. Not while a
// PICO9918's GPU has the patterns (PIC_BIG): it writes VRAM that phys[] does not know.

static void __func_in_RAM(picHeal)(t_Z80CPU *cpu)
{
#ifdef PIC_TMS
    if (picTms)
        return;
#endif
#ifdef PIC_BIG
    if (picBig)
        return;
#endif
#ifdef PIC_DEFER
    if (f18QLen != 0)                                   // phys[] has the new picture, VRAM not yet: not now.
        return;
#endif
    uint32_t at = picHealAt;
    f18Ctl(cpu, (uint8_t)at);
    f18Ctl(cpu, (uint8_t)(0x40 | (at >> 8)));
    for (uint32_t i = 0; i < PIC_HEAL; i++)
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, phys[at + i]);
    picHealAt = (uint16_t)((at + PIC_HEAL) & 0x3FFF);
    if (picHealAt != 0)
        return;
    for (int i = 0; i < 64; i++)
    {
        if (physPal[i] == 0xFFFF)                       // Not set yet.
            continue;
        int end = i + 1;
        while (end < 64 && physPal[end] != 0xFFFF)
            end++;
        f18Colour(cpu, (uint8_t)i, &physPal[i], end - i);
        i = end;
    }
}
#endif

// Is there room for the tiles now, as picShow() puts them in its tables: a row in one table, the next
// table for rows that do not fit, with some to spare.
static bool picBigFew(void)
{
    uint32_t seen[128];
    int      part = 0, n = 0;

    memset(seen, 0, sizeof(seen));
    for (int row = 0; row < 30; row++)
    {
        int more = 0;
        uint32_t bit[32];
        for (int c = 0; c < 32; c++)
        {
            uint32_t h = bigHash[row * 32 + c];
            if (h == 0)                                         // Not known now.
                return false;
            h = (h * 0x9E3779B1u) >> 20;                        // A bit of 4096 for it: some are the same.
            bit[c] = h;
            if (!((seen[h >> 5] >> (h & 31)) & 1))
            {
                more++;
                seen[h >> 5] |= 1u << (h & 31);
            }
        }
        if (n + more > 255 - BIG_SPARE)
        {
            if (++part == PIC_PARTS)
                return false;
            memset(seen, 0, sizeof(seen));
            more = 0;
            for (int c = 0; c < 32; c++)
            {
                uint32_t h = bit[c];
                more += !((seen[h >> 5] >> (h & 31)) & 1);
                seen[h >> 5] |= 1u << (h & 31);
            }
            n = 0;
        }
        n += more;
    }
    return true;
}

static void __func_in_RAM(picBigTiles)(t_Z80CPU *cpu, const t_PicSeg *s)
{
    const PIC_PIX *line[8];
    uint16_t       cell[64], idx[64];
    uint8_t        count[64], block[20];
    int            cells = 0, batch = 0, row = picBigNext, most = picBigNew ? 960 : BIG_CELLS;
    bool           full = false;

    for (int i = 0; i < BIG_AGAIN; i++)
    {
        bigHash[picBigAgain] = 0;
        picBigAgain = picBigAgain == 959 ? 0 : picBigAgain + 1;
    }
    for (int k = 0; k < 30 && !full; k++, row = row == 29 ? 0 : row + 1)
    {
        uint8_t attr[32];
        picBigNext = row;
        (void)picRow(s, row, line);
        memcpy(attr, &phys[0x400 + row * 32], 32);
        for (int c = 0; c < 32; c++)
        {
            int      at = row * 32 + c;
            uint32_t h  = picGather(line, c * 8, cell), err;
            if (h == bigHash[at])
                continue;
            if (cells == most)
            {
                full = true;
                break;
            }
            cells++;
            bigHash[at] = h;
            int n   = picCountUp(cell, idx, count);
            attr[c] = (uint8_t)picConvert(cell, idx, count, n, &block[4], &err);
            bigErr[at] = (uint16_t)(err > 0xFFFF ? 0xFFFF : err);
            uint32_t to = (uint32_t)(PB_FAR + row * 512 + c * 8);
            block[0] = (uint8_t)(to >> 8);
            block[1] = block[3] = (uint8_t)to;
            block[2] = (uint8_t)((to >> 8) + 1);
            f18Put(cpu, (uint32_t)(PB_RING + picBigTail * 20), block, 20);
            picBigTail++;
            if (++batch == 32)
            {
                batch = 0;
                f18Put(cpu, PB_TAIL, &picBigTail, 1);
            }
        }
        f18Put(cpu, 0x400 + row * 32u, attr, 32);
    }
    if (batch > 0)
        f18Put(cpu, PB_TAIL, &picBigTail, 1);
    picBigMore = full ? picBigMore + 1 : 0;
    if (!full && picBigNew)
    {
        picBigNew = false;
        f18RegNow(cpu, 1, 0xC0);
    }
    // Only for a picture that is all there, the first one after new palettes not.
    if (full)
        return;
    picErr = 0;
    for (int i = 0; i < 960; i++)
        picErr += bigErr[i];
    if (picBigSeen != picDesigns)
    {
        picBigSeen = picDesigns;
        picErr0    = picErr;
        return;
    }
    if (picErr < picErr0)
        picErr0 = picErr;
    if (picErr > picErr0 + picErr0 / 2 + 20000)
        picDesign = true;
}
#endif

#ifdef PIC_MARGIN
static void __attribute__((noinline)) picMask(t_Z80CPU *cpu)
{
    static const uint8_t none[64];
    if (picMaskN == 0 || picBig)
    {
        f18Reg(cpu, 31, 0);
        return;
    }
    for (int i = 0; i < picMaskN * 2; i += 64)
        f18Put(cpu, PF_MASK + (uint32_t)i, none, (uint32_t)(picMaskN * 2 - i < 64 ? picMaskN * 2 - i : 64));
    f18Reg(cpu, 32, PF_MASK >> 6);
    f18Reg(cpu, 33, 0);
    f18Reg(cpu, 34, picMaskTop);
    f18Reg(cpu, 35, 8);
    f18Reg(cpu, 36, picMaskN);
    f18Reg(cpu, 31, 0xCC);                                      // On, before the tiles, all of it colour 48:
    picPal[48] = picRgb[picBorder];                             // a sprite's that is see through.
}
#endif

#ifdef PIC_DEFER
// What was queued last, from from on, goes out first. The lines' scroll is read just before each piece's first line, the
// names are further down by the time the screen is: they go out from the top, faster than it is drawn. Last, as it is
// made, a picture of many writes (3000 are 3.4 ms) was seen a frame long with its new names where the old ones had been:
// at the left and right ends, tiles of both (RoboCop).
static void __attribute__((noinline)) picQFirst(uint32_t from)
{
    uint8_t  part[PIC_SPLITS * 8 + 64];
    uint32_t n = f18QLen - from;
    if (PIC_OLD_WAY || !f18QOn || from == 0 || n == 0 || n > sizeof(part))
        return;
    memcpy(part, &f18Q[from], n);
    memmove(&f18Q[n], f18Q, from);
    memcpy(f18Q, part, n);
}
#endif

#ifdef PIC_OUT
// The lines that show a name's pattern (part, name), a row of names (page, row): first and last, 0xFF none (picSched).
// [0] the picture being made, [1] the one before it, on the screen.
// Not in SRAM (a plugin with a far part has them there: Gauntlet, C64 fit in SRAM only so). All set before they are read.
#ifdef NABU_HOST
#define PIC_FAR_DATA
#else
#define PIC_FAR_DATA        __attribute__((section(".psram.picsched")))
#endif
static uint8_t picNameLo[2][PIC_PARTS][256] PIC_FAR_DATA, picNameHi[2][PIC_PARTS][256] PIC_FAR_DATA;
static uint8_t picRowLo[2][2][30] PIC_FAR_DATA, picRowHi[2][2][30] PIC_FAR_DATA;
static bool    picSched;                                         // NABU_HOST: going, a line at a time.

static void picMapsNone(int k)
{
    memset(picNameLo[k], 0xFF, sizeof(picNameLo[k]));
    memset(picNameHi[k], 0, sizeof(picNameHi[k]));
    memset(picRowLo[k], 0xFF, sizeof(picRowLo[k]));
    memset(picRowHi[k], 0, sizeof(picRowHi[k]));
}

static inline void picMapAdd(uint8_t *lo, uint8_t *hi, int y)
{
    if (y < *lo)
        *lo = (uint8_t)y;
    if (y > *hi)
        *hi = (uint8_t)y;
}
#endif

static void __func_in_RAM(picShow)(t_Z80CPU *cpu)
{
    static t_PicSeg seg[PIC_SPLITS];
    static uint8_t  linePart[PIC_LINES];
    const PIC_PIX  *line[8];
    uint16_t        cell[64];
    uint8_t         split[PIC_SPLITS * 8 + 1];
    int             segs, splits = 0;
    bool            plain = picPlain > 0;

#ifdef PIC_TMS
    if (picTms)
    {
        picTmsShow(cpu);
        return;
    }
#endif
#ifdef PIC_SPRITES
    picSprites(cpu);
#endif
    if (picFull > 0)
        picFull--;
#ifdef PIC_BIG
    if (picBigHold > 0)
        picBigHold--;
    if (picBig && (picBigMore > 30 || (--picBigTry <= 0 && picBigFew())))
    {
        picBigHold = picBigMore > 30 ? 600 : 0;                 // Everything moves: rather less of it, but faster.
        picBigLeave(cpu);
    }
    if (picBigTry <= 0)
        picBigTry = 64;
    if (!picBig && picBigHold == 0 && picFar > 0 && picSegs == 1)
    {
#ifdef PIC_DEFER
        f18QFlush(cpu);                                         // The GPU's way has its own time.
#endif
        picBigEnter(cpu);
    }
    plain = plain || picBig;
#endif
#ifdef PIC_MARGIN
    picMask(cpu);
#endif
    segs = plain ? 0 : picPieces(seg, false);

    if (segs == 0)
        segs = picPieces(seg, true);
    picFrame++;
    if (picFrame == 0)
        picFrame = 1;
    picFar = 0;
#ifdef PIC_REUSE
    picShared = 0;
#endif
#ifdef PIC_KEEP
    picKeepFar = 0;
#endif
    if (picPlain > 0)
        picPlain--;

    if (picWait > 0)
        picWait--;
    if (picDesign && picWait == 0)
    {
        // The colours of all cells, each kind of them once.
        int cells = 0, pool = 0;
        for (int i = 0; i < segs; i++)
        {
            for (int row = 0; row < 30; row++)
            {
                if (!picRow(&seg[i], row, line))
                    continue;
                for (int c = 0; c < 32 && cells < 960; c++)
                {
                    uint16_t idx[64];
                    uint8_t  count[64];
                    uint32_t h = picGather(line, (c * 8 - seg[i].hs) & 255, cell);
                    int      same = 0;
                    while (same < cells && picSeen[same] != h)
                        same++;
                    if (same < cells)
                        continue;
                    int n = picCountUp(cell, idx, count);
                    if (pool + n > PIC_POOL)
                        continue;
                    picSeen[cells]      = h;
                    picCell[cells].from = (uint16_t)pool;
                    picCell[cells].n    = (uint8_t)n;
                    picCell[cells].pal  = 0;
                    for (int k = 0; k < n; k++, pool++)
                    {
                        picPool[pool].idx   = idx[k];
                        picPool[pool].count = count[k];
                    }
                    cells++;
                }
            }
        }
        picFind(cells);
    }
    picColours(cpu);
#ifdef PIC_BIG
    if (picBig)
    {
        picBigTiles(cpu, &seg[0]);
        picSegs = 1;
        return;
    }
#endif

    // The names. If there are too many, it is the middle of the picture that shows it.
#ifdef PIC_OUT
    memcpy(picNameLo[1], picNameLo[0], sizeof(picNameLo[0]));
    memcpy(picNameHi[1], picNameHi[0], sizeof(picNameHi[0]));
    memcpy(picRowLo[1], picRowLo[0], sizeof(picRowLo[0]));
    memcpy(picRowHi[1], picRowHi[0], sizeof(picRowHi[0]));
    picMapsNone(0);
#endif
    int part = 0;
    memset(picCount, 0, sizeof(picCount));
    memset(linePart, 0, sizeof(linePart));
#ifdef PIC_SPRITES
    for (int c = 1; c < 256; c++)                       // Where the sprites' patterns are.
    {
        if (!(c & 0x40))
        {
            picUsed[2][c] = picFrame;
            picCount[2]++;
        }
    }
#endif
    picErr = 0;
#ifdef PIC_KEEP
    int keepLeft = 0;                                   // Kept tiles in the rows still to come.
    if (picKeepOn)
        for (int r = 0; r < 30; r++)
            keepLeft += __builtin_popcount(picKeep[r]);
#endif
    for (int i = 0; i < segs; i++)
    {
        const t_PicSeg *s = &seg[i];
        int      first = ((s->vs + s->from) % 240) >> 3, rows = (((s->vs + s->from) & 7) + s->count + 7) >> 3;
        uint32_t base = s->page * 0x800u;
        if (rows > 30)
            rows = 30;
        for (int k = 0; k < rows; k++)
        {
#ifdef PIC_OVER_LAST
            int      kk = k;                            // Too many tiles: the last rows show it (SCI: the ground,
#else                                                   // not a message, which is often in the middle).
            int      kk = segs > 1 || picFull == 0 || k < 10 ? k : rows + 9 - k;
#endif
            int      row = (first + kk) % 30, names[32], missing = 0;
            uint32_t hash[32];
            uint8_t  name[32], attr[32];
            if (!picRow(s, row, line))
                continue;
            for (int c = 0; c < 32; c++)
            {
                hash[c]  = picGather(line, (c * 8 - s->hs) & 255, cell);
                names[c] = picFindName(part, hash[c]);
                bool again = false;                     // A tile twice in the row takes one name.
                for (int d = 0; d < c && !again; d++)
                    again = hash[d] == hash[c];
                missing += !again && (names[c] == 0 || picUsed[part][names[c]] != picFrame);
            }
            if (missing > 255 - picCount[part])
            {
                // Not in the last row's table: the first with room, or the one it overflows least (the line
                // splits say which table a row has, so the rows need not take them in turn, and a short row fills
                // what one before it left: QfG1's town with a long message needs 759 of the 765).
                int best = part, bestRoom = 255 - picCount[part] - missing;
                for (int p = 0; p < PIC_PARTS && bestRoom < 0; p++)
                {
                    if (p == part)
                        continue;
                    int miss = 0;
                    for (int c = 0; c < 32; c++)
                    {
                        int  n = picFindName(p, hash[c]);
                        bool again = false;
                        for (int d = 0; d < c && !again; d++)
                            again = hash[d] == hash[c];
                        miss += !again && (n == 0 || picUsed[p][n] != picFrame);
                    }
                    if (255 - picCount[p] - miss > bestRoom)
                    {
                        best     = p;
                        bestRoom = 255 - picCount[p] - miss;
                    }
                }
                if (best != part)
                {
                    part = best;
                    for (int c = 0; c < 32; c++)
                        names[c] = picFindName(part, hash[c]);
                }
            }
#ifdef PIC_KEEP
            bool lend[32] = { false };                  // Background tiles that take another's name: the kept
            if (picKeepOn)                              // tiles still to come must have theirs.
            {
                int room = 0, rowKeep = 0;
                for (int p = 0; p < PIC_PARTS; p++)
                    room += 255 - picCount[p];
                rowKeep = __builtin_popcount(picKeep[row]);
                keepLeft -= rowKeep;
                room -= keepLeft + rowKeep;
                for (int c = 0; c < 32; c++)
                {
                    int n = names[c];
                    if (((picKeep[row] >> c) & 1) || (n != 0 && picUsed[part][n] == picFrame))
                        continue;
                    if (room > 0)
                        room--;
                    else
                        lend[c] = true;
                }
            }
#endif
            for (int c = 0; c < 32; c++)                // These must not be given away.
            {
                int n = names[c];
#ifdef PIC_KEEP
                if (lend[c])
                    continue;
#endif
                if (n != 0 && picUsed[part][n] != picFrame)
                {
                    picUsed[part][n] = picFrame;
                    picCount[part]++;
                }
            }
            for (int c = 0; c < 32; c++)
            {
                int n = names[c];
#ifdef PIC_KEEP
                if (lend[c])
                {
                    (void)picGather(line, (c * 8 - s->hs) & 255, cell);
                    n        = picLendName(part, cell);
                    name[c]  = (uint8_t)n;
                    attr[c]  = picNewPal;
                    continue;
                }
                int far0 = picFar;
#endif
                if (n == 0)
                    n = picFindName(part, hash[c]);     // Made just now?
                if (n == 0)
                {
                    (void)picGather(line, (c * 8 - s->hs) & 255, cell);
                    n = picNewName(cpu, part, hash[c], cell);
#ifdef PIC_KEEP
                    if (picFar != far0 && picKeepOn && ((picKeep[row] >> c) & 1))
                        picKeepFar++;
#endif
                    if (picUsed[part][n] != picFrame)
                    {
                        picUsed[part][n] = picFrame;
                        picCount[part]++;
                    }
#ifdef PIC_REUSE
                    picErr  += picNewErr;               // This tile's own: a shared pattern may be far from it (a
                    name[c]  = (uint8_t)n;              // palette made of a blank screen makes them all one blank).
                    attr[c]  = picNewPal;               // A shared pattern: in this tile's palette.
                    continue;
#endif
                }
                picErr  += picSlotErr[part][n];
                name[c]  = (uint8_t)n;
                attr[c]  = picPalOf[part][n];
            }
            f18Put(cpu, base + row * 32u, name, 32);
            f18Put(cpu, base + 0x400 + row * 32u, attr, 32);
#ifdef PIC_OUT
            uint8_t rowLo = 0xFF, rowHi = 0;
#endif
            for (int l = 0; l < 8; l++)
            {
                int y = row * 8 + l - s->vs;
                if (y < 0)
                    y += 240;
                if (y >= s->from && y < s->from + s->count)
                {
                    linePart[y] = (uint8_t)part;
#ifdef PIC_OUT
                    picMapAdd(&rowLo, &rowHi, y);
#endif
                }
            }
#ifdef PIC_OUT
            if (rowLo != 0xFF)
            {
                picMapAdd(&picRowLo[0][s->page][row], &picRowHi[0][s->page][row], rowLo);
                picMapAdd(&picRowLo[0][s->page][row], &picRowHi[0][s->page][row], rowHi);
                for (int c = 0; c < 32; c++)
                {
                    picMapAdd(&picNameLo[0][part][name[c]], &picNameHi[0][part][name[c]], rowLo);
                    picMapAdd(&picNameLo[0][part][name[c]], &picNameHi[0][part][name[c]], rowHi);
                }
            }
#endif
        }
    }
    if (picErr < picErr0)
        picErr0 = picErr;
    if (picErr > picErr0 + picErr0 / 2 + 20000)
        picDesign = true;

    // The lines where registers change.
    uint8_t now[8] = { 0, 0, 0, 0, 0, 0xC0, 0x40, 0 }, last[8];
    int     at = 0;
    memset(last, 0xFF, sizeof(last));
    for (int y = 0; y < PIC_LINES; y++)
    {
        while (y >= seg[at].from + seg[at].count)
            at++;
        now[1] = seg[at].hs;
        now[2] = (uint8_t)seg[at].vs;
        now[3] = (uint8_t)(seg[at].page * 2);
        now[4] = (uint8_t)((PF_PAT >> 11) + linePart[y] * 2);
        if (memcmp(&now[1], &last[1], 7) != 0 && splits < PIC_SPLITS)
        {
            now[0] = (uint8_t)(y - 1);
            memcpy(&split[splits * 8], now, 8);
            splits++;
            memcpy(last, now, 8);
        }
    }
    split[splits * 8] = 0xFF;                           // No line.
#ifdef PIC_DEFER
    uint32_t from = f18QLen;
#endif
    f18Put(cpu, PF_SPLIT, split, (uint32_t)(splits * 8 + 1));
#ifdef PIC_DEFER
    picQFirst(from);
#endif
    if (picFar > 0)
        picFull = 120;
#ifndef PIC_LARGE_FIRST                                 // There it is one that scrolls: without, all its tiles are new at each step.
    if (picFar > 0 && segs > 1)                         // Pieces have more tiles.
        picPlain = 60;
#endif
    picSegs = segs;
    picPart = part;
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
#define PIC_TV_LINES        262
#define PIC_FRAME_US        16667
#define PIC_WATCH           40              // Lines before the picture's end that the F18A's frame flag is looked for.

#ifdef PIC_DEFER
static int       picFlagY = 240;                                // The line that the frame flag comes up at.
#define PIC_FLAG_Y          picFlagY
#else
#define PIC_FLAG_Y          240
#endif
static int       picY, picTotal, picSkipped;                    // The line. picTotal: of this frame.
static bool      picSyncSeen, picLate;
static int       picSyncShort, picSyncHold;
#ifndef NABU_HOST
static uint64_t  picBase;
static int       picShift;                                      // The lines start that much later (us), or sooner.
#endif

static void picTimeStart(void)
{
    picY = 0;
    picTotal = PIC_TV_LINES;
    picSyncSeen = picLate = false;
    picSyncShort = picSyncHold = picSkipped = 0;
#ifndef NABU_HOST
    picBase = time_us_64();
#endif
}

#ifdef PIC_DEFER
// A picture is made while the one before is shown: patterns that the screen does not show are written at once, the
// rest (palette, names, splits, sprites) is queued and goes out in the blank after the next frame flag. Written as
// they were made, they were seen changing: a frame's lower part in new colours with the old tiles.
#define PIC_VDP_US          16677                               // A frame of the VDP's.
#define PIC_BLANK_US        2500                                // From the flag to the first lines, border above them.
static uint64_t  picFlagAt, picPollAt;                          // When the flag last came up; when it was last read.
static uint64_t  picEdge;                                       // When it was seen to come up.
static bool      picFlagHeld;                                   // Read by picCommit(), for picStep().

static bool __func_in_RAM(picFlag)(t_Z80CPU *cpu)
{
    bool     up  = (Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0x80) != 0;
    uint64_t now = time_us_64();
#ifdef PIC_OUT
    if (now - picPollAt > 100000)                               // A file was read, say: the flag is from any time since. The next.
    {
        picPollAt = now;
        picFlagAt = now - PIC_VDP_US;
        return false;
    }
#endif
    if (up)
    {
        if (now - picPollAt < 200 || now - picFlagAt > 10 * PIC_VDP_US)
            picFlagAt = now;                                    // Just now.
        else
            while (now - picFlagAt >= PIC_VDP_US)               // Some time since.
                picFlagAt += PIC_VDP_US;
    }
    picPollAt = now;
    return up;
}

// Each line: the queue goes out if the blank is now. A late one waits for the next.
static bool __func_in_RAM(picCommit)(t_Z80CPU *cpu)
{
    if (f18QLen == 0)
        return false;
    uint32_t since = (uint32_t)(time_us_64() - picFlagAt), takes = f18QLen + f18QLen / 8;
    uint32_t last  = takes + 400 < PIC_BLANK_US ? PIC_BLANK_US - takes : 400;
    if (since > last)
    {
        if (since < PIC_VDP_US - 300 || !picFlag(cpu))
            return false;
        picFlagHeld = true;
        since = (uint32_t)(time_us_64() - picFlagAt);
        if (since > last)
            return false;
    }
    f18QFlush(cpu);
    return true;
}
#define PIC_FLAG(cpu)       picFlag(cpu)
#else
#define PIC_FLAG(cpu)       ((Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0x80) != 0)
#endif

// On to the next line. The F18A's frame flag must come up as line 240 (PIC_FLAG_Y) starts. False: not yet.
static bool __func_in_RAM(picStep)(t_Z80CPU *cpu)
{
#ifdef PIC_TMS
    if (picTms)
        g2Line(cpu);
#endif
    if (picY + 1 >= PIC_FLAG_Y - PIC_WATCH && picY + 1 <= PIC_FLAG_Y)
    {
        bool flag = PIC_FLAG(cpu);
#ifdef PIC_DEFER
        flag = flag || picFlagHeld;
        picFlagHeld = false;
#endif
        if (flag && !picSyncSeen)
        {
            picSyncSeen  = true;
            picSyncShort = PIC_FLAG_Y - (picY + 1);     // Late by that. The next frame is so much shorter.
            if (picSyncShort > 18)
                picSyncShort = 18;
        }
        if (picY + 1 == PIC_FLAG_Y)
        {
#ifdef NABU_HOST
            if (!picSyncSeen && picSyncHold < 2 * PIC_TV_LINES)
            {
                picSyncHold++;
                return false;
            }
#else
            uint64_t now = time_us_64();
            if (!picSyncSeen)
            {
                uint64_t until = now + PIC_FRAME_US + 1000;
                int      polls = 0;
                while (!PIC_FLAG(cpu) && time_us_64() < until)
                    polls++;
                now = time_us_64();
#ifdef PIC_DEFER
                if (polls > 0 && now < until)           // To a us or two, not to a line.
                    picEdge = now;
#endif
            }
            uint64_t want = picBase + PIC_FRAME_US;
            picBase = picSyncSeen && now > want && now - want < 2 * PIC_FRAME_US ? want : now;
            picLate = now - picBase > 12000 && picSkipped < 4;
            picSyncShort = 0;
#endif
            picSyncSeen = false;
            picSyncHold = 0;
        }
    }
    if (++picY >= picTotal)
    {
        picY         = 0;
        picTotal     = PIC_TV_LINES - picSyncShort;
        picSyncShort = 0;
    }
    return true;
}

// Is the picture to be shown? If not it is made up for.
static bool __func_in_RAM(picDue)(void)
{
    picSkipped = picLate ? picSkipped + 1 : 0;
    return !picLate;
}

#ifndef NABU_HOST
// Not before its time.
static void __func_in_RAM(picPace)(void)
{
    int      from  = picY - PIC_FLAG_Y;
    uint64_t due   = picBase + picShift + (uint32_t)((from < 0 ? from + PIC_TV_LINES : from) * PIC_FRAME_US / PIC_TV_LINES);
    uint64_t limit = time_us_64() + 200;
#ifdef PIC_TMS
    if (picTms)
    {
        g2Wait(&nfwCpu, due, limit);
        return;
    }
#endif
    while (time_us_64() < due && time_us_64() < limit)
        tight_loop_contents();
}
#endif

// The VDP again, after something else had it (a plugin's menu; its VRAM cleared since): what it holds is forgotten,
// the picture (picBuf, picLine) is kept and goes to it again. A PICO9918's GPU mode is left (its program is gone)
// and comes back as it would.
static void __attribute__((unused)) picRedraw(t_Z80CPU *cpu)
{
#ifdef PIC_BIG
    picBig = false;
#endif
#ifdef PIC_DEFER
    f18QLen = 0;
    f18QOn  = false;
#endif
    memset(phys, 0, 0x4000);
#ifdef PIC_OUT
    picMapsNone(0);
    picMapsNone(1);
    picSched = false;
#endif
#ifdef PIC_HEAL
    picHealAt = 0;
#endif
    memset(physRegKnown, 0, sizeof(physRegKnown));
    memset(physPal, 0xFF, sizeof(physPal));
    memset(picPal, 0, sizeof(picPal));
    picForget();
    picRegs(cpu);
}

#ifdef PIC_OUT
// PIC_DEFER for a plugin (PIC_OUT, with NFW_QUEUE): picOutStart() before picStart(), picOut() at each line after picStep(),
// picOutShow() at line 240 in place of picShow().
#ifdef NABU_HOST
// NABU_DEFER, a test's: 1, by the frame flag as on the board; 2, 56 writes a line (the board's speed) from 25 lines before
// MAME's flag on (a real VDP's comes up that long before its first line); 3, as they are made, 20 a line, as without PIC_DEFER.
#else
static struct { uint32_t n, make, makeMax, lenMax, outMax, frames, sched, late, lateMax, blankMax, odd; int yMin, yMax; } picMeas;   // For the log: pictures that changed (us, bytes).
#endif

// More than the blank has time for (where everything moves: Doom's 16 KB take a frame) goes out as the screen is drawn: a
// table of patterns, a row of names, once the old picture's last line of it has been drawn and before the new one's first
// is, a frame later. Registers, the palette, what changes at which line: in the blank. So the next frame is all of the new
// picture, the one before all of the old.
#define PIC_GROUPS          512
#ifdef NABU_HOST
static int picMarginFrom = 2, picMarginBy = 2;                  // NABU_SCHEDMARGIN: a test's.
#define PIC_MARGIN_FROM     picMarginFrom
#define PIC_MARGIN_BY       picMarginBy
#else
#define PIC_MARGIN_FROM     2                                   // The line is read between pieces.
#define PIC_MARGIN_BY       6                                   // A PICO9918 may read a line's VRAM before it says that line.
#endif
typedef struct { uint16_t at, after; uint8_t old, now; } t_PicGroup;    // The old picture's last line of it, the new one's
                                                                        // first, 0xFF none; after: the piece that wrote some
                                                                        // of the same before it, 0xFFFF none.
static uint16_t   picBlock[0x4000 / 8] PIC_FAR_DATA;                         // Whose piece last wrote these 8 bytes of VRAM, this picture.
static int        picOverlaps;
static t_PicGroup picGrp[PIC_GROUPS + 1] PIC_FAR_DATA;
static uint16_t   picOrd[PIC_GROUPS] PIC_FAR_DATA;              // By when they must be out.
static uint32_t   picGrpDone[PIC_GROUPS / 32] PIC_FAR_DATA;
static int        picGrpN, picGrpFirst;
static int32_t    picSchedN;                                    // Line 0 of the frame that shows the old picture last.

static inline void picSpanOne(uint8_t lo, uint8_t hi, uint8_t lo0, int k, int *old, int *now)
{
    if (k == 1 && hi != 0xFF && lo != 0xFF && (*old == 0xFF || hi > *old))
        *old = hi;
    if (k == 0 && lo0 != 0xFF && (*now == 0xFF || lo0 < *now))
        *now = lo0;
}

static void picSpanNames(int p, int from, int to, int *old, int *now)
{
    for (int n = from; n <= to; n++)
    {
        picSpanOne(picNameLo[1][p][n], picNameHi[1][p][n], 0xFF, 1, old, now);
        picSpanOne(0xFF, 0xFF, picNameLo[0][p][n], 0, old, now);
    }
}

static void picSpanRow(int page, int row, int *old, int *now)
{
    picSpanOne(picRowLo[1][page][row], picRowHi[1][page][row], 0xFF, 1, old, now);
    picSpanOne(0xFF, 0xFF, picRowLo[0][page][row], 0, old, now);
}

// VRAM a to e: the old picture's last line that shows it, the new one's first. What is not patterns or names: all.
static void picSpan(uint32_t a, uint32_t e, int *old, int *now)
{
    if (a >= PF_PAT && e < 0x4000)
    {
        int p = (int)((a - PF_PAT) >> 12);
        if (p != (int)((e - PF_PAT) >> 12) || p >= PIC_PARTS)
            p = -1;
#ifdef PIC_SPRITES
        if (p == 2)                                             // The sprites' patterns are there too.
            p = -1;
#endif
        if (p < 0)
        {
            *old = PIC_LINES - 1;
            *now = 0;
            return;
        }
        uint32_t o = (a - PF_PAT) & 0xFFF, oe = (e - PF_PAT) & 0xFFF;  // A plane's names, or both planes' all.
        if ((o & 0x800) == (oe & 0x800))
            picSpanNames(p, (int)(o & 0x7FF) >> 3, (int)(oe & 0x7FF) >> 3, old, now);
        else
            picSpanNames(p, 0, 255, old, now);
        return;
    }
    int  page = (int)(a >> 11) & 1, rows = page ? 22 : 30, off = (int)(a & 0x7FF), offe = (int)(e - (a & ~0x7FFu));
    int  base = off >= 0x400 ? 0x400 : 0;
    bool ok   = e < PF_PAT && offe < 0x800 && off >= base && offe < base + rows * 32;
#ifdef PIC_MARGIN
    ok = ok && e < PF_MASK;
#endif
    if (!ok)
    {
        *old = PIC_LINES - 1;
        *now = 0;
        return;
    }
    for (int r = (off - base) >> 5; r <= (offe - base) >> 5; r++)
        picSpanRow(page, r, old, now);
}

// A piece's time, in lines from the old frame's line 0: from, by.
static inline int picWinFrom(int old)
{
    return old == 0xFF ? -1000 : old + 1 + PIC_MARGIN_FROM;
}

static inline int picWinBy(int now)
{
    return now == 0xFF ? 1000 : PIC_TV_LINES + now - PIC_MARGIN_BY;
}

// The queue in pieces, each with its lines; one after another are one if that leaves them as much time, and is short.
// Bytes of piece g: if a piece before it wrote some of them, it goes after that one.
static void picGrpAfter(int g, uint32_t addr, uint32_t count)
{
    for (uint32_t b = addr >> 3; count > 0 && b <= ((addr + count - 1) & 0x3FFF) >> 3; b++)
    {
        uint16_t w = picBlock[b];
        if (w != 0xFFFF && w != g && (picGrp[g].after == 0xFFFF || w > picGrp[g].after))
        {
            picGrp[g].after = w;
            picOverlaps++;
        }
        picBlock[b] = (uint16_t)g;
    }
}

static bool picGroups(void)
{
    int      n  = 0;
    uint32_t at = 0;
    memset(picBlock, 0xFF, sizeof(picBlock));
    picOverlaps = 0;
    while (at < f18QLen)
    {
        uint32_t start = at, addr = 0, count = 0;
        uint8_t  k     = f18Q[at++];
        int      old   = 0xFF, now = 0xFF;
        if ((k & 0xC0) == 0x40)                                 // An address, its bytes.
        {
            addr  = ((uint32_t)(k & 0x3F) << 8) | f18Q[at];
            count = f18Q[at + 1];
            at += 2 + count;
            picSpan(addr, addr + (count ? count : 1) - 1, &old, &now);
        }
        else                                                    // Registers, the palette: with all that follow them.
        {
            at += (k & 0x80) ? 1 : 1 + f18Q[at];
            while (at < f18QLen && (f18Q[at] & 0xC0) != 0x40)
                at += (f18Q[at] & 0x80) ? 2 : 2 + f18Q[at + 1];
            old = PIC_LINES - 1;
            now = 0;
        }
        if (n > 0)                                              // The blank's only with the blank's.
        {
            t_PicGroup *b    = &picGrp[n - 1];
            bool        all  = old == PIC_LINES - 1 && now == 0, ball = b->old == PIC_LINES - 1 && b->now == 0;
            int         uold = b->old == 0xFF ? old : old == 0xFF ? b->old : (old > b->old ? old : b->old);
            int         unow = b->now == 0xFF ? now : now == 0xFF ? b->now : (now < b->now ? now : b->now);
            int         wa   = picWinBy(b->now) - picWinFrom(b->old), wb = picWinBy(now) - picWinFrom(old);
            int         wu   = picWinBy(unow) - picWinFrom(uold);
            bool        few  = at - b->at <= 384;                   // Small enough to go between others.
            if (all == ball && ((few && wu >= (wa < wb ? wa : wb) - 4) || n >= PIC_GROUPS))
            {
                b->old = (uint8_t)uold;
                b->now = (uint8_t)unow;
                picGrpAfter(n - 1, addr, count);
                continue;
            }
        }
        picGrp[n].at    = (uint16_t)start;
        picGrp[n].after = 0xFFFF;
        picGrp[n].old   = (uint8_t)old;
        picGrp[n].now   = (uint8_t)now;
        picGrpAfter(n, addr, count);
        n++;
    }
    picGrp[n].at = (uint16_t)f18QLen;
    picGrpN      = n;
    uint16_t count[PIC_LINES + 3];                              // By when: by the new picture's first line, none last.
    memset(count, 0, sizeof(count));
    for (int g = 0; g < n; g++)
        count[(picGrp[g].now == 0xFF ? PIC_LINES : picGrp[g].now) + 1]++;
    for (int i = 1; i < PIC_LINES + 3; i++)
        count[i] += count[i - 1];
    for (int g = 0; g < n; g++)
        picOrd[count[picGrp[g].now == 0xFF ? PIC_LINES : picGrp[g].now]++] = (uint16_t)g;
    return true;
}

static inline bool picGrpGone(int g)
{
    return (picGrpDone[g >> 5] >> (g & 31)) & 1;
}

static inline uint32_t picGrpBytes(int g)
{
    return (uint32_t)(picGrp[g + 1].at - picGrp[g].at);
}

static inline int32_t picGrpFrom(int g)                         // Not before: the old picture's last line of it is drawn.
{
    return picSchedN + picWinFrom(picGrp[g].old);
}

static inline int32_t picGrpBy(int g)                           // Out before the new one's first line of it.
{
    return picSchedN + picWinBy(picGrp[g].now);
}

static void picGrpStart(void)
{
    memset(picGrpDone, 0, sizeof(picGrpDone));
    picGrpFirst = 0;
}

// The next to go at line a: of those whose time has come, the one needed first. -1: none yet (next: when one is), or
// none left (picGrpFirst == picGrpN).
static int picGrpPick(int32_t a, int32_t *next)
{
    while (picGrpFirst < picGrpN && picGrpGone(picOrd[picGrpFirst]))
        picGrpFirst++;
    *next = INT32_MAX;
    for (int i = picGrpFirst; i < picGrpN; i++)
    {
        int g = picOrd[i];
        if (picGrpGone(g) || (picGrp[g].after != 0xFFFF && !picGrpGone(picGrp[g].after)))
            continue;
        int32_t from = picGrpFrom(g);
        if (from <= a)
            return g;
        if (from < *next)
            *next = from;
    }
    return -1;
}

static void __func_in_RAM(picGrpSend)(t_Z80CPU *cpu, int g)
{
    uint32_t at = picGrp[g].at, end = picGrp[g + 1].at;
    while (at < end)
    {
        uint8_t k = f18Q[at++];
        if (k & 0xC0)
        {
            f18Ctl(cpu, f18Q[at++]);
            f18Ctl(cpu, k);
            if (k & 0x80)
                continue;
        }
        int n = f18Q[at++];
        while (n-- > 0)
            napp->out(NABU_IO_VDP_DATA, f18Q[at++]);
    }
    picGrpDone[g >> 5] |= 1u << (g & 31);
}

// Does it all go out in time from line a, with frame n the old picture's last? In 1/64 lines: a byte is the board's 1 us.
static bool picGrpFits(int32_t n, int32_t a)
{
    picSchedN = n;
    picGrpStart();
    int64_t t = (int64_t)a * 64;
    for (;;)
    {
        int32_t next;
        int     g = picGrpPick((int32_t)(t >> 6), &next);
        if (g < 0)
        {
            if (picGrpFirst >= picGrpN)
                return true;
            t = (int64_t)next * 64;
            continue;
        }
        uint32_t b = picGrpBytes(g);
#ifdef PIC_SCHED_WAIT
        t += b + b / 8 + 8;                                     // The board's 1 us a byte, and some to spare.
#else
        t += b + b * 3 / 4 + 16;                                // Between the lines of a machine (seen: 24 lines late with b / 8).
#endif
        picGrpDone[g >> 5] |= 1u << (g & 31);
        if (t > (int64_t)picGrpBy(g) * 64)
            return false;
    }
}

// Which frame, from line a: this one if it fits, else the next.
static void picGrpPlan(int32_t a)
{
    int32_t n = a - (a % PIC_TV_LINES);
    if (!picGrpFits(n, a))
        n += PIC_TV_LINES;
    picSchedN = n;
    picGrpStart();
}

// Too much for the blank, and it can be cut up.
static bool picGrpWanted(void)
{
    uint32_t takes = f18QLen + f18QLen / 8;
    return takes + 400 > PIC_BLANK_US && picGroups();
}

#ifdef NABU_HOST
static int32_t picHostLine;                                     // The plugin's lines, one after another: for the time.
#define PIC_NOW_US()        ((uint64_t)picHostLine * PIC_VDP_US / PIC_TV_LINES)
#else
#define PIC_NOW_US()        time_us_64()
#endif

// The line the VDP draws: the F18A's status register 3 (0-239, 255 between frames). A PICO9918 takes a moment to
// change registers: read at once, it was register 0 (80h, the frame flag: "line 128"). So after a wait, twice, and
// only if they agree; -1 if not.
static int picRaster(t_Z80CPU *cpu)
{
    f18Ctl(cpu, 3);
    f18Ctl(cpu, 0x80 | 15);
#ifndef NABU_HOST
    uint64_t until = time_us_64() + 4;
    while (time_us_64() < until)
        ;
#endif
    int y  = Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    int y2 = Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    f18Ctl(cpu, 0);
    f18Ctl(cpu, 0x80 | 15);
#ifndef NABU_HOST
    until = time_us_64() + 4;                                   // And register 0 again before anyone reads it.
    while (time_us_64() < until)
        ;
#endif
    if (y == y2 || (y < PIC_LINES && y2 == y + 1))
        return y2;
    if (y >= PIC_LINES && y2 == 0)                              // The frame's first line just now.
        return 0;
    return -1;
}

#ifndef NABU_HOST
// For the log: the lines it says, and how long it says 255 (between frames).
static void picRasterSeen(int y, uint64_t now)
{
    static uint64_t blankFrom;
    static int      last = -1;
    if (y != 255)
    {
        if (picMeas.yMax == 0 && picMeas.yMin == 0)
            picMeas.yMin = 999;
        picMeas.yMin = y < picMeas.yMin ? y : picMeas.yMin;
        picMeas.yMax = y > picMeas.yMax ? y : picMeas.yMax;
        if (last == 255 && blankFrom != 0 && now - blankFrom < 100000 && (uint32_t)(now - blankFrom) > picMeas.blankMax)
            picMeas.blankMax = (uint32_t)(now - blankFrom);
    }
    else if (last != 255)
        blankFrom = now;
    last = y;
}
#endif

// Lines from the first read on, frame after frame: the time says about where, the VDP's line exactly. A read that is
// out of turn (a PICO9918 says 255 for only part of the time between frames) moves it a line or so, never a frame.
static uint64_t picTrackAt;                                     // When line picTrackLine was.
static int32_t  picTrackLine;
static int8_t   picRasterOk;                                    // 1 it counts, -1 it does not (no register 3): as before.

static int32_t picLineNow(t_Z80CPU *cpu)
{
    int      y   = picRaster(cpu);
    uint64_t now = PIC_NOW_US();
#ifndef NABU_HOST
    if (y >= 0)
        picRasterSeen(y, now);
#endif
    int32_t guess = picTrackLine + (int32_t)((int64_t)(now - picTrackAt) * PIC_TV_LINES / PIC_VDP_US);
    if (y < 0)                                                  // Not to be trusted: the time.
        return guess;
    if (y < PIC_LINES)                                          // Far from the time: not to be trusted either.
    {
        int d = ((y - guess) % PIC_TV_LINES + PIC_TV_LINES) % PIC_TV_LINES;
        if (d > 20 && d < PIC_TV_LINES - 20)
        {
#ifndef NABU_HOST
            picMeas.odd++;
#endif
            return guess;
        }
    }
    if (y >= PIC_LINES)                                         // Between frames: the time, but not before the last line.
    {
        int32_t in = ((guess % PIC_TV_LINES) + PIC_TV_LINES) % PIC_TV_LINES, at = guess - in;
        if (in < PIC_LINES / 2)                                 // The time is ahead (picTrackStart in this gap: its last line, when
            return at - 1;                                      // it may be the first): the gap before that frame, not the one after
        return in < PIC_LINES ? at + PIC_LINES : guess;         // it. Taken for that, the next frame's pieces went out a frame early,
                                                                // the top rows first: new tiles in the old picture (Bounty Bob).
    }
    int32_t k = guess - y;                                      // The frame whose line y is nearest the time.
    k = (k >= 0 ? k + PIC_TV_LINES / 2 : k - PIC_TV_LINES / 2) / PIC_TV_LINES;
    picTrackLine = k * PIC_TV_LINES + y;
    picTrackAt   = now;
    return picTrackLine;
}

static int32_t picTrackStart(t_Z80CPU *cpu, bool wait)
{
    uint64_t until = PIC_NOW_US() + PIC_VDP_US;
    int      y;
    picTrackAt = PIC_NOW_US();
#ifdef NABU_HOST
    y = picRaster(cpu);
    picTrackLine = y >= 0 && y < PIC_LINES ? y : PIC_TV_LINES - 1;
#else
    while (((y = picRaster(cpu)) < 0 || y >= PIC_LINES) && wait && time_us_64() < until)   // A line to go by: not between frames.
        ;
    picTrackAt   = time_us_64();
    picTrackLine = y >= 0 && y < PIC_LINES ? y : PIC_TV_LINES - 1;
#endif
    (void)until;
    return picLineNow(cpu);
}

#ifndef NABU_HOST
// Does register 3 count? Once: it must change within a frame.
static bool picRasterCounts(t_Z80CPU *cpu)
{
    if (picRasterOk == 0)
    {
        int      y0    = picRaster(cpu), y;
        uint64_t until = time_us_64() + PIC_VDP_US;
        picRasterOk    = -1;
        while (time_us_64() < until)
            if ((y = picRaster(cpu)) >= 0 && y0 >= 0 && y != y0)
            {
                picRasterOk = 1;
                break;
            }
        debugf("NabuPic: the VDP's line %s\r\n", picRasterOk > 0 ? "is read: pictures go out with the screen" : "is not known: pictures go out in the blank");
    }
    return picRasterOk > 0;
}

static uint64_t picSchedGive, picSchedFrom;                    // Never later than this: the rest at once. When it began.
static int32_t  picSchedA0;

// For the log: a piece out after the new picture's first line of it.
static void picGrpLate(t_Z80CPU *cpu, int g, bool gave)
{
    int32_t over = picLineNow(cpu) - picGrpBy(g);
    if (over <= 0)
        return;
    if (picMeas.late < 3)
        debugf("NabuPic: late %d lines: piece %d of %d, old %d now %d, %u bytes, after %d, plan from %d (frame +%d)%s\r\n", (int)over, g, picGrpN,
               picGrp[g].old, picGrp[g].now, (unsigned)picGrpBytes(g), picGrp[g].after == 0xFFFF ? -1 : picGrp[g].after,
               (int)(picSchedA0 - picSchedN), (int)((picSchedN - (picSchedA0 - (picSchedA0 % PIC_TV_LINES))) / PIC_TV_LINES), gave ? ", given up" : "");
    picMeas.late++;
    picMeas.lateMax = (uint32_t)over > picMeas.lateMax ? (uint32_t)over : picMeas.lateMax;
}

// The next piece to go now: -1 none yet, -2 none left. After the time to give up, the first left.
static int picGrpNext(t_Z80CPU *cpu, bool *gave)
{
    int32_t next;
    int     g = picGrpPick(picLineNow(cpu), &next);
    *gave = false;
    if (g >= 0)
        return g;
    if (picGrpFirst >= picGrpN)
        return -2;
    if (time_us_64() < picSchedGive)
        return -1;
    *gave = true;
    g     = picOrd[picGrpFirst];
    while (picGrp[g].after != 0xFFFF && !picGrpGone(picGrp[g].after))
        g = picGrp[g].after;
    return g;
}

static void picGrpBegin(t_Z80CPU *cpu, bool wait)
{
    picSchedA0   = picTrackStart(cpu, wait);
    picGrpPlan(picSchedA0);
    picSchedFrom = time_us_64();
    picSchedGive = picSchedFrom + 4 * PIC_VDP_US;
    picMeas.sched++;
}

static void picGrpEnd(void)
{
    uint32_t t = (uint32_t)(time_us_64() - picSchedFrom);
    picMeas.outMax = t > picMeas.outMax ? t : picMeas.outMax;
    f18QLen = f18QAt = 0;
    picSched = false;
}

// PIC_SCHED_WAIT (Doom: it keeps its own time): all of it now, piece after piece as the screen is drawn. Else a line at a
// time (picOut), between the lines of a machine that is emulated.
#ifdef PIC_SCHED_WAIT
static void picGrpRun(t_Z80CPU *cpu)
{
    picGrpBegin(cpu, true);
    for (;;)
    {
        bool gave;
        int  g = picGrpNext(cpu, &gave);
        if (g == -2)
            break;
        if (g < 0)
            continue;
        picGrpSend(cpu, g);
        picGrpLate(cpu, g, gave);
    }
    picGrpEnd();
}
#endif
#endif

static void picOutStart(void)
{
#ifdef NABU_HOST
    picOutHow   = getenv("NABU_DEFER") != NULL ? atoi(getenv("NABU_DEFER")) : 0;
    picOutEvery = getenv("NABU_PICEVERY") != NULL ? atoi(getenv("NABU_PICEVERY")) : 0;
    if (getenv("NABU_SCHEDMARGIN") != NULL)
        sscanf(getenv("NABU_SCHEDMARGIN"), "%d,%d", &picMarginFrom, &picMarginBy);
    static uint8_t queue[F18_QUEUE];
#else
    static uint8_t queue[F18_QUEUE] __attribute__((section(".psram.f18q")));
    memset(&picMeas, 0, sizeof(picMeas));
#endif
    f18Q        = queue;
    f18QLen     = f18QAt = 0;
    f18QOn      = false;
    picFlagHeld = false;
    picFlagAt   = picPollAt = 0;
    picSched    = false;
    picMapsNone(0);
    picMapsNone(1);
}

static void __func_in_RAM(picOut)(t_Z80CPU *cpu)
{
#ifdef PIC_TMS
    if (picTms)
        return;
#endif
#ifdef NABU_HOST
    static int     lastY, credit;
    static int32_t base;
    if (picY < lastY)                                           // A frame: its line 0 a frame's lines on.
        base += PIC_TV_LINES;
    lastY       = picY;
    picHostLine = base + picY;
    if (picSched)
    {
        credit += 62;                                           // The board's bytes a line.
        for (;;)
        {
            int32_t next, a = picLineNow(cpu);
            int     g = picGrpPick(a, &next);
            if (g < 0 && picGrpFirst >= picGrpN)
            {
                picSched = false;
                f18QLen  = f18QAt = 0;
                credit   = 0;
                break;
            }
            if (g < 0)
            {
                credit = credit > 62 ? 62 : credit;
                break;
            }
            if ((int)picGrpBytes(g) > credit)
                break;
            credit -= (int)picGrpBytes(g);
            if (getenv("NABU_SCHEDLOG"))
                debugf("NabuPic: %d at %d (y %d) old %d now %d after %d at %04X, %u bytes, from %d by %d%s\r\n", g, a - picSchedN, picY, picGrp[g].old, picGrp[g].now, picGrp[g].after == 0xFFFF ? -1 : picGrp[g].after,
                       (f18Q[picGrp[g].at] & 0x3F) << 8 | f18Q[picGrp[g].at + 1],
                       (unsigned)picGrpBytes(g), picGrpFrom(g) - picSchedN, picGrpBy(g) - picSchedN, a + (int)picGrpBytes(g) / 62 > picGrpBy(g) ? " LATE" : "");
            picGrpSend(cpu, g);
        }
        return;
    }
#else
    if (picSched)                                               // What has come, for up to 200 us a line.
    {
        uint64_t t0 = time_us_64();
        for (;;)
        {
            bool gave;
            int  g = picGrpNext(cpu, &gave);
            if (g == -2)
            {
                picGrpEnd();
                break;
            }
            if (g < 0)
                break;
            picGrpSend(cpu, g);
            picGrpLate(cpu, g, gave);
            if (time_us_64() - t0 > 200)
                break;
        }
        return;
    }
#endif
    if (f18QLen == 0)
        return;
#ifdef NABU_HOST
    static bool going;
    if (picOutHow >= 2)
    {
        if (going || picOutHow == 3 || picY == 215)
        {
            f18QSome(cpu, picOutHow == 3 ? 20 : 56);
            going = f18QLen != 0;
        }
        return;
    }
    (void)picCommit(cpu);
#else
    uint32_t t0 = (uint32_t)time_us_64();
    if (picCommit(cpu))
    {
        t0 = (uint32_t)time_us_64() - t0;
        picMeas.outMax = t0 > picMeas.outMax ? t0 : picMeas.outMax;
    }
#endif
}

// A picture is to be made now (once a frame, at line 240): it is due, and the one before is out.
static bool __func_in_RAM(picOutDue)(void)
{
#ifndef NABU_HOST
    if (++picMeas.frames >= 600)
    {
        if (picMeas.n != 0)
            debugf("NabuPic: %u pictures in 10 s, made in %u us (%u at most), up to %u bytes sent in %u us, %u with the screen, %d palettes, %u taken, %d far\r\n", (unsigned)picMeas.n,
                   (unsigned)(picMeas.make / picMeas.n), (unsigned)picMeas.makeMax, (unsigned)picMeas.lenMax, (unsigned)picMeas.outMax, (unsigned)picMeas.sched, picDesigns, (unsigned)picTaken, picFar);
        if (picMeas.sched != 0)
            debugf("NabuPic: %u pieces late, by up to %u lines; VDP lines %d-%d, then 255 for %u us; %u lines far off\r\n", (unsigned)picMeas.late,
                   (unsigned)picMeas.lateMax, picMeas.yMin, picMeas.yMax, (unsigned)picMeas.blankMax, (unsigned)picMeas.odd);
        picTaken = 0;
        memset(&picMeas, 0, sizeof(picMeas));
    }
#endif
#ifdef NABU_HOST
    static int every;
    if (picOutEvery > 1 && ++every % picOutEvery != 0)          // The board's: a picture takes some frames to make.
        return false;
#endif
    return f18QLen == 0 && picDue();                            // Not out yet, the one before: the next.
}

// It, into the queue (picShow), when picOutDue() said so.
static void __func_in_RAM(picOutPut)(t_Z80CPU *cpu)
{
#ifndef NABU_HOST
    uint32_t t0 = (uint32_t)time_us_64();
#endif
    f18QOn = true;
    picShow(cpu);
    f18QOn = false;
#ifdef NABU_HOST
    if (picOutHow == 0)                                         // At once, as ever: no time passes.
        f18QFlush(cpu);
    else if ((picOutHow == 1 || picOutHow == 2) && picGrpWanted())
    {
        int32_t a = picTrackStart(cpu, false);
        picGrpPlan(a);
        picSched = true;
        if (getenv("NABU_SCHEDLOG"))
            debugf("NabuPic: plan at %d (y %d), %d pieces, %u bytes, %d overlaps\r\n", a - picSchedN, picY, picGrpN, (unsigned)f18QLen, picOverlaps);
    }
#else
    uint32_t len = f18QLen, made = (uint32_t)time_us_64() - t0;
    if (f18QLen != 0 && picRasterCounts(cpu) && picGrpWanted())
    {
#ifdef PIC_SCHED_WAIT
        picGrpRun(cpu);
#else
        picGrpBegin(cpu, false);
        picSched = true;
#endif
    }
    if (len != 0)
    {
        picMeas.n++;
        picMeas.make += made;
        picMeas.makeMax = made > picMeas.makeMax ? made : picMeas.makeMax;
        picMeas.lenMax  = len > picMeas.lenMax ? len : picMeas.lenMax;
    }
#endif
}

static void __attribute__((unused)) __func_in_RAM(picOutShow)(t_Z80CPU *cpu)
{
    if (picOutDue())
        picOutPut(cpu);
}
#endif

// A driver's, the same with PIC_OUT and without: PIC_BEGIN() before picStart(), PIC_LINE() after each picStep(),
// PIC_DUE() and PIC_SHOW() at line 240 for picDue() and picShow().
#ifdef PIC_OUT
#define PIC_BEGIN()         picOutStart()
#define PIC_LINE(cpu)       picOut(cpu)
#define PIC_DUE()           picOutDue()
#define PIC_SHOW(cpu)       picOutPut(cpu)
#else
#define PIC_BEGIN()         ((void)0)
#define PIC_LINE(cpu)       ((void)0)
#define PIC_DUE()           picDue()
#define PIC_SHOW(cpu)       picShow(cpu)
#endif

#endif  // NABUPIC_INL
