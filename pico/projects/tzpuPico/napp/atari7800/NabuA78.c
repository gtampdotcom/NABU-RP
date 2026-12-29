// NabuA78.c - the Atari 7800 for the NABU picoZ80 (atari7800.c: its plugin).
//   The 6502 at 1.79 MHz, 113.5 cycles a line (1.19 MHz while it is at the TIA or the RIOT); MARIA: the display lists, the
//   memory cycles they take from the CPU, the holes, the interrupts, all the modes of 160 and 320 dots, kangaroo, the
//   colours where the beam is; the RIOT's timer, joysticks with two buttons, the switches; the cartridges: to 48K, SuperGame
//   (with RAM, 9 banks, or a bank below), Absolute, Activision, mirrored RAM, 32K of RAM in banks, POKEY at 4000 or 0450, the
//   XM's RAM and POKEY. The sound: the TIA's two voices and POKEY's as the AY's three.
//   No BIOS: a cartridge starts as the BIOS leaves it.
//   What the hardware does is from MAME's atari/maria.cpp, atari/a7800.cpp and bus/a7800 (BSD-3-Clause: Dan Boris, Fabio
//   Priuli, Mike Saarna, Robert Tuccitto; LICENSE.mame).
//   Defined A78_BARE it is the machine alone (a test's).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#ifndef A78_BARE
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
#define A78_HOT         __attribute__((section(".time_critical.a78")))
#else
#define A78_HOT
#endif
#ifndef A78_LOG
#define A78_LOG(...)    ((void)0)
#endif

#define A78_SHOWN       240                             // The picture's lines.

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static uint8_t        s6Ram[0x800];                     // 2000-27FF; 0040-00FF and 0140-01FF are it too.
static uint8_t        aRam18[0x800];                    // 1800-1FFF.
static uint8_t        aRiotRam[0x80];                   // 0480-04FF.
static const uint8_t *aRdP[256];                        // By page, NULL: not memory.
static uint8_t       *aWrP[256];
static uint8_t       *aRom;                             // The cartridge.
static uint32_t       aRomSize;
static uint8_t       *aCartRam;                         // 128K for it.
static uint8_t        aBank, aRamBank, aXm;             // The bank at 8000; the RAM's; the XM's register.
static uint8_t        aBanks;                           // Of 16K.
static bool           aOn, aReady, aPal;
static uint32_t       aFrames, aFrom, aClock;           // aFrom: its start's. The clock at the line's start, in cycles.
static int            aLineNo, aLines = 263, aTop = 18; // aTop: the picture's line 0.
static int            aLen;                             // This line's cycles.
static uint8_t        aHalf, aSlow;
static bool           aWait, aWaitNext;                 // The CPU waits for the next line; for the end of that one.
static int            aJam = -1;

enum { MAP_FLAT = 0, MAP_SG, MAP_ABS, MAP_ACT };
static uint8_t        aMapKind;
static uint8_t        aLow;                             // What is at 4000 with MAP_SG.
enum { LOW_BANK6 = 0, LOW_BANK0, LOW_RAM, LOW_RAMS, LOW_NONE };
static bool           aXmOn, aXmNot;                    // aXmOn: its header asks for the XM. aXmNot: there is none.
static bool           aPokey4, aPokey45, aMirror;
static uint16_t       aWrites;                          // To 4000-7FFF, where its header has no RAM.

// MARIA
static uint8_t        mPal[32];                         // The colours by palette and dot: every fourth is the background.
static uint8_t        mLine[2][160];
static uint8_t        mAt;                              // The one that is seen; the other is drawn.
static uint8_t        mUsed[2];                         // Something is in it.
static uint8_t        mMode, mKill, mWide, mKangaroo, mWrite, mBlank, mHoley, mOffset;
static bool           mDma, mNmi, mBeam;                // mBeam: a line is being shown.
static uint16_t       mDpp, mDll, mDl, mChar;
static int            mGroup;                           // How far: 32 of 8 dots.
static uint8_t       *mTo;
static bool           mMiddle;                          // The middle 256 of the 320 dots, not all of them.
static uint8_t        aPic[A78_SHOWN][256];
static int            mFirst, mLast, mFirstWas, mLastWas;       // The lines that something is on.

// The TIA, the RIOT
static uint8_t        tAudc[2], tAudf[2], tAudv[2];
static uint8_t        rOutA, rDdrA, rOutB, rDdrB, rShift;
static uint32_t       rFrom;                            // When the timer was set.
static uint8_t        rSet;
static uint8_t        inSticks = 0xFF;                  // Player 1 the high half: right left down up, 0 is pressed.
static uint8_t        inButtons;                        // 1: 2's right, 2: 1's right, 4: 2's left, 8: 1's left.
static uint8_t        inSwitch = 0xFF;                  // 1 RESET, 2 SELECT, 8 PAUSE: 0 is pressed. 40, 80: the difficulties.
static bool           inOne[2];                         // The player's buttons are one.

typedef struct { uint8_t f[4], c[4], ctl, sk; bool used; } t_Pokey;
static t_Pokey        pk[2];
static uint32_t       pkRand = 0x1234567;

static uint8_t A78_HOT aIoRd(uint16_t a);
static void A78_HOT aIoWr(uint16_t a, uint8_t v);

static inline uint8_t aRd(uint16_t a)
{
    if (a < 0x200 && (a & 0xC0))
        return s6Ram[a];
    const uint8_t *p = aRdP[a >> 8];
    return __builtin_expect(p != NULL, 1) ? p[a & 0xFF] : aIoRd(a);
}

static inline void aWr(uint16_t a, uint8_t v)
{
    if (a < 0x200 && (a & 0xC0))
    {
        s6Ram[a] = v;
        return;
    }
    uint8_t *p = aWrP[a >> 8];
    if (p != NULL)
        p[a & 0xFF] = v;
    else
        aIoWr(a, v);
}

#define S6_HOT          A78_HOT
#define S6_RD(a)        aRd(a)
#define S6_WR(a, v)     aWr(a, v)
#define S6_MORE
#define S6_JAM(op)      do { if (aJam < 0) aJam = (uint16_t)(s6PC - 1); s6PC--; } while (0)
#include "m6502.inl"

// ---------------------------------------------------------------------------
// The cartridge's banks
// ---------------------------------------------------------------------------
static void A78_HOT aRomAt(int page, int pages, uint32_t at)
{
    for (int i = 0; i < pages; i++, at += 0x100)
        aRdP[page + i] = aRom + (at < aRomSize ? at : at % aRomSize);
}

static void aRamAt(int page, int pages, uint32_t at)
{
    for (int i = 0; i < pages; i++, at += 0x100)
        aRdP[page + i] = aWrP[page + i] = aCartRam + at;
}

