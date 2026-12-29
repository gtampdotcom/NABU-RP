/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuNes.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - NES cartridges, with an F18A and the AY
//
//                  The 6502, the PPU and the sound chip are emulated here, the Z80 is halted. A line is
//                  113 2/3 of the 6502's clocks, 262 of them a frame, which is kept in step with the
//                  F18A's. What a line's scroll registers and banks are is taken down as it starts, and
//                  after the last one the picture is made of that.
//
//                  Background: the F18A's tile layer with 30 rows, two planes and an attribute for each
//                  place, two pages that scroll as the NES's do. Pattern names are given out as tiles come
//                  into sight, so that a bank that is switched costs only the names. If there are more
//                  than 255 tiles in sight, the lines below some row use a second table of patterns.
//                  The GPU sets the scroll registers, pages, pattern table and display at the lines where
//                  they change.
//
//                  Sprites: those that are close together are drawn into 16x16 ones of 7 colours, as two
//                  of the NES's palettes have 6. What is behind the background or another sprite, or the
//                  ninth in a line, is left out in the drawing.
//
//                  F18A VRAM:
//                    0000-0FFF  Two pages of names and two of attributes
//                    1000-1FFF  Tile patterns             2000-2FFF  Those of the lower part
//                    3000-3BFF  Sprite patterns, a plane every 400
//                    3C00-3C7F  Sprite attributes         3C80-3CFF  GPU program
//                    3D00-3DFF  What changes at which line
//                    3E00-3FDF  Bitmap layer: hides the left column
//
//                  Sound: the two pulse channels are AY channels of the same period, the triangle is a
//                  square, the noise takes a silent channel or shares the quietest. No samples.
//
//                  Not here: PAL timing, light gun, sound chips in cartridges, saving what
//                  is in battery backed RAM.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/): napp_fw.h is the firmware.
#include "napp_fw.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuNes.h"
#endif
#include <string.h>
#ifdef NAPP_PLUGIN
#include "NabuG2.inl"                                   // A TMS9918A's picture.
#define NES_TMS
#endif

#define NES_LINES           262
#define NES_FRAME_US        16667
#define NES_WATCH           40              // Lines before the picture's end that the F18A's frame flag is looked for.
#define NES_TILES           0x8000          // 512K of patterns.
#define NES_CTX             16
#define NES_SPLITS          32
#define NES_SLOTS           32

// F18A VRAM.
#define NF_PAT              0x1000
#define NF_SPR              0x3000
#define NF_SAT              0x3C00
#define NF_GPU              0x3C80
#define NF_SPLIT            0x3D00
#define NF_BML              0x3E00
#define NF_PLANE            0x0800
#define NF_SPLANE           0x0400

#define IRQ_FRAME           1
#define IRQ_DMC             2
#define IRQ_MAP             4

static bool      nesOn;
static t_Z80CPU *nesCpu;

// 6502.
static uint8_t   rA, rX, rY, rS, fC, fZ, fI, fD, fV, fN;        // fZ: zero if it is set. fN: bit 7.
static uint16_t  rPC;
static uint8_t   nesNmi;                                        // 2: after another instruction.
static bool      nesJam;
static uint8_t   nesIrq;
static int32_t   nesCyc;                                        // Clocks of this run.
static int       nesThird;
static uint8_t   ram[0x800];
static uint8_t  *rd[8];                                         // 8K each, NULL = nothing there.
static uint8_t  *wrRam;                                         // 6000-7FFF.

// Cartridge.
static uint8_t  *prg, *chr, *prgRam;
static uint32_t  prg8, chr1;                                    // 8K and 1K banks.
static bool      chrRam, chrOff;                                // chrOff: mapper 185's protection.
static uint32_t  chrRamFrom;                                    // Banks from there are RAM.
static uint16_t  chrPage[8], chrAlt[8];                         // chrAlt: MMC2 and 4, after tile FE. MMC5: background.
static uint8_t   ntPage[4];
static int       mapper;
static uint8_t   mr[32];                                        // The mapper's registers.
static uint16_t  mw[12];
static bool      irqOn;
static int32_t   irqCount;
static int       irqPre;
static bool      mapCycles;                                     // Its IRQ counts clocks.
static bool      mapLines;                                      // Or lines.
static bool      fourPages;                                     // Has RAM for all name tables.
static uint8_t   mapLatch[2];

// PPU.
static uint8_t   ciram[0x1000], oam[256], pal[32];
static uint8_t   pCtrl, pMask, pStatus, pOam, pBuf, pBus;
static uint16_t  pV, pT;
static uint8_t   pX;
static bool      pW;
static int       nLine;

typedef struct { uint16_t chr[8], alt[8]; uint8_t nt[4], ctrl, ex; } t_NesCtx;     // ex: MMC5, 80h = patterns and attributes by place.
typedef struct { uint16_t v; uint8_t x, ctx, mask; } t_NesLine;
static t_NesCtx  ctxs[NES_CTX];
static int       ctxCount;
static t_NesLine lines[240];
#ifdef NES_TMS
static bool      nesTms;                                        // A TMS9918A: each line drawn as it starts (nesRefLine).
static int16_t   nesTmsY[240];                                  // Its line, -1: none.
#endif

// Names.
// The third part has half as many, where the page of the F18A's name table is that is not shown.
static uint8_t   nameHead[3][256], nameNext[3][256];            // Lists of names by nameHash of their tiles.
static uint16_t  nameTile[3][256], nameUsed[3][256];
static int       nameCount[3];                                  // In this picture.
static int       thirdFrom;                                     // 0 or 128, -1: none.
static uint8_t   tileDirty[0x800];                              // Patterns in RAM: bits for the parts.
static uint16_t  nesFrame;
static int       nameHand[3];
static uint16_t  rowFrame[2][30];
static uint8_t   rowLines[2][30], rowKey[2][30];

// Sprites.
typedef struct { uint8_t x0, y0, x1, y1, pals, count, spr[16]; } t_NesBlock;
static uint8_t   sprPix[64][128];
static uint8_t   sprY[64];
static uint32_t  owned[240][8];
static t_NesBlock nBlock[64];
static int       nBlocks;
static uint32_t  nSlotHash[NES_SLOTS];
static uint16_t  nSlotUsed[NES_SLOTS];
static bool      nSlotValid[NES_SLOTS];
static int       nesSegs, nesPart;                              // For the PC build's report.

// Sound.
typedef struct
{
    uint8_t  r[4], env, envDiv, len, sweepDiv;
    bool     envStart, sweepReload, on;
    uint16_t timer;
} t_NesChan;
static t_NesChan ch[4];                                         // Two pulses, triangle, noise.
static uint8_t   triLin;
static bool      triReload;
static uint8_t   apuMode, apuStep;
static int32_t   apuCyc;
static bool      apuDirty;
static uint8_t   dmc[4];
static int32_t   dmcCyc;
static uint16_t  dmcLeft;

// Controllers.
static uint8_t   padShift[2], padStrobe;

// Keeping in step.
static bool      nSyncSeen, nLate;
static int       nSyncShort, nSyncHold, nTotal, nSkipped;
#ifndef NABU_HOST
static uint64_t  nFrameBase;
#endif

#ifdef NABU_HOST
static uint8_t   nesRef[240][256];
#endif

static void mapWrite(uint16_t a, uint8_t v);
static uint8_t mapRead(uint16_t a);
static void mmc5Line(void);

// ---------------------------------------------------------------------------
// PPU memory and registers
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(ppuRead)(uint16_t a)
{
    a &= 0x3FFF;
    if (a < 0x2000)
        return chrOff ? 0xFF : chr[chrPage[a >> 10] * 1024u + (a & 0x3FF)];
    if (a < 0x3F00)
        return ciram[ntPage[(a >> 10) & 3] * 1024u + (a & 0x3FF)];
    a &= 0x1F;
    return pal[(a & 0x13) == 0x10 ? a & 0x0F : a];
}

static void __func_in_RAM(ppuWrite)(uint16_t a, uint8_t v)
{
    a &= 0x3FFF;
    if (a < 0x2000)
    {
        uint32_t at = chrPage[a >> 10] * 1024u + (a & 0x3FF);
        if (at >= chrRamFrom * 1024)
        {
            if (chr[at] != v)
            {
                chr[at] = v;
                tileDirty[(at >> 4) & 0x7FF] = 7;
            }
        }
    }
    else if (a < 0x3F00)
    {
        ciram[ntPage[(a >> 10) & 3] * 1024u + (a & 0x3FF)] = v;
    }
    else
    {
        a &= 0x1F;
        pal[(a & 0x13) == 0x10 ? a & 0x0F : a] = v & 0x3F;
    }
}

static inline bool ppuBusy(void)
{
    return (pMask & 0x18) != 0 && (nLine < 240 || nLine == NES_LINES - 1);
}

static uint8_t __func_in_RAM(ppuRegRead)(int r)
{
    switch (r)
    {
        case 2:
            pBus     = (uint8_t)(pStatus | (pBus & 0x1F));
            pStatus &= 0x7F;
            pW       = false;
            break;
        case 4:
            pBus = oam[pOam];
            break;
        case 7:
            if ((pV & 0x3FFF) >= 0x3F00)
            {
                pBus = ppuRead(pV);
                pBuf = ciram[ntPage[(pV >> 10) & 3] * 1024u + (pV & 0x3FF)];
            }
            else
            {
                pBus = pBuf;
                pBuf = ppuRead(pV);
            }
            pV = (uint16_t)((pV + ((pCtrl & 4) ? 32 : 1)) & 0x7FFF);
            break;
    }
    return pBus;
}

static void __func_in_RAM(ppuRegWrite)(int r, uint8_t v)
{
    pBus = v;
    switch (r)
    {
        case 0:
            if ((v & 0x80) && !(pCtrl & 0x80) && (pStatus & 0x80))
                nesNmi = 2;
            pCtrl = v;
            pT    = (uint16_t)((pT & 0x73FF) | ((v & 3) << 10));
            break;
        case 1:
            pMask = v;
            break;
        case 3:
            pOam = v;
            break;
        case 4:
            oam[pOam++] = v;
            break;
        case 5:
            if (!pW)
            {
                pT = (uint16_t)((pT & 0x7FE0) | (v >> 3));
                pX = v & 7;
            }
            else
            {
                pT = (uint16_t)((pT & 0x0C1F) | ((v & 7) << 12) | ((v & 0xF8) << 2));
            }
            pW = !pW;
            break;
        case 6:
            if (!pW)
            {
                pT = (uint16_t)((pT & 0x00FF) | ((v & 0x3F) << 8));
            }
            else
            {
                pT = (uint16_t)((pT & 0x7F00) | v);
                pV = pT;
            }
            pW = !pW;
            break;
        case 7:
            ppuWrite(pV, v);
            pV = (uint16_t)((pV + ((pCtrl & 4) ? 32 : 1)) & 0x7FFF);
            break;
    }
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
static const uint8_t apuLen[32] = {
    10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14, 12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30
};
static const uint8_t  apuAy[16]    = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 14, 14, 14, 14, 15, 15, 15 };  // Its volumes are linear.
static const uint8_t  apuNoise[16] = { 1, 1, 1, 2, 4, 6, 8, 10, 13, 16, 24, 31, 31, 31, 31, 31 };
static const uint16_t apuNoiseT[16] = { 4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068 };
static const uint16_t apuDmc[16]   = { 428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54 };

