/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSnes.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - SNES cartridges, with an F18A and the AY
//
//                  The 65816, the PPU, DMA and HDMA, the SPC700 and its DSP's registers are emulated here,
//                  the Z80 is halted. A line is 1364 of the master clock's ticks, 262 of them a frame, which
//                  is kept in step with the F18A's. Each line is drawn as it starts: modes 0-7, sprites,
//                  windows; the main screen, and the sub screen where the main one shows its backdrop and
//                  colour math would add it. The 256 colours of CGRAM are those of the picture, as they are
//                  at the end of a frame, at the brightness it was shown with. The picture goes to the F18A
//                  with NabuPic.inl. No colour math beyond that, no mosaic, no offset per tile, no
//                  interlace; the high resolution modes show every second dot.
//
//                  Sound: the SPC700 runs its program, the DSP's voices are not mixed. A voice's pitch is
//                  its sample's (the period of its loop, found once a sample) at the speed the voice plays
//                  it, its loudness that of its envelope: the three loudest are the AY's tones, a voice
//                  that is noise, or a sample with no pitch (a drum), the AY's noise. No echo.
//
//                  Its IPL is not Nintendo's: a program of its own that talks to the CPU the same way.
//
//                  LoROM and HiROM cartridges up to 4M, with up to 32K of RAM, saved as NAME.srm if it has
//                  a battery. No chips in the cartridge (DSP-1, Super FX, SA-1 and so on).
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
#include "drivers/NABU/NabuSnes.h"
#include "drivers/NABU/NabuMSX.h"
#include "intercore.h"
#include "ESP.h"
#endif
#include <stdio.h>
#include <string.h>
#include <math.h>
#define PIC_COLOURS     256                 // CGRAM.
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"

#define SN_LINE         1364                // Master clocks.
#define SN_LINES        262
#define SN_V0           247                 // The F18A's line 240 is the SNES's 225: its vertical blank starts.
#define SN_HDMA         1104
#define SN_HBLANK       1096
#define SN_MASTER       21477272u
#define SN_SPC          1024000u
#define SN_SRAM_MAX     0x8000

static bool      snOn;

// Memory.
static uint8_t  *rom, *wram, *aram, *sram;
static uint32_t  romSize, sramSize, sramMask;
static bool      hiRom, fastRom, memsel;
static const uint8_t *rdMap[2048];                             // 8K each, NULL = something else.
static uint8_t  *wrMap[2048];
static uint8_t   mCost[2048];                                   // Master clocks of an access.
static uint8_t   mdr;                                           // Open bus.

// Time.
static int32_t   mClk;                                          // Master clocks into the line.
static uint64_t  lineBase;                                      // Master clocks at its start, all along.
static int       vLine, vbStart;
static bool      vblank, overscan;

// 65816.
static uint16_t  cA, cX, cY, cS, cD, cPC;
static uint8_t   cDB, cPB;
static uint8_t   pN, pV, pM, pX, pD, pI, pZ, pC, pE;            // pZ: 1 when the result was zero.
static bool      cWai, cStop, nmiPend, nmiFlag, irqFlag;

// CPU's registers.
static uint8_t   nmitimen, wrio, mulA, memselReg, joyBusy;
static uint16_t  htime, vtime, divA, divQ, mulRes;
static uint16_t  joy[2];                                        // As the pads were read: B Y Select Start up down left right A X L R.
static uint16_t  joyShift[2];
static bool      joyLatch;

// DMA.
typedef struct { uint8_t ctl, bb, a1b, dasb, ntrl, fill; uint16_t a1t, das, a2a; bool doTx; } t_SnDma;
static t_SnDma   dma[8];
static uint8_t   hdmaEn, hdmaOn;

// PPU.
static uint16_t  vram[0x8000];
static uint16_t  cgram[256];
static uint8_t   oam[544];
static uint8_t   inidisp, obsel, bgmode, mosaic, bgSc[4], bg12nba, bg34nba, vmain, m7sel, bgPrev, m7prev;
static uint8_t   w12sel, w34sel, wobjsel, wh[4], wbglog, wobjlog, tm, ts, tmw, tsw, cgwsel, cgadsub, setini;
static uint16_t  bgHofs[4], bgVofs[4], vmAddr, vLatch, oamReload, oamAddr;
static int16_t   m7a, m7b, m7c, m7d, m7x, m7y, m7hofs, m7vofs;
static uint8_t   oamLatch, cgAddr, cgLatch, cgFlip, oamPrio;
static uint8_t   ppuMdr, hFlip, vFlip, stat78;
static uint16_t  hLatched, vLatched;
static uint32_t  wmAddr;
static uint8_t   rk[5][4];                                      // In front: higher. BG1-4, sprites; their priority.
static bool      lineDone[PIC_LINES];
static uint8_t   bright, blackIdx;
static bool      black128, cgNew;

// APU.
static uint8_t   apuIn[4], apuOut[4];
static uint64_t  spcClk;
static uint8_t   sA, sX, sY, sSP;
static uint16_t  sPC;
static uint8_t   sN, sV, sP, sB, sH, sI, sZ, sC;
static bool      sIpl, sStop;
static uint8_t   sCtl, sTarget[3], sStage[3], sOut[3], sDiv8, sTick, dspAddr;
static uint8_t   dsp[128];
static uint32_t  dspFrac;                                       // SPC clocks toward the next sample (32 each).

typedef struct { uint16_t env; uint8_t state, info; uint16_t start; uint32_t acc, pos; } t_SnVoice;
enum { V_OFF, V_ATTACK, V_DECAY, V_SUSTAIN, V_RELEASE, V_GAIN };
static t_SnVoice voice[8];
static uint8_t   endx;

// What a sample is: its period, how loud it is, how long.
#define SN_INFOS 48
typedef struct { uint16_t start, loop; uint32_t sum, len; float period; float peak; bool noise, loops; } t_SnInfo;
static t_SnInfo  smp[SN_INFOS];
static int       infoNext;
static bool      sndDirty;

// Saves.
static char      snSavePath[NSNES_SAVE_LEN];
static bool      snBattery, snLoadDue;
static uint32_t  saveHash, lastHash;
static int       saveWait;
static char      snTitle[22];

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static uint32_t romMirror(uint32_t a)
{
    uint32_t size = romSize, base = 0, mask = 1u << 23;

    if (size == 0)
        return 0;
    while (a >= size)
    {
        while (!(a & mask))
            mask >>= 1;
        a -= mask;
        if (size > mask)
        {
            size -= mask;
            base += mask;
        }
        mask >>= 1;
    }
    return base + a;
}

static void mapCosts(void)
{
    for (int b = 0; b < 256; b++)
    {
        for (int p = 0; p < 8; p++)
        {
            int     i = b * 8 + p, lo = b & 0x7F;
            uint8_t c = 8;
            if (lo < 0x40)
                c = p == 0 || p == 3 ? 8 : p < 3 ? 6 : (b & 0x80) && memsel ? 6 : 8;
            else if (lo < 0x7E || b >= 0x80)
                c = (b & 0x80) && memsel ? 6 : 8;
            mCost[i] = c;
        }
    }
}

static void mapBuild(void)
{
    for (int b = 0; b < 256; b++)
    {
        int lo = b & 0x7F;
        for (int p = 0; p < 8; p++)
        {
            int      i = b * 8 + p;
            uint32_t a = (uint32_t)p * 0x2000;
            const uint8_t *r = NULL;
            uint8_t       *w = NULL;
            if (b == 0x7E || b == 0x7F)
            {
                r = w = wram + (b - 0x7E) * 0x10000 + a;
            }
            else if (lo < 0x40)
            {
                if (p == 0)
                    r = w = wram;
                else if (p >= 4)
                    r = rom + romMirror(hiRom ? (uint32_t)(b & 0x3F) * 0x10000 + a : (uint32_t)lo * 0x8000 + (a - 0x8000));
            }
            else if (hiRom)
            {
                r = rom + romMirror((uint32_t)(b & 0x3F) * 0x10000 + a);
            }
            else if (!(lo >= 0x70 && p < 4 && sramSize > 0))
            {
                r = rom + romMirror((uint32_t)lo * 0x8000 + (a & 0x7FFF));
            }
            rdMap[i] = r;
            wrMap[i] = w;
        }
    }
    mapCosts();
}

static uint8_t  ioRd(uint32_t a);
static void     ioWr(uint32_t a, uint8_t v);

static inline uint8_t rd8(uint32_t a)
{
    uint32_t       p = (a >> 13) & 2047;
    const uint8_t *m = rdMap[p];
    mClk += mCost[p];
    return mdr = (m != NULL ? m[a & 0x1FFF] : ioRd(a & 0xFFFFFF));
}

static inline void wr8(uint32_t a, uint8_t v)
{
    uint32_t p = (a >> 13) & 2047;
    uint8_t *m = wrMap[p];
    mClk += mCost[p];
    mdr = v;
    if (m != NULL)
        m[a & 0x1FFF] = v;
    else
        ioWr(a & 0xFFFFFF, v);
}

// Without the CPU: DMA's.
static inline uint8_t dmaRd(uint32_t a)
{
    const uint8_t *m = rdMap[(a >> 13) & 2047];
    if (m != NULL)
        return m[a & 0x1FFF];
    if ((a & 0x40FF00) == 0x2100)                       // Not the B bus.
        return 0;
    return ioRd(a & 0xFFFFFF);
}

static inline void dmaWr(uint32_t a, uint8_t v)
{
    uint8_t *m = wrMap[(a >> 13) & 2047];
    if (m != NULL)
        m[a & 0x1FFF] = v;
    else if ((a & 0x40FF00) != 0x2100)
        ioWr(a & 0xFFFFFF, v);
}

// ---------------------------------------------------------------------------
// APU
// ---------------------------------------------------------------------------
// Ours: waits for CCh, then takes blocks as Nintendo's does (an address at F6h, F5h not 0, a count at F4h that it
// echoes), and jumps to the address of one whose F5h is 0.
static const uint8_t snIpl[64] = {
    0xCD, 0xEF, 0xBD, 0xE8, 0x00, 0xC6, 0x1D, 0xD0, 0xFC, 0x8F, 0xAA, 0xF4, 0x8F, 0xBB, 0xF5, 0x78,     // FFC0
    0xCC, 0xF4, 0xD0, 0xFB, 0xBA, 0xF6, 0xDA, 0x00, 0xBA, 0xF4, 0xC4, 0xF4, 0xDD, 0x5D, 0xF0, 0x1B,     // FFD0
    0xEB, 0xF4, 0xD0, 0xFC, 0x7E, 0xF4, 0xD0, 0x0B, 0xE4, 0xF5, 0xCB, 0xF4, 0xD7, 0x00, 0xFC, 0xD0,     // FFE0: F4h back at 0 first
    0xF3, 0xAB, 0x01, 0x10, 0xEF, 0x7E, 0xF4, 0x10, 0xEB, 0x2F, 0xD9, 0x1F, 0x00, 0x00, 0xC0, 0xFF      // FFF0
};

static const uint16_t envRate[32] = {
    0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1
};

// A sample: its period from its loop (or its start, if it has none), found by autocorrelation.
static int16_t brrBuf[2048];

static int brrBlock(uint16_t at, int16_t *out, int *p1, int *p2)
{
    uint8_t h = aram[at];
    int     shift = h >> 4, filter = (h >> 2) & 3;

    for (int i = 0; i < 16; i++)
    {
        int n = (aram[(uint16_t)(at + 1 + i / 2)] >> ((i & 1) ? 0 : 4)) & 15;
        n = n >= 8 ? n - 16 : n;
        int s = shift <= 12 ? ((n << shift) >> 1) : (n < 0 ? -2048 : 0);
        switch (filter)
        {
            case 1: s += *p1 + ((-*p1) >> 4); break;
            case 2: s += 2 * *p1 + ((-3 * *p1) >> 5) - *p2 + (*p2 >> 4); break;
            case 3: s += 2 * *p1 + ((-13 * *p1) >> 6) - *p2 + ((3 * *p2) >> 4); break;
        }
        s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
        s = (int16_t)(s << 1) >> 1;
        *p2 = *p1;
        *p1 = s;
        out[i] = (int16_t)(s * 2);
    }
    return h & 3;                                       // Loop, end.
}

static int infoFind(uint16_t start, uint16_t loop)
{
    uint32_t sum = 0;

    for (int i = 0; i < 36; i++)
        sum = sum * 31 + aram[(uint16_t)(start + i)];
    for (int i = 0; i < SN_INFOS; i++)
    {
        if (smp[i].len != 0 && smp[i].start == start && smp[i].loop == loop && smp[i].sum == sum)
            return i;
    }
    int       k = infoNext;
    t_SnInfo *f = &smp[k];
    infoNext = (infoNext + 1) % SN_INFOS;
    f->start = start;
    f->loop  = loop;
    f->sum   = sum;

    // Its blocks, until the one that ends it.
    int  blocks = 0, loopBlock = -1, flags = 0;
    for (uint16_t a = start; blocks < 7000; a = (uint16_t)(a + 9))
    {
        if (a == loop)
            loopBlock = blocks;
        blocks++;
        flags = aram[(uint16_t)a] & 3;
        if (flags & 1)
            break;
    }
    f->loops = (flags & 2) && loopBlock >= 0;
    f->len   = (uint32_t)blocks * 16;

    // What it sounds like: 2048 of its samples, the loop again and again.
    int      n = 0, p1 = 0, p2 = 0, b = 0;
    uint16_t a = start;
    int16_t  tmp[16];
    int      skip = f->loops ? loopBlock * 16 : 32;
    int      at = 0;
    while (n < 2048)
    {
        int fl = brrBlock(a, tmp, &p1, &p2);
        for (int i = 0; i < 16 && n < 2048; i++, at++)
        {
            if (at >= skip)
                brrBuf[n++] = tmp[i];
        }
        b++;
        a = (uint16_t)(a + 9);
        if (fl & 1)
        {
            if (!f->loops)
                break;
            a = loop;
        }
        if (b > 9000)
            break;
    }
    float peak = 0;
    for (int i = 0; i < n; i++)
    {
        float v = brrBuf[i] < 0 ? -brrBuf[i] : brrBuf[i];
        if (v > peak)
            peak = v;
    }
    f->peak   = peak / 32768.0f;
    f->period = 32;
    f->noise  = true;
    if (n >= 64 && peak > 0)
    {
        int   top = n / 2 > 1024 ? 1024 : n / 2, w = n - top;
        float e0 = 0, best = 0;
        static float r[1025];
        for (int i = 0; i < w; i++)
            e0 += (float)brrBuf[i] * brrBuf[i];
        for (int t = 2; t <= top; t++)
        {
            float s = 0, e1 = 0;
            int   step = t > 256 ? 2 : 1;
            for (int i = 0; i < w; i += step)
            {
                s  += (float)brrBuf[i] * brrBuf[i + t];
                e1 += (float)brrBuf[i + t] * brrBuf[i + t];
            }
            r[t] = (e0 > 0 && e1 > 0) ? s * step / sqrtf(e0 * e1 * step) : 0;
            if (r[t] > best)
                best = r[t];
        }
        if (best > 0.5f)
        {
            for (int t = 3; t < top; t++)
            {
                if (r[t] >= 0.85f * best && r[t] >= r[t - 1] && r[t] >= r[t + 1])
                {
                    f->period = (float)t;
                    f->noise  = false;
                    break;
                }
            }
        }
    }
    return k;
}

static void __func_in_RAM(voiceKeyOn)(int v)
{
    t_SnVoice *o = &voice[v];
    uint16_t   d = (uint16_t)(dsp[0x5D] * 0x100 + dsp[v * 16 + 4] * 4);
    uint16_t   start = (uint16_t)(aram[d] | (aram[(uint16_t)(d + 1)] << 8)), loop = (uint16_t)(aram[(uint16_t)(d + 2)] | (aram[(uint16_t)(d + 3)] << 8));

    o->start = start;
    o->info  = (uint8_t)infoFind(start, loop);
    o->env   = 0;
    o->acc   = 0;
    o->pos   = 0;
    o->state = (dsp[v * 16 + 5] & 0x80) ? V_ATTACK : V_GAIN;
    endx    &= (uint8_t)~(1 << v);
    sndDirty = true;
}

