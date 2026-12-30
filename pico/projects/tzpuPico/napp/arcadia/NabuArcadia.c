// NabuArcadia.c - the Emerson Arcadia 2001 and its many brothers for the NABU picoZ80 (arcadia.c: its plugin).
//   The 2650 at 0.895 MHz (Nabu2650.inl); the 2637's picture (16x13 or 16x26 characters, block graphics, two ways of
//   colours, four sprites, what they touch) by the line; its one voice, and its noise; the keypads, discs and the panel.
//   128 dots are 192 of the NABU's, as wide as on a TV, or 256.
//   What the hardware does, and what the characters in the 2637 look like (vRom), is from MAME's src/mame/arcadia
//   (GPL-2.0+, Peter Trauner and others: PeT, Manfred Schneider, Paul Robson).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp_fw.h"

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuZip.inl"

#if defined(__arm__)
#define AR_HOT          __attribute__((section(".time_critical.arcadia")))
#else
#define AR_HOT
#endif

#define AR_ALL          262                             // Lines.
#define AR_BLANK        216                             // The first of the vertical blank.
#define AR_TOP          12                              // Where line 0 is in our picture; less, for one that starts lower.
#define AR_WIDE         192                             // Dots: the 128, and 32 at each side, where sprites can be.
#define AR_LEFT         32

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static uintptr_t      arRd[8];                          // By 4K: where it is, less its address. 0: the 2637 and the RAM.
static uint8_t        arMem[0x300];                     // 1800-1AFF: the RAM and the 2637's registers.
static bool           arOn;
static uint32_t       arFrames;
static int            arLineNo;
static uint8_t        arTop = AR_TOP, arLow;            // Where it is now. Pictures that it has not been lower.
static uint8_t        arQuarter;                        // A line is 56 7/8 clocks.
static uint8_t        inPad[9];                         // 1900-1908: the keypads' columns, the panel.
static uint8_t        inPot[2][2];                      // Player 1's, 2's: up and down, left and right.
static uint8_t        vRow = 13, vWait;                 // What 18FF says. Lines until the other axis is there.
static bool           vAxis;
static uint8_t        arPages;                          // A FujiNet program with banks: its 2K pages, 0 none.
static const uint8_t *arPage;                           // What 0800-0FFF shows, less 0800. NULL: no such page.
static uint8_t       *arFile;

static uint8_t AR_HOT arHot(uint16_t i);
static void sWrite(void);

static uint8_t AR_HOT arChip(uint16_t a)
{
    a &= 0x3FF;
    if (a >= 0x300)
        a -= 0x200;
    if (a >= 0x100 && a < 0x109)
        return inPad[a - 0x100];
    if (a == 0xFF)
        return (uint8_t)(0xF0 | vRow);
    if (a == 0x1FE || a == 0x1FF)
        return inPot[a == 0x1FE][vAxis];
    return arMem[a];
}
static inline uint8_t AR_HOT arGet(uint16_t a)
{
    uintptr_t p = arRd[a >> 12];
    if (p == 0)
        return arChip(a);
    if (__builtin_expect((a & 0x3F00) >= 0x2D00 && mbOn, 0))
        return arHot((uint16_t)(a & 0x1FFF));
    if (arPages > 0 && (a & 0x3800) == 0x0800)
        return arPage != NULL ? arPage[a & 0xFFF] : 0xFF;
    return *(const uint8_t *)(p + a);
}
static void AR_HOT arPut(uint16_t a, uint8_t v)
{
    if (!(a & 0x1000))
        return;
    a &= 0x3FF;
    if (a >= 0x300)
        a -= 0x200;
    if (a == 0x1FC || a == 0x1FD)                       // What touched what is the chip's to say.
        return;
    arMem[a] = v;
    if (a == 0xFD || a == 0xFE)
        sWrite();
    else if (a == 0x1F9)
        vWait = 10;
}
#define SGET(a)         arGet(a)
#define SPUT(a, v)      arPut(a, v)
#define S_SENSE         (arLineNo >= AR_BLANK)
#define S_HOT           AR_HOT
#include "Nabu2650.inl"

