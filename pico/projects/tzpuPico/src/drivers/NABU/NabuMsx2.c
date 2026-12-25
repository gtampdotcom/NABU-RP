/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMsx2.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The MSX2's V9938 on an F18A, a PICO9918 or a TMS9918A (NabuMsx2Tms.inl)
//
//                  The V9938 the program sees is emulated here: 128K VRAM, all its screen modes, sprites,
//                  palette, commands and interrupts. It says it is a V9958 (an MSX2+'s), of which there is the
//                  horizontal scroll (registers 25-27: also over two pages, the 8 dots at the left masked).
//                  Not the V9958's YJK screens. Memory, keyboard and sound are NabuMSX.c's. A line is
//                  drawn as it starts, NabuPic.inl shows the picture.
//
//                  A pixel of the picture is a number of 256, what they are depends on the frame's modes:
//                    Screens 0-5    16 for each palette that is seen in the frame, up to 16 of them
//                    Screens 6, 7   512 dots: two of them, (left << 4) | right. NabuHi.inl shows them
//                    and 80 columns
//                    Screen 8       The byte
//                  It is the last frame's highest. A line of another kind is approximated.
//
//                  Commands take about as long as they should, a line's share is done as the line starts.
//
//                  Time: 228 clocks a line, 262 lines a frame, which is kept in step with the F18A's. Faster as
//                  menu.cfg says (msxspeed=1-4 or max, msxvdp=1,2,4,8 or instant; a file with [turbo] in its name:
//                  max and instant): more clocks a line, or at max as many as there is time for before the line
//                  is due. The VDP's commands get so many times a line's ticks, or are done as they are given.
//                  Every 5 s the log says how fast the Z80 went and how much of the time was left over.
//                  No 50 Hz, no light pen, no mouse at the VDP, no expansion RAM.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#ifndef NABU_HOST
#include "hardware/structs/xip_ctrl.h"
#include "hardware/structs/timer.h"
#include "hardware/pio.h"
#endif
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuMsx2.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuMsx2Disk.h"
#include "drivers/NABU/NabuMenu.h"

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#define PIC_BIG
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit).
#define PIC_MARGIN
#define PIC_SPRITES
#include "NabuPic.inl"
#include "NabuHi.inl"

#define M2_LINE_CYCLES  228
#define M2_LINE_TICKS   1368            // The V9938's own, at 21.48 MHz.
#define M2_VMASK        0x1FFFF

enum { G1 = 0, T1 = 1, MC = 2, G2 = 4, G3 = 8, T2 = 9, G4 = 12, G5 = 16, G6 = 20, G7 = 28 };    // M5 M4 M3 M2 M1.
enum { KIND_16, KIND_PAIR, KIND_BYTE };

static bool      m2On;
static uint8_t   vram[0x20000];
static uint8_t   vr[64];                // Registers.
static uint8_t   vs[10];                // Status.
static uint16_t  vPtr;
static uint8_t   vBuf, vLatch, vPalLatch;
static bool      vSecond, vPalSecond;
static bool      vFH;                   // Line interrupt.
static int       vTop;                  // The line that the display begins at.
static int       vHeight;               // 192 or 212.
static int       vY;                    // The line of the display, < 0 and >= vHeight outside.
static bool      vField;                // For flipping pages.
static int       vBlink;                // Frames left of the part,
static bool      vBlinkOn;              // the even page's or not.
static bool      vHR;

// Palette.
static uint16_t  vPal[16];              // 0RGB.
static bool      palNew, setUsed;
static int       palSet, kind, kindSeen;
static uint8_t   near332[16];           // Our colours among the 256.
static const uint8_t level3[8] = { 0, 2, 4, 6, 9, 11, 13, 15 };
// Screen 8's sprites: green, red, blue.
static const uint16_t g7Sprite[16] = {
    0x000, 0x002, 0x030, 0x032, 0x300, 0x302, 0x330, 0x332, 0x472, 0x007, 0x070, 0x077, 0x700, 0x707, 0x770, 0x777
};
static uint8_t   g7Colour[16];

// A line.
static uint8_t   out[256] __attribute__((aligned(4)));
static int       vPageAs = -1;         // m2Page()'s, for the other page of a scroll over two.
static uint8_t   sprLine[256] __attribute__((aligned(4)));   // 80 + a colour.
static uint8_t   sprVal[256];           // Its number in the picture.

// Commands.
static int       cSX, cSY, cDX, cDY, cNX, cNY, cASX, cADX, cANX, cTX, cTY, cLeftY, cTmpNX;
static uint8_t   cCol, cCmd, cArg, cOp;
static int       cTicks;
static int       cMode;                 // 0 G4, 1 G5, 2 G6, 3 G7.

#ifndef NABU_HOST
static int       cycLast, cycAcc;
#endif
static int       m2LineCyc = 228;       // The Z80's clocks a line: 228 times the speed; at max the last line's.
static uint8_t   m2Speed = 1, m2Vdp = 1;  // NabuMSX_Speed()'s: 0 is max, and at once.
static uint32_t  m2Poll;
static uint64_t  m2StatAt, m2StatCyc, m2StatIdle;       // The log's: since, clocks, microseconds waited.

// Where the time goes, for the log's second line: m2Prof(x) says what it was since the last one.
#ifndef NABU_HOST
enum { MP_Z80, MP_SOUND, MP_CMD, MP_DRAW, MP_PIC, MP_SYNC, MP_WAIT, MP_N };
static uint32_t  mpUs[MP_N], mpLast, mpOps, mpVdp, mpPics, mpWorst;
static inline void m2Prof(int what)
{
    uint32_t now = timer_hw->timerawl, d = now - mpLast;
    mpLast      = now;
    mpUs[what] += d;
    if (what == MP_PIC && d > mpWorst)
        mpWorst = d;
}
#else
#define m2Prof(what)    ((void)0)
#endif

// The palette after power on: red and blue, green.
static const uint8_t after[16]  = { 0x00, 0x00, 0x11, 0x33, 0x17, 0x27, 0x51, 0x27, 0x71, 0x73, 0x61, 0x64, 0x11, 0x65, 0x55, 0x77 };
static const uint8_t afterG[16] = { 0, 0, 6, 7, 1, 3, 1, 6, 1, 3, 6, 6, 4, 2, 5, 7 };

static inline int vMode(void)
{
    return ((vr[0] & 0x0E) << 1) | ((vr[1] & 0x10) >> 4) | ((vr[1] & 0x08) >> 2);
}

static inline bool planar(int mode)
{
    return (mode & 0x14) == 0x14;
}

// Screens 7 and 8 have every other byte in the upper 64K.
static inline uint32_t place(uint32_t a, bool pl)
{
    a &= M2_VMASK;
    return pl ? (a >> 1) | ((a & 1) << 16) : a;
}

