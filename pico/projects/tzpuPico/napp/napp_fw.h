// napp_fw.h - the firmware that a NABU driver (src/drivers/NABU/Nabu*.c) calls, made of a native program's API, so
// that the driver's own source builds into a .nap: #define NAPP_PLUGIN, the driver includes this instead of the
// firmware's headers. One driver a program (the names here are static).
//   The VDP and the PSG: their ports. NabuPic.inl's F18A calls (f18*, phys): as NabuF18A.c's. The joysticks and
//   the keys as NabuConsole.c gives them to its consoles (NesPad, Digit). The screen: as the menu found it.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#ifndef NAPP_FW_H
#define NAPP_FW_H

#include "napp.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdarg.h>
#ifdef NAPP_HOST
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>                                       // The host's (the Pico's: below).
#include <stdlib.h>
#endif

// The firmware's headers that a driver's own header (drivers/NABU/Nabu<x>.h) includes: what they have is here.
#define Z80CPU_H
#define NABUPC_H
#define NABUMSX_H
#define INTERCORE_H
#define ESP_H

// The Z80's "CPU": what NabuPic.inl takes, its work memory (picStart: 64K at RAM[0]).
typedef struct { uint8_t *RAM; } t_NfwPsram;
typedef struct { t_NfwPsram *_z80PSRAM; bool swIntAssert; } t_NfwCpu;    // swIntAssert: NabuSega.c's.
#define t_Z80CPU                    t_NfwCpu
static t_NfwPsram nfwPsram;
static t_NfwCpu   nfwCpu = { &nfwPsram, false };
static __attribute__((unused)) uint8_t *napcCart, *napcBios;   // napp_cart.inl's (a driver's NMSX_CART, NMSX_BIOS).
#ifndef NMSX_CART
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios
#endif

#define NABU_HCCA_BANK              0                        // NabuPic.inl's work (picStart).
#define MEMORY_PAGE_SIZE            65536                    // nfwPsram.RAM: NAPC_RAM_BANKS of them (napp_drv.inl:
#define MEMORY_PAGE_BANKS           nfwBanks                 // as many as there are).
// The banks a driver uses past its work: as the firmware's from its cartridge's on (NabuPC.h), bank 1 here.
#define NABU_MSX_CART_BANK          1
#define NABU_MSX_CART_BANKS         8
#define NABU_CON_CART_BANKS         16
static __attribute__((unused)) uint32_t nfwBanks = 1;
#define NABU_IO_PSG_DATA            0x40
#define NABU_IO_PSG_ADDR            0x41
#define NABU_IO_VDP_DATA            0xA0
#define NABU_IO_VDP_CTRL            0xA1
#define NABU_IO_CONTROL             0x00
#define NABU_IO_HCCA                0x80
#define NABU_IO_KBD_DATA            0x90
#define NABU_IO_KBD_CTRL            0x91
#define NABU_IO_PRINTER             0xB0
#define NABU_PSG_REG_PORTA          14                       // The interrupt mask (NabuPC.h's).
#define NABU_PSG_REG_PORTB          15                       // The interrupt pending, its vector.
#define NABU_INT_HCCA_RX            0x80
#define NABU_INT_HCCA_TX            0x40
#define NABU_INT_KEYBOARD           0x20
#define NABU_INT_VDP                0x10
#define NABU_VEC_HCCA_RX            0x00
#define NABU_VEC_HCCA_TX            0x02
#define NABU_VEC_KEYBOARD           0x04
#define NABU_VEC_VDP                0x06
#define Z80CPU_writePhysicalIO(c, p, v)    napp->out((uint16_t)(p), (uint8_t)(v))
#define Z80CPU_readPhysicalIO(c, p)        napp->in((uint16_t)(p))
#define time_us_64()                napp->micros()
#define tight_loop_contents()       ((void)0)
#ifdef NAPP_HOST
#define __func_in_RAM(f)            f
#else                                                   // In SRAM: a far program's SRAM part (napp_far.ld).
#define __func_in_RAM(f)            __attribute__((section(".time_critical." #f))) f
#endif
#define debugf(...)                 nfwLog(__VA_ARGS__)
#define strncasecmp                 nfwStrncasecmp

enum { NF18_NONE = 0, NF18_F18A, NF18_PICO, NF18_PICO_PRO };

// The maths a driver uses (no libm here): the FPU's square root (cflags.txt); log2 from the float's exponent and
// a polynomial for the rest (to about 1e-4).
#ifndef NAPP_HOST
#define sqrtf(x)                    __builtin_sqrtf(x)
#define fabsf(x)                    __builtin_fabsf(x)
#define fabs(x)                     __builtin_fabs(x)
#define log2f(x)                    nfwLog2f(x)
static __attribute__((unused)) float nfwLog2f(float x)
{
    union { float f; uint32_t u; } v = { x };
    if (x <= 0.0f)
        return -128.0f;
    int   e = (int)((v.u >> 23) & 255) - 127;
    v.u   = (v.u & 0x007FFFFFu) | 0x3F800000u;          // 1 <= m < 2
    float m = v.f - 1.0f;
    return (float)e + m * (1.4425449f + m * (-0.7181452f + m * (0.4575485f + m * (-0.2779042f + m * (0.1217970f + m * -0.0258411f)))));
}