static int __func_in_RAM(apuSweep)(int i)
{
    int d = ch[i].timer >> (ch[i].r[1] & 7);
    return (ch[i].r[1] & 8) ? ch[i].timer - d - (i == 0) : ch[i].timer + d;
}

static int __func_in_RAM(apuVol)(int i)
{
    if (!ch[i].on || ch[i].len == 0)
        return 0;
    if (i < 2 && (ch[i].timer < 8 || (!(ch[i].r[1] & 8) && apuSweep(i) > 0x7FF)))
        return 0;
    return (ch[i].r[0] & 0x10) ? ch[i].r[0] & 15 : ch[i].env;
}

static void __func_in_RAM(apuShow)(t_Z80CPU *cpu)
{
    uint16_t period[3];
    uint8_t  level[3], mixer = 0x3F, noise = 0xFF;

    for (int i = 0; i < 2; i++)
    {
        level[i]  = apuAy[apuVol(i)];
        period[i] = (uint16_t)(ch[i].timer + 1);
        if (level[i] != 0)
            mixer &= (uint8_t)~(1 << i);
    }
    level[2]  = 0;
    period[2] = (uint16_t)((ch[2].timer + 1) * 2);
    if (period[2] > 4095)
        period[2] = 4095;
    if (ch[2].on && ch[2].len != 0 && triLin != 0 && ch[2].timer > 2)
    {
        level[2] = 13;
        mixer   &= (uint8_t)~4;
    }

    uint8_t vol = apuAy[apuVol(3)];
    if (vol != 0)
    {
        int  c = 0, n = ch[3].r[2] & 15;
        bool tone = (ch[3].r[2] & 0x80) != 0;           // 93 steps long: a rough tone.
        for (int i = 1; i < 3; i++)
        {
            if (level[i] < level[c])
                c = i;
        }
        noise = apuNoise[n];
        if (level[c] == 0 && tone)
        {
            uint32_t p = apuNoiseT[n] * 93u / 16;
            period[c]  = p > 4095 ? 4095 : (uint16_t)p;
            mixer     &= (uint8_t)~(1 << c);
        }
        else
        {
            mixer &= (uint8_t)~(8 << c);
        }
        if (vol > level[c])
            level[c] = vol;
    }
    for (int i = 0; i < 3; i++)
    {
        if (level[i] != 0)
        {
            NabuConsole_Psg(cpu, (uint8_t)(i * 2), (uint8_t)period[i]);
            NabuConsole_Psg(cpu, (uint8_t)(i * 2 + 1), (uint8_t)(period[i] >> 8));
        }
    }
    if (noise != 0xFF)
        NabuConsole_Psg(cpu, 6, noise);
    NabuConsole_Psg(cpu, 7, (uint8_t)(0x40 | mixer));   // The NABU's directions: A out, B in.
    for (int i = 0; i < 3; i++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + i), level[i]);
}

static void __func_in_RAM(apuQuarter)(void)
{
    for (int i = 0; i < 4; i++)
    {
        if (i == 2)
            continue;
        if (ch[i].envStart)
        {
            ch[i].envStart = false;
            ch[i].env      = 15;
            ch[i].envDiv   = ch[i].r[0] & 15;
        }
        else if (ch[i].envDiv-- == 0)
        {
            ch[i].envDiv = ch[i].r[0] & 15;
            if (ch[i].env > 0)
                ch[i].env--;
            else if (ch[i].r[0] & 0x20)
                ch[i].env = 15;
        }
    }
    if (triReload)
        triLin = ch[2].r[0] & 0x7F;
    else if (triLin > 0)
        triLin--;
    if (!(ch[2].r[0] & 0x80))
        triReload = false;
    apuDirty = true;
}

static void __func_in_RAM(apuHalf)(void)
{
    for (int i = 0; i < 4; i++)
    {
        if (ch[i].len > 0 && !(ch[i].r[0] & (i == 2 ? 0x80 : 0x20)))
            ch[i].len--;
    }
    for (int i = 0; i < 2; i++)
    {
        uint8_t s = ch[i].r[1];
        if (ch[i].sweepDiv == 0 && (s & 0x80) && (s & 7) != 0 && ch[i].timer >= 8)
        {
            int t = apuSweep(i);
            if (t >= 0 && t <= 0x7FF)
                ch[i].timer = (uint16_t)t;
        }
        if (ch[i].sweepDiv == 0 || ch[i].sweepReload)
        {
            ch[i].sweepDiv    = (s >> 4) & 7;
            ch[i].sweepReload = false;
        }
        else
        {
            ch[i].sweepDiv--;
        }
    }
}

static void __func_in_RAM(apuClocks)(int n)
{
    apuCyc += n;
    while (apuCyc >= 7457)
    {
        apuCyc -= 7457;
        if (apuMode & 0x80)
        {
            if (apuStep != 3)
                apuQuarter();
            if (apuStep == 1 || apuStep == 4)
                apuHalf();
            apuStep = apuStep == 4 ? 0 : apuStep + 1;
        }
        else
        {
            apuQuarter();
            if (apuStep & 1)
                apuHalf();
            if (apuStep == 3 && !(apuMode & 0x40))
                nesIrq |= IRQ_FRAME;
            apuStep = (apuStep + 1) & 3;
        }
    }
    if (dmcLeft > 0)
    {
        int32_t per = apuDmc[dmc[0] & 15] * 8;
        dmcCyc += n;
        while (dmcCyc >= per && dmcLeft > 0)
        {
            dmcCyc -= per;
            if (--dmcLeft == 0)
            {
                if (dmc[0] & 0x40)
                    dmcLeft = (uint16_t)(dmc[3] * 16 + 1);
                else if (dmc[0] & 0x80)
                    nesIrq |= IRQ_DMC;
            }
        }
    }
}

static void __func_in_RAM(apuWrite)(uint16_t a, uint8_t v)
{
    if (a < 0x4010)
    {
        int i = (a >> 2) & 3;
        ch[i].r[a & 3] = v;
        if ((a & 3) == 1 && i < 2)
            ch[i].sweepReload = true;
        if ((a & 3) == 2)
            ch[i].timer = (uint16_t)((ch[i].timer & 0x700) | v);
        if ((a & 3) == 3)
        {
            ch[i].timer = (uint16_t)((ch[i].timer & 0x0FF) | ((v & 7) << 8));
            if (ch[i].on)
                ch[i].len = apuLen[v >> 3];
            ch[i].envStart = true;
            if (i == 2)
                triReload = true;
        }
        apuDirty = true;
    }
    else if (a < 0x4014)
    {
        dmc[a & 3] = v;
        if (a == 0x4010 && !(v & 0x80))
            nesIrq &= (uint8_t)~IRQ_DMC;
    }
    else if (a == 0x4015)
    {
        for (int i = 0; i < 4; i++)
        {
            ch[i].on = (v >> i) & 1;
            if (!ch[i].on)
                ch[i].len = 0;
        }
        nesIrq &= (uint8_t)~IRQ_DMC;
        if (!(v & 0x10))
            dmcLeft = 0;
        else if (dmcLeft == 0)
        {
            dmcLeft = (uint16_t)(dmc[3] * 16 + 1);
            dmcCyc  = 0;
        }
        apuDirty = true;
    }
    else if (a == 0x4017)
    {
        apuMode = v;
        apuStep = 0;
        apuCyc  = 0;
        if (v & 0x40)
            nesIrq &= (uint8_t)~IRQ_FRAME;
        if (v & 0x80)
        {
            apuQuarter();
            apuHalf();
        }
    }
}

// ---------------------------------------------------------------------------
// The 6502's memory
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(ioRead)(uint16_t a)
{
    uint8_t v = (uint8_t)(a >> 8);

    if (a < 0x4000)
        return ppuRegRead(a & 7);
    if (a == 0x4015)
    {
        v = 0;
        for (int i = 0; i < 4; i++)
            v |= (uint8_t)((ch[i].len != 0) << i);
        v |= (uint8_t)((dmcLeft != 0) << 4) | ((nesIrq & IRQ_FRAME) ? 0x40 : 0) | ((nesIrq & IRQ_DMC) ? 0x80 : 0);
        nesIrq &= (uint8_t)~IRQ_FRAME;
    }
    else if (a == 0x4016 || a == 0x4017)
    {
        int i = a & 1;
        if (padStrobe & 1)
            padShift[i] = NabuConsole_NesPad(i);
        v = (uint8_t)(0x40 | (padShift[i] & 1));
        padShift[i] = (uint8_t)((padShift[i] >> 1) | 0x80);
    }
    else if (a >= 0x4020)
    {
#ifdef NES_FUJI
        if (mbOn && a >= 0x5000 && a < 0x5800)          // A FujiNet's mailbox.
            return mbMem[a & 0x7FF];
#endif
        v = mapRead(a);
    }
    return v;
}

static inline uint8_t rdb(uint16_t a)
{
    if (a < 0x2000)
        return ram[a & 0x7FF];
    if (a >= 0x6000)
    {
        const uint8_t *p = rd[a >> 13];
        if (p != NULL)
            return p[a & 0x1FFF];
        return a < 0x8000 ? mapRead(a) : 0xFF;
    }
    return ioRead(a);
}

static void __func_in_RAM(ioWrite)(uint16_t a, uint8_t v)
{
    if (a < 0x4000)
    {
        ppuRegWrite(a & 7, v);
    }
    else if (a == 0x4014)
    {
        for (int i = 0; i < 256; i++)
            oam[(uint8_t)(pOam + i)] = rdb((uint16_t)((v << 8) | i));
        nesCyc += 513;
    }
    else if (a == 0x4016)
    {
        if ((padStrobe & 1) && !(v & 1))
        {
            padShift[0] = NabuConsole_NesPad(0);
            padShift[1] = NabuConsole_NesPad(1);
        }
        padStrobe = v;
    }
    else if (a < 0x4018)
    {
        apuWrite(a, v);
    }
    else if (a >= 0x4020)
    {
        if (a >= 0x6000 && a < 0x8000 && wrRam != NULL)
            wrRam[a & 0x1FFF] = v;
#ifdef NES_FUJI
        if (mbOn && a >= 0x5000 && a < 0x6000)
        {
            if (a >= 0x5500 && a < 0x5520)
                mbReg((uint8_t)a, v);
            else if ((a & 0xFF00) == 0x5700)
                mbTx(v);
            return;
        }
#endif
        mapWrite(a, v);
    }
}