static void __func_in_RAM(m2Int)(t_Z80CPU *cpu)
{
    bool want = ((vs[0] & 0x80) && (vr[1] & 0x20)) || (vFH && (vr[0] & 0x10));
    if (cpu->swIntAssert != want)
    {
        cpu->swIntAssert = want;
#ifndef NABU_HOST
        Z80_INLINE_INT(&cpu->_Z80, want);
#endif
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
static const uint8_t  cPpbShift[4] = { 1, 2, 1, 0 };
static const uint16_t cPpl[4]      = { 256, 512, 512, 256 };
static const uint16_t cBpl[4]      = { 128, 128, 256, 256 };
static const uint8_t  cMask[4]     = { 15, 3, 15, 255 };

static inline uint32_t cPlace(int x, int y)
{
    switch (cMode)
    {
        case 0:  return (((uint32_t)y << 7) | ((x & 255) >> 1)) & M2_VMASK;
        case 1:  return (((uint32_t)y << 7) | ((x & 511) >> 2)) & M2_VMASK;
        case 2:  return place(((uint32_t)y << 8) | ((x & 511) >> 1), true);
        default: return place(((uint32_t)y << 8) | (x & 255), true);
    }
}

static inline uint8_t cPoint(int x, int y)
{
    uint8_t v = vram[cPlace(x, y)];

    switch (cMode)
    {
        case 0:
        case 2:  return (x & 1) ? v & 15 : v >> 4;
        case 1:  return (v >> (6 - (x & 3) * 2)) & 3;
        default: return v;
    }
}

static void __func_in_RAM(cPset)(int x, int y, uint8_t c)
{
    uint8_t *p = &vram[cPlace(x, y)], mask = cMask[cMode], old, v;
    int      shift = cMode == 1 ? 6 - (x & 3) * 2 : cMode == 3 || (x & 1) ? 0 : 4;

    if ((cOp & 8) && c == 0)
        return;
    old = (uint8_t)((*p >> shift) & mask);
    switch (cOp & 7)
    {
        case 0:  v = c;                  break;
        case 1:  v = old & c;            break;
        case 2:  v = old | c;            break;
        case 3:  v = old ^ c;            break;
        case 4:  v = (uint8_t)~c;        break;
        default: return;
    }
    *p = (uint8_t)((*p & ~(mask << shift)) | ((v & mask) << shift));
}

static void __func_in_RAM(cDone)(void)
{
    cCmd   = 0;
    vs[2] &= 0x7E;
}

// The end of a line of dots. A command's height is counted in a register.
static inline bool cNextRow(bool source)
{
    cDY += cTY;
    if (source)
        cSY += cTY;
    cNY--;
    cADX = cDX;
    cASX = cSX;
    cANX = cTmpNX;
    return --cLeftY == 0;
}

static int cClip(int x, int n, int limit)
{
    if (x >= limit)
        return 1;
    if (n == 0)
        n = limit;
    int room = (cArg & 4) ? x + 1 : limit - x;
    return n < room ? n : room;
}

static int cClip2(int sx, int dx, int n, int limit)
{
    if (sx >= limit || dx >= limit)
        return 1;
    if (n == 0)
        n = limit;
    int room = (cArg & 4) ? (sx < dx ? sx : dx) + 1 : limit - (sx > dx ? sx : dx);
    return n < room ? n : room;
}

static void cRegs(void)
{
    cSX = vr[32] | ((vr[33] & 1) << 8);
    cSY = vr[34] | ((vr[35] & 3) << 8);
    cDX = vr[36] | ((vr[37] & 1) << 8);
    cDY = vr[38] | ((vr[39] & 3) << 8);
    cNX = vr[40] | ((vr[41] & 3) << 8);
    cNY = vr[42] | ((vr[43] & 3) << 8);
}

// Those that the next command finds changed.
static void __func_in_RAM(cRegsBack)(void)
{
    vr[34] = (uint8_t)cSY;
    vr[35] = (uint8_t)((cSY >> 8) & 3);
    vr[38] = (uint8_t)cDY;
    vr[39] = (uint8_t)((cDY >> 8) & 3);
    vr[42] = (uint8_t)cNY;
    vr[43] = (uint8_t)((cNY >> 8) & 3);
}

// A byte or dot from the CPU.
static void __func_in_RAM(cFromCpu)(void)
{
    if ((cCmd & 0xF0) == 0xF0)
        vram[cPlace(cADX, cDY)] = cCol;
    else
        cPset(cADX, cDY, cCol & cMask[cMode]);
    cADX += cTX;
    if (--cANX == 0 && cNextRow(false))
        cDone();
    cRegsBack();
}

// One to the CPU.
static void __func_in_RAM(cToCpu)(void)
{
    if (cANX == 0)                                      // All of them are read.
    {
        cDone();
        return;
    }
    cCol = cPoint(cASX, cSY);
    cASX += cTX;
    if (--cANX == 0)
    {
        cSY += cTY;
        cNY--;
        cASX = cSX;
        cANX = --cLeftY == 0 ? 0 : cTmpNX;
        cRegsBack();
    }
}

static void cRun(int ticks);

#include "NabuMsx2V99.inl"

static void __func_in_RAM(cStart)(uint8_t data)
{
    int mode = vMode(), op = data >> 4, ppl, bpl, shift;

    vs[2] &= 0x7E;
    cCmd = 0;
    if (mode != G4 && mode != G5 && mode != G6 && mode != G7)
        return;
    cMode = mode == G4 ? 0 : mode == G5 ? 1 : mode == G6 ? 2 : 3;
    ppl   = cPpl[cMode];
    bpl   = cBpl[cMode];
    shift = cPpbShift[cMode];
    cRegs();
    cCol  = vr[44];
    cArg  = vr[45];
    cOp   = data & 15;
    cTX   = (cArg & 4) ? -1 : 1;
    cTY   = (cArg & 8) ? -1 : 1;
    cADX  = cDX;
    cASX  = cSX;
    cTicks = 0;
    switch (op)
    {
        case 0x4:                                       // POINT
            cCol = cPoint(cSX, cSY);
            return;
        case 0x5:                                       // PSET
            cPset(cDX, cDY, cCol & cMask[cMode]);
            return;
        case 0x6:                                       // SRCH
            break;
        case 0x7:                                       // LINE
            cASX = ((cNX - 1) & 1023) >> 1;
            cANX = 0;
            break;
        case 0x8:                                       // LMMV
        case 0xB:                                       // LMMC
            cTmpNX = cClip(cDX, cNX, ppl);
            break;
        case 0x9:                                       // LMMM
            cTmpNX = cClip2(cSX, cDX, cNX, ppl);
            break;
        case 0xA:                                       // LMCM
            cTmpNX = cClip(cSX, cNX, ppl);
            break;
        case 0xC:                                       // HMMV
        case 0xF:                                       // HMMC
            cTmpNX = cClip(cDX >> shift, cNX >> shift, bpl);
            break;
        case 0xD:                                       // HMMM
            cTmpNX = cClip2(cSX >> shift, cDX >> shift, cNX >> shift, bpl);
            break;
        case 0xE:                                       // YMMM
            cTmpNX = cClip(cDX >> shift, 0, bpl);
            break;
        default:                                        // STOP
            return;
    }
    if (op >= 0xC)
        cTX *= 1 << shift;
    if (op >= 0x8)
    {
        bool both = op == 0x9 || op == 0xD || op == 0xE;
        cLeftY = cNY == 0 ? 1024 : cNY;
        if (cArg & 8)
        {
            int y = op == 0xA ? cSY : both && cSY < cDY ? cSY : cDY;
            if (y + 1 < cLeftY)
                cLeftY = y + 1;
        }
        cANX = cTmpNX;
    }
    cCmd   = data;
    vs[2] |= 1;
    if (op == 0xF || op == 0xB)
    {
        vs[2] |= 0x80;
        cFromCpu();                                     // The first is there.
    }
    else if (op == 0xA)
    {
        vs[2] |= 0x80;
        cToCpu();
    }
    else if (m2Vdp == 0)                                // At once: all of it now.
        cRun(1 << 28);
}

// What fits in the time.
static void __func_in_RAM(cRun)(int ticks)
{
    uint8_t col = cCol & cMask[cMode];

    if (cCmd == 0)
        return;
    cTicks += ticks;
    switch (cCmd >> 4)
    {
        case 0x6:
            while (cTicks > 0)
            {
                cTicks -= 88;
                if ((cPoint(cASX, cSY) == col) != ((cArg & 2) != 0))
                {
                    vs[2] |= 0x10;
                    cDone();
                    break;
                }
                cASX += cTX;
                if (cASX & cPpl[cMode])
                {
                    vs[2] &= 0xEF;
                    cDone();
                    break;
                }
            }
            vs[8] = (uint8_t)cASX;
            vs[9] = (uint8_t)(0xFE | ((cASX >> 8) & 1));
            return;
        case 0x7:
            while (cTicks > 0)
            {
                cTicks -= 88;
                cPset(cADX, cDY, col);
                if (cArg & 1)
                    cDY += cTY;
                else
                    cADX += cTX;
                if (cANX++ == cNX || (cADX & cPpl[cMode]) || cDY < 0)
                {
                    cDone();
                    break;
                }
                if (cASX < cNY)
                {
                    cASX += cNX;
                    if (cArg & 1)
                        cADX += cTX;
                    else
                        cDY += cTY;
                    cTicks -= 32;
                }
                cASX = (cASX - cNY) & 1023;
                if ((cADX & cPpl[cMode]) || cDY < 0)
                {
                    cDone();
                    break;
                }
            }
            break;
        case 0x8:
            while (cTicks > 0)
            {
                cTicks -= 96;
                cPset(cADX, cDY, col);
                cADX += cTX;
                if (--cANX == 0)
                {
                    cTicks -= 64;
                    if (cNextRow(false))
                    {
                        cDone();
                        break;
                    }
                }
            }
            break;
        case 0x9:
            while (cTicks > 0)
            {
                cTicks -= 120;
                cPset(cADX, cDY, cPoint(cASX, cSY));
                cADX += cTX;
                cASX += cTX;
                if (--cANX == 0)
                {
                    cTicks -= 64;
                    if (cNextRow(true))
                    {
                        cDone();
                        break;
                    }
                }
            }
            break;
        case 0xC:
            while (cTicks > 0)
            {
                cTicks -= 48;
                vram[cPlace(cADX, cDY)] = cCol;
                cADX += cTX;
                if (--cANX == 0)
                {
                    cTicks -= 56;
                    if (cNextRow(false))
                    {
                        cDone();
                        break;
                    }
                }
            }
            break;
        case 0xD:
            while (cTicks > 0)
            {
                cTicks -= 88;
                vram[cPlace(cADX, cDY)] = vram[cPlace(cASX, cSY)];
                cADX += cTX;
                cASX += cTX;
                if (--cANX == 0)
                {
                    cTicks -= 64;
                    if (cNextRow(true))
                    {
                        cDone();
                        break;
                    }
                }
            }
            break;
        case 0xE:
            while (cTicks > 0)
            {
                cTicks -= 64;
                vram[cPlace(cADX, cDY)] = vram[cPlace(cADX, cSY)];
                cADX += cTX;
                if (--cANX == 0 && cNextRow(true))
                {
                    cDone();
                    break;
                }
            }
            break;
        default:                                        // The CPU's.
            cTicks = 0;
            return;
    }
    cRegsBack();
}

// ---------------------------------------------------------------------------
// Ports
// ---------------------------------------------------------------------------
static void __func_in_RAM(m2Reg)(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
    if (r >= 47 || r == 24 || (r > 27 && r < 32))
        return;
    vr[r] = data;
    if (cdOn)
        cdRegister(cpu, r, data);
    switch (r)
    {
        case 0:
        case 1:
            m2Int(cpu);
            break;
        case 13:
            vBlinkOn = (data >> 4) != 0;
            vBlink   = (data >> 4) * 10;
            break;
        case 14:
            vr[14] &= 7;
            break;
        case 16:
            vPalSecond = false;
            break;
        case 44:
            if ((cCmd & 0xF0) == 0xF0 || (cCmd & 0xF0) == 0xB0)
            {
                cCol = data;
                cFromCpu();
            }
            break;
        case 46:
            cStart(data);
            break;
    }
}

static void __func_in_RAM(m2Next)(void)
{
    vPtr = (vPtr + 1) & 0x3FFF;
    if (vPtr == 0 && vMode() >= G3)
        vr[14] = (vr[14] + 1) & 7;
}

static inline uint32_t m2Addr(void)
{
    return place(((uint32_t)vr[14] << 14) | vPtr, planar(vMode()));
}

static uint8_t __func_in_RAM(m2Status)(t_Z80CPU *cpu)
{
    uint8_t n = vr[15] & 15, v = n < 10 ? vs[n] : 0xFF;

    switch (n)
    {
        case 0:
            vs[0] &= 0x1F;
            m2Int(cpu);
            break;
        case 1:
            v = (uint8_t)((vFH ? 1 : 0) | 2 << 1);     // ID 2: a V9958, by whomever the picture is (cdFall).
            if (vr[0] & 0x10)
            {
                vFH = false;
                m2Int(cpu);
            }
            break;
        case 2:
            if (cdOn && cdBusy && cCmd == 0 && cdWorking(cpu))
                v |= 1;
            v = (uint8_t)((v & 0x91) | 0x0C | (vField ? 2 : 0) | (vY < 0 || vY >= vHeight ? 0x40 : 0));
#ifdef NABU_HOST
            vHR = !vHR;                                 // Where in the line it is is not known.
#else
            vHR = cycAcc >= m2LineCyc * 170 / 228;
#endif
            if (vHR)
                v |= 0x20;
            break;
        case 5:
            vs[3] = vs[5] = 0;
            vs[4] = 0xFE;
            vs[6] = 0xFC;
            break;
        case 7:
            v = cCol;
            if ((cCmd & 0xF0) == 0xA0)
                cToCpu();
            break;
    }
    return v;
}

uint8_t __func_in_RAM(NabuMsx2_VDP)(t_Z80CPU *cpu, bool read, uint8_t port, uint8_t data)
{
    uint8_t v;

#ifndef NABU_HOST
    mpVdp++;
#endif
    if (read)
    {
        if (port > 1)
            return 0xFF;
        vSecond = false;
        if (port == 1)
            return m2Status(cpu);
        v = vBuf;
        vBuf = vram[m2Addr()];
        m2Next();
        return v;
    }
    switch (port)
    {
        case 0:
            vSecond = false;
            vram[m2Addr()] = vBuf = data;
            if (cdOn)
                cdVram(cpu, ((uint32_t)vr[14] << 14) | vPtr, data);
            m2Next();
            break;
        case 1:
            if (!vSecond)
            {
                vSecond = true;
                vLatch  = data;
                break;
            }
            vSecond = false;
            if (data & 0x80)
            {
                if ((data & 0x40) == 0)
                    m2Reg(cpu, data & 0x3F, vLatch);
                break;
            }
            vPtr = (uint16_t)(((data & 0x3F) << 8) | vLatch);
            if ((data & 0x40) == 0)
            {
                vBuf = vram[m2Addr()];
                m2Next();
            }
            break;
        case 2:
            if (!vPalSecond)
            {
                vPalSecond = true;
                vPalLatch  = data;
                break;
            }
            vPalSecond = false;
            vPal[vr[16] & 15] = (uint16_t)((level3[(vPalLatch >> 4) & 7] << 8) | (level3[data & 7] << 4) | level3[vPalLatch & 7]);
            vr[16] = (vr[16] + 1) & 15;
            palNew = cdPal = true;
            break;
        default:
            v = vr[17];
            if ((v & 0x3F) != 17)
                m2Reg(cpu, v & 0x3F, data);
            if ((v & 0x80) == 0)
                vr[17] = (uint8_t)((v + 1) & 0x3F);
            break;
    }
    return 0xFF;
}

// ---------------------------------------------------------------------------
// Sprites
// ---------------------------------------------------------------------------
typedef struct { uint8_t attr, num, sy; int x; uint32_t pattern; } t_Sprite;    // Leftmost dot: bit 31.

static t_Sprite  sprVis[8];             // Those of the line that are drawn: sprFirst to sprN - 1.
static int       sprN, sprFirst, sprSize;

static uint32_t __func_in_RAM(sprPattern)(uint32_t base, int name, int row, bool big, bool zoom, bool pl)
{
    uint32_t p;

    if (zoom)
        row >>= 1;
    if (big)
        name &= 0xFC;
    p = (uint32_t)vram[place(base + (uint32_t)name * 8 + row, pl)] << 24;
    if (big)
        p |= (uint32_t)vram[place(base + (uint32_t)name * 8 + row + 16, pl)] << 16;
    if (zoom)
    {
        uint32_t z = 0;
        for (int i = 0; i < 16; i++)
        {
            if ((p >> (31 - i)) & 1)
                z |= 3u << (30 - i * 2);
        }
        p = z;
    }
    return p;
}

// Returns if there are any.
static bool __func_in_RAM(sprDraw)(int y, int mode)
{
    t_Sprite *s = sprVis;
    bool     two = mode >= G3, pl = planar(mode), big = vr[1] & 2, zoom = vr[1] & 1, clear = !(vr[8] & 0x20);
    int      size = (big ? 16 : 8) << (zoom ? 1 : 0), n = 0, limit = two ? 8 : 4, end = two ? 216 : 208;
    uint32_t base = ((uint32_t)(vr[11] & 3) << 15) | ((uint32_t)vr[5] << 7), patterns = (uint32_t)(vr[6] & 0x3F) << 11, colours = 0;
    int      line = (y + vr[23]) & 255, i;

    if (mode == T1 || mode == T2 || (vr[8] & 2))
        return false;
    if (two)
    {
        colours = base & 0x1FC00;
        base    = colours | 0x200;
    }
    for (i = 0; i < 32; i++)
    {
        uint32_t a  = base + (uint32_t)i * 4;
        int      sy = vram[place(a, pl)];
        if (sy == end)
            break;
        int row = (line - sy - 1) & 255;
        if (row >= size)
            continue;
        if (n == limit)
        {
            if (!(vs[0] & 0x40))
                vs[0] = (uint8_t)((vs[0] & 0xA0) | 0x40 | i);
            break;
        }
        uint8_t attr = two ? vram[place(colours + (uint32_t)i * 16 + (uint32_t)(zoom ? row >> 1 : row), pl)] : vram[place(a + 3, pl)] & 0x8F;
        s[n].x       = vram[place(a + 1, pl)] - ((attr & 0x80) ? 32 : 0);
        s[n].attr    = attr;
        s[n].num     = (uint8_t)i;
        s[n].sy      = (uint8_t)sy;
        s[n].pattern = sprPattern(patterns, vram[place(a + 2, pl)], row, big, zoom, pl);
        n++;
    }
    if (!(vs[0] & 0x40))
        vs[0] = (uint8_t)((vs[0] & 0xE0) | (i > 31 ? 31 : i));
    sprN = sprFirst = 0;
    sprSize = size;
    if (n == 0)
        return false;

    // Two that touch.
    if (!(vs[0] & 0x20))
    {
        for (int b = 1; b < n; b++)
        {
            if (two && (s[b].attr & 0x60))
                continue;
            for (int a = 0; a < b; a++)
            {
                if (two && (s[a].attr & 0x60))
                    continue;
                int d = s[a].x - s[b].x;
                if (d >= 32 || d <= -32)
                    continue;
                uint32_t both = d >= 0 ? s[a].pattern & (s[b].pattern << d) : s[b].pattern & (s[a].pattern << -d);
                int      x0   = d >= 0 ? s[a].x : s[b].x;
                while (both != 0)                       // The leftmost that is not outside.
                {
                    int at = __builtin_clz(both), x = x0 + at;
                    if (x >= 0 && x < 256)
                    {
                        vs[0] |= 0x20;
                        vs[3] = (uint8_t)(x + 12);
                        vs[4] = (uint8_t)(0xFE | ((x + 12) >> 8));
                        vs[5] = (uint8_t)(y + 8);
                        vs[6] = (uint8_t)(0xFC | (((y + 8) >> 8) & 3));
                        break;
                    }
                    both &= ~(0x80000000u >> at);
                }
            }
        }
    }

    memset(sprLine, 0, sizeof(sprLine));
    int first = 0;
    if (two)
    {
        while (first < n && (s[first].attr & 0x40))     // Nothing that they could be merged with.
            first++;
        if (first == n)
            return false;
    }
    sprN     = n;
    sprFirst = first;
    for (i = n - 1; i >= first; i--)
    {
        uint8_t  c = s[i].attr & 15;
        int      x = s[i].x;                            // -32 to 255.
        uint32_t p = s[i].pattern;
        if (c == 0 && clear)
            continue;
        if (x < 0)                                      // What is outside, off.
            p = x <= -32 ? 0 : p & (0xFFFFFFFFu >> -x);
        else if (x > 224)
            p &= 0xFFFFFFFFu << (x - 224);
        for (uint32_t q = p; q != 0;)
        {
            int at = __builtin_clz(q);
            q &= ~(0x80000000u >> at);
            sprLine[x + at] = 0x80 | c;
        }
        for (int j = i + 1; two && j < n && (s[j].attr & 0x40); j++)    // Those merged with it: their dots on its.
        {
            int d = s[j].x - x;
            if (d >= 32 || d <= -32)
                continue;
            for (uint32_t q = p & (d >= 0 ? s[j].pattern >> d : s[j].pattern << -d); q != 0;)
            {
                int at = __builtin_clz(q);
                q &= ~(0x80000000u >> at);
                sprLine[x + at] |= s[j].attr & 15;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Lines
// ---------------------------------------------------------------------------
static uint32_t __func_in_RAM(m2Page)(bool planarMode)
{
    uint32_t page = (vr[2] >> 5) & (planarMode ? 1 : 3);

    if (vPageAs >= 0)
        return (uint32_t)vPageAs;

    // Odd pages alternate with the even ones: blinking, or a field each.
    if ((page & 1) && (vBlinkOn || ((vr[9] & 4) && !vField)))
        page &= ~1u;
    return page;
}

static void __func_in_RAM(drawTiles)(int y, int mode, const uint8_t *lut)
{
    uint32_t names = (uint32_t)(vr[2] & 0x7F) << 10, pat = (uint32_t)(vr[4] & 0x3F) << 11, col = ((uint32_t)(vr[10] & 7) << 14) | ((uint32_t)vr[3] << 6);
    uint8_t *to = out;
    int      row = y & 7;

    for (int x = 0; x < 32; x++)
    {
        uint32_t name = vram[(names + (uint32_t)(y >> 3) * 32 + x) & M2_VMASK];
        uint8_t  p, c;
        if (mode == MC)
        {
            c = vram[(pat + name * 8 + ((y >> 2) & 7)) & M2_VMASK];
            p = 0xF0;
        }
        else if (mode == G1)
        {
            p = vram[(pat + name * 8 + row) & M2_VMASK];
            c = vram[(col + (name >> 3)) & M2_VMASK];
        }
        else
        {
            uint32_t at = ((uint32_t)(y >> 6) << 11) + name * 8 + row;
            p = vram[((pat & 0x1E000) | (at & (((uint32_t)(vr[4] & 3) << 11) | 0x7FF))) & M2_VMASK];
            c = vram[((col & 0x1E000) | (at & (((uint32_t)(vr[3] & 0x7F) << 6) | 0x3F))) & M2_VMASK];
        }
        uint8_t fg = lut[c >> 4], bg = lut[c & 15];
        for (int i = 0; i < 8; i++, p <<= 1)
            *to++ = (p & 0x80) ? fg : bg;
    }
}

// Register 23 scrolls only what is in the characters.
static void __func_in_RAM(drawText)(int y, int row, const uint8_t *lut)
{
    uint32_t names = ((uint32_t)(vr[2] & 0x7F) << 10) | 0x3FF, pat = (uint32_t)(vr[4] & 0x3F) << 11;
    uint8_t  fg = lut[vr[7] >> 4], bg = lut[vr[7] & 15], *to = out + 9;

    memset(out, bg, sizeof(out));
    for (int x = 0; x < 40; x++)
    {
        uint8_t p = vram[(pat + vram[names & (0x1F000 | ((0xC00 + (uint32_t)(y >> 3) * 40 + x) & 0xFFF))] * 8 + row) & M2_VMASK];
        for (int i = 0; i < 6; i++, p <<= 1)
            *to++ = (p & 0x80) ? fg : bg;
    }
}

static void __func_in_RAM(drawText80)(int y, int row, const uint8_t *lut)
{
    uint32_t names = (uint32_t)(vr[2] & 0x7C) << 10, pat = (uint32_t)(vr[4] & 0x3F) << 11, col = ((uint32_t)(vr[10] & 7) << 14) | ((uint32_t)(vr[3] & 0xF8) << 6);
    uint8_t  fg = lut[vr[7] >> 4], bg = lut[vr[7] & 15], fg2 = lut[vr[12] >> 4], bg2 = lut[vr[12] & 15], *to = out + 9;

    memset(out, bg * 0x11, sizeof(out));
    for (int x = 0; x < 80; x++)
    {
        uint32_t at = (uint32_t)(y >> 3) * 80 + x;
        uint8_t  p  = vram[(pat + vram[(names + at) & M2_VMASK] * 8 + row) & M2_VMASK];
        bool     b  = vBlinkOn && (vram[(col + (at >> 3)) & M2_VMASK] & (0x80 >> (at & 7)));
        uint8_t  f  = b ? fg2 : fg, g = b ? bg2 : bg;
        for (int i = 0; i < 3; i++, p <<= 2)
            *to++ = (uint8_t)((((p & 0x80) ? f : g) << 4) | ((p & 0x40) ? f : g));
    }
}

// from, to (multiples of 4): the dots that are needed. Screen 5 draws only these.
static uint8_t __func_in_RAM(m2Draw)(int y, int mode, const uint8_t *lut, int from, int to)
{
    int            line = (y + vr[23]) & 255, row = line & (((vr[2] & 31) << 3) | 7);
    const uint8_t *p;

    switch (mode)
    {
        case G1:
        case G2:
        case G3:
        case MC:
            drawTiles(line, mode, lut);
            return KIND_16;
        case T1:
            drawText(y, line & 7, lut);
            return KIND_16;
        case T2:
            drawText80(y, line & 7, lut);
            return KIND_PAIR;
        case G4:
            p = &vram[(m2Page(false) << 15) | ((uint32_t)row << 7)];
            p += from >> 1;
            for (int x = from; x < to; x += 4, p += 2)          // Four dots at a time, the left one the lowest byte.
            {
                uint32_t v = p[0] | ((uint32_t)p[1] << 16);
                v = ((v >> 4) & 0x000F000F) | ((v & 0x000F000F) << 8);
                if (lut[0] != 0)                                // Colour 0 is the border's.
                    v += (0x01010101 - (((v + 0x0F0F0F0F) >> 4) & 0x01010101)) * lut[0];
                memcpy(out + x, &v, 4);
            }
            return KIND_16;
        case G5:
        {
            bool    clear = !(vr[8] & 0x20);
            uint8_t a[4] = { clear ? (vr[7] >> 2) & 3 : 0, 1, 2, 3 }, b[4] = { clear ? vr[7] & 3 : 0, 1, 2, 3 };
            p = &vram[(m2Page(false) << 15) | ((uint32_t)row << 7)];
            for (int x = 0; x < 256; p++)
            {
                out[x++] = (uint8_t)((a[*p >> 6] << 4) | b[(*p >> 4) & 3]);
                out[x++] = (uint8_t)((a[(*p >> 2) & 3] << 4) | b[*p & 3]);
            }
            return KIND_PAIR;
        }
        case G6:
            p = &vram[(m2Page(true) << 15) | ((uint32_t)row << 7)];
            for (int x = 0; x < 256; p++)
            {
                out[x++] = (uint8_t)((lut[*p >> 4] << 4) | lut[*p & 15]);
                out[x++] = (uint8_t)((lut[p[0x10000] >> 4] << 4) | lut[p[0x10000] & 15]);
            }
            return KIND_PAIR;
        case G7:
            p = &vram[(m2Page(true) << 15) | ((uint32_t)row << 7)];
            for (int x = 0; x < 256; p++)
            {
                out[x++] = *p;
                out[x++] = p[0x10000];
            }
            return KIND_BYTE;
        default:
            memset(out, lut[0], sizeof(out));
            return KIND_16;
    }
}

// The palette's numbers as they are now.
static void __func_in_RAM(m2Colours)(void)
{
    if (kind == KIND_16 && palNew)
    {
        if (setUsed && palSet < 15)
            palSet++;
        for (int i = 0; i < 16; i++)
        {
            if (picRgb[palSet * 16 + i] != vPal[i])
            {
                picRgb[palSet * 16 + i] = vPal[i];
                picRgbNew = true;
            }
        }
    }
    else if (kind == KIND_PAIR && palNew)
    {
        for (int i = 0; i < 256; i++)
        {
            uint16_t a = vPal[i >> 4], b = vPal[i & 15];
            uint16_t v = (uint16_t)((((a >> 8) + (b >> 8) + 1) >> 1 << 8) | ((((a >> 4) & 15) + ((b >> 4) & 15) + 1) >> 1 << 4) | (((a & 15) + (b & 15) + 1) >> 1));
            if (picRgb[i] != v)
            {
                picRgb[i] = v;
                picRgbNew = true;
            }
        }
    }
    else if (palNew)
    {
        for (int i = 0; i < 16; i++)
            near332[i] = (uint8_t)(((vPal[i] >> 5 & 7) << 5) | ((vPal[i] >> 9 & 7) << 2) | (vPal[i] >> 2 & 3));
    }
    setUsed = true;
    palNew  = false;
}

static void m2Kind(int k)
{
    kind = k;
    for (int i = 0; i < 256; i++)
        picRgb[i] = k == KIND_BYTE ? (uint16_t)((level3[(i >> 2) & 7] << 8) | (level3[i >> 5] << 4) | level3[(i & 3) == 3 ? 7 : (i & 3) * 2]) : 0;
    picRgbNew = true;
}

// A number of a line of kind k as the frame's.
static inline uint8_t m2Num(uint8_t v, int k)
{
    if (kind == k)
        return k == KIND_16 ? (uint8_t)(v | (palSet << 4)) : v;
    if (kind == KIND_PAIR)
        return k == KIND_16 ? (uint8_t)(v * 0x11) : 0;
    if (kind == KIND_BYTE)
        return near332[k == KIND_PAIR ? v >> 4 : v & 15];
    return (uint8_t)((palSet << 4) | (k == KIND_PAIR ? v >> 4 : 0));
}

// The line at picY. y: of the display. Sprites are not drawn into it but kept apart (NabuPic.inl).
static void __func_in_RAM(m2Show)(int y)
{
    bool     spr = false;
    int      mode = vMode(), shift = ((vr[18] & 15) ^ 7) - 7;
    bool     show = y >= 0 && y < vHeight && (vr[1] & 0x40);
    uint8_t  lut[16], *to = picBuf[picY], border;
    int      k = mode == G7 ? KIND_BYTE : mode == G5 || mode == G6 || mode == T2 ? KIND_PAIR : KIND_16;

    m2Colours();
    for (int i = 0; i < 16; i++)
        lut[i] = (uint8_t)i;
    if (!(vr[8] & 0x20))
        lut[0] = vr[7] & 15;
    border = mode == G7 ? vr[7] : mode == G5 ? (uint8_t)(((vr[7] & 0x0C) << 2) | (vr[7] & 3)) : k == KIND_PAIR ? (uint8_t)((vr[7] & 15) * 0x11) : vr[7] & 15;
    picLine[picY].on = show;
    picLine[picY].hs = (uint8_t)-shift;
    picLine[picY].v  = (int16_t)(y + vr[23]);
    if (show)
    {
        if (k > kindSeen)
            kindSeen = k;
        // The V9958's horizontal scroll: to the left by 8 dots for each of register 26, to the right by
        // register 27's. Over two pages (SP2), the even one and then the odd one; else round the one.
        int  hs = (((vr[26] & 0x3F) << 3) - (vr[27] & 7)) & 511, off = hs & 255;
        bool sp2 = (vr[25] & 1) && mode >= G4;
        if (mode == T1 || mode == T2 || (off == 0 && !sp2))
            k = m2Draw(y, mode, lut, 0, 256);
        else
        {
            static uint8_t part[256] __attribute__((aligned(4)));
            int at = -1;                                // SP2: the page at the left, then the other. Only what is seen.
            if (sp2)
                at = vPageAs = (int)((m2Page(mode == G6 || mode == G7) & ~1u) | (uint32_t)(hs >> 8));
            k = m2Draw(y, mode, lut, sp2 ? off & ~3 : 0, 256);
            if (off != 0)
            {
                memcpy(part, out + off, (size_t)(256 - off));
                if (sp2)
                {
                    vPageAs = at ^ 1;
                    m2Draw(y, mode, lut, 0, (off + 3) & ~3);
                }
                memcpy(part + 256 - off, out, (size_t)off);
                memcpy(out, part, 256);
            }
            vPageAs = -1;
            picLine[picY].hs = (uint8_t)(picLine[picY].hs + hs);   // What scrolls stays the same tiles.
        }
        spr = sprDraw(y, mode);
        if (vr[25] & 2)
        {
            if (picMaskCan && shift == 0 && (picMaskN == 0 || (picMaskTop + picMaskN == picY && picMaskN < PIC_MASK_LINES)))
            {
                if (picMaskN++ == 0)
                    picMaskTop = (uint8_t)picY;
            }
            else
                memset(out, border, 8);
        }
    }
    else
    {
        memset(out, border, sizeof(out));
        shift = 0;
    }

    // To the frame's numbers.
    if (kind == KIND_16 && k == KIND_16)
    {
        uint32_t set = (uint32_t)palSet * 0x10101010u, v;
        border |= (uint8_t)(palSet << 4);
        for (int i = 0; palSet != 0 && i < 256; i += 4)
        {
            memcpy(&v, out + i, 4);
            v |= set;
            memcpy(out + i, &v, 4);
        }
    }
    else if (kind != k)
    {
        for (int x = -1; x < 256; x++)
        {
            uint8_t *p = x < 0 ? &border : &out[x], v = *p;
            if (kind == KIND_PAIR)
                v = k == KIND_16 ? (uint8_t)(v * 0x11) : 0;
            else if (kind == KIND_BYTE)
                v = near332[k == KIND_PAIR ? v >> 4 : v & 15];
            else
                v = (uint8_t)((palSet << 4) | (k == KIND_PAIR ? v >> 4 : 0));
            *p = v;
        }
    }
    if (shift > 0)
    {
        memset(to, border, shift);
        memcpy(to + shift, out, 256 - shift);
    }
    else
    {
        memcpy(to, out - shift, 256 + shift);
        memset(to + 256 + shift, border, -shift);
    }
    picSprLine(picY);
    if (spr)
    {
        for (int x = (vr[25] & 2) * 4; x < 256; x++)    // A V9958's mask of the left 8 dots is over the sprites too.
        {
            if ((x & 3) == 0 && (*(const uint32_t *)(const void *)&sprLine[x] & 0x80808080u) == 0)
            {
                x += 3;                                 // None in these four.
                continue;
            }
            uint8_t s = sprLine[x];
            int     at = x + shift;
            if (!(s & 0x80) || at < 0 || at > 255)
                continue;
            uint8_t v = mode == G7 ? g7Colour[s & 15] : mode == G5 ? (uint8_t)(((s & 0x0C) << 2) | (s & 3)) : k == KIND_PAIR ? (uint8_t)((s & 15) * 0x11) : s & 15;
            picSprPut(picY, at, m2Num(v, k));
        }
        for (int i = sprFirst; i < sprN; i++)
            picSprBox(picY, sprVis[i].x + shift, sprSize, (uint32_t)sprVis[i].num | ((uint32_t)sprVis[i].sy << 8) | ((uint32_t)(sprVis[i].x & 0x1FF) << 16));
    }
    if (picY == PIC_LINES - 1)
        picBorder = border;
}

#include "NabuMsx2Tms.inl"
// ---------------------------------------------------------------------------
// The MSX's menu: TV/NABU (NabuMSX.c gives it the keys), an MSX1's too. Its FM sound (at the next start), an MSX2's
// speeds (all saved in menu.cfg: NabuMenu_SetMsx), the SELECT key that TV/NABU was before, Back, Quit; and the
// controls. In 40-column text mode on any VDP. FM sound changes the next game's (a MoonSound and MSX-MUSIC's ROM are
// there from the start).
//   MSX2: the picture is sent again after it. On the RP2350 the Z80 waits in NabuMsx2_Run while it is there; in
//   the PC build a line is a step of it.
//   MSX1: the game has the VDP itself: its VRAM (in picBuf, which only an MSX2 has a use for), registers and
//   address are kept and put back. On the RP2350 the Z80 waits in NabuMSX_Idle; in the PC build it reads JR $
//   where it is (NabuMsx2_MenuHold), the NABU's interrupts off, and MAME's ticks step the menu.
// In flash: SRAM is full.
// ---------------------------------------------------------------------------
#ifdef NABU_HOST                                        // The DLL has no debugf here (picoz80msx2.c): the tests read these.
void NabuHost_Log(const char *text);
#define m2Log(t)        NabuHost_Log(t)
#else
#define m2Log(t)        debugf("%s\r\n", t)
#endif
volatile bool        NabuMsx2_MenuOn;                   // Asked for or there.
static volatile bool m2Menu, m2MenuAsk;
static uint8_t       m2MenuQ[16], m2MenuIn, m2MenuOut, m2MenuSel, m2MenuN, m2MenuIds[9];
static bool          m2MenuNew;
static uint8_t       m2ShotWas;                         // NabuMenu_ShotState()'s, as the menu shows it.
static uint16_t      m2CardOff;                         // Bytes that the card had otherwise than sent.
static int           m2HoldPc = -1;
// An MSX2 frozen with its picture on the screen, to be gone on with picture by picture: 0 not, 1 it waits, more: after that
// many pictures less one. And vField as it was at the last one.
static uint8_t       m2Step;
static bool          m2StepF;
static uint8_t       m1Reg[8], m1First;
static uint16_t      m1Addr;
static bool          m1Read, m1Second;
_Static_assert(sizeof(picBuf) >= 0x4000, "picBuf is too small for an MSX1's VRAM");
#define m1Vram          ((uint8_t *)(void *)picBuf)

enum { M2I_Z80, M2I_VDP, M2I_PIC, M2I_FM, M2I_SELECT, M2I_BACK, M2I_SHOT, M2I_STEP, M2I_QUIT };

// Joystick 1 in the menu: its directions the arrows, its button GO, a Master System pad's button 2 ESC. Followed all the
// time, so that what is held when the menu comes up is no press.
static uint8_t m2JoySel, m2JoyWas;
static uint8_t m2MenuJoy(uint8_t b)
{
    static const uint8_t keys[5] = { 0xE1, 0xE3, 0xE0, 0xE2, '\r' };   // Left, down, right, up, fire.
    if (b == 0x84)
        return 0x1B;
    if (b >= 0x80 && b < 0x84)
        m2JoySel = b & 3;
    else if (b >= 0xA0 && b < 0xC0 && m2JoySel == 0)
    {
        uint8_t on = (uint8_t)(b & 0x1F & ~m2JoyWas);
        m2JoyWas = b & 0x1F;
        for (int i = 4; i >= 0; i--)
            if ((on >> i) & 1)
                return keys[i];
    }
    return b;
}

bool __attribute__((noinline)) NabuMsx2_MenuKey(uint8_t b)
{
    uint8_t joy = m2MenuJoy(b);
    if (m2Step != 0 && !m2Menu && b >= 0x80 && b < 0xC0)
        return false;                                   // Frozen: the joysticks stay the game's, held from picture to picture.
    if (m2Menu || m2MenuAsk)
    {
        b = joy;
        if ((b >= 0xE0 && b < 0xF0) || b < 0x80)        // Presses, not releases.
            if ((uint8_t)(m2MenuIn - m2MenuOut) < sizeof(m2MenuQ))
                m2MenuQ[m2MenuIn++ % sizeof(m2MenuQ)] = b;
        return true;
    }
    if (b == 0xEA)
    {
        m2HoldPc        = -1;
        m2MenuAsk       = true;
        NabuMsx2_MenuOn = true;
        return true;
    }
    return false;
}

#ifdef NABU_HOST
// An MSX1's Z80 while the menu is there (picoz80fw_mem_r): JR $ where it is, then what it was doing. -1: memory's.
int NabuMsx2_MenuHold(uint16_t a)
{
    if (!NabuMsx2_MenuOn || m2On)
        return -1;
    if (m2HoldPc < 0)
        m2HoldPc = a;                                   // The next opcode's.
    return a == (uint16_t)m2HoldPc ? 0x18 : a == (uint16_t)(m2HoldPc + 1) ? 0xFE : -1;
}
#endif

static const uint8_t m2Speeds[2][5] = { { 1, 2, 3, 4, 0 }, { 1, 2, 4, 8, 0 } };     // As the menu's were.

static void m2MenuReg(t_Z80CPU *cpu, uint8_t r, uint8_t v)
{
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, v);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | r));
}

static void m2MenuAt(t_Z80CPU *cpu, uint16_t a)
{
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)a);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (a >> 8)));
}

