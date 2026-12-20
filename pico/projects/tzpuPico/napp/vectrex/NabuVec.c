/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuVec.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart), the Parrot Cart
//                  contributors, Mathis Rosenhauer and others (LICENSE.parrot-vectrex)
// Description:     NABU PC - Vectrex, with any VDP and the AY
//
//                  The machine is the Parrot Cart's Vectrex plugin's (NabuVx.inl, Nabu6809.inl), and so is what
//                  draws its lines in a bitmap of 256 x 192. The VDP shows that in Graphics II; the bytes that
//                  differ are sent all the time, at the pace of a TMS9918, between steps of the 6809.
//                  Sound: the AY-3-8912's registers, the periods made longer: the NABU's AY has another clock.
//                  Samples, which its DAC makes, are volumes of channel C.
//                  Not here: the 3-D Imager, the light pen.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0, what is from the plugin BSD 3-Clause
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/vectrex): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuVec.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuVec.h"
#endif
#undef BRANCH
#include "NabuVx.inl"

#define VXCV_W      256
#define VXCV_H      192
#define VXCV_BYTES  6144
#define VXCV_PW     160             // This many pixels...
#define VXCV_XR     135             // ...are twice so many units, across,
#define VXCV_YR     165             // and the 192 lines twice these.
#define VXCV_TINTS  6

#define VEC_COLOURS 0x2000
#define VEC_NAMES   0x1800
#define VEC_SAT     0x1B00
#define VEC_STEPS   6               // A line's: a byte for the VDP after each.
#define VEC_LINES   262
#define VEC_BYTE_US 8               // A TMS9918's slowest.

static bool       vecOn;
static uint8_t    wantPat[VXCV_BYTES], wantCol[VXCV_BYTES];         // The picture to be.
static uint8_t    vramPat[VXCV_BYTES], vramCol[VXCV_BYTES];         // What the VDP has.
static bool       vecDirty;                                         // They may differ.
static uint8_t    vecTint;
static bool       vecTintKey;
static uint16_t   vecAt, vecRun;                                    // Where they are compared, the bytes to go of this run.
static bool       vecRunCol;
static uint8_t    vecHead[2], vecHeads;                             // The address, when it is not sent yet.
static uint32_t   vecShown, vecLate;                                // The picture drawn last, frames with another since.
static uint32_t   vecFrac;
static int        vecY;
static uint8_t    vecAy[16];
static bool       vecTalk;                                          // Channel C plays samples.
static int16_t    vecPcm[VX_SAMPLE_MAX];
#ifndef NABU_HOST
static uint64_t   vecByteAt, vecBase;
static uint32_t   vecBaseLine;
#endif

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
// The Vectrex's screen stands upright in the middle of the TV's: VXCV_PW
// pixels across for the +-VXCV_XR units the tube shows from side to side,
// all 192 lines for its +-VXCV_YR up and down. A vector's ends are in 1/64
// units from the middle, y up (vx.h).
#define PX(x) (128 + (((x) * (int32_t)(VXCV_PW * 65536 / (2 * VXCV_XR * VX_UNIT)) + 32768) >> 16))
#define PY(y) (96 - (((y) * (int32_t)(VXCV_H * 65536 / (2 * VXCV_YR * VX_UNIT)) + 32768) >> 16))

// The beam's brightness as one of four colours, brightest first, for each
// tint (an overlay's colour): a colour byte, the colour on black.
static const uint8_t vecTints[VXCV_TINTS][4] = {
    {0xF1, 0xE1, 0x51, 0x41},       // white: white, grey, light blue, dark blue
    {0x71, 0x51, 0x41, 0x41},       // blue: cyan, light blue, dark blue
    {0x31, 0x21, 0xC1, 0xC1},       // green
    {0xB1, 0xA1, 0xA1, 0x61},       // yellow
    {0x91, 0x81, 0x61, 0x61},       // red
    {0xD1, 0xD1, 0x41, 0x41},       // magenta
};
static inline int vecLevel(uint8_t z) { return z >= 192 ? 0 : z >= 128 ? 1 : z >= 64 ? 2 : 3; }

// the tube's own edges: what the beam draws past them isn't seen
#define X_MIN (128 - VXCV_PW / 2)
#define X_MAX (128 + VXCV_PW / 2 - 1)
static inline int vecOut(int x, int y) {
    return (x < X_MIN ? 1 : x > X_MAX ? 2 : 0) | (y < 0 ? 4 : y >= VXCV_H ? 8 : 0);
}

