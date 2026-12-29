// NabuAstro.c - the Bally Astrocade (Bally Professional Arcade) for the NABU picoZ80 (astrocade.c: its plugin).
//   The Z80 at 1.79 MHz (../zx/NabuZxZ80.inl, without delays), the 4K of screen memory, the function generator ("magic" writes:
//   expand, shift, rotate, flop, OR, XOR, the intercepts), the two sides' colours, the line interrupt, the keypad, the
//   handles with their knobs, and the sound chip as the NABU's AY has it: three tones, noise, vibrato.
//   The picture by the line, as the registers are at its end; 160 dots are 240 of the NABU's, as wide as on a TV.
//   What the hardware does is from MAME's midway/astrocde.cpp, astrocde_v.cpp, astrohome.cpp and sound/astrocde.cpp
//   (BSD-3-Clause: Nicola Salmoria, Mike Coates, Frank Palazzolo, Aaron Giles; LICENSE.mame).
//   Defined AS_BARE it is the machine alone (a test's).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#ifndef AS_BARE
#include "napp_fw.h"

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#endif
#include "NabuZip.inl"

#if defined(__arm__)
#define AS_HOT          __attribute__((section(".time_critical.astro")))
#else
#define AS_HOT
#endif
#ifndef AS_LOG
#define AS_LOG(...)     ((void)0)
#endif

#define AS_LINES        240                             // Of the 262, those that are kept.
#define AS_TOP          22                              // The picture's line 0.
#define AS_WIDE         176                             // Its dots: 160 and 8 of the border at each side.

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static const uint8_t *asRdP[16];                        // By 4K, less its address.
#ifdef AS_FUJI
static const uint8_t *asFile;                           // A cartridge with banks: its 4K pages.
static uint8_t        asPages;
#endif
static uint8_t        asRam[0x1000];
static const uint8_t *asBios;                           // 8K.
static uint8_t       *asCart;                           // 8K, FF where there is nothing.
static uint8_t       *asMore;                           // 5000-FFFF, if it has it; at asMore[address].
static bool           asExtra;                          // It has.
static bool           asOn, asReady;
static uint32_t       asFrames;
static int            asLineNo;                         // Of 262, as MAME counts them.
static uint8_t        asQuarter;                        // A line is 113.75 T-states.

static uint8_t        vCol[8], vSplit, vBack, vBlank;   // The right side's four colours, the left's.
static uint8_t        vIntVec, vIntOn, vIntLine;
static bool           vHold;                            // The interrupt waits to be taken.
static uint8_t        mCtl, mXor, mTurn, mTurned[4], mLast, mHit, mInk[2];     // The function generator.

static uint8_t        asPic[AS_LINES][AS_WIDE];         // The colours' numbers (what the program writes to a colour's port).
static uint8_t        asBg[AS_LINES][AS_WIDE / 8];      // Dots that are not colour 0 of their side: which of two is the thinner.

static uint8_t        inHandle[4], inKeys[4], inKnob[4] = { 128, 128, 128, 128 };
static uint32_t       inKnobRead;                       // Pictures since a knob was read.

static uint8_t        sReg[8];
static bool           sNew;

static const uint8_t  zNone[400];
static void AS_HOT asMagic(uint16_t a, uint8_t v);
static uint8_t AS_HOT asIn(uint16_t port);
static void AS_HOT asOut(uint16_t port, uint8_t v);

static inline void asPut(uint16_t a, uint8_t v)
{
    if ((a & 0xF000) == 0x4000)
        asRam[a & 0xFFF] = v;
    else if (a < 0x1000)
        asMagic(a, v);
    else if (a >= 0x5000 && asExtra)
        asMore[a] = v;
}
static uint8_t AS_HOT asAck(void);

#ifdef AS_FUJI
static uint8_t AS_HOT asHot(uint16_t a)                 // A read of 3D00-3FFF is a FujiNet's register, a value, a byte.
{
    static uint8_t reg;                                 // Armed, or 0xFF.
    uint8_t        v = (uint8_t)a;
    switch (a >> 8)
    {
    case 0x3D:
        reg = v < 0x80 ? v : 0xFF;
        if (v >= 0x80 && v < 0xF0 && asPages > 0)       // A bank to 2000.
            asRdP[2] = asFile + (uint32_t)((v - 0x80) % asPages) * 0x1000 - 0x2000;
        break;
    case 0x3E:
        if (reg != 0xFF)
            mbReg(reg, v);
        reg = 0xFF;
        break;
    case 0x3F:
        reg = 0xFF;
        mbTx(v);
        break;
    }
    return asCart[a - 0x2000];
}
static inline uint8_t asGet(uint16_t a)
{
    if (__builtin_expect(a >= 0x3D00 && a < 0x4000 && mbOn, 0))
        return asHot(a);
    return asRdP[a >> 12][a];
}
#define ZGET(a)         asGet((uint16_t)(a))
#else
#define ZGET(a)         (asRdP[(uint16_t)(a) >> 12][(uint16_t)(a)])
#endif
#define ZPUT(a, v)      asPut(a, v)
#define ZIN(p)          asIn(p)
#define ZOUT(p, v)      asOut(p, v)
#define ZACK()          asAck()
#define ZTRAP()         ((void)0)
#define Z_HOT           AS_HOT
#include "zx/NabuZxZ80.inl"