#include "NabuTxtPic.inl"
static bool m2MenuPic;                                  // A TMS9918A: Graphics II, for the colours.

// A byte to a TMS9918A that shows Graphics II: it takes one each 8 us.
static void m2MenuByte(t_Z80CPU *cpu, uint8_t v)
{
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, v);
#ifndef NABU_HOST
    busy_wait_us_32(8);
#endif
}

// Rows in the colours of the boot menu's: a title, one of the list (its value from column 25 green), the one chosen,
// a line of help (its keys cyan), a grey one.
enum { M2R_TITLE, M2R_ITEM, M2R_SEL, M2R_HELP, M2R_GREY };
static void m2MenuRow(t_Z80CPU *cpu, int row, const char *text, int kind)
{
    uint8_t ch[40], at[40];
    if (kind == M2R_HELP)
    {
        txpKeys(text, at, 40);
        if (strncmp(text, " Controls:", 10) == 0)      // A heading, as the plugins' menus have it.
            memset(at, TXP_TITLE, 10);
    }
    else
        memset(at, kind == M2R_TITLE ? TXP_TITLE : kind == M2R_SEL ? TXP_SELECT : kind == M2R_GREY ? TXP_GREY : TXP_NORMAL, 40);
    if (kind == M2R_ITEM && strlen(text) > 25 && text[24] == ' ')
        memset(at + 25, TXP_VALUE, 15);
    for (int c = 0; c < 40; c++)
    {
        char k = *text != '\0' ? *text++ : ' ';
        ch[c]  = (uint8_t)((k >= 0x20 && k < 0x7F ? k : ' ') | (kind == M2R_SEL ? 0x80 : 0));
    }
    if (m2MenuPic)
    {
        uint8_t pat[256], col[32];
        txpRow(NabuMenu_Font(), ch, at, pat, col);
        m2MenuAt(cpu, (uint16_t)(row * 256));
        for (int i = 0; i < 256; i++)
            m2MenuByte(cpu, pat[i]);
        m2MenuAt(cpu, (uint16_t)(0x2000 + row * 256));
        for (int i = 0; i < 256; i++)
            m2MenuByte(cpu, col[i >> 3]);
#ifndef NABU_HOST
        return;
#endif
    }
    m2MenuAt(cpu, (uint16_t)((m2MenuPic ? 0x1C00 : 0x1800) + row * 40));    // The picture's: for the tests (mame/test.py).
    for (int c = 0; c < 40; c++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, ch[c]);
    if (m2MenuPic)
        return;
    m2MenuAt(cpu, (uint16_t)(0x2000 + row * 40));
    for (int c = 0; c < 40; c++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, at[c]);
}

