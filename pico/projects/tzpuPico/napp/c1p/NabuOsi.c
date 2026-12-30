// NabuOsi.c - the Ohio Scientific Challenger 1P (1978, 1980) for the NABU picoZ80 (c1p.c: its plugin).
//   The 6502 at 0.98304 MHz (m6502.inl), 40K of RAM, BASIC and the monitor in ROM; 32x32 characters, or 64x16, their colours as the 630
//   board has them; the keys' rows, and joystick 1 on the eighth; the 630's tone and the 600's DAC; the 6850 of the tape (a text: what it
//   would have said); the 470 board's disk drive (.65d: the bytes of each track as its 6850 has them, 2304 a track); and FujiNet's card
//   at C200h: its bytes, C201h whether there are some, C202h milliseconds. What the machine does is from MAME's src/mame/osi/osi*.cpp
//   (BSD-3-Clause; Curt Coder, Robbbert, Wilbert Pol), the drive's and the card's ways from what the monitor and the games do with them.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp_fw.h"

#define PIC_COLOURS     256                             // (NabuHi.inl needs the room; 16 are used.)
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
#include "NabuZip.inl"

#if defined(__arm__)
#define O_HOT           __attribute__((section(".time_critical.osi")))
#else
#define O_HOT
#endif
#define BOX_HOT         O_HOT
#include "../napp_box.inl"

#define O_HZ            983040u
#define O_RAM           0xA000u
static uint8_t        oRam[O_RAM], oBasic[0x2000], oMon[0x800], oFont[0x800];
static uint8_t        oVid[0x400], oCol[0x400];
static uint8_t        oCtl, oTone, oToneOn;             // D800h: 1 it is 64x16, 2 colours, 16 the DAC; F7C0h; F7E0h.
static bool           oOn;
static uint32_t       oFrames, oBase;                   // oBase: the cycles before s6Cyc's.

static uint8_t oRd(uint16_t a);
static void    oWr(uint16_t a, uint8_t v);
#define S6_HOT          O_HOT
#define S6_RD(a)        oRd(a)
#define S6_WR(a, v)     oWr(a, v)
#define S6_MORE
#define S6_STEP()       do { } while (0)
#define s6Ram           oRam
#include "m6502.inl"
static inline uint32_t oNow(void)   { return oBase + (uint32_t)s6Cyc; }

// ---------------------------------------------------------------------------
// The drive. A turn is a fifth of a second; the index hole goes by in its first 4 ms, then the track's bytes, one in 83 cycles. A program
// that is late loses none.
// ---------------------------------------------------------------------------
#define D_TRACK         2304u
#define D_TRACKS        80u
#define D_TURN          196608u
#define D_HOLE          4000u
#define D_FIRST         4500u                           // Its first byte: a gap after the hole.
#define D_BYTE          83u
static uint8_t       *dDisk;                            // NULL: there is none.
static uint32_t       dSize, dAt, dWhen, dTouched, dTook;
static uint8_t        dTrk, dA, dB, dCtl[4], dDdr[2];   // The 6821's A and B, as they are put out.
static uint8_t        dLow = 255, dHigh;                // The tracks that were written to.
static bool           dPuts;