// A line, clipped to the tube's part of the screen (Cohen-Sutherland), then Bresenham's with the
// pixel's place in the bitmap kept as a byte address and a bit: a step across
// moves the bit, a step down the address (by 1 inside a cell, by 249 to the
// cell below). col 0: black and white, where the colour plane isn't looked at.
static inline __attribute__((always_inline)) void vecLine(int x0, int y0, int x1, int y1, uint8_t col) {
    int c0 = vecOut(x0, y0), c1 = vecOut(x1, y1);
    for (int i = 0; i < 8 && (c0 | c1); i++) {
        if (c0 & c1) return;
        int c = c0 ? c0 : c1, x, y;
        if (c & 8) { x = x0 + (x1 - x0) * (VXCV_H - 1 - y0) / (y1 - y0); y = VXCV_H - 1; }
        else if (c & 4) { x = x0 + (x1 - x0) * (0 - y0) / (y1 - y0); y = 0; }
        else if (c & 2) { y = y0 + (y1 - y0) * (X_MAX - x0) / (x1 - x0); x = X_MAX; }
        else { y = y0 + (y1 - y0) * (X_MIN - x0) / (x1 - x0); x = X_MIN; }
        if (c == c0) { x0 = x; y0 = y; c0 = vecOut(x0, y0); }
        else { x1 = x; y1 = y; c1 = vecOut(x1, y1); }
    }
    if (c0 | c1) return;
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx - dy;
    uint8_t *pat = wantPat + ((y0 >> 3) * 32 + (x0 >> 3)) * 8 + (y0 & 7);
    unsigned bit = 0x80u >> (x0 & 7);
    int n = dx > dy ? dx : dy, yin = y0 & 7;
    for (;; n--) {
        *pat |= (uint8_t)bit;
        if (col) pat[wantCol - wantPat] = col;
        if (!n) break;
        int e2 = 2 * err;
        if (e2 > -dy) {
            err -= dy;
            if (sx > 0) { bit >>= 1; if (!bit) { bit = 0x80; pat += 8; } }
            else { bit <<= 1; if (bit == 0x100) { bit = 1; pat -= 8; } }
        }
        if (e2 < dx) {
            err += dx;
            if (sy > 0) { if (++yin == 8) { yin = 0; pat += 249; } else pat++; }
            else { if (--yin < 0) { yin = 7; pat -= 249; } else pat--; }
        }
    }
}

// A run of pixels on one line, in a colour.
static void VX_HOT vecSpan(int x, int y, int w, uint8_t col) {
    if (y < 0 || y >= VXCV_H) return;
    for (; w > 0; w--, x++) {
        if (x < 0 || x >= VXCV_W) continue;
        unsigned a = (unsigned)(((y >> 3) * 32 + (x >> 3)) * 8 + (y & 7));
        wantPat[a] |= (uint8_t)(0x80 >> (x & 7));
        wantCol[a] = col;
    }
}

// Raster text (vx.h), a block at a time: its characters' rows a dot a pixel
// where the beam's own scale would put two dots in one, about the middle of
// where the beam drew it. Wider than that already, it is drawn at its size.
// (8.8 pixels throughout.)
static void VX_HOT vecText(const vx_text_t *t, int n) {
    int rows = 0, cols = 0, used = 0;
    const vx_text_t *r1 = NULL, *c1 = NULL;
    for (int i = 0; i < n; i++) {
        if (t[i].row >= rows) rows = t[i].row + 1;
        if (t[i].col >= cols) cols = t[i].col + 1;
        used |= t[i].bits;
        if (!r1 && t[i].row == 1) r1 = &t[i];
        if (!c1 && t[i].row == 0 && t[i].col == 1) c1 = &t[i];
    }
    if (!used) return;
    int lo = 0;
    while (!(used & 1 << lo)) lo++;
    int ncols = 8 - lo;                                     // the columns its characters use
    const int32_t ux = VXCV_PW * 256 / (2 * VXCV_XR), uy = VXCV_H * 256 / (2 * VXCV_YR);   // pixels a unit
    int32_t bit = t[0].pitch * ux / 1024;                   // a bit's width
    int32_t chr = c1 ? (c1->x - t[0].x) * ux / VX_UNIT : 9 * bit;
    int32_t row = r1 ? (t[0].y - r1->y) * uy / VX_UNIT : 256;
    int32_t left = 128 * 256 + t[0].x * ux / VX_UNIT, top = 96 * 256 - t[0].y * uy / VX_UNIT;
    int32_t mid_x = left + (cols * chr) / 2 - (chr - ncols * bit) / 2, mid_y = top + (rows - 1) * row / 2;
    if (bit < 256) bit = 256;
    if (chr < ncols * bit + 256) chr = ncols * bit + 256;
    if (row < 256) row = 256;
    int32_t w = (cols - 1) * chr + ncols * bit, h = (rows - 1) * row + 256;
    left = mid_x - w / 2;
    top = mid_y - h / 2 + 128;
    if (w <= VXCV_W * 256) {                                // all of it on the screen, if it can be
        if (left < 0) left = 0;
        if (left + w > VXCV_W * 256) left = VXCV_W * 256 - w;
    }
    if (top < 0) top = 0;
    if (top + h > VXCV_H * 256) top = VXCV_H * 256 - h;
    for (int i = 0; i < n; i++) {
        uint8_t col = vecTints[vecTint][vecLevel(t[i].z)];
        int y = (top + t[i].row * row) >> 8, y1 = (top + (t[i].row + 1) * row) >> 8;    // (large text: no gaps between its sweeps)
        int32_t x = left + t[i].col * chr;
        for (int b = 7; b >= lo; b--, x += bit) {
            if (!(t[i].bits & 1 << b)) continue;
            for (int yy = y; yy < y1; yy++) vecSpan((x + 128) >> 8, yy, ((x + bit + 128) >> 8) - ((x + 128) >> 8), col);
        }
    }
}

