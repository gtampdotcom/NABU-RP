// NabuPmd.c - the Tesla PMD 85-1 (1985) for the NABU picoZ80 (pmd85.c: its plugin).
//   The 8080A at 2.048 MHz (NabuI8080.inl), 48K of RAM, its monitor in 4K; 288x256 dots, six in a byte, whose other two bits are how they
//   look; the 8255 of the keys and the speaker; the 8253; the 8251 of the tape (.ptp and .pmd: the bytes, as the 8251 has them); a ROM
//   module of up to 32K; the MIF 85, an SAA1099 for music, whose interrupt is the 8253's; and FujiNet's card, DriveWire at 3Eh, 3Fh.
//   On an F18A or PICO9918 a dot is 5/3 of the 480 across (NabuHi.inl). What the machine does is from MAME's src/mame/tesla/pmd85*.cpp,
//   src/devices/sound/saa1099.cpp and src/lib/formats/pmd_cas.cpp (BSD-3-Clause; Krzysztof Strzecha, Sandro Ronco, Juergen Buchmueller,
//   Manuel Abadia), the MIF 85's ports and the ColorACE's colours as the emulator GPMD85 documents them.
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
#define P_HOT           __attribute__((section(".time_critical.pmd")))
#else
#define P_HOT
#endif
#define BOX_HOT         P_HOT
#include "../napp_box.inl"

#define P_HZ            2048000u
static uint8_t        pRam[0x10000];                    // 8000h: the ROM, and again at A000h; FFh where nothing is.
static bool           pOn;
static uint32_t       pFrames;

static uint8_t pIn(uint8_t port);
static void    pOut(uint8_t port, uint8_t v);
#define IGET(a)         (pRam[(uint16_t)(a)])
#define IPUT(a, v)      do { uint16_t at_ = (uint16_t)(a); if ((at_ >> 14) != 2) pRam[at_] = (v); } while (0)
#define IIN(p)          pIn(p)
#define IOUT(p, v)      pOut(p, v)
#define I_HOT           P_HOT
#include "NabuI8080.inl"

// ---------------------------------------------------------------------------
// The 8253: the first two count the processor's clock, the third seconds. The first's end is the MIF 85's interrupt.
// ---------------------------------------------------------------------------
static struct { uint8_t mode, how, half, low; bool on, held, bcd; uint16_t load, latch; uint32_t at; } tC[3];
static uint32_t       tSec, tSecAt;
static bool           mfAsks;                           // The MIF 85's.

static uint32_t P_HOT tClock(int n)     { return n == 2 ? tSec : i80.t; }
static uint32_t P_HOT tLoad(int n)
{
    uint32_t v = tC[n].load;
    if (tC[n].bcd)
        v = (v >> 12) * 1000 + (v >> 8 & 15) * 100 + (v >> 4 & 15) * 10 + (v & 15);
    return v != 0 ? v : tC[n].bcd ? 10000 : 0x10000;
}
static uint16_t P_HOT tCount(int n)
{
    if (!tC[n].on)
        return 0;
    uint32_t went = tClock(n) - tC[n].at, load = tLoad(n), all = tC[n].bcd ? 10000 : 0x10000, v;
    switch (tC[n].mode)
    {
    case 2:  v = load - went % load; break;
    case 3:  v = load - went * 2 % load; break;
    default: v = (load + all - went % all) % all; break;
    }
    v %= all;
    return (uint16_t)(tC[n].bcd ? v / 1000 << 12 | v / 100 % 10 << 8 | v / 10 % 10 << 4 | v % 10 : v);
}
static uint8_t P_HOT tRead(int n)
{
    if (n == 3)
        return 0xFF;
    uint16_t v = tC[n].held ? tC[n].latch : tCount(n);
    bool     high = tC[n].how == 2 || (tC[n].how == 3 && tC[n].half);
    if (tC[n].how == 3)
        tC[n].half ^= 1;
    if (tC[n].how != 3 || high)
        tC[n].held = false;
    return (uint8_t)(high ? v >> 8 : v);
}
static void P_HOT tWrite(int n, uint8_t v)
{
    if (n == 3)
    {
        n = v >> 6;
        if (n == 3)
            return;
        if ((v & 0x30) == 0)
        {
            if (!tC[n].held)
                tC[n].latch = tCount(n);
            tC[n].held = true;
            return;
        }
        tC[n].how  = v >> 4 & 3;
        tC[n].mode = (v >> 1 & 7) > 5 ? v >> 1 & 3 : v >> 1 & 7;
        tC[n].bcd  = v & 1;
        tC[n].half = 0;
        tC[n].on   = tC[n].held = false;
        return;
    }
    if (tC[n].how == 3 && !tC[n].half)
    {
        tC[n].low  = v;
        tC[n].half = 1;
        return;
    }
    tC[n].load = tC[n].how == 3 ? (uint16_t)(v << 8 | tC[n].low) : tC[n].how == 2 ? (uint16_t)(v << 8) : v;
    tC[n].half = 0;
    if (!tC[n].on || (tC[n].mode != 2 && tC[n].mode != 3))
        tC[n].at = tClock(n);
    tC[n].on = true;
}
static void P_HOT tStep(void)                           // Each line.
{
    while (i80.t - tSecAt >= P_HZ)
        tSecAt += P_HZ, tSec++;
    for (int n = 0; n < 3; n++)
    {
        uint32_t went = tClock(n) - tC[n].at, all = tC[n].mode == 2 || tC[n].mode == 3 ? tLoad(n) : 0x10000 * (tC[n].bcd ? 625 : 1);
        if (!tC[n].on || went < all)
            continue;
        tC[n].at += went - went % all;
        if (n == 0 && mfAsks && all < 0x20000)
            i80.irq = true;
    }
}

