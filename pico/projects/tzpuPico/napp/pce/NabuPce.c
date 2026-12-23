/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuPce.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - PC Engine and TurboGrafx-16 HuCards, with an F18A and the AY
//
//                  The HuC6280, the HuC6270, the HuC6260 and the sound are emulated here, the Z80 is halted.
//                  A line is 455 of the CPU's clocks, 262 of them a frame, which is kept in step with the
//                  F18A's. Each line is drawn as it starts, what the timing of interrupts and scrolling is
//                  was taken from MAME's huc6270.cpp. The picture goes to the F18A with NabuPic.inl.
//
//                  Pictures wider than 256 dots are squeezed, or cut off at both sides (key 1).
//
//                  Sound: the three loudest of the six channels, an AY's tone has the same period as a
//                  waveform of 32 steps; the noise takes a silent channel or shares the quietest. No
//                  samples (DDA).
//
//                  HuCards up to 1M, Street Fighter II' with 2.5M, Populous with RAM. The backup RAM is there
//                  but not saved. No CD-ROM, no SuperGrafx.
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
#include "drivers/NABU/NabuPce.h"
#endif
#include <string.h>
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"

#define PCE_LINE_CLOCKS     455
#define PCE_HSYNC           376             // Where the raster interrupt is.
#define PCE_SCROLL          60              // Where a line's scroll position is taken.
#define PCE_V0              15              // The VCE's line that is line 0 here.

static bool      pceOn;

// HuC6280.
static uint8_t   hA, hX, hY, hS, hC, hZ, hI, hD, hV, hN, hT;    // hZ: zero if it is set. hN: bit 7.
static uint16_t  hPC;
static int32_t   hCyc, hLim;                                    // Clocks of this run.
static uint8_t   hSlow;                                         // 2: at a quarter of the speed.
static uint8_t   hMpr[8];
static uint8_t  *hRd[8], *hWr[8];                               // 8K each, NULL = something else.
static uint8_t   hIrq, hIrqOff, hIrqNow;                        // 1: IRQ2, 2: IRQ1 (VDC), 4: timer.
static int32_t   hTimer, hTimerLoad;
static bool      hTimerOn;
static uint8_t   hRam[0x2000], *hNone;
static uint8_t   hBuf;                                          // The I/O buffer.

// Card.
static uint8_t  *huCard;
static uint32_t  card8;                                         // 8K banks.
static bool      cardSf2, cardPop, cardUsa;
static uint8_t   cardBank;
static uint8_t  *cardRam, *bram;

// VDC.
static uint16_t  vram6[0x8000];
static uint16_t  sat[256];
static uint8_t   vSel, vStat;
static uint16_t  vMawr, vMarr, vVrr, vVwr, vCr, vRcr, vBxr, vByr, vMwr, vHsr, vHdr, vVpr, vVdw, vVcr, vDcr, vSour, vDesr, vLenr, vDvssr;
static bool      vSatDma, vDma, vVdDone;
static int       vSatWait, vState, vToGo, vRaster;
static uint16_t  vByrNow;
static uint16_t  sprRow[1024 + 32];                             // 4000h: in front, 100h: there.
static bool      sprAny;

// VCE.
static uint16_t  cPal[512], cAt;
static uint8_t   cCtl;
static bool      cNew;
static const uint8_t cLevel[8] = { 0, 2, 4, 6, 9, 11, 13, 15 };

// Sound.
typedef struct { uint16_t freq; uint8_t ctl, bal, noise, at, wave[32], div, high; bool waveNew; } t_PceChan;
static t_PceChan pch[6];
static uint8_t   psgSel, psgBal, psgLfo;
static bool      psgDirty;

// Pads.
static uint8_t   padSel, padNo;

static uint32_t  px8[256];                                      // A byte's bits, one in every four, the first is the lowest.
static bool      wideCut, wideKey;
static bool      lineDone[PIC_LINES];
static int       picWidth;                                      // For the report.

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static void __func_in_RAM(irqSet)(void)
{
    hIrqNow = hIrq & (uint8_t)~hIrqOff;
}

static void __func_in_RAM(mprSet)(int i, uint8_t v)
{
    uint8_t *r = NULL, *w = NULL;

    hMpr[i] = v;
    if (v < 0x80)
    {
        uint32_t b = v;
        if (cardPop && v >= 0x40 && v < 0x44)
        {
            r = w = cardRam + (v - 0x40) * 0x2000;
        }
        else
        {
            if (cardSf2)
                b = v < 0x40 ? v : 0x40 + cardBank * 0x40u + (v - 0x40);
            else if (card8 == 0x30)                         // 384K
                b = v < 0x40 ? v & 0x1F : 0x20 + (v & 0x0F);
            else if (card8 == 0x60 && v >= 0x40)            // 768K
                b = 0x40 + (v & 0x1F);
            else if ((card8 & (card8 - 1)) == 0)
                b = v & (card8 - 1);
            r = b < card8 ? huCard + b * 0x2000 : NULL;
        }
    }
    else if (v == 0xF7)
    {
        r = bram;
        w = bram;
    }
    else if (v >= 0xF8 && v <= 0xFB)
    {
        r = w = hRam;
    }
    hRd[i] = r;
    hWr[i] = w;
}

// ---------------------------------------------------------------------------
// VDC
// ---------------------------------------------------------------------------
static void __func_in_RAM(vdcIrq)(uint8_t bit)
{
    vStat |= bit;
    hIrq  |= 2;
    irqSet();
}

static const uint8_t vInc[4] = { 1, 32, 64, 128 };

static uint8_t __func_in_RAM(vdcRead)(int a)
{
    uint8_t v = 0;

    switch (a & 3)
    {
        case 0:
            v     = vStat;
            vStat = 0;
            hIrq &= (uint8_t)~2;
            irqSet();
            break;
        case 2:
            v = (uint8_t)vVrr;
            break;
        case 3:
            v = (uint8_t)(vVrr >> 8);
            if (vSel == 2)
            {
                vMarr = (uint16_t)(vMarr + vInc[(vCr >> 11) & 3]);
                vVrr  = vMarr < 0x8000 ? vram6[vMarr] : 0;
            }
            break;
    }
    return v;
}

#define VLOW(r)     (r) = (uint16_t)(((r) & 0xFF00) | v)
#define VHIGH(r)    (r) = (uint16_t)(((r) & 0x00FF) | (v << 8))