static void A78_HOT aBankTo(uint8_t v)                  // A write to 8000-BFFF (SuperGame).
{
    uint8_t b;
    if (aLow == LOW_BANK0)                              // Nine banks: the first is at 4000, the eight are after it.
        b = (uint8_t)(aBanks > 1 ? v % (aBanks - 1) + 1 : 0);
    else
        b = (uint8_t)((aLow == LOW_RAMS ? v & 0x1F : v) % aBanks);
    if (b != aBank)
    {
        aBank = b;
        aRomAt(0x80, 0x40, (uint32_t)b << 14);
    }
    if (aLow == LOW_RAMS && aRamBank != ((v >> 5) & 1))
    {
        aRamBank = (v >> 5) & 1;
        aRamAt(0x40, 0x40, (uint32_t)aRamBank << 14);
    }
}

static void aMap(void)                                  // All of it.
{
    memset(aRdP, 0, sizeof(aRdP));
    memset(aWrP, 0, sizeof(aWrP));
    for (int i = 0; i < 8; i++)
    {
        aRdP[0x18 + i] = aWrP[0x18 + i] = aRam18 + (i << 8);
        aRdP[0x20 + i] = aWrP[0x20 + i] = s6Ram + (i << 8);
    }
    switch (aMapKind)
    {
        case MAP_FLAT:
        {
            uint32_t from = 0x10000 - aRomSize;
            aRomAt((int)(from >> 8), (int)(aRomSize >> 8), 0);
            if (!aPokey4 && from >= 0x8000)             // Some have RAM and do not tell.
                aRamAt(0x40, 0x40, 0);
            if (aMirror && from >= 0x8000)              // A8 is not there: odd pages are the even ones.
                for (int i = 0; i < 0x40; i++)
                    aRdP[0x40 + i] = aWrP[0x40 + i] = aCartRam + ((i & ~1) << 8);
            break;
        }
        case MAP_SG:
            aRomAt(0x80, 0x40, (uint32_t)aBank << 14);
            aRomAt(0xC0, 0x40, (uint32_t)(aBanks - 1) << 14);
            if (aLow == LOW_BANK6)
                aRomAt(0x40, 0x40, (uint32_t)(aBanks > 1 ? aBanks - 2 : 0) << 14);
            else if (aLow == LOW_BANK0)
                aRomAt(0x40, 0x40, 0);
            else if (aLow == LOW_RAM || aLow == LOW_RAMS)
                aRamAt(0x40, 0x40, (uint32_t)aRamBank << 14);
            break;
        case MAP_ABS:
            aRomAt(0x40, 0x40, (uint32_t)aBank << 14);
            aRomAt(0x80, 0x80, 0x8000);
            break;
        default:                                        // Activision: each 16K has its halves the other way round.
            aRomAt(0x40, 0x20, 0x1A000);
            aRomAt(0x60, 0x20, 0x18000);
            aRomAt(0x80, 0x20, 0x1E000);
            aRomAt(0xA0, 0x40, (uint32_t)aBank << 14);
            aRomAt(0xE0, 0x20, 0x1C000);
            break;
    }
#ifdef A78_FUJI
    if (mbOn)                                           // A FujiNet's mailbox: 0800 its answers, 0C00 its state.
        for (int i = 0; i < 5; i++)
            aRdP[8 + i] = mbMem + (i << 8);
#endif
    if (aPokey4)                                        // It is written there; read too, where there is no ROM.
        for (int i = 0x40; i < 0x80; i++)
        {
            aWrP[i] = NULL;
            if (aMapKind != MAP_FLAT || aRomSize <= 0x8000)
                aRdP[i] = NULL;
        }
    if (aXm & 8)
        aRamAt(0x40, 0x40, (uint32_t)(aXm & 7) << 14);
}

// ---------------------------------------------------------------------------
// POKEY: what is heard of it, and its random numbers
// ---------------------------------------------------------------------------
static uint8_t pkRd(int n, int r)
{
    if (r == 10)
    {
        if ((pk[n].sk & 3) == 0)                        // Held.
            return 0xFF;
        pkRand ^= pkRand << 13;
        pkRand ^= pkRand >> 17;
        pkRand ^= pkRand << 5;
        return (uint8_t)(pkRand ^ (uint32_t)s6Cyc);
    }
    return r < 9 ? 0 : 0xFF;
}

static void pkWr(int n, int r, uint8_t v)
{
    t_Pokey *p = &pk[n];
    p->used = true;
    if (r < 8)
        *((r & 1) ? &p->c[r >> 1] : &p->f[r >> 1]) = v;
    else if (r == 8)
        p->ctl = v;
    else if (r == 15)
        p->sk = v;
}

// ---------------------------------------------------------------------------
// The registers
// ---------------------------------------------------------------------------
static inline void aSlowly(void)                        // An access to the TIA or the RIOT: half a cycle more.
{
    s6Cyc += (aSlow ^= 1) == 0;
}

static uint8_t rRead(int r)
{
    if (r & 4)
    {
        uint32_t t = aClock + (uint32_t)s6Cyc - rFrom, left = (uint32_t)rSet + 1;
        bool     over = (t >> rShift) >= left;
        if (r & 1)                                      // Whether it has run out.
            return over ? 0x80 : 0;
        return over ? (uint8_t)(0xFF - (t - (left << rShift))) : (uint8_t)(rSet - (t >> rShift));
    }
    switch (r & 3)
    {
        case 0:  return (uint8_t)((rOutA & rDdrA) | (inSticks & ~rDdrA));
        case 1:  return rDdrA;
        case 2:  return (uint8_t)((rOutB & rDdrB) | (inSwitch & ~rDdrB));
        default: return rDdrB;
    }
}

static void rWrite(int r, uint8_t v)
{
    if (r & 4)
    {
        if (r & 0x10)
        {
            static const uint8_t shift[4] = { 0, 3, 6, 10 };
            rShift = shift[r & 3];
            rSet   = v;
            rFrom  = aClock + (uint32_t)s6Cyc;
        }
        return;
    }
    switch (r & 3)
    {
        case 0:  rOutA = v; break;
        case 1:  rDdrA = v; break;
        case 2:  rOutB = v; break;
        default: rDdrB = v; break;
    }
    if ((r & 3) >= 2)                                   // Two lines of it hold the buttons together, high, or not.
    {
        if (rDdrB & 0x04)
            inOne[0] = (rOutB & 0x04) != 0;
        if (rDdrB & 0x10)
            inOne[1] = (rOutB & 0x10) != 0;
    }
}

static uint8_t tRead(int r)
{
    switch (r)
    {
        case 0x08: return inButtons & 2 ? 0x80 : 0;
        case 0x09: return inButtons & 8 ? 0x80 : 0;
        case 0x0A: return inButtons & 1 ? 0x80 : 0;
        case 0x0B: return inButtons & 4 ? 0x80 : 0;
        case 0x0C: return (inButtons & 0x0A) && inOne[0] ? 0 : 0x80;
        case 0x0D: return (inButtons & 0x05) && inOne[1] ? 0 : 0x80;
        default:   return 0;
    }
}

static void A78_HOT mShow(int group);