// 2 to the x: the exponent, and a polynomial for the fraction (to about 1e-5).
#define exp2f(x)                    nfwExp2f(x)
static __attribute__((unused)) float nfwExp2f(float x)
{
    if (x < -126.0f)
        return 0.0f;
    if (x > 127.0f)
        x = 127.0f;
    int   i = (int)x - (x < 0.0f && (float)(int)x != x);
    float f = x - (float)i;
    float p = 1.0f + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * (0.0096181f + f * 0.0013334f))));
    union { float f; uint32_t u; } v = { p };
    v.u += (uint32_t)i << 23;
    return v.f;
}

#define powf(x, y)                  nfwPowf(x, y)
static __attribute__((unused)) float nfwPowf(float x, float y)
{
    if (x == 0.0f)
        return y == 0.0f ? 1.0f : 0.0f;
    if (x < 0.0f)                                       // Whole powers only, as the drivers have them.
    {
        float r = nfwExp2f(y * nfwLog2f(-x));
        return ((int)y & 1) ? -r : r;
    }
    return nfwExp2f(y * nfwLog2f(x));
}
#define _CTYPE_H_                                       // newlib's macros want its table: napp_lib.c's functions.
#endif

static __attribute__((unused)) void nfwLog(const char *fmt, ...)
{
    char    text[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    for (char *p = text; *p != 0; p++)
        if (*p == '\r' || *p == '\n')
            *p = 0;
    napp->log(text);
}

static __attribute__((unused)) int nfwStrncasecmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y || x == 0)
            return x - y;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// The VDP (NabuF18A.c's, and NabuPC.c's port).
// ---------------------------------------------------------------------------
static uint8_t  *phys;                                  // 16K, PSRAM (nfwInit): the SRAM is the driver's. Not
                                                        // the firmware's array: sizeof(phys) is not its size.
static uint8_t   physReg[64];
static bool      physRegKnown[64];
static uint16_t  physPal[64];
static bool      f18Restore;                            // The firmware puts the F18A back after any .nap.
static const uint16_t tmsColours[16] = {
    0x000, 0x000, 0x2C3, 0x5D6, 0x54F, 0x76F, 0xD54, 0x4EF, 0xF54, 0xF76, 0xDC3, 0xED6, 0x2B2, 0xC5C, 0xCCC, 0xFFF
};

static __attribute__((unused)) uint8_t NabuPC_VDP(t_Z80CPU *cpu, bool read, uint16_t port, uint8_t data)
{
    (void)cpu;
    if (read)
        return napp->in(port);
    napp->out(port, data);
    return 0;
}

static void f18Ctl(t_Z80CPU *cpu, uint8_t data)
{
    (void)cpu;
    napp->out(NABU_IO_VDP_CTRL, data);
}

#ifdef NFW_QUEUE
// NabuPic.inl's PIC_DEFER: while f18QOn, what goes to the VDP is queued (phys etc. have it already), and f18QFlush() writes
// it, in the blank. As NabuF18A.c's: 80h + register, value; 40h + address high, low, count, bytes; 0, count, bytes for the
// data port. NFW_QUEUE is defined before this file, by a program whose driver has PIC_DEFER.
#define F18_QUEUE           0x8000
static uint8_t  *f18Q;                                  // F18_QUEUE bytes, the driver's.
static uint32_t  f18QLen, f18QAt;                       // f18QAt: f18QSome()'s place.
static bool      f18QOn;

// So many writes of it (a test's: the board's speed).
static void __func_in_RAM(f18QSome)(t_Z80CPU *cpu, int writes)
{
    uint32_t at = f18QAt;
    while (at < f18QLen && (writes > 0 || (f18Q[at] & 0xC0) != 0x40))   // Colours in one go.
    {
        uint8_t k = f18Q[at++];
        if (k & 0xC0)
        {
            f18Ctl(cpu, f18Q[at++]);
            f18Ctl(cpu, k);
            writes -= 2;
            if (k & 0x80)
                continue;
        }
        int n = f18Q[at++];
        writes -= n;
        while (n-- > 0)
            napp->out(NABU_IO_VDP_DATA, f18Q[at++]);
    }
    if (at >= f18QLen)
        at = f18QLen = 0;
    f18QAt = at;
}

static void __func_in_RAM(f18QFlush)(t_Z80CPU *cpu)
{
    f18QOn = false;
    f18QSome(cpu, 0x7FFFFFFF);
}

static void __func_in_RAM(f18QAdd)(t_Z80CPU *cpu, uint8_t k, int low, const uint8_t *data, uint32_t n)
{
    if (f18QLen == 0)
        f18QAt = 0;
    if (f18QLen + n + 3 > F18_QUEUE)                    // Never that many; if so, as without.
    {
        f18QFlush(cpu);
        f18QOn = true;
    }
    f18Q[f18QLen++] = k;
    if (low >= 0)
        f18Q[f18QLen++] = (uint8_t)low;
    if (!(k & 0x80))
    {
        f18Q[f18QLen++] = (uint8_t)n;
        memcpy(&f18Q[f18QLen], data, n);
        f18QLen += n;
    }
}
#endif

static void f18RegNow(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
#ifdef NFW_QUEUE
    if (f18QOn)
        f18QAdd(cpu, 0x80 | r, data, NULL, 0);
    else
#endif
    {
        f18Ctl(cpu, data);
        f18Ctl(cpu, 0x80 | r);
    }
    physReg[r & 63]      = data;
    physRegKnown[r & 63] = true;
}

static void f18Reg(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
    if (!physRegKnown[r & 63] || physReg[r & 63] != data)
        f18RegNow(cpu, r, data);
}

