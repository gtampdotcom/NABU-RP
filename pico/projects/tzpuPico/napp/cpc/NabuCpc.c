// NabuCpc.c - the Amstrad CPC 6128 for the NABU picoZ80 (cpc.c: its plugin).
//   The Z80 in the CPC's microseconds (NabuCpcZ80.inl), 128K, the gate array and the CRTC (an HD6845S, type 0) character by
//   character, the 8255, the AY-3-8912 (the NABU's own plays it), the disk drive (NabuCpcDisk.inl). 50 pictures a second,
//   shown as the NABU's 60 have room.
//   cpcPic, the monitor's 240 lines of 256 dots: 32 characters as they are; a wider screen squeezed (five dots as four) or cut;
//   80 columns as letters of 6 dots: all 80 on an F18A or PICO9918 (NabuHi.inl), else 42 of them. A cartridge: the CPC Plus's ASIC (NabuCpcPlus.inl).
//   Defined C_BARE it is the machine alone (a test's).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#ifndef C_BARE
#include "napp_fw.h"

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#ifdef __arm__
#define HI_FAR          __attribute__((section(".psram.hi")))
#endif
#include "NabuHi.inl"
#endif
#include "NabuZip.inl"

#if defined(__arm__)
#define CPC_HOT         __attribute__((section(".time_critical.cpc")))
#else
#define CPC_HOT
#endif
#ifndef CPC_LOG
#define CPC_LOG(...)    ((void)0)
#endif

#define CPC_ROMS        0xC000                          // OS, BASIC, AMSDOS.
#define CPC_LINES       240
#define C_LINE          64                              // us: what NabuCpc_Line runs.

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static bool           cOn, cReady;
static uint8_t        cRam[0x10000];
static uint8_t       *cRam2;                            // The other 64K, in PSRAM.
static const uint8_t *cRomX[7];                         // ROMs 1 to 6 of the expansion port, 16K each; NULL: not there.
static bool           cRomRuns;                         // fdFile has that one's commands.
static uint8_t       *cRomOwn;                          // 16K for the one that is opened as a file.
static const uint8_t *cRoms;
static const uint8_t *cRd[4];                           // Biased: cRd[a >> 14][a].
static uint8_t       *cWr[4];
static uint8_t        cPic[CPC_LINES][256];
static uint32_t       cFrames, cBase;                   // cBase: us before the line that is run.

static uint8_t        gaPen, gaInk[17], gaMode, gaModeNew, gaRmr, gaBank, gaRom;       // gaInk: 0-26, 16 the border.
static uint8_t        gaR52, gaVs;
static uint32_t       gaPens1[256], gaPens0[256];       // A byte's four dots of mode 1; its two of mode 0, twice each.

static struct
{
    uint8_t  r[18], sel, hcc, vcc, vlc, adj, hsc, vsc;
    bool     hde, vde, hs, vs, inAdj, vsHad;
    uint16_t ma, row;
    int32_t  t;                                         // Up to here all is done.
} cr;

// The monitor.
static int            mX, mY;                           // Characters since the HSYNC came, lines since the VSYNC.
static uint8_t        mLine[48 * 16];                   // The line, from its 14th character on: 8 dots each, or 16.
static bool           mHi;                              // Mode 2: 16.
static int            mFrom, mTo, mMin, mMax;           // Where the screen is in this line; in this picture.
static int            mWin = 18, mWide = 40;            // The picture's first character, how many: from the last one.
static int            mFirstWas, mLastWas;
static int            mTop = 52, mFirst, mLast;          // The picture's first line; the screen's, of this one.
static bool           mReady;

static uint8_t        cView;                            // The menu's: 0 squeezed if it must be, 1 its middle, 2 left, 3 right.
static uint8_t        cCols;                            // 80 columns: 0 where something is written, 1 left, 2 middle, 3 right, 4 all of it small; 5 all of it (mWideOn).
// 80 columns whole: a picture that is all mode 2 is made of 480 dots, two in a byte, for NabuHi.inl.
static bool           mWideCan;                         // An F18A or PICO9918.
static bool           mWideOn, mWideWas;                // This picture is; the last whole one was.
static int            mWideN, mLinesHi, mLinesLo;       // Pictures that could be, one after the other; this one's lines of mode 2, of others.
static int            mShift;                           // Its first row of letters is at a row of the VDP's.
static uint8_t        mSlot[256], mSlotInk[16], mSlots; // Its 16 colours: which one an ink is + 1; whose they are.
static bool           cGreen;
static __attribute__((unused)) void cColsBy(int d)       // The next that there is: 5, 0-3 with an F18A, else 0-4.
{
    int at = mWideCan ? (cCols + 1) % 6 : cCols;        // (5 is 0.)
    at = d < 0 ? (at + 4) % 5 : (at + 1) % 5;
    cCols = (uint8_t)(mWideCan ? (at + 5) % 6 : at);
}

static uint8_t        ppi[4], ayAddr, ayShadow[16];
static uint8_t        cKeys[10];                        // 1: down.
static uint8_t        cJoy[2];

// The sound: what the AY's registers were given, and when (1: two lines).
#define SND_RING        1024
#define SND_HZ          7812
#define SND_AHEAD       170
static uint32_t       sndRing[SND_RING];                // Time << 16 | register << 8 | value.
static volatile uint32_t sndIn, sndOut;
static volatile uint16_t sndMade, sndPlayed;
static volatile bool  sndGo;
static uint8_t        sndHas[16];

static void CPC_HOT cpcOut(uint16_t port, uint8_t v, int32_t at);
static uint8_t CPC_HOT cpcIn(uint16_t port, int32_t at);
static void CPC_HOT crTill(int32_t to);
static void CPC_HOT cMap(void);
static void CPC_HOT asWrite(uint16_t a, uint8_t v);
static uint8_t CPC_HOT asTaken(void);
static void CPC_HOT sndReg(uint8_t reg, uint8_t v);
static bool           cRegs;                            // The ASIC's registers are at 4000.
static uint8_t CPC_HOT cTaken(void);

#define ZRD(a)          (cRd[(uint16_t)(a) >> 14][(uint16_t)(a)])
static inline void cPut(uint16_t a, uint8_t v)
{
    if (__builtin_expect(cRegs && (a >> 14) == 1, 0))
        asWrite(a, v);
    else
        cWr[a >> 14][a] = v;
}
#define ZWR(a, v)       cPut((uint16_t)(a), (uint8_t)(v))
#define ZIN(p, at)      cpcIn(p, at)
#define ZOUT(p, v, at)  cpcOut(p, v, at)
#define ZACK()          cTaken()
#define Z_HOT           CPC_HOT
#include "cpc/NabuCpcZ80.inl"

static int32_t cAt;                                     // The time of the access that is made.
static inline uint32_t fdNow(void) { return cBase + (uint32_t)cAt; }
#include "cpc/NabuCpcDisk.inl"

// The monitor's part is below; the ASIC has these of it.
#include "cpc/NabuCpcPlus.inl"