static void A78_HOT mCatch(void)                        // What the beam has passed is as it was: 8 of the NABU's dots at a time.
{
    if (!mBeam)
        return;
    int g = (s6Cyc * 4 - 134) / 10;
    if (g > mGroup)
        mShow(g > 32 ? 32 : g);
}

static void A78_HOT mReg(int r, uint8_t v)              // 0020-003F.
{
    if (r & 3)
    {
        mCatch();
        mPal[r] = v;
        return;
    }
    switch (r)
    {
        case 0x00:
            mCatch();
            for (int i = 0; i < 32; i += 4)
                mPal[i] = v;
            break;
        case 0x04:                                      // WSYNC. (The write may be in the next line already.)
            if (s6Cyc > aLen)
                aWaitNext = true;
            else
            {
                aWait = true;
                s6Cyc = aLen;
            }
            break;
        case 0x0C: mDpp = (uint16_t)((mDpp & 0x00FF) | (v << 8)); break;
        case 0x10: mDpp = (uint16_t)((mDpp & 0xFF00) | v); break;
        case 0x14: mChar = (uint16_t)(v << 8); break;
        case 0x1C:
            mCatch();
            mKill = v & 0x80 ? 0x0F : 0xFF;
            if (v & 0x40)
                mDma = !(v & 0x20);
            mWide     = v & 0x10;
            mKangaroo = v & 0x04;
            mMode     = v & 3;
            break;
        default: break;
    }
}

static uint8_t A78_HOT aIoRd(uint16_t a)
{
    if (a >= 0x4000)
        return aPokey4 && a < 0x8000 ? pkRd(0, a & 15) : 0xFF;
#ifdef A78_FUJI
    if (mbOn && a >= 0x600 && a < 0x800)                // Its loader: a program that is done jumps to 0600 or 0603. The
    {                                                   // menu, and the program again (JMP (FFFC)).
        static const uint8_t code[3] = { 0x6C, 0xFC, 0xFF };
        if (a == 0x600 || a == 0x603)
            lbAsked = true;
        return a < 0x606 ? code[a % 3] : 0xFF;
    }
#endif
    if (a < 0x400)
    {
        if (a & 0x80)                                   // 0280, 0380 (0080 and 0180 are memory).
        {
            aSlowly();
            return rRead(a & 0x1F);
        }
        if (a & 0x40)
            return 0;
        if (a & 0x20)
            return (a & 0x1F) == 8 ? mBlank : 0;
        aSlowly();
        return tRead(a & 0x0F);
    }
    if (a < 0x600)
    {
        if (a & 0x80)
        {
            aSlowly();
            return aRiotRam[a & 0x7F];
        }
        if ((aPokey45 || (aXm & 0x10)) && a >= 0x450 && a < 0x470)
            return pkRd(aPokey4 || a >= 0x460 ? 1 : 0, a & 15);
    }
    return 0;                                           // Nothing is there.
}

static void A78_HOT aIoWr(uint16_t a, uint8_t v)
{
    if (a >= 0x4000)
    {
        if (a < 0x8000)
        {
            if (aPokey4)
                pkWr(0, a & 15, v);
            else if (aMapKind == MAP_SG && aLow == LOW_BANK6)       // Many are RAM that the header does not tell of.
            {
                aCartRam[a & 0x3FFF] = v;
                if ((a & 0x3FF0) != 0 && ++aWrites == 256)
                {
                    aLow = LOW_RAM;
                    aMap();
                    A78_LOG("Atari 7800: it has RAM at 4000");
                }
            }
        }
        else if (aMapKind == MAP_SG)
        {
            if (a < 0xC000)
                aBankTo(v);
        }
        else if (aMapKind == MAP_ABS)
        {
            if (a == 0x8000 && (v & 3))
            {
                aBank = v & 1 ? 0 : 1;
                aRomAt(0x40, 0x40, (uint32_t)aBank << 14);
            }
        }
        else if (aMapKind == MAP_ACT && a >= 0xFF80 && a < 0xFF90)
        {
            aBank = a & 7;
            aRomAt(0xA0, 0x40, (uint32_t)aBank << 14);
        }
        return;
    }
    if (a < 0x400)
    {
        if (a & 0x80)
        {
            aSlowly();
            rWrite(a & 0x1F, v);
        }
        else if (!(a & 0x40))
        {
            if (a & 0x20)
                mReg(a & 0x1F, v);
            else
            {
                aSlowly();
                switch (a & 0x1F)
                {
                    case 0x15: case 0x16: tAudc[a & 1 ? 0 : 1] = v & 15; break;
                    case 0x17: case 0x18: tAudf[a & 1 ? 0 : 1] = v & 31; break;
                    case 0x19: case 0x1A: tAudv[a & 1 ? 0 : 1] = v & 15; break;
                    default: break;
                }
            }
        }
        return;
    }
#ifdef A78_FUJI
    if (mbOn && (a & 0xF000) == 0)
    {
        if (a >= 0xD00 && a < 0xD20)
            mbReg((uint8_t)(a & 0x1F), v);
        else if (a >= 0xF00)
            mbTx(v);
    }
#endif
    if (a < 0x600)
    {
        if (a & 0x80)
        {
            aSlowly();
            aRiotRam[a & 0x7F] = v;
        }
        else if ((aPokey45 || (aXm & 0x10)) && a >= 0x450 && a < 0x470)
            pkWr(aPokey4 || a >= 0x460 ? 1 : 0, a & 15, v);
        else if (!aXmNot && a >= 0x470 && a < 0x480 && aXm != v)
        {
            aXm = v;
            aMap();
        }
    }
}

// ---------------------------------------------------------------------------
// MARIA
// ---------------------------------------------------------------------------
static inline uint8_t mRd(uint16_t a)
{
    const uint8_t *p = aRdP[a >> 8];
    if (__builtin_expect(p != NULL, 1))
        return p[a & 0xFF];
    if (a < 0x200)
        return s6Ram[a];
    return (a & 0xFE80) == 0x0480 ? aRiotRam[a & 0x7F] : 0;
}

static inline int A78_HOT mDots(uint8_t *to, int x, uint8_t d, uint8_t pal)      // A byte's: how many.
{
    if (mWrite)
    {
        if (d != 0 || mKangaroo)
        {
            uint8_t c = (uint8_t)((pal & 0x10) | (d & 0x0C) | (d >> 6)), e = (uint8_t)((pal & 0x10) | ((d & 0x03) << 2) | ((d & 0x30) >> 4));
            int     y = (x + 1) & 0xFF;
            if (((c & 3) || mKangaroo) && x < 160)
                to[x] = c;
            if (((e & 3) || mKangaroo) && y < 160)
                to[y] = e;
        }
        return 2;
    }
    if (d == 0 && !mKangaroo)
        return 4;
    if (x <= 156)
    {
        to += x;
        if (mKangaroo)
        {
            to[0] = pal | (d >> 6);
            to[1] = pal | ((d >> 4) & 3);
            to[2] = pal | ((d >> 2) & 3);
            to[3] = pal | (d & 3);
            return 4;
        }
        if (d & 0xC0) to[0] = pal | (d >> 6);
        if (d & 0x30) to[1] = pal | ((d >> 4) & 3);
        if (d & 0x0C) to[2] = pal | ((d >> 2) & 3);
        if (d & 0x03) to[3] = pal | (d & 3);
        return 4;
    }
    for (int i = 0; i < 4; i++)
    {
        uint8_t c = (d >> (6 - 2 * i)) & 3;
        int     y = (x + i) & 0xFF;
        if ((c || mKangaroo) && y < 160)
            to[y] = pal | c;
    }
    return 4;
}