// Writes what differs. A few bytes that do not cost less than another address.
static void f18Put(t_Z80CPU *cpu, uint32_t addr, const uint8_t *data, uint32_t len)
{
    uint32_t i = 0;
    while (i < len)
    {
        if (phys[addr + i] == data[i])
        {
            i++;
            continue;
        }
        uint32_t end = i + 1, same = 0;
        for (uint32_t k = end; k < len && same < 4; k++)
        {
            if (phys[addr + k] != data[k])
            {
                end  = k + 1;
                same = 0;
            }
            else
                same++;
        }
#ifdef NFW_QUEUE
        if (f18QOn)
        {
            while (i < end)
            {
                uint32_t n = end - i > 255 ? 255 : end - i;
                f18QAdd(cpu, (uint8_t)(0x40 | ((addr + i) >> 8)), (uint8_t)(addr + i), &data[i], n);
                memcpy(&phys[addr + i], &data[i], n);
                i += n;
            }
            continue;
        }
#endif
        f18Ctl(cpu, (uint8_t)(addr + i));
        f18Ctl(cpu, (uint8_t)(0x40 | ((addr + i) >> 8)));
        for (; i < end; i++)
        {
            napp->out(NABU_IO_VDP_DATA, data[i]);
            phys[addr + i] = data[i];
        }
    }
}

static void f18Colour(t_Z80CPU *cpu, uint8_t first, const uint16_t *rgb, int count)
{
    f18RegNow(cpu, 47, 0xC0 | first);
    for (int i = 0; i < count; i++)
    {
#ifdef NFW_QUEUE
        uint8_t two[2] = { (uint8_t)(rgb[i] >> 8), (uint8_t)rgb[i] };
        if (f18QOn)
            f18QAdd(cpu, 0, -1, two, 2);
        else
#endif
        {
            napp->out(NABU_IO_VDP_DATA, (uint8_t)(rgb[i] >> 8));
            napp->out(NABU_IO_VDP_DATA, (uint8_t)rgb[i]);
        }
        physPal[(first + i) & 63] = rgb[i];
    }
    f18RegNow(cpu, 47, 0);
}

static void f18Palette(t_Z80CPU *cpu, const uint16_t *rgb, int count)
{
    for (int i = 0; i < count; i++)
    {
        if (physPal[i] == rgb[i])
            continue;
        int end = i + 1;
        while (end < count && physPal[end] != rgb[end])
            end++;
        f18Colour(cpu, (uint8_t)i, &rgb[i], end - i);
        i = end;
    }
}

static void f18Unlock(t_Z80CPU *cpu)
{
    f18RegNow(cpu, 57, 0x1C);
    f18RegNow(cpu, 57, 0x1C);
}

// The VRAM cleared, as phys has it: NabuPic.inl writes only what differs from phys, and the menu's screen is
// still there when a program starts. Before a driver's Start on an F18A or PICO9918.
static __attribute__((unused)) void nfwClearVram(void)
{
    (void)napp->in(NABU_IO_VDP_CTRL);
    f18RegNow(&nfwCpu, 1, 0x80);                        // Blank meanwhile.
    f18Ctl(&nfwCpu, 0x00);
    f18Ctl(&nfwCpu, 0x40);
    for (int i = 0; i < 0x4000; i++)
        napp->out(NABU_IO_VDP_DATA, 0);
    memset(phys, 0, 0x4000);
}

static __attribute__((unused)) bool NabuF18A_Present(t_Z80CPU *cpu)
{
    (void)cpu;
    return napp->vdp != NAPP_VDP_TMS;
}

// As the menu found the screen: wide 1 an F18A or PICO9918, 0 not.
static __attribute__((unused)) void NabuMenu_Screen(uint8_t *cols, int8_t *wide, uint8_t *vdp)
{
    *cols = napp->cols;
    *wide = napp->vdp != NAPP_VDP_TMS ? 1 : 0;
    *vdp  = napp->vdp == NAPP_VDP_PICO9918 ? NF18_PICO : napp->vdp == NAPP_VDP_F18A ? NF18_F18A : NF18_NONE;
}

// ---------------------------------------------------------------------------
// The PSG (NabuConsole.c's: a register only when it changes).
// ---------------------------------------------------------------------------
static uint8_t   nfwPsg[16];
static bool      nfwPsgKnown[16];

static void NabuConsole_Psg(t_Z80CPU *cpu, uint8_t reg, uint8_t data)
{
    (void)cpu;
    reg &= 15;
    if (nfwPsgKnown[reg] && nfwPsg[reg] == data)
        return;
    nfwPsg[reg]      = data;
    nfwPsgKnown[reg] = true;
    napp->out(NABU_IO_PSG_ADDR, reg);
    napp->out(NABU_IO_PSG_DATA, data);
}

// An SN76489 (the TI's), and speech as samples, on the AY: NabuConsole.c's, the same code (ayReg: an AY the
// console has of its own, none here but speech's volume).
static uint8_t  ayReg[16], snLatch, snVol[4] = { 15, 15, 15, 15 }, snNoise;
static uint16_t snTone[3];
static const uint8_t snLevel[16] = { 15, 14, 14, 13, 12, 12, 11, 10, 10, 9, 8, 8, 7, 6, 6, 0 };
#define conPsg NabuConsole_Psg