static inline void envDown(uint16_t *e)
{
    *e = (uint16_t)(*e - (((*e - 1) >> 8) + 1));
}

// n samples of the envelopes, and of how far they are into their samples.
static void __func_in_RAM(dspRun)(int n)
{
    for (int v = 0; v < 8; v++)
    {
        t_SnVoice *o = &voice[v];
        uint8_t   *r = &dsp[v * 16];
        if (o->state == V_OFF)
            continue;
        uint32_t pitch = (uint32_t)(r[2] | ((r[3] & 0x3F) << 8));
        o->pos += pitch * (uint32_t)n;
        t_SnInfo *f = &smp[o->info];
        if ((o->pos >> 12) >= f->len)
        {
            endx |= (uint8_t)(1 << v);
            if (!f->loops)
            {
                o->state = V_OFF;
                o->env   = 0;
                sndDirty = true;
                continue;
            }
            o->pos = f->len << 12;
        }
        if (o->state == V_RELEASE)
        {
            int e = o->env - 8 * n;
            o->env = (uint16_t)(e < 0 ? 0 : e);
            if (o->env == 0)
                o->state = V_OFF;
            continue;
        }
        int rate, kind;                                 // 0 linear down, 1 exponential down, 2 linear up, 3 bent up, 4 attack
        if (o->state == V_GAIN)
        {
            if (r[5] & 0x80)
            {
                o->state = V_ATTACK;
                continue;
            }
            uint8_t g = r[7];
            if (!(g & 0x80))
            {
                o->env = (uint16_t)((g & 0x7F) * 16);
                continue;
            }
            rate = g & 31;
            kind = (g >> 5) & 3;
        }
        else if (o->state == V_ATTACK)
        {
            rate = (r[5] & 15) * 2 + 1;
            kind = 4;
        }
        else if (o->state == V_DECAY)
        {
            rate = ((r[5] >> 4) & 7) * 2 + 16;
            kind = 1;
        }
        else
        {
            rate = r[6] & 31;
            kind = 1;
        }
        uint32_t per = envRate[rate];
        if (per == 0)
            continue;
        o->acc += (uint32_t)n;
        while (o->acc >= per)
        {
            o->acc -= per;
            int e = o->env;
            switch (kind)
            {
                case 0: e -= 32; break;
                case 1: { uint16_t x = (uint16_t)e; if (x > 0) envDown(&x); e = x; } break;
                case 2: e += 32; break;
                case 3: e += e < 0x600 ? 32 : 8; break;
                default: e += rate == 31 ? 1024 : 32; break;
            }
            e = e < 0 ? 0 : e > 0x7FF ? 0x7FF : e;
            o->env = (uint16_t)e;
            if (kind == 4 && e >= 0x7FF)
            {
                o->state = V_DECAY;
                break;
            }
            if (o->state == V_DECAY && (e >> 8) <= (r[6] >> 5))
            {
                o->state = V_SUSTAIN;
                break;
            }
        }
    }
}

static void __func_in_RAM(dspWrite)(uint8_t a, uint8_t v)
{
    if (a >= 0x80)
        return;
    dsp[a] = v;
    if (a == 0x4C)
    {
        for (int i = 0; i < 8; i++)
        {
            if ((v >> i) & 1)
                voiceKeyOn(i);
        }
    }
    else if (a == 0x5C)
    {
        for (int i = 0; i < 8; i++)
        {
            if (((v >> i) & 1) && voice[i].state != V_OFF)
                voice[i].state = V_RELEASE;
        }
        sndDirty = true;
    }
    else if (a == 0x7C)
    {
        endx = 0;
    }
    else if (a == 0x6C && (v & 0x80))
    {
        for (int i = 0; i < 8; i++)
        {
            voice[i].state = V_OFF;
            voice[i].env   = 0;
        }
    }
    if ((a & 15) <= 7 || a == 0x0C || a == 0x1C || a == 0x3D || a == 0x6C)
        sndDirty = true;
}

static uint8_t __func_in_RAM(dspRead)(uint8_t a)
{
    a &= 0x7F;
    if ((a & 15) == 8)
        return (uint8_t)(voice[a >> 4].env >> 4);
    if ((a & 15) == 9)
        return (uint8_t)(voice[a >> 4].state != V_OFF ? (voice[a >> 4].env >> 5) : 0);
    if (a == 0x7C)
        return endx;
    return dsp[a];
}

static uint8_t __func_in_RAM(sIoRd)(uint16_t a)
{
    switch (a & 15)
    {
        case 2: return dspAddr;
        case 3: return dspRead(dspAddr);
        case 4: case 5: case 6: case 7: return apuIn[a & 3];
        case 8: case 9: return aram[a];
        case 13: case 14: case 15:
        {
            uint8_t v = sOut[(a & 15) - 13];
            sOut[(a & 15) - 13] = 0;
            return v;
        }
        default: return 0;
    }
}

static void __func_in_RAM(sIoWr)(uint16_t a, uint8_t v)
{
    switch (a & 15)
    {
        case 1:
            for (int i = 0; i < 3; i++)
            {
                if (((v >> i) & 1) && !((sCtl >> i) & 1))
                {
                    sStage[i] = 0;
                    sOut[i]   = 0;
                }
            }
            if (v & 0x10)
                apuIn[0] = apuIn[1] = 0;
            if (v & 0x20)
                apuIn[2] = apuIn[3] = 0;
            sCtl = v;
            sIpl = (v & 0x80) != 0;
            break;
        case 2: dspAddr = v; break;
        case 3: dspWrite(dspAddr, v); break;
        case 4: case 5: case 6: case 7: apuOut[a & 3] = v; break;
        case 10: case 11: case 12: sTarget[(a & 15) - 10] = v; break;
    }
}

static inline uint8_t sRd(uint16_t a)
{
    if ((a & 0xFFF0) == 0x00F0)
        return sIoRd(a);
    if (a >= 0xFFC0 && sIpl)
        return snIpl[a - 0xFFC0];
    return aram[a];
}

static inline void sWr(uint16_t a, uint8_t v)
{
    if ((a & 0xFFF0) == 0x00F0)
        sIoWr(a, v);
    aram[a] = v;
}

#define SDP(d)      ((uint16_t)((sP << 8) | (uint8_t)(d)))
#define SNZ(v)      do { sN = (uint8_t)(((v) >> 7) & 1); sZ = (uint8_t)(v) == 0; } while (0)

static inline uint8_t  sF8(void)          { return sRd(sPC++); }
static inline uint16_t sF16(void)         { uint8_t l = sF8(); return (uint16_t)(l | (sF8() << 8)); }
static inline uint8_t  sDp(uint8_t d)     { return sRd(SDP(d)); }
static inline void     sDpW(uint8_t d, uint8_t v) { sWr(SDP(d), v); }
static inline uint16_t sDp16(uint8_t d)   { uint8_t l = sDp(d); return (uint16_t)(l | (sDp((uint8_t)(d + 1)) << 8)); }
static inline void     sPush(uint8_t v)   { aram[0x100 | sSP--] = v; }
static inline uint8_t  sPull(void)        { return aram[0x100 | ++sSP]; }

static uint8_t sGetP(void)
{
    return (uint8_t)((sN << 7) | (sV << 6) | (sP << 5) | (sB << 4) | (sH << 3) | (sI << 2) | (sZ << 1) | sC);
}

static void sSetP(uint8_t p)
{
    sN = (p >> 7) & 1; sV = (p >> 6) & 1; sP = (p >> 5) & 1; sB = (p >> 4) & 1;
    sH = (p >> 3) & 1; sI = (p >> 2) & 1; sZ = (p >> 1) & 1; sC = p & 1;
}

static uint8_t sAdc(uint8_t a, uint8_t b)
{
    int r = a + b + sC;
    sH = ((a & 15) + (b & 15) + sC) > 15;
    sV = ((~(a ^ b) & (a ^ r)) & 0x80) != 0;
    sC = r > 0xFF;
    SNZ(r);
    return (uint8_t)r;
}

static uint8_t sAlu(int g, uint8_t a, uint8_t b)
{
    switch (g)
    {
        case 0: a |= b; break;
        case 1: a &= b; break;
        case 2: a ^= b; break;
        case 3: { int r = a - b; sC = r >= 0; SNZ(r); return a; }
        case 4: return sAdc(a, b);
        default: return sAdc(a, (uint8_t)~b);
    }
    SNZ(a);
    return a;
}

static uint8_t sShift(int k, uint8_t v)                 // ASL ROL LSR ROR
{
    uint8_t c;
    switch (k)
    {
        case 0: sC = v >> 7; v = (uint8_t)(v << 1); break;
        case 1: c = v >> 7; v = (uint8_t)((v << 1) | sC); sC = c; break;
        case 2: sC = v & 1; v >>= 1; break;
        default: c = v & 1; v = (uint8_t)((v >> 1) | (sC << 7)); sC = c; break;
    }
    SNZ(v);
    return v;
}

static const uint8_t sCyc[256] = {
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 6, 8,   2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 4, 6,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 5, 4,   2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 3, 8,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 6, 6,   2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 4, 5, 2, 2, 4, 3,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 5, 5,   2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 6,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 2, 4, 5,   2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 12, 5,
    3, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 2, 4, 4,   2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 4,
    3, 8, 4, 5, 4, 5, 4, 7, 2, 5, 6, 4, 5, 2, 4, 9,   2, 8, 4, 5, 5, 6, 6, 7, 4, 5, 5, 5, 2, 2, 6, 3,
    2, 8, 4, 5, 3, 4, 3, 6, 2, 4, 5, 3, 4, 3, 4, 3,   2, 8, 4, 5, 4, 5, 5, 6, 3, 4, 5, 4, 2, 2, 4, 3
};

#define SBRA(c)     do { int8_t d = (int8_t)sF8(); if (c) { sPC = (uint16_t)(sPC + d); n += 2; } } while (0)