// ---------------------------------------------------------------------------
// The tape: the 8251, with bytes. One comes when it is waited for, so that none is lost at any speed.
// ---------------------------------------------------------------------------
#define K_ROOM          0x80000u
#define K_KEEP          0x20000u                        // What was written.
static uint8_t       *kTape, *kNew;
static uint32_t       kSize, kAt, kEnd, kNewN;          // kEnd: where this block ends.
static uint32_t       kNext, kPoll, kWrote, kBlock;     // When.
static uint8_t        kByte, kCmd;
static bool           kHas, kMode, kRaw, kSaves, kSlow;
static uint32_t       kGot;                             // Bytes that were taken.

static void P_HOT kBlockNext(void)                      // kAt is at the next one's start.
{
    if (kAt >= kSize)
        return;
    if (kRaw)                                           // .pmd: a header, and all the rest.
    {
        kEnd = kAt == 0 && kSize > 63 ? 63 : kSize;
        return;
    }
    uint32_t n = kAt + 2 <= kSize ? (uint32_t)(kTape[kAt] | kTape[kAt + 1] << 8) : 0;
    kAt += 2;
    kEnd = kAt + n < kSize ? kAt + n : kSize;
}
static void P_HOT kStep(void)                           // The status is read.
{
    if (i80.t - kPoll > P_HZ / 20)                      // It starts to listen.
        kNext = i80.t + P_HZ / 50;
    kPoll = i80.t;
    if (kHas || !(kCmd & 4) || kAt >= kSize || (int32_t)(i80.t - kNext) < 0)
        return;
    kByte = kTape[kAt++];
    kHas  = true;
    kGot++;
}
static uint8_t P_HOT kRead(int reg)
{
    if (reg == 0)
    {
        if (kHas)
        {
            kHas  = false;
            kNext = i80.t + (kSlow ? 18773 : 500);      // 1200 baud, 11 bits.
            if (kAt >= kEnd)
            {
                kNext += kSlow ? P_HZ : P_HZ / 10;
                kBlockNext();
            }
        }
        return kByte;
    }
    kStep();
    return (uint8_t)(0x80 | (i80.t - kWrote >= (kSlow ? 18773u : 500u) ? 5 : 0) | (kHas ? 2 : 0));
}
static void P_HOT kWrite(int reg, uint8_t v)
{
    if (reg == 1)
    {
        if (!kMode)
            kMode = true;                               // Its mode: what the machine always sets.
        else
        {
            kCmd = v;
            if (v & 0x40)
                kMode = false;
        }
        return;
    }
    if (!(kCmd & 1) || kNew == NULL || kNewN + 3 >= K_KEEP)
        return;
    if (kNewN == 0 || i80.t - kWrote > P_HZ / 10)       // A block of its own.
    {
        kBlock = kNewN;
        kNew[kNewN++] = 0;
        kNew[kNewN++] = 0;
    }
    kNew[kNewN++] = v;
    uint32_t n = kNewN - kBlock - 2;
    kNew[kBlock]     = (uint8_t)n;
    kNew[kBlock + 1] = (uint8_t)(n >> 8);
    kWrote = i80.t;
    kSaves = true;
}
static bool kHeader(const uint8_t *d)                   // 16 x FFh, 16 x 00h, 16 x 55h.
{
    for (int n = 0; n < 16; n++)
        if (d[n] != 0xFF || d[n + 16] != 0 || d[n + 32] != 0x55)
            return false;
    return true;
}
static bool kPut(uint8_t *d, uint32_t n)                // A tape into it. False: it is none.
{
    kSize = kAt = 0;
    if (n < 63)
        return false;
    kRaw = kHeader(d);
    if (!kRaw && ((d[0] | d[1] << 8) != 63 || n < 65 || !kHeader(d + 2)))
        return false;
    kTape = d;
    kSize = n;
    kBlockNext();
    return true;
}