static uint32_t O_HOT dPhase(uint32_t now)  { return now % D_TURN; }
static void O_HOT dSeek(uint32_t now)                   // The next byte that comes by whole.
{
    uint32_t p = dPhase(now);
    dAt   = p <= D_FIRST ? 0 : (p - D_FIRST + D_BYTE - 1) / D_BYTE;
    dWhen = now - p + D_FIRST + (dAt + 1) * D_BYTE;
    if (dAt >= D_TRACK)
        dAt = 0, dWhen = now - p + D_TURN + D_FIRST + D_BYTE;
}
static bool O_HOT dReady(uint32_t now)      { return dDisk != NULL && !(dB & 0x80) && (int32_t)(now - dWhen) >= 0; }
static void O_HOT dNext(uint32_t now)
{
    dWhen += D_BYTE;
    if (++dAt >= D_TRACK)
        dAt = 0, dWhen += D_TURN - D_TRACK * D_BYTE;
    if ((int32_t)(now - dWhen) > (int32_t)D_BYTE)       // Late: the disk has waited.
        dWhen = now - D_BYTE;
}
static uint8_t O_HOT dPort(void)
{
    uint8_t v = (uint8_t)(0x3F | (dA & 0x40));
    if (dDisk != NULL && (dA & 0x40))
        v &= (uint8_t)~1;
    if (dTrk == 0)
        v &= (uint8_t)~2;
    if (dDisk == NULL || dPhase(oNow()) >= D_HOLE)
        v |= 0x80;
    return v;
}
static void O_HOT dMove(uint8_t v)                      // Port B: the step is as bit 3 falls.
{
    if ((dB & 8) && !(v & 8))
    {
        if (v & 4)
            dTrk -= dTrk > 0;
        else
            dTrk += dTrk < D_TRACKS - 1;
        dSeek(oNow());
    }
    if ((dB & 1) && !(v & 1))                           // To write: from here on.
    {
        dSeek(oNow());
        dPuts = true;
    }
    if (v & 1)
        dPuts = false;
    dB = v;
}
static uint8_t O_HOT dRead(int reg)
{
    uint32_t now = oNow();
    if (reg == 0x10)
        return (uint8_t)((!dPuts && dReady(now) ? 1 : 0) | (!dPuts || (int32_t)(now - dWhen) >= 0 ? 2 : 0));
    if (reg == 0x11)
    {
        if (dDisk == NULL)
            return 0xFF;
        uint32_t at = dTrk * D_TRACK + dAt;
        uint8_t  v = at < dSize ? dDisk[at] : 0;
        if (!dPuts && dReady(now))
            dNext(now), dTook++;
        return v;
    }
    switch (reg & 3)
    {
    case 0:  return dCtl[1] & 4 ? dPort() : dDdr[0];
    case 1:  return dCtl[1];
    case 2:  return dCtl[3] & 4 ? dB : dDdr[1];
    default: return dCtl[3];
    }
}
static void O_HOT dWrite(int reg, uint8_t v)
{
    uint32_t now = oNow();
    if (reg == 0x10)
    {
        if ((v & 3) != 3 && !dPuts)
            dSeek(now);
        return;
    }
    if (reg == 0x11)
    {
        if (!dPuts || dDisk == NULL)
            return;
        uint32_t at = dTrk * D_TRACK + dAt;
        if (at >= dSize)                                // A track more.
        {
            uint32_t to = (dTrk + 1u) * D_TRACK;
            memset(dDisk + dSize, 0, to - dSize);
            for (; dSize < to; dSize += D_TRACK)
                if (dSize / D_TRACK < dLow)
                    dLow = (uint8_t)(dSize / D_TRACK);
        }
        dDisk[at] = v;
        dLow      = dTrk < dLow ? dTrk : dLow;
        dHigh     = dTrk > dHigh ? dTrk : dHigh;
        dTouched  = now;
        dNext(now);
        return;
    }
    switch (reg & 3)
    {
    case 1: dCtl[1] = v & 0x3F; break;
    case 3: dCtl[3] = v & 0x3F; break;
    case 0:
        if (dCtl[1] & 4)
            dA = v;
        else
            dDdr[0] = v;
        break;
    default:
        if (dCtl[3] & 4)
            dMove(v);
        else
            dDdr[1] = v;
        break;
    }
}