// The AY's registers from all that the program wants to hear. Both chips' clocks make the same tone of
// the same period.
static __attribute__((unused)) void conSound(t_Z80CPU *cpu)
{
    uint16_t period[3];
    uint8_t  level[3], loud[3], mixer = 0x3F, noise = ayReg[6] & 0x1F;
    bool     free[3];

    // The module's AY keeps its channels.
    for (int i = 0; i < 3; i++)
    {
        uint8_t amp = ayReg[8 + i] & 0x1F;
        level[i]  = amp;
        loud[i]   = (amp & 0x10) ? 12 : amp;
        free[i]   = amp == 0;
        period[i] = (uint16_t)(ayReg[i * 2] | ((ayReg[i * 2 + 1] & 0x0F) << 8));
        if (!free[i])
            mixer = (uint8_t)((mixer & ~(0x09 << i)) | (ayReg[7] & (0x09 << i)));
    }

    // Tones: their own channel, or another free one, or the quietest if it is quieter.
    for (int t = 0; t < 3; t++)
    {
        uint8_t vol = snLevel[snVol[t]];
        int     ch  = -1;
        if (vol == 0)
            continue;
        for (int i = 0; i < 3 && ch < 0; i++)
        {
            if (free[(t + i) % 3])
                ch = (t + i) % 3;
        }
        if (ch < 0)
        {
            ch = 0;
            for (int i = 1; i < 3; i++)
            {
                if (loud[i] < loud[ch])
                    ch = i;
            }
            if (loud[ch] >= vol)
                continue;
        }
        free[ch]   = false;
        level[ch]  = loud[ch] = vol;
        period[ch] = snTone[t] == 0 ? 0x400 : snTone[t];
        mixer      = (uint8_t)((mixer | (0x08 << ch)) & ~(0x01 << ch));
    }

    uint8_t vol = snLevel[snVol[3]];
    if (vol > 0)
    {
        int      ch   = -1;
        uint16_t rate = (snNoise & 3) == 3 ? (snTone[2] == 0 ? 0x400 : snTone[2]) : (uint16_t)(0x10 << (snNoise & 3));
        for (int i = 2; i >= 0 && ch < 0; i--)
        {
            if (free[i])
                ch = i;
        }
        if (ch >= 0)
        {
            level[ch] = vol;
            if (snNoise & 4)
            {
                mixer = (uint8_t)((mixer | (0x01 << ch)) & ~(0x08 << ch));
                noise = rate > 31 ? 31 : (uint8_t)rate;
            }
            else                                        // Not noise but a low tone.
            {
                period[ch] = rate > 255 ? 4095 : (uint16_t)(rate * 16);
                mixer      = (uint8_t)((mixer | (0x08 << ch)) & ~(0x01 << ch));
            }
        }
        else if (snNoise & 4)
        {
            ch = 0;
            for (int i = 1; i < 3; i++)
            {
                if (loud[i] < loud[ch])
                    ch = i;
            }
            if (vol > loud[ch])
                level[ch] = vol;
            mixer &= (uint8_t)~(0x08 << ch);
            noise  = rate > 31 ? 31 : (uint8_t)rate;
        }
    }

    for (int i = 0; i < 3; i++)
    {
        if (level[i] != 0)
        {
            conPsg(cpu, (uint8_t)(i * 2), (uint8_t)period[i]);
            conPsg(cpu, (uint8_t)(i * 2 + 1), (uint8_t)(period[i] >> 8));
        }
    }
    conPsg(cpu, 6, noise);
    conPsg(cpu, 7, (uint8_t)(0x40 | mixer));            // The NABU's directions: A out, B in.
    for (int i = 0; i < 3; i++)
        conPsg(cpu, (uint8_t)(8 + i), level[i]);
}

static __attribute__((unused)) void conSnWrite(t_Z80CPU *cpu, uint8_t data)
{
    if (data & 0x80)
        snLatch = (data >> 4) & 7;
    int ch = snLatch >> 1;

    if (snLatch & 1)
        snVol[ch] = data & 0x0F;
    else if (ch == 3)
        snNoise = data & 0x07;
    else if (data & 0x80)
        snTone[ch] = (uint16_t)((snTone[ch] & 0x3F0) | (data & 0x0F));
    else
        snTone[ch] = (uint16_t)((snTone[ch] & 0x00F) | ((data & 0x3F) << 4));
    conSound(cpu);
}

static __attribute__((unused)) void NabuConsole_Sn(t_Z80CPU *cpu, uint8_t data)
{
    conSnWrite(cpu, data);
}

// Speech, a sample: channel C's volume (level 1-15), its tone and noise off; -1 silent (NabuConsole.c's).
static __attribute__((unused)) void NabuConsole_Talk(t_Z80CPU *cpu, int level)
{
    if (level < 0)
    {
        if (ayReg[10] != 0)
        {
            ayReg[10] = 0;
            conSound(cpu);
        }
        return;
    }
    level = level < 1 ? 1 : level > 15 ? 15 : level;
    if (ayReg[10] == 0)
    {
        ayReg[7] |= 0x24;
        ayReg[10] = (uint8_t)level;
        conSound(cpu);
        return;
    }
    ayReg[10] = (uint8_t)level;
    NabuConsole_Psg(cpu, 10, (uint8_t)level);
}

static __attribute__((unused)) void NabuConsole_PsgForget(uint8_t reg)
{
    nfwPsgKnown[reg & 15] = false;
}