// ---------------------------------------------------------------------------
// The keys: 15 columns of five, and Shift and Stop
// ---------------------------------------------------------------------------
#define K_SHIFT         0x80
#define K_STOP          0xFF
static uint8_t        inHeld, inFireKey;                // boxHeld's arrows; a key for the button.
static uint8_t        inKey, inLeft, inQ[128], inOut, inEnd, inStick[4];
static uint8_t        inFire;                           // Is down.

static const char inText[2][61] = {                     // By column * 5 + row; as the monitor's table has them: Y and Z are a QWERTZ's.
    "\0" "1qa " "\0" "2wsy" "\0" "3edx" "\0" "4rfc" "\0" "5tgv" "\0" "6zhb" "\0" "7ujn" "\0" "8ikm" "\0" "9ol," "\0" "0p;." "\0" "_@:/" "\0" "\0\\[\0",
    "\0" "!QA " "\0" "\"WSY" "\0" "#EDX" "\0" "$RFC" "\0" "%TGV" "\0" "&ZHB" "\0" "'UJN" "\0" "(IKM" "\0" ")OL<" "\0" "-P+>" "\0" "=\0*?" "\0" "\0^]\0"
};
enum { IN_WRK = 60, IN_INS, IN_LEFT, IN_TOLEFT, IN_CD = 65, IN_DEL, IN_HOME, IN_END, IN_EOL, IN_CLR, IN_RCL, IN_RIGHT, IN_TORIGHT };

static uint8_t inFor(int b)                             // A key's place + 1, K_SHIFT; 0: none.
{
    if (b == 13)
        return IN_EOL + 1;
    if (b == 27)
        return K_STOP;
    if (b == 8 || b == 127)
        return IN_LEFT + 1;
    if (b == 9)
        return IN_TORIGHT + 1;
    if (b > 0)
        for (int s = 0; s < 2; s++)
            for (int n = 0; n < 60; n++)
                if (inText[s][n] == b)
                    return (uint8_t)((n + 1) | (s ? K_SHIFT : 0));
    return 0;
}
static void inPut(uint8_t k)
{
    if (k != 0 && (uint8_t)(inEnd - inOut) < sizeof(inQ))
        inQ[inEnd++ % sizeof(inQ)] = k;
}
static void inType(const char *s) { while (*s != 0) inPut(inFor(*s++)); }
static void inStep(void)                                // Once in a picture.
{
    if (inLeft > 0 && --inLeft > 0)
    {
        if (inLeft == 3)
            inKey = 0;
        return;
    }
    if (inOut != inEnd)
    {
        inKey  = inQ[inOut++ % sizeof(inQ)];
        inLeft = 8;
        if (inKey == 0xFE)                              // What starts by itself waits.
            inKey = 0, inLeft = 90;
    }
}
static uint8_t P_HOT inRead(int column)
{
    uint8_t down = 0;
    for (int n = 0; n < 6; n++)
    {
        uint8_t k = n == 0 ? inKey : n == 1 ? inFire : inStick[n - 2];
        if (k == 0)
            continue;
        if (k == K_STOP)
        {
            down |= 0x40;
            continue;
        }
        if (k & K_SHIFT)
            down |= 0x20;
        k = (k & 0x7F) - 1;
        if (k / 5 == column)
            down |= (uint8_t)(1 << k % 5);
    }
    return (uint8_t)~down;
}