// The FujiNet's cartridge: a read is a command (its mailbox at 1B00 of the 8K, 2B00 for the console; the registers, a value, a byte).
// A program with banks: 2K pages at 0800, and 1K of RAM in the 8K, that is written by registers too.
static uint8_t        arOwn;                            // The register of that RAM, armed.
static uint16_t       arPtr;

static uint8_t AR_HOT arHot(uint16_t a)                 // a: 0D00-0FFF of 2000, so 1D00-1FFF of the 8K.
{
    static uint8_t reg = 0xFF;                          // Armed, or 0xFF.
    uint8_t        v = (uint8_t)a, was = arWin[0x1000 | (a & 0xFFF)];
    switch ((a >> 8) & 15)
    {
    case 0x0D:
        if (arPages > 0 && v >= 0x80 && v < 0xA0)
        {
            v -= 0x80;
            arPage = v == 0 ? arWin : v < arPages ? arFile + 0x2000 + (v - 1) * 0x800 - 0x800 : NULL;
            break;
        }
        if (arPages > 0 && v < 0x80)
            arOwn = v >= 0x14 && v <= 0x18 ? v : 0;
        reg = v < 0x80 ? v : 0xFF;
        break;
    case 0x0E:
        if (arOwn == 0x18)                              // A byte, and the next.
        {
            arWin[arPtr < 0x200 ? 0x600 + arPtr : 0x1900 + arPtr - 0x200] = v;
            arPtr = (uint16_t)((arPtr + 1) & 0x3FF);
        }
        else if (arOwn != 0)
        {
            arPtr = (uint16_t)((arOwn - 0x14) << 8 | v);
            arOwn = 0;
        }
        else if (reg != 0xFF)
            mbReg(reg, v);
        reg = 0xFF;
        break;
    case 0x0F:
        reg = 0xFF;
        mbTx(v);
        break;
    }
    return was;
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static uint8_t vRom[56][8] = {                         // (Not const: with the fast part of a program in two.)
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 }, { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 }, { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
    { 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, { 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03 }, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF }, { 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0 },
    { 0xFF, 0xFF, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03 }, { 0xFF, 0xFF, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0 }, { 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xFF, 0xFF }, { 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0xFF, 0xFF },
    { 0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F, 0x7F, 0xFF }, { 0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0xFF }, { 0xFF, 0xFE, 0xFC, 0xF8, 0xF0, 0xE0, 0xC0, 0x80 }, { 0xFF, 0x7F, 0x3F, 0x1F, 0x0F, 0x07, 0x03, 0x01 },
    { 0x00, 0x1C, 0x22, 0x26, 0x2A, 0x32, 0x22, 0x1C }, { 0x00, 0x08, 0x18, 0x08, 0x08, 0x08, 0x08, 0x1C }, { 0x00, 0x1C, 0x22, 0x02, 0x0C, 0x10, 0x20, 0x3E }, { 0x00, 0x3E, 0x02, 0x04, 0x0C, 0x02, 0x22, 0x1C },
    { 0x00, 0x04, 0x0C, 0x14, 0x24, 0x3E, 0x04, 0x04 }, { 0x00, 0x3E, 0x20, 0x3C, 0x02, 0x02, 0x22, 0x1C }, { 0x00, 0x0C, 0x10, 0x20, 0x3C, 0x22, 0x22, 0x1C }, { 0x00, 0x7C, 0x02, 0x04, 0x08, 0x10, 0x10, 0x10 },
    { 0x00, 0x1C, 0x22, 0x22, 0x1C, 0x22, 0x22, 0x1C }, { 0x00, 0x1C, 0x22, 0x22, 0x3E, 0x02, 0x04, 0x18 }, { 0x00, 0x08, 0x14, 0x22, 0x22, 0x3E, 0x22, 0x22 }, { 0x00, 0x3C, 0x22, 0x22, 0x3C, 0x22, 0x22, 0x3C },
    { 0x00, 0x1C, 0x22, 0x20, 0x20, 0x20, 0x22, 0x1C }, { 0x00, 0x3C, 0x22, 0x22, 0x22, 0x22, 0x22, 0x3C }, { 0x00, 0x3E, 0x20, 0x20, 0x3C, 0x20, 0x20, 0x3E }, { 0x00, 0x3E, 0x20, 0x20, 0x3C, 0x20, 0x20, 0x20 },
    { 0x00, 0x1E, 0x20, 0x20, 0x20, 0x26, 0x22, 0x1E }, { 0x00, 0x22, 0x22, 0x22, 0x3E, 0x22, 0x22, 0x22 }, { 0x00, 0x1C, 0x08, 0x08, 0x08, 0x08, 0x08, 0x1C }, { 0x00, 0x02, 0x02, 0x02, 0x02, 0x02, 0x22, 0x1C },
    { 0x00, 0x22, 0x24, 0x28, 0x30, 0x28, 0x24, 0x22 }, { 0x00, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x3E }, { 0x00, 0x22, 0x36, 0x2A, 0x2A, 0x22, 0x22, 0x22 }, { 0x00, 0x22, 0x22, 0x32, 0x2A, 0x26, 0x22, 0x22 },
    { 0x00, 0x1C, 0x22, 0x22, 0x22, 0x22, 0x22, 0x1C }, { 0x00, 0x3C, 0x22, 0x22, 0x3C, 0x20, 0x20, 0x20 }, { 0x00, 0x1C, 0x22, 0x22, 0x22, 0x2A, 0x24, 0x1A }, { 0x00, 0x3C, 0x22, 0x22, 0x3C, 0x28, 0x24, 0x22 },
    { 0x00, 0x1C, 0x22, 0x20, 0x1C, 0x02, 0x22, 0x1C }, { 0x00, 0x3E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08 }, { 0x00, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x1C }, { 0x00, 0x22, 0x22, 0x22, 0x22, 0x22, 0x14, 0x08 },
    { 0x00, 0x22, 0x22, 0x22, 0x2A, 0x2A, 0x36, 0x22 }, { 0x00, 0x22, 0x22, 0x14, 0x08, 0x14, 0x22, 0x22 }, { 0x00, 0x22, 0x22, 0x14, 0x08, 0x08, 0x08, 0x08 }, { 0x00, 0x3E, 0x02, 0x04, 0x08, 0x10, 0x20, 0x3E },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08 }, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x08, 0x10 }, { 0x00, 0x00, 0x08, 0x08, 0x3E, 0x08, 0x08, 0x00 }, { 0x00, 0x08, 0x1E, 0x28, 0x1C, 0x0A, 0x3C, 0x08 }
};