// One instruction: its clocks.
static int __func_in_RAM(spcStep)(void)
{
    uint8_t  op = sF8(), v, d;
    uint16_t a, w;
    int      n = sCyc[op];

    switch (op)
    {
        case 0x00: break;
        case 0xEF: case 0xFF: sStop = true; sPC--; break;
        // Moves.
        case 0xE8: sA = sF8(); SNZ(sA); break;
        case 0xE4: sA = sDp(sF8()); SNZ(sA); break;
        case 0xE5: sA = sRd(sF16()); SNZ(sA); break;
        case 0xE6: sA = sRd(SDP(sX)); SNZ(sA); break;
        case 0xE7: d = (uint8_t)(sF8() + sX); sA = sRd(sDp16(d)); SNZ(sA); break;
        case 0xF4: sA = sDp((uint8_t)(sF8() + sX)); SNZ(sA); break;
        case 0xF5: sA = sRd((uint16_t)(sF16() + sX)); SNZ(sA); break;
        case 0xF6: sA = sRd((uint16_t)(sF16() + sY)); SNZ(sA); break;
        case 0xF7: d = sF8(); sA = sRd((uint16_t)(sDp16(d) + sY)); SNZ(sA); break;
        case 0xBF: sA = sRd(SDP(sX)); sX++; SNZ(sA); break;
        case 0xCD: sX = sF8(); SNZ(sX); break;
        case 0xF8: sX = sDp(sF8()); SNZ(sX); break;
        case 0xE9: sX = sRd(sF16()); SNZ(sX); break;
        case 0xF9: sX = sDp((uint8_t)(sF8() + sY)); SNZ(sX); break;
        case 0x8D: sY = sF8(); SNZ(sY); break;
        case 0xEB: sY = sDp(sF8()); SNZ(sY); break;
        case 0xEC: sY = sRd(sF16()); SNZ(sY); break;
        case 0xFB: sY = sDp((uint8_t)(sF8() + sX)); SNZ(sY); break;
        case 0xC4: sDpW(sF8(), sA); break;
        case 0xC5: sWr(sF16(), sA); break;
        case 0xC6: sWr(SDP(sX), sA); break;
        case 0xC7: d = (uint8_t)(sF8() + sX); sWr(sDp16(d), sA); break;
        case 0xD4: sDpW((uint8_t)(sF8() + sX), sA); break;
        case 0xD5: sWr((uint16_t)(sF16() + sX), sA); break;
        case 0xD6: sWr((uint16_t)(sF16() + sY), sA); break;
        case 0xD7: d = sF8(); sWr((uint16_t)(sDp16(d) + sY), sA); break;
        case 0xAF: sWr(SDP(sX), sA); sX++; break;
        case 0xD8: sDpW(sF8(), sX); break;
        case 0xC9: sWr(sF16(), sX); break;
        case 0xD9: sDpW((uint8_t)(sF8() + sY), sX); break;
        case 0xCB: sDpW(sF8(), sY); break;
        case 0xCC: sWr(sF16(), sY); break;
        case 0xDB: sDpW((uint8_t)(sF8() + sX), sY); break;
        case 0x7D: sA = sX; SNZ(sA); break;
        case 0x5D: sX = sA; SNZ(sX); break;
        case 0xDD: sA = sY; SNZ(sA); break;
        case 0xFD: sY = sA; SNZ(sY); break;
        case 0x9D: sX = sSP; SNZ(sX); break;
        case 0xBD: sSP = sX; break;
        case 0xFA: { uint8_t s = sF8(); d = sF8(); sDpW(d, sDp(s)); } break;
        case 0x8F: { uint8_t i = sF8(); d = sF8(); sDpW(d, i); } break;
        // Compares of X and Y.
        case 0xC8: v = sF8(); sAlu(3, sX, v); break;
        case 0x3E: v = sDp(sF8()); sAlu(3, sX, v); break;
        case 0x1E: v = sRd(sF16()); sAlu(3, sX, v); break;
        case 0xAD: v = sF8(); sAlu(3, sY, v); break;
        case 0x7E: v = sDp(sF8()); sAlu(3, sY, v); break;
        case 0x5E: v = sRd(sF16()); sAlu(3, sY, v); break;
        // Shifts, INC, DEC.
        case 0x0B: case 0x2B: case 0x4B: case 0x6B: d = sF8(); sDpW(d, sShift(op >> 5, sDp(d))); break;
        case 0x0C: case 0x2C: case 0x4C: case 0x6C: a = sF16(); sWr(a, sShift(op >> 5, sRd(a))); break;
        case 0x1B: case 0x3B: case 0x5B: case 0x7B: d = (uint8_t)(sF8() + sX); sDpW(d, sShift(op >> 5, sDp(d))); break;
        case 0x1C: case 0x3C: case 0x5C: case 0x7C: sA = sShift(op >> 5, sA); break;
        case 0xAB: d = sF8(); v = (uint8_t)(sDp(d) + 1); SNZ(v); sDpW(d, v); break;
        case 0xAC: a = sF16(); v = (uint8_t)(sRd(a) + 1); SNZ(v); sWr(a, v); break;
        case 0xBB: d = (uint8_t)(sF8() + sX); v = (uint8_t)(sDp(d) + 1); SNZ(v); sDpW(d, v); break;
        case 0xBC: sA++; SNZ(sA); break;
        case 0x3D: sX++; SNZ(sX); break;
        case 0xFC: sY++; SNZ(sY); break;
        case 0x8B: d = sF8(); v = (uint8_t)(sDp(d) - 1); SNZ(v); sDpW(d, v); break;
        case 0x8C: a = sF16(); v = (uint8_t)(sRd(a) - 1); SNZ(v); sWr(a, v); break;
        case 0x9B: d = (uint8_t)(sF8() + sX); v = (uint8_t)(sDp(d) - 1); SNZ(v); sDpW(d, v); break;
        case 0x9C: sA--; SNZ(sA); break;
        case 0x1D: sX--; SNZ(sX); break;
        case 0xDC: sY--; SNZ(sY); break;
        // 16 bits.
        case 0xBA: d = sF8(); w = sDp16(d); sA = (uint8_t)w; sY = (uint8_t)(w >> 8); sN = (uint8_t)(w >> 15); sZ = w == 0; break;
        case 0xDA: d = sF8(); sDpW(d, sA); sDpW((uint8_t)(d + 1), sY); break;
        case 0x3A: case 0x1A:
            d = sF8();
            w = (uint16_t)(sDp16(d) + (op == 0x3A ? 1 : -1));
            sDpW(d, (uint8_t)w);
            sDpW((uint8_t)(d + 1), (uint8_t)(w >> 8));
            sN = (uint8_t)(w >> 15);
            sZ = w == 0;
            break;
        case 0x7A: case 0x9A: case 0x5A:
        {
            uint16_t ya = (uint16_t)((sY << 8) | sA);
            d = sF8();
            w = sDp16(d);
            int r;
            if (op == 0x7A)
            {
                r  = ya + w;
                sC = r > 0xFFFF;
                sH = ((ya & 0xFFF) + (w & 0xFFF)) > 0xFFF;
                sV = ((~(ya ^ w) & (ya ^ r)) & 0x8000) != 0;
            }
            else
            {
                r  = ya - w;
                sC = r >= 0;
                if (op == 0x9A)
                {
                    sH = ((ya ^ w ^ r) & 0x1000) == 0;
                    sV = (((ya ^ w) & (ya ^ r)) & 0x8000) != 0;
                }
            }
            sN = (uint8_t)((r >> 15) & 1);
            sZ = (uint16_t)r == 0;
            if (op != 0x5A)
            {
                sA = (uint8_t)r;
                sY = (uint8_t)(r >> 8);
            }
            break;
        }
        case 0xCF: w = (uint16_t)(sY * sA); sA = (uint8_t)w; sY = (uint8_t)(w >> 8); SNZ(sY); break;
        case 0x9E:
        {
            uint32_t ya = (uint32_t)((sY << 8) | sA);
            sV = sY >= sX;
            sH = (sY & 15) >= (sX & 15);
            if (sY < (sX << 1))
            {
                sA = (uint8_t)(ya / sX);
                sY = (uint8_t)(ya % sX);
            }
            else
            {
                sA = (uint8_t)(255 - (ya - (sX << 9)) / (256 - sX));
                sY = (uint8_t)(sX + (ya - (sX << 9)) % (256 - sX));
            }
            SNZ(sA);
            break;
        }
        case 0xDF:
            if (sC || sA > 0x99) { sA += 0x60; sC = 1; }
            if (sH || (sA & 15) > 9) sA += 6;
            SNZ(sA);
            break;
        case 0xBE:
            if (!sC || sA > 0x99) { sA -= 0x60; sC = 0; }
            if (!sH || (sA & 15) > 9) sA -= 6;
            SNZ(sA);
            break;
        case 0x9F: sA = (uint8_t)((sA >> 4) | (sA << 4)); SNZ(sA); break;
        // Branches and jumps.
        case 0x2F: SBRA(1); break;
        case 0xF0: SBRA(sZ); break;
        case 0xD0: SBRA(!sZ); break;
        case 0xB0: SBRA(sC); break;
        case 0x90: SBRA(!sC); break;
        case 0x70: SBRA(sV); break;
        case 0x50: SBRA(!sV); break;
        case 0x30: SBRA(sN); break;
        case 0x10: SBRA(!sN); break;
        case 0x2E: d = sF8(); v = sDp(d); SBRA(sA != v); break;
        case 0xDE: d = (uint8_t)(sF8() + sX); v = sDp(d); SBRA(sA != v); break;
        case 0x6E: d = sF8(); v = (uint8_t)(sDp(d) - 1); sDpW(d, v); SBRA(v != 0); break;
        case 0xFE: sY--; SBRA(sY != 0); break;
        case 0x5F: sPC = sF16(); break;
        case 0x1F: a = (uint16_t)(sF16() + sX); sPC = (uint16_t)(sRd(a) | (sRd((uint16_t)(a + 1)) << 8)); break;
        case 0x3F: a = sF16(); sPush((uint8_t)(sPC >> 8)); sPush((uint8_t)sPC); sPC = a; break;
        case 0x4F: v = sF8(); sPush((uint8_t)(sPC >> 8)); sPush((uint8_t)sPC); sPC = (uint16_t)(0xFF00 | v); break;
        case 0x0F:
            sPush((uint8_t)(sPC >> 8));
            sPush((uint8_t)sPC);
            sPush(sGetP());
            sB = 1;
            sI = 0;
            sPC = (uint16_t)(sRd(0xFFDE) | (sRd(0xFFDF) << 8));
            break;
        case 0x6F: v = sPull(); sPC = (uint16_t)(v | (sPull() << 8)); break;
        case 0x7F: sSetP(sPull()); v = sPull(); sPC = (uint16_t)(v | (sPull() << 8)); break;
        case 0x2D: sPush(sA); break;
        case 0x4D: sPush(sX); break;
        case 0x6D: sPush(sY); break;
        case 0x0D: sPush(sGetP()); break;
        case 0xAE: sA = sPull(); break;
        case 0xCE: sX = sPull(); break;
        case 0xEE: sY = sPull(); break;
        case 0x8E: sSetP(sPull()); break;
        // Bits.
        case 0x0E: case 0x4E:
            a = sF16();
            v = sRd(a);
            { uint8_t r = (uint8_t)(sA - v); SNZ(r); }
            sWr(a, op == 0x0E ? (uint8_t)(v | sA) : (uint8_t)(v & ~sA));
            break;
        case 0x4A: case 0x6A: case 0x0A: case 0x2A: case 0x8A: case 0xAA: case 0xCA: case 0xEA:
        {
            w = sF16();
            a = w & 0x1FFF;
            int b = w >> 13, bit = (sRd(a) >> b) & 1;
            switch (op)
            {
                case 0x4A: sC &= bit; break;
                case 0x6A: sC &= bit ^ 1; break;
                case 0x0A: sC |= bit; break;
                case 0x2A: sC |= bit ^ 1; break;
                case 0x8A: sC ^= bit; break;
                case 0xAA: sC = (uint8_t)bit; break;
                case 0xCA: sWr(a, (uint8_t)((sRd(a) & ~(1 << b)) | (sC << b))); break;
                default:   sWr(a, (uint8_t)(sRd(a) ^ (1 << b))); break;
            }
            break;
        }
        case 0x60: sC = 0; break;
        case 0x80: sC = 1; break;
        case 0xED: sC ^= 1; break;
        case 0xE0: sV = 0; sH = 0; break;
        case 0x20: sP = 0; break;
        case 0x40: sP = 1; break;
        case 0xA0: sI = 1; break;
        case 0xC0: sI = 0; break;
        default:
            if ((op & 15) == 1)                         // TCALL
            {
                a = (uint16_t)(0xFFDE - (op >> 4) * 2);
                sPush((uint8_t)(sPC >> 8));
                sPush((uint8_t)sPC);
                sPC = (uint16_t)(sRd(a) | (sRd((uint16_t)(a + 1)) << 8));
            }
            else if ((op & 0x1F) == 0x02 || (op & 0x1F) == 0x12)    // SET1, CLR1
            {
                d = sF8();
                v = sDp(d);
                sDpW(d, (op & 0x10) ? (uint8_t)(v & ~(1 << (op >> 5))) : (uint8_t)(v | (1 << (op >> 5))));
            }
            else if ((op & 0x1F) == 0x03 || (op & 0x1F) == 0x13)    // BBS, BBC
            {
                d = sF8();
                v = (uint8_t)((sDp(d) >> (op >> 5)) & 1);
                SBRA((op & 0x10) ? !v : v);
            }
            else if (op < 0xC0)                         // OR AND EOR CMP ADC SBC
            {
                int g = op >> 5;
                switch (op & 0x1F)
                {
                    case 0x04: sA = sAlu(g, sA, sDp(sF8())); break;
                    case 0x05: sA = sAlu(g, sA, sRd(sF16())); break;
                    case 0x06: sA = sAlu(g, sA, sRd(SDP(sX))); break;
                    case 0x07: d = (uint8_t)(sF8() + sX); sA = sAlu(g, sA, sRd(sDp16(d))); break;
                    case 0x08: sA = sAlu(g, sA, sF8()); break;
                    case 0x09: { uint8_t s = sF8(); d = sF8(); v = sAlu(g, sDp(d), sDp(s)); if (g != 3) sDpW(d, v); } break;
                    case 0x14: sA = sAlu(g, sA, sDp((uint8_t)(sF8() + sX))); break;
                    case 0x15: sA = sAlu(g, sA, sRd((uint16_t)(sF16() + sX))); break;
                    case 0x16: sA = sAlu(g, sA, sRd((uint16_t)(sF16() + sY))); break;
                    case 0x17: d = sF8(); sA = sAlu(g, sA, sRd((uint16_t)(sDp16(d) + sY))); break;
                    case 0x18: { uint8_t i = sF8(); d = sF8(); v = sAlu(g, sDp(d), i); if (g != 3) sDpW(d, v); } break;
                    case 0x19: v = sAlu(g, sRd(SDP(sX)), sRd(SDP(sY))); if (g != 3) sWr(SDP(sX), v); break;
                }
            }
            break;
    }
    return n;
}

// Until the CPU's time: its program, its timers, its envelopes.
static void __func_in_RAM(spcSync)(void)
{
    uint64_t to = (lineBase + (uint64_t)(mClk > 0 ? mClk : 0)) * SN_SPC / SN_MASTER;

    while (spcClk < to)
    {
        int n = sStop ? (int)(to - spcClk > 64 ? 64 : to - spcClk) : spcStep();
        spcClk += (uint64_t)n;
        sTick  += (uint8_t)n;
        while (sTick >= 16)
        {
            sTick -= 16;
            if ((sCtl & 4) && ++sStage[2] == sTarget[2])
            {
                sStage[2] = 0;
                sOut[2]   = (sOut[2] + 1) & 15;
            }
            if (++sDiv8 == 8)
            {
                sDiv8 = 0;
                for (int i = 0; i < 2; i++)
                {
                    if ((sCtl >> i) & 1)
                    {
                        if (++sStage[i] == sTarget[i])
                        {
                            sStage[i] = 0;
                            sOut[i]   = (sOut[i] + 1) & 15;
                        }
                    }
                }
            }
        }
        dspFrac += (uint32_t)n;
        if (dspFrac >= 32 * 16)                         // Every 16 samples.
        {
            dspRun((int)(dspFrac / 32));
            dspFrac %= 32;
        }
    }
}

// The AY: the three loudest voices with a pitch, and the noise.
static void __func_in_RAM(snSound)(t_Z80CPU *cpu)
{
    int      lvl[8], order[8], n = 0, nv = 0, nc = -1;
    uint16_t period[3] = { 0, 0, 0 };
    uint8_t  level[3] = { 0, 0, 0 }, mixer = 0x3F, noise = 0xFF;
    int      mv = dsp[0x0C] < 0x80 ? dsp[0x0C] : 256 - dsp[0x0C], mr = dsp[0x1C] < 0x80 ? dsp[0x1C] : 256 - dsp[0x1C];
    float    master = (mv > mr ? mv : mr) / 128.0f;

    if (dsp[0x6C] & 0x40)
        master = 0;
    for (int v = 0; v < 8; v++)
    {
        t_SnVoice *o = &voice[v];
        uint8_t   *r = &dsp[v * 16];
        lvl[v] = 0;
        if (o->state == V_OFF || o->env == 0)
            continue;
        int   vl = r[0] < 0x80 ? r[0] : 256 - r[0], vr = r[1] < 0x80 ? r[1] : 256 - r[1];
        float amp = o->env / 2047.0f * (vl > vr ? vl : vr) / 128.0f * master * smp[o->info].peak * 2.5f;
        if (amp <= 0.0001f)
            continue;
        int l = (int)(15.5f + 2.0f * log2f(amp));
        lvl[v] = l < 0 ? 0 : l > 15 ? 15 : l;
        if (lvl[v] == 0)
            continue;
        if ((dsp[0x3D] >> v) & 1 || smp[o->info].noise)
        {
            if (lvl[v] > nv)
            {
                nv = lvl[v];
                nc = v;
            }
            continue;
        }
        int k = n++;
        while (k > 0 && lvl[order[k - 1]] < lvl[v])
        {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = v;
    }
    if (n > 3)
        n = 3;
    // A voice keeps its channel if it can.
    static int8_t had[3] = { -1, -1, -1 };
    int8_t        have[3] = { -1, -1, -1 };
    for (int pass = 0; pass < 2; pass++)
    {
        for (int k = 0; k < n; k++)
        {
            if (order[k] < 0)
                continue;
            for (int s = 0; s < 3; s++)
            {
                if (have[s] < 0 && (pass == 1 || had[s] == order[k]))
                {
                    have[s]  = (int8_t)order[k];
                    order[k] = -1;
                    break;
                }
            }
        }
    }
    for (int s = 0; s < 3; s++)
    {
        had[s] = have[s];
        if (have[s] < 0)
            continue;
        int      v = have[s];
        uint32_t pitch = (uint32_t)(dsp[v * 16 + 2] | ((dsp[v * 16 + 3] & 0x3F) << 8));
        if (pitch == 0)
            continue;
        float p = 14318.18f * smp[voice[v].info].period / (float)pitch;
        period[s] = p < 1 ? 1 : p > 4095 ? 4095 : (uint16_t)p;
        level[s]  = (uint8_t)lvl[v];
        mixer    &= (uint8_t)~(1 << s);
    }
    if (nc >= 0)
    {
        int s = 0;
        for (int i = 0; i < 3; i++)
        {
            if (have[i] < 0)
            {
                s = i;
                break;
            }
            if (level[i] < level[s])
                s = i;
        }
        if ((dsp[0x3D] >> nc) & 1)
        {
            int np = envRate[dsp[0x6C] & 31] * 7 / 2;
            noise = (uint8_t)(np < 1 ? 1 : np > 31 ? 31 : np);
        }
        else
        {
            uint32_t pitch = (uint32_t)(dsp[nc * 16 + 2] | ((dsp[nc * 16 + 3] & 0x3F) << 8));
            uint32_t np = pitch ? 0x8000u / pitch : 31;
            noise = (uint8_t)(np < 1 ? 1 : np > 31 ? 31 : np);
        }
        mixer &= (uint8_t)~(8 << s);
        if (have[s] < 0)
            mixer |= (uint8_t)(1 << s);
        if (nv > level[s])
            level[s] = (uint8_t)nv;
    }
    for (int i = 0; i < 3; i++)
    {
        if (level[i] != 0 && !(mixer & (1 << i)))
        {
            NabuConsole_Psg(cpu, (uint8_t)(i * 2), (uint8_t)period[i]);
            NabuConsole_Psg(cpu, (uint8_t)(i * 2 + 1), (uint8_t)(period[i] >> 8));
        }
    }
    if (noise != 0xFF)
        NabuConsole_Psg(cpu, 6, noise);
    NabuConsole_Psg(cpu, 7, (uint8_t)(0x40 | mixer));   // The NABU's directions: A out, B in.
    for (int i = 0; i < 3; i++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + i), level[i] > 15 ? 15 : level[i]);
}