// The line's list into the buffer that is not seen. Its cycles, of MARIA's.
static int A78_HOT mDraw(uint8_t *to)
{
    int      cyc = 16;
    uint16_t dl = mDl;

    for (;;)
    {
        uint8_t  b1 = mRd((uint16_t)(dl + 1)), pal;
        uint16_t from;
        int      n, x;
        bool     chars = false;
        if ((b1 & 0x5F) == 0 || cyc >= 426)
            break;
        from = (uint16_t)(mRd(dl) | (mRd((uint16_t)(dl + 2)) << 8));
        if ((b1 & 0x1F) == 0)                           // Five bytes.
        {
            uint8_t b3 = mRd((uint16_t)(dl + 3));
            n      = ((b3 ^ 0x1F) & 0x1F) + 1;
            pal    = (uint8_t)((b3 >> 5) << 2);
            x      = mRd((uint16_t)(dl + 4));
            mWrite = b1 & 0x80;
            chars  = (b1 & 0x20) != 0;
            dl     = (uint16_t)(dl + 5);
            cyc   += 10;
        }
        else
        {
            n    = ((b1 ^ 0x1F) & 0x1F) + 1;
            pal  = (uint8_t)((b1 >> 5) << 2);
            x    = mRd((uint16_t)(dl + 3));
            dl   = (uint16_t)(dl + 4);
            cyc += 8;
        }
        if (chars)
        {
            uint16_t base = (uint16_t)(mChar + (mOffset << 8));
            for (; n > 0 && cyc < 426; n--, from++)
            {
                uint16_t a = (uint16_t)(base + mRd(from));
                cyc += 3;
                if (((mHoley & 2) && (a & 0x9000) == 0x9000) || ((mHoley & 1) && (a & 0x8800) == 0x8800))
                {
                    x = (x + (mWrite ? 2 : 4) * (mWide ? 2 : 1)) & 0xFF;
                    continue;
                }
                x    = (x + mDots(to, x, mRd(a), pal)) & 0xFF;
                cyc += 3;
                if (mWide)
                {
                    x    = (x + mDots(to, x, mRd((uint16_t)(a + 1)), pal)) & 0xFF;
                    cyc += 3;
                }
            }
        }
        else
        {
            uint16_t a = (uint16_t)(from + (mOffset << 8));
            for (; n > 0 && cyc < 426; n--, a++)
            {
                if (((mHoley & 2) && (a & 0x9000) == 0x9000) || ((mHoley & 1) && (a & 0x8800) == 0x8800))
                {
                    x = (x + (mWrite ? 2 : 4)) & 0xFF;
                    continue;
                }
                x    = (x + mDots(to, x, mRd(a), pal)) & 0xFF;
                cyc += 3;
            }
        }
    }
    return cyc;
}

static void A78_HOT mEntry(void)                        // A zone's three bytes.
{
    uint8_t b = mRd(mDll);
    mOffset = b & 0x0F;
    mHoley  = (b >> 5) & 3;
    mNmi    = (b & 0x80) != 0;
    mDl     = (uint16_t)((mRd((uint16_t)(mDll + 1)) << 8) | mRd((uint16_t)(mDll + 2)));
}

// Five dots as four: the one that goes is one of two that are the same, so that a line that is a dot wide stays.
static inline void mFour(uint8_t *to, const uint8_t *p)
{
    int k = p[2] == p[1] || p[2] == p[3] ? 2 : p[0] == p[1] ? 1 : p[3] == p[4] ? 3 : 2;
    to[0] = p[0];
    to[1] = p[k <= 1 ? 2 : 1];
    to[2] = p[k <= 2 ? 3 : 2];
    to[3] = p[4];
}

static void A78_HOT mShow(int group)                    // The line that is seen, to there.
{
    uint8_t       *to = mTo + mGroup * 8;
    uint8_t        c[32], d[16];
    int            n = group - mGroup;
    if (n <= 0)
        return;
    if (!mUsed[mAt])                                    // Nothing on it.
    {
        memset(to, mPal[0] & mKill, (size_t)n * 8);
        mGroup = group;
        return;
    }
    for (int i = 0; i < 32; i++)
        c[i] = mPal[i] & mKill;
    int            step = mMiddle ? 4 : 5;
    const uint8_t *from = mLine[mAt] + (mMiddle ? 16 : 0) + mGroup * step;
    mGroup = group;
    if (mMode < 2)
    {
        for (; n > 0; n--, from += step, to += 8)
        {
            if (step == 4)
            {
                to[0] = to[1] = c[from[0]];
                to[2] = to[3] = c[from[1]];
                to[4] = to[5] = c[from[2]];
                to[6] = to[7] = c[from[3]];
            }
            else
            {
                to[0] = to[1] = c[from[0]];
                to[2] = to[3] = c[from[1]];
                to[4] = c[from[2]];
                to[5] = to[6] = c[from[3]];
                to[7] = c[from[4]];
            }
        }
        return;
    }
    for (; n > 0; n--, from += step, to += 8)
    {
        for (int i = 0; i < step; i++)
        {
            uint8_t p = from[i];
            if (mMode == 2)
            {
                d[2 * i]     = c[(p & 0x12) | ((p >> 3) & 1)];
                d[2 * i + 1] = c[(p & 0x10) | ((p << 1) & 2) | ((p >> 2) & 1)];
            }
            else
            {
                d[2 * i]     = c[p & 0x1E];
                d[2 * i + 1] = c[(p & 0x1C) | ((p << 1) & 2)];
            }
        }
        if (step == 4)
            memcpy(to, d, 8);
        else
        {
            mFour(to, d);
            mFour(to + 4, d + 5);
        }
    }
}

static void aPower(void);