static uint8_t        vPix[AR_WIDE];                    // The line's colours.
static uint8_t        vInk[AR_WIDE];                    // Its dots that are not the background: 1 a character's, 2 a sprite's.
static uint8_t        vText[16], vShift;                // The row's characters: had as it starts.
static bool           vBlock[16];

static void AR_HOT vDraw(int y)
{
    const uint8_t *pal = arMem + 0x1F8;
    uint8_t        screen = pal[1] & 7;
    int            tall = pal[1] & 0x80 ? 8 : 16, top = 255 - arMem[0xFC], at = y - top, row = at < 0 ? -1 : at / tall;
    memset(vPix, screen, sizeof(vPix));
    memset(vInk, 0, sizeof(vInk));
    if (y == 0)                                         // A picture starts: nothing touches anything.
        arMem[0x1FC] = arMem[0x1FD] = 0xFF;
    if (row >= 0)
    {
        bool second = row >= 13 && row < 26 && (pal[0] & 0x40);
        vRow = (uint8_t)(row < 13 ? row : second ? row - 13 : 13);
        if (row >= 13 && !second)
            row = -1;
    }
    if (row >= 0)
    {
        int  k = (at % tall) >> (tall == 16);
        bool many = (arMem[0xFD] & 0x80) != 0;
        if (at % tall == 0)
        {
            memcpy(vText, arMem + (row < 13 ? row * 16 : 0x200 + (row - 13) * 16), 16);
            vShift = arMem[0xFE] >> 5;
            bool block = (pal[0] & 0x80) != 0;
            for (int i = 0; i < 16; i++)                // C0 and 40 in the row: what comes after is blocks, or characters.
            {
                block = vText[i] == 0xC0 || (block && vText[i] != 0x40);
                vBlock[i] = block;
            }
        }
        uint8_t *to = vPix + AR_LEFT + vShift, *ink = vInk + AR_LEFT + vShift;
        for (int i = 0; i < 16; i++, to += 8, ink += 8)
        {
            uint8_t ch = vText[i], g = ch & 0x3F, b, fore, back = screen;
            if (vBlock[i])
            {
                uint8_t three = k < 4 ? g : g >> 3;
                b = (uint8_t)((three & 1 ? 0x03 : 0) | (three & 2 ? 0x1C : 0) | (three & 4 ? 0xE0 : 0));
            }
            else
                b = g < 0x38 ? vRom[g][k] : arMem[0x180 + (g - 0x38) * 8 + k];
            if (many)
            {
                fore = (pal[ch >> 6 & 1] >> 3) & 7;
                back = pal[ch >> 7] & 7;
                if (back != screen)
                    memset(to, back, 8);
            }
            else
                fore = (uint8_t)(((pal[1] >> 3) & 1) | (ch >> 5 & 6));
            for (int x = 0; b != 0; x++, b = (uint8_t)(b << 1))
                if (b & 0x80)
                {
                    to[x]  = fore;
                    ink[x] = 1;
                }
        }
    }
    for (int i = 0; i < 4; i++)                         // The sprites: the last is in front.
    {
        uint8_t p = pal[3 - (i >> 1)];
        bool    tallone = !(p & (i & 1 ? 0x40 : 0x80));
        int     k = y - (256 - arMem[0xF0 + i * 2]), x = arMem[0xF1 + i * 2] - 43 + AR_LEFT;
        if (tallone)
            k >>= 1;
        if (k < 0 || k > 7 || x <= 0 || x > AR_WIDE - 8)
            continue;
        uint8_t b = arMem[0x180 + i * 8 + k], colour = i & 1 ? p & 7 : (p >> 3) & 7;
        for (; b != 0; x++, b = (uint8_t)(b << 1))
            if (b & 0x80)
            {
                uint8_t w = vInk[x];
                if (w & 1)
                    arMem[0x1FC] &= (uint8_t)~(1 << i);
                if (w & 0x02) arMem[0x1FD] &= (uint8_t)~(1 << (i - 1));                 // With 0: bits 0, 1, 2.
                if (w & 0x04) arMem[0x1FD] &= (uint8_t)~(1 << (i + 1));                 // With 1: 3, 4.
                if (w & 0x08) arMem[0x1FD] &= (uint8_t)~0x20;                           // 2 and 3.
                vInk[x] = (uint8_t)(w | 2 << i);
                vPix[x] = colour;
            }
    }
}

