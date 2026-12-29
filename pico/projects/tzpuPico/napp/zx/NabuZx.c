// NabuZx.c - the ZX Spectrum 128K +2 for the NABU picoZ80 (zx.c: its plugin).
//   The Z80 by the T-state with the ULA's delays (NabuZxZ80.inl), 128K, the ULA's picture as the beam goes, the AY (the NABU's
//   own plays it) and the beeper (as the AY's volumes), tapes (NabuZxTape.inl), snapshots (NabuZxSnap.inl), and TR-DOS disks
//   on a Beta 128 (NabuZxDisk.inl). It is also a 48K or a Pentagon, whose time is another, for programs that are theirs.
//   zxPic, the TV's 240 lines of 256 dots: the screen and 24 lines of border above and below it; or with the borders at its
//   sides too, squeezed. 50 pictures a second, shown as the NABU's 60 have room.
//   Defined ZX_BARE it is the machine alone (a test's).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#ifndef ZX_BARE
#include "napp_fw.h"

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#endif
#include "NabuZip.inl"

#if defined(__arm__)
#define ZX_HOT          __attribute__((section(".time_critical.zx")))
#else
#define ZX_HOT
#endif
#ifndef ZX_LOG
#define ZX_LOG(...)     ((void)0)
#endif

#define ZX_LINES        240

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
enum { ZX_128, ZX_48, ZX_PENTAGON };
// Its time. A line here starts 24 T-states before the screen's first dot; the frame's interrupt is in line 0, at intAt.
static const struct { uint16_t line, lines, intAt, intLen, first; bool waits; } zxTimes[3] = {
    { 228, 311, 26, 36, 63, true }, { 224, 312, 24, 32, 64, true }, { 224, 320, 180, 36, 81, false }
};
static uint8_t        zxModel;
static uint16_t       zxT = 228, zxLinesAll = 311, zxFirst = 63;

static bool           zOn, zxReady;
static uint8_t        zxNear[4][0x4000];                // Banks 5, 2, 0 and 7; the others in PSRAM.
static uint8_t       *zxFar;                            // 64K: 1, 3, 4, 6.
static uint8_t       *zxBank[8];
static const uint8_t *zxRoms;                           // The +2's: its editor's 16K, BASIC's.
static const uint8_t *zxOld;                            // The 48K's own BASIC, 16K; NULL: the +2's, which is nearly the same.
static const uint8_t *zxTrdos;                          // TR-DOS's 16K; NULL: not there.
static uint8_t       *zxScratch;                        // 48K, for a snapshot.
static const uint8_t *zRdP[16];                         // By 4K, biased: zRdP[a >> 12][a].
static uint8_t       *zWrP[16];
static uint8_t        zNowhere[0x4000]
#ifdef __arm__
__attribute__((section(".psram.zx")))
#endif
;                                                       // What is written to the ROM.
static bool           zSeen[4];                         // The picture's bank is there.
static uint8_t        zx7ffd, zxBorder, zxFe;
static bool           zxBeta;                           // TR-DOS's ROM is at 0000, and its ports are there.
static uint8_t        zxPic[ZX_LINES][256];
static uint32_t       zxFrames;
static int64_t        zxBase;                           // T-states before this line.
static int            zxLineNo;

static uint8_t        zxAy, ayShadow[16];
static uint8_t        zxKeys[8];                        // 1: down.
static uint8_t        zxPad;                            // The Kempston: right left down up fire.
static bool           zxKempston = true;
static uint8_t        zxWide;                           // 0: the screen, 1: with the borders at its sides.

static const uint8_t  zNone[400];
static uint8_t        zLate[400];                       // The ULA's delays in a line of the screen.
static bool           zLateNow;                         // This is one.
static uint16_t       zTrapAt, zTrapN;                  // Opcodes from here on, so many, are looked at (zTrapped).

static void ZX_HOT zxPut(uint16_t a, uint8_t v);
static uint8_t ZX_HOT zxIn(uint16_t port);
static void ZX_HOT zxOut(uint16_t port, uint8_t v);
static void ZX_HOT zTrapped(void);

#define ZGET(a)         (zRdP[(uint16_t)(a) >> 12][(uint16_t)(a)])
#define ZPUT(a, v)      zxPut(a, v)
#define ZIN(p)          zxIn(p)
#define ZOUT(p, v)      zxOut(p, v)
#define ZACK()          0xFF
#define ZTRAP()         do { if (__builtin_expect((uint16_t)(z.pc - zTrapAt) < zTrapN, 0)) zTrapped(); } while (0)
#define Z_HOT           ZX_HOT
#include "zx/NabuZxZ80.inl"

static inline uint8_t zxPeek(uint16_t a)          { return ZGET(a); }
static inline void zxPoke(uint16_t a, uint8_t v)  { zxPut(a, v); }
static inline int64_t zxTime(void)                { return zxBase + z.t; }
static inline bool zxLocked(void)                 { return zxModel == ZX_48 || (zx7ffd & 0x20) != 0; }

#include "zx/NabuZxTape.inl"
#include "zx/NabuZxDisk.inl"

static void ZX_HOT zDelays(void)
{
    const uint8_t *late = zLateNow ? zLate : zNone;
    zDel[1] = late;
    zDel[3] = zxModel == ZX_128 && (zx7ffd & 1) ? late : zNone;
}

#ifdef ZX_FUJI
// A FujiNet's card: its window over the ROM (port 2A3B, bit 0), four 4K pages: 283B the second, 293B the third; the last is its memory. 48h is the
// mailbox, C0h to DFh 128K of memory of its own; where it has its ROM there is the Spectrum's.
static bool           zfIn;
static uint8_t        zfPage[4] = { 0, 1, 2, 0xC0 };
static uint8_t       *zfMem;                            // Its memory; NULL: none.
static void ZX_HOT zfWindow(void)
{
    zSeen[0] = zfIn;
    for (int i = 0; zfIn && i < 4; i++)
        if (zfPage[i] == 0x48)
            zRdP[i] = mbMem - i * 0x1000;
        else if (zfPage[i] >= 0xC0 && zfPage[i] < 0xE0 && zfMem != NULL)
            zRdP[i] = zWrP[i] = zfMem + (zfPage[i] - 0xC0) * 0x1000 - i * 0x1000;
}
static void ZX_HOT zfWrite(uint16_t a, uint8_t v)
{
    if (zfPage[a >> 12] != 0x48)
        zWrP[a >> 12][a] = v;
    else if ((a & 0xF80) == 0x500 || (a & 0xF80) == 0x600)  // Its registers.
        mbReg((uint8_t)(a & 0x7F), v);
    else if ((a & 0xF00) == 0x700)
        mbTx(v);
}
#endif