static void A78_HOT aLine(void)                         // A line of the machine.
{
    int  y = aLineNo - aTop;
    bool seen = aLineNo >= 16 && aLineNo < aLines - 4;        // 20 lines are blank.

    aLen = 113 + (aHalf ^= 1);
    if (aLineNo == 16)
    {
        mBlank = 0;
        if (mUsed[mAt])                                 // The list's last line, made for the blank: not on this one.
        {
            memset(mLine[mAt], 0, 160);
            mUsed[mAt] = 0;
        }
    }
    else if (aLineNo == aLines - 5)                     // (Its last line is drawn after it says so.)
        mBlank = 0x80;
    aWait     = aWaitNext;
    aWaitNext = false;
    if (aWait)
        s6Cyc = aLen;
    mGroup = 0;
    mTo    = y >= 0 && y < A78_SHOWN ? aPic[y] : NULL;
    mBeam  = mTo != NULL;
    if (seen && mBeam && mUsed[mAt])
    {
        if (y < mFirst)
            mFirst = y;
        mLast = y;
    }
    s6Run(7);
    if (aLineNo == 16 && mDma)
    {
        mDll = mDpp;
        mEntry();
    }
    if (seen && mDma)
    {
        int next = mAt ^ 1, cyc = mDraw(mLine[next]);
        mUsed[next] = cyc > 16;
        if (mOffset == 0)
            cyc += 6 + (mRd((uint16_t)(mDll + 3)) & 0x80 ? 17 : 0);
        if (cyc >= 426)                                 // All of the line.
        {
            aWait = true;
            s6Cyc = s6Cyc < aLen ? aLen : s6Cyc;
        }
        else if (!aWait)
            s6Cyc += (cyc + 3) >> 2;
        if (mOffset == 0)                               // (243 lines: many end their list with an interrupt after the last.)
        {
            mDll = (uint16_t)(mDll + 3);
            mEntry();
            if (aLineNo == aLines - 5 && (mDl >= 0x2800 || (mRd(mDll) & 0x10)))     // Past the end of the list, by chance.
                mNmi = false;
        }
        else
            mOffset--;
    }
    if (mNmi)
    {
        s6Nmi = true;
        mNmi  = false;
    }
    s6Run(aLen);
    if (mBeam)
        mShow(32);
    mBeam = false;
    if (seen)
    {
        if (mUsed[mAt])
        {
            memset(mLine[mAt], 0, 160);
            mUsed[mAt] = 0;
        }
        mAt ^= 1;
    }
    s6Cyc  -= aLen;
    aClock += (uint32_t)aLen;
    if (y == A78_SHOWN - 1)
    {
        aReady    = true;
        mFirstWas = mFirst;
        mLastWas  = mLast;
        mFirst    = A78_SHOWN;
        mLast     = -1;
    }
    if (++aLineNo >= aLines)
    {
        aLineNo = 0;
        aFrames++;
        if (aJam >= 0 && aXm != 0 && !aXmOn && aFrames - aFrom < 300)   // It found an XM that it cannot use: none, then.
        {
            A78_LOG("Atari 7800: again without the XM");
            aXmNot = true;
            aPower();
        }
    }
}

// ---------------------------------------------------------------------------
// The sound as the AY's three voices: the loudest of the TIA's two and POKEY's. One that is there stays where it is.
// ---------------------------------------------------------------------------
typedef struct { uint8_t vol, noise; uint32_t period; } t_Voice;        // The AY's period, or its noise's.
static uint8_t sIs[3] = { 0xFF, 0xFF, 0xFF };           // The voice that each has.

static void sTia(t_Voice *v, int i)
{
    static const uint8_t ticks[16] = { 0, 15, 225, 0, 2, 2, 31, 31, 0, 31, 31, 0, 6, 6, 93, 186 };      // Of 31.4 kHz, that it repeats in.
    uint32_t f = (uint32_t)tAudf[i] + 1, t = ticks[tAudc[i]];
    v->vol   = tAudc[i] == 0 || tAudc[i] == 11 ? 0 : tAudv[i];
    v->noise = tAudc[i] == 3 || tAudc[i] == 8;
    v->period = (v->noise ? f : f * t) * 57 / 16;
}

static void sPokey(t_Voice *v, const t_Pokey *p, int ch)
{
    uint32_t base = p->ctl & 1 ? 114 : 28, t;
    uint8_t  c = p->c[ch];
    bool     fast = ch == 0 || ch == 1 ? (p->ctl & 0x40) != 0 : (p->ctl & 0x20) != 0;
    bool     pair = (p->ctl & (ch < 2 ? 0x10 : 0x08)) != 0;
    v->vol = c & 15;
    if ((c & 0x10) || (pair && !(ch & 1)) || (p->sk & 3) == 0)
        v->vol = 0;                                     // Its volume only (samples), or the low half of a pair.
    if (pair && (ch & 1))
    {
        t = p->f[ch - 1] | (uint32_t)p->f[ch] << 8;
        t = fast ? t + 7 : (t + 1) * base;
    }
    else
        t = fast && !(ch & 1) ? p->f[ch] + 4u : (p->f[ch] + 1u) * base;
    v->noise = false;
    if (!(c & 0x20))
    {
        if ((c & 0xE0) == 0xC0)                         // Four bits' poly: a tone, of 15 steps.
            t = t * 15 / 2;
        else
            v->noise = true;
    }
    v->period = v->noise ? (t + 8) / 16 : (t + 4) / 8;  // Half a wave is t cycles, and the AY's 8 times its period.
}

// Registers 0-10 of it.
static void aSound(uint8_t reg[11])
{
    static const uint8_t level[16] = { 0, 8, 9, 10, 11, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15 };
    t_Voice  v[10];
    uint8_t  best[3] = { 0xFF, 0xFF, 0xFF }, mixer = 0x3F, noise = 0;
    int      n = 2;
    memset(v, 0, sizeof(v));
    sTia(&v[0], 0);
    sTia(&v[1], 1);
    for (int k = 0; k < 2; k++)
        for (int ch = 0; ch < 4 && pk[k].used; ch++)
            sPokey(&v[2 + k * 4 + ch], &pk[k], ch), n = 10;
    for (int i = 0; i < n; i++)
    {
        if (!v[i].noise)
        {
            while (v[i].period > 4095)
                v[i].period >>= 1;                      // An octave up.
            if (v[i].period < 6)                        // Too high to hear.
                v[i].vol = 0;
        }
        if (v[i].vol == 0)
            continue;
        uint8_t c = (uint8_t)i;
        for (int k = 0; k < 3; k++)
            if (best[k] == 0xFF || v[c].vol > v[best[k]].vol)
            {
                uint8_t t = best[k];
                best[k] = c;
                c = t;
                if (c == 0xFF)
                    break;
            }
    }
    for (int k = 0; k < 3; k++)                         // Who is gone.
    {
        bool in = false;
        for (int j = 0; j < 3; j++)
            if (sIs[k] != 0xFF && best[j] == sIs[k])
            {
                in = true;
                best[j] = 0xFF;
            }
        if (!in)
            sIs[k] = 0xFF;
    }
    for (int j = 0; j < 3; j++)
        for (int k = 0; k < 3 && best[j] != 0xFF; k++)
            if (sIs[k] == 0xFF)
            {
                sIs[k]  = best[j];
                best[j] = 0xFF;
            }
    for (int k = 0; k < 3; k++)
    {
        reg[8 + k] = 0;
        if (sIs[k] == 0xFF)
            continue;
        const t_Voice *w = &v[sIs[k]];
        reg[8 + k] = level[w->vol];
        if (w->noise)
        {
            mixer &= (uint8_t)~(8 << k);
            if (w->vol > noise)
            {
                noise  = w->vol;
                reg[6] = (uint8_t)(w->period < 1 ? 1 : w->period > 31 ? 31 : w->period);
            }
        }
        else
        {
            mixer &= (uint8_t)~(1 << k);
            reg[k * 2]     = (uint8_t)w->period;
            reg[k * 2 + 1] = (uint8_t)(w->period >> 8);
        }
    }
    reg[7] = 0x40 | mixer;                              // The NABU's directions: A out, B in.
}