// ---------------------------------------------------------------------------
// The controls, as NabuConsole.c's own consoles have them: the joysticks (SYM swaps them), the keyboard's arrows
// on the first, its >>> and NO button 1 (A), <<< and YES button 2; the space bar A, RETURN or PAUSE START, TAB or
// ESC SELECT, the digits (keys without a release: held for 10 frames). The keys are read by NesPad(0). A Master
// System pad's button 2 on joystick 1 (pin 9: 84h and four bytes when it is let go): a tap of B (NES; SNES A), as
// NabuConsole.c's consoles have it; more of it meanwhile is the same tap.
// ---------------------------------------------------------------------------
#define NFW_HOLD_US     167000
#define NFW_UP          0x01
#define NFW_DOWN        0x02
#define NFW_LEFT        0x04
#define NFW_RIGHT       0x08
#define NFW_BTN_L       0x10
#define NFW_BTN_R       0x20
static const uint8_t nfwSpecial[8] = { NFW_RIGHT, NFW_LEFT, NFW_UP, NFW_DOWN, NFW_BTN_R, NFW_BTN_L, NFW_BTN_R, NFW_BTN_L };
static uint8_t   nfwKeys;
static int       nfwSwap, nfwDigit;
static uint64_t  nfwDigitUntil, nfwStartUntil, nfwSelectUntil, nfwAUntil, nfwSnesUntil[6], nfwB2Until;
// A plugin menu's Buttons: 0 as above; NES pad 1: A and B swapped; SNES pad 1: B and Y, 2: B and A (the joystick's
// button and the space bar are then that one). Set by the plugin (napp_cfg's swapbuttons).
static int       nfwFire;

// A driver that looks at the joysticks in the middle of a picture, and reads the keys itself (NabuConsole_Key, once a frame):
// without this the keys that come in between are taken here, and it never sees them.
static bool      nfwKeysOwn;

static void nfwKeyPoll(void)
{
    if (nfwKeysOwn)
        return;
    uint64_t now = napp->micros();
    for (int b; (b = napp->key()) >= 0;)
    {
        if (b >= '0' && b <= '9')
        {
            nfwDigit      = b - '0';
            nfwDigitUntil = now + NFW_HOLD_US;
        }
        else if (b == '\r' || b == 0xE9)                // RETURN, PAUSE
            nfwStartUntil = now + NFW_HOLD_US;
        else if (b == '\t' || b == 0x1B)
            nfwSelectUntil = now + NFW_HOLD_US;
        else if (b == ' ')
            nfwAUntil = now + NFW_HOLD_US;
        else if (b == 0x84 && now >= nfwB2Until)        // Button 2 let go.
            nfwB2Until = now + NFW_HOLD_US;
        else if (b < 0x80)                              // A SNES pad's a b x y l r.
        {
            static const char letter[6] = { 'a', 'b', 'x', 'y', 'l', 'r' };
            for (int i = 0; i < 6; i++)
                if ((b | 0x20) == letter[i])
                    nfwSnesUntil[i] = now + NFW_HOLD_US;
        }
        if (b >= 0xE0 && b < 0xE8)
            nfwKeys |= nfwSpecial[b - 0xE0];
        if (b >= 0xF0 && b < 0xF8)
            nfwKeys &= (uint8_t)~nfwSpecial[b - 0xF0];
        if (b == 0xE8)                                  // SYM
            nfwSwap ^= 1;
    }
}

// The NABU's joystick n as NFW_ bits.
static uint8_t nfwStick(int n)
{
    if (napp->size < offsetof(t_NappApi, joy) + sizeof(napp->joy) || napp->joy == NULL)
        return 0;
    uint8_t j = napp->joy(n), s = 0;
    if (j & NAPP_JOY_UP)    s |= NFW_UP;
    if (j & NAPP_JOY_DOWN)  s |= NFW_DOWN;
    if (j & NAPP_JOY_LEFT)  s |= NFW_LEFT;
    if (j & NAPP_JOY_RIGHT) s |= NFW_RIGHT;
    if (j & NAPP_JOY_FIRE)  s |= NFW_BTN_L;
    return s;
}

// The joysticks as a setting of a plugin's menu (napp_help): SYM's swap.
static __attribute__((unused)) const char *nfwSwapName(void) { return nfwSwap ? "Swapped" : "As plugged in"; }
static __attribute__((unused)) void nfwSwapDo(int dir)       { (void)dir; nfwSwap ^= 1; }

static __attribute__((unused)) bool NabuConsole_Digit(int digit)
{
    return nfwDigit == digit && napp->micros() < nfwDigitUntil;
}

// A NES pad's bits: A 01, B 02, SELECT 04, START 08, up 10, down 20, left 40, right 80. The joystick's button is A.
static __attribute__((unused)) uint8_t NabuConsole_NesPad(int player)
{
    if (player == 0)
        nfwKeyPoll();
    int      n = player ^ nfwSwap;
    uint8_t  s = nfwStick(n), k = n == 0 ? nfwKeys : 0, p = s | k, v = 0;
    uint64_t now = napp->micros();
    if ((s & NFW_BTN_L) || (k & NFW_BTN_R)) v |= 0x01;
    if (k & NFW_BTN_L) v |= 0x02;
    if (n == 0 && now < nfwB2Until) v |= 0x02;
    if (player == 0)
    {
        if (now < nfwAUntil)      v |= 0x01;
        if (now < nfwSelectUntil) v |= 0x04;
        if (now < nfwStartUntil)  v |= 0x08;
    }
    if (p & NFW_UP)    v |= 0x10;
    if (p & NFW_DOWN)  v |= 0x20;
    if (p & NFW_LEFT)  v |= 0x40;
    if (p & NFW_RIGHT) v |= 0x80;
    if (nfwFire)
        v = (uint8_t)((v & 0xFC) | ((v & 1) << 1) | ((v >> 1) & 1));
    return v;
}