static void __func_in_RAM(vdcWrite)(int a, uint8_t v)
{
    if ((a & 3) == 0)
    {
        vSel = v & 0x1F;
        return;
    }
    if ((a & 3) == 2)
    {
        switch (vSel)
        {
            case 0x00: VLOW(vMawr); break;
            case 0x01:
                VLOW(vMarr);
                vVrr = vMarr < 0x8000 ? vram6[vMarr] : 0;
                break;
            case 0x02: VLOW(vVwr); break;
            case 0x05: VLOW(vCr); break;
            case 0x06: VLOW(vRcr); break;
            case 0x07: VLOW(vBxr); break;
            case 0x08: VLOW(vByr); vByrNow = vByr; break;
            case 0x09: VLOW(vMwr); break;
            case 0x0A: VLOW(vHsr); break;
            case 0x0B: VLOW(vHdr); break;
            case 0x0C: VLOW(vVpr); break;
            case 0x0D: VLOW(vVdw); break;
            case 0x0E: VLOW(vVcr); break;
            case 0x0F: VLOW(vDcr); break;
            case 0x10: VLOW(vSour); break;
            case 0x11: VLOW(vDesr); break;
            case 0x12: VLOW(vLenr); break;
            case 0x13: VLOW(vDvssr); vSatDma = true; break;
        }
    }
    else if ((a & 3) == 3)
    {
        switch (vSel)
        {
            case 0x00: VHIGH(vMawr); break;
            case 0x01:
                VHIGH(vMarr);
                vVrr = vMarr < 0x8000 ? vram6[vMarr] : 0;
                break;
            case 0x02:
                VHIGH(vVwr);
                if (vMawr < 0x8000)
                    vram6[vMawr] = vVwr;
                vMawr = (uint16_t)(vMawr + vInc[(vCr >> 11) & 3]);
                break;
            case 0x05: VHIGH(vCr); break;
            case 0x06: vRcr = (uint16_t)((vRcr & 0xFF) | ((v & 3) << 8)); break;
            case 0x07: vBxr = (uint16_t)((vBxr & 0xFF) | ((v & 3) << 8)); break;
            case 0x08: vByr = (uint16_t)((vByr & 0xFF) | ((v & 1) << 8)); vByrNow = vByr; break;
            case 0x09: VHIGH(vMwr); break;
            case 0x0A: VHIGH(vHsr); break;
            case 0x0B: VHIGH(vHdr); break;
            case 0x0C: VHIGH(vVpr); break;
            case 0x0D: VHIGH(vVdw); break;
            case 0x0E: VHIGH(vVcr); break;
            case 0x0F: VHIGH(vDcr); break;
            case 0x10: VHIGH(vSour); break;
            case 0x11: VHIGH(vDesr); break;
            case 0x12: VHIGH(vLenr); vDma = true; break;
            case 0x13: VHIGH(vDvssr); vSatDma = true; break;
        }
    }
}

static void __func_in_RAM(vdcVblank)(void)
{
    if (vVdDone)
        return;
    vVdDone = true;
    if (vCr & 0x08)
        vdcIrq(0x20);
    if (vSatDma || (vDcr & 0x10))
    {
        for (int i = 0; i < 256; i++)
            sat[i] = vDvssr + i < 0x8000 ? vram6[vDvssr + i] : 0;
        vSatDma = false;
        if (vDcr & 1)
            vSatWait = 4;
    }
}

enum { VS_VSW, VS_VDS, VS_VDW, VS_VCR };

static void __func_in_RAM(vdcNext)(void)
{
    switch (vState)
    {
        case VS_VSW:
            vState = VS_VDS;
            vToGo  = (vVpr >> 8) + 2;
            break;
        case VS_VDS:
            vState  = VS_VDW;
            vToGo   = (vVdw & 0x1FF) + 1;
            vByrNow = vByr;
            vVdDone = false;
#ifdef PIC_TMS
            picTmsH   = vToGo < 240 ? vToGo : 240;            // As vdcDraw() has it: in the middle of 240.
            picTmsTop = (240 - picTmsH) >> 1;
#endif
            break;
        case VS_VDW:
            vState = VS_VCR;
            vToGo  = vVcr & 0xFF;
            vdcVblank();
            break;
        default:
            vState = VS_VSW;
            vToGo  = (vVpr & 0x1F) + 1;
            break;
    }
}

// A line begins.
static void __func_in_RAM(vdcLine)(void)
{
    if (vSatWait > 0 && --vSatWait == 0)
        vdcIrq(0x08);
    vByrNow++;
    vRaster++;
    if (vToGo == 1 && vState == VS_VDS)
        vRaster = 0x40;
    vToGo--;
    while (vToGo <= 0)
        vdcNext();
    if (vDma)
    {
        int s = (vDcr & 4) ? -1 : 1, d = (vDcr & 8) ? -1 : 1;
        do
        {
            uint16_t v = vSour < 0x8000 ? vram6[vSour] : 0;
            if (vDesr < 0x8000)
                vram6[vDesr] = v;
            vSour = (uint16_t)(vSour + s);
            vDesr = (uint16_t)(vDesr + d);
            vLenr--;
        } while (vLenr != 0xFFFF);
        vDma = false;
        if (vDcr & 2)
            vdcIrq(0x10);
    }
}

// The sprites of this line.
static void __func_in_RAM(vdcSprites)(void)
{
    static const uint8_t high[4] = { 16, 32, 64, 64 };
    int  shown = 0;
    bool hit = false;

    if (sprAny)
    {
        memset(sprRow, 0, sizeof(sprRow));
        sprAny = false;
    }
    for (int i = 0; i < 256; i += 4)
    {
        int y = vRaster - (sat[i] & 0x3FF);
        if (y < 0 || y >= 64)
            continue;
        uint16_t at = sat[i + 3];
        int      h = high[(at >> 12) & 3], p = (sat[i + 2] & 0x7FF) >> 1, x = sat[i + 1] & 0x3FF;
        if (y >= h)
            continue;
        if (at & 0x8000)
            y = h - 1 - y;
        if (at & 0x1000)
            p &= ~2;
        if (at & 0x2000)
            p &= ~6;
        int wide = (at & 0x100) ? 2 : 1;
        if (wide == 2)
            p &= ~1;
        p += (y >> 4) << 1;
        for (int w = 0; w < wide; w++, x += 16)
        {
            if (shown++ >= 16)
                continue;
            int             q = wide == 2 ? p + (((at & 0x800) ? 1 : 0) ^ w) : p;
            const uint16_t *d = &vram6[((uint32_t)q * 64 + (y & 15)) & 0x7FFF];
            uint32_t        o = d[0] | d[16] | d[32] | d[48];
            if (o == 0)
                continue;
            uint16_t base = (uint16_t)(0x100 | ((at & 15) << 4) | ((at & 0x80) ? 0x4000 : 0));
            uint32_t l = px8[d[0] >> 8] | (px8[d[16] >> 8] << 1) | (px8[d[32] >> 8] << 2) | (px8[d[48] >> 8] << 3);
            uint32_t r = px8[d[0] & 255] | (px8[d[16] & 255] << 1) | (px8[d[32] & 255] << 2) | (px8[d[48] & 255] << 3);
            uint16_t *s = &sprRow[x];
            sprAny = true;
            if (at & 0x800)
            {
                for (int k = 15; k >= 8; k--, l >>= 4)
                {
                    if (l & 15)
                    {
                        if (s[k] == 0) s[k] = (uint16_t)(base | (l & 15) | (i == 0 ? 0x8000 : 0));
                        else if (s[k] & 0x8000) hit = true;
                    }
                }
                for (int k = 7; k >= 0; k--, r >>= 4)
                {
                    if (r & 15)
                    {
                        if (s[k] == 0) s[k] = (uint16_t)(base | (r & 15) | (i == 0 ? 0x8000 : 0));
                        else if (s[k] & 0x8000) hit = true;
                    }
                }
            }
            else
            {
                for (int k = 0; k < 8; k++, l >>= 4)
                {
                    if (l & 15)
                    {
                        if (s[k] == 0) s[k] = (uint16_t)(base | (l & 15) | (i == 0 ? 0x8000 : 0));
                        else if (s[k] & 0x8000) hit = true;
                    }
                }
                for (int k = 8; k < 16; k++, r >>= 4)
                {
                    if (r & 15)
                    {
                        if (s[k] == 0) s[k] = (uint16_t)(base | (r & 15) | (i == 0 ? 0x8000 : 0));
                        else if (s[k] & 0x8000) hit = true;
                    }
                }
            }
        }
    }
    if (shown >= 16 && (vCr & 2))
        vdcIrq(0x02);
    if (hit && (vCr & 1))
        vdcIrq(0x01);
}

