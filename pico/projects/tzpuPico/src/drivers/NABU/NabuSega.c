/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSega.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The Master System's and Game Gear's VDP on an F18A
//
//                  The VDP the program sees is emulated here: VRAM, colours, counters and interrupts.
//                  Once a frame, when the F18A's vertical blank starts, what it shows is made from that:
//
//                    Background   Tile layer 1 and, where a tile's colours need it, tile layer 2. A Sega
//                                 tile can have 16 colours, one of ours 8 (ECM 3, three bit planes). A
//                                 cache gives every tile in sight one or two of the 256 names.
//                                 When 256 are too few, the GPU switches to other patterns, where sprite
//                                 patterns are not used, for the lower part of the screen.
//                    Palettes     Eight of eight. Two for each of the Sega's palettes hold all of it, four
//                                 more hold the colours that many tiles and sprites have together.
//                    Sprites      Up to four become one of 16x16. With too many colours it takes two,
//                                 one over the other.
//                    Scrolling    Scroll registers. When lines scroll on their own the GPU sets them at
//                                 every line from a table, and whether the line is displayed.
//                    Left column  Blanked by the bitmap layer.
//
//                  What the F18A's VRAM holds is known, only what changes is written:
//                    0000-17FF  Tile patterns, a plane every 800    1800-2FFF  Sprite patterns, as well
//                    3000-32FF  Names, layer 1                      3300-337F  Sprite attributes
//                    3400-36FF  Names, layer 2                      3700-37FF  Tile attributes
//                    3800-381F  Row 25, layer 1                     3840-39BF  Bitmap layer
//                    3C00-3C1F  Row 25, layer 2                     39C0-3BFF  GPU program and tables
//                    3D00-3DFF  Tile attributes, lower part         3E00-3FFF  More tables
//
//                  The other modes are the TMS9918A's, VRAM and registers then go over as they are.
//
//                  Time: 228 clocks a line, 262 lines a frame, which is kept in step with the F18A's. The
//                  Z80 runs without a clock and waits at the end of lines, so it makes up for the time
//                  that writing to the F18A takes. When it cannot, pictures are left out.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/fujinet): napp_fw.h is the firmware.
#include "napp_fw.h"
#include <string.h>
#include "drivers/NABU/NabuSega.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuSega.h"
#include "drivers/NABU/NabuMenu.h"
#endif
#if !defined(NABU_HOST) || defined(NAPP_PLUGIN)
#define SEGA_CLOCK                                     // Its clocks are counted: cycAcc, those of the line so far.
#endif

#define SEGA_LINES          262
#define SEGA_FRAME_US       16667
#define SEGA_WATCH          40              // Lines before the frame's end that the F18A's is looked for.

// F18A VRAM.
#define F18_PAT             0x0000
#define F18_SPRPAT          0x1800
#define F18_NAME1           0x3000
#define F18_SAT             0x3300
#define F18_NAME2           0x3400
#define F18_ATTR            0x3700
#define F18_BML             0x3840
#define F18_GPU             0x39C0
#define F18_SCROLL          0x3A00
#define F18_SHOW            0x3B00
#define F18_ATTR2           0x3D00
#define F18_PATREG          0x3E00
#define F18_ATTRREG         0x3F00
#define F18_PLANE           0x0800

// Its names that are always there: transparent, and colour 0 of each palette.
#define NAME_NONE           0
#define NAME_ZERO0          1
#define NAME_ZERO1          2
#define NAME_FIRST          3

#define PALS                8
#define SPR_MAX             32
#define SPR_SLOTS           64
#define SPR_BLOCKS          64
#define SET_MAX             96
#define NOT_IN              0xFF

// The VDP the program sees.
static bool      segaOn, segaGG;
static bool      segaTms, segaG2;                       // A TMS9918A (segaTmsShow); segaG2: set up for mode 4's picture.
static uint8_t   vram[0x4000], cram[64], reg[16];
static uint8_t   vLatch, vCode, vBuf, vCramLatch;
static bool      vSecond;
static uint16_t  vAddr;
static uint8_t   vStatus;                               // Frame, overflow, collision.
static bool      vLineInt;
static uint8_t   vLineCount, vScroll;
static int       vLine, vTotal;
static uint8_t   vHsLine[192], vR2Line[192], vShowLine[192], vR0Line[192];
static uint8_t   vMode;                                 // Register 0 halfway: some programs change it for the border.
static uint16_t  tileGen[512], tileSetGen[512], tileSet[512];
static uint32_t  tmsDirty[16];                          // 32 bytes a bit.

// The F18A.
static bool      layoutTms, gpuOn;

// Palettes: which of the 32 colours an entry has.
static uint8_t   palRef[PALS][8];
static uint8_t   palSlot[PALS][32];                     // And the other way round.
static uint16_t  palAny[PALS][2], palTrans[PALS][2];    // The colours in it, less entry 0 for the latter.

// The tiles' names.
typedef struct
{
    uint16_t word;                                      // Of the Sega's name table.
    uint16_t gen;
    uint16_t used;                                      // The frame.
    uint16_t second;                                    // The second name that it has.
    uint8_t  n1, n2;                                    // Layers 1 and 2.
    bool     lossy;
} t_SegaEnt;
static t_SegaEnt ent[512];                              // By the first name that it has. From 256 on: of the lower part.
static uint16_t  owner[512];
static uint16_t  entMap[2][0x2000];
static uint16_t  frame;
static uint16_t  words[800];                            // Those in sight.
static uint8_t   wordRow[2][800];                       // First and last.
static uint16_t  wordIndex[0x2000];
static int       splitRow;                              // Where the lower part starts, 0 = there is none.
static int       nameFirst2;                            // Its first name that no sprite has.
static int       wordCount;
static uint32_t  wordSeen[0x2000 / 32];
static int       lossLimit;                             // Pixels that may be off for saving a name.
static uint8_t   rowName[2][25][32];

// Colours that are used together.
typedef struct { uint16_t set; uint8_t bank; uint16_t weight; } t_SegaSet;
static t_SegaSet sets[SET_MAX];
static int       setCount;
static int       missThen, missFrames, sinceSelect;
static bool      wasOff;

// Sprites.
static uint8_t   block[SPR_BLOCKS][256];
static int16_t   blockX[SPR_BLOCKS], blockY[SPR_BLOCKS];
static uint16_t  blockSet[SPR_BLOCKS];
static int       blocks;
static uint32_t  slotHash[SPR_SLOTS];
static uint16_t  slotUsed[SPR_SLOTS];
static bool      slotValid[SPR_SLOTS];

// Keeping in step.
static bool      syncSeen;
static int       syncShort, syncHold;
#ifndef NABU_HOST
static uint64_t  frameBase;
#endif
#ifdef SEGA_CLOCK
static int       cycLast, cycAcc;
#endif
static int       skipped;
static bool      late;

// ---------------------------------------------------------------------------
// Colours and palettes
// ---------------------------------------------------------------------------
static uint16_t __func_in_RAM(colour)(int c)
{
    if (segaGG)                                         // ----BBBBGGGGRRRR
    {
        uint8_t lo = cram[c * 2], hi = cram[c * 2 + 1];
        return (uint16_t)(((lo & 0x0F) << 8) | (lo & 0xF0) | (hi & 0x0F));
    }
    uint8_t v = cram[c];                                // --BBGGRR
    return (uint16_t)((((v & 3) * 5) << 8) | ((((v >> 2) & 3) * 5) << 4) | (((v >> 4) & 3) * 5));
}

static void paletteMasks(void)
{
    memset(palSlot, NOT_IN, sizeof(palSlot));
    memset(palAny, 0, sizeof(palAny));
    memset(palTrans, 0, sizeof(palTrans));
    for (int p = 0; p < PALS; p++)
    {
        for (int i = 7; i >= 0; i--)
        {
            uint8_t c = palRef[p][i];
            if (c == NOT_IN)
                continue;
            palSlot[p][c] = (uint8_t)i;
            palAny[p][c >> 4] |= (uint16_t)(1 << (c & 15));
            if (i > 0)
                palTrans[p][c >> 4] |= (uint16_t)(1 << (c & 15));
        }
    }
}

// The four that are always the same. Those of the second Sega palette are the first 16 entries, so that the
// backdrop's number is the Sega's.
static void paletteFixed(void)
{
    memset(palRef, NOT_IN, sizeof(palRef));
    for (int i = 0; i < 8; i++)
    {
        palRef[0][i] = (uint8_t)(16 + i);
        palRef[1][i] = (uint8_t)(24 + i);
        palRef[2][i] = (uint8_t)i;
        palRef[3][i] = (uint8_t)(8 + i);
    }
    paletteMasks();
}

