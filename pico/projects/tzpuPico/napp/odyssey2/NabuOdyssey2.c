// NabuOdyssey2.c - the Magnavox Odyssey 2 (1978; Philips Videopac G7000) for the NABU picoZ80 (odyssey2.c: its plugin).
//   The 8048 at 5.37 MHz (NabuI8048.inl), 15 clocks a cycle; the 8244: the grid, 12 characters and 4 groups of 4, 4 sprites, what
//   touches what, and the sound, 24 bits that go round; 128 bytes of RAM, two joysticks, the keyboard.
//   The Voice (NabuVoice.inl). Cartridges: 2K to 8K by the ports, 3K banks, 16K with a latch, 4 in 1 Row's, and FujiNet's: 1K and pages of 2K, its mailbox at F20h.
//   What the hardware does is from MAME's src/mame/philips/odyssey2.cpp and src/devices/video/i8244.cpp (BSD-3-Clause; Peter Trauner,
//   Wilbert Pol, hap; thanks to Kevin Horton), and so are the character shapes that are in the 8244.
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
#define O2_HOT          __attribute__((section(".time_critical.odyssey2")))
#else
#define O2_HOT
#endif
#define BOX_HOT         O2_HOT
#include "../napp_box.inl"
#include "NabuI8048.inl"

#define O2_ALL          263                             // Lines of 455 dots of 7.16 MHz; a cycle is 20 of them.
#define O2_WIDE         455
#define O2_EU_LINES     313                             // Europe's: 456 dots of 7.09 MHz, a cycle is 18 of them.
#define O2_HBLANK       366                             // Here the beam goes back: our line is drawn, and the sound goes on.
#define O2_VBLANK       242

static uint8_t       *o2File;                           // The cartridge.
static uint32_t       o2Size;
static uint32_t       o2Bank;                           // The size of a bank: 2K, 3K, or 0: FujiNet's 1K and pages of 2K.
static const uint8_t *o2Rd[4];                          // By 1K.
static uint8_t        o2Bios[0x400], o2Ram[128];
static uint8_t        o2Latch, o2Reg, o2Page;
static uint16_t       o2Win, o2Poke;
static uint8_t        inKeys[8], inStick[2];            // Pressed is 1: up right down left button.
static bool           o2On;
static bool           o2Eu;                             // A Videopac's 50 pictures a second, by these:
static int            o2Lines = O2_ALL, o2Wide = O2_WIDE, o2Each = 20, o2Gate = 413, o2HEnd = 453, o2VEnd;
static int            o2Line, o2Dot;
static uint32_t       o2Frames;

static uint8_t        vReg[256];
static uint8_t        vStatus, vTouch, vBeamX, vBeamY;  // The registers A1, A2, A4, A5.
static uint8_t        vWas[O2_WIDE + 64], vOver[O2_WIDE + 64], vDot[O2_WIDE + 64];
static uint8_t        sSlow, sCount;
static bool           sNew, sDue;
static bool           o2Four;                           // Videopac 40's 4K: its first 1K is data, read through the port 2.
#include "NabuVoice.inl"

// ---------------------------------------------------------------------------
// The cartridge
// ---------------------------------------------------------------------------
static void O2_HOT o2Map(void)                          // The ports 10 and 11 choose the bank; both are 1 at a reset: the last.
{
    if (o2Four)
        return;
    int            b = M8.p1 & 3;
    uint32_t       n = o2Bank > 0 ? o2Size / o2Bank : 0;
    const uint8_t *p;
    if (o2Size >= 0x4000 && o2Bank == 0x800)
        p = o2File + ((M8.p1 & 1 ? n - 1 : o2Latch) & (n - 1)) * 0x800;
    else if (o2Bank == 0x800)
        p = o2File + (b & (n - 1)) * 0x800;
    else if (o2Bank == 0xC00)
    {
        uint32_t back = 3u - (uint32_t)b;
        p = o2File + (n - 1 - (back < n ? back : n - 1)) * 0xC00;
        o2Rd[1] = p, o2Rd[2] = p + 0x400, o2Rd[3] = p + 0x800;
        return;
    }
    else
    {
        o2Rd[1] = o2File;
        o2Rd[2] = o2File + 0x400 + o2Page * 0x800;
        o2Rd[3] = o2Rd[2] + 0x400;
        return;
    }
    o2Rd[1] = p;                                        // The address line 10 does not go to it.
    o2Rd[2] = o2Rd[3] = p + 0x400;
}