static void ZX_HOT zMap(void)
{
    const uint8_t *rom = zxBeta ? zxTrdos : zxModel == ZX_48 && zxOld != NULL ? zxOld : zxModel == ZX_48 || (zx7ffd & 0x10) ? zxRoms + 0x4000 : zxRoms;
    int            b = zx7ffd & 7, seen = (zx7ffd & 8) ? 7 : 5;
    bool           basic = !zxBeta && rom != zxRoms;
    uint8_t *to[4] = { zNowhere, zxBank[5] - 0x4000, zxBank[2] - 0x8000, zxBank[b] - 0xC000 };
    for (int i = 0; i < 16; i++)
        zRdP[i] = zWrP[i] = to[i >> 2];
    for (int i = 0; i < 4; i++)
        zRdP[i] = rom;
    zSeen[1] = seen == 5;
    zSeen[3] = seen == b;
    zTrapN   = 0;
    if (zxBeta)                                         // It goes as something above it runs.
    {
        zTrapAt = 0x4000;
        zTrapN  = 0xC000;
    }
    else if (basic && tpImg != NULL)                    // The ROM's loader.
    {
        zTrapAt = 0x056B;
        zTrapN  = 1;
    }
    else if (basic && zxTrdos != NULL)
    {
        zTrapAt = 0x3D00;
        zTrapN  = 0x100;
    }
#ifdef ZX_FUJI
    zfWindow();
#endif
    zDelays();
}

static void ZX_HOT zTrapped(void)
{
    if (zTrapN == 1)
        tpTrap();
    else
    {
        zxBeta = !zxBeta;
        zMap();
    }
}