static uint8_t AS_HOT asAck(void)
{
    z.irq = false;
    vHold = false;
    return vIntVec;
}

static uint8_t        asNowhere[0x1000];

static void asMap(void)
{
    for (int i = 0; i < 16; i++)
        asRdP[i] = i < 2 ? asBios : i < 4 ? asCart - 0x2000 : i == 4 ? asRam - 0x4000 : asExtra ? asMore : asNowhere - i * 0x1000;
}

// A write to 0000-0FFF goes to the screen's memory through it.
static void AS_HOT asMagic(uint16_t a, uint8_t v)
{
    if (mCtl & 0x08)                                    // Expand: a bit is a dot, of two colours. The high half first.
    {
        mXor ^= 1;
        uint8_t n = mXor ? v >> 4 : v;
        v = (uint8_t)(mInk[(n >> 3) & 1] << 6 | mInk[(n >> 2) & 1] << 4 | mInk[(n >> 1) & 1] << 2 | mInk[n & 1]);
    }
    uint8_t last = mLast;
    mLast = v;
    if (mCtl & 0x04)                                    // Rotate: four are taken in, then four go out.
    {
        if (!(mTurn & 4))
        {
            mTurned[mTurn++ & 3] = v;
            return;
        }
        int s = 2 * (~mTurn++ & 3);
        v = (uint8_t)(((mTurned[3] >> s) & 3) << 6 | ((mTurned[2] >> s) & 3) << 4 | ((mTurned[1] >> s) & 3) << 2 | ((mTurned[0] >> s) & 3));
    }
    else
    {
        int s = 2 * (mCtl & 3);
        v = (uint8_t)(v >> s | last << (8 - s));
    }
    if (mCtl & 0x40)                                    // Flop.
        v = (uint8_t)(v >> 6 | ((v >> 2) & 0x0C) | ((v << 2) & 0x30) | v << 6);
    if (mCtl & 0x30)
    {
        uint8_t was = asRam[a];
        mHit &= 0x0F;
        if ((was & 0xC0) && (v & 0xC0)) mHit |= 0x11;
        if ((was & 0x30) && (v & 0x30)) mHit |= 0x22;
        if ((was & 0x0C) && (v & 0x0C)) mHit |= 0x44;
        if ((was & 0x03) && (v & 0x03)) mHit |= 0x88;
        v = (mCtl & 0x10) ? v | was : v ^ was;
    }
    asRam[a] = v;
}

static uint8_t AS_HOT asIn(uint16_t port)
{
    uint8_t v;
    z.t += 4;
    switch (port & 0xFF)
    {
        case 0x08: v = mHit; mHit = 0; return v;
        case 0x0E: case 0x0F: return 0;                 // The light pen's place.
        case 0x10: case 0x11: case 0x12: case 0x13: return inHandle[port & 3];
        case 0x14: case 0x15: case 0x16: case 0x17: return inKeys[port & 3];
        case 0x1C: case 0x1D: case 0x1E: case 0x1F: inKnobRead = 0; return inKnob[port & 3];
        default: return (port & 0xFF) < 0x20 ? 0xFF : 0;
    }
}