// All entries from the Sega's colours. Game Gear: the first two of the last palette stay black.
static void __func_in_RAM(paletteShow)(t_Z80CPU *cpu)
{
    uint16_t rgb[64], c32[32];

    for (int c = 0; c < 32; c++)
        c32[c] = colour(c);
    for (int i = 0; i < 64; i++)
    {
        uint8_t c = palRef[i >> 3][i & 7];
        rgb[i] = c != NOT_IN ? c32[c] : 0;
    }
    f18Palette(cpu, rgb, 64);
}

static void __func_in_RAM(setAdd)(uint16_t set, int bank, int weight)
{
    for (int i = 0; i < setCount; i++)
    {
        if (sets[i].set == set && sets[i].bank == bank)
        {
            sets[i].weight += (uint16_t)weight;
            return;
        }
    }
    if (setCount < SET_MAX)
    {
        sets[setCount].set    = set;
        sets[setCount].bank   = (uint8_t)bank;
        sets[setCount].weight = (uint16_t)weight;
        setCount++;
    }
}

// A palette with all the colours. first: entry 0 can be one of them.
static int __func_in_RAM(paletteFind)(uint16_t set, int bank, bool first)
{
    for (int p = 0; p < PALS; p++)
    {
        if ((set & ~(first ? palAny : palTrans)[p][bank]) == 0)
            return p;
    }
    return -1;
}

// Choose four palettes for the sets that no fixed one has. Colour 0 is in all of them anyway.
static void paletteSelect(void)
{
    static bool done[SET_MAX];
    paletteFixed();
    for (int i = 0; i < setCount; i++)
        done[i] = paletteFind(sets[i].set, sets[i].bank, true) >= 0;

    for (int p = 4; p < PALS; p++)
    {
        bool     last = segaGG && p == PALS - 1;
        int      room = last ? 6 : 7;
        uint16_t best = 0;
        int      bestWeight = 0, bestBank = 0;
        for (int s = 0; s < setCount; s++)
        {
            uint16_t u = sets[s].set & 0xFFFE;
            int      bank = sets[s].bank, weight;
            if (done[s] || __builtin_popcount(u) > room)
                continue;
            for (;;)                                    // Grow it by what adds most.
            {
                uint16_t next = u;
                int      gain = 0, have = __builtin_popcount(u);
                weight = 0;
                for (int i = 0; i < setCount; i++)
                {
                    if (done[i] || sets[i].bank != bank)
                        continue;
                    uint16_t n = (uint16_t)(u | (sets[i].set & 0xFFFE));
                    int      add = __builtin_popcount(n) - have;
                    if (add == 0)
                    {
                        weight += sets[i].weight;
                    }
                    else if (have + add <= room && sets[i].weight * 8 / add >= gain)
                    {
                        gain = sets[i].weight * 8 / add;
                        next = n;
                    }
                }
                if (next == u)
                    break;
                u = next;
            }
            if (weight > bestWeight)
            {
                bestWeight = weight;
                best       = u;
                bestBank   = bank;
            }
        }
        if (bestWeight == 0)
            break;
        int at = last ? 2 : 1;
        for (int c = 1; c < 16; c++)
        {
            if ((best >> c) & 1)
                palRef[p][at++] = (uint8_t)(bestBank * 16 + c);
        }
        if (!last)
            palRef[p][0] = (uint8_t)(bestBank * 16);
        for (int i = 0; i < setCount; i++)
        {
            if (sets[i].bank == bestBank && (sets[i].set & 0xFFFE & ~best) == 0)
                done[i] = true;
        }
    }
    paletteMasks();
}

// The sets' weight that no palette has.
static int __func_in_RAM(paletteMiss)(void)
{
    int miss = 0;
    for (int i = 0; i < setCount; i++)
    {
        if (paletteFind(sets[i].set, sets[i].bank, true) < 0)
            miss += sets[i].weight;
    }
    return miss;
}

// The entry for a colour, the nearest if it is not there.
static uint8_t __func_in_RAM(paletteEntry)(int p, int c, bool first)
{
    uint8_t s = palSlot[p][c];
    if (s != NOT_IN && (first || s > 0))
        return s;
    uint16_t want = colour(c);
    int      best = 1, bestDist = 0x7FFFFFFF;
    for (int i = first ? 0 : 1; i < 8; i++)
    {
        if (palRef[p][i] == NOT_IN)
            continue;
        uint16_t have = colour(palRef[p][i]);
        int      r = ((have >> 8) & 15) - ((want >> 8) & 15), g = ((have >> 4) & 15) - ((want >> 4) & 15), b = (have & 15) - (want & 15);
        int      dist = 3 * r * r + 4 * g * g + 2 * b * b;
        if (dist < bestDist)
        {
            bestDist = dist;
            best     = i;
        }
    }
    return (uint8_t)best;
}

// ---------------------------------------------------------------------------
// Tiles
// ---------------------------------------------------------------------------
static uint16_t __func_in_RAM(tileColours)(int t)
{
    if (tileSetGen[t] == tileGen[t])
        return tileSet[t];
    const uint8_t *d = &vram[t * 32];
    uint16_t set = 0;
    for (int y = 0; y < 8; y++, d += 4)
    {
        for (int c = 0; c < 16; c++)
        {
            uint8_t m = (uint8_t)((c & 1 ? d[0] : ~d[0]) & (c & 2 ? d[1] : ~d[1]) & (c & 4 ? d[2] : ~d[2]) & (c & 8 ? d[3] : ~d[3]));
            if (m)
                set |= (uint16_t)(1 << c);
        }
    }
    tileSet[t]    = set;
    tileSetGen[t] = tileGen[t];
    return set;
}

static void __func_in_RAM(tilePixels)(int t, uint8_t *px)
{
    const uint8_t *d = &vram[t * 32];
    for (int y = 0; y < 8; y++, d += 4)
    {
        for (int x = 7; x >= 0; x--)
            *px++ = (uint8_t)(((d[0] >> x) & 1) | (((d[1] >> x) & 1) << 1) | (((d[2] >> x) & 1) << 2) | (((d[3] >> x) & 1) << 3));
    }
}

static void nameRelease(int e)
{
    if (ent[e].second != 0)
        owner[ent[e].second] = 0;
    entMap[e >> 8][ent[e].word] = 0;
    owner[e]      = 0;
    ent[e].second = 0;
}

static void namesFlush(void)
{
    memset(owner, 0, sizeof(owner));
    memset(ent, 0, sizeof(ent));
    memset(entMap, 0, sizeof(entMap));
}

// A free name, or one that was not in sight for longest. 0 if all are.
static int __func_in_RAM(nameAlloc)(int part)
{
    int      best = 0;
    uint16_t age = 0;

    for (int n = part ? 256 + nameFirst2 : NAME_FIRST; n < (part + 1) * 256; n++)
    {
        if (owner[n] == 0)
            return n;
        uint16_t a = (uint16_t)(frame - ent[owner[n]].used);
        if (a > age)
        {
            age  = a;
            best = n;
        }
    }
    if (best == 0)
        return 0;
    nameRelease(owner[best]);
    return best;
}

static void __func_in_RAM(tilePut)(t_Z80CPU *cpu, int name, const uint8_t *px, uint8_t attr)
{
    uint8_t plane[3][8];

    for (int y = 0; y < 8; y++)
    {
        uint8_t a = 0, b = 0, c = 0;
        for (int x = 0; x < 8; x++)
        {
            uint8_t v = *px++;
            a = (uint8_t)((a << 1) | (v & 1));
            b = (uint8_t)((b << 1) | ((v >> 1) & 1));
            c = (uint8_t)((c << 1) | (v >> 2));
        }
        plane[0][y] = a;
        plane[1][y] = b;
        plane[2][y] = c;
    }
    for (int i = 0; i < 3; i++)
        f18Put(cpu, (uint32_t)((name < 256 ? F18_PAT : F18_SPRPAT) + i * F18_PLANE + (name & 255) * 8), plane[i], 8);
    f18Put(cpu, (uint32_t)((name < 256 ? F18_ATTR : F18_ATTR2) + (name & 255)), &attr, 1);
}

// Pixels that a palette does not have.
static int __func_in_RAM(tileLoss)(const uint8_t *hist, uint16_t have)
{
    int lost = 0;
    for (int c = 0; c < 16; c++)
    {
        if (!((have >> c) & 1))
            lost += hist[c];
    }
    return lost;
}