static inline void wrb(uint16_t a, uint8_t v)
{
    if (a < 0x2000)
        ram[a & 0x7FF] = v;
    else
        ioWrite(a, v);
}

// ---------------------------------------------------------------------------
// 6502
// ---------------------------------------------------------------------------
static const uint8_t cycles6502[256] = {
    7,6,2,8,3,3,5,5,3,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,4,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,3,2,2,2,3,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,4,2,2,2,5,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4, 2,6,2,6,4,4,4,4,2,5,2,5,5,5,5,5,
    2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4, 2,5,2,5,4,4,4,4,2,4,2,4,4,4,4,4,
    2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7
};

#define PUSH(v)     (ram[0x100 + rS--] = (uint8_t)(v))
#define POP()       (ram[0x100 + (uint8_t)(++rS)])
#define NZ(v)       (fZ = fN = (uint8_t)(v))
#define FE()        rdb(rPC++)
#define FLAGS(b)    ((uint8_t)((fN & 0x80) | (fV << 6) | 0x20 | ((b) << 4) | (fD << 3) | (fI << 2) | ((fZ == 0) << 1) | fC))

static inline uint16_t fe16(void)
{
    uint8_t l = FE();
    return (uint16_t)(l | (FE() << 8));
}

static inline uint16_t zp16(uint8_t z)
{
    return (uint16_t)(ram[z] | (ram[(uint8_t)(z + 1)] << 8));
}

static inline void setFlags(uint8_t p)
{
    fN = p;
    fV = (p >> 6) & 1;
    fD = (p >> 3) & 1;
    fI = (p >> 2) & 1;
    fZ = !(p & 2);
    fC = p & 1;
    if ((fZ == 0) && (p & 0x80))                        // Both: fZ stays zero, fN does not depend on it.
        fN = 0x80;
}

static inline void adc(uint8_t v)
{
    int t = rA + v + fC;
    fV = (uint8_t)(((~(rA ^ v) & (rA ^ t)) >> 7) & 1);
    fC = t > 0xFF;
    rA = (uint8_t)t;
    NZ(rA);
}

static inline void cmp(uint8_t r, uint8_t v)
{
    fC = r >= v;
    NZ(r - v);
}

static void __func_in_RAM(interrupt)(uint16_t vector, bool brk)
{
    PUSH(rPC >> 8);
    PUSH(rPC);
    PUSH(FLAGS(brk));
    fI  = 1;
    rPC = (uint16_t)(rdb(vector) | (rdb((uint16_t)(vector + 1)) << 8));
}

#define A_IMM   ea = rPC++;
#define A_ZP    ea = FE();
#define A_ZX    ea = (uint8_t)(FE() + rX);
#define A_ZY    ea = (uint8_t)(FE() + rY);
#define A_AB    ea = fe16();
#define A_AX    ba = fe16(); ea = (uint16_t)(ba + rX);
#define A_AY    ba = fe16(); ea = (uint16_t)(ba + rY);
#define A_IX    ea = zp16((uint8_t)(FE() + rX));
#define A_IY    ba = zp16(FE()); ea = (uint16_t)(ba + rY);
#define A_AXR   A_AX nesCyc += ((ea ^ ba) >> 8) != 0;
#define A_AYR   A_AY nesCyc += ((ea ^ ba) >> 8) != 0;
#define A_IYR   A_IY nesCyc += ((ea ^ ba) >> 8) != 0;

#define D_ORA   rA |= rdb(ea); NZ(rA);
#define D_AND   rA &= rdb(ea); NZ(rA);
#define D_EOR   rA ^= rdb(ea); NZ(rA);
#define D_ADC   adc(rdb(ea));
#define D_SBC   adc((uint8_t)~rdb(ea));
#define D_CMP   cmp(rA, rdb(ea));
#define D_CPX   cmp(rX, rdb(ea));
#define D_CPY   cmp(rY, rdb(ea));
#define D_LDA   rA = rdb(ea); NZ(rA);
#define D_LDX   rX = rdb(ea); NZ(rX);
#define D_LDY   rY = rdb(ea); NZ(rY);
#define D_LAX   rA = rX = rdb(ea); NZ(rA);
#define D_STA   wrb(ea, rA);
#define D_STX   wrb(ea, rX);
#define D_STY   wrb(ea, rY);
#define D_SAX   wrb(ea, rA & rX);
#define D_BIT   m = rdb(ea); fZ = rA & m; fN = m; fV = (m >> 6) & 1;
#define D_NOP   (void)rdb(ea);
#define D_ASL   m = rdb(ea); fC = m >> 7; m = (uint8_t)(m << 1); wrb(ea, m); NZ(m);
#define D_LSR   m = rdb(ea); fC = m & 1; m >>= 1; wrb(ea, m); NZ(m);
#define D_ROL   m = rdb(ea); t = fC; fC = m >> 7; m = (uint8_t)((m << 1) | t); wrb(ea, m); NZ(m);
#define D_ROR   m = rdb(ea); t = fC; fC = m & 1; m = (uint8_t)((m >> 1) | (t << 7)); wrb(ea, m); NZ(m);
#define D_INC   m = (uint8_t)(rdb(ea) + 1); wrb(ea, m); NZ(m);
#define D_DEC   m = (uint8_t)(rdb(ea) - 1); wrb(ea, m); NZ(m);
#define D_SLO   D_ASL rA |= m; NZ(rA);
#define D_RLA   D_ROL rA &= m; NZ(rA);
#define D_SRE   D_LSR rA ^= m; NZ(rA);
#define D_RRA   D_ROR adc(m);
#define D_DCP   D_DEC cmp(rA, m);
#define D_ISB   D_INC adc((uint8_t)~m);

#define OP(code, mode, what)    case code: { A_##mode D_##what } break;
#define BR(code, cond)          case code: m = FE(); if (cond) { ba = rPC; rPC = (uint16_t)(rPC + (int8_t)m); nesCyc += 1 + (((ba ^ rPC) >> 8) != 0); } break;