// A SNES pad's bits (the register's order): B 8000, Y 4000, SELECT 2000, START 1000, up 0800, down 0400, left 0200,
// right 0100, A 0080, X 0040, L 0020, R 0010. The joystick's button and the space bar are B; >>> A, <<< Y.
static __attribute__((unused)) uint16_t NabuConsole_SnesPad(int player)
{
    if (player == 0)
        nfwKeyPoll();
    int      n = player ^ nfwSwap;
    uint8_t  s = nfwStick(n), k = n == 0 ? nfwKeys : 0, p = s | k;
    uint16_t v = 0, letters = 0;
    uint64_t now = napp->micros();
    if (s & NFW_BTN_L) v |= 0x8000;
    if (k & NFW_BTN_L) v |= 0x4000;
    if (k & NFW_BTN_R) v |= 0x0080;
    if (n == 0 && now < nfwB2Until) v |= 0x0080;
    if (player == 0)
    {
        static const uint16_t bit[6] = { 0x0080, 0x8000, 0x0040, 0x4000, 0x0020, 0x0010 };
        for (int i = 0; i < 6; i++)
            if (now < nfwSnesUntil[i])
                letters |= bit[i];                      // The letter keys: those buttons, swapped or not.
        if (now < nfwAUntil)      v |= 0x8000;
        if (now < nfwSelectUntil) v |= 0x2000;
        if (now < nfwStartUntil)  v |= 0x1000;
    }
    if (p & NFW_UP)    v |= 0x0800;
    if (p & NFW_DOWN)  v |= 0x0400;
    if (p & NFW_LEFT)  v |= 0x0200;
    if (p & NFW_RIGHT) v |= 0x0100;
    if (nfwFire)
    {
        uint16_t o = nfwFire == 1 ? 0x4000 : 0x0080, b = (uint16_t)(v & (0x8000 | o));
        v = (uint16_t)((v & ~(0x8000 | o)) | ((b & 0x8000) ? o : 0) | ((b & o) ? 0x8000 : 0));
    }
    return v | letters;
}

// ---------------------------------------------------------------------------
// The SD card and the clock (ESP.h). A program's calls are Core 0 jobs already: the firmware's job queue
// (intercore.h) is a call here, done at once.
// ---------------------------------------------------------------------------
static __attribute__((unused)) int ESP_readFileAt(const char *name, uint32_t at, uint8_t *to, uint32_t len)
{
    return napp->sdRead(name, at, to, len);
}

static __attribute__((unused)) bool ESP_writeFile(const char *name, uint8_t *from, int len)
{
    return napp->sdWrite(name, from, (uint32_t)len);
}

static __attribute__((unused)) bool ESP_writeSector(const char *name, int at, uint8_t *from, int len)
{
    return NAPP_HAS(napp, sdWriteAt) && napp->sdWriteAt(name, (uint32_t)at, from, (uint32_t)len);
}

static __attribute__((unused)) bool ESP_writeBurstSectors(const char *name, int at, uint8_t *from, int sectors)
{
    return ESP_writeSector(name, at, from, sectors * 512);
}

static __attribute__((unused)) bool ESP_fileSize(const char *name, uint32_t *size, bool *isDir)
{
    return napp->sdSize(name, size, isDir);
}

// The file's name without its ending, + end, to out (n bytes): a save's name as the menu makes it.
static __attribute__((unused)) void nfwSaveName(char *out, size_t n, const char *file, const char *end)
{
    const char *slash = strrchr(file, '/'), *dot = strrchr(file, '.');
    int         len   = dot != NULL && (slash == NULL || dot > slash) ? (int)(dot - file) : (int)strlen(file);
    snprintf(out, n, "%.*s%s", len, file, end);
}

// The file whole, to "to" (max bytes): its size, or -1.
static __attribute__((unused)) int nfwRead(const char *file, uint8_t *to, uint32_t max)
{
    uint32_t size = 0;
    bool     isDir = false;
    if (!napp->sdSize(file, &size, &isDir) || isDir || size > max)
        return -1;
    return napp->sdRead(file, 0, to, size) == (int)size ? (int)size : -1;
}

// ESP.h's: the file whole, to *to (maxLen bytes at most); its size (more than maxLen if it did not fit), or -1.
static __attribute__((unused)) int ESP_readFile(const char *name, void *ctx, void *cfg, void *cb, uint8_t **to, int maxLen,
                                                bool adjust, int at)
{
    (void)ctx, (void)cfg, (void)cb, (void)adjust;
    uint32_t size = 0;
    bool     isDir = false;
    if (!napp->sdSize(name, &size, &isDir) || isDir || (uint32_t)at > size)
        return -1;
    uint32_t n = size - (uint32_t)at < (uint32_t)maxLen ? size - (uint32_t)at : (uint32_t)maxLen;
    if (napp->sdRead(name, (uint32_t)at, *to, n) != (int)n)
        return -1;
    return (int)(size - (uint32_t)at);
}

// ESP.h's paged listing, as the ESP32 gives it: a line an entry ("<DIR>  name", "size name"), from entry start.
static __attribute__((unused)) int ESP_readDirAt(const char *path, uint32_t start, char *buf, int bufLen)
{
    static t_NappDirEnt ents[24];
    int n = napp->sdList(path, start, ents, (int)(sizeof(ents) / sizeof(ents[0])));
    if (n < 0)
        return -1;
    int at = 0;
    for (int i = 0; i < n; i++)
    {
        char line[NAPP_ENT_NAME + 24];
        int  len = ents[i].isDir ? snprintf(line, sizeof(line), "<DIR>  %s\n", ents[i].name)
                                 : snprintf(line, sizeof(line), "%lu %s\n", (unsigned long)ents[i].size, ents[i].name);
        if (at + len >= bufLen)
            break;
        memcpy(buf + at, line, (size_t)len);
        at += len;
    }
    if (at < bufLen)
        buf[at] = 0;
    return at;
}