// ---------------------------------------------------------------------------
// The tape: a text, given as it is asked for; what is saved, kept.
// ---------------------------------------------------------------------------
#define K_KEEP          0x10000u
static uint8_t       *kTape, *kNew;
static uint32_t       kSize, kAt, kNewN, kWrote, kPoll, kPolls;     // kPoll: when it was last asked for one that there is not.
static uint8_t O_HOT kRead(int reg)
{
    if (reg == 0)
    {
        if (kAt < kSize)
            return 3;
        kPoll = oNow();
        kPolls++;
        return 2;
    }
    return kAt < kSize ? kTape[kAt++] : 0;
}
static void O_HOT kWrite(int reg, uint8_t v)
{
    if (reg == 0 || kNew == NULL || v == 0 || kNewN >= K_KEEP)
        return;
    kNew[kNewN++] = v;
    kWrote        = oNow();
}

// ---------------------------------------------------------------------------
// FujiNet's card
// ---------------------------------------------------------------------------
static uint8_t        fSays[6], fLeft;                  // What it says of itself: C1, and its last byte's 1: 64x16 is wanted, 2: colours.
static bool           fWide;
static uint8_t O_HOT fRead(int reg)
{
    switch (reg)
    {
    case 0:
        if (fLeft > 0)
            return fSays[6 - fLeft--];
        return bsHas() ? (uint8_t)bsGet() : 0;
    case 1:  return fLeft > 0 || bsHas() ? 0xAC : 0x2C;      // Bits 1 to 6: that it is the card. (Bit 0: it can take no byte.)
    case 2:  return (uint8_t)(oNow() / (O_HZ / 1000));
    default: return 0xFF;
    }
}
static void fWrite(int reg, uint8_t v)
{
    if (reg == 0)
        bsPut(v);
    else if (reg == 1 && v == 0x08)                     // What waits is not wanted.
    {
        fLeft = 0;
        while (bsHas())
            (void)bsGet();
    }
    else if (reg == 1 && v == 0x60)
    {
        static const uint8_t is[6] = { 'C', '1', 0, 1, 0, 0 };
        memcpy(fSays, is, 6);
        fSays[5] = fWide ? 3 : 2;
        fLeft    = 6;
    }
}

// ---------------------------------------------------------------------------
// The keys. A key: its row * 8 + its bit + 1, with K_SHIFT, K_CTRL. SHIFT LOCK is down.
// ---------------------------------------------------------------------------
#define K_SHIFT         0x100
#define K_CTRL          0x200
#define K_WAIT          0x400                           // In what is typed: till the machine waits for a key.
#define IN_AT(r, b)     ((r) * 8 + (b) + 1)
#define IN_ESC          IN_AT(0, 5)
#define IN_REPEAT       IN_AT(0, 7)
#define IN_SPACE        IN_AT(1, 4)
#define IN_RETURN       IN_AT(5, 3)
#define IN_FEED         IN_AT(5, 4)
#define IN_RUB          IN_AT(6, 2)
#define IN_FIRE         IN_AT(7, 0)
static const char inText[2][65] = {
    "\0\0\0\0\0\0\0\0" "\0P;/ ZAQ" "\0,MNBVCX" "\0KJHGFDS" "\0IUYTREW" "\0\0\0\0\0OL." "\0\0\0-:098" "\0" "7654321",
    "\0\0\0\0\0\0\0\0" "\0@+?\0\0\0\0" "\0<]^\0\0\0\0" "\0[\0\0\0\0\0\0" "\0\0\0\0\0\0\0\0" "\0\0\0\0\0_\\>" "\0\0\0=*\0)(" "\0'&%$#\"!"
};
static uint16_t       inQ[64], inKey, inFire;
static uint8_t        inIn, inOut, inLeft, inIdle, inRows, inStick;     // inStick: row 7's bits.
static uint32_t       inScans;