static inline uint8_t O2_HOT o2Get(uint16_t a)
{
    if (__builtin_expect(a >= 0xF20 && mbOn, 0))
    {
        if (a < 0xF2C)
            return o2Mail[0x400 + (a - 0xF20)];
        if (a >= 0xF30)
        {
            uint32_t at = o2Win + (uint32_t)(a - 0xF30);
            return at < 0x400 ? o2Mail[at] : 0;
        }
    }
    return o2Rd[a >> 10][a & 0x3FF];
}

static void O2_HOT o2Net(uint8_t a, uint8_t v)          // What a FujiNet program writes at E0 to E3.
{
    if (a == 0xE0)
        o2Reg = v;
    else if (a == 0xE2)
        mbTx(v);
    else if (a == 0xE3)
    {
        if (o2Bank != 0)
            o2Win = 0;
        mbReg(0x10, v);
    }
    else if (a == 0xE1)
        switch (o2Reg)
        {
        case 0x08:
            if (o2Bank == 0)
            {
                o2Page = 0x400u + (v + 1u) * 0x800 <= o2Size ? v : 0;
                o2Map();
            }
            break;
        case 0x0A: o2Poke = (uint16_t)((o2Poke & 0x300) | v); break;
        case 0x0B: o2Poke = (uint16_t)((v & 3) << 8 | (o2Poke & 0xFF)); break;
        case 0x0C:
            if (o2Bank == 0)
                o2File[o2Poke] = v;
            o2Poke = (o2Poke + 1) & 0x3FF;
            break;
        case 0x0D: o2Win = (uint16_t)(v * 16); break;
        case 0x06: o2Win = (uint16_t)(v * 0xD0); break;
        default:   mbReg(o2Reg < 0x10 ? o2Reg : 0x0F, v); break;
        }
}

// ---------------------------------------------------------------------------
// The 8244
// ---------------------------------------------------------------------------
static uint8_t O2_HOT vMirror(uint8_t a)
{
    if ((a & 0xC2) == 0x40)                             // A group has one place.
        a &= (uint8_t)~0x0C;
    if ((a & 0xE0) == 0xA0)
        a &= (uint8_t)~0x10;
    return a;
}
static int O2_HOT vBeam(void)
{
    int v = o2Line == 0 && o2Dot < O2_HBLANK ? O2_ALL : o2Line;
    if (o2Dot >= o2Gate)
        v++;
    return v > O2_ALL ? O2_ALL : v;
}
static uint8_t O2_HOT vGet(uint8_t a)
{
    uint8_t v;
    a = vMirror(a);
    switch (a)
    {
    case 0xA1:
        v = (uint8_t)(vStatus | (o2Dot >= 225 && o2Dot < o2Gate && vBeam() <= O2_VBLANK ? 1 : 0) | (vReg[0xA0] & 2));
        M8.irq  = false;
        vStatus &= 0x33;
        return v;
    case 0xA2: v = vTouch; vTouch = 0; return v;
    case 0xA4: return vReg[0xA0] & 2 ? (uint8_t)vBeam() : vBeamY;
    case 0xA5: return vReg[0xA0] & 2 ? (uint8_t)(o2Dot >> 1) : vBeamX;
    case 0x02: case 0x06: case 0x0A: case 0x0E: case 0xA3: case 0xA7: case 0xA8: case 0xA9: return 0;
    }
    if ((a < 0x80 && (vReg[0xA0] & 0x20)) || (a >= 0xC0 && (vReg[0xA0] & 8)))
        return 0;                                       // While they are shown they are not to be had.
    return vReg[a];
}
static void O2_HOT vPut(uint8_t a, uint8_t v)
{
    a = vMirror(a);
    if ((a < 0x80 && (vReg[0xA0] & 0x20)) || (a >= 0xC0 && (vReg[0xA0] & 8)) || a >= 0xF0)
        return;
    if ((a & 0x83) == 3)
        v &= 15;
    if (a >= 0x10 && (a & 0x83) == 0)
        v &= 0xFE;
    if ((a & 0xF0) == 0xD0)
        v &= 1;
    if (a < 0x10 && (a & 3) == 3)
        return;
    if (a >= 0xC0 && (a & 15) >= (a >= 0xE0 ? 10 : 9))
        return;
    switch (a)
    {
    case 0xA0:
        if ((vReg[0xA0] & 2) && !(v & 2))               // Where the beam is now.
        {
            vBeamX = (uint8_t)(o2Dot >> 1);
            vBeamY = (uint8_t)vBeam();
        }
        break;
    case 0xA1: case 0xA4: case 0xA5: case 0xA6: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF: return;
    case 0xA7: case 0xA8: case 0xA9: sNew = true; break;
    case 0xAA: v &= 0xBF; break;
    }
    vReg[a] = v;
}