// A BIOS the user put on the card, as the menu finds it: in its folder, else at the root. true: all size bytes.
static __attribute__((unused)) bool nfwBios(const char *name, uint8_t *to, uint32_t size)
{
    char path[NAPP_PATH_LEN];
    for (int i = 0; i < 2; i++)
    {
        const char *dir = i == 0 && napp->startDir != NULL ? napp->startDir : "";
        snprintf(path, sizeof(path), "%s%s%s", dir, dir[0] != 0 ? "/" : "", name);
        if (napp->sdRead(path, 0, to, size) == (int)size)
            return true;
    }
    return false;
}

static __attribute__((unused)) bool ESP_getTime(uint64_t *epoch, bool *synced)
{
    if (napp->size < offsetof(t_NappApi, time) + sizeof(napp->time) || napp->time == NULL)
        return false;
    return napp->time(epoch, synced);
}

enum { MSG_CORE0_JOB = 1, MSG_JOB_COMPLETE };
typedef struct
{
    int        type;
    void      *context;
    uint32_t   requestId;
    struct { void (*fn)(void *ctx); void *ctx; } jobOp;
} t_CoreMsg;
typedef struct { t_CoreMsg msg; bool full; } t_NfwQueue;
static t_NfwQueue nfwDone;
#ifdef NABU_HOST
#define __dmb()                     ((void)0)
#endif
static __attribute__((unused)) bool nfwQueueAdd(t_CoreMsg *m)
{
    if (m->type == MSG_CORE0_JOB && m->jobOp.fn != NULL)
        m->jobOp.fn(m->jobOp.ctx);
    nfwDone.msg      = *m;
    nfwDone.msg.type = MSG_JOB_COMPLETE;
    nfwDone.full     = true;
    return true;
}
static __attribute__((unused)) bool nfwQueuePeek(t_CoreMsg *m)
{
    if (!nfwDone.full)
        return false;
    *m = nfwDone.msg;
    return true;
}
#define queue_try_add(q, m)         nfwQueueAdd(m)
#define queue_try_peek(q, m)        nfwQueuePeek(m)
#define queue_try_remove(q, m)      (nfwQueuePeek(m) ? (nfwDone.full = false, true) : false)
#ifdef NABU_HOST
static __attribute__((unused)) void NabuHost_Core0(void) {}
#endif

// ---------------------------------------------------------------------------
// The keys of a driver that reads them (NabuConsole.c's NabuConsole_Key): as the keyboard gives them. A plugin
// says how the joysticks come: NFW_KEYS_RAW as they are (their bytes among the keys), NFW_KEYS_NOJOY not at all
// (the TI, the C64 read them so), NFW_KEYS_ARROWS as the arrows pressed and let go (E0h-E3h, F0h-F3h) and the
// button as nfwJoyButton (the web browser, the video player, the text viewer; nfwRepeat: an arrow held comes again).
// ---------------------------------------------------------------------------
enum { NFW_KEYS_RAW = 0, NFW_KEYS_NOJOY, NFW_KEYS_ARROWS };
static int      nfwKeyMode;
static uint8_t  nfwJoyButton = 0xE7;
static bool     nfwRepeat;
static uint8_t  nfwJoyArrow[4] = { 0xE1, 0xE3, 0xE0, 0xE2 };            // Left, down, right, up; let go: + 10h. Another program's codes, if it tells them from the keyboard's.
static uint8_t  nfwKeyQ[16], nfwKeyIn, nfwKeyOut, nfwJoyWas[2], nfwRepKey;
static uint64_t nfwRepAt;
#define NFW_REP_FIRST_US    400000
#define NFW_REP_US          70000

static void nfwKeyPut(uint8_t b)
{
    if ((uint8_t)(nfwKeyIn - nfwKeyOut) < sizeof(nfwKeyQ))
        nfwKeyQ[nfwKeyIn++ % sizeof(nfwKeyQ)] = b;
}

// While a driver waits (a file from the ESP32): the firmware polls the keyboard; here frame() does, after.
static __attribute__((unused)) void NabuConsole_Idle(t_Z80CPU *cpu)
{
    (void)cpu;
}

static __attribute__((unused)) int NabuConsole_Key(void)
{
    uint64_t now = napp->micros();
    for (int b; (b = napp->key()) >= 0;)
    {
        bool joy = (b >= 0x80 && b < 0x84) || (b >= 0xA0 && b < 0xC0);
        if (joy && nfwKeyMode != NFW_KEYS_RAW)
            continue;
        if (nfwRepeat && b >= 0xE0 && b < 0xE4)
        {
            nfwRepKey = (uint8_t)b;
            nfwRepAt  = now + NFW_REP_FIRST_US;
        }
        else if (nfwRepeat && b >= 0xF0 && b < 0xF4 && nfwRepKey == (uint8_t)(b - 0x10))
            nfwRepKey = 0;
        nfwKeyPut((uint8_t)b);
    }
    if (nfwKeyMode == NFW_KEYS_ARROWS && NAPP_HAS(napp, joy))
    {
        const uint8_t *arrow = nfwJoyArrow;             // NAPP_JOY_LEFT, DOWN, RIGHT, UP
        for (int n = 0; n < 2; n++)
        {
            uint8_t s = napp->joy(n), was = nfwJoyWas[n];
            nfwJoyWas[n] = s;
            for (int i = 0; i < 4; i++)
            {
                if (!(((s ^ was) >> i) & 1))
                    continue;
                bool on = (s >> i) & 1;
                nfwKeyPut(on ? arrow[i] : (uint8_t)(arrow[i] + 0x10));
                if (nfwRepeat && on)
                {
                    nfwRepKey = arrow[i];
                    nfwRepAt  = now + NFW_REP_FIRST_US;
                }
                else if (nfwRepeat && nfwRepKey == arrow[i])
                    nfwRepKey = 0;
            }
            if ((s & NAPP_JOY_FIRE) && !(was & NAPP_JOY_FIRE))
                nfwKeyPut(nfwJoyButton);
        }
    }
    if (nfwRepeat && nfwRepKey != 0 && now >= nfwRepAt)
    {
        nfwKeyPut(nfwRepKey);
        nfwRepAt = now + NFW_REP_US;
    }
    if (nfwKeyIn == nfwKeyOut)
        return -1;
    return nfwKeyQ[nfwKeyOut++ % sizeof(nfwKeyQ)];
}