// How many names a word needs, and what one less would cost in pixels.
static int __func_in_RAM(wordNeeds)(uint16_t w, int *loss)
{
    int      t = w & 0x1FF, bank = (w >> 11) & 1;
    uint16_t set = tileColours(t);

    *loss = 0;
    if (set == 1)
        return 0;
    if ((w & 0x1000) && (set & 1))
    {
        if (paletteFind(set & 0xFFFE, bank, false) >= 0)
            return 1;
    }
    else if (paletteFind(set, bank, true) >= 0)
    {
        return 1;
    }
    uint8_t px[64], hist[16] = { 0 };
    tilePixels(t, px);
    for (int i = 0; i < 64; i++)
        hist[px[i]]++;
    *loss = 64;
    for (int p = 0; p < PALS; p++)
    {
        int l = tileLoss(hist, palAny[p][bank]);
        if (l < *loss)
            *loss = l;
    }
    return 2;
}

static void __func_in_RAM(wordEncode)(t_Z80CPU *cpu, int e, uint16_t w)
{
    int      t = w & 0x1FF, bank = (w >> 11) & 1;
    uint16_t set = tileColours(t);
    bool     over = (w & 0x1000) != 0, behind = over && (set & 1);      // Colour 0 is behind sprites anyway.
    uint8_t  px[64], one[64], two[64], hist[16] = { 0 };
    uint8_t  flip = (uint8_t)(((w & 0x200) ? 0x40 : 0) | ((w & 0x400) ? 0x20 : 0));
    uint8_t  prio = over ? 0x80 : 0;
    int      p, q;

    tilePixels(t, px);
    ent[e].gen   = tileGen[t];
    ent[e].lossy = false;
    ent[e].n1    = (uint8_t)e;
    ent[e].n2    = NAME_NONE;
    if (ent[e].second != 0 && (behind ? paletteFind(set & 0xFFFE, bank, false) : paletteFind(set, bank, true)) >= 0)
    {
        owner[ent[e].second] = 0;                       // No longer needed.
        ent[e].second = 0;
    }
    if (behind && (p = paletteFind(set & 0xFFFE, bank, false)) >= 0)
    {
        for (int i = 0; i < 64; i++)
            one[i] = px[i] == 0 ? 0 : palSlot[p][bank * 16 + px[i]];
        tilePut(cpu, e, one, (uint8_t)(0x90 | flip | (p << 1)));
        ent[e].n1 = bank ? NAME_ZERO1 : NAME_ZERO0;
        ent[e].n2 = (uint8_t)e;
    }
    else if (!behind && (p = paletteFind(set, bank, true)) >= 0)
    {
        for (int i = 0; i < 64; i++)
            one[i] = palSlot[p][bank * 16 + px[i]];
        tilePut(cpu, e, one, (uint8_t)(prio | flip | (p << 1)));
    }
    else
    {
        int lost = 65, best = 65, bp = 0, bq = 0, bs = 0;
        for (int i = 0; i < 64; i++)
            hist[px[i]]++;
        for (p = 0; p < PALS; p++)
        {
            int l = tileLoss(hist, palAny[p][bank]);
            if (l < lost)
            {
                lost = l;
                bs   = p;
            }
            for (q = 0; q < PALS; q++)
            {
                l = tileLoss(hist, palAny[p][bank] | palTrans[q][bank]);
                if (l < best)
                {
                    best = l;
                    bp   = p;
                    bq   = q;
                }
            }
        }
        if (ent[e].second == 0 && (behind || lost > lossLimit))
        {
            ent[e].used = frame;                        // Not this one.
            int n = nameAlloc(e >> 8);
            if (n != 0)
            {
                owner[n]      = (uint16_t)e;
                ent[e].second = (uint16_t)n;
            }
        }
        if (ent[e].second != 0)
        {
            for (int i = 0; i < 64; i++)
            {
                int     c = bank * 16 + px[i];
                uint8_t s = palSlot[bq][c];
                bool    onTwo = s != NOT_IN && s > 0 && (palSlot[bp][c] == NOT_IN || (behind && px[i] != 0));
                two[i] = onTwo ? s : 0;
                one[i] = onTwo ? 0 : paletteEntry(bp, c, true);
            }
            tilePut(cpu, e, one, (uint8_t)((behind ? 0 : prio) | flip | (bp << 1)));
            tilePut(cpu, ent[e].second, two, (uint8_t)(0x10 | prio | flip | (bq << 1)));
            ent[e].n2 = (uint8_t)ent[e].second;
        }
        else
        {
            for (int i = 0; i < 64; i++)
                one[i] = paletteEntry(bs, bank * 16 + px[i], true);
            tilePut(cpu, e, one, (uint8_t)((behind ? 0 : prio) | flip | (bs << 1)));
            ent[e].lossy = true;
        }
    }
}

static void __func_in_RAM(wordNames)(t_Z80CPU *cpu, int part, uint16_t w, uint8_t *n1, uint8_t *n2)
{
    int t = w & 0x1FF;
    int e = entMap[part][w];

    if (tileColours(t) == 1)
    {
        *n1 = (w & 0x800) ? NAME_ZERO1 : NAME_ZERO0;
        *n2 = NAME_NONE;
        return;
    }
    if (e == 0)
    {
        e = nameAlloc(part);
        if (e == 0)                                     // More than there are: the same tile in another way, or none.
        {
            for (uint16_t v = 0; v < 8 && e == 0; v++)
                e = entMap[part][(w & 0x9FF) | ((v & 3) << 9) | ((v & 4) << 10)];
            *n1 = e != 0 ? ent[e].n1 : (w & 0x800) ? NAME_ZERO1 : NAME_ZERO0;
            *n2 = e != 0 ? ent[e].n2 : NAME_NONE;
            return;
        }
        owner[e]      = (uint16_t)e;
        entMap[part][w] = (uint16_t)e;
        ent[e].word   = w;
        ent[e].second = 0;
        ent[e].used   = frame;
        wordEncode(cpu, e, w);
    }
    else if (ent[e].gen != tileGen[t] || (ent[e].lossy && lossLimit == 0))
    {
        ent[e].used = frame;
        wordEncode(cpu, e, w);
    }
    ent[e].used = frame;
    *n1 = ent[e].n1;
    *n2 = ent[e].n2;
}

// ---------------------------------------------------------------------------
// The background
// ---------------------------------------------------------------------------
static inline int visibleLines(void)                    // Of the program's picture.
{
    return (reg[0] & 0x06) == 0x06 && (reg[1] & 0x18) == 0x10 ? 224 : 192;
}

static bool __func_in_RAM(cellHidden)(int row, int col, int hs, int fine)
{
    if (!segaGG)
        return false;
    int y = row * 8 - fine, x = (col * 8 + hs) & 255;
    return y + 8 <= 24 || y >= 168 || (x + 8 <= 48 && x < 248) || (x >= 208 && x < 249);
}

static int __func_in_RAM(lineOf)(int line)
{
    return line < 0 ? 0 : line > 191 ? 191 : line;
}

static uint16_t __func_in_RAM(cellWord)(int row, int col, int hs, int top)
{
    int lines = visibleLines();
    int vs = (vR0Line[lineOf(row * 8 - ((vScroll + top) & 7) + 4)] & 0x80) && ((col * 8 + hs) & 255) >= 192 ? 0 : vScroll;
    int r2 = vR2Line[lineOf(row * 8 - ((vScroll + top) & 7) + 4)];
    int nrow, base;

    if (lines == 224)
    {
        base = ((r2 & 0x0C) << 10) | 0x700;
        nrow = (((vs + top) >> 3) + row) & 31;
    }
    else
    {
        base = (r2 & 0x0E) << 10;
        nrow = (vs >> 3) + row;
        while (nrow >= 28)
            nrow -= 28;
    }
    int at = (base + nrow * 64 + col * 2) & 0x3FFF;
    return (uint16_t)((vram[at] | (vram[at + 1] << 8)) & 0x1FFF);
}