// Till nesCyc reaches it.
static void __func_in_RAM(run6502)(int32_t until)
{
    while (nesCyc < until)
    {
        uint16_t ea = 0, ba = 0;
        uint8_t  m = 0, t = 0;

        if (nesNmi == 2)
        {
            nesNmi = 1;                                 // That may still see the flag.
        }
        else if (nesNmi)
        {
            nesNmi = 0;
            interrupt(0xFFFA, false);
            nesCyc += 7;
        }
        else if (nesIrq && !fI)
        {
            interrupt(0xFFFE, false);
            nesCyc += 7;
        }
        if (nesJam)
        {
            nesCyc = until;
            return;
        }
        uint8_t op = FE();
        nesCyc += cycles6502[op];
        switch (op)
        {
            OP(0x01, IX, ORA)  OP(0x05, ZP, ORA)  OP(0x09, IMM, ORA) OP(0x0D, AB, ORA)
            OP(0x11, IYR, ORA) OP(0x15, ZX, ORA)  OP(0x19, AYR, ORA) OP(0x1D, AXR, ORA)
            OP(0x21, IX, AND)  OP(0x25, ZP, AND)  OP(0x29, IMM, AND) OP(0x2D, AB, AND)
            OP(0x31, IYR, AND) OP(0x35, ZX, AND)  OP(0x39, AYR, AND) OP(0x3D, AXR, AND)
            OP(0x41, IX, EOR)  OP(0x45, ZP, EOR)  OP(0x49, IMM, EOR) OP(0x4D, AB, EOR)
            OP(0x51, IYR, EOR) OP(0x55, ZX, EOR)  OP(0x59, AYR, EOR) OP(0x5D, AXR, EOR)
            OP(0x61, IX, ADC)  OP(0x65, ZP, ADC)  OP(0x69, IMM, ADC) OP(0x6D, AB, ADC)
            OP(0x71, IYR, ADC) OP(0x75, ZX, ADC)  OP(0x79, AYR, ADC) OP(0x7D, AXR, ADC)
            OP(0x81, IX, STA)  OP(0x85, ZP, STA)  OP(0x8D, AB, STA)
            OP(0x91, IY, STA)  OP(0x95, ZX, STA)  OP(0x99, AY, STA)  OP(0x9D, AX, STA)
            OP(0xA1, IX, LDA)  OP(0xA5, ZP, LDA)  OP(0xA9, IMM, LDA) OP(0xAD, AB, LDA)
            OP(0xB1, IYR, LDA) OP(0xB5, ZX, LDA)  OP(0xB9, AYR, LDA) OP(0xBD, AXR, LDA)
            OP(0xC1, IX, CMP)  OP(0xC5, ZP, CMP)  OP(0xC9, IMM, CMP) OP(0xCD, AB, CMP)
            OP(0xD1, IYR, CMP) OP(0xD5, ZX, CMP)  OP(0xD9, AYR, CMP) OP(0xDD, AXR, CMP)
            OP(0xE1, IX, SBC)  OP(0xE5, ZP, SBC)  OP(0xE9, IMM, SBC) OP(0xEB, IMM, SBC) OP(0xED, AB, SBC)
            OP(0xF1, IYR, SBC) OP(0xF5, ZX, SBC)  OP(0xF9, AYR, SBC) OP(0xFD, AXR, SBC)
            OP(0x06, ZP, ASL)  OP(0x0E, AB, ASL)  OP(0x16, ZX, ASL)  OP(0x1E, AX, ASL)
            OP(0x26, ZP, ROL)  OP(0x2E, AB, ROL)  OP(0x36, ZX, ROL)  OP(0x3E, AX, ROL)
            OP(0x46, ZP, LSR)  OP(0x4E, AB, LSR)  OP(0x56, ZX, LSR)  OP(0x5E, AX, LSR)
            OP(0x66, ZP, ROR)  OP(0x6E, AB, ROR)  OP(0x76, ZX, ROR)  OP(0x7E, AX, ROR)
            OP(0xC6, ZP, DEC)  OP(0xCE, AB, DEC)  OP(0xD6, ZX, DEC)  OP(0xDE, AX, DEC)
            OP(0xE6, ZP, INC)  OP(0xEE, AB, INC)  OP(0xF6, ZX, INC)  OP(0xFE, AX, INC)
            OP(0x86, ZP, STX)  OP(0x8E, AB, STX)  OP(0x96, ZY, STX)
            OP(0x84, ZP, STY)  OP(0x8C, AB, STY)  OP(0x94, ZX, STY)
            OP(0xA2, IMM, LDX) OP(0xA6, ZP, LDX)  OP(0xAE, AB, LDX)  OP(0xB6, ZY, LDX) OP(0xBE, AYR, LDX)
            OP(0xA0, IMM, LDY) OP(0xA4, ZP, LDY)  OP(0xAC, AB, LDY)  OP(0xB4, ZX, LDY) OP(0xBC, AXR, LDY)
            OP(0xE0, IMM, CPX) OP(0xE4, ZP, CPX)  OP(0xEC, AB, CPX)
            OP(0xC0, IMM, CPY) OP(0xC4, ZP, CPY)  OP(0xCC, AB, CPY)
            OP(0x24, ZP, BIT)  OP(0x2C, AB, BIT)
            // Not documented.
            OP(0xA3, IX, LAX)  OP(0xA7, ZP, LAX)  OP(0xAF, AB, LAX)  OP(0xB3, IYR, LAX) OP(0xB7, ZY, LAX) OP(0xBF, AYR, LAX)
            OP(0xAB, IMM, LAX)
            OP(0x83, IX, SAX)  OP(0x87, ZP, SAX)  OP(0x8F, AB, SAX)  OP(0x97, ZY, SAX)
            OP(0x03, IX, SLO)  OP(0x07, ZP, SLO)  OP(0x0F, AB, SLO)  OP(0x13, IY, SLO)  OP(0x17, ZX, SLO) OP(0x1B, AY, SLO) OP(0x1F, AX, SLO)
            OP(0x23, IX, RLA)  OP(0x27, ZP, RLA)  OP(0x2F, AB, RLA)  OP(0x33, IY, RLA)  OP(0x37, ZX, RLA) OP(0x3B, AY, RLA) OP(0x3F, AX, RLA)
            OP(0x43, IX, SRE)  OP(0x47, ZP, SRE)  OP(0x4F, AB, SRE)  OP(0x53, IY, SRE)  OP(0x57, ZX, SRE) OP(0x5B, AY, SRE) OP(0x5F, AX, SRE)
            OP(0x63, IX, RRA)  OP(0x67, ZP, RRA)  OP(0x6F, AB, RRA)  OP(0x73, IY, RRA)  OP(0x77, ZX, RRA) OP(0x7B, AY, RRA) OP(0x7F, AX, RRA)
            OP(0xC3, IX, DCP)  OP(0xC7, ZP, DCP)  OP(0xCF, AB, DCP)  OP(0xD3, IY, DCP)  OP(0xD7, ZX, DCP) OP(0xDB, AY, DCP) OP(0xDF, AX, DCP)
            OP(0xE3, IX, ISB)  OP(0xE7, ZP, ISB)  OP(0xEF, AB, ISB)  OP(0xF3, IY, ISB)  OP(0xF7, ZX, ISB) OP(0xFB, AY, ISB) OP(0xFF, AX, ISB)
            OP(0x04, ZP, NOP)  OP(0x44, ZP, NOP)  OP(0x64, ZP, NOP)  OP(0x0C, AB, NOP)
            OP(0x14, ZX, NOP)  OP(0x34, ZX, NOP)  OP(0x54, ZX, NOP)  OP(0x74, ZX, NOP)  OP(0xD4, ZX, NOP) OP(0xF4, ZX, NOP)
            OP(0x1C, AXR, NOP) OP(0x3C, AXR, NOP) OP(0x5C, AXR, NOP) OP(0x7C, AXR, NOP) OP(0xDC, AXR, NOP) OP(0xFC, AXR, NOP)
            OP(0x80, IMM, NOP) OP(0x82, IMM, NOP) OP(0x89, IMM, NOP) OP(0xC2, IMM, NOP) OP(0xE2, IMM, NOP)
            case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xEA: case 0xFA: break;
            case 0x0B: case 0x2B: rA &= FE(); NZ(rA); fC = rA >> 7; break;
            case 0x4B: rA &= FE(); fC = rA & 1; rA >>= 1; NZ(rA); break;
            case 0x6B: rA &= FE(); rA = (uint8_t)((rA >> 1) | (fC << 7)); NZ(rA); fC = (rA >> 6) & 1; fV = ((rA >> 6) ^ (rA >> 5)) & 1; break;
            case 0xCB: m = FE(); t = rA & rX; fC = t >= m; rX = (uint8_t)(t - m); NZ(rX); break;
            case 0x8B: rA = (uint8_t)(rX & FE()); NZ(rA); break;
            case 0xBB: A_AYR rA = rX = rS = rdb(ea) & rS; NZ(rA); break;
            case 0x9C: A_AX wrb(ea, (uint8_t)(rY & ((ba >> 8) + 1))); break;
            case 0x9E: A_AY wrb(ea, (uint8_t)(rX & ((ba >> 8) + 1))); break;
            case 0x9F: A_AY wrb(ea, (uint8_t)(rA & rX & ((ba >> 8) + 1))); break;
            case 0x93: A_IY wrb(ea, (uint8_t)(rA & rX & ((ba >> 8) + 1))); break;
            case 0x9B: A_AY rS = rA & rX; wrb(ea, (uint8_t)(rS & ((ba >> 8) + 1))); break;

            case 0x0A: fC = rA >> 7; rA = (uint8_t)(rA << 1); NZ(rA); break;
            case 0x4A: fC = rA & 1; rA >>= 1; NZ(rA); break;
            case 0x2A: t = fC; fC = rA >> 7; rA = (uint8_t)((rA << 1) | t); NZ(rA); break;
            case 0x6A: t = fC; fC = rA & 1; rA = (uint8_t)((rA >> 1) | (t << 7)); NZ(rA); break;
            case 0xAA: rX = rA; NZ(rX); break;
            case 0x8A: rA = rX; NZ(rA); break;
            case 0xA8: rY = rA; NZ(rY); break;
            case 0x98: rA = rY; NZ(rA); break;
            case 0xBA: rX = rS; NZ(rX); break;
            case 0x9A: rS = rX; break;
            case 0xE8: rX++; NZ(rX); break;
            case 0xC8: rY++; NZ(rY); break;
            case 0xCA: rX--; NZ(rX); break;
            case 0x88: rY--; NZ(rY); break;
            case 0x18: fC = 0; break;
            case 0x38: fC = 1; break;
            case 0x58: fI = 0; break;
            case 0x78: fI = 1; break;
            case 0xB8: fV = 0; break;
            case 0xD8: fD = 0; break;
            case 0xF8: fD = 1; break;
            case 0x48: PUSH(rA); break;
            case 0x68: rA = POP(); NZ(rA); break;
            case 0x08: PUSH(FLAGS(1)); break;
            case 0x28: setFlags(POP()); break;
            case 0x00: rPC++; interrupt(0xFFFE, true); break;
            case 0x40: setFlags(POP()); m = POP(); rPC = (uint16_t)(m | (POP() << 8)); break;
            case 0x20: m = FE(); PUSH(rPC >> 8); PUSH(rPC); rPC = (uint16_t)(m | (rdb(rPC) << 8)); break;
            case 0x60: m = POP(); rPC = (uint16_t)((m | (POP() << 8)) + 1); break;
            case 0x4C: rPC = fe16(); break;
            case 0x6C: ea = fe16(); m = rdb(ea); rPC = (uint16_t)(m | (rdb((uint16_t)((ea & 0xFF00) | ((ea + 1) & 0xFF))) << 8)); break;
            BR(0x10, !(fN & 0x80)) BR(0x30, fN & 0x80) BR(0x50, !fV) BR(0x70, fV)
            BR(0x90, !fC) BR(0xB0, fC) BR(0xD0, fZ != 0) BR(0xF0, fZ == 0)
            default: nesJam = true; break;
        }
    }
}

#include "NabuNesMap.inl"

// ---------------------------------------------------------------------------
// The picture: background
// ---------------------------------------------------------------------------
// The middle of what the 2C02 is said to make, as RGB of 4 bits each.
static const uint16_t nesRgb[64] = {
    0x666, 0x027, 0x11A, 0x409, 0x606, 0x702, 0x610, 0x420, 0x230, 0x040, 0x040, 0x031, 0x045, 0x000, 0x000, 0x000,
    0xAAA, 0x15D, 0x43F, 0x72F, 0xA1B, 0xB26, 0xA30, 0x750, 0x560, 0x270, 0x080, 0x073, 0x068, 0x000, 0x000, 0x000,
    0xFFF, 0x6BF, 0x88F, 0xC7F, 0xF6F, 0xF6C, 0xF86, 0xE92, 0xBB2, 0x8C2, 0x5D4, 0x4D8, 0x4CD, 0x444, 0x000, 0x000,
    0xFFF, 0xBDF, 0xCCF, 0xDCF, 0xFBF, 0xFBE, 0xFCC, 0xFDA, 0xED9, 0xCE9, 0xBEB, 0xAEC, 0xAEE, 0xAAA, 0x000, 0x000
};
// The sprites' palettes: two of the NES's in each.
static const uint8_t sprPair[6][2] = { { 0, 1 }, { 2, 3 }, { 0, 2 }, { 1, 3 }, { 0, 3 }, { 1, 2 } };
static const uint8_t sprPairOf[16] = { 0, 0, 0, 0, 1, 2, 5, 0xFF, 1, 4, 3, 0xFF, 1, 0xFF, 0xFF, 0xFF };     // By a mask.

static void __func_in_RAM(nesPalette)(t_Z80CPU *cpu)
{
    uint16_t rgb[64];
    uint8_t  grey = (pMask & 1) ? 0x30 : 0x3F;

    for (int i = 0; i < 16; i++)
        rgb[i] = nesRgb[pal[(i & 3) ? i : 0] & grey];
    for (int p = 0; p < 6; p++)
    {
        uint16_t *to = &rgb[16 + p * 8];
        to[0] = to[7] = rgb[0];
        for (int c = 1; c < 4; c++)
        {
            to[c]     = nesRgb[pal[16 + sprPair[p][0] * 4 + c] & grey];
            to[c + 3] = nesRgb[pal[16 + sprPair[p][1] * 4 + c] & grey];
        }
    }
    f18Palette(cpu, rgb, 64);
}

static void __func_in_RAM(namePut)(t_Z80CPU *cpu, int part, int name, uint32_t tile)
{
    uint32_t at = (uint32_t)((part == 2 ? 0 : NF_PAT + part * 0x1000) + name * 8);

    f18Put(cpu, at, &chr[tile * 16], 8);
    f18Put(cpu, at + NF_PLANE, &chr[tile * 16 + 8], 8);
}

static inline int nameHash(uint32_t tile)
{
    return (tile ^ (tile >> 8)) & 0xFF;
}