// An MSX1's VDP as the game had it: kept (in), or back (out).
static void m1Vdp(t_Z80CPU *cpu, bool in)
{
    (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
    if (in)
    {
        for (int r = 0; r < 8; r++)
            m1Reg[r] = NabuPC_VDPReg(r);
        NabuPC_VDPState(&m1Addr, &m1Read, &m1Second, &m1First);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0);
        for (int i = 0; i < 0x4000; i++)
            m1Vram[i] = NabuPC_VDP(cpu, true, NABU_IO_VDP_DATA, 0);
        return;
    }
    m2MenuReg(cpu, 1, (uint8_t)(m1Reg[1] & ~0x60));     // Off, no interrupt, meanwhile.
    m2MenuAt(cpu, 0);
    for (int i = 0; i < 0x4000; i++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, m1Vram[i]);
    for (uint8_t r = 0; r < 8; r++)
        m2MenuReg(cpu, r, m1Reg[r]);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)m1Addr);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)((m1Addr >> 8) | (m1Read ? 0 : 0x40)));
    if (m1Second)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, m1First);
}

// The TMS9918A's colours.
static const uint16_t tmsRgb[16] = { 0x000, 0x000, 0x2C3, 0x5D6, 0x54F, 0x76F, 0xD54, 0x4EF, 0xF54, 0xF76, 0xDC3, 0xED6, 0x2B2, 0xC5C, 0xCCC, 0xFFF };