static uint8_t vShape[64][8] = {                        // (Not const: in the fast part.)
#include "o2shapes.inl"
};

static inline void O2_HOT vMark(int x, uint8_t me, uint8_t colour)     // A dot of a sprite or a character, and what it touches.
{
    uint8_t there = vWas[x], want = vReg[0xA2];
    if (want & there)
        vTouch |= me;
    if (want & me)
        vTouch |= there;
    vWas[x] = there | me;
    vDot[x] = colour;
}

static void O2_HOT vChar(int index, int x, int y, int at, uint8_t colour, int line)
{
    uint8_t bits = vShape[at >> 3 & 63][at & 7];
    for (int i = 0; i < 16; i++, x++)
    {
        if (x >= O2_HBLANK)
            return;
        if (index < vOver[x])                           // Two characters there: the first one hides it.
        {
            vStatus |= 0x80;
            if (vWas[x] & 0x80)
                continue;
        }
        else
            vOver[x] = (uint8_t)index;
        if (bits << (i >> 1) & 0x80)
            vMark(x, 0x80, colour);
    }
}
static void O2_HOT vMajor(int line)
{
    for (int q = 3; q >= 0; q--)
    {
        const uint8_t *o = vReg + 0x40 + q * 16;
        int y = o[0];
        if ((y < 14 && !o2Eu) || line < y)
            continue;
        int high = 7 - (((y >> 1) + o[14]) & 7);        // As high as its last one.
        if (line >= y + (high == 0 ? 8 : high) * 2)
            continue;
        for (int j = 0; j < 4; j++)
            vChar(16 * q + 4 * j + 0x40, (o[1] + 5 + 16 * j) * 2, y, (o[4 * j + 2] | (o[4 * j + 3] & 1) << 8) + (y >> 1) + ((line - y) >> 1), (uint8_t)(8 + (o[4 * j + 3] >> 1 & 7)), line);
    }
    for (int i = 11; i >= 0; i--)
    {
        const uint8_t *o = vReg + 0x10 + i * 4;
        int y = o[0];
        if ((y < 14 && !o2Eu) || line < y)
            continue;
        int high = 7 - (((y >> 1) + o[2]) & 7);
        if (line >= y + (high == 0 ? 8 : high) * 2)
            continue;
        vChar(4 * i + 0x10, (o[1] + 5) * 2, y, (o[2] | (o[3] & 1) << 8) + (y >> 1) + ((line - y) >> 1), (uint8_t)(8 + (o[3] >> 1 & 7)), line);
    }
}
static void O2_HOT vMinor(int line)
{
    for (int i = 3; i >= 0; i--)
    {
        const uint8_t *o = vReg + i * 4;
        int big = o[2] & 4 ? 4 : 2, y = o[0];
        if (line < y || line >= y + 8 * big)
            continue;
        int row = (line - y) / big, x = (o[1] + 5) * 2, how = o[2] & 3;
        uint8_t bits = vReg[0x80 + i * 8 + row];
        x += (how == 1 ? 1 : how == 2 ? (row & 1) ^ 1 : how == 3 ? row & 1 : 0) * (big / 2);
        for (; bits != 0; bits >>= 1, x += big)
            if (bits & 1)
                for (int k = 0; k < big && x + k < O2_HBLANK; k++)
                    vMark(x + k, (uint8_t)(1 << i), (uint8_t)(8 + (o[2] >> 3 & 7)));
    }
}
static void O2_HOT vBar(int x, int n, uint8_t me, uint8_t colour)
{
    for (; n > 0 && x < O2_HBLANK; n--, x++)
    {
        vWas[x] |= me;
        vDot[x] = colour;
    }
}
static void O2_HOT vGrid(int line)
{
    uint8_t v = vReg[0xA3], colour = (uint8_t)((v & 1) << 2 | (v & 2) | (v >> 2 & 1) | (v >> 3 & 8));
    int     y = (line - 24) / 24, in = (line - 24) % 24;
    if (y > 8)
        return;
    if (in < 3)
    {
        for (int i = 0; i < 9; i++)
            if ((y < 8 ? vReg[0xC0 + i] >> y : vReg[0xD0 + i]) & 1)
                vBar((13 + i * 16) * 2, 36, 0x20, colour);
        if (vReg[0xA0] & 0x40)
            for (int i = 0; i < 10; i++)
                vBar((13 + i * 16) * 2, 4, 0x20, colour);
    }
    if (y < 8)
        for (int i = 0; i < 10; i++)
            if (vReg[0xE0 + i] >> y & 1)
                vBar((13 + i * 16) * 2, vReg[0xA0] & 0x80 ? 32 : 4, 0x10, colour);
}