// ---------------------------------------------------------------------------
// The sound: the speaker and the SAA1099's six voices, on the AY's three
// ---------------------------------------------------------------------------
static uint8_t        spC, spWas;                       // The 8255's port C: 4 the speaker, 1 and 2: 1 and 4 kHz.
static uint32_t       spAt, spHigh, spUsed;             // Since when it is so; how long it was high in this line; when it was used.
static uint8_t        saReg, sa[32], saHas[3];          // saHas: whose voice an AY's is, + 1.
static uint8_t        saStep[2];
static uint32_t       saWent[2];
static uint8_t        saWait;
static const uint8_t  saLoud[16] = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 14, 14, 14, 14, 15, 15, 15 };

static void P_HOT spSet(uint8_t v)
{
    if (v == spC)
        return;
    if (spC & 4)
        spHigh += i80.t - spAt;
    spAt   = i80.t;
    spC    = v;
    spUsed = i80.t;
}
static uint32_t P_HOT saHalf(int c)                     // The clocks of 8 MHz of half of its wave.
{
    return (uint32_t)(511 - sa[8 + c]) << (8 - (sa[0x10 + c / 2] >> (c & 1 ? 4 : 0) & 7));
}
static int P_HOT saEnv(int g)                           // 0 to 16.
{
    uint8_t is = sa[0x18 + g];
    int     s = saStep[g], in = s & 15, v;
    if (!(is & 0x80))
        return 16;
    switch (is >> 1 & 7)
    {
    case 0:  return 0;
    case 1:  return 15;
    case 2:  v = s < 16 ? 15 - in : 0; break;
    case 3:  v = 15 - in; break;
    case 4:  v = s < 32 ? (s & 16 ? 15 - in : in) : 0; break;
    case 5:  v = s & 16 ? 15 - in : in; break;
    case 6:  v = s < 16 ? in : 0; break;
    default: v = in; break;
    }
    return is & 0x10 ? v & 14 : v;
}
static void P_HOT saMix(bool speaker)                   // Each 32 lines: the loudest voices.
{
    int     loud[6], voices = speaker ? 2 : 3;
    uint8_t mix = 0x3F;
    for (int g = 0; g < 2; g++)                         // The envelopes: a step with each half wave of their second voice.
    {
        if ((sa[0x18 + g] & 0xA0) != 0x80)
            continue;
        uint32_t half = saHalf(g * 3 + 1);
        saWent[g] += 16270;                             // 32 lines of 63.56 us.
        uint32_t n = saWent[g] / half;
        saWent[g] -= n * half;
        for (; n > 0; n = n > 64 ? n - 32 * (n / 32 - 1) : n - 1)
            saStep[g] = (uint8_t)(((saStep[g] + 1) & 0x3F) | (saStep[g] & 0x20));
    }
    for (int c = 0; c < 6; c++)
    {
        int a = ((sa[c] & 15) + (sa[c] >> 4) + 1) / 2;
        loud[c] = !(sa[0x1C] & 1) || !((sa[0x14] | sa[0x15]) >> c & 1) ? 0 : a * saEnv(c / 3);
    }
    for (int v = 0; v < 3; v++)                         // Who has one keeps it, unless it is quiet or a much louder one has none.
        if (v >= voices || (saHas[v] != 0 && loud[saHas[v] - 1] == 0))
            saHas[v] = 0;
    for (int again = 0; again < 3; again++)
    {
        int best = -1, to = -1;
        for (int c = 0; c < 6; c++)
            if (loud[c] > 0 && saHas[0] != c + 1 && saHas[1] != c + 1 && saHas[2] != c + 1 && (best < 0 || loud[c] > loud[best]))
                best = c;
        if (best < 0)
            break;
        for (int v = 0; v < voices; v++)
            if (saHas[v] == 0)
                to = v;
        for (int v = 0; v < voices && to < 0; v++)
            if (loud[saHas[v] - 1] * 2 < loud[best])
                to = v;
        if (to < 0)
            break;
        saHas[to] = (uint8_t)(best + 1);
    }
    for (int v = 0; v < voices; v++)
    {
        int c = saHas[v] - 1;
        if (c < 0)
        {
            boxPut((uint8_t)(8 + v), 0);
            continue;
        }
        boxPeriod(v, (saHalf(c) * 7159 + 128000) / 256000); // Of 1.79 MHz / 16: a wave is two halves of 8 MHz.
        if (sa[0x14] >> c & 1)
            mix &= (uint8_t)~(1 << v);
        else
        {
            uint32_t n = sa[0x16] >> (c < 3 ? 0 : 4) & 3;
            n = n < 3 ? (uint32_t)(256 << n) : saHalf(c / 3 * 3);
            n = n / 72;                                 // As it is told: a step of the noise.
            boxPut(6, (uint8_t)(n < 1 ? 1 : n > 31 ? 31 : n));
            mix &= (uint8_t)~(8 << v);
        }
        int is = loud[c] / 16;
        boxPut((uint8_t)(8 + v), saLoud[is > 15 ? 15 : is]);
    }
    if (speaker && (spC & 3) && !(spC & 4))
        mix &= (uint8_t)~4;
    boxPut(7, 0x40 | mix);
}
static void P_HOT spLine(uint32_t from)                 // After each line.
{
    bool speaker = i80.t - spUsed < P_HZ / 5 || (spC & 3);
    if (++saWait >= 32 || (spC ^ spWas) & 7)
    {
        spWas  = spC;
        saWait = 0;
        saMix(speaker);
    }
    if (spC & 4)
        spHigh += i80.t - ((int32_t)(spAt - from) > 0 ? spAt : from), spAt = i80.t;
    uint32_t n = spHigh * 15 / (i80.t - from);
    spHigh = 0;
    if (!speaker)
        return;
    if ((spC & 3) && !(spC & 4))
    {
        boxPeriod(2, spC & 2 ? 28 : 112);
        n = 9;
    }
    boxPut(10, saLoud[n > 15 ? 15 : n]);
}