static uint16_t inFor(int b)
{
    if (b == 13)
        return IN_RETURN;
    if (b == 10)
        return IN_FEED;
    if (b == 27)
        return IN_ESC;
    if (b == 8 || b == 127)                             // (BASIC takes a letter back with _.)
        return dDisk != NULL ? IN_RUB : IN_AT(5, 5) | K_SHIFT;
    if (b > 0 && b < 27)
        return (uint16_t)(inFor(b + 64) | K_CTRL);
    if (b >= 'a' && b <= 'z')
        b -= 32;
    if (b > 0)
        for (int s = 0; s < 2; s++)
            for (int n = 0; n < 64; n++)
                if (inText[s][n] == b)
                    return (uint16_t)((n + 1) | (s ? K_SHIFT : 0));
    return 0;
}
static void inPut(uint16_t k)
{
    if (k != 0 && (uint8_t)(inIn - inOut) < 64)
        inQ[inIn++ & 63] = k;
}
static void inType(const char *s) { while (*s != 0) inPut(inFor(*s++)); }
static void inStep(void)                                // Once in a picture.
{
    if (inLeft > 0 && --inLeft > 0)
    {
        if (inLeft == 4)
            inKey = 0;
        return;
    }
    inIdle = s6PC >= 0xFCBE && s6PC < 0xFDCF ? (uint8_t)(inIdle + (inIdle < 200)) : 0;     // The monitor's, that waits for a key.
    if (inOut == inIn)
        return;
    if (inQ[inOut & 63] == K_WAIT)
    {
        if (inIdle > 12)
            inOut++;
        return;
    }
    inKey  = inQ[inOut++ & 63];
    inLeft = 9;
}
static uint8_t O_HOT inRead(void)
{
    uint8_t down = 0;
    inScans++;
    if (!(inRows & 1))
        down |= (uint8_t)(1 | ((inKey | inFire) & K_SHIFT ? 4 : 0) | ((inKey | inFire) & K_CTRL ? 0x40 : 0));
    for (int n = 0; n < 2; n++)
    {
        int k = ((n == 0 ? inKey : inFire) & 0xFF) - 1;
        if (k >= 0 && !(inRows >> (k >> 3) & 1))
            down |= (uint8_t)(1 << (k & 7));
    }
    if (!(inRows & 0x80))
        down |= inStick;
    return (uint8_t)~down;
}

// ---------------------------------------------------------------------------
// The memory
// ---------------------------------------------------------------------------
static uint32_t       spAt, spSum;                      // The DAC: since when it is so; its height times how long.
static void O_HOT spSet(void)
{
    uint32_t now = oNow();
    if (oCtl & 16)
        spSum += (now - spAt) * (inRows >> 2 & 15);
    spAt = now;
}
static uint8_t O_HOT oIo(uint16_t a)
{
    switch (a >> 8)
    {
    case 0xD0: case 0xD1: case 0xD2: case 0xD3: return oVid[a & 0x3FF];
    case 0xD4: case 0xD5: case 0xD6: case 0xD7: return oCol[a & 0x3FF];
    case 0xDF: return inRead();
    case 0xF0: return kRead(a & 1);
    case 0xC0:
        if ((a & 0xFF) < 4 || (a & 0xFE) == 0x10)
            return dRead(a & 0x1F);
        break;
    case 0xC2:
        if ((a & 0xFF) < 4)
            return fRead(a & 3);
        break;
    }
    return (uint8_t)(a >> 8);
}
static uint8_t O_HOT oRd(uint16_t a)
{
    if (a < O_RAM)
        return oRam[a];
    if (a < 0xC000)
        return oBasic[a - 0xA000];
    if (a >= 0xF800)
        return oMon[a - 0xF800];
    return oIo(a);
}
static void O_HOT oWr(uint16_t a, uint8_t v)
{
    if (a < O_RAM)
    {
        oRam[a] = v;
        return;
    }
    switch (a >> 8)
    {
    case 0xD0: case 0xD1: case 0xD2: case 0xD3: oVid[a & 0x3FF] = v; break;
    case 0xD4: case 0xD5: case 0xD6: case 0xD7: oCol[a & 0x3FF] = v; break;
    case 0xD8: spSet(); oCtl = v; break;
    case 0xDF: spSet(); inRows = v; break;
    case 0xF0: kWrite(a & 1, v); break;
    case 0xF7:
        if (a == 0xF7C0)
            oTone = v;
        else if (a == 0xF7E0)
            oToneOn = v & 2;
        break;
    case 0xC0:
        if ((a & 0xFF) < 4 || (a & 0xFE) == 0x10)
            dWrite(a & 0x1F, v);
        break;
    case 0xC2:
        if ((a & 0xFF) < 4)
            fWrite(a & 3, v);
        break;
    }
}