static void AS_HOT asOut(uint16_t port, uint8_t v)
{
    uint8_t p = (uint8_t)port;
    z.t += 4;
    if (p < 8)
        vCol[p] = v;
    else if (p >= 0x10 && p <= 0x18)
    {
        int r = p == 0x18 ? (port >> 8) & 7 : p & 7;
        if (sReg[r] != v)
        {
            sReg[r] = v;
            sNew    = true;
        }
    }
    else switch (p)
    {
        case 0x09: vSplit = v & 0x3F; vBack = (uint8_t)((v >> 6) * 0x55); break;
        case 0x0A: vBlank = v; break;
        case 0x0B: vCol[(port >> 8) & 7] = v; break;
        case 0x0C: mCtl = v; mXor = mTurn = mLast = 0; break;
        case 0x0D: vIntVec = v; z.irq = vHold = false; break;
        case 0x0E: vIntOn = v; z.irq = vHold = false; break;
        case 0x0F: vIntLine = v; z.irq = vHold = false; break;
        case 0x19: mInk[0] = v & 3; mInk[1] = (v >> 2) & 3; break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static void AS_HOT vDraw(int line)                      // One of AS_LINES.
{
    uint8_t       *to = asPic[line], *bg = asBg[line];
    int            y = line - AS_TOP;
    const uint8_t *from = asRam + (y >> 1) * 40;
    bool           in = y >= 0 && y < vBlank && y < 204;
    for (int x = -2; x < 42; x++, to += 4)
    {
        const uint8_t *c = vCol + (x < vSplit ? 4 : 0);
        uint8_t        v = in && x >= 0 && x < 40 ? from[x] : vBack, b = (uint8_t)((v | v >> 1) & 0x55);
        to[0] = c[v >> 6];
        to[1] = c[(v >> 4) & 3];
        to[2] = c[(v >> 2) & 3];
        to[3] = c[v & 3];
        b = (uint8_t)((b | b >> 1) & 0x33);
        b = (uint8_t)((b | b >> 2) & 0x0F);
        int i = x + 2;
        bg[i >> 1] = (uint8_t)(i & 1 ? bg[i >> 1] | b : b << 4);
    }
}

// Two dots as three: the one between them is the left one's, or the right one's if the left one is colour 0. So a line that
// is a dot wide is always two, wherever it is.
static void __attribute__((unused)) AS_HOT vWiden(uint8_t *to, int line)
{
    const uint8_t *from = asPic[line], *bg = asBg[line];
    memset(to, from[0], 8);
    memset(to + 248, from[AS_WIDE - 1], 8);
    from += 8;
    to   += 8;
    for (int i = 0; i < 80; i++, from += 2, to += 3)
    {
        to[0] = from[0];
        to[2] = from[1];
        to[1] = from[((bg[1 + (i >> 2)] >> (7 - 2 * (i & 3))) & 1) ? 0 : 1];
    }
}

static void AS_HOT asLine(void)                         // A line of it.
{
    int32_t t = 113 + ((asQuarter = (uint8_t)((asQuarter + 3) & 3)) != 3);
    int     y = asLineNo - AS_TOP;
    if (y < 0)
        y += 262;
    if (asLineNo == 0 && vHold)
        z.irq = vHold = false;
    if (y == vIntLine && (vIntOn & 8))
    {
        z.irq = true;
        if (vIntOn & 4)                                 // For one instruction.
        {
            z80Run(z.t + 1);
            z.irq = false;
        }
        else
            vHold = true;
    }
    z80Run(t);
    z.t -= t;
    if (asLineNo < AS_LINES)
        vDraw(asLineNo);
    if (asLineNo == AS_LINES - 1)
        asReady = true;
    if (++asLineNo >= 262)
    {
        asLineNo = 0;
        asFrames++;
        if (inKnobRead < 9999)
            inKnobRead++;
    }
}

// ---------------------------------------------------------------------------
// The sound, as the AY's registers, by the line. Its clock is the NABU's: a tone's half is (master + 1) * (tone + 1) clocks,
// the AY's 8 times its period.
// ---------------------------------------------------------------------------
#define SND_RING        2048
#define SND_HZ          15734
#define SND_AHEAD       340
static uint32_t       sndRing[SND_RING];                // Line << 16 | register << 8 | value.
static volatile uint32_t sndIn, sndOut;
static volatile uint16_t sndMade, sndPlayed;            // Lines.
static volatile bool  sndGo;
static uint8_t        sndHas[16];
static uint8_t        sVol[16];                         // Its volume, a straight line, as the AY's.
static uint32_t       sTime;                            // The clock that vibrato and noise share, in 64ths of the CPU's: 16.16.
static uint16_t       sNoise;
static uint8_t        sWas;                             // The master oscillator's length in the last line.

static void AS_HOT sndPut(uint8_t reg, uint8_t v)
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

static void sndTables(void)
{
    static const uint16_t vol[16] = { 0, 10, 15, 22, 31, 46, 64, 107, 127, 205, 292, 373, 493, 635, 806, 1000 };
    for (int i = 0; i < 16; i++)
    {
        int best = 9999;
        for (int a = 0; a < 16; a++)
            if (abs(vol[a] - i * 1000 / 15) < best)
            {
                best = abs(vol[a] - i * 1000 / 15);
                sVol[i] = (uint8_t)a;
            }
    }
}

static inline void sNoiseStep(void)
{
    sNoise = (uint16_t)(sNoise << 1 | (~(sNoise >> 14 ^ sNoise >> 13) & 1));
}

static uint8_t AS_HOT sTurned(uint8_t v)                // Its bits the other way.
{
    v = (uint8_t)(v >> 4 | v << 4);
    v = (uint8_t)((v & 0xCC) >> 2 | (v & 0x33) << 2);
    return (uint8_t)((v & 0xAA) >> 1 | (v & 0x55) << 1);
}

static void sTone(int n, uint32_t half)                 // Half a wave: so many clocks.
{
    uint32_t p = (half + 4) >> 3;
    p = p > 4095 ? 4095 : p < 1 ? 1 : p;
    sndPut((uint8_t)(n * 2), (uint8_t)p);
    sndPut((uint8_t)(n * 2 + 1), (uint8_t)(p >> 8));
}

static void AS_HOT sLine(void)                          // After each line.
{
    sTime += 116480;                                    // 113.75 / 64.
    sndMade++;
    if (sReg[5] & 0x10)                                 // Noise moves the tones: every fourth line what they are now.
    {
        if (!sNew && (sndMade & 3) != 0)
            return;
        for (int n = 0; n < 3; n++)
        {
            int      t = sReg[1 + n] + 1, k = t > 16 ? 16 : t;
            uint32_t sum = 0;
            for (int i = 0; i < k; i++)
            {
                sNoiseStep();
                sum += 256u - (uint8_t)((uint8_t)~sReg[0] + (sTurned((uint8_t)(sNoise >> 7)) & sReg[7]));
            }
            sTone(n, sum * (uint32_t)t / (uint32_t)k);
        }
        sWas = 0;
    }
    else
    {
        uint32_t c = sTime >> 16;
        uint8_t  m = (uint8_t)~sReg[0];
        if (!((c >> (sReg[4] >> 6)) & 0x200))
            m = (uint8_t)(m + (sReg[4] & 0x3F));
        if (!sNew && m == sWas)
            return;
        sWas = m;
        for (int n = 0; n < 3; n++)
            sTone(n, (256u - m) * (sReg[1 + n] + 1u));
    }
    if (!sNew)
        return;
    sNew = false;
    uint8_t v[3] = { sReg[6] & 15, sReg[6] >> 4, sReg[5] & 15 }, mix = 0x40 | 0x38, noise = (sReg[5] & 0x20) ? sReg[7] >> 4 : 0;
    if (noise != 0)                                     // It has the voice that is silent; else the one that is as loud, or nearly.
    {
        int at = 2;
        for (int i = 1; i >= 0 && v[at] != 0; i--)
            if (v[i] == 0 || abs(v[i] - noise) < abs(v[at] - noise))
                at = i;
        mix &= (uint8_t)~(8 << at);
        if (v[at] == 0)
        {
            mix |= (uint8_t)(1 << at);
            v[at] = noise;
        }
        else
            v[at] = v[at] > noise ? v[at] : noise;
    }
    sndPut(6, 4);
    sndPut(7, mix);
    for (int i = 0; i < 3; i++)
        sndPut((uint8_t)(8 + i), sVol[v[i]]);
}

// ---------------------------------------------------------------------------
// The keypad: its four columns from the right, and in each the rows from the top
// ---------------------------------------------------------------------------
#define KP(col, row)    ((col) << 3 | (row))
enum
{
    KP_DIV = KP(0, 1), KP_PERCENT = KP(0, 0), KP_MUL = KP(0, 2), KP_MINUS = KP(0, 3), KP_PLUS = KP(0, 4), KP_EQUALS = KP(0, 5),
    KP_DOWN = KP(1, 0), KP_CH = KP(1, 1), KP_9 = KP(1, 2), KP_6 = KP(1, 3), KP_3 = KP(1, 4), KP_POINT = KP(1, 5),
    KP_UP = KP(2, 0), KP_MS = KP(2, 1), KP_8 = KP(2, 2), KP_5 = KP(2, 3), KP_2 = KP(2, 4), KP_0 = KP(2, 5),
    KP_C = KP(3, 0), KP_MR = KP(3, 1), KP_7 = KP(3, 2), KP_4 = KP(3, 3), KP_1 = KP(3, 4), KP_CE = KP(3, 5),
    KP_NONE = 0xFF
};

static bool asBasic;                                    // The keys are BASIC's: letters by its shifts.

// A key of the NABU's as the keypad's, and the one before it (a shift): NONE without.
static bool asKeyFor(uint8_t b, uint8_t *key, uint8_t *mod)
{
    // As its overlay has them: from the key at the top right down, column by column. ~ is nothing.
    static const char *const by[4] = {                  // Alone, then after green, red, blue.
        "~*-+=~" "~963~~" "~8520~" "\r741 ~", "~JV&#~" "~GS^(~" "~DP_<~" "~AMY$~",
        "[KW@%~" "~HT.;~" "/EQ'\"~" "~BNZ,~", "]LX*:~" "~IU~)~" "\\FR~>~" "~CO!?~"
    };
    static const uint8_t mods[4] = { KP_NONE, KP_CE, KP_0, KP_POINT };
    static const char is[] = "0123456789.+-*/=%";
    static const uint8_t to[] = { KP_0, KP_1, KP_2, KP_3, KP_4, KP_5, KP_6, KP_7, KP_8, KP_9, KP_POINT, KP_PLUS, KP_MINUS, KP_MUL, KP_DIV, KP_EQUALS, KP_PERCENT };
    *mod = KP_NONE;
    if (b == '\n')
        b = '\r';
    if (b >= 'a' && b <= 'z')
        b = (uint8_t)(b - 32);
    if (asBasic)
    {
        if (b == 8 || b == 0x7F)     { *key = KP_3; return true; }      // ERASE.
        if (b == 0x1B)               { *key = KP_DOWN; return true; }   // HALT.
        if (b == 9)                  { *key = KP_EQUALS; return true; } // WORDS: the next key is one.
        if (b == '/')                { *key = KP_PERCENT; return true; }
        for (int s = 0; s < 4; s++)
            for (int i = 0; i < 24; i++)
                if (by[s][i] == (char)b && b != '~')
                {
                    *key = (uint8_t)KP(i / 6, i % 6);
                    *mod = mods[s];
                    return true;
                }
        return false;
    }
    for (int i = 0; is[i] != 0; i++)
        if (is[i] == (char)b)
        {
            *key = to[i];
            return true;
        }
    switch (b)
    {
        case '\r': *key = KP_EQUALS; return true;
        case 'C':  *key = KP_C; return true;
        case 8: case 0x7F: case 'E': *key = KP_CE; return true;
        case 'X':  *key = KP_MUL; return true;
        case 'S':  *key = KP_MS; return true;
        case 'R':  *key = KP_MR; return true;
        case 'H':  *key = KP_CH; return true;
        case 'U':  *key = KP_UP; return true;
        case 'D':  *key = KP_DOWN; return true;
        default:   return false;
    }
}

static uint8_t kTap[12], kTaps, kTapAge, kRest;         // Keys that are pressed one after another; pictures of nothing after them.
static uint8_t kHeldOn;
static char    kLine[120];                              // BASIC's line as it was typed: a word is one, 1.
static int     kLineN;

static void asTap(uint8_t key, uint8_t mod)
{
    if (mod != KP_NONE && kTaps < sizeof(kTap))
        kTap[kTaps++] = mod;
    if (kTaps < sizeof(kTap))
        kTap[kTaps++] = key;
}

static void asKeyFrame(void)                            // Each picture: a key is down for 5, up for 4.
{
    memset(inKeys, 0, sizeof(inKeys));
    if (kTaps == 0)
    {
        kRest -= kRest != 0;
        return;
    }
    if (kTapAge < 5)
        inKeys[kTap[0] >> 3] |= (uint8_t)(1 << (kTap[0] & 7));
    if (++kTapAge >= 9)
    {
        kTapAge = 0;
        kTaps--;
        memmove(kTap, kTap + 1, sizeof(kTap) - 1);
    }
}

// Typing. BASIC knows its words by a key of their own only (WORDS and the key): one that is spelled out becomes that, but
// not between quotes. Its keys are missed while it writes: a rest after a word, and after GO.
static void asType(uint8_t b)
{
    static const struct { char is[7]; uint8_t key; } word[] = {
        { "LIST", KP_PERCENT }, { "NEXT", KP_DIV }, { "IF", KP_MUL }, { "GOTO", KP_MINUS }, { "PRINT", KP_PLUS }, { "RUN", KP_DOWN }, { "STEP", KP_CH },
        { "RND", KP_9 }, { "BOX", KP_6 }, { "TO", KP_MS }, { "RETURN", KP_8 }, { "LINE", KP_5 }, { "INPUT", KP_2 }, { "FOR", KP_MR }, { "GOSUB", KP_7 }, { "CLEAR", KP_4 }
    };
    uint8_t key, mod;
    if (b >= 'a' && b <= 'z')
        b = (uint8_t)(b - 32);
    if (asBasic && b == ' ' && kLineN > 0 && kLine[kLineN - 1] == 1)
    {
        kLine[kLineN - 1] = 2;                          // The word has written its space.
        return;
    }
    if (!asKeyFor(b, &key, &mod))
        return;
    if (!asBasic)
    {
        asTap(key, mod);
        return;
    }
    if (b == '\r' || b == '\n' || b == 0x1B)
    {
        kLineN = 0;
        kRest  = 40;
    }
    else if (b == 8 || b == 0x7F)
        kLineN -= kLineN > 0;
    else if (b >= ' ')
    {
        int from = kLineN, quotes = 0;
        if (kLineN >= (int)sizeof(kLine) - 1)
            kLineN = from = 0;
        kLine[kLineN++] = (char)b;
        while (from > 0 && kLine[from - 1] >= 'A' && kLine[from - 1] <= 'Z')
            from--;
        for (int i = 0; i < kLineN; i++)
            quotes += kLine[i] == '"';
        for (int i = 0; i < 16 && !(quotes & 1); i++)
        {
            int n = (int)strlen(word[i].is);
            if (n != kLineN - from || memcmp(kLine + from, word[i].is, (size_t)n) != 0)
                continue;
            for (int k = 1; k < n; k++)
                asTap(KP_3, KP_NONE);                   // ERASE.
            asTap(word[i].key, KP_EQUALS);
            kLineN = from;
            kLine[kLineN++] = 1;
            kRest = 14;
            return;
        }
    }
    asTap(key, mod);
}

// ---------------------------------------------------------------------------
// Its power, and the file
// ---------------------------------------------------------------------------
static uint32_t asCrc(const uint8_t *p, uint32_t n)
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

static void asPower(void)
{
    memset(asRam, 0, sizeof(asRam));
    if (asMore != NULL)
        memset(asMore + 0x5000, 0, 0xB000);
    memset(vCol, 0, sizeof(vCol));
    vSplit = vBack = vBlank = vIntVec = vIntOn = vIntLine = 0;
    mCtl = mXor = mTurn = mLast = mHit = mInk[0] = mInk[1] = 0;
    memset(sReg, 0, sizeof(sReg));
    memset(sndHas, 0xFF, sizeof(sndHas));
    sndOut   = sndIn;
    sNew     = true;
    sNoise   = 0;
    sTime    = 0;
    kTaps    = kTapAge = kRest = kHeldOn = 0;
    kLineN   = 0;
    asFrames = 0;
    asLineNo = 0;
    asQuarter = 0;
    vHold    = false;
    for (int i = 0; i < 4; i++)
        zDel[i] = zNone;
    asMap();
#ifdef AS_FUJI
    if (mbOn)
        mbStart();
#endif
    z80Reset();
}

// The cartridge into asCart, from a file of size bytes that is one, or a zip's (unpacked after it, room bytes in all).
static const char *asOpen(uint8_t *file, uint32_t size, uint32_t room)
{
    const uint8_t *d = file;
    uint32_t       n = size;
    memset(asCart, 0xFF, 0x2000);
    asBasic = false;
#ifdef AS_FUJI
    mbOn    = false;
    asPages = 0;
    if (size >= 0x2000 && size <= 0x2000 + 110 * 0x1000 && (size & 0xFFF) == 0 && memcmp(file + 0x1CFC, "FUJI", 4) == 0)
    {
        memcpy(asCart, file, 0x2000);
        asFile  = file;
        asPages = (uint8_t)(size > 0x2000 ? size >> 12 : 0);
        mbOn    = true;
        AS_LOG("Astrocade: a FujiNet program, %u bytes", (unsigned)size);
        return NULL;
    }
#endif
    if (size == 0)
        return NULL;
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
            if (n >= 0x400 && n <= 0x2000 && from + 30 <= size && at + n <= room)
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
            return "No Astrocade cartridge in it:";
    }
    if (n < 0x400 || n > 0x2000)
        return "Not an Astrocade cartridge:";
    if (n == 0x2000 && d[0] == 0 && d[1] == 0xF3 && d[2] == 0xAF)
        return "That is the console's own ROM:";
    memcpy(asCart, d, n);
    uint32_t crc = asCrc(d, n);
    asBasic = crc == 0x70514687 || crc == 0x90E276AA || crc == 0xE1C30EDE;      // AstroBASIC, Bally BASIC, a coloured one.
    AS_LOG("Astrocade: cartridge %u bytes, crc %08x%s", (unsigned)n, (unsigned)crc, asBasic ? ", BASIC" : "");
    return NULL;
}

#ifndef AS_BARE
// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_AstroFrame(void);

static const uint16_t asRgb[256] = {                     // The colours, 0RGB: 32 hues (the first is grey), 8 lights each.
    0x000, 0x222, 0x444, 0x666, 0x888, 0xAAA, 0xCCC, 0xEEE, 0x20F, 0x40F, 0x60F, 0x82F, 0xA4F, 0xC6F, 0xE8F, 0xFAF,
    0x40F, 0x60F, 0x80F, 0xA1F, 0xC3F, 0xE5F, 0xF7F, 0xF9F, 0x60E, 0x80F, 0xA0F, 0xC0F, 0xE2F, 0xF4F, 0xF6F, 0xF8F,
    0x80C, 0xA0E, 0xC0F, 0xE0F, 0xF2F, 0xF4F, 0xF6F, 0xF8F, 0x90A, 0xB0C, 0xD0E, 0xF0F, 0xF1F, 0xF3F, 0xF5F, 0xF7F,
    0xA07, 0xC09, 0xE0B, 0xF0D, 0xF1F, 0xF3F, 0xF5F, 0xF7F, 0xB03, 0xD05, 0xF07, 0xF09, 0xF2B, 0xF4D, 0xF6F, 0xF8F,
    0xB00, 0xD02, 0xF04, 0xF06, 0xF28, 0xF4A, 0xF6C, 0xF8E, 0xB00, 0xD00, 0xF01, 0xF13, 0xF35, 0xF57, 0xF79, 0xF9B,
    0xA00, 0xC00, 0xE00, 0xF20, 0xF41, 0xF63, 0xF85, 0xFA7, 0x900, 0xB00, 0xD10, 0xF30, 0xF50, 0xF70, 0xF92, 0xFB4,
    0x800, 0xA00, 0xC20, 0xE40, 0xF60, 0xF80, 0xFA0, 0xFC2, 0x600, 0x820, 0xA40, 0xC60, 0xE80, 0xFA0, 0xFC0, 0xFE0,
    0x410, 0x630, 0x850, 0xA70, 0xC90, 0xEB0, 0xFD0, 0xFF0, 0x220, 0x440, 0x660, 0x880, 0xAA0, 0xCC0, 0xEE0, 0xFF0,
    0x030, 0x250, 0x470, 0x690, 0x8B0, 0xAD0, 0xCF0, 0xEF0, 0x040, 0x060, 0x280, 0x4A0, 0x6C0, 0x8E0, 0xAF0, 0xCF0,
    0x050, 0x070, 0x090, 0x2B0, 0x4D0, 0x6F0, 0x8F0, 0xAF0, 0x060, 0x080, 0x0A0, 0x0C0, 0x2E0, 0x4F0, 0x6F0, 0x8F0,
    0x060, 0x080, 0x0A0, 0x0C0, 0x0E0, 0x2F0, 0x4F0, 0x6F2, 0x070, 0x090, 0x0B0, 0x0D0, 0x0F0, 0x1F0, 0x3F2, 0x5F4,
    0x070, 0x090, 0x0B0, 0x0D0, 0x0F1, 0x0F3, 0x2F5, 0x4F7, 0x060, 0x080, 0x0A1, 0x0C3, 0x0E5, 0x0F7, 0x1F9, 0x3FB,
    0x060, 0x082, 0x0A4, 0x0C6, 0x0E8, 0x0FA, 0x1FC, 0x3FE, 0x053, 0x075, 0x097, 0x0B9, 0x0DB, 0x0FD, 0x1FF, 0x3FF,
    0x047, 0x069, 0x08B, 0x0AD, 0x0CF, 0x0EF, 0x2FF, 0x4FF, 0x03A, 0x05C, 0x07E, 0x09F, 0x0BF, 0x1DF, 0x3FF, 0x5FF,
    0x02C, 0x04E, 0x06F, 0x08F, 0x0AF, 0x2CF, 0x4EF, 0x6FF, 0x00E, 0x02F, 0x04F, 0x06F, 0x28F, 0x4AF, 0x6CF, 0x8EF,
    0x00F, 0x01F, 0x03F, 0x25F, 0x47F, 0x69F, 0x8BF, 0xADF, 0x00F, 0x00F, 0x22F, 0x44F, 0x66F, 0x88F, 0xAAF, 0xCCF
};

static uint8_t  asWide[AS_LINES][256];
static uint8_t  asKnobBy;                               // The knob: 0 the stick turns it too, 1 joystick 2 does, 2 only <<< and >>>.
static uint8_t  asTurning[2];                           // Pictures that a knob has been turning.
static uint8_t  asTrig;                                 // Pictures that the space bar's (a second button's) trigger lasts.
static int      sndTimer = -1;
static int      kNext = -1;

static void AS_HOT sndTick(void *ctx)                   // In the timer's interrupt: a line of it.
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

static void asQuiet(bool on)                            // The menu is there: no sound, and after it all of it again.
{
    sndOut = sndIn;
    memset(sndHas, 0xFF, sizeof(sndHas));
    sNew = true;
    if (on)
        for (int n = 0; n < 3; n++)
            NabuConsole_Psg(&nfwCpu, (uint8_t)(8 + n), 0);
}

static void asKnob(int n, bool left, bool right)        // To the right it is less. The longer the quicker.
{
    if (left == right)
    {
        asTurning[n] = 0;
        return;
    }
    asTurning[n] = (uint8_t)(asTurning[n] < 40 ? asTurning[n] + 1 : 40);
    int v = inKnob[n] + (left ? 1 : -1) * (2 + asTurning[n] / 5);
    inKnob[n] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static uint8_t asStick(uint8_t s)                       // As the handle has it: up, down, left, right, trigger.
{
    return (uint8_t)((s & NFW_UP ? 1 : 0) | (s & NFW_DOWN ? 2 : 0) | (s & NFW_LEFT ? 4 : 0) | (s & NFW_RIGHT ? 8 : 0) | (s & NFW_BTN_L ? 16 : 0));
}

static void asControls(t_Z80CPU *cpu)                   // Once in a picture.
{
    asKeyFrame();
    while (kTaps == 0 && kRest == 0)
    {
        int b = kNext >= 0 ? kNext : NabuConsole_Key();
        kNext = -1;
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
            kHeldOn |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            kHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0x84)                             // A joystick's button 2, let go.
            asTrig = 8;
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b == ' ' && !asBasic)
            asTrig = 8;
        else if (b < 0x80)
            asType((uint8_t)b);
    }
    uint8_t one = asStick(nfwStick(nfwSwap)), two = asStick(nfwStick(nfwSwap ^ 1)), k = kHeldOn;     // Right left up down >>> <<< NO YES.
    one |= (uint8_t)((k & 4 ? 1 : 0) | (k & 8 ? 2 : 0) | (k & 2 ? 4 : 0) | (k & 1 ? 8 : 0) | (k & 0xC0 ? 16 : 0));
    if (asTrig != 0)
    {
        asTrig--;
        one |= 16;
    }
    uint8_t by = asKnobBy == 0 ? one : asKnobBy == 1 ? two : 0;
    asKnob(0, (by & 4) || (k & 0x20), (by & 8) || (k & 0x10));
    if (asKnobBy == 1)
        two &= 16;                                      // (Its button is still player 2's.)
    asKnob(1, asKnobBy == 0 && (two & 4), asKnobBy == 0 && (two & 8));
    inHandle[0] = one;
    inHandle[1] = two;
}