// The name of a tile. 0: all are in sight.
static int __func_in_RAM(nameGet)(t_Z80CPU *cpu, int part, uint32_t tile)
{
    int h = nameHash(tile), n = nameHead[part][h];

    while (n != 0 && nameTile[part][n] != tile)
        n = nameNext[part][n];
    if (n == 0)
    {
        // One that was not in sight for longest.
        int      best = 0;
        uint16_t age = 0;
        for (int k = 1; k < 256; k++)
        {
            int c = ((nameHand[part] + k) & 255);
            if (c == 0 || (part == 2 && ((c ^ thirdFrom) & 0x80)))
                continue;
            uint16_t a = nameTile[part][c] == 0xFFFF ? 0xFFFF : (uint16_t)(nesFrame - nameUsed[part][c]);
            if (a > age)
            {
                age  = a;
                best = c;
                if (a > 240)
                    break;
            }
        }
        if (best == 0)
            return 0;
        nameHand[part] = best;
        n = best;
        if (nameTile[part][n] != 0xFFFF)
        {
            uint8_t *p = &nameHead[part][nameHash(nameTile[part][n])];
            while (*p != n)
                p = &nameNext[part][*p];
            *p = nameNext[part][n];
        }
        nameTile[part][n] = (uint16_t)tile;
        nameNext[part][n] = nameHead[part][h];
        nameHead[part][h] = (uint8_t)n;
        namePut(cpu, part, n, tile);
        if (tile >= chrRamFrom * 64)
            tileDirty[tile & 0x7FF] &= (uint8_t)~(1 << part);
    }
    else if (tile >= chrRamFrom * 64 && (tileDirty[tile & 0x7FF] & (1 << part)))
    {
        tileDirty[tile & 0x7FF] &= (uint8_t)~(1 << part);
        namePut(cpu, part, n, tile);
    }
    if (nameUsed[part][n] != nesFrame)
    {
        nameUsed[part][n] = nesFrame;
        nameCount[part]++;
    }
    return n;
}

static bool layoutV;                                    // Two pages below each other.

static inline uint32_t namePage(int page)
{
    return layoutV ? page * 0x800u : page * 0x400u;
}

static inline uint32_t attrPage(int page)
{
    return namePage(page) + (layoutV ? 0x400 : 0x800);
}

typedef struct { uint8_t from, count, row, nt, cx, cols, ctx, phys, page[2]; } t_NesSeg;      // phys, page: where the F18A has it.

// The pattern and the attribute of a place in a name table.
static inline uint32_t bgTile(const t_NesCtx *c, int at, uint8_t t)
{
    int side = (c->ctrl & 0x10) ? 4 : 0;

    if (c->ex & 0x80)
        return (((ciram[0x800 + at] & 0x3Fu) | ((c->ex & 3u) << 6)) * 256 + t) % (chr1 * 64);
    return (mapper == 5 && (c->ctrl & 0x20) ? c->alt : c->chr)[side + (t >> 6)] * 64u + (t & 63);
}

static inline uint8_t bgAttr(const t_NesCtx *c, const uint8_t *nt, int row, int col)
{
    if (c->ex & 0x80)
        return ciram[0x800 + row * 32 + col] >> 6;
    return (nt[0x3C0 + (row >> 2) * 8 + (col >> 2)] >> (((row & 2) << 1) + (col & 2))) & 3;
}

// A row's names and attributes. False: names were missing.
static bool __func_in_RAM(segNames)(t_Z80CPU *cpu, const t_NesSeg *s, int part, int lastPart)
{
    const t_NesCtx *c = &ctxs[s->ctx];
    const uint16_t *alt = &c->alt[(c->ctrl & 0x10) ? 4 : 0];
    int             side = (c->ctrl & 0x10) ? 1 : 0;
    bool            latch = mapper == 9 || mapper == 10, all = true;
    int             room = (part == 2 ? 127 : 255) - nameCount[part];

    if (room < s->cols && !latch)                       // Is there enough room? If not, nothing is used up.
    {
        for (int i = 0; i < s->cols; i++)
        {
            int      col = (s->cx + i) & 31, at = s->row * 32 + col;
            uint32_t tile = bgTile(c, at, ciram[c->nt[s->nt ^ ((s->cx + i) >> 5)] * 1024 + at]) & (NES_TILES - 1);
            int      n = nameHead[part][nameHash(tile)];
            while (n != 0 && nameTile[part][n] != tile)
                n = nameNext[part][n];
            if (n == 0 || nameUsed[part][n] != nesFrame)
                room--;
        }
        if (room < 0 && part < lastPart)
            return false;
    }

    for (int half = 0; half < 2; half++)
    {
        int from = half == 0 ? s->cx : 0, to = half == 0 ? s->cx + s->cols : s->cx + s->cols - 32;
        if (to > 32)
            to = 32;
        if (to <= from)
            continue;
        int            page = s->page[half];
        const uint8_t *nt = &ciram[c->nt[s->nt ^ half] * 1024];
        uint32_t       na = namePage(page) + s->phys * 32u, aa = attrPage(page) + s->phys * 32u;
        uint8_t        names[32], attrs[32];
        for (int col = from; col < to; col++)
        {
            uint8_t  t = nt[s->row * 32 + col];
            uint32_t tile = (latch && mapLatch[side] ? alt[t >> 6] * 64u + (t & 63) : bgTile(c, s->row * 32 + col, t)) & (NES_TILES - 1);
            int      n = nameGet(cpu, part, tile);
            if (n == 0)
                all = false;
            names[col] = (uint8_t)n;
            attrs[col] = bgAttr(c, nt, s->row, col);
            if (latch && (t == 0xFD || t == 0xFE))
                mapLatch[side] = t == 0xFE;
        }
        f18Put(cpu, na + from, &names[from], (uint32_t)(to - from));
        f18Put(cpu, aa + from, &attrs[from], (uint32_t)(to - from));
    }
    return all;
}

static void __func_in_RAM(nesBackground)(t_Z80CPU *cpu)
{
    static t_NesSeg seg[240];
    uint8_t  split[NES_SPLITS * 8];
    uint8_t  linePart[240];
    static uint8_t lineSeg[240];
    uint32_t used[2] = { 0, 0 };                        // Rows of the F18A's pages.
    int      segs = 0, splits = 0, part = 0, next = -1;
    const t_NesCtx *mid = &ctxs[lines[120].ctx];

    if ((mid->nt[0] != mid->nt[1] || (mapper == 5 && mid->nt[0] == mid->nt[2])) && layoutV)
        layoutV = false;
    else if (mid->nt[0] == mid->nt[1] && mid->nt[0] != mid->nt[2] && !layoutV)
        layoutV = true;

    memset(linePart, 0, sizeof(linePart));
    for (int y = 0; y < 240; y++)
    {
        const t_NesLine *l = &lines[y];
        if (!(l->mask & 0x08))
            continue;
        t_NesSeg s;
        s.from  = (uint8_t)y;
        s.count = 1;
        s.row   = (uint8_t)(((l->v >> 5) & 31) % 30);
        s.nt    = (l->v >> 10) & 3;
        s.cx    = l->v & 31;
        s.cols  = l->x ? 33 : 32;
        s.ctx   = l->ctx;
        if (segs > 0)
        {
            t_NesSeg *p = &seg[segs - 1];
            if (p->row == s.row && p->nt == s.nt && p->cx == s.cx && p->cols == s.cols && p->ctx == s.ctx && p->from + p->count == y)
            {
                p->count++;
                lineSeg[y] = (uint8_t)(segs - 1);
                continue;
            }
        }
        const t_NesCtx *c = &ctxs[s.ctx];
        s.phys    = s.row;
        s.page[0] = c->nt[s.nt] & 1;
        s.page[1] = c->nt[s.nt] == c->nt[s.nt ^ 1] ? s.page[0] : s.page[0] ^ 1;
        used[s.page[0]] |= 1u << s.row;
        if (s.cx + s.cols > 32)
            used[s.page[1]] |= 1u << s.row;
        lineSeg[y]  = (uint8_t)segs;
        seg[segs++] = s;
    }
    // A page that is not shown has room for more patterns.
    int from = layoutV ? -1 : used[1] == 0 ? 128 : used[0] == 0 ? 0 : -1;
    if (from != thirdFrom)
    {
        thirdFrom = from;
        memset(nameHead[2], 0, sizeof(nameHead[2]));
        memset(nameTile[2], 0xFF, sizeof(nameTile[2]));
    }
    int lastPart = from >= 0 ? 2 : 1;
    memset(nameCount, 0, sizeof(nameCount));
    for (int i = 0; i < segs; i++)
    {
        t_NesSeg       *s    = &seg[i];
        const t_NesCtx *c    = &ctxs[s->ctx];
        int             page = s->page[0], halves = s->cx + s->cols > 32 ? 2 : 1;
        uint8_t         key[2];
        bool            clash = false;
        for (int h = 0; h < halves; h++)
        {
            key[h] = (uint8_t)(s->ctx * 4 + c->nt[s->nt ^ h]);
            clash |= rowFrame[s->page[h]][s->row] == nesFrame && rowKey[s->page[h]][s->row] != key[h];
        }
        if (clash)                                      // The same place with other patterns, or from another page: put it elsewhere.
        {
            bool single = s->page[0] == s->page[1];
            int  found = -1, to = page;
            for (int p = 0; p < (single && from < 0 ? 2 : 1) && found < 0; p++)
            {
                to = page ^ p;
                uint32_t busy = used[to] | (single ? 0 : used[to ^ 1]);
                if (next >= 0 && !((busy >> (next % 30)) & 1))
                    found = next % 30;
                for (int r = 0; r < 30 && found < 0; r++)
                {
                    if (!((busy >> r) & 1))
                        found = r;
                }
            }
            if (found >= 0)
            {
                next       = found + 1;
                s->phys    = (uint8_t)found;
                s->page[0] = (uint8_t)to;
                s->page[1] = (uint8_t)(single ? to : to ^ 1);
                used[to]  |= 1u << found;
                if (!single)
                    used[to ^ 1] |= 1u << found;
            }
            else if (rowLines[page][s->row] >= s->count)    // No place: the bigger one counts.
            {
                memset(&linePart[s->from], part, s->count);
                continue;
            }
        }
        for (int h = 0; h < halves; h++)
        {
            rowFrame[s->page[h]][s->phys] = nesFrame;
            rowKey[s->page[h]][s->phys]   = key[h];
            rowLines[s->page[h]][s->phys] = s->count;
        }
        while (!segNames(cpu, s, part, lastPart) && part < lastPart)
            part++;
        memset(&linePart[s->from], part, s->count);
    }
    nesSegs = segs;
    nesPart = part;

    // The lines where registers change.
    memset(split, 0, sizeof(split));
    uint8_t now[8] = { 0, 0, 0, 0, NF_PAT >> 11, 0x80, 0x40, 0 }, last[8];
    memset(last, 0xFF, sizeof(last));
    for (int y = 0; y < 240; y++)
    {
        const t_NesLine *l = &lines[y];
        const t_NesCtx  *c = &ctxs[l->ctx];
        if (l->mask & 0x08)
        {
            const t_NesSeg *s = &seg[lineSeg[y]];
            int  nt = s->nt, page = s->page[0];
            int  vs = s->phys * 8 + ((l->v >> 12) & 7) - y;
            bool two = c->nt[nt] != c->nt[nt ^ 1], below = c->nt[0] == c->nt[1] && c->nt[0] != c->nt[2];
            if (vs < 0)
            {
                vs += 240;
                if (below && layoutV)
                    page ^= 1;
            }
            now[1] = (uint8_t)(((l->v & 31) << 3) | l->x);
            now[2] = (uint8_t)vs;
            now[3] = (uint8_t)(namePage(page) >> 10);
            now[4] = (uint8_t)(linePart[y] == 2 ? 0 : (NF_PAT >> 11) + linePart[y] * 2);
            now[5] = 0xC0;
            now[6] = (uint8_t)(0x40 | (two && !layoutV ? 2 : 0) | (below && layoutV ? 1 : 0));
        }
        else
        {
            now[5] = 0x80;
        }
        if (memcmp(&now[1], &last[1], 7) != 0 && splits < NES_SPLITS)
        {
            now[0] = (uint8_t)(y - 1);
            memcpy(&split[splits * 8], now, 8);
            splits++;
            memcpy(last, now, 8);
        }
    }
    if (splits < NES_SPLITS)
        split[splits * 8] = 0xFF;                       // No line.
    f18Put(cpu, NF_SPLIT, split, (uint32_t)(splits < NES_SPLITS ? splits * 8 + 1 : splits * 8));
}