#define O2_TOP          1                               // Our first line, and the first dot of it: 4 of theirs are 3 of the NABU's.
#define O2_LEFT         2
static uint8_t        euPic[PIC_LINES][256] __attribute__((section(".psram.o2eu")));   // Europe's picture, till it is whole.
static bool           euReady;
static uint32_t       euPace;
static void O2_HOT vDraw(int line)
{
    uint8_t v = vReg[0xA3], ground = (uint8_t)((v >> 3 & 1) << 2 | (v >> 4 & 1) << 1 | (v >> 5 & 1)), light = M8.p1 & 0x80 ? 0 : 8;
    bool    grid = (vReg[0xA0] & 8) && line >= 24 && line <= 218, all = vReg[0xA0] & 0x20;
    memset(vDot, ground, O2_HBLANK);
    if (grid || all)
        memset(vWas, 0, O2_HBLANK);
    if (grid)
        vGrid(line);
    if (all)
    {
        memset(vOver, 0, O2_HBLANK);
        vMajor(line);
        vMinor(line);
    }
    if (line < O2_TOP || line >= O2_TOP + PIC_LINES)
        return;
    uint8_t       *to = o2Eu ? euPic[line - O2_TOP] : picBuf[line - O2_TOP];
    const uint8_t *from = vDot + O2_LEFT;
    for (int i = 0; i < 85; i++, from += 4, to += 3)
    {
        to[0] = from[0] | light;
        to[1] = from[1] | light;
        to[2] = from[2] | light;
    }
    to[0] = from[0] | light;
}