// The dimmest first: where two brightnesses meet in a cell of eight pixels,
// the brighter one's colour is the one that stays. Then the text.
static void VX_HOT vecPicture(const vx_vec_t *v, int n, const vx_text_t *t, int nt) {
    memset(wantPat, 0, sizeof(wantPat));
    unsigned levels = 0;
    for (int i = 0; i < n; i++)
        if (!v[i].text) levels |= 1u << vecLevel(v[i].z);
    for (int l = 3; l >= 0; l--) {
        if (!(levels & 1u << l)) continue;
        uint8_t col = vecTints[vecTint][l];
        const vx_vec_t *p = v;
        for (int i = 0; i < n; i++, p++)
            if (!p->text && vecLevel(p->z) == l) vecLine(PX(p->x0), PY(p->y0), PX(p->x1), PY(p->y1), col);
    }
    for (int i = 0; i < nt;) {
        int k = i + 1;
        while (k < nt && t[k].block == t[i].block) k++;
        vecText(t + i, k - i);
        i = k;
    }
    vecDirty = true;
}

// ---------------------------------------------------------------------------
// To the VDP
// ---------------------------------------------------------------------------
static inline uint8_t vecColWant(unsigned i)
{
    return wantPat[i] ? wantCol[i] : vramCol[i];        // Without pixels any will do.
}

static inline bool vecDiffers(unsigned i)
{
    return wantPat[i] != vramPat[i] || vecColWant(i) != vramCol[i];
}

// Finds the next byte that differs, or gives up for now.
static void VX_HOT vecFind(void)
{
    unsigned i = vecAt;

    for (int n = 0; n < 200; n++)
    {
        uint32_t w, v;
        memcpy(&w, &wantPat[i & ~3u], 4);
        memcpy(&v, &vramPat[i & ~3u], 4);
        if ((w | v) == 0)
        {
            i = (i & ~3u) + 4;
        }
        else if (vecDiffers(i))
        {
            vecRunCol = vecColWant(i) != vramCol[i];
            vecRun    = 1;
            for (unsigned k = i + 1, gap = 0; k < VXCV_BYTES && gap < 3 && k - i < 64; k++)
            {
                if (vecRunCol ? vecColWant(k) != vramCol[k] : wantPat[k] != vramPat[k])
                {
                    vecRun = (uint16_t)(k - i + 1);
                    gap    = 0;
                }
                else
                {
                    gap++;
                }
            }
            unsigned a = (vecRunCol ? VEC_COLOURS : 0) + i;
            vecHead[0] = (uint8_t)a;
            vecHead[1] = (uint8_t)((a >> 8) | 0x40);
            vecHeads   = 2;
            vecAt      = (uint16_t)i;
            return;
        }
        else
        {
            i++;
        }
        if (i >= VXCV_BYTES)
        {
            // It may have begun in the middle.
            vecAt    = 0;
            vecDirty = false;
            for (unsigned k = 0; k < VXCV_BYTES && !vecDirty; k++)
                vecDirty = vecDiffers(k);
            return;
        }
    }
    vecAt = (uint16_t)i;
}