static void __func_in_RAM(background)(t_Z80CPU *cpu)
{
    static uint16_t cell[25][32];
    int top  = visibleLines() == 224 ? 16 : 0;
    int fine = (vScroll + top) & 7;
    int rows = fine ? 25 : 24;

    memset(wordSeen, 0, sizeof(wordSeen));
    wordCount = 0;
    for (int row = 0; row < rows; row++)
    {
        int hs = vHsLine[lineOf(row * 8 - fine + 4)];
        for (int col = 0; col < 32; col++)
        {
            uint16_t w = 0xFFFF;
            if (!cellHidden(row, col, hs, fine))
            {
                w = cellWord(row, col, hs, top);
                if (!((wordSeen[w >> 5] >> (w & 31)) & 1))
                {
                    wordSeen[w >> 5] |= 1u << (w & 31);
                    wordIndex[w]       = (uint16_t)wordCount;
                    wordRow[0][wordCount] = (uint8_t)row;
                    words[wordCount++] = w;
                    uint16_t set = tileColours(w & 0x1FF);
                    if (set & 0xFFFE)
                        setAdd(set, (w >> 11) & 1, 1);
                }
                wordRow[1][wordIndex[w]] = (uint8_t)row;
            }
            cell[row][col] = w;
        }
    }

    // New palettes: after the picture was off, or when these are much worse than they were at first.
    int miss = paletteMiss();
    sinceSelect++;
    if (miss > missThen + missThen / 4 + 8)
        missFrames++;
    else
        missFrames = 0;
    if (wasOff || (missFrames > 8 && sinceSelect > 45))
    {
        paletteSelect();
        missThen    = paletteMiss();
        missFrames  = 0;
        sinceSelect = 0;
        wasOff      = false;
        namesFlush();
        memset(slotValid, 0, sizeof(slotValid));
    }
    else if (miss < missThen)
    {
        missThen = miss;
    }
    paletteShow(cpu);

    // Where the names are too few, the screen is split, and then tiles that lose little get one instead of two.
    static const uint8_t limits[] = { 0, 1, 2, 4, 6, 8, 12, 16, 24, 32, 64 };
    static int16_t upper[sizeof(limits)][27], lower[sizeof(limits)][27];        // Names that start and end in a row.
    int need[sizeof(limits)] = { 0 };
    memset(upper, 0, sizeof(upper));
    memset(lower, 0, sizeof(lower));
    for (int i = 0; i < wordCount; i++)
    {
        int loss, n = wordNeeds(words[i], &loss);
        for (unsigned l = 0; l < sizeof(limits); l++)
        {
            int k = n == 2 && loss <= limits[l] ? 1 : n;
            need[l] += k;
            upper[l][wordRow[0][i]] += (int16_t)k;
            lower[l][wordRow[1][i]] += (int16_t)k;
        }
        for (int part = 0; n != 0 && part < 2; part++)
        {
            if (entMap[part][words[i]] != 0)
                ent[entMap[part][words[i]]].used = frame;       // Not to be taken by another.
        }
    }
    unsigned lim = 0;
    int      room2 = 256 - nameFirst2, at = 0;
    if (need[0] > (splitRow ? 230 : 256 - NAME_FIRST))
    {
        // The row where it fits, best the one it was, with as little lost as can be.
        for (lim = 0; lim < sizeof(limits) && at == 0; lim++)
        {
            int a = 0, b = need[lim], bestRoom = -1;
            for (int s = 1; s < 25; s++)
            {
                a += upper[lim][s - 1];
                b -= lower[lim][s - 1];
                int free1 = 256 - NAME_FIRST - a, free2 = room2 - b, least = free1 < free2 ? free1 : free2;
                if (s == splitRow && least >= 0)
                    least += 1000;
                if (least > bestRoom)
                {
                    bestRoom = least;
                    at       = s;
                }
            }
        }
        lim = at ? lim - 1 : sizeof(limits) - 1;
        if (at == 0)
            at = splitRow ? splitRow : 13;
    }
    if ((at != 0) != (splitRow != 0))
        memset(slotValid, 0, sizeof(slotValid));
    if (at == 0 && splitRow != 0)                       // The sprites get their patterns back.
    {
        for (int e = 256; e < 512; e++)
        {
            if (owner[e] == e)
                nameRelease(e);
        }
    }
    splitRow = at;
    if (limits[lim] > lossLimit)                        // Second names must go.
        namesFlush();
    lossLimit = limits[lim];

    for (int row = 0; row < 25; row++)
    {
        for (int col = 0; col < 32; col++)
        {
            if (row >= rows || cell[row][col] == 0xFFFF)
                rowName[0][row][col] = rowName[1][row][col] = NAME_NONE;
            else
                wordNames(cpu, splitRow != 0 && row >= splitRow, cell[row][col], &rowName[0][row][col], &rowName[1][row][col]);
        }
    }
}

// ---------------------------------------------------------------------------
// Sprites
// ---------------------------------------------------------------------------
static void __func_in_RAM(blockDraw)(int b, int x, int y, const uint8_t *px, int h, int zoom)
{
    int left = segaGG ? 48 : (vMode & 0x20) ? 8 : 0, right = segaGG ? 208 : 256;

    for (int r = 0; r < h * zoom; r++)
    {
        int dy = y + r - blockY[b];
        if (dy < 0 || dy > 15)
            continue;
        for (int c = 0; c < 8 * zoom; c++)
        {
            int     dx = x + c - blockX[b];
            uint8_t v = px[(r / zoom) * 8 + c / zoom];
            if (v == 0 || dx < 0 || dx > 15 || x + c < left || x + c >= right || block[b][dy * 16 + dx] != 0)
                continue;
            block[b][dy * 16 + dx] = v;
            blockSet[b] |= (uint16_t)(1 << v);
        }
    }
}

// Collects the sprites into blocks of 16x16, and what the status register says about them.
static void __func_in_RAM(spritesCollect)(void)
{
    static uint32_t occupied[192][8];
    static uint8_t  onLine[192];
    static int16_t  sx[64], sy[64], pat[64];
    static bool     used[64];
    int lines = visibleLines(), top = lines == 224 ? 16 : 0;
    int base = (reg[5] & 0x7E) << 7, tiles = (reg[6] & 0x04) ? 256 : 0;
    int zoom = (reg[1] & 1) ? 2 : 1, h = (reg[1] & 2) ? 16 : 8;
    int n = 0;

    memset(occupied, 0, sizeof(occupied));
    memset(onLine, 0, sizeof(onLine));
    blocks = 0;
    for (int i = 0; i < 64; i++)
    {
        int y = vram[base + i];
        if (y == 0xD0 && lines == 192)
            break;
        y = y >= 0xE0 ? y - 255 : y + 1;
        int x = vram[(base + 128 + i * 2) & 0x3FFF] - ((vMode & 8) ? 8 : 0);
        int t = vram[(base + 129 + i * 2) & 0x3FFF] | tiles;
        if (h == 16)
            t &= ~1;
        y -= top;
        for (int r = 0; r < h * zoom; r++)
        {
            int line = y + r;
            if (line < 0 || line > 191)
                continue;
            if (++onLine[line] > 8)
            {
                vStatus |= 0x40;
                continue;
            }
            const uint8_t *d = &vram[(t * 32 + (r / zoom) * 4) & 0x3FFF];
            uint32_t m = d[0] | d[1] | d[2] | d[3];
            if (m == 0)
                continue;
            for (int k = 0; k < 8 * zoom; k++)
            {
                int px = x + 8 * zoom - 1 - k;
                if (!((m >> (k / zoom)) & 1) || px < 0 || px > 255)
                    continue;
                if ((occupied[line][px >> 5] >> (px & 31)) & 1)
                    vStatus |= 0x20;
                occupied[line][px >> 5] |= 1u << (px & 31);
            }
        }
        if (y >= 192 || y + h * zoom <= 0 || x + 8 * zoom <= 0)
            continue;
        if (segaGG && (y >= 168 || y + h * zoom <= 24 || x + 8 * zoom <= 48 || x >= 208))
            continue;
        sx[n]   = (int16_t)x;
        sy[n]   = (int16_t)y;
        pat[n]  = (int16_t)t;
        used[n] = false;
        n++;
    }

    for (int i = 0; i < n; i++)
    {
        if (used[i])
            continue;
        int x = sx[i], y = sy[i], across = 0, down = 0;
        for (int j = i + 1; j < n && zoom == 1; j++)    // Neighbours on either side.
        {
            if (used[j])
                continue;
            int dx = sx[j] - sx[i], dy = sy[j] - sy[i];
            if (dy == 0 && (dx == 8 || dx == -8) && across == 0)
                across = dx;
            if (h == 8 && dx == 0 && (dy == 8 || dy == -8) && down == 0)
                down = dy;
        }
        if (across < 0)
            x -= 8;
        if (down < 0)
            y -= 8;
        for (int by = y; by < sy[i] + h * zoom && blocks < SPR_BLOCKS; by += 16)
        {
            int b = blocks;
            memset(block[b], 0, 256);
            blockX[b]   = (int16_t)x;
            blockY[b]   = (int16_t)by;
            blockSet[b] = 0;
            for (int j = i; j < n; j++)
            {
                if (used[j] || (j != i && (zoom != 1 || sx[j] < x || sx[j] > x + 8 || sy[j] < by || sy[j] + h > by + 16)))
                    continue;
                uint8_t px[128];
                for (int k = 0; k < h / 8; k++)
                    tilePixels(pat[j] + k, &px[k * 64]);
                blockDraw(b, sx[j], sy[j], px, h, zoom);
                if (j != i)
                    used[j] = true;
            }
            if (blockSet[b] != 0)
                blocks++;
        }
        used[i] = true;
    }
    for (int b = 0; b < blocks; b++)
        setAdd(blockSet[b], 1, 4);
}