#ifndef NABU_HOST
static struct { uint32_t us, max, frames, at; } asProf;
#endif

static void asRedraw(t_Z80CPU *cpu) { picRedraw(cpu); } // After the menu.

void AS_HOT NabuAstro_Line(t_Z80CPU *cpu)
{
    if (!asOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
#ifndef NABU_HOST
    uint32_t t0 = (uint32_t)time_us_64();
#endif
    int line = asLineNo;
    asLine();
    if (line < AS_LINES)
        vWiden(asWide[line], line);
    sLine();
    if (asReady)
    {
        asReady = false;
        memcpy(picBuf, asWide, sizeof(picBuf));
#ifdef PIC_TMS
        picTmsH = vBlank > 192 ? 204 : 192;
#endif
    }
#ifndef NABU_HOST
    uint32_t us = (uint32_t)time_us_64() - t0;
    asProf.us += us;
    asProf.max = us > asProf.max ? us : asProf.max;
#endif
    if (picY == 240)
    {
        picBorder = asWide[AS_LINES - 1][0];
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_AstroFrame();
#else
        if (++asProf.frames == 600)
        {
            uint32_t now = (uint32_t)time_us_64();
            AS_LOG("Astrocade: 600 frames in %u ms, %u%% of it the machine, a line %u us at most, sound %d ahead\r\n", (unsigned)((now - asProf.at) / 1000),
                   (unsigned)(asProf.us / ((now - asProf.at) / 100 + 1)), (unsigned)asProf.max, (int)(int16_t)(sndMade - sndPlayed));
            memset(&asProf, 0, sizeof(asProf));
            asProf.at = now;
        }
#endif
    }
    if (asLineNo == 0)
        asControls(cpu);
}

#ifndef NABU_HOST
void AS_HOT NabuAstro_Run(t_Z80CPU *cpu)
{
    NabuAstro_Line(cpu);
    picPace();
}
#endif

static void NabuAstro_Start(t_Z80CPU *cpu)
{
    memset(picBuf, 0, sizeof(picBuf));
    memset(asWide, 0, sizeof(asWide));
    memset(asNowhere, 0xFF, sizeof(asNowhere));
    z80Tables();
    sndTables();
    asPower();
    memcpy(picRgb, asRgb, sizeof(picRgb));
    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = AS_TOP;
    picTmsH   = 192;
#endif
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    picBorder  = 0;
    sndStart(cpu);
    asOn       = true;
    f18Restore = true;
}
#endif