// ---------------------------------------------------------------------------
// Its power, and the file
// ---------------------------------------------------------------------------
static void aPower(void)
{
    memset(s6Ram, 0, sizeof(s6Ram));
    memset(aRam18, 0, sizeof(aRam18));
    memset(aRiotRam, 0, sizeof(aRiotRam));
    if (aCartRam != NULL)
        memset(aCartRam, 0, 0x20000);
    memset(mPal, 0, sizeof(mPal));
    memset(mLine, 0, sizeof(mLine));
    memset(tAudc, 0, sizeof(tAudc));
    memset(tAudv, 0, sizeof(tAudv));
    memset(pk, 0, sizeof(pk));
    mUsed[0] = mUsed[1] = 0;
    mMode = mWide = mKangaroo = mWrite = mHoley = mOffset = 0;
    mKill    = 0xFF;
    mBlank   = 0x80;
    mDma     = mNmi = false;
    mDpp     = mDll = mDl = mChar = 0;
    rOutA    = rDdrA = rOutB = rDdrB = rSet = 0;
    rShift   = 10;
    rFrom    = aClock;
    inOne[0] = inOne[1] = true;
    aWrites  = 0;
    aFrom    = aFrames;
    aBank    = aMapKind == MAP_SG && aLow == LOW_BANK0 && aBanks > 1 ? 1 : 0;
    aRamBank = aXm = 0;
#ifdef A78_FUJI
    if (mbOn)
        mbStart();
#endif
    aLineNo  = 0;
    aWait    = aWaitNext = false;
    aJam     = -1;
    aLines   = aPal ? 313 : 263;
    aTop     = aPal ? 45 : 18;
    s6Cyc    = 0;
    s6Irq    = false;
    aMap();
    s6ResetCpu();
}

static bool aVector(const uint8_t *rom, uint32_t at)     // A reset vector.
{
    uint32_t v = rom[at] | rom[at + 1] << 8;
    return v >= 0x4000 && v < 0xFFF0;
}

static bool aStarts(const uint8_t *rom, uint32_t n)     // A cartridge without banks of n bytes: its reset vector is in it, at a program.
{
    if (n < 0x400 || n > 0xC000)
        return false;
    uint32_t at = rom[n - 4] | rom[n - 3] << 8, from = 0x10000 - n;
    return at >= from && at < 0xFFFA && rom[at - from] != 0xFF && rom[at - from] != 0;
}

static bool aEmpty(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 1; i < n; i++)
        if (p[i] != p[0])
            return false;
    return true;
}

// The cartridge, a file of size bytes at p (room for it to 0x10000 more). NULL, or why not.
static const char *aCart(uint8_t *p, uint32_t size)
{
    uint32_t type = 0, says = 0;
    bool     xm = false, head = size > 128 && memcmp(p + 1, "ATARI7800", 9) == 0;

    aPal = false;
    if (head)
    {
        says = (uint32_t)p[49] << 24 | (uint32_t)p[50] << 16 | (uint32_t)p[51] << 8 | p[52];
        type = (uint32_t)p[53] << 8 | p[54];
        aPal = p[57] == 1;                           // (Old headers are full of FF.)
        xm   = p[63] == 1;
    }
    if (head || (size & 0x3FF) == 128)
    {
        p    += 128;
        size -= 128;
    }
    if (size < 0x400)
        return "Not an Atari 7800 cartridge:";
    aRom       = p;
    aMapKind   = MAP_FLAT;
    aLow       = LOW_BANK6;
    aPokey4    = (type & 0x01) != 0;
    aPokey45   = (type & 0x40) != 0 || xm;
    aXmOn      = xm;
    aXmNot     = false;
    aMirror    = (type & 0x80) != 0;
    if ((size & 0xFFF) != 0 && size > 0x1000 && !(size > 0xC000 && (size & 0x3FFF) >= 0x2000))
    {
        if ((size & 0xFF) == 0 && aStarts(p, size))
            ;
        else if ((size & 0xFFF) <= 0x100)               // A few bytes too many: those at its end.
            size &= ~0xFFFu;
        else
            for (; (size & 0xFFF) != 0; size++)         // Too few.
                p[size] = 0xFF;
    }
    if (size <= 0xC000 || (size < 0x10000 && !(type & 2)))
    {
        if (says != size && says >= 0x400 && says < size && !aStarts(p, size) && aStarts(p, says))
            size = says;
        else if (says > size && says <= 0xC000 && !aStarts(p, size))    // The rest of it is not there.
        {
            memset(p + size, 0xFF, says - size);
            size = says;
        }
        else if (!aStarts(p, size))                     // Or nothing is after it.
            for (uint32_t n = 0x1000; n < size; n += 0x1000)
                if (aStarts(p, n) && aEmpty(p + n, size - n))
                    size = n;
        if (size > 0xC000)
            size = 0xC000;
        if (size & 0xFF)
            return "Not an Atari 7800 cartridge:";
    }
    else
    {
        for (; (size & 0x3FFF) != 0; size++)            // Whole banks.
            p[size] = 0xFF;
        uint32_t banks = size >> 14, kind = type & 0xFF00;
        if (banks > 64)
            return "Too big for an Atari 7800 cartridge:";
        aMapKind = MAP_SG;
        aBanks   = (uint8_t)banks;
        if (banks == 8 && (kind == 0x100 || (!aVector(p, 0x1FFFC) && aVector(p, 0x1DFFC))))
            aMapKind = MAP_ACT;
        else if (banks == 4 && (kind == 0x200 || kind == 0x300 || (type == 0 && p[0xBFFF + 0x4000] != 0)))
            aMapKind = MAP_ABS;
        if (aMapKind != MAP_SG)
            aPokey4 = false;
        else if ((type & 0x08) || banks == 9)
        {
            aLow    = LOW_BANK0;
            aPokey4 = false;
            if (banks == 9 && !aVector(p, 0x23FFC) && aVector(p, 0x1FFFC))      // The first one is its last (for a Cuttle Cart 2).
            {
                memmove(p + 0x4000, p, 0x24000);
                memcpy(p, p + 0x24000, 0x4000);
            }
        }
        else if (type & 0x20)
            aLow = LOW_RAMS;
        else if ((type & 0x04) || kind == 0x500)
            aLow = LOW_RAM;
        else if (type & 0x01)
            aLow = LOW_NONE;
        if (aLow == LOW_RAM || aLow == LOW_RAMS)
            aPokey4 = false;
    }
    aRomSize = size;
#ifdef A78_FUJI
    mbOn = size >= 0x1000 && memcmp(p + size - 0x90, "FUJI", 4) == 0;       // FF70: FujiNet programs say so.
    if (mbOn && (p[size - 0x90 + 6] & 1) && aMapKind == MAP_SG && aLow == LOW_BANK6)
        aLow = LOW_RAM;
#endif
    A78_LOG("Atari 7800: %uK, type %04X, %s%s%s%s, %s", (unsigned)(size >> 10), (unsigned)type, aMapKind == MAP_FLAT ? "no banks" : aMapKind == MAP_SG ? "SuperGame" :
            aMapKind == MAP_ABS ? "Absolute" : "Activision", aPokey4 ? ", POKEY at 4000" : "", aPokey45 ? ", POKEY at 0450" : "", xm ? ", XM" : "", aPal ? "PAL" : "NTSC");
    return NULL;
}