static void __func_in_RAM(blockHist)(int b, uint8_t *hist)
{
    memset(hist, 0, 16);
    for (int i = 0; i < 256; i++)
    {
        if (hist[block[b][i]] < 255)
            hist[block[b][i]]++;
    }
    hist[0] = 0;
}

static int __func_in_RAM(blockOne)(const uint8_t *hist, int *p1)
{
    int best = 10000;
    for (int p = 0; p < PALS; p++)
    {
        int l = tileLoss(hist, palTrans[p][1]);
        if (l < best)
        {
            best = l;
            *p1  = p;
        }
    }
    return best;
}

// How many sprites it takes, of which palettes; loss1: the pixels that are off with one.
static int __func_in_RAM(blockBest)(int b, int *p1, int *p2, int *loss1)
{
    uint8_t hist[16];
    int     best2 = 10000, p1Only = 0;

    blockHist(b, hist);
    *loss1 = blockOne(hist, &p1Only);
    *p1 = p1Only;
    if (*loss1 == 0)
        return 1;
    for (int p = 0; p < PALS; p++)
    {
        for (int q = p + 1; q < PALS; q++)
        {
            int l = tileLoss(hist, palTrans[p][1] | palTrans[q][1]);
            if (l < best2)
            {
                best2 = l;
                *p1   = p;
                *p2   = q;
            }
        }
    }
    if (best2 < *loss1)
        return 2;
    *p1 = p1Only;
    return 1;
}

// The slot with this pattern.
static int __func_in_RAM(spriteSlot)(t_Z80CPU *cpu, const uint8_t *px, bool *blank)
{
    uint8_t  plane[3][32];
    uint32_t hash = 2166136261u, any = 0;

    for (int i = 0; i < 32; i++)
    {
        const uint8_t *s = &px[(i & 15) * 16 + ((i & 16) ? 8 : 0)];
        uint8_t a = 0, b = 0, c = 0;
        for (int x = 0; x < 8; x++)
        {
            uint8_t v = *s++;
            a = (uint8_t)((a << 1) | (v & 1));
            b = (uint8_t)((b << 1) | ((v >> 1) & 1));
            c = (uint8_t)((c << 1) | (v >> 2));
        }
        plane[0][i] = a;
        plane[1][i] = b;
        plane[2][i] = c;
        any |= a | b | c;
        hash = (hash ^ (uint32_t)(a | (b << 8) | (c << 16))) * 16777619u;
        hash ^= hash >> 15;
    }
    *blank = any == 0;
    if (any == 0)
        return 0;
    int      best = 1;
    uint16_t age = 0;
    for (int s = 1; s < (splitRow ? nameFirst2 / 4 : SPR_SLOTS); s++)
    {
        if (slotValid[s] && slotHash[s] == hash)
        {
            slotUsed[s] = frame;
            return s;
        }
        uint16_t a = slotValid[s] ? (uint16_t)(frame - slotUsed[s]) : 0xFFFF;
        if (a > age)
        {
            age  = a;
            best = s;
        }
    }
    for (int i = 0; i < 3; i++)
        f18Put(cpu, (uint32_t)(F18_SPRPAT + i * F18_PLANE + best * 32), plane[i], 32);
    slotValid[best] = true;
    slotHash[best]  = hash;
    slotUsed[best]  = frame;
    return best;
}