// ---------------------------------------------------------------------------
// PPU
// ---------------------------------------------------------------------------
static void rankSet(void)
{
    memset(rk, 0, sizeof(rk));
#define RK(l, p, v) rk[l][p] = v
    switch (bgmode & 7)
    {
        case 0:
            RK(4, 3, 12); RK(0, 1, 11); RK(1, 1, 10); RK(4, 2, 9); RK(0, 0, 8); RK(1, 0, 7);
            RK(4, 1, 6); RK(2, 1, 5); RK(3, 1, 4); RK(4, 0, 3); RK(2, 0, 2); RK(3, 0, 1);
            break;
        case 1:
            if (bgmode & 8)
            {
                RK(2, 1, 12); RK(4, 3, 11); RK(0, 1, 10); RK(1, 1, 9); RK(4, 2, 8); RK(0, 0, 7);
                RK(1, 0, 6); RK(4, 1, 5); RK(4, 0, 4); RK(2, 0, 3);
            }
            else
            {
                RK(4, 3, 12); RK(0, 1, 11); RK(1, 1, 10); RK(4, 2, 9); RK(0, 0, 8); RK(1, 0, 7);
                RK(4, 1, 6); RK(2, 1, 5); RK(4, 0, 4); RK(2, 0, 3);
            }
            break;
        case 7:
            RK(4, 3, 8); RK(4, 2, 7); RK(1, 1, 6); RK(4, 1, 5); RK(0, 0, 4); RK(0, 1, 4); RK(4, 0, 3); RK(1, 0, 2);
            break;
        default:
            RK(4, 3, 8); RK(0, 1, 7); RK(4, 2, 6); RK(1, 1, 5); RK(4, 1, 4); RK(0, 0, 3); RK(4, 0, 2); RK(1, 0, 1);
            break;
    }
#undef RK
}

static inline uint16_t vRemap(void)
{
    uint16_t a = vmAddr;
    switch ((vmain >> 2) & 3)
    {
        case 1: return (uint16_t)((a & 0xFF00) | ((a & 0x001F) << 3) | ((a >> 5) & 7));
        case 2: return (uint16_t)((a & 0xFE00) | ((a & 0x003F) << 3) | ((a >> 6) & 7));
        case 3: return (uint16_t)((a & 0xFC00) | ((a & 0x007F) << 3) | ((a >> 7) & 7));
        default: return a;
    }
}

static const uint8_t vInc[4] = { 1, 32, 128, 128 };

static void __func_in_RAM(ppuWrite)(uint8_t r, uint8_t v)
{
    switch (r)
    {
        case 0x00: inidisp = v; break;
        case 0x01: obsel = v; break;
        case 0x02: oamReload = (uint16_t)((oamReload & 0x200) | (v << 1)); oamAddr = oamReload; break;
        case 0x03: oamReload = (uint16_t)((oamReload & 0x1FE) | ((v & 1) << 9)); oamPrio = v & 0x80; oamAddr = oamReload; break;
        case 0x04:
            if (oamAddr & 0x200)
                oam[0x200 | (oamAddr & 0x1F)] = v;
            else if (!(oamAddr & 1))
                oamLatch = v;
            else
            {
                oam[oamAddr - 1] = oamLatch;
                oam[oamAddr]     = v;
            }
            oamAddr = (oamAddr + 1) & 0x3FF;
            break;
        case 0x05: bgmode = v; rankSet(); break;
        case 0x06: mosaic = v; break;
        case 0x07: case 0x08: case 0x09: case 0x0A: bgSc[r - 7] = v; break;
        case 0x0B: bg12nba = v; break;
        case 0x0C: bg34nba = v; break;
        case 0x0D: case 0x0F: case 0x11: case 0x13:
        {
            int n = (r - 0x0D) >> 1;
            bgHofs[n] = (uint16_t)(((v << 8) | (bgPrev & ~7) | ((bgHofs[n] >> 8) & 7)) & 0x3FF);
            bgPrev    = v;
            if (r == 0x0D)
            {
                m7hofs = (int16_t)(((v << 8) | m7prev) & 0x1FFF);
                m7prev = v;
            }
            break;
        }
        case 0x0E: case 0x10: case 0x12: case 0x14:
        {
            int n = (r - 0x0E) >> 1;
            bgVofs[n] = (uint16_t)(((v << 8) | bgPrev) & 0x3FF);
            bgPrev    = v;
            if (r == 0x0E)
            {
                m7vofs = (int16_t)(((v << 8) | m7prev) & 0x1FFF);
                m7prev = v;
            }
            break;
        }
        case 0x15: vmain = v; break;
        case 0x16: vmAddr = (uint16_t)((vmAddr & 0xFF00) | v); vLatch = vram[vRemap() & 0x7FFF]; break;
        case 0x17: vmAddr = (uint16_t)((vmAddr & 0x00FF) | (v << 8)); vLatch = vram[vRemap() & 0x7FFF]; break;
        case 0x18:
        {
            uint16_t a = vRemap() & 0x7FFF;
            vram[a] = (uint16_t)((vram[a] & 0xFF00) | v);
            if (!(vmain & 0x80))
                vmAddr = (uint16_t)(vmAddr + vInc[vmain & 3]);
            break;
        }
        case 0x19:
        {
            uint16_t a = vRemap() & 0x7FFF;
            vram[a] = (uint16_t)((vram[a] & 0x00FF) | (v << 8));
            if (vmain & 0x80)
                vmAddr = (uint16_t)(vmAddr + vInc[vmain & 3]);
            break;
        }
        case 0x1A: m7sel = v; break;
        case 0x1B: m7a = (int16_t)((v << 8) | m7prev); m7prev = v; break;
        case 0x1C: m7b = (int16_t)((v << 8) | m7prev); m7prev = v; break;
        case 0x1D: m7c = (int16_t)((v << 8) | m7prev); m7prev = v; break;
        case 0x1E: m7d = (int16_t)((v << 8) | m7prev); m7prev = v; break;
        case 0x1F: m7x = (int16_t)(((v << 8) | m7prev) & 0x1FFF); m7prev = v; break;
        case 0x20: m7y = (int16_t)(((v << 8) | m7prev) & 0x1FFF); m7prev = v; break;
        case 0x21: cgAddr = v; cgFlip = 0; break;
        case 0x22:
            if (!cgFlip)
            {
                cgLatch = v;
                cgFlip  = 1;
            }
            else
            {
                uint16_t c = (uint16_t)(((v & 0x7F) << 8) | cgLatch);
                if (cgram[cgAddr] != c)
                {
                    cgram[cgAddr] = c;
                    cgNew = true;
                }
                cgAddr++;
                cgFlip = 0;
            }
            break;
        case 0x23: w12sel = v; break;
        case 0x24: w34sel = v; break;
        case 0x25: wobjsel = v; break;
        case 0x26: case 0x27: case 0x28: case 0x29: wh[r - 0x26] = v; break;
        case 0x2A: wbglog = v; break;
        case 0x2B: wobjlog = v; break;
        case 0x2C: tm = v; break;
        case 0x2D: ts = v; break;
        case 0x2E: tmw = v; break;
        case 0x2F: tsw = v; break;
        case 0x30: cgwsel = v; break;
        case 0x31: cgadsub = v; break;
        case 0x33: setini = v; break;
        case 0x80: wram[wmAddr] = v; wmAddr = (wmAddr + 1) & 0x1FFFF; break;
        case 0x81: wmAddr = (wmAddr & 0x1FF00) | v; break;
        case 0x82: wmAddr = (wmAddr & 0x100FF) | ((uint32_t)v << 8); break;
        case 0x83: wmAddr = (wmAddr & 0x0FFFF) | ((uint32_t)(v & 1) << 16); break;
        default:
            if (r >= 0x40 && r < 0x80)
            {
                spcSync();
                apuIn[r & 3] = v;
            }
            break;
    }
}

static uint8_t __func_in_RAM(ppuRead)(uint8_t r)
{
    uint8_t v = ppuMdr;

    switch (r)
    {
        case 0x34: case 0x35: case 0x36:
        {
            int32_t m = (int32_t)m7a * (int8_t)(m7b >> 8);
            v = (uint8_t)(m >> ((r - 0x34) * 8));
            break;
        }
        case 0x37:
            hLatched = (uint16_t)((mClk < 0 ? 0 : mClk) >> 2);
            vLatched = (uint16_t)vLine;
            stat78  |= 0x40;
            break;
        case 0x38:
            v = (oamAddr & 0x200) ? oam[0x200 | (oamAddr & 0x1F)] : oam[oamAddr];
            oamAddr = (oamAddr + 1) & 0x3FF;
            break;
        case 0x39:
            v = (uint8_t)vLatch;
            if (!(vmain & 0x80))
            {
                vLatch = vram[vRemap() & 0x7FFF];
                vmAddr = (uint16_t)(vmAddr + vInc[vmain & 3]);
            }
            break;
        case 0x3A:
            v = (uint8_t)(vLatch >> 8);
            if (vmain & 0x80)
            {
                vLatch = vram[vRemap() & 0x7FFF];
                vmAddr = (uint16_t)(vmAddr + vInc[vmain & 3]);
            }
            break;
        case 0x3B:
            if (!cgFlip)
                v = (uint8_t)cgram[cgAddr];
            else
                v = (uint8_t)(((cgram[cgAddr++] >> 8) & 0x7F) | (ppuMdr & 0x80));
            cgFlip ^= 1;
            break;
        case 0x3C: v = hFlip ? (uint8_t)((hLatched >> 8) & 1) : (uint8_t)hLatched; hFlip ^= 1; break;
        case 0x3D: v = vFlip ? (uint8_t)((vLatched >> 8) & 1) : (uint8_t)vLatched; vFlip ^= 1; break;
        case 0x3E: v = 0x01; break;
        case 0x3F:
            v = (uint8_t)(stat78 | 0x03);
            stat78 &= (uint8_t)~0x40;
            hFlip = vFlip = 0;
            break;
        case 0x80: v = wram[wmAddr]; wmAddr = (wmAddr + 1) & 0x1FFFF; break;
        default:
            if (r >= 0x40 && r < 0x80)
            {
                spcSync();
                return apuOut[r & 3];
            }
            return mdr;
    }
    ppuMdr = v;
    return v;
}

// A colour of CGRAM at the brightness, 0RGB.
static inline uint16_t snRgb(uint16_t c, int b)
{
    int r = ((c & 31) * (b + 1)) >> 5, g = (((c >> 5) & 31) * (b + 1)) >> 5, l = (((c >> 10) & 31) * (b + 1)) >> 5;
    return (uint16_t)((r << 8) | (g << 4) | l);
}

// The colour that is black: 128 (a sprite's transparent) when nothing else may have it, else the darkest.
static uint8_t __func_in_RAM(snBlack)(void)
{
    int mode = bgmode & 7;
    if (mode != 3 && mode != 4 && mode != 7)
    {
        black128 = true;
        return 128;
    }
    if (cgNew || blackIdx == 0)
    {
        int best = 0x7FFF;
        for (int i = 1; i < 256; i++)
        {
            int c = cgram[i], s = (c & 31) + ((c >> 5) & 31) + ((c >> 10) & 31);
            if (s < best)
            {
                best     = s;
                blackIdx = (uint8_t)i;
            }
        }
    }
    return blackIdx;
}

static uint8_t lnCol[5][256], lnPri[5][256];
static uint8_t lnWin[2][256];                                   // Inside windows 1 and 2.

static inline uint16_t mapAt(uint16_t base, uint8_t sc, int tx, int ty)
{
    uint16_t a = (uint16_t)(base + ((ty & 31) << 5) + (tx & 31));
    if ((tx & 32) && (sc & 1))
        a = (uint16_t)(a + 0x400);
    if ((ty & 32) && (sc & 2))
        a = (uint16_t)(a + ((sc & 1) ? 0x800 : 0x400));
    return a & 0x7FFF;
}

// A background's line: colours (0 is none) and priorities.
static void __func_in_RAM(bgLine)(int n, int bpp, int line, bool hires)
{
    uint8_t  *col = lnCol[n], *pri = lnPri[n];
    bool      big = (bgmode >> (4 + n)) & 1;
    int       sh = big ? 4 : 3;
    uint16_t  mapBase = (uint16_t)((bgSc[n] & 0xFC) << 8);
    uint16_t  chr = (uint16_t)(((n < 2 ? bg12nba >> (n * 4) : bg34nba >> ((n - 2) * 4)) & 15) << 12);
    int       hofs = bgHofs[n], y = (line + bgVofs[n]) & 0x3FF;
    int       words = bpp * 4, palBase = (bgmode & 7) == 0 ? n * 32 : 0;

    if (hires)
    {
        for (int x = 0; x < 256; x++)
        {
            int      X = (hofs * 2 + x * 2) & 0x7FF;
            int      tx = X >> 4, ty = y >> sh;
            uint16_t e = vram[mapAt(mapBase, bgSc[n], tx, ty)];
            int      tile = e & 0x3FF, sx = (X >> 3) & 1, sy = (y >> 3) & 1, row = y & 7, k = X & 7;
            if (e & 0x4000) { sx ^= 1; k = 7 - k; }
            if (e & 0x8000) { sy ^= 1; row = 7 - row; }
            if (big)
                tile += sy * 16;
            tile += sx;
            uint16_t a = (uint16_t)(chr + tile * words + row);
            int      c = 0, bit = 7 - k;
            for (int p = 0; p < bpp / 2; p++)
            {
                uint16_t wv = vram[(a + p * 8) & 0x7FFF];
                c |= (((wv >> bit) & 1) | (((wv >> (8 + bit)) & 1) << 1)) << (p * 2);
            }
            col[x] = c ? (uint8_t)(bpp == 2 ? palBase + ((e >> 10) & 7) * 4 + c : bpp == 4 ? ((e >> 10) & 7) * 16 + c : c) : 0;
            pri[x] = (uint8_t)((e >> 13) & 1);
        }
        return;
    }
    int ty = y >> sh, x = -(hofs & 7), X = hofs & ~7;
    for (; x < 256; x += 8, X += 8)
    {
        int      tx = (X & 0x3FF) >> sh;
        uint16_t e = vram[mapAt(mapBase, bgSc[n], tx, ty)];
        int      tile = e & 0x3FF, row = y & 7;
        bool     hf = (e & 0x4000) != 0;
        if (big)
        {
            int sx = (X >> 3) & 1, sy = (y >> 3) & 1;
            if (hf) sx ^= 1;
            if (e & 0x8000) sy ^= 1;
            tile += sx + sy * 16;
        }
        if (e & 0x8000)
            row = 7 - row;
        uint16_t a = (uint16_t)(chr + tile * words + row);
        uint16_t w0 = vram[a & 0x7FFF], w1 = bpp > 2 ? vram[(a + 8) & 0x7FFF] : 0;
        uint16_t w2 = bpp > 4 ? vram[(a + 16) & 0x7FFF] : 0, w3 = bpp > 4 ? vram[(a + 24) & 0x7FFF] : 0;
        uint8_t  p = (uint8_t)((e >> 13) & 1);
        int      base = bpp == 2 ? palBase + ((e >> 10) & 7) * 4 : bpp == 4 ? ((e >> 10) & 7) * 16 : 0;
        if ((w0 | w1 | w2 | w3) == 0)
        {
            for (int k = 0; k < 8; k++)
            {
                if (x + k >= 0 && x + k < 256)
                    col[x + k] = 0;
            }
            continue;
        }
        for (int k = 0; k < 8; k++)
        {
            int sx = x + k;
            if (sx < 0 || sx >= 256)
                continue;
            int bit = hf ? k : 7 - k;
            int c = ((w0 >> bit) & 1) | (((w0 >> (8 + bit)) & 1) << 1);
            if (bpp > 2)
                c |= (((w1 >> bit) & 1) << 2) | (((w1 >> (8 + bit)) & 1) << 3);
            if (bpp > 4)
                c |= (((w2 >> bit) & 1) << 4) | (((w2 >> (8 + bit)) & 1) << 5) | (((w3 >> bit) & 1) << 6) | (((w3 >> (8 + bit)) & 1) << 7);
            col[sx] = c ? (uint8_t)(base + c) : 0;
            pri[sx] = p;
        }
    }
}