// Text mode as the menu's: its font at 0800h, the names at 1800h. An F18A's or PICO9918's own registers as at power on.
static void m2MenuScreen(t_Z80CPU *cpu)
{
    if (!m2On)
        m1Vdp(cpu, true);
    else if (cdOn)
    {
        cdLeave(cpu, false);
        cdOn  = false;                                  // At Quit the program goes on for a moment.
        cdHad = true;
    }
    (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
    m2MenuReg(cpu, 1, 0x80);                            // Off meanwhile.
    m2MenuPic = m2On ? tmOn : !NabuF18A_Present(cpu);
    if (!m2MenuPic)
    {
        m2MenuReg(cpu, 57, 0x1C);
        m2MenuReg(cpu, 57, 0x1C);
        m2MenuReg(cpu, 50, 0x02);                       // Each position its colours, at 2000h.
        m2MenuReg(cpu, 56, 0);                          // A PICO9918's GPU stopped.
        m2MenuReg(cpu, 49, 0);
        m2MenuReg(cpu, 31, 0);
        for (uint8_t r = 24; r <= 29; r++)
            m2MenuReg(cpu, r, 0);
        m2MenuReg(cpu, 51, 32);
        m2MenuReg(cpu, 15, 0);
        m2MenuReg(cpu, 47, 0xC0);
        for (int i = 0; i < 16; i++)
        {
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, (uint8_t)(tmsRgb[i] >> 8));
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, (uint8_t)tmsRgb[i]);
        }
        m2MenuReg(cpu, 47, 0);
    }
    // No sprites at 3F00h: an F18A or PICO9918 shows them in text mode too (and 1B00h is under the text).
    static const uint8_t regs[2][8] = { { 0x00, 0x90, 0x06, 0x80, 0x01, 0x7E, 0x07, 0xF1 }, { 0x02, 0x80, 0x06, 0xFF, 0x03, 0x7E, 0x07, 0xF1 } };
    for (uint8_t r = 0; r < 8; r++)
        if (r != 1)
            m2MenuReg(cpu, r, regs[m2MenuPic][r]);
    if (m2MenuPic)
    {
        m2MenuAt(cpu, 0);
        for (int i = 0; i < 0x1800; i++)
            m2MenuByte(cpu, 0);
        for (int i = 0; i < 768; i++)                   // The names, 1800h.
            m2MenuByte(cpu, (uint8_t)i);
        m2MenuAt(cpu, 0x2000);
        for (int i = 0; i < 0x1800; i++)
            m2MenuByte(cpu, TXP_NORMAL);
    }
    else
    {
        m2MenuAt(cpu, 0x0800);
        const uint8_t *font = NabuMenu_Font();
        for (int i = 0; i < 2048; i++)
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, font[i]);
        m2MenuAt(cpu, 0x1800);
        for (int i = 0; i < 960; i++)
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, ' ');
        m2MenuAt(cpu, 0x2000);
        for (int i = 0; i < 960; i++)
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, TXP_NORMAL);
    }
    m2MenuAt(cpu, 0x3F00);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, 0xD0);
    m2MenuAt(cpu, 0x3FFE);                              // 'M' and the columns, for the tests (mame/test.py).
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, m2MenuPic ? 'G' : 'M');
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, 40);
    static const char *const help[] = {
        " Controls: the NABU's keys are the MSX's",
        " Arrows: the cursor keys",
        " YES, NO: joystick 1's buttons A, B",
        " >>>: F2   <<<: STOP",
        " PAUSE: F1   SYM: F3",
        " Joysticks 1, 2: the MSX's",
        " SELECT: in this menu",
        " TV/NABU: this menu (keys, joystick 1)",
    };
    m2MenuN = 0;
    if (m2On)
    {
        m2MenuIds[m2MenuN++] = M2I_Z80;
        m2MenuIds[m2MenuN++] = M2I_VDP;
        if (cdHave)
            m2MenuIds[m2MenuN++] = M2I_PIC;
    }
    m2MenuIds[m2MenuN++] = M2I_FM;
    m2MenuIds[m2MenuN++] = M2I_SELECT;
    m2MenuIds[m2MenuN++] = M2I_BACK;
    m2MenuSel = (uint8_t)(m2MenuN - 1);                 // Back.
    m2MenuIds[m2MenuN++] = M2I_SHOT;
    if (m2On)
        m2MenuIds[m2MenuN++] = M2I_STEP;
    m2MenuIds[m2MenuN++] = M2I_QUIT;
    m2ShotWas = NMENU_SHOT_NONE;
    m2MenuRow(cpu, 1, m2On ? " MSX2: help and settings" : " MSX: help and settings", M2R_TITLE);
    for (int i = 0; i < 8; i++)
        m2MenuRow(cpu, 13 + i, help[i], M2R_HELP);
    if (m2On)
        m2MenuRow(cpu, 21, " Frozen: >: next picture   ESC: go on", M2R_HELP);
    m2MenuRow(cpu, 22, " Arrows: choose, change   ESC: back", M2R_GREY);
    m2MenuReg(cpu, 1, m2MenuPic ? 0xC0 : 0xD0);
}

static void m2MenuItems(t_Z80CPU *cpu)
{
    char text[40];
    for (int i = 0; i < m2MenuN; i++)
    {
        switch (m2MenuIds[i])
        {
            case M2I_Z80:
                snprintf(text, sizeof(text), m2Speed == 0 ? "  Z80 speed (saved)      max" : "  Z80 speed (saved)      x%u", m2Speed);
                break;
            case M2I_VDP:
                snprintf(text, sizeof(text), m2Vdp == 0 ? "  VDP commands (saved)   instant" : "  VDP commands (saved)   x%u", m2Vdp);
                break;
            case M2I_PIC:
                snprintf(text, sizeof(text), "  Picture by (saved)     %s", cdWant ? "PICO9918" : "NABU-RP");
                break;
            case M2I_FM:
                snprintf(text, sizeof(text), "  FM sound (saved)       %s%s", NabuMSX_Moon(true) ? "on" : "off",
                         NabuMSX_Moon(true) != NabuMSX_Moon(false) ? ", next game" : "");
                break;
            case M2I_SELECT:
                snprintf(text, sizeof(text), "  Press SELECT");
                break;
            case M2I_BACK:
                snprintf(text, sizeof(text), m2On ? "  Back to the MSX2" : "  Back to the MSX");
                break;
            case M2I_SHOT:
            {
                int no;
                (void)NabuMenu_ShotState(cpu, &no);
                if (m2ShotWas == NMENU_SHOT_OK)
                    snprintf(text, sizeof(text), "  Screenshot %d saved in shots", no);
                else
                    snprintf(text, sizeof(text), m2ShotWas == NMENU_SHOT_NONE ? "  Save a screenshot" : m2ShotWas == NMENU_SHOT_BUSY ? "  Saving a screenshot..." :
                             "  Screenshot not saved: no SD card?");
                break;
            }
            case M2I_STEP:
                snprintf(text, sizeof(text), "  Freeze the game");
                break;
            default:
                snprintf(text, sizeof(text), "  Quit to the menu");
                break;
        }
        m2MenuRow(cpu, 3 + i, text, i == m2MenuSel ? M2R_SEL : M2R_ITEM);
    }
}

// A setting one on (up) or back, now and in menu.cfg.
static void m2MenuChange(int id, bool up)
{
    char text[48];
    if (id == M2I_PIC)
    {
        cdWant = !cdWant;
        NabuMSX_SetCard(cdWant);
        NabuMenu_SetMsx(NabuMSX_Moon(true), NabuMSX_Speed(false), NabuMSX_Speed(true));
        m2Log(cdWant ? "NabuMsx2: menu: picture by the PICO9918" : "NabuMsx2: menu: picture by the picoZ80");
        return;
    }
    if (id == M2I_FM)
    {
        NabuMSX_SetMoon(!NabuMSX_Moon(true));
        snprintf(text, sizeof(text), "NabuMsx2: menu: FM sound %s", NabuMSX_Moon(true) ? "on" : "off");
    }
    else
    {
        bool    vdp = id == M2I_VDP;
        uint8_t v   = vdp ? m2Vdp : m2Speed;
        int     i   = 0;
        while (i < 4 && m2Speeds[vdp][i] != v)
            i++;
        v = m2Speeds[vdp][up ? (i + 1) % 5 : (i + 4) % 5];
        if (vdp)
            m2Vdp = v;
        else
        {
            m2Speed   = v;
            m2LineCyc = 228 * (v == 0 ? 4 : v);
        }
        NabuMSX_SetSpeed(m2Speed, m2Vdp);
        snprintf(text, sizeof(text), "NabuMsx2: menu: Z80 %u, VDP %u", m2Speed, m2Vdp);
    }
    NabuMenu_SetMsx(NabuMSX_Moon(true), m2On ? m2Speed : NabuMSX_Speed(false), m2On ? m2Vdp : NabuMSX_Speed(true));
    m2Log(text);
}