static uint8_t CPC_HOT cTaken(void)
{
    gaR52 &= 0x1F;
    if (asOn)
        return asTaken();
    z.irq = false;
    return 0xFF;
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static bool cPlus;                                      // The menu's machine for disks: a 6128 Plus, from its next RESET.

static const uint8_t *cBank(int n)                      // A bank of the cartridge; without one it is the Plus's own: OS, BASIC, -, AMSDOS.
{
    if (asCart != NULL)
        return asCart + (n & asMask) * 0x4000;
    return cRoms + ((n & 3) == 0 ? 0 : (n & 3) == 3 ? 0x8000 : 0x4000);
}

static void CPC_HOT cMap(void)
{
    static const uint8_t bank[8][4] = { { 0, 1, 2, 3 }, { 0, 1, 2, 7 }, { 4, 5, 6, 7 }, { 0, 3, 2, 7 }, { 0, 4, 2, 3 }, { 0, 5, 2, 3 }, { 0, 6, 2, 3 }, { 0, 7, 2, 3 } };
    for (int i = 0; i < 4; i++)
    {
        int      b = bank[gaBank & 7][i];
        uint8_t *p = (b < 4 ? cRam + (b << 14) : cRam2 + ((b - 4) << 14)) - (i << 14);
        cRd[i] = cWr[i] = p;
    }
    cRegs = false;
    if (asOn)                                           // Its own banks: the lower one at 0000, 4000 or 8000.
    {
        int how = asOpen ? (asRmr2 >> 3) & 3 : 0, at = how == 3 ? 0 : how;
        if (!(gaRmr & 4))
            cRd[at] = cBank(asOpen ? asRmr2 & 7 : 0) - (at << 14);
        if (how == 3)
        {
            cRegs  = true;
            cRd[1] = asPage - 0x4000;
        }
        if (!(gaRmr & 8))
            cRd[3] = (asCart == NULL && gaRom < 7 && cRomX[gaRom] != NULL ? cRomX[gaRom] : cBank(gaRom >= 128 ? gaRom & 31 : gaRom == 7 ? 3 : 1)) - 0xC000;
        return;
    }
    if (!(gaRmr & 4))
        cRd[0] = cRoms;
    if (!(gaRmr & 8))
        cRd[3] = (gaRom == 7 ? cRoms + 0x8000 : gaRom < 7 && cRomX[gaRom] != NULL ? cRomX[gaRom] : cRoms + 0x4000) - 0xC000;
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static void cPens(void)
{
    for (int b = 0; b < 256; b++)
    {
        uint32_t v = 0;
        for (int i = 0; i < 4; i++)
            v |= (uint32_t)(((b >> (7 - i)) & 1) | (((b >> (3 - i)) & 1) << 1)) << (i * 8);
        gaPens1[b] = v;
        v = 0;
        for (int i = 0; i < 2; i++)
        {
            int c = b << i;
            v |= (uint32_t)(((c >> 7) & 1) | (((c >> 3) & 1) << 1) | (((c >> 5) & 1) << 2) | (((c >> 1) & 1) << 3)) * 0x0101u << (i * 16);
        }
        gaPens0[b] = v;
    }
}

static void CPC_HOT mDraw(int n)                        // n characters, from the CRTC's hcc on, at mX.
{
    int x = mX - 14;
    if (mX < 14)
    {
        int skip = 14 - mX < n ? 14 - mX : n;
        n -= skip;
        x  = 0;
        if (n <= 0)
            return;
        if (cr.hde && cr.vde && mFrom > mX)
            mFrom = mX;
        if (cr.hde && cr.vde)                           // (The screen's part that nobody sees.)
        {
            uint32_t ma = cr.ma + cr.hcc + (uint32_t)skip;
            cr.ma = (uint16_t)(cr.ma + skip);
            mX   += skip;
            mDraw(n);
            mX   -= skip;
            cr.ma = (uint16_t)(cr.ma - skip);
            (void)ma;
            return;
        }
    }
    if (x + n > 48)
        n = 48 - x;
    if (n <= 0)
        return;
    uint8_t *to = mLine + x * (mHi ? 16 : 8);
    if (!cr.hde || !cr.vde || (cr.r[8] & 0x30) == 0x30)
    {
        memset(to, gaInk[16], (size_t)n * (mHi ? 16 : 8));
        return;
    }
    if (x + 14 < mFrom)
        mFrom = x + 14;
    if (x + 14 + n > mTo)
        mTo = x + 14 + n;
    uint32_t ma = cr.ma + cr.hcc, ra = (uint32_t)((cr.vlc + ((asScroll >> 4) & 7)) & 7) << 11;
    for (; n > 0; n--, ma++)
    {
        const uint8_t *b = cRam + (((ma & 0x3000) << 2) | ra | ((ma & 0x3FF) << 1));
        switch (gaMode)
        {
            case 0: case 3:
                for (int i = 0; i < 2; i++, to += 4)
                {
                    uint32_t p = gaPens0[b[i]];
                    if (gaMode == 3)
                        p &= 0x03030303;
                    to[0] = to[1] = gaInk[p & 15];
                    to[2] = to[3] = gaInk[p >> 16 & 15];
                }
                break;
            case 1:
                for (int i = 0; i < 2; i++, to += 4)
                {
                    uint32_t p = gaPens1[b[i]];
                    to[0] = gaInk[p & 255];
                    to[1] = gaInk[p >> 8 & 255];
                    to[2] = gaInk[p >> 16 & 255];
                    to[3] = gaInk[p >> 24];
                }
                break;
            default:
                for (int i = 0; i < 2; i++)
                    for (int m = 0x80; m != 0; m >>= 1)
                        *to++ = gaInk[(b[i] & m) != 0];
                break;
        }
    }
}

// 320 dots as 256: of five, one goes that is as the one before it (the middle one if none is): thin lines stay.
static void CPC_HOT mSqueeze(uint8_t *to, const uint8_t *from)
{
    for (int i = 0; i < 64; i++, from += 5, to += 4)
    {
        int out = from[2] == from[1] ? 2 : from[3] == from[2] ? 3 : from[1] == from[0] ? 1 : from[4] == from[3] ? 4 : 2, k = 0;
        for (int j = 0; j < 5; j++)
            if (j != out)
                to[k++] = from[j];
    }
}

// 80 columns: is it written at the right only? (Each row's two ends are compared with what they were.)
static bool CPC_HOT mFollow(int y, const uint8_t *line)
{
    static uint32_t was[32][2], now[2];
    static bool     right, left, changed[2];
    int             row = (y >> 3) & 31;
    if (y == 0)
    {
        if (changed[0] || changed[1])
            right = !changed[0];
        changed[0] = changed[1] = false;
    }
    for (int s = 0; s < 2; s++)
    {
        const uint8_t *p = line + (s ? 42 * 8 : 0);
        for (int i = 0; i < 38 * 8; i += 2)
            now[s] = now[s] * 31 + p[i] + p[i + 1] * 7u;
        if ((y & 7) == 7)
        {
            if (was[row][s] != now[s])
                changed[s] = true;
            was[row][s] = now[s];
            now[s] = 0;
        }
    }
    (void)left;
    return right;
}

static uint8_t CPC_HOT mSlotNew(uint8_t ink)            // (More than 16: the last one. They are given again in the next picture.)
{
    if (mSlots < 16)
    {
        mSlotInk[mSlots++] = ink;
        mSlot[ink] = mSlots;
        return mSlots;
    }
    mSlots = 17;
    return 16;
}
static inline uint8_t mSlotOf(uint8_t ink) { return (uint8_t)((mSlot[ink] != 0 ? mSlot[ink] : mSlotNew(ink)) - 1); }

static void CPC_HOT mLineWide(uint8_t *to)              // 80 letters of 6 dots, two dots in a byte, the left one high.
{
    int all = mWide * 2;
    memset(to, mSlotOf(gaInk[16]) * 0x11, 240);
    if (mTo <= mFrom || !mHi)
        return;
    const uint8_t *from = mLine + (mWin - 14) * 16;
    uint8_t was = from[0], slot = mSlotOf(was);
#define DOT(i)  (from[i] == was ? slot : (was = from[i], slot = mSlotOf(was)))
    to += (80 - all) / 2 * 3;
    for (int i = 0; i < all; i++, from += 8, to += 3)
    {
        uint8_t a = DOT(0), b = DOT(1), c = DOT(3), d = DOT(4), e = DOT(6), f = DOT(7);
        to[0] = (uint8_t)(a << 4 | b);
        to[1] = (uint8_t)(c << 4 | d);
        to[2] = (uint8_t)(e << 4 | f);
    }
#undef DOT
}

static void CPC_HOT mLineOut(void)                      // The line is whole: to the picture.
{
    int y = mY - mTop;
    if (mTo > mFrom)
    {
        mFirst = mY < mFirst ? mY : mFirst;
        mLast  = mY;
        mMin = mFrom < mMin ? mFrom : mMin;
        mMax = mTo > mMax ? mTo : mMax;
        if (mHi)
            mLinesHi++;
        else
            mLinesLo++;
    }
    if (mWideOn)
        y -= mShift;
    if (y >= 0 && y < CPC_LINES && mWideOn)
        mLineWide(cPic[y]);
    else if (y >= 0 && y < CPC_LINES)
    {
        uint8_t *to = cPic[y];
        int      win = mWin, wide = mWide;
        if (wide > 32 && cView != 0)
        {
            win += cView == 1 ? 4 : cView == 2 ? 0 : 8;
            wide = 32;
        }
        const uint8_t *from = mLine + (win - 14) * (mHi ? 16 : 8);
        if (!mHi)
        {
            if (wide <= 32)
                memcpy(to, from, 256);
            else
                mSqueeze(to, from);
        }
        else if (mTo > mFrom && cCols == 4)             // All of it: two dots as one, the one that differs, and then as above.
        {
            uint8_t half[320], was = 0xFF;
            from = mLine + (mWin - 14) * 16;
            for (int i = 0; i < 320; i++)
                half[i] = was = from[i * 2] != was ? from[i * 2] : from[i * 2 + 1];
            if (mWide <= 32)
                memcpy(to, half, 256);
            else
                mSqueeze(to, half);
        }
        else if (mTo <= mFrom)
            memset(to, gaInk[16], 256);
        else                                            // Letters of 6 dots: without their third and sixth, which are the best to miss (M, 8, a).
        {
            int all = mWide * 2, show = all < 42 ? all : 42, first;
            from = mLine + (mWin - 14) * 16;
            bool right = all == 80 && mFollow(y, from);
            first = cCols == 1 ? 0 : cCols == 2 ? (all - show) / 2 : cCols == 3 || right ? all - show : 0;
            memset(to, gaInk[16], 256);
            to   += (256 - show * 6) / 2;
            from += first * 8;
            for (int i = 0; i < show; i++, from += 8, to += 6)
            {
                to[0] = from[0];
                to[1] = from[1];
                to[2] = from[3];
                to[3] = from[4];
                to[4] = from[6];
                to[5] = from[7];
            }
        }
    }
    mFrom = 99;
    mTo   = 0;
}

static void CPC_HOT mFrame(void)                        // The beam goes to the top.
{
    if (mMax > mMin)
    {
        int w = mMax - mMin;
        if (w <= 32)
        {
            mWide = 32;
            mWin  = mMin >= 22 && mMax <= 54 ? 22 : mMin - (32 - w) / 2;
        }
        else
        {
            mWide = 40;
            mWin  = w > 40 || (mMin >= 18 && mMax <= 58) ? 18 : mMin - (40 - w) / 2;
        }
        if (mWin < 14)
            mWin = 14;
        if (mWin + mWide > 62)
            mWin = 62 - mWide;
    }
    // Its lines: the middle ones, but higher or lower if they are not all of it. (A picture alone moves nothing.)
    static uint8_t same;
    int            top = 52;
    if (mLast - mFirst >= CPC_LINES)
        top = (mFirst + mLast + 1 - CPC_LINES) / 2;
    else if (mLast > mFirst && mFirst < top)
        top = mFirst;
    else if (mLast >= top + CPC_LINES)
        top = mLast + 1 - CPC_LINES;
    top = top < 30 ? 30 : top > 72 ? 72 : top;
    if (top == mTop)
        same = 0;
    else if (++same >= 8)
    {
        mTop = top;
        same = 0;
    }
    // Is the next one of 80 columns whole? From the third on that has mode 2 only; not when it has anything else.
    mReady   = !mWideOn || mLinesLo == 0;               // (With something else it is not shown: the next one is.)
    mWideWas = mWideOn;
    if (mLinesHi + mLinesLo > 0)
        mWideN = mLinesLo > 0 ? 0 : mWideN < 3 ? mWideN + 1 : 3;
    mWideOn = mWideCan && cCols == 5 && mWideN >= 3;
    if (mWideOn && mFirst < 999)
        mShift = (mFirst - mTop) & 7;
    if (mWideOn && (!mWideWas || mSlots > 16))
    {
        memset(mSlot, 0, sizeof(mSlot));
        mSlots = 0;
    }
    mLinesHi = mLinesLo = 0;
    mFirstWas = mFirst;
    mLastWas  = mLast;
    mFirst = 999;
    mLast  = 0;
    mMin   = 99;
    mMax   = 0;
    mY     = 0;
    cFrames++;
}

// ---------------------------------------------------------------------------
// The CRTC and the gate array's interrupts
// ---------------------------------------------------------------------------
static void CPC_HOT crVsync(void)
{
    cr.vs    = true;
    cr.vsHad = true;
    cr.vsc   = 0;
    gaVs     = 2;
    if (mY >= 200)
        mFrame();
}

static inline void crIrq(void)                          // The 52nd line's.
{
    if (!asOn)
        z.irq = true;
    else if (asPri == 0)
        asRaster = z.irq = true;
}

static void CPC_HOT crHsEnd(void)
{
    gaR52++;
    if (gaVs != 0 && --gaVs == 0)
    {
        if (gaR52 >= 32)
            crIrq();
        gaR52 = 0;
    }
    else if (gaR52 >= 52)
    {
        gaR52 = 0;
        crIrq();
    }
    if (asOn)
    {
        if (asPri != 0 && (cr.vcc << 3 | (cr.vlc & 7)) == asPri && !cr.inAdj)
        {
            asRaster = z.irq = true;
            gaR52   &= 0x1F;
        }
        if (asDcsr & 7)
            asSound();
    }
}

static void CPC_HOT crNewLine(void)
{
    bool    frame = false, last = cr.vlc == cr.r[9];
    int     was = cr.vcc << 3 | (cr.vlc & 7);
    cr.hcc = 0;
    if (cr.vs && ++cr.vsc >= ((cr.r[3] >> 4) ? cr.r[3] >> 4 : 16))
        cr.vs = false;
    if (cr.inAdj)
    {
        cr.vlc = last ? 0 : (cr.vlc + 1) & 31;
        if (++cr.adj >= cr.r[5])
            frame = true;
    }
    else if (last)
    {
        cr.vlc = 0;
        if (cr.vcc == cr.r[4])
        {
            if (cr.r[5] != 0)
            {
                cr.inAdj = true;
                cr.adj   = 0;
                cr.vcc   = (cr.vcc + 1) & 127;
                cr.vsHad = false;
            }
            else
                frame = true;
        }
        else
        {
            cr.vcc   = (cr.vcc + 1) & 127;
            cr.vsHad = false;
        }
    }
    else
        cr.vlc = (cr.vlc + 1) & 31;
    if (frame)
    {
        cr.inAdj = cr.vsHad = false;
        cr.vcc   = cr.vlc = 0;
        cr.row   = (uint16_t)(((cr.r[12] & 0x3F) << 8) | cr.r[13]);
        cr.vde   = true;
    }
    if (asSplit != 0 && was == asSplit && !frame)
        cr.row = asSsa;
    cr.ma = cr.row;
    asHde = mX;
    if (cr.vcc == cr.r[6])
        cr.vde = false;
    if (cr.vcc == cr.r[7] && !cr.vs && !cr.vsHad)
        crVsync();
    cr.hde = true;
}

static int CPC_HOT crNext(void)                         // Characters until something happens.
{
    int h = cr.hcc, n = 256 - h, d;
    if ((d = cr.r[0] + 1 - h) > 0 && d < n) n = d;
    if (cr.hde && (d = cr.r[1] - h) >= 0 && d < n) n = d;
    if (cr.hs)
    {
        if ((d = (cr.r[3] & 15) - cr.hsc) > 0 && d < n) n = d;
    }
    else if ((d = cr.r[2] - h) > 0 && d < n) n = d;
    return n;
}

static void CPC_HOT crTill(int32_t to)
{
    while (cr.t < to)
    {
        int n = crNext();
        if (n > to - cr.t)
            n = to - cr.t;
        if (n > 0)
        {
            mDraw(n);
            mX    += n;
            cr.t  += n;
            cr.hcc = (uint8_t)(cr.hcc + n);
            if (cr.hs)
                cr.hsc = (uint8_t)(cr.hsc + n);
        }
        if (cr.hde && cr.hcc == cr.r[1])                // The row's end.
        {
            if (((cr.vlc + ((asScroll >> 4) & 7)) & (asScroll & 0x70 ? 7 : 31)) == cr.r[9])
                cr.row = (uint16_t)(cr.ma + cr.hcc);
            cr.hde = false;
            if (asOn && cr.vde)
                asLine(cr.vcc << 3 | (cr.vlc & 7));
        }
        if (cr.hs && cr.hsc >= (cr.r[3] & 15))
        {
            cr.hs = false;
            crHsEnd();
        }
        if (n > 0 && cr.hcc == (uint8_t)(cr.r[0] + 1))
        {
            crNewLine();
            if (cr.r[1] == 0)
                cr.hde = false;
        }
        if (n > 0 && !cr.hs && cr.hcc == cr.r[2] && (cr.r[3] & 15) != 0)
        {
            cr.hs  = true;
            cr.hsc = 0;
            mLineOut();
            mX     = 0;
            gaMode = gaModeNew;
            mHi    = gaMode == 2;
            if (++mY > 360)                             // No VSYNC: it runs on by itself.
                mFrame();
        }
    }
}

static int CPC_HOT crHorizon(void)                      // From cr.t: not later than the next interrupt.
{
    int w = cr.r[3] & 15;
    if (cr.hs)
        return w > cr.hsc ? w - cr.hsc : 1;
    if (cr.hcc < cr.r[2] && cr.r[2] <= cr.r[0])
        return cr.r[2] - cr.hcc + w;
    int n = cr.r[0] + 1 - cr.hcc;
    return n > 0 ? n + (cr.r[2] <= cr.r[0] ? cr.r[2] + w : 0) : 1;
}

// ---------------------------------------------------------------------------
// The sound
// ---------------------------------------------------------------------------
static inline uint16_t sndTime(int32_t at)
{
    return (uint16_t)((cBase + (uint32_t)at) >> 7);
}

static void CPC_HOT sndPut(uint8_t reg, uint8_t v)
{
    if (reg != 13 && sndHas[reg] == v)
        return;
    uint32_t in = sndIn;
    if (in - sndOut >= SND_RING)
        return;
    sndHas[reg] = v;
    sndRing[in % SND_RING] = (uint32_t)sndTime(cAt) << 16 | (uint32_t)reg << 8 | v;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    sndIn = in + 1;
}

// Its clock is 1 MHz, the NABU's AY has 1.79: longer periods.
static void CPC_HOT sndReg(uint8_t reg, uint8_t v)
{
    uint32_t p;
    switch (reg)
    {
        case 0: case 1: case 2: case 3: case 4: case 5:
            reg &= 6;
            p = ayShadow[reg] | ((ayShadow[reg + 1] & 15) << 8);
            p = p == 0 ? 2 : (p * 1833 + 512) >> 10;
            p = p > 4095 ? 4095 : p;
            sndPut(reg, (uint8_t)p);
            sndPut((uint8_t)(reg + 1), (uint8_t)(p >> 8));
            break;
        case 6:
            p = ((v & 31u) * 1833 + 512) >> 10;
            sndPut(6, (uint8_t)(p > 31 ? 31 : p));
            break;
        case 7:
            sndPut(7, (v & 0x3F) | 0x40);
            break;
        case 8: case 9: case 10:
            sndPut(reg, v & 31);
            break;
        case 11: case 12:
            p = ayShadow[11] | (ayShadow[12] << 8);
            p = (p * 1833 + 512) >> 10;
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

// ---------------------------------------------------------------------------
// The ports
// ---------------------------------------------------------------------------
static uint8_t cKeyLine(void)
{
    int n = ppi[2] & 15;
    return n < 10 ? (uint8_t)~cKeys[n] : 0xFF;
}

static uint8_t CPC_HOT ayRead(void)
{
    static const uint8_t mask[16] = { 255, 15, 255, 15, 255, 15, 31, 255, 31, 31, 31, 255, 255, 15, 255, 255 };
    if (ayAddr == 14)
        return (ayShadow[7] & 0x40) ? cKeyLine() & ayShadow[14] : cKeyLine();
    return ayAddr < 16 ? ayShadow[ayAddr] & mask[ayAddr] : 0xFF;
}

static void CPC_HOT ayBus(void)                         // Port C's upper two bits.
{
    switch (ppi[2] >> 6)
    {
        case 3: ayAddr = ppi[0]; break;
        case 2:
            if (ayAddr < 16)
            {
                ayShadow[ayAddr] = ppi[0];
                sndReg(ayAddr, ppi[0]);
            }
            break;
        default: break;
    }
}

static void CPC_HOT cpcOut(uint16_t port, uint8_t v, int32_t at)
{
    cAt = at;
    if ((port & 0xC000) == 0x4000)                      // The gate array.
    {
        switch (v >> 6)
        {
            case 0: gaPen = v & 16 ? 16 : v & 15; break;
            case 1:
            {
                static const uint8_t ink[32] = { 13, 13, 19, 25, 1, 7, 10, 16, 7, 25, 24, 26, 6, 8, 15, 17, 1, 19, 18, 20, 0, 2, 9, 11, 4, 22, 21, 23, 3, 5, 12, 14 };
                uint8_t c = ink[v & 31];                // As BASIC numbers them: green * 9 + red * 3 + blue.
                if (gaInk[gaPen] != c)
                {
                    crTill(at);
                    if (asOn)
                        asGaInk(gaPen, c);
                    else
                        gaInk[gaPen] = c;
                }
                break;
            }
            case 2:
                if (asOpen && (v & 0x20))
                {
                    asRmr2 = v;
                    cMap();
                    break;
                }
                gaModeNew = v & 3;
                if (v & 16)
                {
                    crTill(at);
                    gaR52 = 0;
                    asRaster = false;
                    asIrq();
                }
                gaRmr = v;
                cMap();
                break;
            default:
                gaBank = v;
                cMap();
                break;
        }
    }
    if (!(port & 0x4000))                               // The CRTC.
    {
        if ((port & 0x0300) == 0)
        {
            cr.sel = v & 31;
            if (asOn)
                asKnock(v);
        }
        else if ((port & 0x0300) == 0x0100 && cr.sel < 16)
        {
            static const uint8_t mask[16] = { 255, 255, 255, 255, 127, 31, 127, 127, 255, 31, 127, 31, 63, 255, 63, 255 };
            crTill(at);
            cr.r[cr.sel] = v & mask[cr.sel];
            if (cr.sel == 7 && cr.vcc == cr.r[7] && !cr.vs && !cr.vsHad)
                crVsync();
            z.stop = true;
        }
    }
    if (!(port & 0x2000))
    {
        gaRom = v;
        cMap();
    }
    if (!(port & 0x0800))                               // The 8255.
        switch ((port >> 8) & 3)
        {
            case 0: ppi[0] = v; ayBus(); break;
            case 1: ppi[1] = v; break;
            case 2: ppi[2] = v; ayBus(); break;
            default:
                if (v & 0x80)
                {
                    ppi[3] = v;
                    ppi[0] = ppi[1] = ppi[2] = 0;
                }
                else
                {
                    uint8_t m = (uint8_t)(1 << ((v >> 1) & 7));
                    ppi[2] = (v & 1) ? ppi[2] | m : ppi[2] & (uint8_t)~m;
                    ayBus();
                }
                break;
        }
    if (!(port & 0x0480) && asCart == NULL)             // The disk.
    {
        if (!(port & 0x0100))
            fdMotor = v & 1;
        else if (port & 1)
            fdWrite(v);
    }
}

static uint8_t CPC_HOT cpcIn(uint16_t port, int32_t at)
{
    uint8_t v = 0xFF;
    cAt = at;
    if (!(port & 0x4000) && ((port & 0x0300) == 0x0300 || (asOn && (port & 0x0300) == 0x0200)))
        v = cr.sel >= 12 && cr.sel < 18 ? cr.r[cr.sel] : 0;
    if (!(port & 0x0800))
        switch ((port >> 8) & 3)
        {
            case 0: v = (ppi[3] & 0x10) ? ((ppi[2] >> 6) == 1 ? ayRead() : 0xFF) : ppi[0]; break;
            case 1:
                crTill(at);
                v = (ppi[3] & 2) || ppi[3] == 0 ? (uint8_t)(0x5E | (cr.vs ? 1 : 0)) : ppi[1];
                break;
            case 2: v = ppi[2]; break;
            default: break;
        }
    if (!(port & 0x0480) && (port & 0x0100) && asCart == NULL)
        v = (port & 1) ? fdRead() : fdStatus();
    return v;
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
static void CPC_HOT cpcRun(int32_t until)
{
    while (z.t < until)
    {
        int32_t to = cr.t + crHorizon();
        if (to <= z.t)
            to = z.t + 1;
        z80Run(to < until ? to : until);
        crTill(z.t);
    }
}

static void CPC_HOT cpcLine(void)                       // 64 us of it.
{
    cpcRun(C_LINE);
    z.t   -= C_LINE;
    cr.t  -= C_LINE;
    cBase += C_LINE;
    sndMade = (uint16_t)(cBase >> 7);
}

// ---------------------------------------------------------------------------
// The keyboard: what the NABU sends, as keys of the CPC's (line << 3 | bit)
// ---------------------------------------------------------------------------
#define KC(l, b)        ((l) << 3 | (b))
#define KC_UP           KC(0, 0)
#define KC_RIGHT        KC(0, 1)
#define KC_DOWN         KC(0, 2)
#define KC_ENTER        KC(0, 6)
#define KC_LEFT         KC(1, 0)
#define KC_COPY         KC(1, 1)
#define KC_CLR          KC(2, 0)
#define KC_RETURN       KC(2, 2)
#define KC_SHIFT        KC(2, 5)
#define KC_CTRL         KC(2, 7)
#define KC_ESC          KC(8, 2)
#define KC_TAB          KC(8, 4)
#define KC_CAPS         KC(8, 6)
#define KC_DEL          KC(9, 7)
#define K_NONE          0xFF
static const uint8_t cFkey[10] = { KC(1, 7), KC(1, 5), KC(1, 6), KC(0, 5), KC(2, 4), KC(1, 4), KC(0, 4), KC(1, 2), KC(1, 3), KC(0, 3) };

static bool cKeyFor(uint8_t b, uint8_t *key, uint8_t *mod)
{
    static const char at[] = "[]\\^-@p;:/.09oilkm,87uyhjn 65rtgfbv43ewsdcx12qaz";
    static const uint8_t is[] = { KC(2, 1), KC(2, 3), KC(2, 6), KC(3, 0), KC(3, 1), KC(3, 2), KC(3, 3), KC(3, 4), KC(3, 5), KC(3, 6), KC(3, 7),
        KC(4, 0), KC(4, 1), KC(4, 2), KC(4, 3), KC(4, 4), KC(4, 5), KC(4, 6), KC(4, 7), KC(5, 0), KC(5, 1), KC(5, 2), KC(5, 3), KC(5, 4), KC(5, 5), KC(5, 6), KC(5, 7),
        KC(6, 0), KC(6, 1), KC(6, 2), KC(6, 3), KC(6, 4), KC(6, 5), KC(6, 6), KC(6, 7), KC(7, 0), KC(7, 1), KC(7, 2), KC(7, 3), KC(7, 4), KC(7, 5), KC(7, 6), KC(7, 7),
        KC(8, 0), KC(8, 1), KC(8, 3), KC(8, 5), KC(8, 7) };
    static const char shifted[] = "!\"#$%&'()_=|+*<>?`{}", shiftOf[] = "1234567890-@;:,./\\[]";
    const char *p;

    *mod = K_NONE;
    if (b == '\r' || b == '\n')      { *key = KC_RETURN; return true; }
    if (b == 0x08 || b == 0x7F)      { *key = KC_DEL; return true; }
    if (b == 0x1B)                   { *key = KC_ESC; return true; }
    if (b == 9)                      { *key = KC_TAB; return true; }
    if (b >= 1 && b <= 26)           { b = (uint8_t)(b + 'a' - 1); *mod = KC_CTRL; }
    else if (b >= 'A' && b <= 'Z')   { b = (uint8_t)(b + 32); *mod = KC_SHIFT; }
    else if (b != 0 && (p = strchr(shifted, b)) != NULL) { b = (uint8_t)shiftOf[p - shifted]; *mod = KC_SHIFT; }
    if (b == 0 || (p = strchr(at, b)) == NULL)
        return false;
    *key = is[p - at];
    return true;
}

static uint8_t kTap[2], kTapPhase, kTapAge, kHeldOn;
static int     kNext = -1;
static bool    kSym;
static uint8_t cJoyAs;                                  // The NABU's joystick 1: 0 the CPC's, 1 the cursor keys and SPACE, 2 Q A O P SPACE.
static char    cType[40];                               // What is typed by itself, and where it is.
static int     cTypeAt;

static void cTap(uint8_t key, uint8_t mod)
{
    kTap[0]   = key;
    kTap[1]   = mod;
    kTapPhase = 1;
    kTapAge   = 0;
}

static void cKeyFrame(bool more)                        // A picture's time for the key that is down. more: another waits.
{
    if (kTapPhase != 0)
    {
        kTapAge++;
        if (kTapPhase == 1 && kTapAge >= (cType[cTypeAt] != 0 || more ? 4 : 9))
        {
            kTapPhase = 2;
            kTapAge   = 0;
        }
        else if (kTapPhase == 2 && kTapAge >= 3)
            kTapPhase = 0;
    }
    if (kTapPhase == 0 && cFrames >= 65 && cType[cTypeAt] != 0)
    {
        uint8_t key, mod;
        if (cKeyFor((uint8_t)cType[cTypeAt++], &key, &mod))
            cTap(key, mod);
    }
}

static void cDown(uint8_t key)
{
    if (key != K_NONE)
        cKeys[key >> 3] |= (uint8_t)(1 << (key & 7));
}

static const uint8_t cSpecial[8] = { KC_RIGHT, KC_LEFT, KC_UP, KC_DOWN, KC(1, 5), KC(1, 6), KC_ESC, KC_RETURN };       // Right left up down >>> <<< NO YES.

static void cMatrix(void)                               // All that is down.
{
    static const uint8_t as[3][6] = { { KC(9, 0), KC(9, 1), KC(9, 2), KC(9, 3), KC(9, 5), KC(9, 4) },
        { KC_UP, KC_DOWN, KC_LEFT, KC_RIGHT, KC(5, 7), KC_COPY }, { KC(8, 3), KC(8, 5), KC(4, 2), KC(3, 3), KC(5, 7), KC_RETURN } };
    static const uint8_t two[6] = { KC(6, 0), KC(6, 1), KC(6, 2), KC(6, 3), KC(6, 5), KC(6, 4) };
    static const uint8_t bit[6] = { 0x10, 0x20, 0x40, 0x80, 1, 2 };     // Up down left right fire, the second button.
    memset(cKeys, 0, sizeof(cKeys));
    for (int i = 0; i < 8; i++)
        if (kHeldOn & (1 << i))
            cDown(cSpecial[i]);
    if (kTapPhase == 1)
    {
        cDown(kTap[0]);
        cDown(kTap[1]);
    }
    for (int i = 0; i < 6; i++)
    {
        if (cJoy[0] & bit[i])
            cDown(as[cJoyAs][i]);
        if (cJoy[1] & bit[i])
            cDown(two[i]);
    }
}

// ---------------------------------------------------------------------------
// Its power
// ---------------------------------------------------------------------------
static int cProg;                                       // fdFile's that is started; -1 none, -2 |CPM.

// A disk with CP/M's programs and no CP/M: that starts from another disk (the user's cpm.dsk), then this one goes in.
static bool     cBooting;                               // CP/M's own disk is in the drive.
static char     cBootTo[13];                            // What is typed then: a program's name, or nothing: DIR.
static uint32_t cBootReads, cBootAt, cBootHad;

static bool cBootDone(void)                             // It has read, and nothing for 2.5 s since: it waits at its A>.
{
    if (fdReads != cBootReads)
    {
        cBootHad  += fdReads - cBootReads;
        cBootReads = fdReads;
        cBootAt    = cFrames;
    }
    return cBootHad >= 40 && cFrames - cBootAt > 125 && cType[cTypeAt] == 0;
}
static void cBootType(void)
{
    char *dot;
    snprintf(cType, sizeof(cType), " %s", cBootTo[0] != 0 ? cBootTo : "dir");   // (CP/M does not get the first key.)
    if ((dot = strchr(cType, '.')) != NULL)
        *dot = 0;
    strcat(cType, "\r");
    cTypeAt  = 0;
    cBooting = false;
}

static void cTypeStart(void)
{
    cType[0] = 0;
    cTypeAt  = 0;
    cBootHad = 0;
    cBootReads = fdReads;
    if (cBooting)
    {
        strcpy(cType, "|cpm\r");
        return;
    }
    if (cRomRuns && cProg >= 0 && cProg < fdFiles)
        snprintf(cType, sizeof(cType), "|%s\r", fdFile[cProg].name);
    if (fdImg == NULL || cProg == -1)
        return;
    if (cProg == -2)
        strcpy(cType, "|cpm\r");
    else if (cProg < fdFiles && !fdFile[cProg].com)
        snprintf(cType, sizeof(cType), "run\"%s\r", fdFile[cProg].name);
}

static void cpcPower(void)
{
    for (uint32_t i = 0; i < sizeof(cRam); i++)
        cRam[i] = 0;
    memset(cRam2, 0, 0x10000);
    memset(&cr, 0, sizeof(cr));
    static const uint8_t regs[16] = { 63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7, 0, 0, 0x30, 0, 0, 0 };
    memcpy(cr.r, regs, 16);
    cr.vde = cr.hde = true;
    gaPen = gaMode = gaModeNew = gaRmr = gaBank = gaRom = 0;
    gaR52 = gaVs = 0;
    memset(gaInk, 0, sizeof(gaInk));
    memset(ppi, 0, sizeof(ppi));
    ppi[3] = 0x9B;
    ayAddr = 0;
    memset(ayShadow, 0, sizeof(ayShadow));
    memset(sndHas, 0xFF, sizeof(sndHas));
    cAt   = 0;
    cBase = 0;
    sndOut = sndIn;
    cFrames = 0;                                        // (BASIC is there after 50 or so: cKeyFrame.)
    mX = mY = 0;
    mFrom = mMin = 99;
    mTo = mMax = 0;
    mWin = 18;
    mWide = 40;
    mTop = 52;
    mFirst = 999;
    mLast = 0;
    mHi = false;
    asOn  = asCart != NULL || (cPlus && asPage != NULL);
    ciNew = true;                                       // The other machine's colours.
    asPower();
    kTapPhase = kHeldOn = 0;
    cMap();
    z80Reset();
    if (asCart != NULL)                                 // No Exit calls before it has a stack: not in the ROM at the top.
        z.sp = 0xC000;
    fdPower();
    cTypeStart();
}

static uint32_t cRgb24(int c)
{
    static const uint8_t level[3] = { 0, 0x77, 0xFF };
    if (c >= CI_OWN && asOn)
    {
        uint32_t w = ciRgb[c], v = (w >> 8 & 15) * 0x110000 | (w >> 4 & 15) * 0x1100 | (w & 15) * 0x11;
        if (cGreen)
        {
            v = ((w >> 4 & 15) * 9 + (w >> 8 & 15) * 3 + (w & 15)) * 255 / 195;
            v = (v / 6) << 16 | v << 8 | v / 6;
        }
        return v;
    }
    if (c > 26)
        return 0;
    int g = c / 9, r = c / 3 % 3, b = c % 3;
    if (cGreen)
    {
        uint32_t v = (uint32_t)(c * 255 / 26);          // Its number is its brightness.
        return (v / 6) << 16 | v << 8 | v / 6;
    }
    return (uint32_t)level[r] << 16 | (uint32_t)level[g] << 8 | level[b];
}

// ---------------------------------------------------------------------------
// The file: a disk, or a zip with one (unpacked after it). NULL, or why not.
// ---------------------------------------------------------------------------
static bool cEnds(const char *name, int len, const char *ext)
{
    int n = (int)strlen(ext);
    if (len < n)
        return false;
    for (int i = 0; i < n; i++)
    {
        char c = name[len - n + i];
        if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != ext[i])
            return false;
    }
    return true;
}

static const char *cName(const char *path)              // Without its folders.
{
    const char *p = path;
    for (; *path != 0; path++)
        if (*path == '/' || *path == '\\')
            p = path + 1;
    return p;
}

// The best program first: the disk's own, or |CPM when there is none.
static void cChoose(const char *path)
{
    fdCatalogue(cName(path));
    cProg = fdComs ? -1 : fdFiles > 0 && fdFile[0].score > (fdPlus ? 200 : fdCpm ? 20 : 0) ? 0 : fdCpm ? -2 : -1;
}

static const char *cOpen(uint8_t *file, uint32_t size, uint32_t room, const char *name)
{
    uint8_t *d = file;
    uint32_t n = size;
    bool     cart = cEnds(name, (int)strlen(name), ".cpr"), rom = cEnds(name, (int)strlen(name), ".rom");
    fdImg   = NULL;
    fdFiles = 0;
    cProg   = -1;
    asCart  = NULL;
    fdComs  = cRomRuns = false;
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
            n = zip32(dir + 24);
            cart = cEnds((const char *)dir + 46, len, ".cpr");
            rom  = cEnds((const char *)dir + 46, len, ".rom");
            if ((cart || rom || cEnds((const char *)dir + 46, len, ".dsk")) && from + 30 <= size && at + n <= room)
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
            return "No CPC disk in it that can be read:";
    }
    if (rom)                                            // An application in a ROM: BASIC has its commands.
    {
        if (n > 128 && (n & 0x7FF) == 128)              // AMSDOS's header.
        {
            d += 128;
            n -= 128;
        }
        if (n < 0x400 || n > 0x4000 || d[0] > 2 || cRomOwn == NULL)
            return "Not a ROM for the CPC's sockets:";
        memset(cRomOwn, 0xFF, 0x4000);
        memcpy(cRomOwn, d, n);
        int at = 1;
        // Its commands, for the menu: "its programs". A foreground ROM's first one starts it; a background ROM's first is its own name.
        uint32_t t = (uint32_t)(d[4] | (d[5] << 8)) - 0xC000;
        for (int first = 1; t < n && d[t] != 0 && fdFiles < FD_FILES; first = 0)
        {
            t_FdFile *f = &fdFile[fdFiles];
            int       k = 0;
            bool      ok = true, end = false;
            while (t < n && !end)
            {
                char c = (char)(d[t] & 0x7F);
                end = (d[t++] & 0x80) != 0;
                ok  = ok && c > ' ' && c < 0x7F && k < 16;
                if (ok)
                    f->name[k++] = c;
            }
            f->name[k] = 0;
            f->hidden = f->com = f->titled = false;
            f->score  = 0;
            if (ok && !(first && d[0] == 1))
                fdFiles++;
        }
        cRomRuns = true;
        cProg    = d[0] == 0 && fdFiles > 0 ? 0 : -1;
        while (at < 6 && cRomX[at] != NULL && cRomX[at] != cRomOwn)
            at++;
        cRomX[at] = cRomOwn;
        CPC_LOG("CPC ROM: %u bytes, number %d, type %d, version %d.%d%d", (unsigned)n, at, d[0], d[1], d[2], d[3]);
        return NULL;
    }
    if (cart)
    {
        uint8_t *to = file + (((uint32_t)(d - file) + n + 0x1000) & ~3u);
        int      banks = asFile(d, n, to, to < file + room ? (uint32_t)(file + room - to) : 0), all = 1;
        if (banks == 0)
            return "Not a CPC Plus cartridge:";
        while (all < banks)
            all *= 2;
        asCart = to;
        asMask = (uint8_t)(all - 1);
        CPC_LOG("CPC Plus cartridge: %u bytes, %d banks", (unsigned)n, banks);
        return NULL;
    }
    if (!fdInsert(d, n))
        return "Not a CPC disk:";
    cChoose(name);
    CPC_LOG("CPC disk: %u bytes%s, %d tracks, %d sides, %d programs, starts %s", (unsigned)n, fdExt ? ", extended" : "", fdTracks, fdSides, fdFiles,
            cProg >= 0 ? fdFile[cProg].name : cProg == -2 ? "|CPM" : "nothing");
    return NULL;
}

#ifdef C_BARE
static void fdSave(bool all) { (void)all; }
#else
// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
static int sndTimer = -1;

static void CPC_HOT sndTick(void *ctx)                  // In the timer's interrupt: 128 us of it.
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
    for (int n = 0; at != sndIn && n < 24; n++, at++)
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

static void cPaint(void)
{
    for (int i = 0; i < PIC_COLOURS; i++)
    {
        uint32_t v = cRgb24(i);
        picRgb[i] = (uint16_t)(((((v >> 16) & 255) + 8) / 17) << 8 | ((((v >> 8) & 255) + 8) / 17) << 4 | (((v & 255) + 8) / 17));
    }
    picRgbNew = true;
    ciNew     = false;
}

static void cQuiet(bool on)                             // The menu is there: no sound, and after it all of it again.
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
}

static void fdSave(bool all);

#define cNextKey    NabuConsole_Key

static void cBootSwap(t_Z80CPU *cpu);

static void cFrame(t_Z80CPU *cpu)
{
    if (cBooting && cBootDone())
        cBootSwap(cpu);
    fdSave(false);
    if (kNext < 0)
        kNext = cNextKey();
    cKeyFrame(kNext >= 0);
    while (kTapPhase == 0)
    {
        int b = kNext >= 0 ? kNext : cNextKey();
        kNext = -1;
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
            kHeldOn |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            kHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xE8)
            kSym = true;
        else if (b == 0xE9)                             // PAUSE: COPY.
            cTap(KC_COPY, K_NONE);
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            fdSave(true);
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && kSym)
        {
            kSym = false;
            if (b >= '0' && b <= '9')
                cTap(cFkey[b - '0'], K_NONE);
            else switch (b | 0x20)
            {
                case 'c': cTap(KC_CLR, K_NONE); break;
                case 'e': cTap(KC_ENTER, K_NONE); break;
                case 'l': cTap(KC_CAPS, K_NONE); break;
                case 'p': cTap(KC(3, 2), KC_SHIFT); break;  // | is not on every NABU's keyboard.
                case 't': cTap(KC_TAB, K_NONE); break;
                case 'v': cView = (uint8_t)((cView + 1) & 3); break;
                case 'w': cColsBy(1); break;
                default: break;
            }
        }
        else if (b < 0x80 && cType[cTypeAt] == 0)       // (Not while it types by itself: the menu's last key comes too.)
        {
            uint8_t key, mod;
            if (cKeyFor((uint8_t)b, &key, &mod))
                cTap(key, mod);
        }
    }
    cJoy[0] = NabuConsole_NesPad(0);
    cJoy[1] = NabuConsole_NesPad(1);
    cMatrix();
}