// ---------------------------------------------------------------------------
// The picture: sprites
// ---------------------------------------------------------------------------
// Has the background something else than colour 0 there?
static bool __func_in_RAM(bgOpaque)(int x, int y)
{
    const t_NesLine *l = &lines[y];
    const t_NesCtx  *c = &ctxs[l->ctx];

    if (!(l->mask & 0x08) || (x < 8 && !(l->mask & 0x02)))
        return false;
    int px = ((l->v & 31) << 3) + l->x + x, row = (l->v >> 5) & 31, fy = (l->v >> 12) & 7;
    int nt = ((l->v >> 10) & 3) ^ ((px >> 8) & 1);
    int            at = row * 32 + ((px >> 3) & 31);
    const uint8_t *d = &chr[bgTile(c, at, ciram[c->nt[nt] * 1024 + at]) * 16 + fy];
    return ((d[0] | d[8]) >> (7 - (px & 7))) & 1;
}

static const uint8_t *__func_in_RAM(sprPattern)(const t_NesCtx *c, const uint8_t *o, int r, int h)
{
    int t = o[1], table;

    if (o[2] & 0x80)
        r = h - 1 - r;
    if (h == 16)
    {
        table = (t & 1) << 2;
        t     = (t & 0xFE) + (r >> 3);
        r    &= 7;
    }
    else
    {
        table = (c->ctrl & 0x08) ? 4 : 0;
    }
    return &chr[c->chr[table + (t >> 6)] * 1024u + (t & 63) * 16u + r];
}

static void __func_in_RAM(nesSpriteBlocks)(void)
{
    static uint8_t inLine[240];

    memset(inLine, 0, sizeof(inLine));
    memset(owned, 0, sizeof(owned));
    nBlocks = 0;
    for (int i = 0; i < 64; i++)
    {
        const uint8_t *o = &oam[i * 4];
        int y = o[0] + 1, x = o[3];
        if (y >= 240)
            continue;
        int      h = (ctxs[lines[y].ctx].ctrl & 0x20) ? 16 : 8;
        int      x0 = 255, x1 = 0, y0 = 255, y1 = 0;
        uint8_t *px = sprPix[i];
        memset(px, 0, 128);
        for (int r = 0; r < h && y + r < 240; r++)
        {
            const t_NesLine *l = &lines[y + r];
            if (!(l->mask & 0x10) || inLine[y + r]++ >= 8)
                continue;
            const uint8_t *d = sprPattern(&ctxs[l->ctx], o, r, h);
            uint8_t a = d[0], b = d[8];
            if (!(a | b))
                continue;
            for (int k = 0; k < 8; k++)
            {
                int     bit = (o[2] & 0x40) ? k : 7 - k, sx = x + k;
                uint8_t v = (uint8_t)(((a >> bit) & 1) | (((b >> bit) & 1) << 1));
                if (v == 0 || sx > 255 || (sx < 8 && !(l->mask & 0x04)))
                    continue;
                uint32_t mask = 1u << (sx & 31);
                if (owned[y + r][sx >> 5] & mask)
                    continue;
                owned[y + r][sx >> 5] |= mask;
                if ((o[2] & 0x20) && bgOpaque(sx, y + r))
                    continue;
                px[r * 8 + k] = v;
                if (sx < x0) x0 = sx;
                if (sx > x1) x1 = sx;
                if (y + r < y0) y0 = y + r;
                if (y + r > y1) y1 = y + r;
            }
        }
        if (x0 > x1)
            continue;
        sprY[i] = (uint8_t)y;
        uint8_t     p = (uint8_t)(1 << (o[2] & 3));
        t_NesBlock *best = NULL;
        for (int b = nBlocks - 1; b >= 0 && best == NULL; b--)
        {
            t_NesBlock *k = &nBlock[b];
            int ax = k->x0 < x0 ? k->x0 : x0, bx = k->x1 > x1 ? k->x1 : x1;
            int ay = k->y0 < y0 ? k->y0 : y0, by = k->y1 > y1 ? k->y1 : y1;
            if (bx - ax < 16 && by - ay < 16 && sprPairOf[k->pals | p] != 0xFF && k->count < 16)
            {
                k->x0 = (uint8_t)ax; k->x1 = (uint8_t)bx; k->y0 = (uint8_t)ay; k->y1 = (uint8_t)by;
                best = k;
            }
        }
        if (best == NULL)
        {
            best = &nBlock[nBlocks++];
            best->x0 = (uint8_t)x0; best->x1 = (uint8_t)x1; best->y0 = (uint8_t)y0; best->y1 = (uint8_t)y1;
            best->pals = 0;
            best->count = 0;
        }
        best->pals |= p;
        best->spr[best->count++] = (uint8_t)i;
    }
}

static void __func_in_RAM(nesSprites)(t_Z80CPU *cpu)
{
    uint8_t  sat[128], out[3][32];
    int      at = 0, n = nBlocks < 32 ? nBlocks : 32;
    uint32_t hashes[32];
    uint8_t  slots[32], order[32];

    nesSpriteBlocks();
    n = nBlocks < 32 ? nBlocks : 32;
    for (int pass = 0; pass < 2; pass++)
    {
        for (int i = 0; i < n; i++)
        {
            // Too many: the first half always, the others in turn.
            int b = nBlocks <= 32 || i < 16 ? i : 16 + (i - 16 + nesFrame * 8) % (nBlocks - 16);
            t_NesBlock *k = &nBlock[b];
            uint8_t     pair = sprPairOf[k->pals];
            if (pass == 1 && slots[i] != 0xFF)
                continue;
            memset(out, 0, sizeof(out));
            for (int s = 0; s < k->count; s++)
            {
                int            j = k->spr[s];
                const uint8_t *o = &oam[j * 4], *px = sprPix[j];
                int            add = sprPair[pair][0] == (o[2] & 3) ? 0 : 3;
                int            dx = o[3] - k->x0, dy = sprY[j] - k->y0;
                for (int e = 0; e < 128; e++)
                {
                    if (px[e] == 0)
                        continue;
                    int     X = dx + (e & 7), Y = dy + (e >> 3);
                    uint8_t v = (uint8_t)(px[e] + add), bit = (uint8_t)(0x80 >> (X & 7));
                    int     w = Y + ((X & 8) << 1);
                    if (v & 1) out[0][w] |= bit;
                    if (v & 2) out[1][w] |= bit;
                    if (v & 4) out[2][w] |= bit;
                }
            }
            if (pass == 0)
            {
                uint32_t h = 2166136261u;
                const uint8_t *all = (const uint8_t *)out;
                for (int e = 0; e < 96; e++)
                    h = (h ^ all[e]) * 16777619u;
                hashes[i] = h;
                slots[i]  = 0xFF;
                order[i]  = (uint8_t)b;
                for (int s = 0; s < NES_SLOTS; s++)
                {
                    if (nSlotValid[s] && nSlotHash[s] == h)
                    {
                        slots[i]     = (uint8_t)s;
                        nSlotUsed[s] = nesFrame;
                        break;
                    }
                }
                continue;
            }
            int      best = 0;
            uint16_t age = 0;
            for (int s = 0; s < NES_SLOTS; s++)
            {
                uint16_t a = nSlotValid[s] ? (uint16_t)(nesFrame - nSlotUsed[s]) : 0xFFFF;
                if (a > age)
                {
                    age  = a;
                    best = s;
                }
            }
            nSlotValid[best] = true;
            nSlotHash[best]  = hashes[i];
            nSlotUsed[best]  = nesFrame;
            slots[i]         = (uint8_t)best;
            for (int p = 0; p < 3; p++)
                f18Put(cpu, (uint32_t)(NF_SPR + p * NF_SPLANE + best * 32), out[p], 32);
        }
    }
    for (int i = 0; i < n; i++)
    {
        t_NesBlock *k = &nBlock[order[i]];
        sat[at++] = k->y0;
        sat[at++] = k->x0;
        sat[at++] = (uint8_t)(slots[i] * 4);
        sat[at++] = (uint8_t)(0x10 | ((sprPairOf[k->pals] + 2) << 1));
    }
    while (at < 128)                                    // Below the picture.
    {
        sat[at++] = 240;
        sat[at++] = 0;
        sat[at++] = 0;
        sat[at++] = 0x10;
    }
    f18Put(cpu, NF_SAT, sat, 128);
}