// After a wait: the line due now, none to catch up on (as tmPace has it).
static void __attribute__((noinline)) m2MenuTime(t_Z80CPU *cpu)
{
#ifndef NABU_HOST
    int from = picY - picFlagY;
    picBase = time_us_64() - (uint32_t)((from < 0 ? from + PIC_TV_LINES : from) * PIC_FRAME_US / PIC_TV_LINES);
    cycAcc  = 0;
    cycLast = (int)cpu->_Z80.cycles;
#else
    (void)cpu;
#endif
}

// Out of it: the picture again (0 back, 1 SELECT too), or the NABU's menu (2).
static void m2MenuClose(t_Z80CPU *cpu, int how)
{
    m2Menu = m2MenuAsk = false;
    NabuMSX_KeysUp();
    NabuMSX_Quiet(cpu, false, !m2On);
    m2MenuReg(cpu, 1, 0x80);                            // Off, and one pair of colours again.
    if (!m2MenuPic)
        m2MenuReg(cpu, 50, 0);
    if (how == 2)
    {
        m2Log("NabuMsx2: menu: quit");
        NabuMsx2_MenuOn = false;
        NabuMenu_Return(cpu);
        return;
    }
    m2Log(how == 1 ? "NabuMsx2: menu: SELECT" : "NabuMsx2: menu: back");
    if (!m2On)
        m1Vdp(cpu, false);
    else
    {
        bool had = cdHad;
        cdHad    = false;
        cdOn     = cdWant;
        picFlagY = cdOn ? 216 : 240;
#ifndef NABU_HOST
        picShift = 0;
        cdPhased = false;                               // To be measured again.
        cdPhaseFor = 0;
#endif
        (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
        m2MenuReg(cpu, 1, 0x80);
        m2MenuAt(cpu, 0);
        for (int i = 0; i < 0x4000 && !cdOn; i++)
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, 0);
        if (cdOn)
            cdEnter(cpu, had ? 0x4000 : sizeof(vram));
        else if (tmOn)
            tmRedraw(cpu);
        else
        {
            bool hi = hiOn;
            hiOn = false;
            picRedraw(cpu);
            if (hi)
                hiEnter(cpu);                           // Its first dot (hiX) as it was: hiShow() would start at 0.
        }
        m2MenuTime(cpu);
    }
    if (how == 1)
        NabuMSX_Tap(0x76);                              // SELECT: row 7, bit 6.
    NabuMsx2_MenuOn = false;
}

// The picture made again from the VRAM and the registers as they are: one that the card drew, or an MSX1's.
static void m2ShotDraw(void)
{
    uint8_t  was[sizeof(vs)];
    int      y = picY, mode = vMode();
    memcpy(was, vs, sizeof(was));
    m2Kind(mode == G7 ? KIND_BYTE : mode == G5 || mode == G6 || mode == T2 ? KIND_PAIR : KIND_16);
    palSet  = 0;
    setUsed = false;
    palNew  = true;
    picMaskN   = 0;
    picMaskCan = false;
    for (picY = 0; picY < PIC_LINES; picY++)
        m2Show(picY - vTop);
    picY = y;
    memcpy(vs, was, sizeof(was));
}

static uint8_t *m2ShotLe(uint8_t *p, uint32_t v, int n)
{
    for (; n > 0; n--, v >>= 8)
        *p++ = (uint8_t)v;
    return p;
}

// A screenshot: the picture as it was when the menu came up, the whole of a frame (NabuMsx2_Line waits for its last
// line). 256x240, or 512x480 where a line has 512 dots. After it, for whom it may help: what the card was sent.
static void __attribute__((noinline)) m2Shot(t_Z80CPU *cpu)
{
    uint8_t *b = NabuMenu_ShotBuf(cpu), *p = b;

    if (!m2On)                                          // The MSX2's memory is free: the game's VRAM is in picBuf.
    {
        memcpy(vram, m1Vram, 0x4000);
        memset(vr, 0, sizeof(vr));
        memcpy(vr, m1Reg, 8);
        memset(vs, 0, sizeof(vs));
        memcpy(vPal, tmsRgb, sizeof(vPal));
        vHeight = 192;
        vTop    = 24;
        m2ShotDraw();
    }
    else if (cdHad)
        m2ShotDraw();
    for (int i = 0; i < picMaskN; i++)
        memset(picBuf[picMaskTop + i], picBorder, 8);
    picSprFlatten();

    bool     pair = kind == KIND_PAIR;
    uint32_t w = pair ? 512 : 256, h = pair ? 480 : 240, size = 1078 + w * h;
    *p++ = 'B';
    *p++ = 'M';
    p = m2ShotLe(p, size, 4);
    p = m2ShotLe(p, 0, 4);
    p = m2ShotLe(p, 1078, 4);
    p = m2ShotLe(p, 40, 4);
    p = m2ShotLe(p, w, 4);
    p = m2ShotLe(p, h, 4);
    p = m2ShotLe(p, 1 | (8 << 16), 4);
    p = m2ShotLe(p, 0, 4);
    p = m2ShotLe(p, w * h, 4);
    p = m2ShotLe(p, 2835, 4);
    p = m2ShotLe(p, 2835, 4);
    p = m2ShotLe(p, 256, 4);
    p = m2ShotLe(p, 0, 4);
    for (int i = 0; i < 256; i++)
    {
        uint16_t c = pair ? vPal[i & 15] : picRgb[i];
        p = m2ShotLe(p, (uint32_t)((c & 15) * 0x11 | ((c >> 4) & 15) * 0x1100 | ((c >> 8) & 15) * 0x110000), 4);
    }
    for (int y = (int)h - 1; y >= 0; y--, p += w)       // From the bottom.
    {
        const uint8_t *from = picBuf[pair ? y / 2 : y];
        if (!pair)
            memcpy(p, from, w);
        else
            for (int x = 0; x < 256; x++)
            {
                p[x * 2]     = from[x] >> 4;
                p[x * 2 + 1] = from[x] & 15;
            }
    }
    if (!m2On)
        memcpy(m1Vram, vram, 0x4000);
    else
    {
        memcpy(p, "NABUVDP1", 8);
        p = m2ShotLe(p + 8, (uint32_t)(tmOn | (cdHad << 1) | (hiOn << 2) | (picBig << 3)) | ((uint32_t)m2CardOff << 16), 4);
        memcpy(p, vr, sizeof(vr));
        memcpy(p += sizeof(vr), vPal, sizeof(vPal));
        memcpy(p += sizeof(vPal), physPal, sizeof(physPal));
        memcpy(p += sizeof(physPal), phys, 0x4000);
        p += 0x4000;
    }
    m2Log("NabuMsx2: menu: screenshot");
    NabuMenu_ShotSave(cpu, (uint32_t)(p - b));
}

// For the log: what the card has that differs from what it was sent, and puts right again as it goes on (picHeal). Read
// when the menu comes up, before its screen: 0.1 s.
static void __attribute__((noinline)) m2CardCheck(t_Z80CPU *cpu)
{
    char text[80];
    int  first = -1, last = 0, n = 0;
    (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0);
    for (int i = 0; i < 0x4000; i++)
    {
        if (NabuPC_VDP(cpu, true, NABU_IO_VDP_DATA, 0) == phys[i])
            continue;
        if (n++ == 0)
            first = i;
        last = i;
    }
    m2CardOff = (uint16_t)n;
    if (n == 0)
        snprintf(text, sizeof(text), "NabuMsx2: the card has what it was sent");
    else
        snprintf(text, sizeof(text), "NabuMsx2: the card differs from what it was sent: %d bytes, %04X-%04X", n, first, last);
    m2Log(text);
}

// Its keys: false when it is closed.
static bool m2MenuStep(t_Z80CPU *cpu)
{
    if (m2MenuNew)
    {
        m2MenuNew = false;
        m2MenuItems(cpu);
    }
    if (m2ShotWas != NMENU_SHOT_NONE)
    {
        int     no;
        uint8_t now = (uint8_t)NabuMenu_ShotState(cpu, &no);
        if (now != m2ShotWas)
        {
            m2ShotWas = now;
            m2MenuItems(cpu);
        }
        if (now == NMENU_SHOT_BUSY)                     // Keys wait.
            return true;
    }
    while (m2MenuIn != m2MenuOut)
    {
        uint8_t b  = m2MenuQ[m2MenuOut++ % sizeof(m2MenuQ)];
        int     id = m2MenuIds[m2MenuSel];
        if (b == 0x1B || b == 0xEA)
        {
            m2MenuClose(cpu, 0);
            return false;
        }
        if (b == 0xE2 || b == 0xE3)                     // Up, down.
            m2MenuSel = (uint8_t)((m2MenuSel + (b == 0xE2 ? m2MenuN - 1 : 1)) % m2MenuN);
        else if ((b == 0xE0 || b == 0xE1) && id <= M2I_FM)
            m2MenuChange(id, b == 0xE0);
        else if (b == '\r' || b == 0xE7 || b == ' ')   // GO, YES, the space bar.
        {
            if (id <= M2I_FM)
                m2MenuChange(id, true);
            else if (id == M2I_SHOT)
            {
                m2ShotWas = NMENU_SHOT_BUSY;
                m2MenuItems(cpu);
                m2Shot(cpu);
                return true;
            }
            else if (id == M2I_STEP)
            {
                m2MenuClose(cpu, 0);
                m2Log("NabuMsx2: frozen");
                m2Step          = 4;                    // The whole picture is there again by then.
                m2StepF         = vField;
                m2MenuIn        = m2MenuOut = 0;
                m2MenuAsk       = true;                 // m2MenuDo at each picture's end.
                NabuMsx2_MenuOn = true;
                return false;
            }
            else
            {
                m2MenuClose(cpu, id == M2I_SELECT ? 1 : id == M2I_BACK ? 0 : 2);
                return false;
            }
        }
        else
            continue;
        m2MenuItems(cpu);
    }
    return true;
}

static void m2Picture(t_Z80CPU *cpu);

// What is queued, in the next blank: at once it is seen changing.
static void m2FrozenOut(t_Z80CPU *cpu)
{
#ifndef NABU_HOST
    for (uint64_t until = time_us_64() + 40000; f18QLen != 0 && time_us_64() < until; )
        (void)picCommit(cpu);
#endif
    f18QFlush(cpu);
}

// Frozen, at a picture's end: 1 stay, 0 go on, 2 the menu.
static int m2Frozen(t_Z80CPU *cpu)
{
    if (vField == m2StepF)
        return 0;                                       // Still the picture before.
    if (m2Step > 2)
    {
        m2Step--;
        m2StepF = vField;
        return 0;
    }
    if (m2Step == 2)
    {
        m2FrozenOut(cpu);
        if (!cdOn)                                      // This one, which would be shown a line later: what a screenshot has.
        {
            // Showing it uses the sprites up: they are there again for the screenshot, and for line 240.
            static uint8_t mask[PS_CHUNKS] __attribute__((section(".psram.msx2step")));
            int n = psChunks;
            for (int i = 0; i < n; i++)
                mask[i] = psChunk[i].mask;
            m2Picture(cpu);
            for (int i = 0; i < n; i++)
                psChunk[i].mask = mask[i];
        }
        m2FrozenOut(cpu);
        NabuMSX_Quiet(cpu, true, false);
        m2Step = 1;
    }
    while (m2MenuIn != m2MenuOut)
    {
        uint8_t b    = m2MenuQ[m2MenuOut++ % sizeof(m2MenuQ)];
        bool    next = b == 0xE0 || b == '\r' || b == ' ', on = b == 0x1B;
        if (!next && !on && b != 0xEA)
            continue;
        NabuMSX_Quiet(cpu, false, false);
        m2Step  = next ? 2 : 0;
        m2StepF = vField;
        if (b == 0xEA)
            return 2;
        if (on)
        {
            m2MenuAsk = NabuMsx2_MenuOn = false;
            m2Log("NabuMsx2: frozen: on");
        }
        m2MenuTime(cpu);
        return 0;
    }
    return 1;
}

// Neither the menu nor frozen any more: the program ends.
void __attribute__((noinline)) NabuMsx2_MenuGone(void)
{
    m2Menu   = m2MenuAsk = NabuMsx2_MenuOn = false;
    m2Step   = 0;
    m2HoldPc = -1;
}