// ---------------------------------------------------------------------------
// The sound: a bit of the 24 at a time, 983 or 3933 a second, so loud: a voice of the AY's that only stands there.
// ---------------------------------------------------------------------------
static void O2_HOT sLine(void)
{
    static uint8_t loud[16] = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 14, 14, 14, 14, 15, 15, 15 };
    uint8_t how = vReg[0xAA];
    boxMade++;
    if ((++sSlow & (how & 0x20 ? 3 : 15)) == 0)
        sDue = true;
    if (sDue && !sNew)
    {
        sDue = false;
        uint32_t w = vReg[0xA9] | (uint32_t)vReg[0xA8] << 8 | (uint32_t)vReg[0xA7] << 16, out = w & 1;
        boxPut(8, out && (how & 0x80) ? loud[how & 15] : 0);
        w >>= 1;
        if (how & 0x10)                                 // Noise.
        {
            out ^= w >> 4 & 1;
            w = (w & ~0x8000u) | out << 15;
        }
        w |= out << 23;
        vReg[0xA9] = (uint8_t)w;
        vReg[0xA8] = (uint8_t)(w >> 8);
        vReg[0xA7] = (uint8_t)(w >> 16);
        if (++sCount == 24)
        {
            sCount = 0;
            if (vReg[0xA0] & 4)
            {
                vStatus |= 4;
                M8.irq = true;
            }
        }
    }
    else if (sNew)
    {
        sCount = 0;
        sNew   = false;
    }
    if (!(how & 0x80))
        boxPut(8, 0);
    voLine();
}

// ---------------------------------------------------------------------------
// The 8048's surroundings
// ---------------------------------------------------------------------------
static uint8_t O2_HOT o2InX(uint8_t a)
{
    uint8_t v = 0xFF;
    if (!(M8.p1 & 0x10) && a < 0x80)
        v &= o2Ram[a];
    if ((M8.p1 & 0x48) == 0)
        v &= vGet(a);
    if (o2Four && (M8.p1 & 2))
        v &= o2File[(M8.p2 & 15) << 8 | a];
    return v;
}
static void O2_HOT o2OutX(uint8_t a, uint8_t v)
{
    if (!(M8.p1 & 0x50))
    {
        if (a < 0x80)
            o2Ram[a] = v;
        else if (mbOn && a >= 0xE0 && a <= 0xE3)
            o2Net(a, v);
        else if (o2Size == 0x4000 && !mbOn)
        {
            o2Latch = v;
            o2Map();
        }
        else if (!mbOn)
            voPut(a, v);
    }
    if (!(M8.p1 & 8))
        vPut(a, v);
}
static uint8_t O2_HOT o2InP2(void)                      // The keys of the row that the port 2 says: the highest one.
{
    uint8_t k = inKeys[M8.p2 & 7];
    if ((M8.p1 & 4) || k == 0)
        return 0xFF;
    int n = __builtin_clz(k) - 24;
    return (uint8_t)(n << 5 | 15);
}
static uint8_t O2_HOT o2InBus(void)
{
    return !(M8.p1 & 4) && (M8.p2 & 7) < 2 ? (uint8_t)~inStick[M8.p2 & 7] : 0xFF;
}
static uint8_t O2_HOT o2T1(void)                        // The beam goes back, or it is under the picture.
{
    if ((o2Line == O2_VBLANK && o2Dot >= O2_HBLANK - 1) || (o2Line > O2_VBLANK && o2Line != o2VEnd) || (o2Line == o2VEnd && o2Dot < O2_HBLANK))
        return 1;
    return o2Dot >= O2_HBLANK && o2Dot < o2HEnd;
}
static void o2Burn(int cycles);
#define MGET(a)         o2Get((uint16_t)(a))
#define MXGET(a)        o2InX(a)
#define MXPUT(a, v)     o2OutX(a, v)
#define MP1(v)          o2Map()
#define MP2(v)          (void)(v)
#define MP2IN()         o2InP2()
#define MBUSIN()        o2InBus()
#define MT0()           voT0()
#define MT1()           o2T1()
#define MBURN(n)        o2Burn(n)
#define M_HOT           O2_HOT
#include "NabuI8048.inl"