// The same from a zip too (the first file in it that is big enough; unpacked after it). room: bytes at p.
static const char *aOpen(uint8_t *p, uint32_t size, uint32_t room)
{
    if (size > 30 && zip32(p) == 0x04034B50)
    {
        int            files = 0;
        const uint8_t *dir = zipDir(p, size, &files);
        for (int i = 0; dir != NULL && i < files && dir + 46 <= p + size && zip32(dir) == 0x02014B50; i++)
        {
            uint32_t from = zip32(dir + 42), pk = zip32(dir + 20), n = zip32(dir + 24), at = (size + 0x100) & ~3u;
            int      how = dir[10] | (dir[11] << 8);
            if (n >= 0x1000 && n <= 0x100080 && from + 30 <= size && at + n + 0x10000 <= room)
            {
                from += 30u + (p[from + 26] | (p[from + 27] << 8)) + (p[from + 28] | (p[from + 29] << 8));
                if (from <= size && pk <= size - from && ((how == 0 && pk == n) || how == 8))
                {
                    if (how == 0)
                        memcpy(p + at, p + from, n);
                    if (how == 0 || zipInflate(p + from, pk, p + at, n))
                        return aCart(p + at, n);
                }
            }
            dir += 46 + (dir[28] | (dir[29] << 8)) + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
        }
        return "No Atari 7800 cartridge in it:";
    }
    return aCart(p, size);
}

#ifndef A78_BARE
// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_A78Frame(void);

static const uint16_t aRgb[256] = {                      // 0RGB: 16 hues, 16 lights each (MAME's, 25.7 degrees).
    0x000, 0x111, 0x222, 0x333, 0x444, 0x555, 0x666, 0x777, 0x888, 0x999, 0xAAA, 0xBBB, 0xCCC, 0xDDD, 0xEEE, 0xFFF,
    0x200, 0x310, 0x420, 0x530, 0x640, 0x750, 0x860, 0x971, 0xA82, 0xB93, 0xCA4, 0xDB5, 0xEC6, 0xFD7, 0xFE8, 0xFF9,
    0x300, 0x400, 0x510, 0x620, 0x730, 0x840, 0x951, 0xA62, 0xB73, 0xC84, 0xD95, 0xEA6, 0xFB7, 0xFC8, 0xFD9, 0xFEA,
    0x400, 0x500, 0x600, 0x710, 0x821, 0x932, 0xA43, 0xB54, 0xC65, 0xD76, 0xE87, 0xF98, 0xFA9, 0xFBA, 0xFCC, 0xFDD,
    0x400, 0x501, 0x602, 0x713, 0x824, 0x935, 0xA46, 0xB57, 0xC68, 0xD79, 0xE8A, 0xF9B, 0xFAC, 0xFBD, 0xFCE, 0xFDE,
    0x303, 0x404, 0x504, 0x615, 0x726, 0x837, 0x948, 0xA59, 0xB6A, 0xC7B, 0xD8C, 0xE9D, 0xFAD, 0xFBE, 0xFCE, 0xFDE,
    0x205, 0x306, 0x407, 0x518, 0x629, 0x73A, 0x84B, 0x95C, 0xA6D, 0xB7E, 0xC8E, 0xD9E, 0xEAE, 0xFBE, 0xFCE, 0xFDE,
    0x007, 0x107, 0x218, 0x329, 0x43A, 0x54B, 0x65C, 0x76D, 0x87E, 0x98F, 0xA9F, 0xBAF, 0xCBF, 0xDCF, 0xEDF, 0xFEF,
    0x006, 0x017, 0x028, 0x139, 0x24A, 0x35B, 0x46C, 0x57D, 0x68E, 0x79F, 0x8AF, 0x9BF, 0xACF, 0xBDF, 0xCEF, 0xDFF,
    0x015, 0x026, 0x037, 0x048, 0x159, 0x26A, 0x37B, 0x48C, 0x59D, 0x6AE, 0x7BF, 0x8CF, 0x9DF, 0xAEF, 0xBFF, 0xCFF,
    0x022, 0x034, 0x045, 0x056, 0x067, 0x178, 0x289, 0x39A, 0x4AB, 0x5BC, 0x6CD, 0x7DE, 0x8EF, 0x9FF, 0xAFF, 0xBFF,
    0x021, 0x031, 0x042, 0x053, 0x065, 0x176, 0x287, 0x398, 0x4A9, 0x5BA, 0x6CB, 0x7DC, 0x8ED, 0x9FD, 0xAFE, 0xBFF,
    0x021, 0x031, 0x041, 0x052, 0x162, 0x273, 0x384, 0x495, 0x5A6, 0x6B7, 0x7C8, 0x8D9, 0x9EA, 0xAFB, 0xBFB, 0xCFC,
    0x021, 0x031, 0x041, 0x151, 0x261, 0x371, 0x481, 0x592, 0x6A3, 0x7B4, 0x8C5, 0x9D6, 0xAE7, 0xBF8, 0xCF9, 0xDFA,
    0x010, 0x120, 0x230, 0x340, 0x450, 0x560, 0x670, 0x781, 0x892, 0x9A3, 0xAB4, 0xBC5, 0xCD6, 0xDE7, 0xEF8, 0xFF8,
    0x100, 0x210, 0x320, 0x430, 0x540, 0x650, 0x760, 0x871, 0x982, 0xA93, 0xBA4, 0xCB5, 0xDC6, 0xED7, 0xFE8, 0xFF9
};

static uint16_t aRgbOf(uint8_t c)                        // PAL has the greens of hue 14 first, then the others.
{
    if (aPal && c >= 16)
        c = (uint8_t)((c < 32 ? 0xE0 : (c & 0xF0) - 0x10) | (c & 15));
    return aRgb[c];
}