static void __func_in_RAM(sprites)(t_Z80CPU *cpu)
{
    static uint8_t kind[SPR_BLOCKS], pa[SPR_BLOCKS], pb[SPR_BLOCKS];
    static int16_t lossOf[SPR_BLOCKS];
    static uint8_t px[256];
    uint8_t sat[SPR_MAX * 4];
    int     total = 0, at = 0, masks = 0;
    bool    blank;

    if (segaGG && (vHsLine[96] & 7) != 0)
        masks = 9;                                      // Over what comes in at the right edge.
    for (int b = 0; b < blocks; b++)
    {
        int p = 0, q = 0, loss = 0;
        kind[b]   = (uint8_t)blockBest(b, &p, &q, &loss);
        pa[b]     = (uint8_t)p;
        pb[b]     = (uint8_t)q;
        lossOf[b] = (int16_t)loss;
        total += kind[b];
    }
    if (total + masks > SPR_MAX)
        masks = 0;
    if (splitRow != 0 && total > nameFirst2 / 4 - 1)    // From the next frame on.
    {
        nameFirst2 = (total + total / 4 + 4) * 4;
        namesFlush();
    }
    while (total > SPR_MAX)                             // Those that lose least first.
    {
        int best = -1, p = 0;
        for (int b = 0; b < blocks; b++)
        {
            if (kind[b] == 2 && (best < 0 || lossOf[b] < lossOf[best]))
                best = b;
        }
        if (best < 0)
            break;
        uint8_t hist[16];
        blockHist(best, hist);
        (void)blockOne(hist, &p);
        pa[best]   = (uint8_t)p;
        kind[best] = 1;
        total--;
    }

    for (int i = 0; i < masks; i++)
    {
        memset(px, 1, sizeof(px));
        int slot = spriteSlot(cpu, px, &blank);
        sat[at++] = (uint8_t)(23 + i * 16);
        sat[at++] = 208;
        sat[at++] = (uint8_t)(slot * 4);
        sat[at++] = 0x10 | ((PALS - 1) << 1);
    }
    for (int i = 0; i < blocks; i++)
    {
        // Too many even so: the first half always, the others in turn.
        int b = blocks <= SPR_MAX || i < 16 ? i : 16 + (i - 16 + frame * 8) % (blocks - 16);
        for (int k = 0; k < kind[b] && at < SPR_MAX * 4; k++)
        {
            int p = k == 0 ? pa[b] : pb[b];
            for (int j = 0; j < 256; j++)
            {
                uint8_t v = block[b][j];
                bool    mine = ((palTrans[p][1] >> v) & 1) != 0;
                bool    other = kind[b] == 2 && ((palTrans[k == 0 ? pb[b] : pa[b]][1] >> v) & 1);
                // What both have or neither has is the first one's.
                if (v == 0 || (k == 0 ? !mine && other : !mine || other))
                    px[j] = 0;
                else
                    px[j] = paletteEntry(p, 16 + v, false);
            }
            int slot = spriteSlot(cpu, px, &blank);
            if (blank)
                continue;
            int x = blockX[b];
            sat[at++] = (uint8_t)(blockY[b] - 1);
            sat[at++] = (uint8_t)(x < 0 ? x + 32 : x);
            sat[at++] = (uint8_t)(slot * 4);
            sat[at++] = (uint8_t)(0x10 | (p << 1) | (x < 0 ? 0x80 : 0));
        }
    }
    if (at < SPR_MAX * 4)
        sat[at++] = 0xD0;
    f18Put(cpu, F18_SAT, sat, (uint32_t)at);
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
// At every line: the scroll registers and register 1 from the tables.
static const uint8_t gpuProgram[] = {
    0xD0, 0x60, 0x70, 0x00,                             // loop: movb @>7000,r1     the line just done
    0x09, 0x81,                                         //       srl  r1,8
    0xD8, 0x21, 0x3A, 0x00, 0x60, 0x1B,                 //       movb @>3a00(r1),@>601b
    0xD8, 0x21, 0x3A, 0x00, 0x60, 0x19,                 //       movb @>3a00(r1),@>6019
    0xD8, 0x21, 0x3B, 0x00, 0x60, 0x01,                 //       movb @>3b00(r1),@>6001
    0xD8, 0x21, 0x3E, 0x00, 0x60, 0x04,                 //       movb @>3e00(r1),@>6004
    0xD8, 0x21, 0x3F, 0x00, 0x60, 0x03,                 //       movb @>3f00(r1),@>6003
    0xD8, 0x21, 0x3F, 0x00, 0x60, 0x0B,                 //       movb @>3f00(r1),@>600b
    0x03, 0x40,                                         //       idle
    0x10, 0xE9                                          //       jmp  loop
};

static void layoutSega(t_Z80CPU *cpu)
{
    static const uint8_t attr[NAME_FIRST] = { 0x10, 2 << 1, 0 << 1 };
    static const uint8_t end = 0xD0;
    uint8_t zero[64];

    f18RegNow(cpu, 1, 0x80);
    f18Reg(cpu, 0, 0x00);
    f18Reg(cpu, 2, F18_NAME1 >> 10);
    f18Reg(cpu, 3, F18_ATTR >> 6);
    f18Reg(cpu, 4, F18_PAT >> 11);
    f18Reg(cpu, 5, F18_SAT >> 7);
    f18Reg(cpu, 6, F18_SPRPAT >> 11);
    f18Reg(cpu, 10, F18_NAME2 >> 10);
    f18Reg(cpu, 11, F18_ATTR >> 6);
    f18Reg(cpu, 29, 0x11);                              // Row 25 is on the next page; planes 2K apart.
    f18Reg(cpu, 30, 31);
    f18Reg(cpu, 32, F18_BML >> 6);
    f18Reg(cpu, 49, 0xB3);                              // Layer 2, ECM 3 tiles and sprites.
    f18Reg(cpu, 50, 0x01);                              // Layer 2 over sprites only where it says so.
    f18Reg(cpu, 51, SPR_MAX);
    f18Put(cpu, F18_GPU, gpuProgram, sizeof(gpuProgram));
    memset(zero, 0, sizeof(zero));
    for (int i = 0; i < 3; i++)
    {
        f18Put(cpu, (uint32_t)(F18_PAT + i * F18_PLANE), zero, NAME_FIRST * 8);
        f18Put(cpu, (uint32_t)(F18_SPRPAT + i * F18_PLANE), zero, 32);  // No sprite has this one.
    }
    f18Put(cpu, F18_ATTR, attr, NAME_FIRST);
    f18Put(cpu, F18_ATTR2, attr, NAME_FIRST);
    f18Put(cpu, F18_SAT, &end, 1);
    f18RegNow(cpu, 54, F18_GPU >> 8);
    f18RegNow(cpu, 55, F18_GPU & 0xFF);                 // It comes to its IDLE at once.
    physRegKnown[25] = physRegKnown[27] = physRegKnown[1] = false;
    physRegKnown[3] = physRegKnown[4] = physRegKnown[11] = false;
    namesFlush();
    memset(slotValid, 0, sizeof(slotValid));
    splitRow   = 0;
    nameFirst2 = 20;
    gpuOn     = false;
    wasOff    = true;
    layoutTms = false;
}

static void layoutLegacy(t_Z80CPU *cpu)
{
    f18Reg(cpu, 50, 0);
    f18Reg(cpu, 49, 0);
    f18Reg(cpu, 31, 0);
    f18Reg(cpu, 29, 0);
    f18Reg(cpu, 24, 0);
    for (uint8_t r = 25; r <= 28; r++)
        f18RegNow(cpu, r, 0);
    f18Reg(cpu, 30, 4);
    physRegKnown[1] = false;
    memset(tmsDirty, 0xFF, sizeof(tmsDirty));
    layoutTms = true;
}

static void __func_in_RAM(showLegacy)(t_Z80CPU *cpu)
{
    if (!layoutTms)
        layoutLegacy(cpu);
    f18Palette(cpu, tmsColours, 16);
    for (int i = 0; i < 16; i++)
    {
        for (int k = 0; k < 32 && tmsDirty[i] != 0; k++)
        {
            if ((tmsDirty[i] >> k) & 1)
                f18Put(cpu, (uint32_t)(i * 1024 + k * 32), &vram[i * 1024 + k * 32], 32);
        }
        tmsDirty[i] = 0;
    }
    f18Reg(cpu, 0, vMode & 0x02);
    f18Reg(cpu, 1, 0x80 | (reg[1] & 0x5B));
    f18Reg(cpu, 2, reg[2] & 0x0F);
    f18Reg(cpu, 3, reg[3]);
    f18Reg(cpu, 4, reg[4] & 0x07);
    f18Reg(cpu, 5, reg[5] & 0x7F);
    f18Reg(cpu, 6, reg[6] & 0x07);
    f18Reg(cpu, 7, reg[7]);
}

static void segaTmsShow(t_Z80CPU *cpu);

static void __func_in_RAM(show)(t_Z80CPU *cpu)
{
    uint8_t scroll[256], on[256], patreg[256], attrreg[256];
    bool    any = false, split = segaGG;
    int     fine;

    frame++;
    if (segaTms)
    {
        segaTmsShow(cpu);
        return;
    }
    if (!(vMode & 0x04))
    {
        showLegacy(cpu);
        return;
    }
    if (layoutTms)
        layoutSega(cpu);

    for (int i = 0; i < 192; i++)
        any |= vShowLine[i] != 0;
    f18Reg(cpu, 24, segaGG ? 3 : 0);                    // The backdrop: black, entry 56, or the border's colour.
    f18Reg(cpu, 7, segaGG ? 8 : reg[7] & 15);
    if (!any)
    {
        f18Reg(cpu, 50, 0x01);
        f18RegNow(cpu, 1, 0x80);
        gpuOn  = false;
        wasOff = true;
        paletteShow(cpu);
        return;
    }

    setCount = 0;
    spritesCollect();
    background(cpu);
    sprites(cpu);

    fine = (vScroll + (visibleLines() == 224 ? 16 : 0)) & 7;
    for (int i = 0; i < 192; i++)
    {
        int at = i == 0 ? 255 : i - 1;
        scroll[at] = (uint8_t)(256 - vHsLine[i]);
        on[at]     = vShowLine[i] && !(segaGG && (i < 24 || i >= 168)) ? 0xC0 : 0x80;
        patreg[at]  = splitRow != 0 && i + fine >= splitRow * 8 ? F18_SPRPAT >> 11 : F18_PAT >> 11;
        attrreg[at] = splitRow != 0 && i + fine >= splitRow * 8 ? F18_ATTR2 >> 6 : F18_ATTR >> 6;
        split |= vHsLine[i] != vHsLine[0] || vShowLine[i] != vShowLine[0];
    }
    split |= splitRow != 0;
    for (int i = 191; i < 255; i++)
    {
        patreg[i]  = patreg[255];
        attrreg[i] = attrreg[255];
        scroll[i] = scroll[255];
        on[i]     = on[255];
    }

    // The bitmap layer over the left column, one colour of four.
    uint8_t index = segaGG ? 56 : reg[7] & 15;
    if (segaGG || (vMode & 0x20))
    {
        uint8_t bml[384];
        memset(bml, (index & 3) * 0x55, sizeof(bml));
        f18Put(cpu, F18_BML, bml, sizeof(bml));
        f18Reg(cpu, 33, segaGG ? 40 : 0);
        f18Reg(cpu, 34, 0);
        f18Reg(cpu, 35, 8);
        f18Reg(cpu, 36, 192);
        f18Reg(cpu, 31, (uint8_t)(0xC0 | (index >> 2)));
    }
    else
    {
        f18Reg(cpu, 31, 0);
    }

    f18Reg(cpu, 26, (uint8_t)fine);
    f18Reg(cpu, 28, (uint8_t)fine);
    f18Put(cpu, F18_NAME1, rowName[0][0], 24 * 32);
    f18Put(cpu, F18_NAME2, rowName[1][0], 24 * 32);
    f18Put(cpu, F18_NAME1 ^ 0x800, rowName[0][24], 32);
    f18Put(cpu, F18_NAME2 ^ 0x800, rowName[1][24], 32);

    if (split)
    {
        f18Put(cpu, F18_SCROLL, scroll, 256);
        f18Put(cpu, F18_SHOW, on, 256);
        f18Put(cpu, F18_PATREG, patreg, 256);
        f18Put(cpu, F18_ATTRREG, attrreg, 256);
        if (!gpuOn)
        {
            f18RegNow(cpu, 27, scroll[255]);
            f18RegNow(cpu, 25, scroll[255]);
            f18RegNow(cpu, 1, on[255]);
        }
        f18Reg(cpu, 50, 0x41);
        gpuOn = true;
        physRegKnown[1] = physRegKnown[25] = physRegKnown[27] = false;
        physRegKnown[3] = physRegKnown[4] = physRegKnown[11] = false;
    }
    else
    {
        f18Reg(cpu, 50, 0x01);
        gpuOn = false;
        f18Reg(cpu, 3, F18_ATTR >> 6);
        f18Reg(cpu, 4, F18_PAT >> 11);
        f18Reg(cpu, 11, F18_ATTR >> 6);
        f18Reg(cpu, 27, scroll[255]);
        f18Reg(cpu, 25, scroll[255]);
        f18Reg(cpu, 1, 0xC0);
    }
}


// ---------------------------------------------------------------------------
// A TMS9918A: no tiles of its own to give the Sega's, so the picture is drawn here, a line at a time as the Sega's
// VDP would (mode 4: tiles, scroll, sprites), and goes to it as Graphics II (NabuG2.inl), the nearest of its 15
// colours, two in each 8 dots. The Game Gear's 160x144 in the middle. The Sega's own TMS9918A modes go to it as
// they are: registers, and the VRAM a byte at a time (phys has what it has).
// ---------------------------------------------------------------------------
#define G2_HOT(f)           f                       // The firmware's SRAM is full: from flash.
#include "NabuG2.inl"
static uint16_t  segaOldAt;
static uint64_t  segaOldByteAt;

// Line l (0-191) of the picture, as the TMS9918A's colours (tc: the 32 of the CRAM).
static void segaTmsLine(int l, uint8_t *out, const uint8_t *tc, uint8_t back)
{
    int     lines = visibleLines(), top = lines == 224 ? 16 : 0;
    uint8_t r0 = vR0Line[l], r2 = vR2Line[l], prio[256];
    int     hs = vHsLine[l];

    if (!vShowLine[l] || (segaGG && (l < 24 || l >= 168)))
    {
        memset(out, segaGG ? 1 : back, 256);
        return;
    }
    for (int x = 0; x < 256; x++)
    {
        int vs = (r0 & 0x80) && x >= 192 ? 0 : vScroll;
        int v = l + top + vs, base, nrow;
        if (lines == 224)
        {
            base = ((r2 & 0x0C) << 10) | 0x700;
            nrow = (v >> 3) & 31;
        }
        else
        {
            base = (r2 & 0x0E) << 10;
            v %= 224;
            nrow = v >> 3;
        }
        int      bx = (x - hs) & 255, at = (base + nrow * 64 + (bx >> 3) * 2) & 0x3FFF;
        uint16_t w  = (uint16_t)(vram[at] | (vram[at + 1] << 8));
        int      fy = (w & 0x400) ? 7 - (v & 7) : v & 7, b = (w & 0x200) ? bx & 7 : 7 - (bx & 7);
        const uint8_t *d = &vram[((w & 0x1FF) * 32 + fy * 4) & 0x3FFF];
        int      c = ((d[0] >> b) & 1) | (((d[1] >> b) & 1) << 1) | (((d[2] >> b) & 1) << 2) | (((d[3] >> b) & 1) << 3);
        out[x]  = tc[((w & 0x800) ? 16 : 0) + c];
        prio[x] = (uint8_t)((w & 0x1000) && c != 0);
    }
    int base = (reg[5] & 0x7E) << 7, tiles = (reg[6] & 0x04) ? 256 : 0;
    int zoom = (reg[1] & 1) ? 2 : 1, h = (reg[1] & 2) ? 16 : 8, shown = 0;
    uint8_t done[32] = { 0 };
    for (int i = 0; i < 64; i++)
    {
        int y = vram[base + i];
        if (y == 0xD0 && lines == 192)
            break;
        y = (y >= 0xE0 ? y - 255 : y + 1) - top;
        int r = l - y;
        if (r < 0 || r >= h * zoom)
            continue;
        if (++shown > 8)
            break;
        int x0 = vram[(base + 128 + i * 2) & 0x3FFF] - ((r0 & 8) ? 8 : 0);
        int t  = vram[(base + 129 + i * 2) & 0x3FFF] | tiles;
        if (h == 16)
            t &= ~1;
        const uint8_t *d = &vram[(t * 32 + (r / zoom) * 4) & 0x3FFF];
        for (int k = 0; k < 8 * zoom; k++)
        {
            int x = x0 + k, b = 7 - k / zoom;
            if (x < 0 || x > 255 || (done[x >> 3] & (1 << (x & 7))))
                continue;
            int c = ((d[0] >> b) & 1) | (((d[1] >> b) & 1) << 1) | (((d[2] >> b) & 1) << 2) | (((d[3] >> b) & 1) << 3);
            if (c == 0)
                continue;
            done[x >> 3] |= (uint8_t)(1 << (x & 7));
            if (!prio[x])
                out[x] = tc[16 + c];
        }
    }
    if (r0 & 0x20)
        memset(out, back, 8);
    if (segaGG)
    {
        memset(out, 1, 48);
        memset(out + 208, 1, 48);
    }
}

// The Sega's TMS9918A modes: a byte of its VRAM that the TMS9918A does not have yet. False: none.
static bool segaOldSend(t_Z80CPU *cpu)
{
    unsigned i = segaOldAt;
    for (int n = 0; n < 512; n++, i = (i + 1) & 0x3FFF)
    {
        if (phys[i] == vram[i])
            continue;
        g2Out(cpu, NABU_IO_VDP_CTRL, (uint8_t)i);
        g2Out(cpu, NABU_IO_VDP_CTRL, (uint8_t)((i >> 8) | 0x40));
        g2Out(cpu, NABU_IO_VDP_DATA, vram[i]);
        phys[i]   = vram[i];
        segaOldAt = (uint16_t)((i + 1) & 0x3FFF);
        return true;
    }
    segaOldAt = (uint16_t)i;
    return false;
}

static bool segaTmsSend(t_Z80CPU *cpu)
{
    return segaG2 ? g2Send(cpu) : segaOldSend(cpu);
}

static void segaTmsShow(t_Z80CPU *cpu)
{
    if (!(vMode & 0x04))
    {
        if (segaG2)                                     // All of it again.
        {
            for (int i = 0; i < 0x4000; i++)
                phys[i] = (uint8_t)~vram[i];
            segaG2 = false;
        }
        static const uint8_t mask[8] = { 0x02, 0x5B, 0x0F, 0xFF, 0x07, 0x7F, 0x07, 0xFF };     // No interrupts: the NABU's.
        for (int r = 0; r < 8; r++)
        {
            uint8_t v = (uint8_t)((r == 0 ? vMode : reg[r]) & mask[r]);
            if (r == 1)
                v |= 0x80;
            g2Out(cpu, NABU_IO_VDP_CTRL, v);
            g2Out(cpu, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | r));
        }
#ifdef NABU_HOST
        while (g2Now && segaOldSend(cpu))
            ;
#endif
        return;
    }
    if (!segaG2)
    {
        g2Start(cpu);
        segaG2 = true;
    }
    uint8_t tc[32], line[256];
    for (int i = 0; i < 32; i++)
        tc[i] = g2Near(colour(i));
    uint8_t back = segaGG ? 1 : tc[16 + (reg[7] & 15)];
    for (int l = 0; l < 192; l++)
    {
        segaTmsLine(l, line, tc, back);
        g2Put(l, line);
    }
    g2Shown(cpu);
}