// A byte, if there is one to send.
static void VX_HOT vecSend(t_Z80CPU *cpu)
{
    if (vecRun == 0)
    {
        if (!vecDirty)
            return;
        vecFind();
        if (vecRun == 0)
            return;
    }
#ifndef NABU_HOST
    uint64_t now;
    while ((now = time_us_64()) < vecByteAt)
        tight_loop_contents();
    vecByteAt = now + VEC_BYTE_US;
#endif
    if (vecHeads > 0)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, vecHead[0]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, vecHead[1]);
        vecHeads = 0;
        return;
    }
    uint8_t v;
    if (vecRunCol)
        v = vramCol[vecAt] = vecColWant(vecAt);
    else
        v = vramPat[vecAt] = wantPat[vecAt];
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, v);
    vecAt++;
    if (--vecRun == 0)
    {
        if (vecRunCol)                                  // Their pattern bytes.
            vecAt = (uint16_t)(vecAt > 64 ? vecAt - 64 : 0);
        else if (vecAt >= VXCV_BYTES)
            vecAt = 0;
    }
}

// ---------------------------------------------------------------------------
// Sound and controllers
// ---------------------------------------------------------------------------
static unsigned vecLonger(unsigned period, unsigned max)
{
    period = (period * 1222 + 512) >> 10;               // 1.7898 / 1.5 MHz.
    return period > max ? max : period;
}

static void VX_HOT vecSound(t_Z80CPU *cpu)
{
    uint16_t fresh = vxm.ay_new;

    if (vecTalk)
    {
        static const uint8_t edge[15] = { 1, 2, 4, 6, 8, 11, 16, 23, 33, 46, 65, 92, 130, 184, 220 };   // Between the levels.
        int s = (((int32_t)vxm.dac_level << 8) - vxm.dac_rest) >> 8, vol = 0;
        s = s < -128 ? 0 : s > 127 ? 255 : s + 128;
        while (vol < 15 && s >= edge[vol])
            vol++;
        NabuConsole_Psg(cpu, 10, (uint8_t)vol);
    }
    if (fresh == 0)
        return;
    vxm.ay_new = 0;
    for (int i = 0; i < 3; i++)
    {
        unsigned p = vecLonger((unsigned)(vxm.ay[i * 2] | ((vxm.ay[i * 2 + 1] & 15) << 8)), 4095);
        vecAy[i * 2]     = (uint8_t)p;
        vecAy[i * 2 + 1] = (uint8_t)(p >> 8);
        vecAy[8 + i]     = vxm.ay[8 + i] & 0x1F;
    }
    vecAy[6]  = (uint8_t)vecLonger(vxm.ay[6] & 0x1F, 31);
    vecAy[7]  = (uint8_t)((vxm.ay[7] & 0x3F) | 0x40 | (vecTalk ? 0x24 : 0));
    unsigned e = vecLonger((unsigned)(vxm.ay[11] | (vxm.ay[12] << 8)), 0xFFFF);
    vecAy[11] = (uint8_t)e;
    vecAy[12] = (uint8_t)(e >> 8);
    for (int r = 0; r < 13; r++)
    {
        if (r != 10 || !vecTalk)
            NabuConsole_Psg(cpu, (uint8_t)r, vecAy[r]);
    }
    if (fresh & 0x2000)
    {
        NabuConsole_PsgForget(13);                      // The shape starts again when it is written.
        NabuConsole_Psg(cpu, 13, vxm.ay[13] & 15);
    }
}