static uint8_t        arFull;                           // How wide: 0 as on a TV, 1 all of the NABU's 256.

static void AR_HOT vWiden(uint8_t *to)
{
    if (arFull)
    {
        for (int i = 0; i < 128; i++, to += 2)
            to[0] = to[1] = vPix[AR_LEFT + i];
        return;
    }
    // Two dots as three: the one between them is the one's that is not background. So a thin line is always two wide.
    const uint8_t *p = vPix + AR_LEFT - 22, *k = vInk + AR_LEFT - 22;
    uint8_t        w[86 * 3 + 3];
    for (int i = 0; i < 86; i++, p += 2, k += 2)
    {
        w[i * 3]     = p[0];
        w[i * 3 + 1] = p[k[0] == 0 && k[1] != 0];
        w[i * 3 + 2] = p[1];
    }
    memcpy(to, w + 1, 256);
}

// ---------------------------------------------------------------------------
// The sound, by the line, as the AY's registers. The voice turns round each pitch + 1 lines; its noise is a register of 9 bits
// that moves on as often, which the AY's volume follows (its own noise is not so low), but for the highest.
// ---------------------------------------------------------------------------
#define SND_RING        2048
#define SND_HZ          15734
#define SND_AHEAD       340
static uint32_t       sndRing[SND_RING];                // Line << 16 | register << 8 | value.
static volatile uint32_t sndIn, sndOut;
static volatile uint16_t sndMade, sndPlayed;            // Lines.
static volatile bool  sndGo;
static uint8_t        sndHas[16];
static bool           sNew;
static uint8_t        sAt, sHow, sLoud;                 // Lines since it turned. 0 nothing, 1 the AY's voice, 2 its noise, 3 by hand.
static bool           sTone, sNoise;
static uint16_t       sBits = 0xF0;