// ---------------------------------------------------------------------------
// The ports
// ---------------------------------------------------------------------------
static uint8_t        pioA, pioB[2][4];                 // The keys' column; the module's, and the sockets' (nothing is there).
static const uint8_t *cMod;                             // The ROM module.
static uint32_t       cModN;
static bool           fujiHere = true;

static uint8_t P_HOT pBit(uint8_t was, uint8_t v)       // An 8255's port C by the bit.
{
    uint8_t bit = (uint8_t)(1 << (v >> 1 & 7));
    return v & 1 ? was | bit : was & (uint8_t)~bit;
}

static uint8_t P_HOT pIn(uint8_t port)
{
    int reg = port & 3;
    if (port == 0x3E)
        return fujiHere ? (dwHas() ? 2 : 0) : 0xFF;
    if (port == 0x3F)
        return fujiHere ? dwGet() : 0xFF;
    switch (port & 0x8C)
    {
    case 0x84: return reg == 0 ? pioA : reg == 1 ? inRead(pioA & 15) : reg == 2 ? spC : 0xFF;
    case 0x88:
        if (reg == 0 && cMod != NULL)
        {
            uint32_t a = (uint32_t)(pioB[0][1] | pioB[0][2] << 8);
            return a < cModN ? cMod[a] : 0xFF;
        }
        return reg == 0 || reg == 3 || cMod == NULL ? 0xFF : pioB[0][reg];
    case 0x0C:
        switch (port & 0x70)
        {
        case 0x10: return kRead(port & 1);
        case 0x50: return tRead(reg);
        }
        break;
    }
    return 0xFF;
}