#ifndef NABU_HOST
static struct { uint32_t us, max, frames, at; } cProf;
#endif

static bool cBufWide;                                   // picBuf's is mWideOn's.

// The VDP has it now. (NabuHi.inl writes at once, as the MSX2's.)
static void CPC_HOT cShow(t_Z80CPU *cpu)
{
    if (cBufWide)
    {
        uint16_t pal[16];
        for (int i = 0; i < 16; i++)
            pal[i] = i < mSlots ? picRgb[mSlotInk[i]] : 0;
        hiShow(cpu, pal, mSlotOf(gaInk[16]), 0, -1);
        return;
    }
    if (hiOn)
    {
        hiLeave(cpu);
#ifdef PIC_OUT
        picMapsNone(0);
        picMapsNone(1);
        picSched = false;
#endif
    }
    PIC_SHOW(cpu);
}

static void cRedraw(t_Z80CPU *cpu)                      // After the menu.
{
    bool hi = hiOn;
    hiOn = false;
    picRedraw(cpu);
    if (hi)
        hiEnter(cpu);
}

static void CPC_HOT cPicture(void)                      // One is whole: it is the one to be shown.
{
    cBufWide = mWideWas;
#ifdef PIC_TMS
    int top = mFirstWas - mTop, h = mLastWas - mFirstWas + 1;
    if (top < 0)
    {
        h  += top;
        top = 0;
    }
    if (picTms && h > 192 && h <= 208 && top + h <= CPC_LINES)   // 25 rows on a TMS9918A's 192 lines: what is dropped is letters' last lines.
    {
        int skip = h - 192, to = top, gone = 0;
        for (int y = 0; y < h && to < top + 192; y++)
            if (gone < skip && (y & 7) == 7 && ((y >> 3) + 1) * skip / 25 > gone)
                gone++;
            else
                memcpy(picBuf[to++], cPic[top + y], 256);
        picTmsTop = top;
        picTmsH   = 192;
        return;
    }
    picTmsTop = h > 20 ? top : 24;
    picTmsH   = h > 20 ? h : 192;
#endif
    memcpy(picBuf, cPic, sizeof(picBuf));
}