static void __func_in_RAM(m7Line)(int line)
{
    uint8_t *col = lnCol[0], *col2 = lnCol[1], *pri2 = lnPri[1];
    int      a = m7a, b = m7b, c = m7c, d = m7d;
    int      cx = (m7x << 19) >> 19, cy = (m7y << 19) >> 19, ho = (m7hofs << 19) >> 19, vo = (m7vofs << 19) >> 19;
    int      y = (m7sel & 2) ? 255 - line : line;
#define M7CLIP(n) (((n) & 0x2000) ? ((n) | ~1023) : ((n) & 1023))
    int      psx = ((a * M7CLIP(ho - cx)) & ~63) + ((b * M7CLIP(vo - cy)) & ~63) + ((b * y) & ~63) + (cx << 8);
    int      psy = ((c * M7CLIP(ho - cx)) & ~63) + ((d * M7CLIP(vo - cy)) & ~63) + ((d * y) & ~63) + (cy << 8);
#undef M7CLIP
    int      over = m7sel >> 6;

    for (int x = 0; x < 256; x++)
    {
        int sx = (m7sel & 1) ? 255 - x : x;
        int px = (psx + a * sx) >> 8, py = (psy + c * sx) >> 8;
        int pix;
        if ((px | py) & ~1023)
        {
            if (over == 2)
            {
                col[x] = col2[x] = 0;
                continue;
            }
            if (over == 3)
            {
                pix = vram[((py & 7) * 8 + (px & 7))] >> 8;
                goto got;
            }
        }
        {
            int tile = vram[(((py >> 3) & 127) * 128 + ((px >> 3) & 127))] & 0xFF;
            pix = vram[(tile * 64 + (py & 7) * 8 + (px & 7)) & 0x7FFF] >> 8;
        }
got:
        col[x]  = (uint8_t)pix;
        col2[x] = (uint8_t)(pix & 0x7F);
        pri2[x] = (uint8_t)(pix >> 7);
        lnPri[0][x] = 0;
    }
}

static void __func_in_RAM(objLine)(int line)
{
    static const uint8_t sw[8][2] = { { 8, 16 }, { 8, 32 }, { 8, 64 }, { 16, 32 }, { 16, 64 }, { 32, 64 }, { 16, 32 }, { 16, 32 } };
    static const uint8_t sh[8][2] = { { 8, 16 }, { 8, 32 }, { 8, 64 }, { 16, 32 }, { 16, 64 }, { 32, 64 }, { 32, 64 }, { 32, 32 } };
    uint8_t *col = lnCol[4], *pri = lnPri[4];
    int      size = obsel >> 5, count = 0, first = oamPrio ? (oamReload >> 2) & 127 : 0;
    uint16_t base = (uint16_t)((obsel & 7) << 13), ns = (uint16_t)((((obsel >> 3) & 3) + 1) << 12);

    memset(col, 0, 256);
    for (int i = 0; i < 128; i++)
    {
        int            s = (first + i) & 127;
        const uint8_t *o = &oam[s * 4];
        uint8_t        hi = (uint8_t)(oam[512 + (s >> 2)] >> ((s & 3) * 2));
        int            big = (hi >> 1) & 1, w = sw[size][big], h = sh[size][big];
        int            x = o[0] | ((hi & 1) << 8), dy = (line - o[1]) & 0xFF;
        if (dy >= h)
            continue;
        if (x >= 256)
            x -= 512;
        if (x <= -w)
            continue;
        if (++count > 32)
        {
            stat78 |= 0;
            break;
        }
        uint8_t attr = o[3], tile = o[2];
        if (attr & 0x80)
            dy = h - 1 - dy;
        uint16_t tb = (uint16_t)(base + ((attr & 1) ? ns : 0));
        int      pal = 128 + ((attr >> 1) & 7) * 16, p = (attr >> 4) & 3;
        for (int cl = 0; cl < w / 8; cl++)
        {
            int sx0 = x + cl * 8;
            if (sx0 <= -8 || sx0 >= 256)
                continue;
            int      cx = (attr & 0x40) ? (w / 8 - 1 - cl) : cl;
            int      t = ((((tile >> 4) + (dy >> 3)) & 15) << 4) | ((tile + cx) & 15);
            uint16_t a = (uint16_t)(tb + t * 16 + (dy & 7));
            uint16_t w0 = vram[a & 0x7FFF], w1 = vram[(a + 8) & 0x7FFF];
            if ((w0 | w1) == 0)
                continue;
            for (int k = 0; k < 8; k++)
            {
                int sx = sx0 + k;
                if (sx < 0 || sx >= 256 || col[sx])
                    continue;
                int bit = (attr & 0x40) ? k : 7 - k;
                int c = ((w0 >> bit) & 1) | (((w0 >> (8 + bit)) & 1) << 1) | (((w1 >> bit) & 1) << 2) | (((w1 >> (8 + bit)) & 1) << 3);
                if (c)
                {
                    col[sx] = (uint8_t)(pal + c);
                    pri[sx] = (uint8_t)p;
                }
            }
        }
    }
}

// Whether a layer (0-3 BGs, 4 sprites, 5 colour) is masked there by its windows.
static bool __func_in_RAM(winMask)(int l, uint8_t *mask)
{
    uint8_t sel = l < 2 ? (uint8_t)(w12sel >> (l * 4)) : l < 4 ? (uint8_t)(w34sel >> ((l - 2) * 4)) : (uint8_t)(wobjsel >> ((l - 4) * 4));
    uint8_t logic = l < 4 ? (uint8_t)((wbglog >> (l * 2)) & 3) : (uint8_t)((wobjlog >> ((l - 4) * 2)) & 3);
    bool    e1 = (sel & 2) != 0, e2 = (sel & 8) != 0, i1 = (sel & 1) != 0, i2 = (sel & 4) != 0;

    if (!e1 && !e2)
        return false;
    for (int x = 0; x < 256; x++)
    {
        bool a = e1 && (lnWin[0][x] ^ i1), b = e2 && (lnWin[1][x] ^ i2), m;
        if (!e2)
            m = a;
        else if (!e1)
            m = b;
        else
            m = logic == 0 ? (a || b) : logic == 1 ? (a && b) : logic == 2 ? (a != b) : (a == b);
        mask[x] = m;
    }
    return true;
}

static void __func_in_RAM(compose)(uint8_t layers, uint8_t winOn, const int *bpps, uint8_t *out, uint8_t *rank)
{
    static uint8_t mask[256];

    memset(out, 0, 256);
    memset(rank, 0, 256);
    for (int l = 0; l < 5; l++)
    {
        if (!((layers >> l) & 1) || (l < 4 && bpps[l] == 0))
            continue;
        bool           masked = ((winOn >> l) & 1) && winMask(l, mask);
        const uint8_t *c = lnCol[l], *p = lnPri[l];
        for (int x = 0; x < 256; x++)
        {
            if (c[x] == 0 || (masked && mask[x]))
                continue;
            uint8_t r = rk[l][p[x]];
            if (r > rank[x])
            {
                rank[x] = r;
                out[x]  = c[x];
            }
        }
    }
}

// Draws a line of the SNES's (1-239).
static void __func_in_RAM(snDraw)(int line)
{
    static const int bppOf[8][4] = { { 2, 2, 2, 2 }, { 4, 4, 2, 0 }, { 4, 4, 0, 0 }, { 8, 4, 0, 0 }, { 8, 2, 0, 0 }, { 4, 2, 0, 0 }, { 4, 0, 0, 0 }, { 8, 0, 0, 0 } };
    static uint8_t   out[256], rank[256], sub[256], subRank[256];
    int              y = overscan ? line - 1 : line + 7;

    if (y < 0 || y >= PIC_LINES)
        return;
    uint8_t   *to = picBuf[y];
    t_PicLine *l = &picLine[y];
    lineDone[y] = true;
    if (inidisp & 0x80)
    {
        memset(to, snBlack(), 256);
        l->on = false;
        l->hs = 0;
        l->v  = (int16_t)y;
        return;
    }
    bright = inidisp & 15;
    int      mode = bgmode & 7, bpps[4];
    uint8_t  layers = (uint8_t)((tm | ts) & 0x1F);
    bool     hires = mode == 5 || mode == 6;
    memcpy(bpps, bppOf[mode], sizeof(bpps));
    if (mode == 7 && (setini & 0x40))
        bpps[1] = 7;
    if (mode == 7)
    {
        if (layers & 3)
            m7Line(line);
    }
    else
    {
        for (int n = 0; n < 4; n++)
        {
            if (((layers >> n) & 1) && bpps[n])
                bgLine(n, bpps[n], line, hires);
        }
    }
    if (layers & 0x10)
        objLine(line);
    // The windows.
    if ((tmw | tsw) || (cgwsel & 0xC0))
    {
        for (int x = 0; x < 256; x++)
        {
            lnWin[0][x] = (uint8_t)(x >= wh[0] && x <= wh[1]);
            lnWin[1][x] = (uint8_t)(x >= wh[2] && x <= wh[3]);
        }
    }
    compose((uint8_t)(tm & 0x1F), tmw, bpps, out, rank);
    if ((cgwsel & 2) && (cgadsub & 0x20) && ts)         // The sub screen, through the backdrop.
    {
        compose((uint8_t)(ts & 0x1F), tsw, bpps, sub, subRank);
        for (int x = 0; x < 256; x++)
        {
            if (rank[x] == 0 && subRank[x] != 0)
                out[x] = sub[x];
        }
    }
    uint8_t clip = (cgwsel >> 6) & 3;
    if (clip)
    {
        static uint8_t cm[256];
        uint8_t        k = snBlack();
        bool           any = winMask(5, cm);
        for (int x = 0; x < 256; x++)
        {
            bool in = any && cm[x];
            if (clip == 3 || (clip == 1 && !in) || (clip == 2 && in))
                out[x] = k;
        }
    }
    memcpy(to, out, 256);
    int n = (tm & 1) || mode == 7 ? 0 : 1;
    l->on = true;
    l->hs = mode == 7 ? 0 : (uint8_t)bgHofs[n];
    l->v  = mode == 7 ? (int16_t)y : (int16_t)((bgVofs[n] + line) & 0x3FF);
}

// ---------------------------------------------------------------------------
// DMA
// ---------------------------------------------------------------------------
static const uint8_t dmaLen[8] = { 1, 2, 2, 4, 4, 4, 2, 4 };
static const uint8_t dmaOff[8][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 0, 0, 0 }, { 0, 0, 1, 1 }, { 0, 1, 2, 3 }, { 0, 1, 0, 1 }, { 0, 0, 0, 0 }, { 0, 0, 1, 1 } };

static void __func_in_RAM(dmaRun)(uint8_t mask)
{
    mClk += 8;
    for (int ch = 0; ch < 8; ch++)
    {
        if (!((mask >> ch) & 1))
            continue;
        t_SnDma *d = &dma[ch];
        uint32_t n = d->das ? d->das : 0x10000;
        int      step = (d->ctl & 8) ? 0 : (d->ctl & 0x10) ? -1 : 1, k = 0;
        mClk += 8;
        while (n-- > 0)
        {
            uint8_t  b = (uint8_t)(d->bb + dmaOff[d->ctl & 7][k++ & 3]);
            uint32_t a = ((uint32_t)d->a1b << 16) | d->a1t;
            if (d->ctl & 0x80)
                dmaWr(a, ppuRead(b));
            else
                ppuWrite(b, dmaRd(a));
            d->a1t = (uint16_t)(d->a1t + step);
            mClk  += 8;
        }
        d->das = 0;
        hdmaOn &= (uint8_t)~(1 << ch);
    }
}

static void __func_in_RAM(hdmaLoad)(int ch)
{
    t_SnDma *d = &dma[ch];
    uint32_t b = (uint32_t)d->a1b << 16;

    d->ntrl = dmaRd(b | d->a2a);
    d->a2a++;
    mClk += 8;
    if (d->ctl & 0x40)
    {
        d->das = (uint16_t)(dmaRd(b | d->a2a) | (dmaRd(b | (uint16_t)(d->a2a + 1)) << 8));
        d->a2a = (uint16_t)(d->a2a + 2);
        mClk  += 16;
    }
    if (d->ntrl == 0)
        hdmaOn &= (uint8_t)~(1 << ch);
    d->doTx = true;
}

static void __func_in_RAM(hdmaInit)(void)
{
    hdmaOn = hdmaEn;
    for (int ch = 0; ch < 8; ch++)
    {
        if ((hdmaOn >> ch) & 1)
        {
            dma[ch].a2a = dma[ch].a1t;
            hdmaLoad(ch);
        }
    }
}

static void __func_in_RAM(hdmaLine)(void)
{
    if (!hdmaOn)
        return;
    mClk += 18;
    for (int ch = 0; ch < 8; ch++)
    {
        if (!((hdmaOn >> ch) & 1))
            continue;
        t_SnDma *d = &dma[ch];
        if (d->doTx)
        {
            for (int k = 0; k < dmaLen[d->ctl & 7]; k++)
            {
                uint8_t  b = (uint8_t)(d->bb + dmaOff[d->ctl & 7][k]);
                uint32_t a;
                if (d->ctl & 0x40)
                {
                    a = ((uint32_t)d->dasb << 16) | d->das;
                    d->das++;
                }
                else
                {
                    a = ((uint32_t)d->a1b << 16) | d->a2a;
                    d->a2a++;
                }
                if (d->ctl & 0x80)
                    dmaWr(a, ppuRead(b));
                else
                    ppuWrite(b, dmaRd(a));
                mClk += 8;
            }
        }
        d->ntrl--;
        d->doTx = (d->ntrl & 0x80) != 0;
        if ((d->ntrl & 0x7F) == 0)
            hdmaLoad(ch);
    }
}

// ---------------------------------------------------------------------------
// I/O
// ---------------------------------------------------------------------------
static void __func_in_RAM(padsRead)(void)
{
    for (int p = 0; p < 2; p++)
        joy[p] = NabuConsole_SnesPad(p);
}

static uint8_t __func_in_RAM(ioRd)(uint32_t a)
{
    uint8_t  bank = (uint8_t)(a >> 16);
    uint16_t off = (uint16_t)a;

    if (!(bank & 0x40))
    {
        if ((off & 0xFF00) == 0x2100)
            return ppuRead((uint8_t)off);
        if (off == 0x4016 || off == 0x4017)
        {
            int     p = off & 1;
            uint8_t b = (uint8_t)(joyShift[p] >> 15);
            if (!joyLatch)
                joyShift[p] = (uint16_t)((joyShift[p] << 1) | 1);
            return (uint8_t)((mdr & (p ? 0xE0 : 0xFC)) | (p ? 0x1C : 0) | b);
        }
        if ((off & 0xFF80) == 0x4300)
        {
            t_SnDma *d = &dma[(off >> 4) & 7];
            switch (off & 15)
            {
                case 0: return d->ctl;
                case 1: return d->bb;
                case 2: return (uint8_t)d->a1t;
                case 3: return (uint8_t)(d->a1t >> 8);
                case 4: return d->a1b;
                case 5: return (uint8_t)d->das;
                case 6: return (uint8_t)(d->das >> 8);
                case 7: return d->dasb;
                case 8: return (uint8_t)d->a2a;
                case 9: return (uint8_t)(d->a2a >> 8);
                case 10: return d->ntrl;
                default: return d->fill;
            }
        }
        switch (off)
        {
            case 0x4210:
            {
                uint8_t v = (uint8_t)((nmiFlag ? 0x80 : 0) | 0x02 | (mdr & 0x70));
                nmiFlag = false;
                return v;
            }
            case 0x4211:
            {
                uint8_t v = (uint8_t)((irqFlag ? 0x80 : 0) | (mdr & 0x7F));
                irqFlag = false;
                return v;
            }
            case 0x4212:
                return (uint8_t)((vblank ? 0x80 : 0) | (mClk >= SN_HBLANK ? 0x40 : 0) | (joyBusy ? 1 : 0) | (mdr & 0x3E));
            case 0x4213: return wrio;
            case 0x4214: return (uint8_t)divQ;
            case 0x4215: return (uint8_t)(divQ >> 8);
            case 0x4216: return (uint8_t)mulRes;
            case 0x4217: return (uint8_t)(mulRes >> 8);
            case 0x4218: return (uint8_t)joy[0];
            case 0x4219: return (uint8_t)(joy[0] >> 8);
            case 0x421A: return (uint8_t)joy[1];
            case 0x421B: return (uint8_t)(joy[1] >> 8);
            case 0x421C: case 0x421D: case 0x421E: case 0x421F: return 0;
        }
        if (off >= 0x6000 && off < 0x8000 && hiRom && (bank & 0x7F) >= 0x20 && sramSize)
            return sram[(((uint32_t)(bank & 0x1F) << 13) | (off - 0x6000)) & sramMask];
        return mdr;
    }
    if (!hiRom && sramSize && (bank & 0x7F) >= 0x70 && off < 0x8000)
        return sram[(((uint32_t)(bank & 0x0F) << 15) | off) & sramMask];
    return mdr;
}