static void P_HOT pOut(uint8_t port, uint8_t v)
{
    int reg = port & 3;
    if (port == 0x3E || port == 0x3F)
    {
        if (fujiHere && port == 0x3F)
            dwPut(v);
        else if (fujiHere)
            dwDrop();
        return;
    }
    switch (port & 0x8C)
    {
    case 0x84:
        if (reg == 0)
            pioA = v;
        else if (reg == 2)
            spSet(v);
        else if (reg == 3)
        {
            if (v & 0x80)
                pioA = 0, spSet(0);
            else
                spSet(pBit(spC, v));
        }
        break;
    case 0x88:
        if (reg == 3)
        {
            if (v & 0x80)
                pioB[0][1] = pioB[0][2] = 0;
            else
                pioB[0][2] = pBit(pioB[0][2], v);
        }
        else
            pioB[0][reg] = v;
        break;
    case 0x8C:                                          // The MIF 85.
        if (reg == 0)
        {
            mfAsks = v & 1;
            if (!mfAsks)
                i80.irq = false;
        }
        else if (reg == 3)
        {
            saReg = v & 31;
            for (int g = 0; g < 2; g++)
                if ((saReg == 0x18 || saReg == 0x19) && (sa[0x18 + g] & 0xA0) == 0xA0)
                    saStep[g] = (uint8_t)(((saStep[g] + 1) & 0x3F) | (saStep[g] & 0x20));
        }
        else if (reg == 2)
        {
            sa[saReg] = v;
            if ((saReg == 0x18 || saReg == 0x19) && !(v & 0x80))
                saStep[saReg & 1] = 0;
            if (saReg == 0x1C && (v & 2))
                saStep[0] = saStep[1] = 0;
        }
        break;
    case 0x0C:
        if ((port & 0x70) == 0x10)
            kWrite(port & 1, v);
        else if ((port & 0x70) == 0x50)
            tWrite(reg, v);
        break;
    }
}

// ---------------------------------------------------------------------------
// The picture. A byte's two bits: 40h less bright, 80h blinks; or with a ColorACE a colour, of a line and the one that it is a pair with.
// ---------------------------------------------------------------------------
static uint8_t        vHow;                             // 0 the ColorACE's colours, 1 green, 2 white.
static uint8_t        vView;                            // 0 all of it, 1 as it is: its left top, 2 right top, 3 left foot, 4 right foot.
static uint8_t        vTmsView = 0;
static uint8_t        vWide[64][5];                     // Six dots as ten: 2 1 2 2 1 2 of them. Two in a byte.
static uint8_t        vAce[4][4];                       // By a byte's two bits and the other's.
static uint16_t       vPal[PIC_COLOURS];

static void vColours(void)
{
    static const uint16_t is[8] = { 0x000, 0xF33, 0x44F, 0xF4F, 0x3F3, 0xFF4, 0x3FF, 0xFFF };
    memset(vPal, 0, sizeof(vPal));
    for (int a = 0; a < 4; a++)
        for (int b = 0; b < 4; b++)
            vAce[a][b] = (uint8_t)(vHow != 0 ? (a & 1 ? 2 : 1) : (a | b | (a & b ? 0 : 4)));
    if (vHow == 0)
        memcpy(vPal, is, sizeof(is));
    else
        vPal[1] = vHow == 1 ? 0x4F6 : 0xEEE, vPal[2] = vHow == 1 ? 0x293 : 0x999;
}
static void vTables(void)
{
    static const uint8_t dot[10] = { 0, 0, 1, 2, 2, 3, 3, 4, 5, 5 };
    for (int v = 0; v < 64; v++)
        for (int n = 0; n < 5; n++)
            vWide[v][n] = (uint8_t)((v >> dot[n * 2] & 1 ? 0xF0 : 0) | (v >> dot[n * 2 + 1] & 1 ? 0x0F : 0));
}
static inline uint8_t P_HOT vInk(const uint8_t *s, int x, int y)
{
    int a = s[x] >> 6;
    if (vHow != 0)
        return a & 2 && pFrames & 32 ? 0 : vAce[a][0];
    return vAce[a][s[x + (y & 1 ? -64 : 64)] >> 6];
}