static uint8_t  aButton;                                // The joystick's button: 0 the left one, 1 the right one, 2 both.
static uint8_t  aPress, aPressFor;                      // A switch that is pressed (inSwitch's bit), pictures left.
static uint8_t  aFire1, aFire2;                         // Pictures that a key's (a second button's) press lasts.
static uint8_t  kHeld;                                  // Right left up down >>> <<< NO YES.
static uint16_t aFit;                                   // A TMS9918A's: pictures since more than 192 lines were wanted.

#define A78_HOLD        10

static void aPushed(uint8_t bit)                        // RESET, SELECT, PAUSE: for a moment.
{
    aPress    = bit;
    aPressFor = A78_HOLD;
}

static void aLever(uint8_t bit) { inSwitch ^= bit; }    // A difficulty's.

static uint8_t aStick(uint8_t s)                        // Up 1, down 2, left 4, right 8: pressed.
{
    return (uint8_t)((s & NFW_UP ? 1 : 0) | (s & NFW_DOWN ? 2 : 0) | (s & NFW_LEFT ? 4 : 0) | (s & NFW_RIGHT ? 8 : 0));
}

static uint8_t aButtons(uint8_t s)                      // Left 1, right 2.
{
    return (uint8_t)(!(s & NFW_BTN_L) ? 0 : aButton == 0 ? 1 : aButton == 1 ? 2 : 3);
}

static void aControls(t_Z80CPU *cpu)                    // Once in a picture.
{
    for (int b; (b = NabuConsole_Key()) >= 0;)
    {
        if (b >= 0xE0 && b < 0xE8)
            kHeld |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            kHeld &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b == ' ')
            aFire1 = A78_HOLD;
        else if (b == 0x84 || (b | 0x20) == 'b')        // A joystick's button 2, let go.
            aFire2 = A78_HOLD;
        else if (b == '\r' || b == '\n' || b == '1')
            aPushed(1);
        else if (b == 0x1B || b == '\t' || b == '2')
            aPushed(2);
        else if (b == 0xE9 || (b | 0x20) == 'p' || b == '3')
            aPushed(8);
        else if (b == '4' || b == '5')
            aLever(b == '4' ? 0x40 : 0x80);
        else if (b == '9')
            mMiddle = !mMiddle;
        else if (b == 0xE8)                             // SYM.
            nfwSwap ^= 1;
    }
    uint8_t s1 = nfwStick(nfwSwap), s2 = nfwStick(nfwSwap ^ 1), k = kHeld;
    uint8_t one = aStick(s1), b1 = aButtons(s1), b2 = aButtons(s2);
    one |= (uint8_t)((k & 4 ? 1 : 0) | (k & 8 ? 2 : 0) | (k & 2 ? 4 : 0) | (k & 1 ? 8 : 0));
    if (aFire1 != 0 || (k & 0x50))
        b1 |= 1;
    if (aFire2 != 0 || (k & 0xA0))
        b1 |= 2;
    aFire1 -= aFire1 != 0;
    aFire2 -= aFire2 != 0;
    inSticks  = (uint8_t)~(one << 4 | aStick(s2));
    inButtons = (uint8_t)((b2 & 2 ? 1 : 0) | (b1 & 2 ? 2 : 0) | (b2 & 1 ? 4 : 0) | (b1 & 1 ? 8 : 0));
    inSwitch |= 0x0B;
    if (aPressFor != 0)
    {
        aPressFor--;
        inSwitch &= (uint8_t)~aPress;
    }
}

static uint8_t aReg[11];                                // The sound chip's, as they were: what is not heard stays.

static void aHear(t_Z80CPU *cpu)
{
    aSound(aReg);
    for (int i = 0; i < 11; i++)
        if (i != 6 || (aReg[7] & 0x38) != 0x38)
            NabuConsole_Psg(cpu, (uint8_t)i, aReg[i]);
}

static void aQuiet(bool on)                             // The menu is there: no sound.
{
    for (int n = 0; on && n < 3; n++)
        NabuConsole_Psg(&nfwCpu, (uint8_t)(8 + n), 0);
}

static void aColours(void)
{
    for (int i = 0; i < 256; i++)
        picRgb[i] = aRgbOf((uint8_t)i);
    picRgbNew = true;
}

#ifndef NABU_HOST
static struct { uint32_t us, max, frames, at; } aProf;
#endif

static void aRedraw(t_Z80CPU *cpu) { picRedraw(cpu); }  // After the menu.

void A78_HOT NabuA78_Line(t_Z80CPU *cpu)
{
    if (!aOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
#ifndef NABU_HOST
    uint32_t t0 = (uint32_t)time_us_64();
#endif
    aLine();
    if (aReady)                                         // Its pictures are not the NABU's: 59.8 a second, or PAL's 50.
    {
        aReady = false;
        memcpy(picBuf, aPic, sizeof(picBuf));
#ifdef PIC_TMS
        int from = mFirstWas < 24 ? mFirstWas : 24, to = mLastWas > 215 ? mLastWas : 215;
        if (from < picTmsTop || to >= picTmsTop + picTmsH)
        {
            from = from < picTmsTop ? from : picTmsTop;
            to   = to >= picTmsTop + picTmsH ? to : picTmsTop + picTmsH - 1;
            picTmsTop = from;
            picTmsH   = to - from + 1;
            aFit      = 0;
        }
        else if (from > picTmsTop || to < picTmsTop + picTmsH - 1)
        {
            if (++aFit > 300)
            {
                picTmsTop = from;
                picTmsH   = to - from + 1;
                aFit      = 0;
            }
        }
        else
            aFit = 0;
#endif
    }
#ifndef NABU_HOST
    uint32_t us = (uint32_t)time_us_64() - t0;
    aProf.us += us;
    aProf.max = us > aProf.max ? us : aProf.max;
#endif
    if (picY == 232)
        aHear(cpu);
    if (picY == 240)
    {
        picBorder = mPal[0] & mKill;
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_A78Frame();
#else
        if (++aProf.frames == 600)
        {
            uint32_t now = (uint32_t)time_us_64();
            A78_LOG("Atari 7800: 600 frames in %u ms, %u%% of it the machine, a line %u us at most\r\n", (unsigned)((now - aProf.at) / 1000),
                    (unsigned)(aProf.us / ((now - aProf.at) / 100 + 1)), (unsigned)aProf.max);
            memset(&aProf, 0, sizeof(aProf));
            aProf.at = now;
        }
#endif
    }
    if (picY == 0)
        aControls(cpu);
}

#ifndef NABU_HOST
void A78_HOT NabuA78_Run(t_Z80CPU *cpu)
{
    NabuA78_Line(cpu);
    picPace();
}
#endif

static void NabuA78_Start(t_Z80CPU *cpu)
{
    memset(picBuf, 0, sizeof(picBuf));
    memset(aPic, 0, sizeof(aPic));
    mFirst = mFirstWas = A78_SHOWN;
    mLast  = mLastWas = -1;
    aPower();
    aColours();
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
    aOn        = true;
    f18Restore = true;
}
#endif