// At every line: the registers of the entry whose line it is. The first entry's while there is no picture.
static const uint8_t nesGpu[] = {
    0x04, 0xC1,                                         // loop: clr  r1
    0xD0, 0x60, 0x70, 0x00,                             //       movb @>7000,r1     the line just done
    0x02, 0x81, 0xEF, 0x00,                             //       ci   r1,>ef00
    0x14, 0x14,                                         //       jhe  reset
    0x94, 0x81,                                         //       cb   r1,*r2
    0x16, 0x10,                                         //       jne  wait
    0xC0, 0xC2,                                         // load: mov  r2,r3
    0x05, 0x83,                                         //       inc  r3
    0xD8, 0x33, 0x60, 0x1B,                             //       movb *r3+,@>601b
    0xD8, 0x33, 0x60, 0x1C,                             //       movb *r3+,@>601c
    0xD8, 0x33, 0x60, 0x02,                             //       movb *r3+,@>6002
    0xD8, 0x33, 0x60, 0x04,                             //       movb *r3+,@>6004
    0xD8, 0x33, 0x60, 0x01,                             //       movb *r3+,@>6001
    0xD8, 0x33, 0x60, 0x1D,                             //       movb *r3+,@>601d
    0x02, 0x22, 0x00, 0x08,                             //       ai   r2,8
    0x03, 0x40,                                         // wait: idle
    0x10, 0xE6,                                         //       jmp  loop
    0x02, 0x02, 0x3D, 0x00,                             // reset: li  r2,>3d00
    0x10, 0xEB                                          //       jmp  load
};
#define NES_GPU_START       0x34

static void nesLayout(t_Z80CPU *cpu)
{
    f18Unlock(cpu);
    f18RegNow(cpu, 1, 0x80);
    f18RegNow(cpu, 15, 0);
    f18RegNow(cpu, 48, 1);
    f18RegNow(cpu, 0, 0x00);
    f18RegNow(cpu, 2, 0);
    f18RegNow(cpu, 3, 0x0400 >> 6);
    f18RegNow(cpu, 4, NF_PAT >> 11);
    f18RegNow(cpu, 5, NF_SAT >> 7);
    f18RegNow(cpu, 6, NF_SPR >> 11);
    f18RegNow(cpu, 7, 0);
    for (uint8_t r = 24; r <= 28; r++)
        f18RegNow(cpu, r, 0);
    f18RegNow(cpu, 29, 0x40);                           // Sprite planes 1K apart, tiles' 2K.
    f18RegNow(cpu, 30, 31);
    f18RegNow(cpu, 31, 0);
    f18RegNow(cpu, 32, NF_BML >> 6);
    f18RegNow(cpu, 33, 0);
    f18RegNow(cpu, 34, 0);
    f18RegNow(cpu, 35, 8);
    f18RegNow(cpu, 36, 240);
    f18RegNow(cpu, 49, 0x6B);                           // 30 rows, ECM 2 tiles, real Y, ECM 3 sprites.
    f18RegNow(cpu, 51, 32);
    f18Put(cpu, NF_GPU, nesGpu, sizeof(nesGpu));
    f18RegNow(cpu, 50, 0x43);                           // GPU at every line, attributes by place, sprites on top.
    uint8_t first[8] = { 0xFF, 0, 0, 0, NF_PAT >> 11, 0x80, 0x40, 0 };
    f18Put(cpu, NF_SPLIT, first, 8);
    f18RegNow(cpu, 54, (NF_GPU + NES_GPU_START) >> 8);
    f18RegNow(cpu, 55, (NF_GPU + NES_GPU_START) & 0xFF);
}