static void P_HOT vHiLine(int y)                        // Line y of 240.
{
    int      from = vView == 0 ? y + y / 15 : vView >= 3 ? y + 16 : y;
    bool     two = vView == 0 && y % 15 == 14;          // The next one has no line of its own.
    uint8_t *to = picBuf[y];
    for (int x = 0; x < 48; x++, to += 5)
    {
        const uint8_t *s = pRam + 0xC000 + from * 64;
        const uint8_t *w = vWide[(two ? s[x] | s[x + 64] : s[x]) & 63];
        uint8_t        c = vInk(two && (s[x] & 63) == 0 ? s + 64 : s, x, from + (two && (s[x] & 63) == 0));
        c = (uint8_t)(c | c << 4);
        for (int n = 0; n < 5; n++)
            to[n] = w[n] & c;
    }
}
static void P_HOT vTmsLine(int y)                       // Line y of 192: as it is, 42 of the 48 across.
{
    uint8_t *to = picBuf[y + 24];
    memset(to, 0, 256);
    if (vTmsView == 0)
    {
        int            from = y * 4 / 3;
        const uint8_t *s = pRam + 0xC000 + from * 64;
        to += 8;
        for (int x = 0; x < 48; x++, to += 5)
        {
            uint8_t v = s[x] & 63, c = vInk(s, x, from);
            if (y % 3 == 2)
            {
                if (v == 0)
                    c = vInk(s + 64, x, from + 1);
                v |= s[x + 64] & 63;
            }
            for (int n = 0; n < 5; n++)
                to[n] = (n < 2 ? v >> n : n == 2 ? v >> 2 | v >> 3 : v >> (n + 1)) & 1 ? c : 0;
        }
        return;
    }
    int from = vTmsView >= 3 ? y + 64 : y;
    const uint8_t *s = pRam + 0xC000 + from * 64;
    to += 2;
    for (int x = vTmsView & 1 ? 0 : 6, e = x + 42; x < e; x++, to += 6)
    {
        uint8_t v = s[x] & 63, c = vInk(s, x, from);
        for (int n = 0; n < 6; n++)
            to[n] = v >> n & 1 ? c : 0;
    }
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_PmdFrame(void);
static void pControls(t_Z80CPU *cpu);
static uint32_t       pPart;                            // Of a cycle.

static void pReset(bool power)
{
    if (power)
    {
        memset(pRam, 0, 0x8000);
        memset(pRam + 0xC000, 0, 0x4000);
        kHas  = false;
        kCmd  = 0;
        kNewN = 0;
    }
    iTables();
    memset(&i80, 0, sizeof(i80));
    memset(tC, 0, sizeof(tC));
    memset(sa, 0, sizeof(sa));
    memset(pioB, 0, sizeof(pioB));
    i80.pc = 0x8000;                                    // (The ROM is at 0 too, till its first OUT.)
    iF     = I_ONE;
    mfAsks = kMode = kHas = false;
    pioA   = spC = 0;
    tSec   = tSecAt = 0;
    kNext  = kPoll = kWrote = spAt = spUsed = spHigh = 0;
    inKey  = inLeft = inFire = 0;
    inOut  = inEnd;
    memset(inStick, 0, sizeof(inStick));
    dwReset();
}

static void pRedraw(t_Z80CPU *cpu)                      // After the menu.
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

void P_HOT NabuPmd_Line(t_Z80CPU *cpu)
{
    if (!pOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    uint32_t from = i80.t;
    pPart += 33347;                                     // 130.26 cycles a line.
    iRun(from + (pPart >> 8));
    pPart &= 0xFF;
    tStep();
    boxMade++;
    if (i80.t != from)
        spLine(from);
    if (!picTms)
    {
        if (picY < PIC_LINES)
            vHiLine(picY);
    }
    else if (picY >= 24 && picY < 216)
        vTmsLine(picY - 24);
    if (picY == 240)
    {
        pFrames++;
        picBorder = 0;
        picTmsTop = 24;
        picTmsH   = 192;
        if (PIC_DUE())
        {
            if (picTms)
                PIC_SHOW(cpu);
            else
                hiShow(cpu, vPal, 0, 0, -1);
        }
#ifdef NABU_HOST
        NabuHost_PmdFrame();
#endif
    }
    if (picY == 0)
    {
        inStep();
        pControls(cpu);
    }
}

#ifndef NABU_HOST
void P_HOT NabuPmd_Run(t_Z80CPU *cpu)
{
    NabuPmd_Line(cpu);
    picPace();
}
#endif

static void NabuPmd_Start(t_Z80CPU *cpu)
{
    vColours();
    vTables();
    hiOn = false;                                       // (A second start: the picture's own mode again first.)
    boxPicture(cpu, vPal);
    boxSoundStart(cpu);
    pOn = true;
}