void CPC_HOT NabuCpc_Line(t_Z80CPU *cpu)
{
    if (!cOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
#ifndef NABU_HOST
    uint32_t t0 = (uint32_t)time_us_64();
#endif
    cpcLine();
    if (mReady)
    {
        mReady = false;
        if (ciNew)
            cPaint();
        cPicture();
    }
#ifndef NABU_HOST
    uint32_t us = (uint32_t)time_us_64() - t0;
    cProf.us += us;
    cProf.max = us > cProf.max ? us : cProf.max;
#endif
    if (picY == 240)
    {
        picBorder = gaInk[16];
        if (PIC_DUE())
            cShow(cpu);
#ifdef NABU_HOST
        NabuHost_CpcFrame();
#else
        if (++cProf.frames == 600)
        {
            uint32_t now = (uint32_t)time_us_64();
            CPC_LOG("CPC: 600 frames in %u ms, %u%% of it the machine, a line %u us at most, sound %d ahead\r\n", (unsigned)((now - cProf.at) / 1000),
                    (unsigned)(cProf.us / ((now - cProf.at) / 100 + 1)), (unsigned)cProf.max, (int)(int16_t)(sndMade - sndPlayed));
            memset(&cProf, 0, sizeof(cProf));
            cProf.at = now;
        }
#endif
    }
    if (picY == 0)
        cFrame(cpu);
}

#ifndef NABU_HOST
void CPC_HOT NabuCpc_Run(t_Z80CPU *cpu)
{
    NabuCpc_Line(cpu);
    picPace();
}
#endif

// The ROMs, in startDir's plugins/cpc: cpc6128.rom (32K) and amsdos.rom (16K), or MAME's cpc6128.zip. NULL, or what is missing.
static bool cRomFile(uint8_t *rom, uint8_t *scratch, const char *startDir, const char *name, const char *inZip, uint32_t crc, int size)
{
    char     file[MAX_IC_FILENAME_LEN + 48];
    uint8_t *p = scratch;
    snprintf(file, sizeof(file), "%s%splugins/cpc/%s", startDir != NULL ? startDir : "", startDir != NULL && startDir[0] != '\0' ? "/" : "", name);
    int n = ESP_readFile(file, NULL, NULL, NULL, &p, 0x100000, false, 0);
    if (inZip != NULL)
        return n > 0 && n < 0x100000 && zipRead(scratch, (uint32_t)n, inZip, crc, rom, (uint32_t)size);
    if (n == size + 128)                                // With AMSDOS's header.
        p += 128;
    else if (n != size)
        return false;
    memcpy(rom, p, (size_t)size);
    return true;
}
static const char *NabuCpc_Roms(uint8_t *rom, uint8_t *scratch, const char *startDir)
{
#define ROM(to, name, in, crc, size)    cRomFile(rom + (to), scratch, startDir, name, in, crc, size)
    if (!ROM(0, "cpc6128.rom", NULL, 0, 0x8000) && !ROM(0, "cpc6128.zip", "cpc6128.rom", 0x9E827FE1u, 0x8000)
        && !(ROM(0, "os6128.rom", NULL, 0, 0x4000) && ROM(0x4000, "basic6128.rom", NULL, 0, 0x4000)))
        return "Needs the CPC 6128's ROM, cpc6128.rom";
    if (!ROM(0x8000, "amsdos.rom", NULL, 0, 0x4000) && !ROM(0x8000, "cpcados.rom", NULL, 0, 0x4000)
        && !ROM(0x8000, "cpc6128.zip", "cpcados.rom", 0x1FE22ECDu, 0x4000))
        return "Needs its disk ROM too, amsdos.rom";
    return NULL;
#undef ROM
}

// What was written, to the disk's file: a while after the last of it, a track a frame. A zip's goes to a file beside it, .sav, the whole disk first.
static char fdPath[MAX_IC_FILENAME_LEN + 8];
static bool fdWhole;

static void fdSave(bool all)
{
    if (!fdUnsaved)
        return;
    if (fdQuiet < 255)
        fdQuiet++;
    if (!all && (fdQuiet < 30 || fdPhase == FP_WRITE || fdPhase == FP_FORMAT))
        return;
    bool ok = true;
    if (fdWhole)
    {
        ok      = napp->sdWrite(fdPath, fdImg, fdSize);
        fdWhole = false;
        memset(fdDirty, 0, sizeof(fdDirty));
        CPC_LOG("CPC disk: all of it to %s: %s", fdPath, ok ? "ok" : "failed");
    }
    for (int t = 0, done = 0; t < FD_TRACKS * 2; t++)
        if (fdDirty[t >> 3] & (1 << (t & 7)))
        {
            uint32_t size, at = fdTrackAt(t, &size);
            if (done++ && !all)
                return;                                 // The next one in the next frame.
            fdDirty[t >> 3] &= (uint8_t)~(1 << (t & 7));
            if (at != 0 && at + size > fdSize)
                size = fdSize - at;
            ok = at != 0 && NAPP_HAS(napp, sdWriteAt) && napp->sdWriteAt(fdPath, at, fdImg + at, size);
            CPC_LOG("CPC disk: track %d saved: %s", t, ok ? "ok" : "failed");
        }
    fdUnsaved = false;
}

// The disk came from this file: where it is saved. A zip's .sav is read, if there is one.
static void NabuCpc_DiskFile(const char *file)
{
    int n = snprintf(fdPath, sizeof(fdPath), "%s", file);
    fdWhole = false;
    if (fdImg != NULL && cEnds(file, (int)strlen(file), ".zip"))
    {
        bool     dir = false;
        uint32_t have = 0;
        strcpy(fdPath + n - 4, ".sav");
        fdWhole = !(napp->sdSize(fdPath, &have, &dir) && !dir && have == fdSize && napp->sdRead(fdPath, 0, fdImg, fdSize) == (int)fdSize && fdInsert(fdImg, fdSize));
        CPC_LOG("CPC disk: %s", fdWhole ? "as in the zip" : "as saved in its .sav");
        if (!fdWhole)
            cChoose(file);
    }
}

static void NabuCpc_Start(t_Z80CPU *cpu)
{
    memset(picBuf, 0, sizeof(picBuf));
    memset(cPic, 0, sizeof(cPic));
    z80Tables();
    cPens();
    cFrames = 0;
    cpcPower();
    cPaint();
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    mWideCan = true;
#ifdef PIC_TMS
    mWideCan  = !picTms;
    picTmsTop = 20;
    picTmsH   = 200;
#endif
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    cCols      = mWideCan ? 5 : 0;
    picBorder  = 0;
    sndStart(cpu);
    cOn        = true;
    f18Restore = true;
}
#endif