// ---------------------------------------------------------------------------
// The VDP the program sees
// ---------------------------------------------------------------------------
static void __func_in_RAM(segaInt)(t_Z80CPU *cpu)
{
    bool want = ((vStatus & 0x80) && (reg[1] & 0x20)) || (vLineInt && (reg[0] & 0x10));
    if (cpu->swIntAssert != want)
    {
        cpu->swIntAssert = want;
#if !defined(NABU_HOST) && !defined(NAPP_PLUGIN)
        Z80_INLINE_INT(&cpu->_Z80, want);
#endif
    }
}

static void __func_in_RAM(segaWrite)(uint16_t addr, uint8_t data)
{
    if (vram[addr] == data)
        return;
    vram[addr] = data;
    tileGen[addr >> 5]++;
    tmsDirty[addr >> 10] |= 1u << ((addr >> 5) & 31);
}

uint8_t __func_in_RAM(NabuSega_VDP)(t_Z80CPU *cpu, bool read, bool control, uint8_t data)
{
    uint8_t result = 0xFF;

    if (control && read)
    {
        result   = (uint8_t)(vStatus | 0x1F);
        vStatus  = 0;
        vLineInt = false;
        vSecond  = false;
        segaInt(cpu);
    }
    else if (control)
    {
        if (!vSecond)
        {
            vSecond = true;
            vLatch  = data;
            vAddr   = (uint16_t)((vAddr & 0x3F00) | data);
            return 0xFF;
        }
        vSecond = false;
        vCode   = data >> 6;
        vAddr   = (uint16_t)(vLatch | ((data & 0x3F) << 8));
        if (vCode == 0)
        {
            vBuf  = vram[vAddr];
            vAddr = (vAddr + 1) & 0x3FFF;
        }
        else if (vCode == 2)
        {
            reg[data & 0x0F] = vLatch;
            segaInt(cpu);
        }
    }
    else if (read)
    {
        vSecond = false;
        result  = vBuf;
        vBuf    = vram[vAddr];
        vAddr   = (vAddr + 1) & 0x3FFF;
    }
    else
    {
        vSecond = false;
        vBuf    = data;
        if (vCode == 3)
        {
            if (!segaGG)
            {
                cram[vAddr & 0x1F] = data & 0x3F;
            }
            else if (vAddr & 1)
            {
                cram[vAddr & 0x3E] = vCramLatch;
                cram[vAddr & 0x3F] = data;
            }
            else
            {
                vCramLatch = data;
            }
        }
        else
        {
            segaWrite(vAddr, data);
        }
        vAddr = (vAddr + 1) & 0x3FFF;
    }
    return result;
}