// Draws the line that the VDC is at, if it has one.
static void __func_in_RAM(vdcDraw)(void)
{
    if (vState != VS_VDW)
        return;
    int d = vRaster - 0x40, h = (vVdw & 0x1FF) + 1, width = ((vHdr & 0x7F) + 1) * 8;
    int y = h <= 240 ? d + ((240 - h) >> 1) : d - ((h - 240) >> 1);

    if (h > 256)                                        // Until the tube's end.
        y = d + (vVpr >> 8) + (vVpr & 0x1F) - 17;
    bool showBg = (vCr & 0x80) != 0, showSpr = (vCr & 0x40) != 0;
    vdcSprites();
    if (y < 0 || y >= PIC_LINES)
        return;

    static uint16_t out[1024 + 16];
    if (width > 512)
        width = 512;
    if (showBg)
    {
        static const uint8_t shift[4] = { 5, 6, 7, 7 };
        int       sh = shift[(vMwr >> 4) & 3], mask = (1 << sh) - 1;
        int       v  = vByrNow & ((vMwr & 0x40) ? 0x1FF : 0xFF);
        uint32_t  row = (uint32_t)(v >> 3) << sh, col = (vBxr >> 3) & mask;
        uint16_t *o = out;
        int       skip = vBxr & 7, n = (width >> 3) + 1;
        for (int i = 0; i < n; i++, o += 8, col = (col + 1) & mask)
        {
            uint16_t        b = vram6[(row + col) & 0x7FFF];
            const uint16_t *t = &vram6[((b & 0xFFFu) * 16 + (v & 7)) & 0x7FFF];
            uint32_t        a = t[0], c = t[8];
            if ((a | c) == 0)
            {
                memset(o, 0, 16);
                continue;
            }
            uint32_t e = px8[a & 255] | (px8[a >> 8] << 1) | (px8[c & 255] << 2) | (px8[c >> 8] << 3);
            uint16_t p = (b >> 8) & 0xF0;
            for (int k = 0; k < 8; k++, e >>= 4)
                o[k] = (e & 15) ? (uint16_t)(p | (e & 15)) : 0;
        }
        if (skip)
            memmove(out, out + skip, (size_t)width * 2);
    }
    else
    {
        for (int x = 0; x < width; x++)
            out[x] = 0x100;
    }
    if (showSpr && sprAny)
    {
        const uint16_t *s = &sprRow[32];
        for (int x = 0; x < width; x++)
        {
            if (s[x] != 0 && ((s[x] & 0x4000) || !showBg || out[x] == 0))
                out[x] = s[x] & 0x1FF;
        }
    }

    // On the screen.
    uint16_t  *to = picBuf[y];
    t_PicLine *l  = &picLine[y];
    int        x0 = 0;
    l->on = showBg;
    l->v  = (int16_t)vByrNow;
    if (width <= 256 || wideCut)
    {
        x0 = (256 - width) / 2;                         // Less than 0: cut off.
        int from = x0 < 0 ? -x0 : 0, at = x0 < 0 ? 0 : x0, n = width < 256 ? width : 256;
        for (int x = 0; x < at; x++)
            to[x] = 0x100;
        memcpy(&to[at], &out[from], (size_t)n * 2);
        for (int x = at + n; x < 256; x++)
            to[x] = 0x100;
        l->hs = (uint8_t)(vBxr - x0);
    }
    else
    {
        uint32_t step = ((uint32_t)width << 8), f = step >> 1;
        for (int x = 0; x < 256; x++, f += step)
            to[x] = out[f >> 16];
        l->hs = 0;
    }
    picWidth    = width;
    lineDone[y] = true;
}

// ---------------------------------------------------------------------------
// VCE
// ---------------------------------------------------------------------------
static void __func_in_RAM(vceWrite)(int a, uint8_t v)
{
    switch (a & 7)
    {
        case 0:
            cCtl = v;
            return;
        case 2:
            cAt = (uint16_t)((cAt & 0x100) | v);
            return;
        case 3:
            cAt = (uint16_t)((cAt & 0xFF) | ((v & 1) << 8));
            return;
        case 4:
            cPal[cAt] = (uint16_t)((cPal[cAt] & 0x100) | v);
            break;
        case 5:
            cPal[cAt] = (uint16_t)((cPal[cAt] & 0xFF) | ((v & 1) << 8));
            break;
        default:
            return;
    }
    uint16_t c = cPal[cAt], rgb = (uint16_t)((cLevel[(c >> 3) & 7] << 8) | (cLevel[(c >> 6) & 7] << 4) | cLevel[c & 7]);
    if (picRgb[cAt] != rgb)
    {
        picRgb[cAt] = rgb;
        cNew        = true;
    }
    if ((a & 7) == 5)
        cAt = (cAt + 1) & 0x1FF;
}