static void __func_in_RAM(ioWr)(uint32_t a, uint8_t v)
{
    uint8_t  bank = (uint8_t)(a >> 16);
    uint16_t off = (uint16_t)a;

    if (!(bank & 0x40))
    {
        if ((off & 0xFF00) == 0x2100)
        {
            ppuWrite((uint8_t)off, v);
            return;
        }
        if (off == 0x4016)
        {
            bool l = v & 1;
            if (joyLatch && !l)
            {
                joyShift[0] = joy[0];
                joyShift[1] = joy[1];
            }
            if (l)
                padsRead();
            joyLatch = l;
            if (l)
            {
                joyShift[0] = joy[0];
                joyShift[1] = joy[1];
            }
            return;
        }
        if ((off & 0xFF80) == 0x4300)
        {
            t_SnDma *d = &dma[(off >> 4) & 7];
            switch (off & 15)
            {
                case 0: d->ctl = v; break;
                case 1: d->bb = v; break;
                case 2: d->a1t = (uint16_t)((d->a1t & 0xFF00) | v); break;
                case 3: d->a1t = (uint16_t)((d->a1t & 0x00FF) | (v << 8)); break;
                case 4: d->a1b = v; break;
                case 5: d->das = (uint16_t)((d->das & 0xFF00) | v); break;
                case 6: d->das = (uint16_t)((d->das & 0x00FF) | (v << 8)); break;
                case 7: d->dasb = v; break;
                case 8: d->a2a = (uint16_t)((d->a2a & 0xFF00) | v); break;
                case 9: d->a2a = (uint16_t)((d->a2a & 0x00FF) | (v << 8)); break;
                case 10: d->ntrl = v; break;
                default: d->fill = v; break;
            }
            return;
        }
        switch (off)
        {
            case 0x4200:
                if ((v & 0x80) && !(nmitimen & 0x80) && nmiFlag)
                    nmiPend = true;
                nmitimen = v;
                if (!(v & 0x30))
                    irqFlag = false;
                return;
            case 0x4201: wrio = v; return;
            case 0x4202: mulA = v; return;
            case 0x4203: mulRes = (uint16_t)(mulA * v); return;
            case 0x4204: divA = (uint16_t)((divA & 0xFF00) | v); return;
            case 0x4205: divA = (uint16_t)((divA & 0x00FF) | (v << 8)); return;
            case 0x4206:
                if (v == 0)
                {
                    divQ   = 0xFFFF;
                    mulRes = divA;
                }
                else
                {
                    divQ   = (uint16_t)(divA / v);
                    mulRes = (uint16_t)(divA % v);
                }
                return;
            case 0x4207: htime = (uint16_t)((htime & 0x100) | v); return;
            case 0x4208: htime = (uint16_t)((htime & 0x0FF) | ((v & 1) << 8)); return;
            case 0x4209: vtime = (uint16_t)((vtime & 0x100) | v); return;
            case 0x420A: vtime = (uint16_t)((vtime & 0x0FF) | ((v & 1) << 8)); return;
            case 0x420B: dmaRun(v); return;
            case 0x420C: hdmaEn = v; return;
            case 0x420D:
                if ((v & 1) != memsel)
                {
                    memsel = v & 1;
                    mapCosts();
                }
                return;
        }
        if (off >= 0x6000 && off < 0x8000 && hiRom && (bank & 0x7F) >= 0x20 && sramSize)
            sram[(((uint32_t)(bank & 0x1F) << 13) | (off - 0x6000)) & sramMask] = v;
        return;
    }
    if (!hiRom && sramSize && (bank & 0x7F) >= 0x70 && off < 0x8000)
        sram[(((uint32_t)(bank & 0x0F) << 15) | off) & sramMask] = v;
}

// ---------------------------------------------------------------------------
// 65816
// ---------------------------------------------------------------------------
#define IO(n)       (mClk += 6 * (n))
#define NZ8(v)      do { pN = (uint8_t)(((v) >> 7) & 1); pZ = (uint8_t)(v) == 0; } while (0)
#define NZ16(v)     do { pN = (uint8_t)(((v) >> 15) & 1); pZ = (uint16_t)(v) == 0; } while (0)

static inline uint8_t  f8(void)           { uint8_t v = rd8(((uint32_t)cPB << 16) | cPC); cPC++; return v; }
static inline uint16_t f16(void)          { uint8_t l = f8(); return (uint16_t)(l | (f8() << 8)); }
static inline uint32_t f24(void)          { uint32_t l = f16(); return l | ((uint32_t)f8() << 16); }
static inline uint16_t rd16(uint32_t a)   { uint8_t l = rd8(a); return (uint16_t)(l | (rd8((a + 1) & 0xFFFFFF) << 8)); }
static inline uint16_t rd16b(uint16_t a)  { uint8_t l = rd8(a); return (uint16_t)(l | (rd8((uint16_t)(a + 1)) << 8)); }
static inline void     wr16(uint32_t a, uint16_t v) { wr8(a, (uint8_t)v); wr8((a + 1) & 0xFFFFFF, (uint8_t)(v >> 8)); }

static inline void push8(uint8_t v)
{
    wr8(cS, v);
    cS = pE ? (uint16_t)(0x100 | ((cS - 1) & 0xFF)) : (uint16_t)(cS - 1);
}

static inline uint8_t pull8(void)
{
    cS = pE ? (uint16_t)(0x100 | ((cS + 1) & 0xFF)) : (uint16_t)(cS + 1);
    return rd8(cS);
}

static inline void     push16(uint16_t v) { push8((uint8_t)(v >> 8)); push8((uint8_t)v); }
static inline uint16_t pull16(void)       { uint8_t l = pull8(); return (uint16_t)(l | (pull8() << 8)); }

static uint8_t getP(void)
{
    return (uint8_t)((pN << 7) | (pV << 6) | (pM << 5) | (pX << 4) | (pD << 3) | (pI << 2) | (pZ << 1) | pC);
}

static void setP(uint8_t p)
{
    pN = (p >> 7) & 1; pV = (p >> 6) & 1; pM = (p >> 5) & 1; pX = (p >> 4) & 1;
    pD = (p >> 3) & 1; pI = (p >> 2) & 1; pZ = (p >> 1) & 1; pC = p & 1;
    if (pE)
        pM = pX = 1;
    if (pX)
    {
        cX &= 0xFF;
        cY &= 0xFF;
    }
}

static void __func_in_RAM(cpuInt)(uint16_t vNat, uint16_t vEmu, bool brk)
{
    IO(2);
    if (!pE)
        push8(cPB);
    push16(cPC);
    push8(pE ? (uint8_t)((getP() & ~0x10) | (brk ? 0x10 : 0) | 0x20) : getP());
    pI  = 1;
    pD  = 0;
    cPB = 0;
    cPC = rd16(pE ? vEmu : vNat);
}

// Addresses.
static inline uint32_t aDP(void)    { uint8_t o = f8(); if (cD & 0xFF) IO(1); return (uint16_t)(cD + o); }
static inline uint32_t aDPX(void)   { uint8_t o = f8(); if (cD & 0xFF) IO(1); IO(1); return (uint16_t)(cD + o + cX); }
static inline uint32_t aDPY(void)   { uint8_t o = f8(); if (cD & 0xFF) IO(1); IO(1); return (uint16_t)(cD + o + cY); }
static inline uint32_t aIND(void)   { uint16_t p = (uint16_t)aDP(); return (((uint32_t)cDB << 16) + rd16b(p)) & 0xFFFFFF; }
static inline uint32_t aINDX(void)  { uint16_t p = (uint16_t)aDPX(); return (((uint32_t)cDB << 16) + rd16b(p)) & 0xFFFFFF; }
static inline uint32_t aINDY(void)  { uint16_t p = (uint16_t)aDP(); IO(1); return (((uint32_t)cDB << 16) + rd16b(p) + cY) & 0xFFFFFF; }
static inline uint32_t aINDL(void)  { uint16_t p = (uint16_t)aDP(); uint32_t v = rd16b(p); return v | ((uint32_t)rd8((uint16_t)(p + 2)) << 16); }
static inline uint32_t aINDLY(void) { return (aINDL() + cY) & 0xFFFFFF; }
static inline uint32_t aABS(void)   { return ((uint32_t)cDB << 16) | f16(); }
static inline uint32_t aABSX(void)  { uint32_t b = aABS(); if (!pX || ((b & 0xFF) + cX) > 0xFF) IO(1); return (b + cX) & 0xFFFFFF; }
static inline uint32_t aABSY(void)  { uint32_t b = aABS(); if (!pX || ((b & 0xFF) + cY) > 0xFF) IO(1); return (b + cY) & 0xFFFFFF; }
static inline uint32_t aLONG(void)  { return f24(); }
static inline uint32_t aLONGX(void) { return (f24() + cX) & 0xFFFFFF; }
static inline uint32_t aSR(void)    { uint8_t o = f8(); IO(1); return (uint16_t)(cS + o); }
static inline uint32_t aSRY(void)   { uint16_t p = (uint16_t)aSR(); IO(1); return (((uint32_t)cDB << 16) + rd16b(p) + cY) & 0xFFFFFF; }

#define LDM(ea)     (pM ? rd8(ea) : rd16(ea))
#define LDXW(ea)    (pX ? rd8(ea) : rd16(ea))
#define STM(ea, v)  do { if (pM) wr8(ea, (uint8_t)(v)); else wr16(ea, (uint16_t)(v)); } while (0)
#define STXW(ea, v) do { if (pX) wr8(ea, (uint8_t)(v)); else wr16(ea, (uint16_t)(v)); } while (0)
#define IMM_M()     (pM ? (uint16_t)f8() : f16())
#define IMM_X()     (pX ? (uint16_t)f8() : f16())

static void __func_in_RAM(opAdc)(uint16_t m)
{
    int r;
    if (pM)
    {
        int a = cA & 0xFF;
        m &= 0xFF;
        if (!pD)
            r = a + m + pC;
        else
        {
            r = (a & 0x0F) + (m & 0x0F) + pC;
            if (r > 0x09) r += 0x06;
            pC = r > 0x0F;
            r = (a & 0xF0) + (m & 0xF0) + (pC << 4) + (r & 0x0F);
        }
        pV = ((~(a ^ m) & (a ^ r)) & 0x80) != 0;
        if (pD && r > 0x9F) r += 0x60;
        pC = r > 0xFF;
        cA = (uint16_t)((cA & 0xFF00) | (r & 0xFF));
        NZ8(r);
    }
    else
    {
        int a = cA;
        if (!pD)
            r = a + m + pC;
        else
        {
            r = (a & 0x000F) + (m & 0x000F) + pC;
            if (r > 0x0009) r += 0x0006;
            pC = r > 0x000F;
            r = (a & 0x00F0) + (m & 0x00F0) + (pC << 4) + (r & 0x000F);
            if (r > 0x009F) r += 0x0060;
            pC = r > 0x00FF;
            r = (a & 0x0F00) + (m & 0x0F00) + (pC << 8) + (r & 0x00FF);
            if (r > 0x09FF) r += 0x0600;
            pC = r > 0x0FFF;
            r = (a & 0xF000) + (m & 0xF000) + (pC << 12) + (r & 0x0FFF);
        }
        pV = ((~(a ^ m) & (a ^ r)) & 0x8000) != 0;
        if (pD && r > 0x9FFF) r += 0x6000;
        pC = r > 0xFFFF;
        cA = (uint16_t)r;
        NZ16(r);
    }
}

static void __func_in_RAM(opSbc)(uint16_t m)
{
    int r;
    if (pM)
    {
        int a = cA & 0xFF;
        m = (uint16_t)(~m & 0xFF);
        if (!pD)
            r = a + m + pC;
        else
        {
            r = (a & 0x0F) + (m & 0x0F) + pC;
            if (r <= 0x0F) r -= 0x06;
            pC = r > 0x0F;
            r = (a & 0xF0) + (m & 0xF0) + (pC << 4) + (r & 0x0F);
        }
        pV = ((~(a ^ m) & (a ^ r)) & 0x80) != 0;
        if (pD && r <= 0xFF) r -= 0x60;
        pC = r > 0xFF;
        cA = (uint16_t)((cA & 0xFF00) | (r & 0xFF));
        NZ8(r);
    }
    else
    {
        int a = cA;
        m = (uint16_t)~m;
        if (!pD)
            r = a + m + pC;
        else
        {
            r = (a & 0x000F) + (m & 0x000F) + pC;
            if (r <= 0x000F) r -= 0x0006;
            pC = r > 0x000F;
            r = (a & 0x00F0) + (m & 0x00F0) + (pC << 4) + (r & 0x000F);
            if (r <= 0x00FF) r -= 0x0060;
            pC = r > 0x00FF;
            r = (a & 0x0F00) + (m & 0x0F00) + (pC << 8) + (r & 0x00FF);
            if (r <= 0x0FFF) r -= 0x0600;
            pC = r > 0x0FFF;
            r = (a & 0xF000) + (m & 0xF000) + (pC << 12) + (r & 0x0FFF);
        }
        pV = ((~(a ^ m) & (a ^ r)) & 0x8000) != 0;
        if (pD && r <= 0xFFFF) r -= 0x6000;
        pC = r > 0xFFFF;
        cA = (uint16_t)r;
        NZ16(r);
    }
}

static inline void opCmp(uint16_t reg, uint16_t m, bool w8)
{
    if (w8)
    {
        int r = (reg & 0xFF) - (m & 0xFF);
        pC = r >= 0;
        NZ8(r);
    }
    else
    {
        int r = reg - m;
        pC = r >= 0;
        NZ16(r);
    }
}

static inline void opLogic(int k, uint16_t m)           // ORA AND EOR LDA
{
    if (pM)
    {
        uint8_t a = (uint8_t)cA;
        a = k == 0 ? (uint8_t)(a | m) : k == 1 ? (uint8_t)(a & m) : k == 2 ? (uint8_t)(a ^ m) : (uint8_t)m;
        cA = (uint16_t)((cA & 0xFF00) | a);
        NZ8(a);
    }
    else
    {
        cA = k == 0 ? (uint16_t)(cA | m) : k == 1 ? (uint16_t)(cA & m) : k == 2 ? (uint16_t)(cA ^ m) : m;
        NZ16(cA);
    }
}

static inline void opBit(uint16_t m, bool imm)
{
    if (pM)
    {
        pZ = ((cA & m) & 0xFF) == 0;
        if (!imm)
        {
            pN = (m >> 7) & 1;
            pV = (m >> 6) & 1;
        }
    }
    else
    {
        pZ = (cA & m) == 0;
        if (!imm)
        {
            pN = (m >> 15) & 1;
            pV = (m >> 14) & 1;
        }
    }
}