uint8_t __func_in_RAM(NabuSega_Counter)(bool horizontal)
{
    if (horizontal)
    {
#ifdef SEGA_CLOCK
        int h = cycAcc * 3 / 4;                         // Two pixels, 342 of them a line.
#else
        int h = (int)(time_us_64() % 64) * 171 / 64;
#endif
        return (uint8_t)(h > 0x93 ? h + 0xE9 - 0x94 : h);
    }
    return (uint8_t)(vLine > (visibleLines() == 224 ? 0xEA : 0xDA) ? vLine - 6 : vLine);
}

// The next line. The picture is made when the last one is done.
static void __func_in_RAM(segaNext)(t_Z80CPU *cpu)
{
    int vis = visibleLines();

    if (++vLine >= vTotal)
    {
        vLine     = 0;
        vTotal    = SEGA_LINES - syncShort;
        syncShort = 0;
    }
    if (vLine == 0)
        vScroll = reg[9];
    if (vLine < vis)
    {
        int l = vLine - (vis == 224 ? 16 : 0);
        if (l >= 0 && l < 192)
        {
            vHsLine[l]   = (reg[0] & 0x40) && vLine < 16 ? 0 : reg[8];
            vR2Line[l]   = reg[2];
            vR0Line[l]   = reg[0];
            if (l == 96)
                vMode = reg[0];
            vShowLine[l] = (reg[1] & 0x40) != 0;
        }
    }
    if (vLine == vis)
    {
        if (!late)
        {
            show(cpu);
            skipped = 0;
        }
        else
        {
            skipped++;
        }
#ifdef NABU_HOST
        NabuHost_SegaFrame();
#endif
    }
    if (vLine <= vis)
    {
        if (vLineCount-- == 0)
        {
            vLineCount = reg[10];
            vLineInt   = true;
        }
    }
    else
    {
        vLineCount = reg[10];
    }
    if (vLine == vis + 1)
        vStatus |= 0x80;
    segaInt(cpu);
}

void __func_in_RAM(NabuSega_Line)(t_Z80CPU *cpu)
{
    if (!segaOn)
        return;
    int sync = visibleLines() == 224 ? 208 : 192;
    if (segaTms)
    {
#ifdef NABU_HOST
        for (int i = 0; i < G2_LINE_PER; i++)
            (void)segaTmsSend(cpu);
#else
        uint64_t now = time_us_64();
        if (now >= segaOldByteAt && segaTmsSend(cpu))
            segaOldByteAt = now + G2_BYTE_US;
#endif
    }

    // The F18A's frame flag must come up as line 192 starts.
    if (vLine + 1 >= sync - SEGA_WATCH && vLine + 1 <= sync)
    {
        bool flag = (Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0x80) != 0;
        if (flag && !syncSeen)
        {
            syncSeen  = true;
            syncShort = sync - (vLine + 1);             // Late by that. The next frame is so much shorter.
        }
        if (vLine + 1 == sync)
        {
#ifdef NABU_HOST
            if (!syncSeen && syncHold < 2 * SEGA_LINES)
            {
                syncHold++;
                return;
            }
#else
            uint64_t now = time_us_64();
            if (!syncSeen)
            {
                uint64_t until = now + SEGA_FRAME_US + 1000;
                while (!(Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0x80) && time_us_64() < until)
                    tight_loop_contents();
                now = time_us_64();
            }
            uint64_t want = frameBase + SEGA_FRAME_US;
            frameBase = syncSeen && now > want && now - want < 2 * SEGA_FRAME_US ? want : now;
            late      = now - frameBase > 12000 && skipped < 4;
            syncShort = 0;
#endif
            syncSeen = false;
            syncHold = 0;
        }
    }
    segaNext(cpu);
}

#if !defined(NABU_HOST) && !defined(NAPP_PLUGIN)
void __func_in_RAM(NabuSega_Run)(t_Z80CPU *cpu)
{
    int now = (int)cpu->_Z80.cycles;
    int d   = now - cycLast;

    cycLast = now;
    cycAcc += d < 0 ? now : d == 0 ? 4 : d;             // Nothing counted: the debug shell's single steps.
    if (cycAcc < NSEGA_LINE_CYCLES)
        return;
    cycAcc -= NSEGA_LINE_CYCLES;
    NabuSega_Line(cpu);

    // Not before its time.
    int      from  = vLine - (visibleLines() == 224 ? 208 : 192);
    uint64_t due   = frameBase + (uint32_t)((from < 0 ? from + SEGA_LINES : from) * SEGA_FRAME_US / SEGA_LINES);
    uint64_t limit = time_us_64() + 200, at;
    while ((at = time_us_64()) < due && at < limit)
    {
        if (segaTms && at >= segaOldByteAt && segaTmsSend(cpu))
            segaOldByteAt = at + G2_BYTE_US;
    }
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
void NabuSega_Start(t_Z80CPU *cpu, bool gameGear)
{
    static const uint8_t after[11] = { 0x36, 0xA0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFB, 0x00, 0x00, 0x00, 0xFF };

    memset(vram, 0, sizeof(vram));
    memset(cram, 0, sizeof(cram));
    memset(reg, 0, sizeof(reg));
    memcpy(reg, after, sizeof(after));                  // As the Sega's own ROM leaves them.
    memset(phys, 0, sizeof(phys));
    memset(physRegKnown, 0, sizeof(physRegKnown));
    memset(physPal, 0xFF, sizeof(physPal));
    memset(tileSetGen, 0xFF, sizeof(tileSetGen));
    memset(tileGen, 0, sizeof(tileGen));
    memset(vHsLine, 0, sizeof(vHsLine));
    memset(vR2Line, 0xFF, sizeof(vR2Line));
    memset(vShowLine, 0, sizeof(vShowLine));
    memset(vR0Line, 0, sizeof(vR0Line));
    vMode      = reg[0];
    segaGG     = gameGear;
    vSecond    = false;
    vStatus    = 0;
    vLineInt   = false;
    vLineCount = 0xFF;
    vScroll    = 0;
    vLine      = 0;
    vTotal     = SEGA_LINES;
    vAddr      = 0;
    vCode      = 0;
    vBuf       = 0;
    vCramLatch = 0;
    frame      = 1;
    lossLimit  = 0;
    missThen   = missFrames = sinceSelect = 0;
    syncSeen   = false;
    syncShort  = syncHold = skipped = 0;
    late       = false;
#ifndef NABU_HOST
    frameBase  = time_us_64();
#endif
#ifdef SEGA_CLOCK
    cycLast    = cycAcc = 0;
#endif
    paletteFixed();
    uint8_t cols, vdp;
    int8_t  wide = -1;
    NabuMenu_Screen(&cols, &wide, &vdp);                // As the menu found it: asking again would lock an F18A.
    segaTms = wide >= 0 ? wide != 1 : !NabuF18A_Present(cpu);
    segaG2  = false;
    segaOldAt = 0;
    segaOldByteAt = 0;
    if (segaTms)
    {
        g2Init(&cpu->_z80PSRAM->RAM[NABU_HCCA_BANK * MEMORY_PAGE_SIZE]);   // No programs from the HCCA meanwhile.
        for (int i = 0; i < 0x4000; i++)
            phys[i] = (uint8_t)~vram[i];
    }
    else
    {
        f18Unlock(cpu);
        f18RegNow(cpu, 15, 0);
        f18RegNow(cpu, 48, 1);
        layoutSega(cpu);
    }
    segaOn     = true;
    f18Restore = true;
}

void NabuSega_Stop(t_Z80CPU *cpu)
{
    if (!segaOn)
        return;
    segaOn = false;
    cpu->swIntAssert = false;
}