static void AR_HOT sndPut(uint8_t reg, uint8_t v)
{
    if (sndHas[reg] == v)
        return;
    uint32_t in = sndIn;
    if (in - sndOut >= SND_RING)
        return;
    sndHas[reg] = v;
    sndRing[in % SND_RING] = (uint32_t)sndMade << 16 | (uint32_t)reg << 8 | v;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    sndIn = in + 1;
}

static void sWrite(void) { sNew = true; }

static void AR_HOT sLine(void)                          // After each line.
{
    static uint8_t loud[8] = { 0, 8, 10, 11, 12, 13, 14, 15 };                    // 1/7 to 7/7 of the AY's loudest.
    int pitch = (arMem[0xFD] & 0x7F) + 1, mode = arMem[0xFE] >> 3 & 3;
    sndMade++;
    if (sNew)
    {
        sNew  = false;
        sLoud = loud[arMem[0xFE] & 7];
        sHow  = (uint8_t)(mode == 0 || pitch == 1 || sLoud == 0 ? 0 : mode == 1 ? 1 : mode == 2 && pitch <= 4 ? 2 : 3);
        uint32_t p = ((uint32_t)pitch * 1820u + 64) >> 7;                               // 14.22 of the AY's a line.
        sndPut(0, (uint8_t)p);
        sndPut(1, (uint8_t)(p >> 8));
        sndPut(6, (uint8_t)(pitch * 7 > 31 ? 31 : pitch * 7));
        sndPut(7, sHow == 1 ? 0x40 | 0x3E : sHow == 2 ? 0x40 | 0x37 : 0x40 | 0x3F);
        if (sHow != 3)
            sndPut(8, sHow == 0 ? 0 : sLoud);
        if (pitch == 1)
            sBits = 0xF0;
    }
    if (++sAt < pitch)
        return;
    sAt    = 0;
    sNoise = sBits & 1;
    sBits  = (uint16_t)(sBits >> 1 | ((sBits ^ sBits >> 4) & 1) << 8);
    sTone  = !sTone;
    if (sHow == 3)
        sndPut(8, sNoise && (mode == 2 || sTone) ? sLoud : 0);
}

// ---------------------------------------------------------------------------
// The keys: a keypad's 12 (0-9, 10 Clear, 11 Enter) and the panel's three (12 Start, 13 Option, 14 Select)
// ---------------------------------------------------------------------------
enum { KE_CLEAR = 10, KE_ENTER, KE_START, KE_OPTION, KE_SELECT, KE_NONE };
static uint8_t kLeft[KE_NONE];                          // Pictures that it stays down.
static bool    kTwo;                                    // The keypad is player 2's.

static void arTap(uint8_t key)
{
    kLeft[key] = 7;
}

static void arKeys(bool fire1, bool fire2)
{
    static const uint8_t at[12] = { 0x10, 0x03, 0x13, 0x23, 0x02, 0x12, 0x22, 0x01, 0x11, 0x21, 0x00, 0x20 };    // Column, bit.
    memset(inPad, 0, sizeof(inPad));
    for (int i = 0; i < KE_NONE; i++)
        if (kLeft[i] > 0)
        {
            kLeft[i]--;
            if (i >= KE_START)
                inPad[8] |= (uint8_t)(1 << (i - KE_START));
            else
                inPad[(kTwo ? 4 : 0) + (at[i] >> 4)] |= (uint8_t)(1 << (at[i] & 15));
        }
    if (fire1)                                          // The button is the key 2.
        inPad[1] |= 8;
    if (fire2)
        inPad[5] |= 8;
}