// The joystick's button is 4. B is 3. SELECT and START are 2 and 1.
static void VX_HOT vecPads(void)
{
    vx_inputs_t in;

    memset(&in, 0, sizeof(in));
    for (int i = 0; i < 2; i++)
    {
        uint8_t p = NabuConsole_NesPad(i);
        in.x[i] = (p & 0x80) ? 127 : (p & 0x40) ? -128 : 0;
        in.y[i] = (p & 0x10) ? 127 : (p & 0x20) ? -128 : 0;
        in.buttons |= (uint8_t)((((p & 1) << 3) | ((p & 2) << 1) | ((p & 4) >> 1) | ((p & 8) >> 3)) << (i * 4));
    }
    for (int i = 0; i < 4; i++)
    {
        if (NabuConsole_Digit(i + 1))
            in.buttons |= (uint8_t)(1 << i);
    }
    vx_inputs(&in);

    bool key = NabuConsole_Digit(0);
    if (key && !vecTintKey)
    {
        vecTint = (uint8_t)((vecTint + 1) % VXCV_TINTS);
        vecLate = 99;
    }
    vecTintKey = key;
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static void VX_HOT vecFrame(void)
{
    const vx_vec_t  *v;
    const vx_text_t *t;
    int      n, nt;
    bool     talk;
    uint32_t now = vx_picture(&v, &n);

    // A new one when the last is there, or every third frame.
    if (now != vecShown)
        vecLate++;
    if (vecLate > 0 && (!vecDirty || vecLate >= 3))
    {
        vx_text(&t, &nt);
        vecPicture(v, n, t, nt);
        vecLate  = 0;
        vecShown = now;
#ifdef NABU_HOST
        NabuHost_VecFrame(n, nt);
#endif
    }
    (void)vx_samples(vecPcm, VX_SAMPLE_MAX, &talk);
    if (talk != vecTalk)
    {
        vecTalk     = talk;
        vxm.ay_new |= 0x480;
    }
    vecPads();
}

void VX_HOT NabuVec_Line(t_Z80CPU *cpu)
{
    if (!vecOn)
        return;
    for (int i = 0; i < VEC_STEPS; i++)
    {
        vecFrac += VX_FRAME_CYCLES_Q8 * 256u / (VEC_LINES * VEC_STEPS);
        vx_run(vecFrac >> 16);
        vecFrac &= 0xFFFF;
        vecSend(cpu);
    }
    vecSound(cpu);
    if (++vecY == VEC_LINES)
    {
        vecY = 0;
        vecFrame();
    }
}

#ifndef NABU_HOST
void VX_HOT NabuVec_Run(t_Z80CPU *cpu)
{
    NabuVec_Line(cpu);
    vecBaseLine++;
    uint64_t now = time_us_64(), due = vecBase + vecBaseLine * 16688ull / VEC_LINES;
    if (now > due + 50000)                              // Too late to catch up.
    {
        vecBase     = now;
        vecBaseLine = 0;
    }
    while (time_us_64() < due)
        tight_loop_contents();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
bool NabuVec_IsSystem(const uint8_t *rom, uint32_t size)
{
    return size == VX_ROM_SIZE && rom[0x1FFE] >= 0xE0 && memcmp(rom, "g GCE", 5) != 0;
}

bool NabuVec_Supported(const uint8_t *rom, uint32_t size)
{
    return NabuVec_IsSystem(rom, size) || (size >= 64 && size <= VX_CART_MAX && memcmp(rom, "g GCE", 5) == 0);
}

// Graphics II with the names 0-255 three times, no sprites: on VRAM that is all zeros.
static void vecScreen(t_Z80CPU *cpu)
{
    static const uint8_t regs[8] = { 0x02, 0xC0, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)VEC_NAMES);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)((VEC_NAMES >> 8) | 0x40));
    for (int i = 0; i <= 768; i++)                      // The last: no sprites.
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, i == 768 ? 0xD0 : (uint8_t)i);
    for (int i = 0; i < 8; i++)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, regs[i]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | i));
    }
}

// The VDP again after something else had it (a plugin's menu; its VRAM cleared since): the picture is sent whole.
static void __attribute__((unused)) vecRedraw(t_Z80CPU *cpu)
{
    vecScreen(cpu);
    memset(vramPat, 0, sizeof(vramPat));
    memset(vramCol, 0, sizeof(vramCol));
    vecAt    = vecRun = 0;
    vecHeads = 0;
    vecDirty = true;
    vecLate  = 99;
}

void NabuVec_Start(t_Z80CPU *cpu, const uint8_t *bios, const uint8_t *rom, uint32_t size)
{
    bool     sys  = NabuVec_IsSystem(rom, size);
    uint32_t seed = (uint32_t)time_us_64();

    if (size > VX_CART_MAX)
        size = VX_CART_MAX;
    memcpy(vx_rom(), sys ? rom : bios, VX_ROM_SIZE);
    if (!sys)
        memcpy(vx_cart(), rom, size);
    vx_init(sys ? 0 : size, (uint16_t)(seed ^ (seed >> 16)));

    memset(wantPat, 0, sizeof(wantPat));
    memset(wantCol, 0, sizeof(wantCol));
    memset(vramPat, 0, sizeof(vramPat));
    memset(vramCol, 0, sizeof(vramCol));
    vecDirty = vecTintKey = vecTalk = false;
    vecTint  = 0;
    vecAt    = vecRun = 0;
    vecHeads = 0;
    vecShown = vecLate = vecFrac = 0;
    vecY     = 0;
    vxm.ay_new = 0xFFF;

    vecScreen(cpu);                                     // VRAM is all zeros.
#ifndef NABU_HOST
    vecByteAt   = 0;
    vecBase     = time_us_64();
    vecBaseLine = 0;
#endif
    vecOn = true;
    debugf("NabuVec: %s, %luK\r\n", sys ? "no cartridge" : "cartridge", (unsigned long)(size / 1024));
}

void NabuVec_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    vecOn = false;
}