static __attribute__((unused)) uint8_t NabuConsole_Joy(int n)
{
    return NAPP_HAS(napp, joy) && (n == 0 || n == 1) ? napp->joy(n) : 0;
}

// The menu's font; back to the menu: the program ends (firmware 0.239 on: from here; else napp_cart.inl's loop
// sees nfwLeaving).
static bool nfwLeaving;
static __attribute__((unused)) const uint8_t *NabuMenu_Font(void)
{
    return napp->font;
}

static __attribute__((unused)) void NabuMenu_Return(t_Z80CPU *cpu)
{
    (void)cpu;
    nfwLeaving = true;
    if (NAPP_HAS(napp, leave))
        napp->leave();
}

static __attribute__((unused)) const char *NabuMenu_StartDir(void)
{
    return napp->startDir != NULL ? napp->startDir : "";
}

#ifndef SEEK_SET                                       // stdio.h's.
#define SEEK_SET                    0
#define SEEK_CUR                    1
#define SEEK_END                    2
#endif
#ifndef MAX_IC_FILENAME_LEN
#define MAX_IC_FILENAME_LEN         112                      // intercore.h's: a file's name to the ESP32.
#endif

// ---------------------------------------------------------------------------
// The RP2350 as the firmware's drivers use it (the SDK's names): interrupts off and on (lock, unlock), Timer 1's
// alarms 1-3 and their interrupts (irq(): the firmware gives them back after), a wait. Not in the host build,
// whose drivers do these their own way.
// ---------------------------------------------------------------------------
#ifndef NABU_HOST
typedef struct
{
    volatile uint32_t timehw, timelw, timehr, timelr, alarm[4], armed, timerawh, timerawl, dbgpause, pause, locked,
                      source, intr, inte, intf, ints;
} t_NfwTimer;
#define timer1_hw                   ((t_NfwTimer *)0x400b8000u)
#define TIMER1_IRQ_0                4
#define TIMER1_IRQ_1                5
#define TIMER1_IRQ_2                6
#define TIMER1_IRQ_3                7
#define hw_set_bits(a, m)           (*(volatile uint32_t *)((uintptr_t)(a) + 0x2000u) = (m))
#define hw_clear_bits(a, m)         (*(volatile uint32_t *)((uintptr_t)(a) + 0x3000u) = (m))
#define __dmb()                     __asm volatile ("dmb" ::: "memory")
#define __dsb()                     __asm volatile ("dsb" ::: "memory")

static __attribute__((unused)) uint32_t save_and_disable_interrupts(void)
{
    if (NAPP_HAS(napp, lock))
        return napp->lock();
    uint32_t s;
    __asm volatile ("mrs %0, primask\n cpsid i" : "=r" (s) :: "memory");
    return s;
}

static __attribute__((unused)) void restore_interrupts(uint32_t s)
{
    if (NAPP_HAS(napp, unlock))
        napp->unlock(s);
    else
        __asm volatile ("msr primask, %0" :: "r" (s) : "memory");
}

static __attribute__((unused)) void irq_set_exclusive_handler(unsigned irq, void (*handler)(void))
{
    if (NAPP_HAS(napp, irq))
        napp->irq((int)irq, handler);
}

static __attribute__((unused)) void irq_set_enabled(unsigned irq, bool on)
{
    static void (*fn)(unsigned, bool);
    if (fn == NULL && NAPP_HAS(napp, sym))
        fn = (void (*)(unsigned, bool))napp->sym("irq_set_enabled");
    if (fn != NULL)
        fn(irq, on);
}

typedef void (*irq_handler_t)(void);
static __attribute__((unused)) irq_handler_t irq_get_exclusive_handler(unsigned irq)
{
    (void)irq;                                          // The program's own are its own: none yet.
    return NULL;
}

static __attribute__((unused)) void irq_remove_handler(unsigned irq, irq_handler_t handler)
{
    (void)handler;
    if (NAPP_HAS(napp, irq))
        napp->irq((int)irq, NULL);
}

static __attribute__((unused)) void busy_wait_us(uint64_t us)
{
    uint64_t until = napp->micros() + us;
    while (napp->micros() < until)
        ;
}
#endif

// Before the driver's Start: the memory napp_fw.h keeps in PSRAM, at "at" (16K) if not NULL.
static bool nfwInit(uint8_t *at)
{
    phys = at != NULL ? at : napp_alloc(0x4000);
    if (phys != NULL)
        memset(phys, 0, 0x4000);
    return phys != NULL;
}

#endif