static void O2_HOT o2Burn(int cycles)                   // Time goes on.
{
    if (M8.count != 0)
        m8Count(cycles);
    int was = o2Dot;
    o2Dot += cycles * o2Each;
    if (was < O2_HBLANK && o2Dot >= O2_HBLANK)
    {
        if (o2Line <= O2_VBLANK)
            vDraw(o2Line);
        if (o2Line == O2_VBLANK)
        {
            euReady  = o2Eu;
            vStatus |= 8;
            M8.irq = true;
        }
        sLine();
    }
    if (o2Dot >= o2Wide)
    {
        o2Dot -= o2Wide;
        if (++o2Line >= o2Lines)
        {
            o2Line = 0;
            o2Frames++;
        }
    }
}

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static const char     inNames[49] = "01234567" "89\1\1 ?LP" "+WERTUIO" "QSDFGHJK" "AZXCVBM." "-*/=YN\x08\r";     // By row, its 8 bits.
static uint8_t        kLeft[48];                        // Pictures that it stays down.
static uint8_t        kFire;
static uint8_t        inHand;                           // Player 1 has: 0 both, till a second joystick is used; 1 the left, 2 the right.
static bool           inTwo;

static bool o2Tap(int c)
{
    if (c >= 'a' && c <= 'z')
        c -= 32;
    if (c == 0x7F)
        c = 8;
    const char *p = c > 1 ? strchr(inNames, c) : NULL;
    if (p != NULL)
        kLeft[p - inNames] = 6;
    return p != NULL;
}
static void o2Key(int b)
{
    if (b == ' ')
        kFire = 6;
    o2Tap(b);
}
static uint8_t o2Hand(uint8_t s)
{
    return (uint8_t)((s & NFW_UP ? 1 : 0) | (s & NFW_RIGHT ? 2 : 0) | (s & NFW_DOWN ? 4 : 0) | (s & NFW_LEFT ? 8 : 0) | (s & NFW_BTN_L ? 0x10 : 0));
}
static void o2Controls(t_Z80CPU *cpu)
{
    if (!boxControls(cpu, o2Key))
        return;
    uint8_t one = o2Hand(boxPad[0]), two = o2Hand(boxPad[1]);
    if (boxHeld & 0x80)
        one |= 0x10;
    if (kFire > 0)
    {
        kFire--;
        one |= 0x10;
    }
    if (two != 0)
        inTwo = true;
    memset(inKeys, 0, sizeof(inKeys));
    for (int i = 0; i < 48; i++)
        if (kLeft[i] > 0)
        {
            kLeft[i]--;
            inKeys[i >> 3] |= (uint8_t)(1 << (i & 7));
        }
    inStick[0] = inHand == 2 ? two : one;
    inStick[1] = inHand == 1 || (inHand == 0 && inTwo) ? two : one;
}

// ---------------------------------------------------------------------------
static void o2Power(void)
{
    memset(o2Ram, 0, sizeof(o2Ram));
    memset(vReg, 0, sizeof(vReg));
    memset(kLeft, 0, sizeof(kLeft));
    memset(boxHas, 0xFF, sizeof(boxHas));
    memset(&M8, 0, sizeof(M8));
    boxOut  = boxIn;
    vStatus = vTouch = vBeamX = vBeamY = 0;
    sSlow   = sCount = 0;
    sNew    = sDue = false;
    kFire   = 0;
    o2Page  = o2Reg = o2Latch = 0;
    o2Win   = o2Poke = 0;
    o2Frames = 0;
    voReset();
    voNow   = voLast = 0;
    voUp    = false;
    if (mbOn)
        mbStart();
    m8Table();
    m8Reset();
}

static void o2Tv(bool eu)
{
    o2Eu    = eu;
    o2Lines = eu ? O2_EU_LINES : O2_ALL;
    o2Wide  = eu ? 456 : O2_WIDE;
    o2Each  = eu ? 18 : 20;
    o2Gate  = eu ? 414 : 413;
    o2HEnd  = eu ? 454 : 453;
    o2VEnd  = eu ? 312 : 0;
    memset(euPic, 0, sizeof(euPic));
}