static void O_HOT spLine(uint32_t from)                 // After each line: the tone of 49152 / F7C0h Hz, and the DAC's height.
{
    static const uint8_t loud[16] = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 14, 14, 14, 14, 15, 15, 15 };
    if (oToneOn && oTone != 0)
    {
        boxPeriod(0, (oTone * 583u + 128) / 256);       // Of 1.79 MHz / 16.
        boxPut(8, 12);
    }
    else
        boxPut(8, 0);
    spSet();
    uint32_t n = oCtl & 16 ? spSum / (oNow() - from) : 0;
    spSum = 0;
    boxPut(9, loud[n > 15 ? 15 : n]);
    boxPut(7, 0x40 | 0x3E);
}

// ---------------------------------------------------------------------------
// The picture. A television shows 24 of the 32 lines, from the fifth on: those on a TMS9918A, 30 on the others.
// ---------------------------------------------------------------------------
static uint8_t        vGreen;                           // Without colours: 0 white, 1 green.
static uint8_t        vTmsView;                         // 64 across on a TMS9918A: 0 small, 1 the left ones, 2 the right ones.
static bool           vWide, vWas;                      // picBuf is of 480 dots; as the last picture was.
static uint16_t       vPal[PIC_COLOURS];

static void vColours(void)
{
    static const uint16_t is[10] = { 0x000, 0xFFF, 0xFF0, 0xF00, 0x0F0, 0x080, 0x00F, 0xF0F, 0x008, 0x000 };
    memset(vPal, 0, sizeof(vPal));
    memcpy(vPal, is, sizeof(is));
    if (vGreen)
        vPal[1] = 0x4F6;
}
static inline void O_HOT vInks(uint8_t c, uint8_t *on, uint8_t *off)
{
    if (!(oCtl & 2))
    {
        *on  = 1;
        *off = 0;
        return;
    }
    uint8_t ink = (uint8_t)((c >> 1 & 7) + 2);
    *on  = c & 1 ? 0 : ink;
    *off = c & 1 ? ink : 0;
}
static void O_HOT vLine(int y)                          // Line y of 240.
{
    uint8_t *to = picBuf[y], on, off;
    int      from = y + 8;
    if (!(oCtl & 1))
    {
        const uint8_t *s = oVid + (from >> 3) * 32, *c = oCol + (from >> 3) * 32;
        for (int x = 0; x < 32; x++, to += 8)
        {
            uint8_t v = oFont[s[x] * 8 + (from & 7)];
            vInks(c[x], &on, &off);
            for (int n = 0; n < 8; n++)
                to[n] = v >> (7 - n) & 1 ? on : off;
        }
        return;
    }
    const uint8_t *s = oVid + (from >> 4) * 64, *c = oCol + (from >> 4) * 64;
    int            line = from >> 1 & 7;
    if (!picTms)                                        // Two dots in a byte; two characters at each side are left out.
    {
        for (int x = 2; x < 62; x++, to += 4)
        {
            uint8_t v = oFont[s[x] * 8 + line];
            vInks(c[x], &on, &off);
            for (int n = 0; n < 4; n++)
                to[n] = (uint8_t)((v >> (7 - n * 2) & 1 ? on : off) << 4 | (v >> (6 - n * 2) & 1 ? on : off));
        }
        return;
    }
    if (vTmsView == 0)
    {
        for (int x = 0; x < 64; x++, to += 4)
        {
            uint8_t v = oFont[s[x] * 8 + line];
            vInks(c[x], &on, &off);
            for (int n = 0; n < 4; n++)
                to[n] = v >> (6 - n * 2) & 3 ? on : off;
        }
        return;
    }
    for (int x = vTmsView == 1 ? 8 : 24, e = x + 32; x < e; x++, to += 8)
    {
        uint8_t v = oFont[s[x] * 8 + line];
        vInks(c[x], &on, &off);
        for (int n = 0; n < 8; n++)
            to[n] = v >> (7 - n) & 1 ? on : off;
    }
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_OsiFrame(void);
static void oControls(t_Z80CPU *cpu);
static uint32_t       oPart;                            // Of a cycle.
static int32_t        oUntil;

static void oReset(bool power)
{
    if (power)
    {
        memset(oRam, 0, sizeof(oRam));
        memset(oVid, ' ', sizeof(oVid));
        memset(oCol, 0, sizeof(oCol));
        kNewN = 0;
    }
    memset(dCtl, 0, sizeof(dCtl));
    memset(dDdr, 0, sizeof(dDdr));
    oCtl  = oTone = oToneOn = 0;
    dA    = 0x40;
    dB    = 0xFF;
    dPuts = false;
    inRows = 0xFF;
    inKey  = inFire = 0;
    inLeft = inIdle = inStick = fLeft = 0;
    inOut  = inIn;
    oBase  = 0;
    oUntil = 0;
    spAt   = spSum = 0;
    kPoll  = kWrote = dTouched = 0;
    s6Irq  = s6NmiLine = s6Nmi = s6Reset = false;
    s6Cyc  = 0;
    s6ResetCpu();
    dSeek(0);
    bsReset();
}

static void oRedraw(t_Z80CPU *cpu)                      // After the menu.
{
    bool hi = hiOn;
    vColours();
    memcpy(picRgb, vPal, sizeof(vPal));
    picRgbNew = true;
    hiOn = false;
    picRedraw(cpu);
    if (hi)
        hiEnter(cpu);
}

static void O_HOT vShow(t_Z80CPU *cpu)
{
    if (vWas)
    {
        hiShow(cpu, vPal, 0, 0, -1);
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

void O_HOT NabuOsi_Line(t_Z80CPU *cpu)
{
    if (!oOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    uint32_t from = oNow();
    oPart  += 15993;                                    // 62.47 cycles a line.
    oUntil += (int32_t)(oPart >> 8);
    oPart  &= 0xFF;
    s6Run(oUntil);
    boxMade++;
    if (oNow() != from)
        spLine(from);
    if (picY < PIC_LINES)
        vLine(picY);
    if (picY == 240)
    {
        oFrames++;
        oBase  += (uint32_t)s6Cyc;                      // Before it is too much.
        oUntil -= s6Cyc;
        s6Cyc   = 0;
        picBorder = 0;
        picTmsTop = 24;
        picTmsH   = 192;
        bool wide = !picTms && (oCtl & 1);
        if (wide == vWide && PIC_DUE())                 // (One that changed within it is not shown.)
        {
            vWas = wide;
            vShow(cpu);
        }
        vWide = wide;
#ifdef NABU_HOST
        NabuHost_OsiFrame();
#endif
    }
    if (picY == 0)
    {
        inStep();
        oControls(cpu);
    }
}

#ifndef NABU_HOST
void O_HOT NabuOsi_Run(t_Z80CPU *cpu)
{
    NabuOsi_Line(cpu);
    picPace();
}
#endif

static void NabuOsi_Start(t_Z80CPU *cpu)
{
    vColours();
    hiOn = false;                                       // (A second start: the picture's own mode again first.)
    vWide = vWas = false;
    boxPicture(cpu, vPal);
    boxSoundStart(cpu);
    oOn = true;
}