static uint16_t __func_in_RAM(opRmw)(int k, uint16_t v)  // ASL ROL LSR ROR DEC INC
{
    if (pM)
    {
        uint8_t b = (uint8_t)v, c;
        switch (k)
        {
            case 0: pC = b >> 7; b = (uint8_t)(b << 1); break;
            case 1: c = b >> 7; b = (uint8_t)((b << 1) | pC); pC = c; break;
            case 2: pC = b & 1; b >>= 1; break;
            case 3: c = b & 1; b = (uint8_t)((b >> 1) | (pC << 7)); pC = c; break;
            case 4: b--; break;
            default: b++; break;
        }
        NZ8(b);
        return b;
    }
    uint8_t c;
    switch (k)
    {
        case 0: pC = (uint8_t)(v >> 15); v = (uint16_t)(v << 1); break;
        case 1: c = (uint8_t)(v >> 15); v = (uint16_t)((v << 1) | pC); pC = c; break;
        case 2: pC = v & 1; v >>= 1; break;
        case 3: c = v & 1; v = (uint16_t)((v >> 1) | (pC << 15)); pC = c; break;
        case 4: v--; break;
        default: v++; break;
    }
    NZ16(v);
    return v;
}

#define GRP_EA(base, DO) \
    case base + 0x01: ea = aINDX(); DO; break; \
    case base + 0x03: ea = aSR(); DO; break; \
    case base + 0x05: ea = aDP(); DO; break; \
    case base + 0x07: ea = aINDL(); DO; break; \
    case base + 0x0D: ea = aABS(); DO; break; \
    case base + 0x0F: ea = aLONG(); DO; break; \
    case base + 0x11: ea = aINDY(); DO; break; \
    case base + 0x12: ea = aIND(); DO; break; \
    case base + 0x13: ea = aSRY(); DO; break; \
    case base + 0x15: ea = aDPX(); DO; break; \
    case base + 0x17: ea = aINDLY(); DO; break; \
    case base + 0x19: ea = aABSY(); DO; break; \
    case base + 0x1D: ea = aABSX(); DO; break; \
    case base + 0x1F: ea = aLONGX(); DO; break;

#define RMW_EA(base, K) \
    case base + 0x06: ea = aDP(); v = LDM(ea); IO(1); v = opRmw(K, v); STM(ea, v); break; \
    case base + 0x0E: ea = aABS(); v = LDM(ea); IO(1); v = opRmw(K, v); STM(ea, v); break; \
    case base + 0x16: ea = aDPX(); v = LDM(ea); IO(1); v = opRmw(K, v); STM(ea, v); break; \
    case base + 0x1E: ea = aABSX(); v = LDM(ea); IO(1); v = opRmw(K, v); STM(ea, v); break;

#define BRANCH(c)   do { int8_t dd = (int8_t)f8(); if (c) { IO(1); cPC = (uint16_t)(cPC + dd); } } while (0)

static void __func_in_RAM(cpuRun)(int32_t to)
{
    uint32_t ea;
    uint16_t v;

    while (mClk < to)
    {
        if (nmiPend)
        {
            nmiPend = false;
            cWai    = false;
            cpuInt(0xFFEA, 0xFFFA, false);
            continue;
        }
        if (irqFlag && (nmitimen & 0x30) && !pI)
        {
            cWai = false;
            cpuInt(0xFFEE, 0xFFFE, false);
            continue;
        }
        if (cWai || cStop)
        {
            if (cWai && irqFlag && (nmitimen & 0x30))
            {
                cWai = false;
                continue;
            }
            mClk = to;
            break;
        }
        uint8_t op = f8();
        switch (op)
        {
            GRP_EA(0x00, opLogic(0, LDM(ea)))
            GRP_EA(0x20, opLogic(1, LDM(ea)))
            GRP_EA(0x40, opLogic(2, LDM(ea)))
            GRP_EA(0x60, opAdc(LDM(ea)))
            GRP_EA(0x80, STM(ea, cA))
            GRP_EA(0xA0, opLogic(3, LDM(ea)))
            GRP_EA(0xC0, opCmp(cA, LDM(ea), pM))
            GRP_EA(0xE0, opSbc(LDM(ea)))
            case 0x09: opLogic(0, IMM_M()); break;
            case 0x29: opLogic(1, IMM_M()); break;
            case 0x49: opLogic(2, IMM_M()); break;
            case 0x69: opAdc(IMM_M()); break;
            case 0xA9: opLogic(3, IMM_M()); break;
            case 0xC9: opCmp(cA, IMM_M(), pM); break;
            case 0xE9: opSbc(IMM_M()); break;
            case 0x89: opBit(IMM_M(), true); break;
            case 0x24: ea = aDP(); opBit(LDM(ea), false); break;
            case 0x2C: ea = aABS(); opBit(LDM(ea), false); break;
            case 0x34: ea = aDPX(); opBit(LDM(ea), false); break;
            case 0x3C: ea = aABSX(); opBit(LDM(ea), false); break;

            RMW_EA(0x00, 0)
            RMW_EA(0x20, 1)
            RMW_EA(0x40, 2)
            RMW_EA(0x60, 3)
            RMW_EA(0xC0, 4)
            RMW_EA(0xE0, 5)
            case 0x0A: IO(1); v = opRmw(0, cA); cA = pM ? (uint16_t)((cA & 0xFF00) | (v & 0xFF)) : v; break;
            case 0x2A: IO(1); v = opRmw(1, cA); cA = pM ? (uint16_t)((cA & 0xFF00) | (v & 0xFF)) : v; break;
            case 0x4A: IO(1); v = opRmw(2, cA); cA = pM ? (uint16_t)((cA & 0xFF00) | (v & 0xFF)) : v; break;
            case 0x6A: IO(1); v = opRmw(3, cA); cA = pM ? (uint16_t)((cA & 0xFF00) | (v & 0xFF)) : v; break;
            case 0x3A: IO(1); v = opRmw(4, cA); cA = pM ? (uint16_t)((cA & 0xFF00) | (v & 0xFF)) : v; break;
            case 0x1A: IO(1); v = opRmw(5, cA); cA = pM ? (uint16_t)((cA & 0xFF00) | (v & 0xFF)) : v; break;
            case 0x04: case 0x0C: case 0x14: case 0x1C:
                ea = (op & 8) ? aABS() : aDP();
                v  = LDM(ea);
                pZ = pM ? ((v & cA) & 0xFF) == 0 : (v & cA) == 0;
                v  = (op & 0x10) ? (uint16_t)(v & ~cA) : (uint16_t)(v | cA);
                IO(1);
                STM(ea, v);
                break;

            // X and Y.
            case 0xA2: v = IMM_X(); cX = v; if (pX) NZ8(cX); else NZ16(cX); break;
            case 0xA6: ea = aDP(); cX = LDXW(ea); if (pX) NZ8(cX); else NZ16(cX); break;
            case 0xAE: ea = aABS(); cX = LDXW(ea); if (pX) NZ8(cX); else NZ16(cX); break;
            case 0xB6: ea = aDPY(); cX = LDXW(ea); if (pX) NZ8(cX); else NZ16(cX); break;
            case 0xBE: ea = aABSY(); cX = LDXW(ea); if (pX) NZ8(cX); else NZ16(cX); break;
            case 0xA0: v = IMM_X(); cY = v; if (pX) NZ8(cY); else NZ16(cY); break;
            case 0xA4: ea = aDP(); cY = LDXW(ea); if (pX) NZ8(cY); else NZ16(cY); break;
            case 0xAC: ea = aABS(); cY = LDXW(ea); if (pX) NZ8(cY); else NZ16(cY); break;
            case 0xB4: ea = aDPX(); cY = LDXW(ea); if (pX) NZ8(cY); else NZ16(cY); break;
            case 0xBC: ea = aABSX(); cY = LDXW(ea); if (pX) NZ8(cY); else NZ16(cY); break;
            case 0x86: ea = aDP(); STXW(ea, cX); break;
            case 0x8E: ea = aABS(); STXW(ea, cX); break;
            case 0x96: ea = aDPY(); STXW(ea, cX); break;
            case 0x84: ea = aDP(); STXW(ea, cY); break;
            case 0x8C: ea = aABS(); STXW(ea, cY); break;
            case 0x94: ea = aDPX(); STXW(ea, cY); break;
            case 0x64: ea = aDP(); STM(ea, 0); break;
            case 0x74: ea = aDPX(); STM(ea, 0); break;
            case 0x9C: ea = aABS(); STM(ea, 0); break;
            case 0x9E: ea = aABSX(); STM(ea, 0); break;
            case 0xE0: opCmp(cX, IMM_X(), pX); break;
            case 0xE4: ea = aDP(); opCmp(cX, LDXW(ea), pX); break;
            case 0xEC: ea = aABS(); opCmp(cX, LDXW(ea), pX); break;
            case 0xC0: opCmp(cY, IMM_X(), pX); break;
            case 0xC4: ea = aDP(); opCmp(cY, LDXW(ea), pX); break;
            case 0xCC: ea = aABS(); opCmp(cY, LDXW(ea), pX); break;
            case 0xE8: IO(1); cX = pX ? (uint16_t)((cX + 1) & 0xFF) : (uint16_t)(cX + 1); if (pX) NZ8(cX); else NZ16(cX); break;
            case 0xC8: IO(1); cY = pX ? (uint16_t)((cY + 1) & 0xFF) : (uint16_t)(cY + 1); if (pX) NZ8(cY); else NZ16(cY); break;
            case 0xCA: IO(1); cX = pX ? (uint16_t)((cX - 1) & 0xFF) : (uint16_t)(cX - 1); if (pX) NZ8(cX); else NZ16(cX); break;
            case 0x88: IO(1); cY = pX ? (uint16_t)((cY - 1) & 0xFF) : (uint16_t)(cY - 1); if (pX) NZ8(cY); else NZ16(cY); break;

            // Transfers.
            case 0xAA: IO(1); if (pX) { cX = cA & 0xFF; NZ8(cX); } else { cX = cA; NZ16(cX); } break;
            case 0xA8: IO(1); if (pX) { cY = cA & 0xFF; NZ8(cY); } else { cY = cA; NZ16(cY); } break;
            case 0x8A: IO(1); if (pM) { cA = (uint16_t)((cA & 0xFF00) | (cX & 0xFF)); NZ8(cA); } else { cA = cX; NZ16(cA); } break;
            case 0x98: IO(1); if (pM) { cA = (uint16_t)((cA & 0xFF00) | (cY & 0xFF)); NZ8(cA); } else { cA = cY; NZ16(cA); } break;
            case 0xBA: IO(1); if (pX) { cX = cS & 0xFF; NZ8(cX); } else { cX = cS; NZ16(cX); } break;
            case 0x9A: IO(1); cS = pE ? (uint16_t)(0x100 | (cX & 0xFF)) : cX; break;
            case 0x9B: IO(1); if (pX) { cY = cX & 0xFF; NZ8(cY); } else { cY = cX; NZ16(cY); } break;
            case 0xBB: IO(1); if (pX) { cX = cY & 0xFF; NZ8(cX); } else { cX = cY; NZ16(cX); } break;
            case 0x5B: IO(1); cD = cA; NZ16(cD); break;
            case 0x7B: IO(1); cA = cD; NZ16(cA); break;
            case 0x1B: IO(1); cS = pE ? (uint16_t)(0x100 | (cA & 0xFF)) : cA; break;
            case 0x3B: IO(1); cA = cS; NZ16(cA); break;
            case 0xEB: IO(2); cA = (uint16_t)((cA >> 8) | (cA << 8)); NZ8(cA & 0xFF); break;

            // Stack.
            case 0x48: IO(1); if (pM) push8((uint8_t)cA); else push16(cA); break;
            case 0xDA: IO(1); if (pX) push8((uint8_t)cX); else push16(cX); break;
            case 0x5A: IO(1); if (pX) push8((uint8_t)cY); else push16(cY); break;
            case 0x68: IO(2); if (pM) { cA = (uint16_t)((cA & 0xFF00) | pull8()); NZ8(cA); } else { cA = pull16(); NZ16(cA); } break;
            case 0xFA: IO(2); if (pX) { cX = pull8(); NZ8(cX); } else { cX = pull16(); NZ16(cX); } break;
            case 0x7A: IO(2); if (pX) { cY = pull8(); NZ8(cY); } else { cY = pull16(); NZ16(cY); } break;
            case 0x08: IO(1); push8((uint8_t)(getP() | (pE ? 0x30 : 0))); break;
            case 0x28: IO(2); setP(pull8()); break;
            case 0x8B: IO(1); push8(cDB); break;
            case 0xAB: IO(2); cDB = pull8(); NZ8(cDB); break;
            case 0x0B: IO(1); push16(cD); break;
            case 0x2B: IO(2); cD = pull16(); NZ16(cD); break;
            case 0x4B: IO(1); push8(cPB); break;
            case 0xF4: v = f16(); push16(v); break;
            case 0xD4: ea = aDP(); push16(rd16b((uint16_t)ea)); break;
            case 0x62: v = f16(); IO(1); push16((uint16_t)(cPC + v)); break;

            // Branches and jumps.
            case 0x10: BRANCH(!pN); break;
            case 0x30: BRANCH(pN); break;
            case 0x50: BRANCH(!pV); break;
            case 0x70: BRANCH(pV); break;
            case 0x90: BRANCH(!pC); break;
            case 0xB0: BRANCH(pC); break;
            case 0xD0: BRANCH(!pZ); break;
            case 0xF0: BRANCH(pZ); break;
            case 0x80: BRANCH(1); break;
            case 0x82: v = f16(); IO(1); cPC = (uint16_t)(cPC + v); break;
            case 0x4C: cPC = f16(); break;
            case 0x5C: ea = f24(); cPC = (uint16_t)ea; cPB = (uint8_t)(ea >> 16); break;
            case 0x6C: v = f16(); cPC = rd16b(v); break;
            case 0x7C: v = f16(); IO(1); cPC = rd16(((uint32_t)cPB << 16) | (uint16_t)(v + cX)); break;
            case 0xDC: v = f16(); ea = rd16b(v); ea |= (uint32_t)rd8((uint16_t)(v + 2)) << 16; cPC = (uint16_t)ea; cPB = (uint8_t)(ea >> 16); break;
            case 0x20: v = f16(); IO(1); push16((uint16_t)(cPC - 1)); cPC = v; break;
            case 0x22: ea = f24(); push8(cPB); IO(1); push16((uint16_t)(cPC - 1)); cPC = (uint16_t)ea; cPB = (uint8_t)(ea >> 16); break;
            case 0xFC: v = f16(); push16((uint16_t)(cPC - 1)); IO(1); cPC = rd16(((uint32_t)cPB << 16) | (uint16_t)(v + cX)); break;
            case 0x60: IO(2); cPC = (uint16_t)(pull16() + 1); IO(1); break;
            case 0x6B: IO(2); cPC = (uint16_t)(pull16() + 1); cPB = pull8(); break;
            case 0x40: IO(2); setP(pull8()); cPC = pull16(); if (!pE) cPB = pull8(); break;

            // Flags.
            case 0x18: IO(1); pC = 0; break;
            case 0x38: IO(1); pC = 1; break;
            case 0x58: IO(1); pI = 0; break;
            case 0x78: IO(1); pI = 1; break;
            case 0xB8: IO(1); pV = 0; break;
            case 0xD8: IO(1); pD = 0; break;
            case 0xF8: IO(1); pD = 1; break;
            case 0xC2: v = f8(); IO(1); setP((uint8_t)(getP() & ~v)); break;
            case 0xE2: v = f8(); IO(1); setP((uint8_t)(getP() | v)); break;
            case 0xFB:
            {
                IO(1);
                uint8_t t = pC;
                pC = pE;
                pE = t;
                if (pE)
                {
                    pM = pX = 1;
                    cX &= 0xFF;
                    cY &= 0xFF;
                    cS  = (uint16_t)(0x100 | (cS & 0xFF));
                }
                break;
            }

            // The rest.
            case 0xEA: IO(1); break;
            case 0x42: f8(); break;
            case 0xCB: IO(2); cWai = true; break;
            case 0xDB: IO(2); cStop = true; break;
            case 0x00: f8(); cpuInt(0xFFE6, 0xFFFE, true); break;
            case 0x02: f8(); cpuInt(0xFFE4, 0xFFF4, false); break;
            case 0x54: case 0x44:
            {
                uint8_t dst = f8(), src = f8();
                cDB = dst;
                uint8_t b = rd8(((uint32_t)src << 16) | cX);
                wr8(((uint32_t)dst << 16) | cY, b);
                IO(2);
                int s = op == 0x54 ? 1 : -1;
                cX = pX ? (uint16_t)((cX + s) & 0xFF) : (uint16_t)(cX + s);
                cY = pX ? (uint16_t)((cY + s) & 0xFF) : (uint16_t)(cY + s);
                if (cA-- != 0)
                    cPC = (uint16_t)(cPC - 3);
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Saves: on the SD card. Only Core 0 may use it: a job for it, and wait.
// ---------------------------------------------------------------------------
typedef struct { bool write, ok; uint8_t *buf; uint32_t len, id; int got; } t_SnJob;
static t_SnJob snJob;

static void snJobRun(void *ctx)
{
    t_SnJob *j = ctx;

    if (j->write)
        j->ok = ESP_writeFile(snSavePath, j->buf, (int)j->len);
    else
    {
        j->got = ESP_readFileAt(snSavePath, 0, j->buf, j->len);
        j->ok  = j->got > 0;
    }
    __dmb();
}

static bool snJobDo(t_Z80CPU *cpu)
{
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &snJob;
        msg.requestId = ++snJob.id;
        msg.jobOp.fn  = snJobRun;
        msg.jobOp.ctx = &snJob;
        snJob.ok      = false;
        __dmb();
        if (!queue_try_add(&cpu->requestQueue, &msg))
            continue;
        uint64_t until = time_us_64() + 4000000;
        while (time_us_64() < until)
        {
#ifdef NABU_HOST
            NabuHost_Core0();
#endif
            if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE)
            {
#ifndef NABU_HOST
                tight_loop_contents();
#endif
                continue;
            }
            queue_try_remove(&cpu->responseQueue, &msg);
            if (msg.context == &snJob && msg.requestId == snJob.id)
            {
                __dmb();
                return snJob.ok;
            }
        }
    }
    return false;
}

static uint32_t snHash(void)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < sramSize; i++)
        h = (h ^ sram[i]) * 16777619u;
    return h;
}