static uint8_t __func_in_RAM(vceRead)(int a)
{
    uint8_t v = 0xFF;

    if ((a & 7) == 4)
    {
        v = (uint8_t)cPal[cAt];
    }
    else if ((a & 7) == 5)
    {
        v   = (uint8_t)(0xFE | (cPal[cAt] >> 8));
        cAt = (cAt + 1) & 0x1FF;
    }
    return v;
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
static void __func_in_RAM(psgWrite)(int a, uint8_t v)
{
    t_PceChan *c = &pch[psgSel];

    switch (a & 15)
    {
        case 0:
            psgSel = (v & 7) < 6 ? v & 7 : 5;
            return;
        case 1: psgBal = v; break;
        case 2: c->freq = (uint16_t)((c->freq & 0xF00) | v); break;
        case 3: c->freq = (uint16_t)((c->freq & 0xFF) | ((v & 15) << 8)); break;
        case 4:
            if ((c->ctl & 0x40) && !(v & 0x40))
                c->at = 0;
            c->ctl = v;
            break;
        case 5: c->bal = v; break;
        case 6:
            if (c->ctl & 0x40)
                return;
            c->wave[c->at] = v & 31;
            if (!(c->ctl & 0x80))
                c->at = (c->at + 1) & 31;
            c->waveNew = true;
            break;
        case 7: c->noise = v; break;
        case 9: psgLfo = v; break;
        default:
            return;
    }
    psgDirty = true;
}

// How often the waveform repeats itself, and how high it is.
static void psgWave(t_PceChan *c)
{
    int low = 31, high = 0;

    c->waveNew = false;
    c->div     = 1;
    for (int i = 0; i < 32; i++)
    {
        if (c->wave[i] < low) low = c->wave[i];
        if (c->wave[i] > high) high = c->wave[i];
    }
    c->high = (uint8_t)(high - low);
    for (int d = 2; d <= 8; d *= 2)
    {
        int  n = 32 / d, off = 0;
        for (int i = n; i < 32; i++)
        {
            int e = c->wave[i] - c->wave[i - n];
            off += e < 0 ? -e : e;
        }
        if (off > 32)
            break;
        c->div = (uint8_t)d;
    }
}

// 0-31 in steps of 1.5 dB, 31 is the loudest.
static int __func_in_RAM(psgVol)(const t_PceChan *c)
{
    int l = (psgBal >> 4) + (c->bal >> 4), r = (psgBal & 15) + (c->bal & 15);

    if (!(c->ctl & 0x80) || (c->ctl & 0x40) || (c->ctl & 0x1F) == 0)
        return 0;
    int v = (c->ctl & 0x1F) + ((l > r ? l : r) - 30) * 2;
    return v < 0 ? 0 : v;
}

static void __func_in_RAM(psgShow)(t_Z80CPU *cpu)
{
    int      vol[6], order[6], n = 0;
    uint16_t period[3] = { 0, 0, 0 };
    uint8_t  level[3] = { 0, 0, 0 }, mixer = 0x3F, noise = 0xFF;
    int      nv = 0, nc = -1;

    for (int i = 0; i < 6; i++)
    {
        t_PceChan *c = &pch[i];
        if (c->waveNew)
            psgWave(c);
        vol[i] = psgVol(c);
        if (i >= 4 && (c->noise & 0x80))
        {
            if (vol[i] > nv)
            {
                nv = vol[i];
                nc = i;
            }
            continue;
        }
        if (c->high < 8)
            vol[i] -= c->high < 2 ? 31 : 6;
        if ((psgLfo & 3) && i == 1)
            vol[i] = 0;
        if (vol[i] <= 2 || c->freq * 1u / c->div < 4)
            continue;
        int k = n++;
        while (k > 0 && vol[order[k - 1]] < vol[i])
        {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = i;
    }
    if (n > 3)
        n = 3;
    // A channel keeps its place if it can.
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
        const t_PceChan *c = &pch[have[s]];
        uint32_t p = (c->freq == 0 ? 0x1000u : c->freq) / c->div;
        period[s] = p > 4095 ? 4095 : (uint16_t)p;
        level[s]  = (uint8_t)(vol[have[s]] / 2);
        mixer    &= (uint8_t)~(1 << s);
    }
    if (nc >= 0 && nv > 2)
    {
        int s = 0;
        for (int i = 1; i < 3; i++)
        {
            if (level[i] < level[s])
                s = i;
        }
        noise  = (uint8_t)((pch[nc].noise & 31) ^ 31);
        noise  = noise == 0 ? 1 : noise;                // Both count 64 clocks of the CPU's, or 16 of 2.
        mixer &= (uint8_t)~(8 << s);
        if (nv / 2 - 1 > level[s])
            level[s] = (uint8_t)(nv / 2 - 1);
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
// I/O
// ---------------------------------------------------------------------------
static void timerSync(void);

static uint8_t __func_in_RAM(padRead)(void)
{
    uint8_t v = 0;

    if (padNo < 2)
    {
        uint8_t p = NabuConsole_NesPad(padNo);          // A B select start up down left right.
        if (padSel & 1)
            v = (uint8_t)(((p >> 4) & 1) | ((p >> 6) & 2) | ((p >> 3) & 4) | ((p >> 3) & 8));   // Up right down left.
        else
            v = p & 15;
    }
    if (padSel & 2)
        v = 15;
    return (uint8_t)((cardUsa ? 0xB0 : 0xF0) | (~v & 15));
}

static uint8_t __func_in_RAM(pceIn)(uint16_t a)
{
    uint8_t bank = hMpr[a >> 13];

    if (bank != 0xFF)
        return 0xFF;
    switch ((a >> 10) & 7)
    {
        case 0:
            hCyc++;
            return vdcRead(a);
        case 1:
            hCyc++;
            return vceRead(a);
        case 2:
            return hBuf;
        case 3:
            timerSync();
            return hBuf = (uint8_t)(((hTimer >> 10) & 0x7F) | (hBuf & 0x80));
        case 4:
            return hBuf = padRead();
        case 5:
            if ((a & 3) == 2)
                return hBuf = (uint8_t)(hIrqOff | (hBuf & 0xF8));
            if ((a & 3) == 3)
                return hBuf = (uint8_t)(hIrq | (hBuf & 0xF8));
            return hBuf;
    }
    return 0xFF;
}

static void __func_in_RAM(pceOut)(uint16_t a, uint8_t v)
{
    uint8_t bank = hMpr[a >> 13];

    if (bank != 0xFF)
    {
        if (cardSf2 && bank == 0 && (a & 0x1FFC) == 0x1FF0)
        {
            cardBank = a & 3;
            for (int i = 0; i < 8; i++)
            {
                if (hMpr[i] >= 0x40 && hMpr[i] < 0x80)
                    mprSet(i, hMpr[i]);
            }
        }
        return;
    }
    switch ((a >> 10) & 7)
    {
        case 0:
            hCyc++;
            vdcWrite(a, v);
            break;
        case 1:
            hCyc++;
            vceWrite(a, v);
            break;
        case 2:
            hBuf = v;
            psgWrite(a, v);
            break;
        case 3:
            hBuf = v;
            timerSync();
            if ((a & 1) == 0)
            {
                hTimerLoad = ((v & 0x7F) + 1) * 1024;
            }
            else
            {
                if ((v & 1) && !hTimerOn)
                    hTimer = hTimerLoad;
                hTimerOn = v & 1;
            }
            hLim = hCyc;                                // When the next one is must be found out.
            break;
        case 4:
            hBuf = v;
            if (v & 2)                                  // Reset of a multitap.
                padNo = 0;
            else if ((v & 1) && !(padSel & 1))
                padNo = padNo < 5 ? padNo + 1 : 5;
            if (v & 2)
                padNo = 0;
            padSel = v & 3;
            break;
        case 5:
            hBuf = v;
            if ((a & 3) == 2)
                hIrqOff = v & 7;
            if ((a & 3) == 3)
                hIrq &= (uint8_t)~4;
            irqSet();
            break;
    }
}

static inline uint8_t rd8(uint16_t a)
{
    const uint8_t *p = hRd[a >> 13];
    return p != NULL ? p[a & 0x1FFF] : pceIn(a);
}

static inline void wr8(uint16_t a, uint8_t v)
{
    uint8_t *p = hWr[a >> 13];
    if (p != NULL)
        p[a & 0x1FFF] = v;
    else
        pceOut(a, v);
}

// ---------------------------------------------------------------------------
// HuC6280
// ---------------------------------------------------------------------------
static int32_t tmFrom;                                          // Clocks that the timer has not seen yet count from there.

static void __func_in_RAM(timerSync)(void)
{
    if (hTimerOn)
    {
        hTimer -= hCyc - tmFrom;
        while (hTimer <= 0)
        {
            hTimer += hTimerLoad;
            hIrq   |= 4;
            irqSet();
        }
    }
    tmFrom = hCyc;
}

static const uint8_t hClk[256] = {
    8, 7, 3, 5, 6, 4, 6, 7, 3, 2, 2, 2, 7, 5, 7, 6, 2, 7, 7, 5, 6, 4, 6, 7, 2, 5, 2, 2, 7, 5, 7, 6,
    7, 7, 3, 5, 4, 4, 6, 7, 4, 2, 2, 2, 5, 5, 7, 6, 2, 7, 7, 2, 4, 4, 6, 7, 2, 5, 2, 2, 5, 5, 7, 6,
    7, 7, 3, 4, 8, 4, 6, 7, 3, 2, 2, 2, 4, 5, 7, 6, 2, 7, 7, 5, 3, 4, 6, 7, 2, 5, 3, 2, 2, 5, 7, 6,
    7, 7, 2, 4, 4, 4, 6, 7, 4, 2, 2, 2, 7, 5, 7, 6, 2, 7, 7, 17, 4, 4, 6, 7, 2, 5, 4, 2, 7, 5, 7, 6,
    4, 7, 2, 7, 4, 4, 4, 7, 2, 2, 2, 2, 5, 5, 5, 6, 2, 7, 7, 8, 4, 4, 4, 7, 2, 5, 2, 2, 5, 5, 5, 6,
    2, 7, 2, 7, 4, 4, 4, 7, 2, 2, 2, 2, 5, 5, 5, 6, 2, 7, 7, 8, 4, 4, 4, 7, 2, 5, 2, 2, 5, 5, 5, 6,
    2, 7, 2, 17, 4, 4, 6, 7, 2, 2, 2, 2, 5, 5, 7, 6, 2, 7, 7, 17, 3, 4, 6, 7, 2, 5, 3, 2, 2, 5, 7, 6,
    2, 7, 2, 17, 4, 4, 6, 7, 2, 2, 2, 2, 5, 5, 7, 6, 2, 7, 7, 17, 2, 4, 6, 7, 2, 5, 4, 2, 2, 5, 7, 6
};

static uint8_t __func_in_RAM(getP)(void)
{
    return (uint8_t)((hN & 0x80) | (hV ? 0x40 : 0) | 0x10 | (hD ? 8 : 0) | (hI ? 4 : 0) | (hZ == 0 ? 2 : 0) | (hC ? 1 : 0));
}

static void __func_in_RAM(setP)(uint8_t p)
{
    hN = p & 0x80;
    hV = (p >> 6) & 1;
    hD = (p >> 3) & 1;
    hI = (p >> 2) & 1;
    hZ = (p & 2) ? 0 : 1;
    hC = p & 1;
}

static uint8_t __func_in_RAM(adc8)(uint8_t a, uint8_t m)
{
    if (hD)
    {
        int lo = (a & 15) + (m & 15) + hC, hi = (a & 0xF0) + (m & 0xF0);
        if (lo > 9)
        {
            hi += 0x10;
            lo += 6;
        }
        if (hi > 0x90)
            hi += 0x60;
        hC = hi > 0xFF;
        hCyc++;
        a  = (uint8_t)((lo & 15) + (hi & 0xF0));
    }
    else
    {
        int s = a + m + hC;
        hV = (uint8_t)(((~(a ^ m) & (a ^ s)) >> 7) & 1);
        hC = s > 0xFF;
        a  = (uint8_t)s;
    }
    hZ = hN = a;
    return a;
}

static uint8_t __func_in_RAM(sbc8)(uint8_t a, uint8_t m)
{
    int c = hC ^ 1, s = a - m - c;

    if (hD)
    {
        int lo = (a & 15) - (m & 15) - c, hi = (a & 0xF0) - (m & 0xF0);
        if (lo & 0xF0)
            lo -= 6;
        if (lo & 0x80)
            hi -= 0x10;
        if (hi & 0x0F00)
            hi -= 0x60;
        hC = s >= 0;
        hCyc++;
        a  = (uint8_t)((lo & 15) + (hi & 0xF0));
    }
    else
    {
        hV = (uint8_t)((((a ^ m) & (a ^ s)) >> 7) & 1);
        hC = s >= 0;
        a  = (uint8_t)s;
    }
    hZ = hN = a;
    return a;
}

static void __func_in_RAM(takeIrq)(uint16_t *pc)
{
    uint16_t vec = (hIrqNow & 4) ? 0xFFFA : (hIrqNow & 2) ? 0xFFF8 : 0xFFF6;
    uint8_t *st  = hWr[1] != NULL ? hWr[1] : hNone;

    st[0x100 + hS--] = (uint8_t)(*pc >> 8);
    st[0x100 + hS--] = (uint8_t)*pc;
    st[0x100 + hS--] = getP() & 0xEF;
    hI  = 1;
    hD  = 0;
    hT  = 0;
    *pc = (uint16_t)(rd8(vec) | (rd8(vec + 1) << 8));
    hCyc += 7;
}

// Block transfers.
static void __func_in_RAM(pceBlock)(uint8_t op, uint16_t pc)
{
    uint16_t from = (uint16_t)(rd8(pc) | (rd8(pc + 1) << 8)), to = (uint16_t)(rd8(pc + 2) | (rd8(pc + 3) << 8));
    uint32_t n    = (uint32_t)(rd8(pc + 4) | (rd8(pc + 5) << 8));

    if (n == 0)
        n = 0x10000;
    hCyc += (int32_t)(6 * n) << hSlow;
    for (uint32_t i = 0; i < n; i++)
    {
        switch (op)
        {
            case 0x73: wr8(to++, rd8(from++)); break;                           // TII
            case 0xC3: wr8(to--, rd8(from--)); break;                           // TDD
            case 0xD3: wr8(to, rd8(from++)); break;                             // TIN
            case 0xE3: wr8((uint16_t)(to + (i & 1)), rd8(from++)); break;       // TIA
            default:   wr8(to++, rd8((uint16_t)(from + (i & 1)))); break;       // TAI
        }
    }
}

#undef  NZ
#undef  PUSH
#define F8()        rd8(pc++)
#define NZ(v)       (hZ = hN = (v))
#define ZP(a)       zr[(uint8_t)(a)]
#define ZPW(a)      zw[(uint8_t)(a)]
#define PUSH(v)     zw[0x100 + hS--] = (uint8_t)(v)
#define PULL()      zr[0x100 + ++hS]
#define EA_ZP       ea = F8()
#define EA_ZX       ea = (uint8_t)(F8() + hX)
#define EA_ZY       ea = (uint8_t)(F8() + hY)
#define EA_AB       do { ea = F8(); ea |= (uint16_t)(F8() << 8); } while (0)
#define EA_AX       do { EA_AB; ea = (uint16_t)(ea + hX); } while (0)
#define EA_AY       do { EA_AB; ea = (uint16_t)(ea + hY); } while (0)
#define EA_IX       do { uint8_t z = (uint8_t)(F8() + hX); ea = (uint16_t)(ZP(z) | (ZP(z + 1) << 8)); } while (0)
#define EA_IY       do { uint8_t z = F8(); ea = (uint16_t)((ZP(z) | (ZP(z + 1) << 8)) + hY); } while (0)
#define EA_IN       do { uint8_t z = F8(); ea = (uint16_t)(ZP(z) | (ZP(z + 1) << 8)); } while (0)


#define DO_ORA(m)   do { uint8_t q = (m); if (hT) { hT = 0; uint8_t k = (uint8_t)(ZP(hX) | q); ZPW(hX) = k; NZ(k); hCyc += 3; } else { hA |= q; NZ(hA); } } while (0)
#define DO_AND(m)   do { uint8_t q = (m); if (hT) { hT = 0; uint8_t k = (uint8_t)(ZP(hX) & q); ZPW(hX) = k; NZ(k); hCyc += 3; } else { hA &= q; NZ(hA); } } while (0)
#define DO_EOR(m)   do { uint8_t q = (m); if (hT) { hT = 0; uint8_t k = (uint8_t)(ZP(hX) ^ q); ZPW(hX) = k; NZ(k); hCyc += 3; } else { hA ^= q; NZ(hA); } } while (0)
#define DO_ADC(m)   do { uint8_t q = (m); if (hT) { hT = 0; ZPW(hX) = adc8(ZP(hX), q); hCyc += 3; } else { hA = adc8(hA, q); } } while (0)
#define DO_SBC(m)   hA = sbc8(hA, (m))
#define DO_LDA(m)   do { hA = (m); NZ(hA); } while (0)
#define DO_CMP(r, m) do { uint8_t q = (m); hC = (r) >= q; NZ((uint8_t)((r) - q)); } while (0)

#define ALL(b, DO) \
    case b + 0x01: EA_IX; DO(rd8(ea)); break; \
    case b + 0x05: EA_ZP; DO(ZP(ea)); break; \
    case b + 0x09: DO(F8()); break; \
    case b + 0x0D: EA_AB; DO(rd8(ea)); break; \
    case b + 0x11: EA_IY; DO(rd8(ea)); break; \
    case b + 0x12: EA_IN; DO(rd8(ea)); break; \
    case b + 0x15: EA_ZX; DO(ZP(ea)); break; \
    case b + 0x19: EA_AY; DO(rd8(ea)); break; \
    case b + 0x1D: EA_AX; DO(rd8(ea)); break;

#define RMW(b, EXPR) \
    case b + 0x06: EA_ZP; v = ZP(ea); EXPR; ZPW(ea) = v; break; \
    case b + 0x0E: EA_AB; v = rd8(ea); EXPR; wr8(ea, v); break; \
    case b + 0x16: EA_ZX; v = ZP(ea); EXPR; ZPW(ea) = v; break; \
    case b + 0x1E: EA_AX; v = rd8(ea); EXPR; wr8(ea, v); break;

#define X_ASL       do { hC = v >> 7; v = (uint8_t)(v << 1); NZ(v); } while (0)
#define X_ROL       do { uint8_t c = v >> 7; v = (uint8_t)((v << 1) | hC); hC = c; NZ(v); } while (0)
#define X_LSR       do { hC = v & 1; v >>= 1; NZ(v); } while (0)
#define X_ROR       do { uint8_t c = v & 1; v = (uint8_t)((v >> 1) | (hC << 7)); hC = c; NZ(v); } while (0)
#define X_INC       do { v++; NZ(v); } while (0)
#define X_DEC       do { v--; NZ(v); } while (0)

#define BRANCH(c)   do { int8_t d = (int8_t)F8(); if (c) { pc = (uint16_t)(pc + d); hCyc += 2 << hSlow; } } while (0)
#define CMB(m)      do { uint8_t q = (m); hZ = hA & q; hN = q; hV = (q >> 6) & 1; } while (0)
#define CTST(m)     do { uint8_t q = (m); hZ = v & q; hN = q; hV = (q >> 6) & 1; } while (0)
#define TSB(m)      do { uint8_t q = (m); hN = q; hV = (q >> 6) & 1; v = q | hA; hZ = v; } while (0)
#define TRB(m)      do { uint8_t q = (m); hN = q; hV = (q >> 6) & 1; v = q & (uint8_t)~hA; hZ = v; } while (0)

#define BITS(n) \
    case 0x07 + n * 16: EA_ZP; ZPW(ea) = ZP(ea) & (uint8_t)~(1 << n); break; \
    case 0x87 + n * 16: EA_ZP; ZPW(ea) = ZP(ea) | (1 << n); break; \
    case 0x0F + n * 16: EA_ZP; BRANCH(!((ZP(ea) >> n) & 1)); break; \
    case 0x8F + n * 16: EA_ZP; BRANCH((ZP(ea) >> n) & 1); break;

static void __func_in_RAM(run6280)(void)
{
    uint16_t pc = hPC, ea;
    uint8_t  v;
    uint8_t *zr = hRd[1] != NULL ? hRd[1] : hNone, *zw = hWr[1] != NULL ? hWr[1] : hNone;
    bool     wait = false;                              // An instruction before an interrupt.

    while (hCyc < hLim)
    {
        if (hIrqNow && !hI && !wait)
            takeIrq(&pc);
        wait = false;
        uint8_t op = F8();
        hCyc += hClk[op] << hSlow;
        switch (op)
        {
            ALL(0x00, DO_ORA)
            ALL(0x20, DO_AND)
            ALL(0x40, DO_EOR)
            ALL(0x60, DO_ADC)
            ALL(0xA0, DO_LDA)
            ALL(0xE0, DO_SBC)
#define DO_CMPA(m) DO_CMP(hA, m)
            ALL(0xC0, DO_CMPA)
            RMW(0x00, X_ASL)
            RMW(0x20, X_ROL)
            RMW(0x40, X_LSR)
            RMW(0x60, X_ROR)
            RMW(0xC0, X_DEC)
            RMW(0xE0, X_INC)
            BITS(0) BITS(1) BITS(2) BITS(3) BITS(4) BITS(5) BITS(6) BITS(7)

            case 0x00:
                pc++;
                PUSH(pc >> 8);
                PUSH(pc);
                PUSH(getP());
                hD = 0;
                hI = 1;
                pc = (uint16_t)(rd8(0xFFF6) | (rd8(0xFFF7) << 8));
                break;
            case 0x02: v = hX; hX = hY; hY = v; break;                          // SXY
            case 0x03: vdcWrite(0, F8()); break;                                // ST0
            case 0x13: vdcWrite(2, F8()); break;
            case 0x23: vdcWrite(3, F8()); break;
            case 0x04: EA_ZP; TSB(ZP(ea)); ZPW(ea) = v; break;
            case 0x0C: EA_AB; TSB(rd8(ea)); wr8(ea, v); break;
            case 0x14: EA_ZP; TRB(ZP(ea)); ZPW(ea) = v; break;
            case 0x1C: EA_AB; TRB(rd8(ea)); wr8(ea, v); break;
            case 0x08: PUSH(getP()); break;
            case 0x28: setP(PULL()); wait = true; break;
            case 0x48: PUSH(hA); break;
            case 0x68: hA = PULL(); NZ(hA); break;
            case 0x5A: PUSH(hY); break;
            case 0x7A: hY = PULL(); NZ(hY); break;
            case 0xDA: PUSH(hX); break;
            case 0xFA: hX = PULL(); NZ(hX); break;
            case 0x0A: v = hA; X_ASL; hA = v; break;
            case 0x2A: v = hA; X_ROL; hA = v; break;
            case 0x4A: v = hA; X_LSR; hA = v; break;
            case 0x6A: v = hA; X_ROR; hA = v; break;
            case 0x1A: hA++; NZ(hA); break;
            case 0x3A: hA--; NZ(hA); break;

            case 0x10: BRANCH(!(hN & 0x80)); break;
            case 0x30: BRANCH(hN & 0x80); break;
            case 0x50: BRANCH(!hV); break;
            case 0x70: BRANCH(hV); break;
            case 0x90: BRANCH(!hC); break;
            case 0xB0: BRANCH(hC); break;
            case 0xD0: BRANCH(hZ != 0); break;
            case 0xF0: BRANCH(hZ == 0); break;
            case 0x80: { int8_t d = (int8_t)F8(); pc = (uint16_t)(pc + d); } break;
            case 0x44: { int8_t d = (int8_t)F8(); uint16_t r = (uint16_t)(pc - 1); PUSH(r >> 8); PUSH(r); pc = (uint16_t)(pc + d); } break;
            case 0x20: { EA_AB; uint16_t r = (uint16_t)(pc - 1); PUSH(r >> 8); PUSH(r); pc = ea; } break;
            case 0x40: setP(PULL()); pc = PULL(); pc |= (uint16_t)(PULL() << 8); wait = true; break;
            case 0x60: pc = PULL(); pc |= (uint16_t)(PULL() << 8); pc++; break;
            case 0x4C: EA_AB; pc = ea; break;
            case 0x6C: EA_AB; pc = (uint16_t)(rd8(ea) | (rd8((uint16_t)(ea + 1)) << 8)); break;
            case 0x7C: EA_AX; pc = (uint16_t)(rd8(ea) | (rd8((uint16_t)(ea + 1)) << 8)); break;

            case 0x18: hC = 0; break;
            case 0x38: hC = 1; break;
            case 0x58: wait = hI; hI = 0; break;
            case 0x78: hI = 1; break;
            case 0xB8: hV = 0; break;
            case 0xD8: hD = 0; break;
            case 0xF8: hD = 1; break;
            case 0xF4:                                                          // SET: for the next instruction only.
            {
                uint8_t o = rd8(pc);
                if ((o & 0x80) == 0 && ((o & 3) == 1 || (o & 0x1F) == 0x12))
                    hT = 1;
                wait = true;
                break;
            }
            case 0x54: hSlow = 2; break;
            case 0xD4: hSlow = 0; break;

            case 0x22: v = hA; hA = hX; hX = v; break;                          // SAX
            case 0x42: v = hA; hA = hY; hY = v; break;                          // SAY
            case 0x62: hA = 0; break;
            case 0x82: hX = 0; break;
            case 0xC2: hY = 0; break;
            case 0x43:                                                          // TMA
                v = F8();
                for (int i = 0; i < 8; i++)
                {
                    if ((v >> i) & 1)
                        hA = hMpr[i];
                }
                break;
            case 0x53:                                                          // TAM
                v = F8();
                for (int i = 0; i < 8; i++)
                {
                    if ((v >> i) & 1)
                        mprSet(i, hA);
                }
                zr = hRd[1] != NULL ? hRd[1] : hNone;
                zw = hWr[1] != NULL ? hWr[1] : hNone;
                break;

            case 0x83: v = F8(); EA_ZP; CTST(ZP(ea)); break;
            case 0xA3: v = F8(); EA_ZX; CTST(ZP(ea)); break;
            case 0x93: v = F8(); EA_AB; CTST(rd8(ea)); break;
            case 0xB3: v = F8(); EA_AX; CTST(rd8(ea)); break;
            case 0x24: EA_ZP; CMB(ZP(ea)); break;
            case 0x34: EA_ZX; CMB(ZP(ea)); break;
            case 0x2C: EA_AB; CMB(rd8(ea)); break;
            case 0x3C: EA_AX; CMB(rd8(ea)); break;
            case 0x89: CMB(F8()); break;

            case 0x73: case 0xC3: case 0xD3: case 0xE3: case 0xF3:
                hPC = pc;
                pceBlock(op, pc);
                pc = (uint16_t)(pc + 6);
                break;

            case 0x64: EA_ZP; ZPW(ea) = 0; break;
            case 0x74: EA_ZX; ZPW(ea) = 0; break;
            case 0x9C: EA_AB; wr8(ea, 0); break;
            case 0x9E: EA_AX; wr8(ea, 0); break;
            case 0x84: EA_ZP; ZPW(ea) = hY; break;
            case 0x94: EA_ZX; ZPW(ea) = hY; break;
            case 0x8C: EA_AB; wr8(ea, hY); break;
            case 0x86: EA_ZP; ZPW(ea) = hX; break;
            case 0x96: EA_ZY; ZPW(ea) = hX; break;
            case 0x8E: EA_AB; wr8(ea, hX); break;
            case 0x81: EA_IX; wr8(ea, hA); break;
            case 0x85: EA_ZP; ZPW(ea) = hA; break;
            case 0x8D: EA_AB; wr8(ea, hA); break;
            case 0x91: EA_IY; wr8(ea, hA); break;
            case 0x92: EA_IN; wr8(ea, hA); break;
            case 0x95: EA_ZX; ZPW(ea) = hA; break;
            case 0x99: EA_AY; wr8(ea, hA); break;
            case 0x9D: EA_AX; wr8(ea, hA); break;

            case 0xA0: hY = F8(); NZ(hY); break;
            case 0xA4: EA_ZP; hY = ZP(ea); NZ(hY); break;
            case 0xB4: EA_ZX; hY = ZP(ea); NZ(hY); break;
            case 0xAC: EA_AB; hY = rd8(ea); NZ(hY); break;
            case 0xBC: EA_AX; hY = rd8(ea); NZ(hY); break;
            case 0xA2: hX = F8(); NZ(hX); break;
            case 0xA6: EA_ZP; hX = ZP(ea); NZ(hX); break;
            case 0xB6: EA_ZY; hX = ZP(ea); NZ(hX); break;
            case 0xAE: EA_AB; hX = rd8(ea); NZ(hX); break;
            case 0xBE: EA_AY; hX = rd8(ea); NZ(hX); break;
            case 0xC0: DO_CMP(hY, F8()); break;
            case 0xC4: EA_ZP; DO_CMP(hY, ZP(ea)); break;
            case 0xCC: EA_AB; DO_CMP(hY, rd8(ea)); break;
            case 0xE0: DO_CMP(hX, F8()); break;
            case 0xE4: EA_ZP; DO_CMP(hX, ZP(ea)); break;
            case 0xEC: EA_AB; DO_CMP(hX, rd8(ea)); break;
            case 0x88: hY--; NZ(hY); break;
            case 0xC8: hY++; NZ(hY); break;
            case 0xCA: hX--; NZ(hX); break;
            case 0xE8: hX++; NZ(hX); break;
            case 0x8A: hA = hX; NZ(hA); break;
            case 0x98: hA = hY; NZ(hA); break;
            case 0xAA: hX = hA; NZ(hX); break;
            case 0xA8: hY = hA; NZ(hY); break;
            case 0xBA: hX = hS; NZ(hX); break;
            case 0x9A: hS = hX; break;
            default: break;                                                     // NOP
        }
    }
    hPC = pc;
}

// Until there, with the timer's interrupts.
static void __func_in_RAM(pceRun)(int32_t to)
{
    while (hCyc < to)
    {
        hLim = hTimerOn && tmFrom + hTimer < to ? tmFrom + hTimer : to;
        if (hLim <= hCyc)
            hLim = hCyc + 1;
        run6280();
        timerSync();
    }
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
void __func_in_RAM(NabuPce_Line)(t_Z80CPU *cpu)
{
    if (!pceOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    int v = picY + PCE_V0;

    if (v >= PIC_TV_LINES)
        v -= PIC_TV_LINES;
    vdcLine();
    pceRun(PCE_SCROLL);
    vdcDraw();
    pceRun(PCE_HSYNC);
    if (vRaster == vRcr && (vCr & 4))
        vdcIrq(0x04);
    pceRun(PCE_HSYNC + 10);
    if (v == PIC_TV_LINES - 4)                          // The VCE's vertical sync.
    {
        vState = VS_VCR;
        vToGo  = 0;
        vdcNext();
    }
    else if (v == PIC_TV_LINES - 1)
    {
        vdcVblank();
    }
    pceRun(PCE_LINE_CLOCKS);
    hCyc   -= PCE_LINE_CLOCKS;
    tmFrom -= PCE_LINE_CLOCKS;

    if (picY == 240)
    {
        for (int y = 0; y < PIC_LINES; y++)
        {
            if (!lineDone[y])
            {
                for (int x = 0; x < 256; x++)
                    picBuf[y][x] = 0x100;
                picLine[y].on = false;
            }
            lineDone[y] = false;
        }
        if (cNew)
        {
            cNew      = false;
            picRgbNew = true;
        }
        picBorder = 0x100;
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        char text[160];
        snprintf(text, sizeof(text), "pc %04X cr %04X mwr %02X width %d ram %02X%02X%02X%02X%02X%02X%02X%02X", hPC, vCr, vMwr, picWidth,
                 hRam[16], hRam[17], hRam[18], hRam[19], hRam[20], hRam[21], hRam[22], hRam[23]);
        NabuHost_PicFrame(text);
#endif
    }
    if (psgDirty && (picY & 7) == 0)
    {
        psgDirty = false;
        psgShow(cpu);
    }
    if (picY == 0 && NabuConsole_Digit(1) != wideKey)
    {
        wideKey = !wideKey;
        wideCut ^= wideKey;
    }
}

#ifndef NABU_HOST
void __func_in_RAM(NabuPce_Run)(t_Z80CPU *cpu)
{
    NabuPce_Line(cpu);
    picPace();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
static uint8_t pceSwap(uint8_t v)
{
    v = (uint8_t)((v >> 4) | (v << 4));
    v = (uint8_t)(((v >> 2) & 0x33) | ((v << 2) & 0xCC));
    return (uint8_t)(((v >> 1) & 0x55) | ((v << 1) & 0xAA));
}

// The reset vector's high byte is E0-FF. In American cards the bits are in the other order.
static bool pceVector(const uint8_t *rom, bool *usa)
{
    *usa = rom[0x1FFF] < 0xE0;
    return (*usa ? pceSwap(rom[0x1FFF]) : rom[0x1FFF]) >= 0xE0;
}

bool NabuPce_Supported(const uint8_t *rom, uint32_t size)
{
    uint32_t head = size & 0x1FFF;
    bool     usa;

    if (head != 0 && head != 0x200)
        return false;
    size -= head;
    if (size < 0x2000 || size > NPCE_CARD_MAX || (size > 0x100000 && size != NPCE_CARD_MAX))
        return false;
    return pceVector(rom + head, &usa);
}

void NabuPce_Start(t_Z80CPU *cpu, uint8_t *rom, uint32_t size, uint8_t *work)
{
    static const uint8_t fresh[8] = { 'H', 'U', 'B', 'M', 0x00, 0x88, 0x10, 0x80 };     // Backup RAM, formatted.
    static const uint8_t usa[9] = { 0x29, 0x40, 0xF0, 0x0C, 0xA9, 0x90, 0x53, 0x04, 0x4C };
    uint32_t head = size & 0x1FFF;

    huCard    = rom + head;
    card8   = (size - head) / 0x2000;
    cardSf2 = size - head == NPCE_CARD_MAX;
    cardPop = card8 == 0x40 && memcmp(huCard + 0x1F26, "POPULOUS", 8) == 0;
    cardBank = 0;
    bool swapped;
    (void)pceVector(huCard, &swapped);
    if (swapped)
    {
        for (uint32_t i = 0; i < size - head; i++)
            huCard[i] = pceSwap(huCard[i]);
    }
    cardUsa = false;                                    // Does it look if it is in an American console?
    for (int i = 0; i < 0x1FF0 && !cardUsa; i++)
        cardUsa = memcmp(&huCard[i], usa, sizeof(usa)) == 0;
    memset(work, 0, 0x8000);
    cardRam = work;
    bram    = work + 0x8000;
    memset(bram, 0xFF, 0x2000);
    memset(bram, 0, 0x800);
    memcpy(bram, fresh, 8);

    memset(hRam, 0, sizeof(hRam));
    hNone = work + 0xA000;
    memset(hNone, 0xFF, 0x2000);
    memset(vram6, 0, sizeof(vram6));
    memset(sat, 0, sizeof(sat));
    memset(cPal, 0, sizeof(cPal));
    memset(picRgb, 0, sizeof(picRgb));
    memset(pch, 0, sizeof(pch));
    memset(sprRow, 0, sizeof(sprRow));
    memset(lineDone, 0, sizeof(lineDone));
    for (int i = 0; i < 256; i++)
    {
        px8[i] = 0;
        for (int k = 0; k < 8; k++)
        {
            if ((i >> (7 - k)) & 1)
                px8[i] |= 1u << (k * 4);
        }
    }
    vSel = vStat = 0;
    vMawr = vMarr = vVrr = vVwr = vCr = vRcr = vBxr = vByr = vMwr = vDcr = vSour = vDesr = vLenr = vDvssr = 0;
    vHsr = 0x0202;
    vHdr = 0x031F;
    vVpr = 0x0F02;
    vVdw = 0x00EF;
    vVcr = 0x0003;
    vSatDma = vDma = vVdDone = sprAny = false;
    vSatWait = 0;
    vState = VS_VCR;
    vToGo = 1;
    vRaster = 0;
    vByrNow = 0;
    cAt = 0;
    cCtl = 0;
    cNew = true;
    psgSel = psgBal = psgLfo = 0;
    psgDirty = true;
    padSel = padNo = 0;
    wideCut = wideKey = false;

    hA = hX = hY = hC = hD = hV = hN = hT = 0;
    hZ = 1;
    hI = 1;
    hS = 0xFF;
    hCyc = hLim = tmFrom = 0;
    hSlow = 2;
    hIrq = hIrqOff = hIrqNow = 0;
    hTimer = hTimerLoad = 1024;
    hTimerOn = false;
    hBuf = 0;
    for (int i = 0; i < 8; i++)
        mprSet(i, 0xFF);
    mprSet(1, 0xF8);
    mprSet(7, 0x00);
    hPC = (uint16_t)(rd8(0xFFFE) | (rd8(0xFFFF) << 8));
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    pceOn      = true;
    f18Restore = true;
    debugf("NabuPce: card %luK%s%s\r\n", (unsigned long)card8 * 8, cardUsa ? ", American" : "", cardSf2 ? ", banks" : cardPop ? ", RAM" : "");
}

void NabuPce_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    pceOn = false;
}