#ifndef NABU_HOST
// The NABU's reset button, which Core 1's loop looks at: it waits here meanwhile, and the VDP is reset under it (a black
// screen until the power was off). The PIO remembers a short press. As natResetLook().
static bool m2MenuReset(t_Z80CPU *cpu)
{
    if ((pio2->irq & (1u << 3)) == 0)                   // Z80CPU.c's pio_2.
        return false;
    m2Log("NabuMsx2: menu: the NABU was reset");
    NabuMsx2_MenuGone();
    cpu->forceReset = true;
    return true;
}
#endif

// From NabuMsx2_Line (MSX2) or NabuMSX_Idle (MSX1): true while the menu is there. On the RP2350 it waits here till
// it is closed.
static bool __attribute__((noinline)) m2MenuDo(t_Z80CPU *cpu)
{
    bool frozen = !m2Menu && m2Step != 0;
    if (frozen)
    {
        int how;
#ifdef NABU_HOST
        NabuMSX_MenuPoll(cpu);
        how = m2Frozen(cpu);
#else
        while ((how = m2Frozen(cpu)) == 1)
        {
            if (m2MenuReset(cpu))
                return false;
            NabuMSX_MenuPoll(cpu);
        }
#endif
        if (how != 2)
            return how == 1;
    }
    if (!m2Menu)
    {
        m2Menu    = true;
        m2MenuAsk = false;
        m2MenuIn  = m2MenuOut = 0;
        f18QFlush(cpu);
        NabuMSX_Quiet(cpu, true, !m2On);
        m2CardOff = 0;
        if (m2On && !tmOn && !cdOn && !hiOn && !picBig)
            m2CardCheck(cpu);
        m2MenuScreen(cpu);
        m2MenuSel += frozen;                            // What it was frozen for: a screenshot.
        m2MenuNew = true;
        m2Log("NabuMsx2: menu");
    }
#ifdef NABU_HOST
    NabuMSX_MenuPoll(cpu);
    return m2MenuStep(cpu);
#else
    do
    {
        if (m2MenuReset(cpu))
            return false;
        NabuMSX_MenuPoll(cpu);
    }
    while (m2MenuStep(cpu));
    return false;
#endif
}

void NabuMsx2_Menu(t_Z80CPU *cpu)
{
    if (!m2On && NabuMsx2_MenuOn)
        (void)m2MenuDo(cpu);
}

// The pointer is sprite 0, or it is at (0, 0) of a program that has none.
#ifdef NABU_HOST
static int m2Defer;                                     // For a test: the board's way (NABU_DEFER); 2: at its speed too.
#endif
static void __func_in_RAM(m2Picture)(t_Z80CPU *cpu)
{
    if (tmOn)
    {
        tmPicture();
        return;
    }
    if (kind != KIND_PAIR)
    {
        hiLeave(cpu);
        f18QOn    = !picBig;
        picShow(cpu);
        f18QOn = false;
#ifdef NABU_HOST
        if (!m2Defer)                                   // At once, as ever: no time passes.
            f18QFlush(cpu);
        else
            picFlagAt -= 5000;                          // As if it had taken 5 ms: the next blank.
#endif
        return;
    }
    f18QFlush(cpu);
    int  mode = vMode(), pan = -1;
    bool pl   = planar(mode);
    if (mode != T2 && !(vr[8] & 2))
    {
        uint32_t at = ((((uint32_t)(vr[11] & 3) << 15) | ((uint32_t)vr[5] << 7)) & 0x1FC00) | 0x200;
        if (vram[place(at, pl)] < 212)
            pan = vram[place(at + 1, pl)] * 2;
    }
    picSprFlatten();
    hiShow(cpu, vPal, (uint8_t)picBorder, mode == T2 ? 18 : -1, pan);
}

#ifndef NABU_HOST
// For the log: when the pictures are written. The VDP shows no lines for about 1400 us after its frame flag (measured at
// the start): what is written after that can be seen changing.
static struct
{
    uint32_t n, makeSum, makeMax, out, t0Max, endSum, endMax, over, writes, writesMax, waited;
    uint8_t  lineMax;
    uint16_t blank;                                     // us from the flag to the first line
} mm;

static void __attribute__((noinline)) m2MeasOut(t_Z80CPU *cpu, uint32_t w0, uint64_t t0)
{
    uint32_t start = (uint32_t)(t0 - picFlagAt), end = (uint32_t)(time_us_64() - picFlagAt), w = f18Writes - w0;
    uint8_t  line = (mm.out & 15) == 0 ? NabuF18A_ScanLine(cpu) : 0;
    mm.out++;
    mm.endSum += end;
    mm.writes += w;
    if (start > mm.t0Max)       mm.t0Max = start;
    if (end > mm.endMax)        mm.endMax = end;
    if (w > mm.writesMax)       mm.writesMax = w;
    if (line > mm.lineMax)      mm.lineMax = line;
    if (end > mm.blank)         mm.over++;
}

static void __attribute__((noinline)) m2MeasLog(void)
{
    if (mm.n != 0 && mm.out != 0)
    {
        debugf("NabuMsx2: video: %lu pictures made in %lu us (worst %lu), %lu shown, %lu lines 240 with one still waiting; segs %d big %d designs %d\r\n",
               mm.n, mm.makeSum / mm.n, mm.makeMax, mm.out, mm.waited, picSegs, picBig ? 1 : 0, picDesigns);
        debugf("NabuMsx2: video: out from %lu us at most to %lu us (worst %lu) after the flag, blank %u: %lu past it, seen at line %u; %lu writes each (most %lu), %lu names taken\r\n",
               mm.t0Max, mm.endSum / mm.out, mm.endMax, mm.blank, mm.over, mm.lineMax, mm.writes / mm.out, mm.writesMax, picTaken);
    }
    uint16_t blank = mm.blank;
    memset(&mm, 0, sizeof(mm));
    mm.blank = blank;
    picTaken = 0;
}

// Once, before the first picture: the blank's length, the frame's, and what 1000 writes take.
static void __attribute__((noinline)) m2MeasStart(t_Z80CPU *cpu)
{
    uint32_t t[4] = { 0 }, seen[4] = { 0 };
    (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    for (int f = 0; f < 4; f++)
    {
        uint32_t t0 = time_us_32();
        while (!(Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 0x80) && time_us_32() - t0 < 40000)
            tight_loop_contents();
        t[f] = time_us_32();
        uint8_t a = NabuF18A_ScanLine(cpu), b = a;      // Till the line goes back to the top and on.
        while ((b = NabuF18A_ScanLine(cpu)) >= a && time_us_32() - t[f] < 8000 && b != 1)
            a = b;
        while (b < 2 && time_us_32() - t[f] < 8000)
            b = NabuF18A_ScanLine(cpu);
        seen[f] = time_us_32() - t[f];
    }
    memset(&mm, 0, sizeof(mm));
    mm.blank = seen[3] > 600 && seen[3] < 4000 ? (uint16_t)seen[3] : 1400;
    uint32_t t0 = time_us_32();
    f18Ctl(cpu, 0xC0);                                  // Names not shown yet, and written again by picForget()'s first picture.
    f18Ctl(cpu, 0x40);
    for (int i = 0; i < 500; i++)
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, phys[0xC0 + i]);
    uint32_t w = (time_us_32() - t0) * 2;
    debugf("NabuMsx2: video: frames of %lu %lu %lu us, the first lines %lu %lu %lu %lu us after the flag; 1000 writes %lu us\r\n",
           t[1] - t[0], t[2] - t[1], t[3] - t[2], seen[0], seen[1], seen[2], seen[3], w);
}
#endif

// picStep(), which reads status register 0 in the lines before the flag.
static bool __attribute__((noinline)) cdStep(t_Z80CPU *cpu)
{
    if (picY + 1 >= picFlagY - PIC_WATCH && picY + 1 <= picFlagY)
        cdSelect(cpu, 0);
    bool was = picSyncSeen, on = picStep(cpu);
#ifndef NABU_HOST
    // Behind the card (after a menu, a scene loaded): from where its flag came, not from where ours would be, so that the next
    // lines are due already and the time left over makes up for it. By picStep's own way it took 10 us a frame: seconds.
    static uint64_t seen;
    if (!was && picSyncSeen)
        seen = time_us_64() - (picY <= picFlagY - PIC_WATCH ? 1000 : 0);    // Up before we looked: longer ago.
    else if (was && !picSyncSeen && seen < picBase)
        picBase = seen;
#endif
    if (!was && picSyncSeen && picFlagY - picY > 5)     // The flag early: the picture is not where it should be.
    {
#ifndef NABU_HOST
        uint32_t us = 0;
        if (cdBeam(&us) && us > 8000)
        {
            cdJumps++;
            cdJumpAt = cdColAt;
        }
        else                                            // Or we are: its flag was up, we are not there yet.
        {
            cdLate++;
            if (us > cdLateMax)
                cdLateMax = us;
        }
#endif
    }
    return on;
}

// The picture is ours again.
static void __attribute__((noinline)) cdOurs(t_Z80CPU *cpu)
{
    m2Log("NabuMsx2: a V9958's scroll: the picture is the picoZ80's");
    cdLeave(cpu, true);
    cdOn = cdWant = false;
    picFlagY = 240;
#ifndef NABU_HOST
    picShift = 0;
#endif
    m2MenuAt(cpu, 0);
    for (int i = 0; i < 0x4000; i++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, 0);
    picRedraw(cpu);
}

void __func_in_RAM(NabuMsx2_Line)(t_Z80CPU *cpu)
{
    m2Prof(MP_Z80);
    if (!m2On || (((m2MenuAsk && picY == PIC_LINES - 1) || m2Menu) && m2MenuDo(cpu)) || !(cdOn ? cdStep(cpu) : picStep(cpu)))
        return;
    if (f18QLen != 0)
    {
#ifndef NABU_HOST
        uint32_t w0 = f18Writes;
        uint64_t t0 = time_us_64();
        if (picCommit(cpu))
            m2MeasOut(cpu, w0, t0);
#else
        // NABU_DEFER 2: 56 writes a line, from 25 lines before MAME's flag on: a real PICO9918's comes up that long before
        // its first line, MAME's at it.
        static bool going;
        if (m2Defer != 2)
            (void)picCommit(cpu);
        else if (going || picY == 215)
        {
            f18QSome(cpu, 56);
            going = f18QLen != 0;
        }
#endif
    }
    m2Prof(MP_SYNC);
    NabuMSX_SccLine(cpu);
    m2Prof(MP_SOUND);
    cRun(m2Vdp == 0 ? M2_LINE_TICKS * 64 : M2_LINE_TICKS * m2Vdp);
    m2Prof(MP_CMD);
    if (picY == 0)
    {
        if (cdOn && cdFall)
            cdOurs(cpu);
        vHeight = (vr[9] & 0x80) ? 212 : 192;
        vTop    = (240 - vHeight) / 2;
        if (cdOn)
            picFlagY = vTop + vHeight;
        else
            vTop += ((vr[18] >> 4) ^ 7) - 7;
        vField  = !vField;
        if (kindSeen != kind)
            m2Kind(kindSeen);
        kindSeen = KIND_16;
        palSet   = 0;
        setUsed  = false;
        palNew   = true;
        picMaskN   = 0;
        picMaskCan = !tmOn && !cdOn && !picBig && kind != KIND_PAIR;
        if ((vr[13] & 0xF0) != 0 && (vr[13] & 0x0F) != 0 && --vBlink <= 0)
        {
            vBlinkOn = !vBlinkOn;
            vBlink   = (vBlinkOn ? vr[13] >> 4 : vr[13] & 0x0F) * 10;
        }
    }
    vY = picY - vTop;
    if (cdOn)
    {
        cdPalLine(cpu);
#ifndef NABU_HOST
        if (vY >= 0 && vY < vHeight && (vr[1] & 0x40))
            (void)sprDraw(vY, vMode());                 // For the status: the fifth or ninth, two that touch.
#else
        if (picY < PIC_LINES)
            m2Show(vY);                                 // For the tests: what the card's is to be.
#endif
    }
    else if (picY < PIC_LINES)
        m2Show(vY);

    // The line before this was the interrupt's.
    if (vY >= 1 && vY <= 256)
    {
        if (((vY - 1 + vr[23]) & 255) == vr[19])
            vFH = true;
        else if (!(vr[0] & 0x10))
            vFH = false;
    }
    if (vY == vHeight)
        vs[0] |= 0x80;
    m2Int(cpu);
    m2Prof(MP_DRAW);

    if (picY == 240)
    {
        if (cdOn)                                       // It has it already.
        {
#ifdef NABU_HOST
            picSprFlatten();
#endif
        }
        else if (f18QLen != 0)
        {
#ifndef NABU_HOST
            mm.waited++;                                // The one before is not out yet.
#endif
        }
        else if (picDue())
        {
#ifndef NABU_HOST
            uint32_t t0 = time_us_32();
#endif
            m2Picture(cpu);
#ifndef NABU_HOST
            t0 = time_us_32() - t0;
            mm.n++;
            mm.makeSum += t0;
            if (t0 > mm.makeMax)
                mm.makeMax = t0;
#endif
            m2Prof(MP_PIC);
#ifndef NABU_HOST
            mpPics++;
#endif
        }
#ifdef NABU_HOST
        NabuHost_Msx2Frame();
#endif
    }
#ifdef NABU_HOST
    tmLine(cpu);
#endif
}