// ---------------------------------------------------------------------------
static uint32_t arCrc(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n-- > 0)
    {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}


static void AR_HOT arLine(void)
{
    if (vWait > 0 && --vWait == 0)
        vAxis = (arMem[0x1F9] & 0x40) != 0;
    int t = 56 + ((arQuarter = (uint8_t)((arQuarter + 7) & 7)) != 7);
    if (arLineNo < PIC_LINES - arTop)
        vDraw(arLineNo);
    s2650Run(t);
    c.t -= t;
}

static void arPower(void)
{
    memset(arMem, 0, sizeof(arMem));
    memset(kLeft, 0, sizeof(kLeft));
    memset(sndHas, 0xFF, sizeof(sndHas));
    sndOut   = sndIn;
    sNew     = true;
    arFrames = 0;
    arLineNo = AR_BLANK;
    arPage   = arWin;
    arOwn    = 0;
    vRow     = 13;
    if (mbOn)
        mbStart();
    s2650Reset();
}

// A cartridge from a file of size bytes that is one, or a zip's (unpacked after it, room bytes in all).
static bool arIsNet(const uint8_t *d, uint32_t n)
{
    return n >= 0x2000 && n <= 0x2000 + 31 * 0x800 && (n & 0x7FF) == 0 && memcmp(d + 0x1CFC, "FUJI", 4) == 0;
}
static const char *arOpen(uint8_t *file, uint32_t size, uint32_t room)
{
    const uint8_t *d = file;
    uint32_t       n = size;
    mbOn    = false;
    arPages = 0;
    if (size > 30 && zip32(file) == 0x04034B50)
    {
        int            files = 0;
        const uint8_t *dir = zipDir(file, size, &files);
        d = NULL;
        for (int i = 0; dir != NULL && d == NULL && i < files && dir + 46 <= file + size && zip32(dir) == 0x02014B50; i++)
        {
            uint32_t from = zip32(dir + 42), pk = zip32(dir + 20), at = (size + 0x100) & ~3u;
            int      how = dir[10] | (dir[11] << 8);
            n = zip32(dir + 24);
            if (n >= 0x400 && n <= 0x7000 && from + 30 <= size && at + n <= room)
            {
                from += 30u + (file[from + 26] | (file[from + 27] << 8)) + (file[from + 28] | (file[from + 29] << 8));
                if (from <= size && pk <= size - from && ((how == 0 && pk == n) || how == 8))
                {
                    if (how == 0)
                        memcpy(file + at, file + from, n);
                    if (how == 0 || zipInflate(file + from, pk, file + at, n))
                        d = file + at;
                }
            }
            dir += 46 + (dir[28] | (dir[29] << 8)) + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
        }
        if (d == NULL)
            return "No Arcadia cartridge in it:";
    }
    bool net = arIsNet(d, n);
    if (n < 0x400 || (n > 0x7000 && !net))
        return "Not an Arcadia cartridge:";
    memset(arWin, 0xFF, 0x2000);
    memcpy(arWin, d, n < 0x2000 ? n : 0x2000);
    for (int i = 0; i < 8; i++)
        arRd[i] = i & 1 ? 0 : (uintptr_t)arWin + (i & 2 ? 0x1000 : 0) - i * 0x1000u;             // 4000 and 6000 are 0000 and 2000 again.
    if (net)
    {
        mbOn    = true;
        arFile  = file;
        arPages = (uint8_t)(n > 0x2000 ? 1 + (n - 0x2000) / 0x800 : 0);
    }
    else if (n > 0x1000 && n <= 0x1800)                 // 6K: Golf's, whose last 2K are at 4000.
        arRd[4] = (uintptr_t)arWin + 0x1000 - 0x4000;
    else if (n > 0x2000)                                // The Palladium's: more ROM where the others have none.
    {
        memcpy(arWin + 0x2000, d + 0x2000, n - 0x2000);
        for (int i = 4; i < 8; i++)
            arRd[i] = (uintptr_t)arWin - 0x1000;
    }
    debugf("Arcadia: cartridge %u bytes, crc %08x%s, %d pages", (unsigned)n, (unsigned)arCrc(d, n), net ? ", a FujiNet program" : "", arPages);
    return NULL;
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_ArcFrame(void);

static const uint16_t arRgb[16] = { 0xFFF, 0xFF0, 0x0FF, 0x0F0, 0xF0F, 0xF00, 0x00F, 0x000 };
static uint8_t  arWidth;                                // The setting: 0 by the video chip, 1 a TV's, 2 all of it.
static bool     arStays;                                // A disc stays where it is, for a paddle's games.
static uint8_t  arSpace;                                // Pictures that the space bar's button lasts.
static uint8_t  kHeldOn;
static int      sndTimer = -1;

static void AR_HOT sndTick(void *ctx)                   // In the timer's interrupt: a line of it.
{
    static uint8_t skip;
    (void)ctx;
    int16_t left = (int16_t)(sndMade - sndPlayed);
    if (!sndGo)
    {
        if (left > SND_AHEAD || left < 0)
            sndPlayed = (uint16_t)(sndMade - SND_AHEAD);
        else if (left < SND_AHEAD)
            return;
        sndGo = true;
    }
    if (left <= 0)
    {
        sndGo = false;
        return;
    }
    if (left < SND_AHEAD / 2 && (++skip & 15) == 0)     // Little left: one in 16 lasts twice as long.
        ;
    else
        sndPlayed = (uint16_t)(sndPlayed + (left > SND_AHEAD * 2 ? 4 : left > SND_AHEAD + 80 && (++skip & 15) == 0 ? 2 : 1));
    uint32_t at = sndOut;
    for (int n = 0; at != sndIn && n < 16; n++, at++)
    {
        uint32_t v = sndRing[at % SND_RING];
        if ((int16_t)((uint16_t)(v >> 16) - sndPlayed) > 0)
            break;
        napp->out(NABU_IO_PSG_ADDR, (uint8_t)((v >> 8) & 15));  // (An interrupt's register is its own: NabuNative.c.)
        napp->out(NABU_IO_PSG_DATA, (uint8_t)v);
    }
    sndOut = at;
}

static void sndStart(t_Z80CPU *cpu)
{
    for (int n = 0; n < 3; n++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + n), 0);
    NabuConsole_Psg(cpu, 7, 0x40 | 0x3F);
    if (sndTimer < 0 && NAPP_HAS(napp, timerStart))
        sndTimer = napp->timerStart(SND_HZ, sndTick, NULL);
}