static void zxModelSet(int m)
{
    zxModel    = (uint8_t)m;
    zxT        = zxTimes[m].line;
    zxLinesAll = zxTimes[m].lines;
    zxFirst    = zxTimes[m].first;
    memset(zLate, 0, sizeof(zLate));
    if (zxTimes[m].waits)
        for (int i = 0; i < 128; i++)
            zLate[23 + i] = (i & 7) < 6 ? (uint8_t)(6 - (i & 7)) : 0;
    zMap();
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static uint32_t       uMask[16];                        // Four dots, as bytes FF or 0.
static uint8_t        uLine[40 * 8];                    // The line: cells -4 to 35.
static int            uAt, uFrom, uTo;                  // The next cell to be made; where they begin and end.
static int            uY;                               // The picture's line, < 0 or >= 240: not seen.
static bool           uScreen, uDone;                   // It has the screen in it; nothing of it is left to make.
static const uint8_t *uBits, *uAttr;

static void ZX_HOT uNow(int32_t t)                      // The beam is at t: what is before it is made.
{
    int to = (int)(t - 24) >> 2;
    if (uDone || to <= uAt)
        return;
    if (to >= uTo)
    {
        to = uTo;
        uDone = true;
    }
    uint32_t border = zxBorder * 0x01010101u;
    uint32_t *p = (uint32_t *)(uLine + (uAt + 4) * 8);
    for (; uAt < to; uAt++, p += 2)
        if (uScreen && (unsigned)uAt < 32)
        {
            uint8_t  a = uAttr[uAt], b = uBits[uAt];
            uint32_t ink = (a & 7u) | ((a >> 3) & 8u), paper = (a >> 3) & 15u;
            if ((a & 0x80) && (zxFrames & 16))
                b = (uint8_t)~b;
            ink   = (ink ^ paper) * 0x01010101u;
            paper = paper * 0x01010101u;
            p[0] = paper ^ (uMask[b >> 4] & ink);
            p[1] = paper ^ (uMask[b & 15] & ink);
        }
        else
            p[0] = p[1] = border;
}

static void ZX_HOT uStart(void)                         // Line zxLineNo begins.
{
    int  y = zxLineNo - zxFirst;
    bool late = y >= 0 && y < 192;
    uY      = y + 24;
    uScreen = late;
    uFrom   = zxWide ? -4 : 0;
    uTo     = zxWide ? 36 : 32;
    uAt     = uFrom;
    uDone   = uY < 0 || uY >= ZX_LINES;
    if (late)
    {
        const uint8_t *v = zxBank[(zx7ffd & 8) ? 7 : 5];
        uBits = v + (((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2));
        uAttr = v + 0x1800 + ((y >> 3) << 5);
    }
    if (late != zLateNow)
    {
        zLateNow = late;
        zDelays();
    }
}

// 320 dots as 256: of five, one goes that is as the one before it (the middle one if none is): thin lines stay.
static void ZX_HOT uSqueeze(uint8_t *to, const uint8_t *from)
{
    for (int i = 0; i < 64; i++, from += 5, to += 4)
    {
        int out = from[2] == from[1] ? 2 : from[3] == from[2] ? 3 : from[1] == from[0] ? 1 : from[4] == from[3] ? 4 : 2, k = 0;
        for (int j = 0; j < 5; j++)
            if (j != out)
                to[k++] = from[j];
    }
}

static void ZX_HOT uEnd(void)
{
    if (uY < 0 || uY >= ZX_LINES)
        return;
    uNow(1000);
    if (zxWide)
        uSqueeze(zxPic[uY], uLine);
    else
        memcpy(zxPic[uY], uLine + 32, 256);
    if (uY == ZX_LINES - 1)
        zxReady = true;
}

static void ZX_HOT zxPut(uint16_t a, uint8_t v)
{
    if (zSeen[a >> 14])
    {
#ifdef ZX_FUJI
        if (a < 0x4000)
        {
            zfWrite(a, v);
            return;
        }
#endif
        if ((a & 0x3FFF) < 0x1B00)
            uNow(z.t);
    }
    zWrP[a >> 12][a] = v;
}

// ---------------------------------------------------------------------------
// The sound: the AY's registers, and the beeper as volumes of voices that are silent, by the line.
// ---------------------------------------------------------------------------
#define SND_RING        2048
#define SND_HZ          15558
#define SND_AHEAD       340
static uint32_t       sndRing[SND_RING];                // Line << 16 | register << 8 | value.
static volatile uint32_t sndIn, sndOut;
static volatile uint16_t sndMade, sndPlayed;            // Lines.
static volatile bool  sndGo;
static uint8_t        sndHas[16];
static uint8_t        bpPair[33], bpOne[33];            // A level as two voices' volumes; as one's.
static uint8_t        bpFree, bpVoices;                 // Voices that the AY's program leaves silent; that are the beeper's.
static uint8_t        bpWas, bpLevel;                   // The level of the last line; of now.
static uint16_t       bpQuiet = 9999;                   // Lines since it changed.
static int32_t        bpAcc, bpAt;

static void sndTables(void)
{
    static const uint16_t vol[16] = { 0, 10, 15, 22, 31, 46, 64, 107, 127, 205, 292, 373, 493, 635, 806, 1000 };
    for (int i = 0; i <= 32; i++)
    {
        int want = i * 1270 / 32, best = 9999, one = 9999;
        for (int a = 0; a < 14; a++)
        {
            for (int b = 0; b <= a; b++)
                if (abs(vol[a] + vol[b] - want) < best)
                {
                    best = abs(vol[a] + vol[b] - want);
                    bpPair[i] = (uint8_t)(a | (b << 4));
                }
            if (abs(vol[a] - want / 2) < one)
            {
                one = abs(vol[a] - want / 2);
                bpOne[i] = (uint8_t)a;
            }
        }
    }
    for (int i = 0; i < 16; i++)
        uMask[i] = (i & 8 ? 0xFFu : 0) | (i & 4 ? 0xFF00u : 0) | (i & 2 ? 0xFF0000u : 0) | (i & 1 ? 0xFF000000u : 0);
}

static void ZX_HOT sndPut(uint8_t reg, uint8_t v)
{
    if (reg != 13 && sndHas[reg] == v)
        return;
    uint32_t in = sndIn;
    if (in - sndOut >= SND_RING)
        return;
    sndHas[reg] = v;
    sndRing[in % SND_RING] = (uint32_t)sndMade << 16 | (uint32_t)reg << 8 | v;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    sndIn = in + 1;
}

static void sndMixer(void)
{
    sndPut(7, (uint8_t)((ayShadow[7] & 0x3F) | bpVoices | (bpVoices << 3) | 0x40));
}

static void ZX_HOT bpPlay(int level)                    // 0-32.
{
    int a = bpVoices & 1 ? 0 : bpVoices & 2 ? 1 : 2, b = bpVoices & 4 ? 2 : 1;
    if (bpVoices == 0)
        return;
    if (bpVoices == 1 || bpVoices == 2 || bpVoices == 4)
    {
        sndPut((uint8_t)(8 + a), bpOne[level]);
        return;
    }
    sndPut((uint8_t)(8 + a), bpPair[level] & 15);
    sndPut((uint8_t)(8 + b), bpPair[level] >> 4);
}

static void bpTake(bool on)                             // The beeper takes up to two voices that are free; or gives them back.
{
    uint8_t was = bpVoices, want = 0;
    if (on)
        for (int i = 2, n = 0; i >= 0 && n < 2; i--)
            if (bpFree & (1 << i))
            {
                want |= (uint8_t)(1 << i);
                n++;
            }
    if (want == was)
        return;
    bpVoices = want;
    sndMixer();
    for (int i = 0; i < 3; i++)
        if ((was & ~want) & (1 << i))
            sndPut((uint8_t)(8 + i), ayShadow[8 + i] & 31);
    if (want != 0)
        bpPlay(bpWas);
}

// Its clock is 1.773 MHz, the NABU's AY has 1.790: periods 1/107 longer.
static void ZX_HOT sndReg(uint8_t reg, uint8_t v)
{
    uint32_t p;
    switch (reg)
    {
        case 0: case 1: case 2: case 3: case 4: case 5:
            reg &= 6;
            p = ayShadow[reg] | ((ayShadow[reg + 1] & 15) << 8);
            p += (p + 53) / 107;
            p = p > 4095 ? 4095 : p;
            sndPut(reg, (uint8_t)p);
            sndPut((uint8_t)(reg + 1), (uint8_t)(p >> 8));
            break;
        case 6:
            sndPut(6, v & 31);
            break;
        case 7:
            sndMixer();
            break;
        case 8: case 9: case 10:
        {
            uint8_t bit = (uint8_t)(1 << (reg - 8));
            if (v & 31)
                bpFree &= (uint8_t)~bit;
            else
                bpFree |= bit;
            if (bpVoices & bit)
            {
                if ((v & 31) == 0)
                    break;
                bpTake(true);                           // Another one, if there is any.
            }
            sndPut(reg, v & 31);
            break;
        }
        case 11: case 12:
            p = ayShadow[11] | (ayShadow[12] << 8);
            p += (p + 53) / 107;
            p = p > 65535 ? 65535 : p;
            sndPut(11, (uint8_t)p);
            sndPut(12, (uint8_t)(p >> 8));
            break;
        case 13:
            sndPut(13, v & 15);
            break;
        default:
            break;
    }
}

static void ZX_HOT zxAyWrite(uint8_t reg, uint8_t v)
{
    ayShadow[reg & 15] = v;
    sndReg(reg & 15, v);
}

static void ZX_HOT bpEdge(uint8_t level)                // 0-32, from now on.
{
    if (level == bpLevel)
        return;
    bpAcc  += bpLevel * (z.t - bpAt);
    bpAt    = z.t;
    bpLevel = level;
}

static void ZX_HOT bpLine(void)                         // The line's end: its mean is what is heard.
{
    bpAcc += bpLevel * (zxT - bpAt);
    int level = (bpAcc + zxT / 2) / zxT;
    level = level < 0 ? 0 : level > 32 ? 32 : level;
    bpAcc = 0;
    bpAt  = 0;
    sndMade++;
    if (level != bpWas)
    {
        bpWas = (uint8_t)level;
        if (bpQuiet >= 8000)
            bpTake(true);
        bpQuiet = 0;
        bpPlay(level);
    }
    else if (bpQuiet < 9999 && ++bpQuiet == 8000)       // Half a second of nothing.
        bpTake(false);
}

// ---------------------------------------------------------------------------
// The ports
// ---------------------------------------------------------------------------
static inline void ZX_HOT zIoTime(uint16_t port, bool late)     // The ULA's delays: before what it does (1 T-state), and after (3).
{
    const uint8_t *d = zDel[port >> 14];
    if (!late)
    {
        z.t += d[z.t] + 1;
        return;
    }
    if (!(port & 1))
        z.t += (zLateNow ? zLate[z.t] : 0) + 3;
    else
        for (int i = 0; i < 3; i++)
            z.t += d[z.t] + 1;
}

static bool zxFor128;                                   // Its name says so: "(128K)".
static bool zxLoose;                                    // 48 BASIC with the 128's memory: a real one has it locked, and some 48K games write to such a port by chance (Atic Atac).

static void ZX_HOT zxPort7ffd(uint8_t v)
{
    if (zxModel == ZX_48 || (zx7ffd & 0x20))
        return;
    if ((v ^ zx7ffd) & 8)
    {
        uNow(z.t);
        const uint8_t *from = zxBank[(zx7ffd & 8) ? 7 : 5], *to = zxBank[(v & 8) ? 7 : 5];
        if (uBits != NULL)
        {
            uBits = to + (uBits - from);
            uAttr = to + (uAttr - from);
        }
    }
    zx7ffd = v;
    zMap();
}

static void ZX_HOT zxOut(uint16_t port, uint8_t v)
{
    zIoTime(port, false);
    if (zxBeta && (port & 3) == 3)
        bdOut((uint8_t)port, v);
#ifdef ZX_FUJI
    else if (port == 0x2A3B || port == 0x283B || port == 0x293B)
    {
        if (port == 0x2A3B)
            zfIn = (v & 1) != 0;
        else
            zfPage[port == 0x283B ? 1 : 2] = v;
        zMap();
    }
#endif
    else
    {
        if (!(port & 1))
        {
            if ((v & 7) != zxBorder)
            {
                uNow(z.t);
                zxBorder = v & 7;
            }
            zxFe = v;
            bpEdge((uint8_t)((v & 16 ? 26 : 0) + (v & 8 ? 6 : 0)));
        }
        if (!(port & 0x8002) && zxModel != ZX_48 && (!zxLoose || port == 0x7FFD || ((port & 0xFF) == 0xFD && !(v & 0x20))))
            zxPort7ffd(v);
        if ((port & 0x8002) == 0x8000)                  // (A 48K has one too: many had an interface with it.)
        {
            if (port & 0x4000)
                zxAy = v;
            else if (zxAy < 16)
                zxAyWrite(zxAy, v);
        }
    }
    zIoTime(port, true);
}

static uint8_t ZX_HOT zxIn(uint16_t port)
{
    uint8_t v = 0xFF;
    zIoTime(port, false);
    zIoTime(port, true);
    if (zxBeta && (port & 3) == 3)
        return bdIn((uint8_t)port);
#ifdef ZX_FUJI
    if (port == 0x2A3B)
        return zfIn ? 0xA1 : 0xA0;
#endif
    if (!(port & 1))
    {
        for (int i = 0; i < 8; i++)
            if (!(port & (0x100 << i)))
                v &= (uint8_t)~zxKeys[i];
        bool ear = (zxFe & 0x10) != 0;                  // (With no tape: what goes out comes in.)
        if (tpImg != NULL)
        {
            bool heard = tpIn(z.pc, v);
            if (tpPlay || tpNow() < tpHeld)             // (The last edge too.)
                ear = heard;
        }
        return ear ? v : v & 0xBF;
    }
    if ((port & 0xC002) == 0xC000)
    {
        static const uint8_t mask[16] = { 255, 15, 255, 15, 255, 15, 31, 255, 31, 31, 31, 255, 255, 15, 255, 255 };
        return zxAy > 13 ? 0xFF : ayShadow[zxAy] & mask[zxAy];
    }
    if (!(port & 0xE0) && zxKempston)
        return zxPad;
    if (zxTimes[zxModel].waits && uScreen)              // Nothing there: what the ULA has on the bus.
    {
        int x = z.t - 25;
        if (x >= 0 && x < 128)
            switch (x & 7)
            {
                case 2: return uBits[x >> 3 << 1];
                case 3: return uAttr[x >> 3 << 1];
                case 4: return uBits[(x >> 3 << 1) + 1];
                case 5: return uAttr[(x >> 3 << 1) + 1];
                default: break;
            }
    }
    return v;
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
static void ZX_HOT zxLine(void)                         // A line of it.
{
    uStart();
    if (zxLineNo == 0)
    {
        int32_t at = zxTimes[zxModel].intAt;
        z80Run(at);
        z.irq = true;
        z80Run(at + zxTimes[zxModel].intLen);
        z.irq = false;
    }
    z80Run(zxT);
    uEnd();
    bpLine();
    z.t    -= zxT;
    zxBase += zxT;
    if (++zxLineNo >= zxLinesAll)
    {
        zxLineNo = 0;
        zxFrames++;
    }
}

// ---------------------------------------------------------------------------
// The keyboard: what the NABU sends, as keys of the Spectrum's (row << 3 | bit)
// ---------------------------------------------------------------------------
#define KZ(l, b)        ((l) << 3 | (b))
#define KZ_CAPS         KZ(0, 0)
#define KZ_ENTER        KZ(6, 0)
#define KZ_SPACE        KZ(7, 0)
#define KZ_SYM          KZ(7, 1)
#define K_NONE          0xFF

static bool zxKeyFor(uint8_t b, uint8_t *key, uint8_t *mod)
{
    static const char rows[] = "\1zxcvasdfgqwert1234509876poiuy\rlkjh \2mnb";
    static const char sym[]  = "!@#$%&'()_<>;\"-+=:?/*,.^`", is[] = "1234567890rtopjklzcvbnmhx";
    const char *p;
    *mod = K_NONE;
    if (b == '\n')                   b = '\r';
    if (b == 8 || b == 0x7F)         { *key = KZ(4, 0); *mod = KZ_CAPS; return true; }      // DELETE.
    if (b == 0x1B)                   { *key = KZ_SPACE; *mod = KZ_CAPS; return true; }      // BREAK.
    if (b == 9)                      { *key = KZ_SYM; *mod = KZ_CAPS; return true; }        // Extended mode.
    if (b >= 1 && b <= 26 && b != '\r') { b = (uint8_t)(b + 'a' - 1); *mod = KZ_SYM; }
    else if (b >= 'A' && b <= 'Z')   { b = (uint8_t)(b + 32); *mod = KZ_CAPS; }
    else if (b > ' ' && (p = strchr(sym, b)) != NULL) { b = (uint8_t)is[p - sym]; *mod = KZ_SYM; }
    if (b < 13 || (p = strchr(rows, b)) == NULL)
        return false;
    *key = (uint8_t)KZ((p - rows) / 5, (p - rows) % 5);
    return true;
}

static uint8_t kTap[2], kTapPhase, kTapAge, kHeldOn;
static bool    kSym;
static uint8_t zxJoy[2];                                // The NABU's joysticks.
static uint8_t zxJoyAs;                                 // Its first one: 0 Kempston, 1 Sinclair's, 2 the cursor keys, 3 Q A O P SPACE.
static char    zxType[40];                              // What is typed by itself, where it is, from which picture on.
static int     zxTypeAt;
static uint32_t zxTypeFrom;

static void zxTap(uint8_t key, uint8_t mod)
{
    kTap[0]   = key;
    kTap[1]   = mod;
    kTapPhase = 1;
    kTapAge   = 0;
}

static void zxKeyFrame(bool more)                       // A picture's time for the key that is down. more: another waits.
{
    if (kTapPhase != 0)
    {
        kTapAge++;
        if (kTapPhase == 1 && kTapAge >= (zxType[zxTypeAt] != 0 || more ? 4 : 6))
        {
            kTapPhase = 2;
            kTapAge   = 0;
        }
        else if (kTapPhase == 2 && kTapAge >= 4)
            kTapPhase = 0;
    }
    if (kTapPhase == 0 && zxFrames >= zxTypeFrom && zxType[zxTypeAt] != 0)
    {
        if (zxTypeAt == 0 && zxModel != ZX_48 && (zx7ffd & 0x10))
            zxPoke(0x5B5C, 0x10);                       // 48 BASIC with the 128's memory: what a program that writes BANKM back expects.
        uint8_t key, mod, c = (uint8_t)zxType[zxTypeAt++];
        if (c == 0x0B)                                  // The editor's cursor down.
            zxTap(KZ(4, 4), KZ_CAPS);
        else if (zxKeyFor(c, &key, &mod))
            zxTap(key, mod);
    }
}

static void zxDown(uint8_t key)
{
    if (key != K_NONE)
        zxKeys[key >> 3] |= (uint8_t)(1 << (key & 7));
}

static void zxMatrix(void)                              // All that is down.
{
    static const uint8_t special[8] = { KZ(4, 2), KZ(3, 4), KZ(4, 3), KZ(4, 4), KZ_SYM, KZ_CAPS, KZ(3, 0), KZ_ENTER };  // Right left up down >>> <<< NO YES.
    static const uint8_t as[3][5] = { { KZ(4, 1), KZ(4, 2), KZ(4, 4), KZ(4, 3), KZ(4, 0) }, { KZ(4, 3), KZ(4, 4), KZ(3, 4), KZ(4, 2), KZ(4, 0) },
        { KZ(2, 0), KZ(1, 0), KZ(5, 1), KZ(5, 0), KZ_SPACE } };
    static const uint8_t two[5] = { KZ(3, 3), KZ(3, 2), KZ(3, 0), KZ(3, 1), KZ(3, 4) };     // The second one is Sinclair's other.
    static const uint8_t bit[5] = { 0x10, 0x20, 0x40, 0x80, 1 };        // Up down left right fire.
    memset(zxKeys, 0, sizeof(zxKeys));
    for (int i = 0; i < 8; i++)
        if (kHeldOn & (1 << i))
        {
            zxDown(special[i]);
            if (i < 4 || i == 6)                        // The arrows are CAPS SHIFT and a number; NO is EDIT.
                zxDown(KZ_CAPS);
        }
    if (kTapPhase == 1)
    {
        zxDown(kTap[0]);
        zxDown(kTap[1]);
    }
    zxPad = 0;
    for (int i = 0; i < 5; i++)
    {
        static const uint8_t kemp[5] = { 8, 4, 2, 1, 16 };
        if (zxJoy[0] & bit[i])
        {
            if (zxJoyAs == 0)
                zxPad |= kemp[i];
            else
                zxDown(as[zxJoyAs - 1][i]);
        }
        if (zxJoy[1] & bit[i])
            zxDown(two[i]);
    }
    if (zxJoy[0] & 2)                                   // The second button: SPACE.
        zxDown(KZ_SPACE);
}

// ---------------------------------------------------------------------------
// Its power
// ---------------------------------------------------------------------------
#include "zx/NabuZxSnap.inl"

enum { ZF_NOTHING, ZF_TAPE, ZF_DISK, ZF_SNAP };
static uint8_t        zxWhat;                           // The file.
static uint8_t        zxWants;                          // The machine that it wants.
static uint8_t        zxMach;                           // The menu's: 0 that one, 1 + ZX_...
static uint8_t        zxStart;                          // The menu's: a tape on the +2 starts in 0 what suits it, 1 the +2's menu, 2 48 BASIC with all of the 128K ("USR 0").
static const uint8_t *zxFile;
static uint32_t       zxFileN;
static char           zxExt[5];
static uint8_t       *bdNames;                          // The disk's list as it was.
static int            zxProg;                           // bdFile's that is started; -1: none.

static bool tpNew(void)                                 // Is the tape's program for the 128's own BASIC?
{
    uint32_t       n, whole, at = 1;
    const uint8_t *p = tpStandard(&n, &whole);
    if (p == NULL || n != 19 || p[1] != 0)
        return false;
    uint32_t was = tpAt, end = tp16(p + 16);            // (Its lines, without its variables.)
    tpAt += whole;
    p     = tpStandard(&n, &whole);
    tpAt  = was;
    if (p == NULL)
        return false;
    for (end = end + 1 < n ? end + 1 : n; at + 4 < end;)
    {
        uint32_t next = at + 4 + tp16(p + at + 2);
        if (p[at] > 0x27 || next > end)                 // (No line, over 9999: machine code, as after a protected tape's BASIC.)
            return false;
        bool     first = true, text = false;
        for (at += 4; at < next && at < end; at++)
        {
            uint8_t c = p[at];
            if (c == 0x0E)
                at += 5;
            else if (c == '"')
                text = !text;
            else if (c == 0xBE && at + 6 < end && memcmp(p + at + 1, "23611", 5) == 0)  // PEEK 23611: it looks which BASIC it is.
                return true;
            else if (!text)
            {
                if (first && (c == 0xA3 || c == 0xA4))  // SPECTRUM, PLAY.
                    return true;
                if ((c == 0xEF || c == 0xF8) && at + 1 < end && p[at + 1] == '!')       // LOAD !, SAVE !.
                    return true;
                if (c == 0xEA)                          // REM.
                    break;
            }
            first = !text && (c == ':' || c == 0xCB || (first && c <= ' '));
        }
        at = next;
    }
    return false;
}

static const char *zxPower(void)
{
    const char *why = NULL;
    int         m = zxMach != 0 ? zxMach - 1 : zxWants;
    for (int i = 0; i < 8; i++)
        memset(zxBank[i], 0, 0x4000);
    zx7ffd   = 0;
    zxLoose  = false;
    zxBeta   = false;
    zxBorder = 7;
    zxFe     = zxAy = 0;
#ifdef ZX_FUJI
    zfIn     = false;
    zfPage[1] = 1;
    zfPage[2] = 2;
    mbStart();
#endif
    zxBase   = 0;
    zxFrames = 0;
    zxLineNo = 0;
    tpSkipped = 0;
    uBits = uAttr = NULL;
    memset(ayShadow, 0, sizeof(ayShadow));
    memset(sndHas, 0xFF, sizeof(sndHas));
    sndOut = sndIn;
    bpFree = 7;
    bpVoices = 0;
    bpQuiet = 9999;
    bpWas = bpLevel = 0;
    bpAcc = bpAt = 0;
    kTapPhase = kHeldOn = 0;
    zxType[0] = 0;
    zxTypeAt  = 0;
    zDel[0] = zDel[2] = zNone;
    zLateNow = false;
    z80Reset();
    zxModelSet(m);
    ayShadow[7] = 0x3F;
    for (int i = 0; i < 14; i++)
        if (i != 13)
            sndReg((uint8_t)i, ayShadow[i]);
    if (tpImg != NULL)
        tpInsert(tpImg, tpSize);
    bdPower();
    if (zxWhat == ZF_SNAP)
    {
        why = strcmp(zxExt, ".sna") == 0 ? snLoadSna(zxFile, zxFileN) : strcmp(zxExt, ".szx") == 0 ? snLoadSzx(zxFile, zxFileN)
            : strcmp(zxExt, ".sp") == 0 ? snLoadSp(zxFile, zxFileN) : snLoadZ80(zxFile, zxFileN);
        if (why != NULL)
            return why;
        if (zxMach != 0 && (zxModel == ZX_48) == (zxMach - 1 == ZX_48))     // (A 48K's stays one: its ROM.)
            zxModelSet(zxMach - 1);
        zMap();
        return NULL;
    }
    if (zxWhat == ZF_TAPE)
    {
        ZX_LOG("ZX tape: for %s BASIC", tpNew() ? "the 128's" : "48");
        bool code = false;                              // Its first block is a program, or bytes?
        uint32_t n, whole;
        const uint8_t *p = tpStandard(&n, &whole);
        if (p != NULL && n == 19 && p[0] == 0 && p[1] == 3)
            code = true;
        bool old = zxModel == ZX_48 || (zxStart == 0 ? !tpNew() : zxStart == 2);
        if (old && zxModel != ZX_48)
        {
            zxLoose = !zxFor128;
            zx7ffd = 0x10;
            zMap();
        }
        if (old)
            strcpy(zxType, code ? "j\"\"\ti\r" : "j\"\"\r");       // (I is CODE, in extended mode.)
        else
            strcpy(zxType, code ? "\x0B\rload \"\"code\r" : "\r");
        zxTypeFrom = old ? 90 : 130;
    }
    if (zxWhat == ZF_DISK)                              // TR-DOS itself starts "boot".
    {
        if (zxTrdos == NULL)
            return "Disks need plugins/zx/trdos.rom:";
        if (bdImg != NULL && zxProg >= 0 && zxProg < bdFiles)
        {
            for (int i = 0; i < 128; i++)               // (The names that another start has changed.)
                if (memcmp(bdImg + i * 16 + 8, bdNames + i * 16 + 8, 8) == 0)
                    memcpy(bdImg + i * 16, bdNames + i * 16, 8);
            for (int i = 0; i < 128 && bdImg[i * 16] != 0; i++)         // The one that is chosen has that name.
                if (memcmp(bdImg + i * 16, "boot    B", 9) == 0 && i != bdFile[zxProg].entry)
                    bdImg[i * 16 + 3] = '_';
            memcpy(bdImg + bdFile[zxProg].entry * 16, "boot    ", 8);
        }
        zx7ffd = zxModel == ZX_48 ? 0 : 0x10;
        zxBeta = true;
        zMap();
    }
    return NULL;
}

static uint32_t zxRgb24(int c)
{
    uint32_t v = c & 8 ? 0xFF : 0xCD;
    return (c & 2 ? v << 16 : 0) | (c & 4 ? v << 8 : 0) | (c & 1 ? v : 0);
}

// ---------------------------------------------------------------------------
// The file: one of these, or a zip with one (unpacked after it). NULL, or why not.
// ---------------------------------------------------------------------------
static const char *zxKind(const char *name, int len)    // Its ending, of those that are known.
{
    static const char *const ext[] = { ".tap", ".tzx", ".z80", ".sna", ".szx", ".trd", ".scl", ".fdi", ".sp" };
    for (int i = 0; i < 9; i++)
    {
        int n = (int)strlen(ext[i]), k;
        for (k = 0; k < n && len > n; k++)              // (Digits have no small letters.)
        {
            char c = name[len - n + k];
            if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != ext[i][k])
                break;
        }
        if (k == n)
            return ext[i];
    }
    return NULL;
}

static const char *zxOpen(uint8_t *file, uint32_t size, uint32_t room, const char *name)
{
    uint8_t    *d = file;
    uint32_t    n = size;
    const char *kind = zxKind(name, (int)strlen(name));
    tpImg   = NULL;
    bdImg   = NULL;
    bdFiles = 0;
    zxWhat  = ZF_NOTHING;
    zxWants = ZX_128;
    zxProg  = -1;
    if (size == 0)
        return NULL;
    if (size > 30 && zip32(file) == 0x04034B50)
    {
        int            files = 0;
        const uint8_t *dir = zipDir(file, size, &files);
        d = NULL;
        for (int i = 0; dir != NULL && d == NULL && i < files && dir + 46 <= file + size && zip32(dir) == 0x02014B50; i++)
        {
            uint32_t from = zip32(dir + 42), pk = zip32(dir + 20), at = (size + 0x1000) & ~3u;
            int      len = dir[28] | (dir[29] << 8), how = dir[10] | (dir[11] << 8);
            if (dir + 46 + len > file + size)
                break;
            n    = zip32(dir + 24);
            kind = zxKind((const char *)dir + 46, len);
            if (kind != NULL && from + 30 <= size && n < room && at + n <= room)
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
            dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
        }
        if (d == NULL)
            return "No Spectrum file in it that can be read:";
    }
    if (kind == NULL)
        return "Not a Spectrum file:";
    strcpy(zxExt, kind);
    zxFile  = d;
    zxFileN = n;
    if ((n == 49179 || n == 131103) && strcmp(kind, ".z80") != 0)       // (By its size, with another name.)
        strcpy(zxExt, kind = ".sna");
    if (strcmp(kind, ".tap") == 0 || strcmp(kind, ".tzx") == 0)
    {
        if (n < 20)
            return "Not a tape:";
        tpInsert(d, n);
        zxWhat   = ZF_TAPE;
        zxFor128 = strstr(name, "(128K)") != NULL;
        if (strstr(name, "(48K)") != NULL)
            zxWants = ZX_48;
        ZX_LOG("ZX tape: %u bytes", (unsigned)n);
        return NULL;
    }
    if (strcmp(kind, ".trd") == 0 || strcmp(kind, ".scl") == 0 || strcmp(kind, ".fdi") == 0)
    {
        uint8_t *to = file + (((uint32_t)(d - file) + n + 0x1000) & ~3u);
        if (to + BD_SIZE + 0x800 > file + room || !(bdScl(d, n, to) || bdFdi(d, n, to) || bdTrd(d, n, to)))   // (Whatever it is named.)
            return "Not a TR-DOS disk:";
        bdImg   = to;
        bdNames = to + BD_SIZE;
        memcpy(bdNames, bdImg, 0x800);
        bdCatalogue();
        zxWhat  = ZF_DISK;
        zxWants = strstr(name, "(48K)") != NULL ? ZX_48 : ZX_PENTAGON;
        zxProg  = bdFiles > 0 ? 0 : -1;
        ZX_LOG("ZX disk: %u bytes, %d BASIC programs, starts %s", (unsigned)n, bdFiles, zxProg >= 0 ? bdFile[0].name : "nothing");
        return NULL;
    }
    zxWhat = ZF_SNAP;
    ZX_LOG("ZX snapshot: %u bytes, %s", (unsigned)n, kind);
    return NULL;
}

static void zxBanks(void)                               // Once, zxFar is there.
{
    static const uint8_t near[4] = { 5, 2, 0, 7 }, far[4] = { 1, 3, 4, 6 };
    for (int i = 0; i < 4; i++)
    {
        zxBank[near[i]] = zxNear[i];
        zxBank[far[i]]  = zxFar + i * 0x4000;
    }
}

#ifndef ZX_BARE
// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_ZxFrame(void);

static int      sndTimer = -1;
static int      kNext = -1;
static uint32_t zxPace, zxKeyed;

static void ZX_HOT sndTick(void *ctx)                   // In the timer's interrupt: a line of it.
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

static void zxPaint(void)
{
    for (int i = 0; i < PIC_COLOURS; i++)
    {
        uint32_t v = zxRgb24(i);
        picRgb[i] = (uint16_t)(((((v >> 16) & 255) + 8) / 17) << 8 | ((((v >> 8) & 255) + 8) / 17) << 4 | (((v & 255) + 8) / 17));
    }
    picRgbNew = true;
}

static void zxQuiet(bool on)                            // The menu is there: no sound, and after it all of it again.
{
    if (on)
    {
        sndOut = sndIn;
        memset(sndHas, 0xFF, sizeof(sndHas));
        NabuConsole_Psg(&nfwCpu, 8, 0);
        NabuConsole_Psg(&nfwCpu, 9, 0);
        NabuConsole_Psg(&nfwCpu, 10, 0);
        return;
    }
    for (int i = 0; i < 13; i++)
        sndReg((uint8_t)i, ayShadow[i]);
    if (bpVoices != 0)
    {
        sndMixer();
        bpPlay(bpWas);
    }
}

static void zxKeysNow(t_Z80CPU *cpu)                    // Once in a picture of the Spectrum's.
{
    if (kNext < 0)
        kNext = NabuConsole_Key();
    zxKeyFrame(kNext >= 0);
    while (kTapPhase == 0)
    {
        int b = kNext >= 0 ? kNext : NabuConsole_Key();
        kNext = -1;
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
            kHeldOn |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            kHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xE8)
            kSym = true;
        else if (b == 0xE9)                             // PAUSE: BREAK.
            zxTap(KZ_SPACE, KZ_CAPS);
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && zxType[zxTypeAt] == 0)     // (Not while it types by itself: the menu's last key comes too.)
        {
            uint8_t key, mod;
            bool    sym = kSym;
            kSym = false;
            if (zxKeyFor((uint8_t)b, &key, &mod))
                zxTap(key, sym ? KZ_SYM : mod);
        }
    }
    zxJoy[0] = NabuConsole_NesPad(0);
    zxJoy[1] = NabuConsole_NesPad(1);
    zxMatrix();
}