static void snLoad(t_Z80CPU *cpu)
{
    snJob.write = false;
    snJob.buf   = sram;
    snJob.len   = sramSize;
    if (!snJobDo(cpu))
    {
        debugf("NabuSnes: no %s\r\n", snSavePath);
        return;
    }
    debugf("NabuSnes: %s, %d bytes\r\n", snSavePath, snJob.got);
}

static void snSaveCheck(t_Z80CPU *cpu)
{
    if (!snBattery || snSavePath[0] == 0 || ++saveWait < 120)
        return;
    saveWait = 0;
    uint32_t h = snHash();
    if (h != saveHash && h == lastHash)                 // Changed, and then not for two seconds.
    {
        snJob.write = true;
        snJob.buf   = sram;
        snJob.len   = sramSize;
        bool ok = snJobDo(cpu);
        debugf("NabuSnes: %s %s\r\n", ok ? "saved" : "could not save", snSavePath);
        saveHash = h;
    }
    lastHash = h;
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
static void __func_in_RAM(snFrame)(t_Z80CPU *cpu)
{
    int b = bright;

    for (int i = 0; i < 256; i++)
    {
        uint16_t c = snRgb(cgram[i], b);
        if (i == 128 && black128)
            c = 0;
        if (picRgb[i] != c)
        {
            picRgb[i] = c;
            picRgbNew = true;
        }
    }
    uint8_t k = snBlack();
    cgNew    = false;
    black128 = false;
    for (int y = 0; y < PIC_LINES; y++)
    {
        if (!lineDone[y])
        {
            memset(picBuf[y], k, 256);
            picLine[y].on = false;
            picLine[y].hs = 0;
            picLine[y].v  = (int16_t)y;
            if (k == 128)
                black128 = true;
        }
        lineDone[y] = false;
    }
    if (black128 && picRgb[128] != 0)
    {
        picRgb[128] = 0;
        picRgbNew   = true;
    }
    black128  = false;
    picBorder = k;
    if (PIC_DUE())
        PIC_SHOW(cpu);
}

static void __func_in_RAM(snLine)(t_Z80CPU *cpu, int v)
{
    vLine = v;
    if (v == 0)
    {
        vblank   = false;
        nmiFlag  = false;
        overscan = (setini & 4) != 0;
        vbStart  = overscan ? 240 : 225;
#ifdef PIC_TMS
        picTmsTop = overscan ? 0 : 8;                   // As snDraw() has them.
        picTmsH   = overscan ? 239 : 224;
#endif
        hdmaInit();
    }
    if (v == vbStart)
    {
        vblank  = true;
        nmiFlag = true;
        if (nmitimen & 0x80)
            nmiPend = true;
        if (nmitimen & 1)
        {
            padsRead();
            joyBusy = 3;
        }
        if (!(inidisp & 0x80))
            oamAddr = oamReload;
    }
    if (joyBusy)
        joyBusy--;
    if ((nmitimen & 0x30) == 0x20 && v == vtime)
        irqFlag = true;
    if (v >= 1 && v < vbStart)
        snDraw(v);

    int hirq = -1;
    if ((nmitimen & 0x30) == 0x10 || ((nmitimen & 0x30) == 0x30 && v == vtime))
        hirq = htime * 4 + 14;
    if (hirq >= SN_LINE)
        hirq = -1;
    bool hdma = v < vbStart;
    if (hirq >= 0 && hirq < SN_HDMA)
    {
        cpuRun(hirq);
        irqFlag = true;
    }
    if (hdma)
    {
        cpuRun(SN_HDMA);
        hdmaLine();
    }
    if (hirq >= SN_HDMA)
    {
        cpuRun(hirq);
        irqFlag = true;
    }
    cpuRun(SN_LINE);
    mClk     -= SN_LINE;
    lineBase += SN_LINE;
    spcSync();
    if (v == 225)
    {
        snFrame(cpu);
        snSaveCheck(cpu);
#ifdef NABU_HOST
        char text[200];
        snprintf(text, sizeof(text), "pc %02X%04X mode %d ini %02X tm %02X ts %02X spc %04X ram %02X%02X%02X%02X%02X%02X%02X%02X", cPB, cPC, bgmode & 7, inidisp, tm, ts, sPC,
                 wram[0], wram[1], wram[2], wram[3], wram[4], wram[5], wram[6], wram[7]);
        NabuHost_SnesFrame(text);
#endif
    }
    (void)cpu;
}

void __func_in_RAM(NabuSnes_Line)(t_Z80CPU *cpu)
{
    if (!snOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (snLoadDue)                                      // Before the game looks at its RAM.
    {
        snLoadDue = false;
        snLoad(cpu);
        saveHash = lastHash = snHash();
    }
    int v = picY + SN_V0;
    if (v >= SN_LINES)
        v -= SN_LINES;
    snLine(cpu, v);
    if ((sndDirty || (picY & 15) == 0) && (picY & 7) == 0)
    {
        sndDirty = false;
        snSound(cpu);
    }
}

#ifndef NABU_HOST
void __func_in_RAM(NabuSnes_Run)(t_Z80CPU *cpu)
{
    NabuSnes_Line(cpu);
    picPace();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
// Where its header is: 7FC0h (LoROM) or FFC0h (HiROM), whichever looks more like one. -1: neither.
static int snHeader(const uint8_t *r, uint32_t size)
{
    int best = -1, bestScore = 0;

    for (int k = 0; k < 2; k++)
    {
        uint32_t h = k ? 0xFFC0 : 0x7FC0;
        if (h + 64 > size)
            continue;
        int      score = 0;
        uint16_t ck = (uint16_t)(r[h + 0x1C] | (r[h + 0x1D] << 8)), cs = (uint16_t)(r[h + 0x1E] | (r[h + 0x1F] << 8));
        uint16_t reset = (uint16_t)(r[h + 0x3C] | (r[h + 0x3D] << 8));
        uint8_t  map = r[h + 0x15];
        if ((ck ^ cs) == 0xFFFF)
            score += 4;
        if (reset >= 0x8000)
            score += 2;
        if ((map & 0xEF) == (k ? 0x21 : 0x20))
            score += 2;
        if (r[h + 0x17] >= 7 && r[h + 0x17] <= 13)
            score += 1;
        for (int i = 0; i < 21; i++)
        {
            if (r[h + i] < 0x20 || r[h + i] > 0x7E)
            {
                score--;
                break;
            }
        }
        if (score > bestScore)
        {
            bestScore = score;
            best      = k;
        }
    }
    return bestScore >= 3 ? best : -1;
}

const char *NabuSnes_Why(const uint8_t *r, uint32_t size)
{
    uint32_t head = size & 0x3FF;

    if (size > NSNES_CART_MAX)
        return "File too big (4M limit)";
    if ((head != 0 && head != 0x200) || size - head < 0x8000)
        return "Not a SNES cartridge";
    r    += head;
    size -= head;
    int k = snHeader(r, size);
    if (k < 0)
        return "Not a SNES cartridge";
    const uint8_t *h = r + (k ? 0xFFC0 : 0x7FC0);
    uint8_t        chip = h[0x16];
    if ((h[0x15] & 0x0F) == 0x05 || (h[0x15] & 0x0F) == 0x02)
        return "ExHiROM is not supported";
    if ((chip & 0x0F) >= 3)
    {
        switch (chip >> 4)
        {
            case 0x0: return "Needs the DSP-1 chip";
            case 0x1: return "Needs the Super FX chip";
            case 0x2: return "Needs the OBC1 chip";
            case 0x3: return "Needs the SA-1 chip";
            case 0x4: return "Needs the S-DD1 chip";
            case 0x5: return "Needs the S-RTC chip";
            default:  return "Needs a chip in the cartridge";
        }
    }
    return NULL;
}

bool NabuSnes_Supported(const uint8_t *r, uint32_t size)
{
    return NabuSnes_Why(r, size) == NULL;
}

void NabuSnes_Start(t_Z80CPU *cpu, uint8_t *romIn, uint32_t size, uint8_t *work)
{
    uint32_t head = size & 0x3FF;

    if (head)
    {
        memmove(romIn, romIn + head, size - head);
        size -= head;
    }
    rom     = romIn;
    romSize = size;
    int k = snHeader(rom, size);
    hiRom = k == 1;
    const uint8_t *h = rom + (hiRom ? 0xFFC0 : 0x7FC0);
    fastRom = (h[0x15] & 0x10) != 0;
    memcpy(snTitle, h, 21);
    snTitle[21] = 0;
    sramSize = h[0x18] ? 0x400u << h[0x18] : 0;
    if (sramSize > SN_SRAM_MAX)
        sramSize = SN_SRAM_MAX;
    sramMask  = sramSize ? sramSize - 1 : 0;
    snBattery = sramSize && ((h[0x16] & 0x0F) == 2 || (h[0x16] & 0x0F) == 5 || (h[0x16] & 0x0F) == 6);
    sram      = work;
    memset(work, 0, SN_SRAM_MAX);
    wram = &cpu->_z80PSRAM->RAM[NSNES_WRAM_BANK * MEMORY_PAGE_SIZE];
    aram = &cpu->_z80PSRAM->RAM[NSNES_ARAM_BANK * MEMORY_PAGE_SIZE];
    memset(wram, 0, 0x20000);
    memset(aram, 0, 0x10000);
    memsel = false;
    mapBuild();

    memcpy(snSavePath, NMSX_BIOS(cpu), NSNES_SAVE_LEN);
    snSavePath[NSNES_SAVE_LEN - 1] = 0;
    NMSX_BIOS(cpu)[0] = 0;
    snLoadDue = snBattery && snSavePath[0] != 0;
    saveWait  = 0;
    saveHash  = lastHash = 0;

    // PPU.
    memset(vram, 0, sizeof(vram));
    memset(cgram, 0, sizeof(cgram));
    memset(oam, 0, sizeof(oam));
    inidisp = 0x80;
    obsel = bgmode = mosaic = bg12nba = bg34nba = vmain = m7sel = bgPrev = m7prev = 0;
    memset(bgSc, 0, sizeof(bgSc));
    memset(bgHofs, 0, sizeof(bgHofs));
    memset(bgVofs, 0, sizeof(bgVofs));
    w12sel = w34sel = wobjsel = wbglog = wobjlog = tm = ts = tmw = tsw = cgwsel = cgadsub = setini = 0;
    memset(wh, 0, sizeof(wh));
    vmAddr = vLatch = oamReload = oamAddr = 0;
    m7a = m7d = 0x100;
    m7b = m7c = m7x = m7y = m7hofs = m7vofs = 0;
    oamLatch = cgAddr = cgLatch = cgFlip = oamPrio = 0;
    ppuMdr = hFlip = vFlip = 0;
    stat78 = 0;
    wmAddr = 0;
    rankSet();
    memset(lineDone, 0, sizeof(lineDone));
    bright   = 15;
    blackIdx = 0;
    black128 = false;
    cgNew    = true;

    // CPU's registers, DMA.
    nmitimen = wrio = mulA = memselReg = joyBusy = 0;
    wrio  = 0xFF;
    htime = vtime = 0x1FF;
    divA  = divQ = mulRes = 0;
    joy[0] = joy[1] = joyShift[0] = joyShift[1] = 0;
    joyLatch = false;
    memset(dma, 0xFF, sizeof(dma));
    for (int i = 0; i < 8; i++)
        dma[i].doTx = false;
    hdmaEn = hdmaOn = 0;

    // APU.
    memset(apuIn, 0, sizeof(apuIn));
    memset(apuOut, 0, sizeof(apuOut));
    memset(dsp, 0, sizeof(dsp));
    dsp[0x6C] = 0xE0;
    memset(voice, 0, sizeof(voice));
    memset(smp, 0, sizeof(smp));
    infoNext = 0;
    endx     = 0;
    spcClk   = 0;
    sA = sX = sY = 0;
    sSP = 0xEF;
    sN = sV = sP = sB = sH = sI = sZ = sC = 0;
    sCtl  = 0x80;
    sIpl  = true;
    sStop = false;
    memset(sTarget, 0, sizeof(sTarget));
    memset(sStage, 0, sizeof(sStage));
    memset(sOut, 0, sizeof(sOut));
    sDiv8 = sTick = dspAddr = 0;
    dspFrac = 0;
    sPC = 0xFFC0;
    sndDirty = true;

    // 65816.
    mClk     = 0;
    lineBase = 0;
    vLine    = 0;
    vbStart  = 225;
    vblank   = overscan = false;
    mdr      = 0;
    cA = cX = cY = cD = 0;
    cS  = 0x1FF;
    cDB = cPB = 0;
    pE  = 1;
    pM  = pX = pI = 1;
    pN  = pV = pD = pZ = pC = 0;
    cWai = cStop = nmiPend = nmiFlag = irqFlag = false;
    cPC = (uint16_t)(rom[romMirror(hiRom ? 0xFFFC : 0x7FFC)] | (rom[romMirror(hiRom ? 0xFFFD : 0x7FFD)] << 8));

    PIC_BEGIN();

    picTimeStart();
    picStart(cpu);
    memset(picBuf, 0, sizeof(picBuf));
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = false;
        picLine[y].hs = 0;
        picLine[y].v  = (int16_t)y;
    }
    snOn       = true;
    f18Restore = true;
    debugf("NabuSnes: %s, %s%s, %luK, RAM %luK%s\r\n", snTitle, hiRom ? "HiROM" : "LoROM", fastRom ? " fast" : "", (unsigned long)(romSize / 1024),
           (unsigned long)(sramSize / 1024), snBattery ? ", battery" : "");
}

void NabuSnes_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    snOn = false;
}