#ifndef NABU_HOST
// Halted with its interrupts off, or the VDP's: it does not go on by itself. Where it is, for the log, the first few times.
static void __attribute__((noinline)) m2Stuck(t_Z80CPU *cpu)
{
    static uint8_t times;
    const Z80     *z = &cpu->_Z80;
    char           code[49], stack[41];
    if (!z->halt_line || (z->iff1 && ((vr[1] & 0x20) || (vr[0] & 0x10))) || times >= 4)
        return;
    times++;
    for (int i = 0; i < 16; i++)
        snprintf(&code[i * 3], 4, "%02X ", *NabuMSX_Ram(cpu, (uint16_t)(z->pc.uint16_value - 12 + i)));
    for (int i = 0; i < 8; i++)
        snprintf(&stack[i * 5], 6, "%02X%02X ", *NabuMSX_Ram(cpu, (uint16_t)(z->sp.uint16_value + i * 2 + 1)), *NabuMSX_Ram(cpu, (uint16_t)(z->sp.uint16_value + i * 2)));
    debugf("NabuMsx2: stuck: PC %04X SP %04X AF %04X BC %04X DE %04X HL %04X, interrupts %u %u mode %u, slots %02X\r\n", z->pc.uint16_value, z->sp.uint16_value,
           z->af.uint16_value, z->bc.uint16_value, z->de.uint16_value, z->hl.uint16_value, z->iff1, z->iff2, z->im, NabuMSX_Slots());
    debugf("NabuMsx2: stuck: RAM before PC %s, stack %s\r\n", code, stack);
    debugf("NabuMsx2: stuck: VDP R0 %02X R1 %02X R15 %02X R19 %02X R23 %02X S0 %02X FH %u line %d, INT %u %u\r\n", vr[0], vr[1], vr[15], vr[19], vr[23], vs[0],
           vFH, vY, cpu->swIntAssert, z->int_line);
    NabuMsx2Disk_Log(cpu);
}

// The log's line, every 5 s: the Z80's speed as it was, and the time left over (waited for the lines).
static void __attribute__((noinline)) m2Stat(uint64_t now)
{
    if (!tmOn)
        m2MeasLog();
    uint64_t span = now - m2StatAt;
    if (m2StatAt != 0 && span > 0)
        debugf("NabuMsx2: speed %s%u, Z80 %lu.%02lu MHz, %lu%% of the time left over\r\n", m2Speed == 0 ? "max" : "x",
               m2Speed == 0 ? 0u : m2Speed, (unsigned long)(m2StatCyc / span), (unsigned long)(m2StatCyc * 100 / span % 100),
               (unsigned long)(m2StatIdle * 100 / span));
    if (m2StatAt != 0 && span > 1000)
    {
        uint32_t p[MP_N], acc = xip_ctrl_hw->ctr_acc, hit = xip_ctrl_hw->ctr_hit, ms = (uint32_t)(span / 1000);
        for (int i = 0; i < MP_N; i++)
            p[i] = (uint32_t)((uint64_t)mpUs[i] * 100 / span);
        debugf("NabuMsx2: z80 %lu%% sound %lu commands %lu draw %lu picture %lu sync %lu wait %lu; mode %d, %lu pictures, worst %lu us\r\n",
               (unsigned long)p[MP_Z80], (unsigned long)p[MP_SOUND], (unsigned long)p[MP_CMD], (unsigned long)p[MP_DRAW], (unsigned long)p[MP_PIC],
               (unsigned long)p[MP_SYNC], (unsigned long)p[MP_WAIT], vMode(), (unsigned long)mpPics, (unsigned long)mpWorst);
        debugf("NabuMsx2: a second: %lu thousand opcodes, %lu thousand VDP accesses, %lu thousand reads of PSRAM and flash, %lu missed the cache\r\n",
               (unsigned long)(mpOps / ms), (unsigned long)(mpVdp / ms), (unsigned long)(acc / ms), (unsigned long)((acc - hit) / ms));
        if (cdOn)
            debugf("NabuMsx2: the PICO9918 draws; colours in its picture %lu times, too late %lu, %lu pictures out of place, %lu times we were late, by %lu us; phase %lu, frame %lu, line off by %d us, colours at %lu before one out of place\r\n", (unsigned long)cdSplits,
                   (unsigned long)cdMissed, (unsigned long)cdJumps, (unsigned long)cdLate, (unsigned long)cdLateMax, (unsigned long)(cdPhase / 256),
                   (unsigned long)(cdFrame / 16), cdOff, (unsigned long)cdJumpAt);
    }
    memset(mpUs, 0, sizeof(mpUs));
    mpOps = mpVdp = mpPics = mpWorst = 0;
    xip_ctrl_hw->ctr_acc = 0;                           // Any write clears it.
    xip_ctrl_hw->ctr_hit = 0;
    mpLast    = timer_hw->timerawl;
    m2StatAt  = now;
    m2StatCyc = m2StatIdle = 0;
}

// The line is due (as picPace() waits for it): for the speed "max".
static inline bool m2Due(void)
{
    int      from = picY - picFlagY;
    uint64_t due  = picBase + picShift + (uint32_t)((from < 0 ? from + PIC_TV_LINES : from) * PIC_FRAME_US / PIC_TV_LINES);
    return time_us_64() >= due;
}

void __func_in_RAM(NabuMsx2_Run)(t_Z80CPU *cpu)
{
    int now = (int)cpu->_Z80.cycles;
    int d   = now - cycLast;
    int c   = (d < 0 ? now : d == 0 ? 4 : d) + 1;       // An MSX waits once for every opcode.

    cycLast = now;
    cycAcc += c;
    mpOps++;
    if (tmOn && (tmCyc += c) >= 24 * (m2Speed == 0 ? 4 : m2Speed))
    {
        tmCyc = 0;
        tmTick(cpu);
    }
    if (m2Speed == 0 && !tmOn)                          // As fast as it goes: the line when it is due.
    {
        if ((++m2Poll & 7) != 0 || !m2Due())
            return;
        m2LineCyc = cycAcc < 228 ? 228 : cycAcc;
        m2StatCyc += (uint64_t)cycAcc;
        cycAcc = 0;
        NabuMsx2_Line(cpu);
        if (picY == 0 && time_us_64() - m2StatAt >= 5000000u)
            m2Stat(time_us_64());
        return;
    }
    if (cycAcc < m2LineCyc)
        return;
    cycAcc -= m2LineCyc;
    m2StatCyc += (uint64_t)m2LineCyc;
    NabuMsx2_Line(cpu);
    uint64_t t0 = time_us_64();
    if (tmOn)
        tmPace(cpu);
    else
    {
        if (cdOn && cdPal && vY >= 0 && vY < vHeight && (vr[1] & 0x40) && cdTries > 0)
            cdSplit(cpu, 20);                           // Before the next line is due there is time.
        picPace();
    }
    uint64_t t1 = time_us_64();
    m2StatIdle += t1 - t0;
    m2Prof(MP_WAIT);
    if (picY == 0 && t1 - m2StatAt >= 5000000u)
    {
        m2Stat(t1);
        m2Stuck(cpu);
    }
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
void NabuMsx2_Start(t_Z80CPU *cpu)
{
    m2Speed = NabuMSX_Speed(false);
    m2Vdp   = NabuMSX_Speed(true);
    m2Menu  = m2MenuAsk = false;
    m2Step  = 0;
    m2LineCyc = 228 * (m2Speed == 0 ? 4 : m2Speed);
    m2StatAt = m2StatCyc = m2StatIdle = 0;
    m2Poll = 0;
    if (m2Speed != 1 || m2Vdp != 1)
        debugf("NabuMsx2: Z80 %s, VDP commands %s\r\n", m2Speed == 0 ? "as fast as it goes" : m2Speed == 2 ? "x2" : m2Speed == 3 ? "x3" : "x4",
               m2Vdp == 0 ? "at once" : m2Vdp == 2 ? "x2" : m2Vdp == 4 ? "x4" : m2Vdp == 8 ? "x8" : "x1");
    memset(vram, 0, sizeof(vram));
    memset(vr, 0, sizeof(vr));
    memset(vs, 0, sizeof(vs));
    memset(sprLine, 0, sizeof(sprLine));
    for (int i = 0; i < 16; i++)
    {
        vPal[i] = (uint16_t)((level3[after[i] >> 4] << 8) | (level3[afterG[i]] << 4) | level3[after[i] & 7]);
        g7Colour[i] = (uint8_t)(((g7Sprite[i] >> 8) << 5) | (((g7Sprite[i] >> 4) & 7) << 2) | ((g7Sprite[i] & 7) >> 1));
    }
    vs[4] = vs[9] = 0xFE;
    vs[6] = 0xFC;
    vPtr  = 0;
    vBuf  = vLatch = vPalLatch = 0;
    vSecond = vPalSecond = vFH = vField = vBlinkOn = vHR = false;
    vBlink  = 0;
    vHeight = 192;
    vTop    = 24;
    vY      = -24;
    cCmd    = cCol = cArg = cOp = 0;
    cTicks  = cMode = 0;
    palSet  = 0;
    setUsed = false;
    palNew  = true;
    kindSeen = KIND_16;
#ifndef NABU_HOST
    cycLast = cycAcc = 0;
#endif
#ifndef NABU_HOST
    static uint8_t queue[F18_QUEUE] __attribute__((section(".psram.f18q")));
#else
    static uint8_t queue[F18_QUEUE];
    m2Defer = getenv("NABU_DEFER") != NULL ? atoi(getenv("NABU_DEFER")) : 0;
#endif
    f18Q        = queue;
    picFlagHeld = false;
    picTimeStart();
    hiOn = picBig = false;
    picBigHold = 0;
    tmOn = !NabuF18A_Present(cpu);
    cdSplits = cdMissed = cdJumps = cdLate = cdLateMax = 0;
    cdPhased = false;
#ifndef NABU_HOST
    cdUses     = false;
    cdPhaseFor = cdTries = 0;
    picEdge    = 0;
    picShift   = cdOff = 0;
#endif
    cdOn = cdHad = cdBusy = cdFall = false;
    cdHave = !tmOn && cdFind(cpu);
    cdWant = cdHave && NabuMSX_Card();
    picFlagY = 240;
    if (tmOn)
        tmStart(cpu);
    else
    {
        picStart(cpu);
#ifndef NABU_HOST
        m2MeasStart(cpu);
        picTimeStart();
#endif
    }
    memset(picRgb, 0, sizeof(picRgb));
    m2Kind(KIND_16);
    picBorder  = 0;
    if (cdWant)
    {
        m2Log("NabuMsx2: the PICO9918 is a V9938: the picture is its");
        cdEnter(cpu, sizeof(vram));
        cdOn = true;
        picFlagY = 216;
    }
    m2On       = true;
    f18Restore = !tmOn;
}

void NabuMsx2_Stop(t_Z80CPU *cpu)
{
    cdOn    = cdHave = false;
    m2On    = false;
    f18QOn  = false;
    f18QLen = 0;
    cpu->swIntAssert = false;
}