static void __func_in_RAM(nesShow)(t_Z80CPU *cpu)
{
    nesFrame++;
    nesPalette(cpu);
    f18Reg(cpu, 31, (lines[120].mask & 0x0A) == 0x08 ? 0xC0 : 0);
    f18Reg(cpu, 3, layoutV ? 0x400 >> 6 : 0x800 >> 6);
    nesBackground(cpu);
    f18Reg(cpu, 3, layoutV ? 0x400 >> 6 : 0x800 >> 6);
    nesSprites(cpu);
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
// The line's state, and where sprite 0 is hit. -1: nowhere.
static int __func_in_RAM(lineStart)(int y)
{
    t_NesLine *l = &lines[y];
    t_NesCtx   c;
    int        i = y > 0 ? lines[y - 1].ctx : 0;

    if (y == 0)
        ctxCount = 0;
    memcpy(c.chr, chrPage, sizeof(chrPage));
    memcpy(c.alt, chrAlt, sizeof(chrAlt));              // All the same with mappers that don't use it.
    memcpy(c.nt, ntPage, sizeof(ntPage));
    c.ctrl = pCtrl & 0x38;
    c.ex   = mapper == 5 && mr[2] == 1 ? 0x80 | mr[3] : 0;
    if (y == 0 || memcmp(&ctxs[i], &c, sizeof(c)) != 0)
    {
        for (i = 0; i < ctxCount; i++)                  // Again one that was.
        {
            if (memcmp(&ctxs[i], &c, sizeof(c)) == 0)
                break;
        }
        if (i == ctxCount)
        {
            if (ctxCount < NES_CTX)
                ctxs[ctxCount++] = c;
            else
                i = NES_CTX - 1;
        }
    }
    l->ctx = (uint8_t)i;
    l->v    = pV;
    l->x    = pX;
    l->mask = pMask;

    if ((pMask & 0x18) != 0x18 || (pStatus & 0x40))
        return -1;
    int h = (pCtrl & 0x20) ? 16 : 8, r = y - (oam[0] + 1);
    if (r < 0 || r >= h)
        return -1;
    const uint8_t *d = sprPattern(&ctxs[l->ctx], oam, r, h);
    uint8_t        a = d[0] | d[8];
    for (int k = 0; k < 8 && a; k++)
    {
        int sx = oam[3] + k;
        if (((a >> ((oam[2] & 0x40) ? k : 7 - k)) & 1) && sx < 255 && (sx >= 8 || (pMask & 0x06) == 0x06) && bgOpaque(sx, y))
            return sx;
    }
    return -1;
}

// One line of the 6502, up to a place in it.
static void __func_in_RAM(lineRun)(int32_t to)
{
    if (!mapCycles)
    {
        run6502(to);
        return;
    }
    while (nesCyc < to)
    {
        int32_t from = nesCyc, step = nesCyc + 12 < to ? nesCyc + 12 : to;
        run6502(step);
        mapClocks(nesCyc - from);
    }
}

// What the line looks like: pal's numbers. For the PC build's tests, and a screenshot (at the picture's end).
static void __attribute__((unused)) __func_in_RAM(nesRefLine)(int y, uint8_t *ref)
{
    const t_NesCtx *c = &ctxs[lines[y].ctx];
    uint8_t  bg[256];
    int      mask = lines[y].mask, shown = 0;
    uint8_t  done[256] = { 0 };

    for (int x = 0; x < 256; x++)
    {
        int px = ((lines[y].v & 31) << 3) + lines[y].x + x, row = (lines[y].v >> 5) & 31, fy = (lines[y].v >> 12) & 7;
        int nt = ((lines[y].v >> 10) & 3) ^ ((px >> 8) & 1), col = (px >> 3) & 31;
        const uint8_t *p = &ciram[c->nt[nt] * 1024];
        const uint8_t *d = &chr[bgTile(c, row * 32 + col, p[row * 32 + col]) * 16 + fy];
        int            b = 7 - (px & 7);
        uint8_t        v = (uint8_t)(((d[0] >> b) & 1) | (((d[8] >> b) & 1) << 1));
        if (!(mask & 8) || (x < 8 && !(mask & 2)))
            v = 0;
        bg[x] = v ? (uint8_t)((bgAttr(c, p, row, col) << 2) | v) : 0;
        ref[x] = bg[x];
    }
    if (!(mask & 0x10))
        return;
    int h = (c->ctrl & 0x20) ? 16 : 8;
    for (int i = 0; i < 64; i++)
    {
        const uint8_t *o = &oam[i * 4];
        int r = y - (o[0] + 1);
        if (r < 0 || r >= h || ++shown > 8)
            continue;
        const uint8_t *d = sprPattern(c, o, r, h);
        for (int k = 0; k < 8; k++)
        {
            int     b = (o[2] & 0x40) ? k : 7 - k, x = o[3] + k;
            uint8_t v = (uint8_t)(((d[0] >> b) & 1) | (((d[8] >> b) & 1) << 1));
            if (v == 0 || x > 255 || done[x] || (x < 8 && !(mask & 4)))
                continue;
            done[x] = 1;
            if (!(o[2] & 0x20) || bg[x] == 0)
                ref[x] = (uint8_t)(16 + ((o[2] & 3) << 2) + v);
        }
    }
}

#ifdef NES_TMS
// A TMS9918A: the line, if it is one of the 192 it shows (8-231, as a TV has them, made 192), in its colours.
static void __func_in_RAM(nesTmsLine)(int y)
{
    int ty = nesTmsY[y];
    if (ty < 0)
        return;
    uint8_t ref[256], line[256], col[32];
    uint8_t grey = (pMask & 1) ? 0x30 : 0x3F;
    for (int i = 0; i < 32; i++)
        col[i] = g2Near(nesRgb[pal[(i & 3) ? i : 0] & grey]);
    nesRefLine(y, ref);
    for (int x = 0; x < 256; x++)
        line[x] = col[ref[x] & 31];
    g2Put(ty, line);
}
#endif

// The next line.
static void __func_in_RAM(nesNext)(t_Z80CPU *cpu)
{
    int32_t clocks;
    int     hit = -1;

    if (++nLine >= nTotal)
    {
        nLine      = 0;
        nTotal     = NES_LINES - nSyncShort;
        nSyncShort = 0;
    }
    nesThird += 341;
    clocks    = nesThird / 3;
    nesThird -= clocks * 3;

    if (mapper == 5)
        mmc5Line();
    if (nLine < 240)
    {
        hit = lineStart(nLine);
#ifdef NABU_HOST
        nesRefLine(nLine, nesRef[nLine]);
#endif
#ifdef NES_TMS
        if (nesTms)
            nesTmsLine(nLine);
#endif
    }
    else if (nLine == 240)
    {
#ifdef NES_TMS
        if (nesTms)
        {
            g2Shown(cpu);
            nSkipped = 0;
        }
        else
#endif
        if (!nLate)
        {
            nesShow(cpu);
            nSkipped = 0;
        }
        else
        {
            nSkipped++;
        }
#ifdef NABU_HOST
        NabuHost_NesFrame();
#endif
    }
    else if (nLine == 241)
    {
        pStatus |= 0x80;
        if (pCtrl & 0x80)
            nesNmi = 2;
    }
    if (nLine == nTotal - 1)                            // The line before the first.
    {
        pStatus &= 0x1F;
        nesNmi   = 0;
    }

    int32_t before = nesCyc;
    if (hit >= 0)
    {
        lineRun(hit / 3 + 1);
        pStatus |= 0x40;
    }
    lineRun(85);
    if (nLine < 240 || nLine == nTotal - 1)
    {
        if (pMask & 0x18)
        {
            if (nLine < 240)
            {
                if ((pV & 0x7000) != 0x7000)
                {
                    pV += 0x1000;
                }
                else
                {
                    int cy = (pV >> 5) & 31;
                    pV &= 0x0FFF;
                    if (cy == 29)
                    {
                        cy  = 0;
                        pV ^= 0x0800;
                    }
                    else
                    {
                        cy = (cy + 1) & 31;
                    }
                    pV = (uint16_t)((pV & ~0x03E0) | (cy << 5));
                }
            }
            pV = (uint16_t)((pV & ~0x041F) | (pT & 0x041F));
            if (mapLines)
                mapLine();
        }
        if (nLine == nTotal - 1)
        {
            lineRun(98);
            if (pMask & 0x18)
                pV = (uint16_t)((pV & ~0x7BE0) | (pT & 0x7BE0));
        }
    }
    lineRun(clocks);
    apuClocks(nesCyc - before);
    nesCyc -= clocks;
    if (apuDirty)
    {
        apuDirty = false;
        apuShow(cpu);
    }
}

void __func_in_RAM(NabuNes_Line)(t_Z80CPU *cpu)
{
    if (!nesOn)
        return;
#ifdef NES_TMS
    if (nesTms)
        g2Line(cpu);
#endif
    // The F18A's frame flag must come up as line 240 starts.
    if (nLine + 1 >= 240 - NES_WATCH && nLine + 1 <= 240)
    {
        bool flag = (Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0x80) != 0;
        if (flag && !nSyncSeen)
        {
            nSyncSeen  = true;
            nSyncShort = 240 - (nLine + 1);             // Late by that. The next frame is so much shorter.
            if (nSyncShort > 18)
                nSyncShort = 18;
        }
        if (nLine + 1 == 240)
        {
#ifdef NABU_HOST
            if (!nSyncSeen && nSyncHold < 2 * NES_LINES)
            {
                nSyncHold++;
                return;
            }
#else
            uint64_t now = time_us_64();
            if (!nSyncSeen)
            {
                uint64_t until = now + NES_FRAME_US + 1000;
                while (!(Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0x80) && time_us_64() < until)
                    tight_loop_contents();
                now = time_us_64();
            }
            uint64_t want = nFrameBase + NES_FRAME_US;
            nFrameBase = nSyncSeen && now > want && now - want < 2 * NES_FRAME_US ? want : now;
            nLate      = now - nFrameBase > 12000 && nSkipped < 4;
            nSyncShort = 0;
#endif
            nSyncSeen = false;
            nSyncHold = 0;
        }
    }
    nesNext(cpu);
}

#ifndef NABU_HOST
void __func_in_RAM(NabuNes_Run)(t_Z80CPU *cpu)
{
    NabuNes_Line(cpu);

    // Not before its time.
    int      from  = nLine - 240;
    uint64_t due   = nFrameBase + (uint32_t)((from < 0 ? from + NES_LINES : from) * NES_FRAME_US / NES_LINES);
    uint64_t limit = time_us_64() + 200;
#ifdef NES_TMS
    if (nesTms)
    {
        g2Wait(cpu, due, limit);
        return;
    }
#endif
    while (time_us_64() < due && time_us_64() < limit)
        tight_loop_contents();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
int NabuNes_Mapper(const uint8_t *rom, uint32_t size)
{
    if (size < 0x2010 || memcmp(rom, "NES\x1A", 4) != 0)
        return -1;
    int m = rom[6] >> 4;
    if ((rom[7] & 0x0C) == 0x08)
        return m | (rom[7] & 0xF0) | ((rom[8] & 0x0F) << 8);
    if ((rom[7] & 0x0C) == 0 && rom[12] == 0 && rom[13] == 0 && rom[14] == 0 && rom[15] == 0)
        m |= rom[7] & 0xF0;
    return m;
}

// The CHR-ROM, in KB. Some headers have more than the file.
static uint32_t nesChrRom(const uint8_t *rom, uint32_t size)
{
    uint32_t at = 16 + ((rom[6] & 4) ? 512u : 0) + rom[4] * 0x4000u, c = rom[5] * 0x2000u;
    if (c > 0 && at + c > size)
        c = size > at ? (size - at) & ~0x1FFFu : 0;
    return c / 1024;
}

bool NabuNes_Supported(const uint8_t *rom, uint32_t size)
{
    int      m = NabuNes_Mapper(rom, size);
    if (m < 0)
        return false;
    uint32_t p = rom[4] * 0x4000u, c = nesChrRom(rom, size) * 1024;

    if (p == 0 || c > NES_TILES * 16 || 16 + ((rom[6] & 4) ? 512 : 0) + p + c > size || (rom[5] != 0 && c == 0))
        return false;
    for (unsigned i = 0; i < sizeof(mapKnown) / sizeof(mapKnown[0]); i++)
    {
        if (mapKnown[i] == m)
            return true;
    }
    return false;
}

void NabuNes_Start(t_Z80CPU *cpu, uint8_t *rom, uint32_t size, uint8_t *work)
{
    nesCpu  = cpu;
    mapper  = NabuNes_Mapper(rom, size);
    prg     = rom + 16 + ((rom[6] & 4) ? 512 : 0);
    prg8    = rom[4] * 2u;
    chrRam  = rom[5] == 0;
    chr     = chrRam ? work + 0x8000 : prg + prg8 * 0x2000;
    chr1    = chrRam ? (mapper == 13 || mapper == 168 ? 16 : 8) : nesChrRom(rom, size);
    if (chrRam && (rom[7] & 0x0C) == 0x08)              // A NES 2.0 header says how much there is.
    {
        int n = rom[11] & 15, m = rom[11] >> 4;         // With a battery, or not.
        n = n > m ? n : m;
        if (n >= 8)
            chr1 = 4u << (n > 9 ? 3 : n - 6);           // 16K, 32K: tileDirty has no more.
    }
    chrRamFrom = chrRam ? 0 : chr1;
    if (mapper == 119)
        chr1 += 8;                                      // After the ROM.
    prgRam  = work;
#ifdef NES_FUJI
    mbOn = memcmp(prg + prg8 * 0x2000u - 16, "FUJI", 4) == 0;   // FujiNet programs say so.
    mbStart();
#endif
    memset(work, 0, 0x10000);

    memset(ram, 0, sizeof(ram));
    memset(ciram, 0, sizeof(ciram));
    memset(oam, 0xFF, sizeof(oam));
    memset(pal, 0x0F, sizeof(pal));
    memset(mr, 0, sizeof(mr));
    memset(mw, 0, sizeof(mw));
    memset(ch, 0, sizeof(ch));
    memset(dmc, 0, sizeof(dmc));
    memset(lines, 0, sizeof(lines));
    memset(ctxs, 0, sizeof(ctxs));
    memset(nameHead, 0, sizeof(nameHead));
    memset(nameTile, 0xFF, sizeof(nameTile));
    memset(nameUsed, 0, sizeof(nameUsed));
    memset(tileDirty, 0, sizeof(tileDirty));
    memset(rowFrame, 0, sizeof(rowFrame));
    memset(nSlotValid, 0, sizeof(nSlotValid));
    memset(nSlotUsed, 0, sizeof(nSlotUsed));
    memset(phys, 0, 0x4000);                            // Its size: phys is a pointer in a plugin (napp_fw.h).
    memset(physRegKnown, 0, sizeof(physRegKnown));
    memset(physPal, 0xFF, sizeof(physPal));
    pCtrl = pMask = pStatus = pOam = pBuf = pBus = 0;
    pV = pT = 0;
    pX = 0;
    pW = false;
    nesNmi = 0;
    nesJam = false;
    nesIrq = 0;
    nesCyc = 0;
    nesThird = 0;
    irqOn = chrOff = false;
    irqCount = irqPre = 0;
    mapCycles = mapLines = false;
    mapLatch[0] = mapLatch[1] = 1;
    triLin = 0;
    triReload = false;
    apuMode = apuStep = 0;
    apuCyc = 0;
    apuDirty = true;
    dmcLeft = 0;
    dmcCyc = 0;
    padStrobe = 0;
    nesFrame = 1000;
    nameHand[0] = nameHand[1] = nameHand[2] = 0;
    thirdFrom = -1;
    ctxCount = 0;
    layoutV = false;
    nLine = 0;
    nTotal = NES_LINES;
    nSyncSeen = nLate = false;
    nSyncShort = nSyncHold = nSkipped = 0;
#ifndef NABU_HOST
    nFrameBase = time_us_64();
#endif

    rd[3] = wrRam = prgRam;
    fourPages = (rom[6] & 8) != 0 && (mapper == 4 || mapper == 206);
    for (int i = 0; i < 4; i++)
        ntPage[i] = (uint8_t)i;
    mapMirror((rom[6] & 1) ? MIR_V : MIR_H);
    for (int i = 0; i < 8; i++)
        chrPage[i] = chrAlt[i] = (uint16_t)(i % chr1);
    prg16(0, 0);
    prg16(1, -1);
    mapInit();

    rA = rX = rY = 0;
    rS = 0xFD;
    setFlags(0x04);
    rPC = (uint16_t)(rdb(0xFFFC) | (rdb(0xFFFD) << 8));
#ifdef NES_TMS
    nesTms = !NabuF18A_Present(cpu);
    if (nesTms)
    {
        g2Init(work + 0x10000);                          // After the CHR RAM (nes.c's NAPC_WORK).
        for (int y = 0; y < 240; y++)
            nesTmsY[y] = -1;
        for (int ty = 0; ty < 192; ty++)
            nesTmsY[8 + ty * 224 / 192] = (int16_t)ty;
        g2Start(cpu);
    }
    else
#endif
    nesLayout(cpu);
    nesOn      = true;
    f18Restore = true;
    debugf("NabuNes: mapper %d, PRG %luK, CHR %luK\r\n", mapper, (unsigned long)prg8 * 8, chrRam ? 0ul : (unsigned long)chr1);
}

// The F18A again after something else had it (a plugin's menu; its VRAM cleared since): what it holds is forgotten
// as Start does, the layout and the GPU's program put back; the game goes on as it was.
static void __attribute__((unused)) nesRedraw(t_Z80CPU *cpu)
{
    memset(nameHead, 0, sizeof(nameHead));
    memset(nameTile, 0xFF, sizeof(nameTile));
    memset(nameUsed, 0, sizeof(nameUsed));
    memset(tileDirty, 0, sizeof(tileDirty));
    memset(rowFrame, 0, sizeof(rowFrame));
    memset(nSlotValid, 0, sizeof(nSlotValid));
    memset(nSlotUsed, 0, sizeof(nSlotUsed));
    memset(phys, 0, 0x4000);
    memset(physRegKnown, 0, sizeof(physRegKnown));
    memset(physPal, 0xFF, sizeof(physPal));
    nameHand[0] = nameHand[1] = nameHand[2] = 0;
    thirdFrom = -1;
#ifdef NES_TMS
    if (nesTms)
        g2Start(cpu);
    else
#endif
    nesLayout(cpu);
    f18Restore = true;
}

void NabuNes_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    nesOn = false;
}