static bool o2IsApp(const uint8_t *d, uint32_t n)       // FujiNet's 1K and pages of 2K.
{
    return n >= 0xC00 && n <= 0x400 + 31 * 0x800 && (n & 0x7FF) == 0x400 && memcmp(d + 0xB30, "APPB", 4) == 0;
}
static bool o2IsCart(const uint8_t *d, uint32_t n)
{
    return o2IsApp(d, n) || n == 0x400 || n == 0x800 || n == 0x1000 || n == 0x2000 || n == 0x4000 || n == 0xC00 || n == 0x1800 || n == 0x2400 || n == 0x3000;
}
static void o2Cart(uint8_t *d, uint32_t n)
{
    if (n == 0x400)                                     // (It is in room enough for that.)
        memcpy(d + 0x400, d, n = 0x400), n = 0x800;
    o2File = d;
    o2Size = n;
    o2Bank = o2IsApp(d, n) ? 0 : n % 0xC00 == 0 ? 0xC00 : 0x800;
    mbOn   = o2Bank == 0 || memcmp(d + n - o2Bank + (o2Bank == 0xC00 ? 0xB2C : 0x72C), "FUJI", 4) == 0;
    o2Rd[0] = o2Bios;
    uint32_t crc = boxCrc(d, n);
    o2Four = crc == 0x3BFEF56Bu || crc == 0x7C747245u || crc == 0x9B5E9356u || crc == 0xAFB23F89u;      // (Musician is one.)
    if (o2Four)
        o2Rd[1] = d + 0x400, o2Rd[2] = d + 0x800, o2Rd[3] = d + 0xC00;
    debugf("Odyssey2: cartridge %u bytes, crc %08x, banks of %u%s", (unsigned)n, (unsigned)crc, (unsigned)o2Bank, mbOn ? ", a FujiNet program" : "");
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_O2Frame(void);
static const uint16_t o2Rgb[16] = { 0x000, 0x700, 0x060, 0x760, 0x13B, 0x939, 0x2AB, 0xCCC, 0x666, 0xC55, 0x5C6, 0xCB6, 0x58F, 0xD8E, 0x7EE, 0xFFF };
static void o2Redraw(t_Z80CPU *cpu) { picRedraw(cpu); } // After the menu.

void O2_HOT NabuO2_Line(t_Z80CPU *cpu)
{
    if (!o2On || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (o2Eu)
    {
        euPace += 15557;                                // Its lines a second; the NABU's are 60 times 262: now and then there is none.
        if (euPace >= 15720)
        {
            euPace -= 15720;
            for (int line = o2Line; o2Line == line;)
                m8Step();
        }
        if (euReady && picY == 239)
        {
            euReady = false;
            memcpy(picBuf, euPic, sizeof(picBuf));
        }
    }
    else
    {
        int want = (picY + 2) % 262;                    // Its line is the picture's: a short frame of the NABU's runs those
        while (o2Line != want)                          // that it misses at once.
            m8Step();
    }
    if (picY == 240)
    {
#ifdef PIC_TMS
        picTmsTop = 4;
        picTmsH   = 232;
#endif
        picBorder = picBuf[0][0];
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_O2Frame();
#endif
    }
    if (picY == 0)
        o2Controls(cpu);
}

#ifndef NABU_HOST
void O2_HOT NabuO2_Run(t_Z80CPU *cpu)
{
    NabuO2_Line(cpu);
    picPace();
}
#endif

static void NabuO2_Start(t_Z80CPU *cpu)
{
    o2Power();
    boxPicture(cpu, o2Rgb);
    o2Line = 1;
    o2Dot  = 0;
    boxSoundStart(cpu);
    NabuConsole_Psg(cpu, 7, 0x40 | 0x3F);               // No tone and no noise: a voice stands where it is put.
    o2On = true;
}