#ifndef NABU_HOST
static struct { uint32_t us, max, frames, at; } zxProf;
#endif

static void zxRedraw(t_Z80CPU *cpu) { picRedraw(cpu); } // After the menu.

void ZX_HOT NabuZx_Line(t_Z80CPU *cpu)
{
    static const uint16_t rate[3] = { 15557, 15625, 15625 };    // Its lines in a second.
    if (!zOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
#ifndef NABU_HOST
    uint32_t t0 = (uint32_t)time_us_64();
#endif
    zxPace += rate[zxModel];                            // The picture's are 60 times 262: now and then there is none.
    if (zxPace >= 15720)
    {
        zxPace -= 15720;
        zxLine();
    }
    if (zxReady)
    {
        zxReady = false;
        memcpy(picBuf, zxPic, sizeof(picBuf));
    }
#ifndef NABU_HOST
    uint32_t us = (uint32_t)time_us_64() - t0;
    zxProf.us += us;
    zxProf.max = us > zxProf.max ? us : zxProf.max;
#endif
    if (picY == 240)
    {
        picBorder = zxBorder;
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_ZxFrame();
#else
        if (++zxProf.frames == 600)
        {
            uint32_t now = (uint32_t)time_us_64();
            ZX_LOG("ZX: 600 frames in %u ms, %u%% of it the machine, a line %u us at most, sound %d ahead\r\n", (unsigned)((now - zxProf.at) / 1000),
                   (unsigned)(zxProf.us / ((now - zxProf.at) / 100 + 1)), (unsigned)zxProf.max, (int)(int16_t)(sndMade - sndPlayed));
            memset(&zxProf, 0, sizeof(zxProf));
            zxProf.at = now;
        }
#endif
    }
    if (zxFrames != zxKeyed)
    {
        zxKeyed = zxFrames;
        zxKeysNow(cpu);
    }
}

#ifndef NABU_HOST
void ZX_HOT NabuZx_Run(t_Z80CPU *cpu)
{
    NabuZx_Line(cpu);
    picPace();
}
#endif

// The ROMs, in startDir's plugins/zx: plus2.rom (32K), its two halves, or MAME's specpls2.zip; and TR-DOS's (16K), for disks.
static bool zxRomFile(uint8_t *rom, uint8_t *scratch, const char *startDir, const char *name, const char *inZip, uint32_t crc, int size)
{
    char     file[MAX_IC_FILENAME_LEN + 48];
    uint8_t *p = scratch;
    snprintf(file, sizeof(file), "%s%splugins/zx/%s", startDir != NULL ? startDir : "", startDir != NULL && startDir[0] != '\0' ? "/" : "", name);
    int n = ESP_readFile(file, NULL, NULL, NULL, &p, 0x100000, false, 0);
    if (inZip != NULL)
        return n > 0 && n < 0x100000 && zipRead(scratch, (uint32_t)n, inZip, crc, rom, (uint32_t)size);
    if (n != size)
        return false;
    memcpy(rom, p, (size_t)size);
    return true;
}
static const char *NabuZx_Roms(uint8_t *rom, uint8_t *dos, uint8_t *old, uint8_t *scratch, const char *startDir)
{
#define ROM(to, name, in, crc, size)    zxRomFile(to, scratch, startDir, name, in, crc, size)
    zxTrdos = ROM(dos, "trdos.rom", NULL, 0, 0x4000) || ROM(dos, "beta128.trdos.v5-03.rom", NULL, 0, 0x4000) ? dos : NULL;
    zxOld   = ROM(old, "48.rom", NULL, 0, 0x4000) || ROM(old, "spectrum.zip", "spectrum.rom", 0xDDEE531Fu, 0x4000) ? old : NULL;
    if (!ROM(rom, "plus2.rom", NULL, 0, 0x8000)
        && !(ROM(rom, "plus2-0.rom", NULL, 0, 0x4000) && ROM(rom + 0x4000, "plus2-1.rom", NULL, 0, 0x4000))
        && !(ROM(rom, "specpls2.zip", "zxp2_0.rom", 0x5D2E8C66u, 0x4000) && ROM(rom + 0x4000, "specpls2.zip", "zxp2_1.rom", 0x98B1320Bu, 0x4000)))
        return "Needs the Spectrum +2's ROM, plus2.rom";
    return NULL;
#undef ROM
}

static const char *NabuZx_Start(t_Z80CPU *cpu)
{
    memset(picBuf, 0, sizeof(picBuf));
    memset(zxPic, 0, sizeof(zxPic));
    z80Tables();
    sndTables();
    zxBanks();
    const char *why = zxPower();
    if (why != NULL)
        return why;
    zxPaint();
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = 24;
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
    zOn        = true;
    f18Restore = true;
    return NULL;
}
#endif