static void arQuiet(bool on)                            // The menu is there: no sound, and after it all of it again.
{
    sndOut = sndIn;
    memset(sndHas, 0xFF, sizeof(sndHas));
    sNew = true;
    if (on)
        for (int n = 0; n < 3; n++)
            NabuConsole_Psg(&nfwCpu, (uint8_t)(8 + n), 0);
}

static void arWide(void)                                // A TMS9918A has two colours in 8 dots: there a character is two of its cells.
{
#ifdef PIC_TMS
    arFull = arWidth == 0 ? picTms : arWidth == 2;
#else
    arFull = arWidth == 2;
#endif
}

static void arDisc(int n, uint8_t s)
{
    static uint8_t speed[2][2];
    static const uint8_t less[2] = { NFW_UP, NFW_LEFT }, more[2] = { NFW_DOWN, NFW_RIGHT };
    for (int i = 0; i < 2; i++)
    {
        bool a = (s & less[i]) != 0, b = (s & more[i]) != 0;
        if (!arStays)
            inPot[n][i] = a == b ? 0x6F : a ? 0 : 0xFF;
        else if (a == b)
            speed[n][i] = 0;
        else
        {
            int v = inPot[n][i] + (a ? -1 : 1) * (2 + speed[n][i] / 5);
            speed[n][i] = (uint8_t)(speed[n][i] < 40 ? speed[n][i] + 1 : 40);
            inPot[n][i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    }
}

static void arControls(t_Z80CPU *cpu)                   // Once in a picture.
{
    for (int b; (b = NabuConsole_Key()) >= 0;)
    {
        if (b >= 0xE0 && b < 0xE8)
            kHeldOn |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            kHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b == 0x84)                             // A joystick's button 2.
            arTap(KE_ENTER);
        else if (b == ' ')
            arSpace = 7;
        else if (b >= '0' && b <= '9')
            arTap((uint8_t)(b - '0'));
        else if (b == 13)
            arTap(KE_ENTER);
        else if (b == 8 || b == 127 || b == 27 || b == 'c' || b == 'C')
            arTap(KE_CLEAR);
        else if (b == 's' || b == 'S')
            arTap(KE_START);
        else if (b == 'o' || b == 'O')
            arTap(KE_OPTION);
        else if (b == 'l' || b == 'L')
            arTap(KE_SELECT);
    }
    uint8_t one = nfwStick(nfwSwap), two = nfwStick(nfwSwap ^ 1), k = kHeldOn;          // Right left up down >>> <<< NO YES.
    one |= (uint8_t)((k & 4 ? NFW_UP : 0) | (k & 8 ? NFW_DOWN : 0) | (k & 2 ? NFW_LEFT : 0) | (k & 1 ? NFW_RIGHT : 0) | (k & 0xC0 ? NFW_BTN_L : 0));
    if (arSpace > 0)
    {
        arSpace--;
        one |= NFW_BTN_L;
    }
    arDisc(0, one);
    arDisc(1, two);
    arKeys((one & NFW_BTN_L) != 0, (two & NFW_BTN_L) != 0);
}

static void arRedraw(t_Z80CPU *cpu) { arWide(); picRedraw(cpu); }     // After the menu.

static void AR_HOT arStep(void)                         // A line of it, and into the picture.
{
    int line = arLineNo;
    arLine();
    if (line < PIC_LINES - arTop)
    {
        if (line == 0)
            memset(picBuf, arMem[0x1F9] & 7, arTop * 256u);
        vWiden(picBuf[line + arTop]);
    }
    sLine();
    if (++arLineNo < AR_ALL)
        return;
    arLineNo = 0;
    arFrames++;
    if (mbOn)                                           // The cartridge's clock, 60 a second.
    {
        arWin[0x1C0E] = (uint8_t)arFrames;
        arWin[0x1C0F] = (uint8_t)(arFrames >> 8);
    }
}

void AR_HOT NabuArcadia_Line(t_Z80CPU *cpu)
{
    if (!arOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    int want = (picY + AR_ALL - arTop + 1) % AR_ALL;   // Its line is the picture's: a short frame of the NABU's runs those
    do                                                  // that it misses at once.
        arStep();
    while (arLineNo != want);
    if (picY == 240)
    {
#ifdef PIC_TMS
        int top = 255 - arMem[0xFC];
        picTmsTop = top > AR_ALL - 208 ? arTop : top + arTop;
        picTmsH   = picTmsTop + 208 > PIC_LINES ? PIC_LINES - picTmsTop : 208;
#endif
        picBorder = arMem[0x1F9] & 7;
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_ArcFrame();
#endif
    }
    if (picY == 0)
    {
        int from = 255 - arMem[0xFC], top = from > 32 || from < 32 - AR_TOP ? AR_TOP : 32 - from;       // All of its 208 lines.
        if (top <= arTop)
            arTop = (uint8_t)top, arLow = 0;
        else if (++arLow == 60)                         // (One that scrolls so does not shake.)
            arTop = (uint8_t)top, arLow = 0;
        arControls(cpu);
    }
}

#ifndef NABU_HOST
void AR_HOT NabuArcadia_Run(t_Z80CPU *cpu)
{
    NabuArcadia_Line(cpu);
    picPace();
}
#endif

static void NabuArcadia_Start(t_Z80CPU *cpu)
{
    memset(picBuf, 0, sizeof(picBuf));
    for (int i = 0; i < 4; i++)
        inPot[i >> 1][i & 1] = 0x6F;
    arPower();
    memcpy(picRgb, arRgb, sizeof(picRgb));
    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    arWide();
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    picBorder  = 7;
    sndStart(cpu);
    arOn       = true;
    f18Restore = true;
}
