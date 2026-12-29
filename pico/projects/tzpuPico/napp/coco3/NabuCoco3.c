/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuCoco3.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart). How the GIME, the
//                  PIAs and the cartridges work is as MAME's gime.cpp, coco3.cpp and mc6847.cpp have it (Nathan
//                  Woods and others, BSD 3-Clause); its characters are from there (NabuCocoFont.inl).
// Description:     NABU PC - Tandy Color Computer 3
//
//                  A 6809 at 0.89 or 1.79 MHz (Nabu6809.inl), the GIME (memory in 8K blocks, the text and graphics
//                  modes, its timer and interrupts), the older machines' modes with their artifact colours, the two
//                  PIAs (keyboard, joysticks, the 6-bit DAC), cartridges (also those that switch banks). The user's
//                  own ROM from the card.
//                  128K of it are in SRAM (blocks 30-3F, where all that a 128K machine has is), the other 384K in PSRAM.
//                  A frame of it is one of the NABU's: a line each, and one more at the end (263). So a picture
//                  is whole at line 240, when it is taken.
//                  The DAC: its level over every two lines, through a queue to a timer, as two of the AY's volumes.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define C3_BLUE         64                              // The artifact colours, after the GIME's 64.
#define C3_ORANGE       65
#ifndef C3_BARE                                         // (The PC's harness has its own.)
#include "napp_fw.h"

#define PIC_COLOURS     66
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#endif
#include "NabuZip.inl"
#include "coco3/NabuCocoFont.inl"

#if defined(__arm__)
#define C3_HOT          __attribute__((section(".time_critical.c3")))
#else
#define C3_HOT
#endif
#ifndef C3_LOG
#define C3_LOG(...)     ((void)0)
#endif

#define C3_FAST         0x20000                         // In SRAM: blocks 30-3F.
#define C3_SLOW         0x60000                         // In PSRAM: 00-2F.
#define C3_ROM          0x8000
#define C3_SPARE        (C3_SLOW + 0x2000)              // And where writes to a ROM go.

// ---------------------------------------------------------------------------
// The 6809 (its registers: as the core wants them)
// ---------------------------------------------------------------------------
enum { CC_C = 1, CC_V = 2, CC_Z = 4, CC_N = 8, CC_I = 0x10, CC_H = 0x20, CC_F = 0x40, CC_E = 0x80 };
typedef struct
{
    uint16_t pc, x, y, u, s;
    uint8_t  a, b, dp, cc;
    union
    {
        struct { uint8_t irq, firq, nmi, wait; };
        uint32_t pending;
    };
    uint8_t  wofs;
    int32_t  icount;
    uint64_t end;
} m6809_t;
static inline uint64_t m6809_now(const m6809_t *c) { return c->end - (uint64_t)(int64_t)c->icount; }
static inline void m6809_stop(m6809_t *c)               // The run ends after this instruction.
{
    if (c->icount > 0)
    {
        c->end -= (uint64_t)c->icount;
        c->icount = 0;
    }
}
#define NZ16(n)     (n) ? CC_N * ((n) >> 7) : CC_Z, NZ1((n) + 1), NZ1((n) + 2), NZ1((n) + 3), NZ1((n) + 4), NZ1((n) + 5), NZ1((n) + 6), NZ1((n) + 7), \
                    NZ1((n) + 8), NZ1((n) + 9), NZ1((n) + 10), NZ1((n) + 11), NZ1((n) + 12), NZ1((n) + 13), NZ1((n) + 14), NZ1((n) + 15)
#define NZ1(n)      ((n) >= 128 ? CC_N : 0)
#define NZ64(n)     NZ16(n), NZ16((n) + 16), NZ16((n) + 32), NZ16((n) + 48)
static uint8_t m6809_nz[256] = { NZ64(0), NZ64(64), NZ64(128), NZ64(192) };

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static bool            c3On, c3Ready;
static uint8_t         c3Ram[C3_FAST];
static uint8_t        *c3Low, *c3Dummy;                 // C3_SPARE bytes in PSRAM.
static const uint8_t  *c3Rom;
static const uint8_t  *c3CartRom;                       // Its size a power of two, 8K at least; NULL none.
static uint32_t        c3CartSize;
static uint8_t         c3CartBank;
static bool            c3CartGo;                        // It starts itself (its CART line is the clock).
static bool            c3Small;                         // 128K.
static const uint8_t  *c3Rd[8];                         // Biased: c3Rd[a >> 13][a].
static uint8_t        *c3Wr[8];
static const uint8_t  *c3FeRd;                          // Page FE.
static uint8_t        *c3FeWr;
static m6809_t         cpu9;
static bool            c3Hd;                            // It is a 6309.
static uint8_t         c3Cpu;                           // The menu's: 0 a 6309 for a hard disk's OS-9, 1 a 6809, 2 a 6309.
static uint32_t        c3Frames;

// Time: units of 279 ns (the colour carrier), 228 a line. A cycle is 4 of them, or 2.
#define C3_LINE         228
#define C3_LINES        263
static int32_t         c3T;                             // Of the line, at the run's start.
static uint64_t        c3Now0;                          // The CPU's count then.
static int             c3Mul, c3MulNext;
static int32_t         c3TimDue, c3TimEach;             // The GIME's timer, c3TimEach 0: it stands.

static uint8_t         gReg[16];                        // FF90-FF9F
static uint8_t         gMmu[16], gPal[16];
static uint8_t         gIrq, gFirq;                     // Pending.
static uint16_t        gSam;
static bool            gBlink;
#define SAM_TY          0x8000
#define SAM_R1          0x1000
#define INT_TMR         0x20
#define INT_HBORD       0x10
#define INT_VBORD       0x08
#define INT_KEY         0x02
#define INT_CART        0x01

typedef struct { uint8_t out[2], ddr[2], cr[2]; } t_C3Pia;    // cr: with the flags (80, 40).
static t_C3Pia         pia[2];
static uint8_t         c3Ff22;                          // What the GIME saw go to PIA 1's port B.

// The picture.
enum { ZN_TOP, ZN_BODY, ZN_BOTTOM, ZN_RETRACE, ZN_BLANK };
static int             c3Y, c3Zone, c3ZoneY;
static bool            gOld;                            // The older machines' modes (FF90 bit 7, from the frame's start).
static uint32_t        gPos;                            // The row's first byte.
static uint8_t         gRow;                            // The line in the row.
static int8_t          c3Fs;                            // Field sync is to change: 1 up, -1 down.
static bool            c3FsUp;
static uint8_t         c3BorderNow;
static bool            c3Rgb, c3Crop;                   // The menu's: an RGB monitor, the picture cut, not squeezed.
static uint8_t         c3Art = 1;                       // Artifact colours: 0 none, 1 a white dot on the left is orange, 2 blue.
static uint8_t         c3Pan;                           // A wide picture's or text's part: 0 the middle (text: by itself), 1 left, 2 right.
static uint8_t         artFrom[2];                      // The two colours they are mixed from.
static int             c3BodyTop = 25, c3BodyH = 192;
static bool            c3Colours;                       // picRgb is to be made again.

// The controls.
static uint8_t         c3Keys[8];                       // A column's (port B's) rows down.
static uint8_t         c3KeyWas;
static uint8_t         c3Joy[2][2], c3Fire;             // 0-63, each stick's x and y. c3Fire: PIA 0's port A bits.
static uint8_t         c3JoyAs;                         // The NABU's joystick 1 is both of them (till joystick 2 is used), 1 the right one, 2 the left one.
static bool            c3JoyTwo;                        // It was.
static bool            c3JoySlow;                       // It moves the stick, and lets it stay there.
static int16_t         c3JoyAt[2][2];
static uint8_t         kTap[2], kTapPhase, kTapAge;
static int             kNext = -1;                      // A key that waits for the one before it.
static uint8_t         kHeld[8][2], kHeldOn;
static bool            kSym;

// The sound: each sample two lines of it.
#define SND_RING        1024
#define SND_HZ          7880                            // 263 lines, 59.92 times a second, / 2.
#define SND_AHEAD       160
static uint16_t        sndRing[SND_RING];               // The volumes of A, B, C, 4 bits each.
static volatile uint32_t sndIn, sndOut;
static volatile bool   sndGo;
static uint8_t         sndDac, sndBit;                  // What is heard: the DAC (held while it reads a joystick), PB1.
static int32_t         sndAcc, sndBitAcc, sndAt;        // Over the sample, till sndAt of the line.
static bool            sndHalf;
static uint8_t         sndPair[64];                     // The DAC's level as two of the AY's volumes.

static uint8_t C3_HOT c3SlowRd(uint16_t a);
static void C3_HOT c3SlowWr(uint16_t a, uint8_t v);

static inline uint8_t c3Read(uint16_t a)
{
    if (__builtin_expect(a >= 0xFE00, 0))
        return c3SlowRd(a);
    return c3Rd[a >> 13][a];
}
static inline void c3Write(uint16_t a, uint8_t v)
{
    if (__builtin_expect(a >= 0xFE00, 0))
        c3SlowWr(a, v);
    else
        c3Wr[a >> 13][a] = v;
}
#define M6809_HOT       C3_HOT
#define M6809_NAME      c3m6809
#define M6809_RD(a)     c3Read(a)
#define M6809_WR(a, v)  c3Write(a, v)
#define M6809_HD        c3Hd
#ifdef C3_FUJI
// FujiNet's programs reach DriveWire by two addresses in HDB-DOS's ROM, D93F (read) and D941 (write). In Disk BASIC's own
// there is something else: then they are ours, below.
static bool fdOn;
static uint16_t C3_HOT c3Ind(uint16_t at, uint16_t to)
{
    if ((at == 0xD93F || at == 0xD941) && fdOn && c3CartRom != NULL && to == (c3CartRom[at & 0x1FFF] << 8 | c3CartRom[(at + 1) & 0x1FFF]))
        return at == 0xD93F ? 0xFF5A : 0xFF50;
    return to;
}
#define M6809_IND(at, to)   ((at) >= 0xD93F && (at) <= 0xD941 ? c3Ind(at, to) : (to))
// X the bytes, Y how many. At FF50 they go out; at FF5A they come in, Z set, or not if none comes for most of a second.
// At FF76 is what RUN does with a disk (c3DiskRom), so that RUNM"NAME" is there as in HDB-DOS: LOADM, then EXEC.
static const uint8_t dwCode[0x3A] = {
    0xA6, 0x80, 0xB7, 0xFF, 0x8F, 0x31, 0x3F, 0x26, 0xF7, 0x39,
    0xCC, 0x00, 0x00, 0x7D, 0xFF, 0x8E, 0x26, 0x08, 0x83, 0x00, 0x01, 0x26, 0xF6, 0x1C, 0xFA, 0x39,
    0xB6, 0xFF, 0x8F, 0xA7, 0x80, 0x31, 0x3F, 0x26, 0xE7, 0x1C, 0xFE, 0x39,
    0x81, 0x4D, 0x27, 0x09, 0x81, 0x22, 0x10, 0x26, 0x83, 0x1C, 0x7E, 0xCA, 0x44, 0xBD, 0xCF, 0xC1, 0x6E, 0x9F, 0x00, 0x9D
};
#endif
#include "vectrex/Nabu6809.inl"

static inline int32_t c3Time(void)                      // Now, in the line.
{
    return c3T + (int32_t)(m6809_now(&cpu9) - c3Now0) * c3Mul;
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static inline uint8_t *c3Phys(uint32_t at)              // The RAM's byte.
{
    at &= 0x7FFFF;
    if (at >= C3_SLOW)
        return c3Ram + (at - C3_SLOW);
    return c3Small ? c3Ram + (at & (C3_FAST - 1)) : c3Low + at;
}

static void C3_HOT c3Map(int slot)                      // 0-7, 8: page FE.
{
    int            bank = slot == 8 ? 7 : slot, block;
    uint32_t       off = slot == 8 ? 0x1E00 : 0;
    bool           mmu = (gReg[0] & 0x40) != 0, ram = false;
    const uint8_t *rd;
    uint8_t       *wr;

    if (slot == 8 && (gReg[0] & 8))
    {
        mmu = false;
        ram = true;
    }
    block = mmu ? gMmu[bank + ((gReg[1] & 1) ? 8 : 0)] & 0x3F : bank + 56;
    if (block >= 0x3C && !(gSam & SAM_TY) && !ram)
    {
        uint8_t mode = gReg[0] & 3;
        if (mode == 3 || (mode < 2 && block >= 0x3E))
            rd = c3CartRom != NULL ? c3CartRom + ((c3CartBank * 0x4000u + (uint32_t)((bank & 3) ^ 2) * 0x2000u) & (c3CartSize - 1)) : c3Dummy;
        else
            rd = c3Rom + (bank & 3) * 0x2000;
        wr = c3Dummy;
    }
    else
        rd = wr = c3Phys((uint32_t)block << 13);
    if (slot == 8)
    {
        c3FeRd = rd + off;
        c3FeWr = wr + off;
    }
    else
    {
        c3Rd[slot] = rd - ((uint32_t)slot << 13);
        c3Wr[slot] = wr - ((uint32_t)slot << 13);
    }
}

static void c3MapAll(void)
{
    for (int i = 0; i < 9; i++)
        c3Map(i);
}

// ---------------------------------------------------------------------------
// Interrupts, the GIME's timer
// ---------------------------------------------------------------------------
static void C3_HOT c3Lines(void)
{
    bool irq  = ((pia[0].cr[0] & 0x81) == 0x81) || ((pia[0].cr[1] & 0x81) == 0x81) || (gIrq != 0 && (gReg[0] & 0x20));
    bool firq = ((pia[1].cr[0] & 0x81) == 0x81) || ((pia[1].cr[1] & 0x81) == 0x81) || (gFirq != 0 && (gReg[0] & 0x10));
    if ((irq && !cpu9.irq) || (firq && !cpu9.firq))
        m6809_stop(&cpu9);
    cpu9.irq  = irq;
    cpu9.firq = firq;
}

static void C3_HOT c3Int(uint8_t what)                  // An edge of it.
{
    gIrq  |= gReg[2] & what;
    gFirq |= gReg[3] & what;
    c3Lines();
}

static void c3TimerSet(void)
{
    int v = ((gReg[4] & 15) << 8) | gReg[5];
    c3TimEach = v == 0 ? 0 : (v + 2) * ((gReg[1] & 0x20) ? 1 : C3_LINE);        // (The 1986 GIME's 2.)
    c3TimDue  = c3Time() + c3TimEach;
    m6809_stop(&cpu9);
}

// ---------------------------------------------------------------------------
// The sound
// ---------------------------------------------------------------------------
static inline void sndTill(int32_t t)
{
    if (t > sndAt)
    {
        sndAcc    += sndDac * (t - sndAt);
        sndBitAcc += sndBit * (t - sndAt);
        sndAt      = t;
    }
}

static inline bool piaC2(const t_C3Pia *p, int side)    // CA2, CB2 as an output: high.
{
    return (p->cr[side] & 0x38) == 0x38;
}

static void C3_HOT c3Sound(void)                        // Something of it was written.
{
    uint8_t dac = (pia[1].out[0] & pia[1].ddr[0]) >> 2, bit = (pia[1].out[1] & pia[1].ddr[1] & 2) >> 1;
    if (!piaC2(&pia[1], 1) || piaC2(&pia[0], 0) || piaC2(&pia[0], 1))
        dac = sndDac;
    if (dac != sndDac || bit != sndBit)
    {
        sndTill(c3Time());
        sndDac = dac;
        sndBit = bit;
    }
}

static void sndTable(void)
{
    static const uint16_t amp[16] = { 0, 8, 11, 16, 23, 32, 45, 64, 91, 128, 181, 256, 362, 512, 724, 1024 };
    for (int i = 0; i < 64; i++)
    {
        int want = i * 2048 / 63, best = 1 << 30;
        for (int a = 0; a < 16; a++)
            for (int b = 0; b <= a; b++)
            {
                int e = amp[a] + amp[b] - want;
                e = e < 0 ? -e : e;
                if (e < best)
                {
                    best = e;
                    sndPair[i] = (uint8_t)(a | (b << 4));
                }
            }
    }
}

static void C3_HOT sndLine(void)                        // A line is over.
{
    sndTill(C3_LINE);
    sndAt -= C3_LINE;
    if ((sndHalf = !sndHalf))
        return;
    uint32_t in = sndIn;
    int      dac = (sndAcc + C3_LINE) / (2 * C3_LINE), bit = sndBitAcc;
    if (in - sndOut < SND_RING)
    {
        sndRing[in % SND_RING] = (uint16_t)(sndPair[dac & 63] | ((bit > C3_LINE * 3 / 2 ? 13 : bit > C3_LINE ? 12 : bit > C3_LINE / 2 ? 10 : 0) << 8));
        sndIn = ++in;
    }
    if (!sndGo && in - sndOut >= SND_AHEAD)
        sndGo = true;
    sndAcc = sndBitAcc = 0;
}

// ---------------------------------------------------------------------------
// The PIAs
// ---------------------------------------------------------------------------
static uint8_t C3_HOT c3RowsOf(uint8_t cols)            // The keyboard's rows, low where a key of a low column is.
{
    uint8_t v = 0x7F;
    for (int c = 0; c < 8; c++)
        if (!(cols & (1 << c)))
            v &= (uint8_t)~c3Keys[c];
    return v & (uint8_t)~c3Fire;
}

static uint8_t C3_HOT piaIn(int n, int side)
{
    if (n == 0 && side == 0)
    {
        uint8_t v = c3RowsOf((uint8_t)(pia[0].out[1] | ~pia[0].ddr[1]));
        uint8_t dac = (pia[1].out[0] & pia[1].ddr[0]) >> 2;
        if (dac <= c3Joy[piaC2(&pia[0], 1) ? 1 : 0][piaC2(&pia[0], 0) ? 1 : 0])
            v |= 0x80;
        return v;
    }
    if (n == 1 && side == 1)
        return (uint8_t)(((pia[0].out[1] & pia[0].ddr[1] & 0x40) ? 4 : 0) | 1);
    return 0xFF;
}

static uint8_t C3_HOT piaRead(int n, int r)
{
    t_C3Pia *p = &pia[n];
    int      side = r >> 1;
    uint8_t  v;
    if (r & 1)
        return p->cr[side];
    if (!(p->cr[side] & 4))
        return p->ddr[side];
    v = (uint8_t)((p->out[side] & p->ddr[side]) | (piaIn(n, side) & ~p->ddr[side]));
    p->cr[side] &= 0x3F;
    c3Lines();
    return v;
}

static void C3_HOT piaWrite(int n, int r, uint8_t v)
{
    t_C3Pia *p = &pia[n];
    int      side = r >> 1;
    if (r & 1)
        p->cr[side] = (uint8_t)((p->cr[side] & 0xC0) | (v & 0x3F));
    else if (p->cr[side] & 4)
    {
        p->out[side] = v;
        if (n == 1 && side == 1)
            c3Ff22 = v;
    }
    else
        p->ddr[side] = v;
    if (r & 1)
        c3Lines();
    c3Sound();
}

static void C3_HOT piaEdge(int n, int side, bool up)    // CA1's, CB1's.
{
    if (((pia[n].cr[side] & 2) != 0) == up)
    {
        pia[n].cr[side] |= 0x80;
        c3Lines();
    }
}

// ---------------------------------------------------------------------------
// The GIME's registers
// ---------------------------------------------------------------------------
static void C3_HOT gWrite(int r, uint8_t v)
{
    uint8_t was = gReg[r];
    gReg[r] = v;
    switch (r)
    {
        case 0:
            if ((was ^ v) & 0x4B)
                c3MapAll();
            c3Lines();
            break;
        case 1:
            if ((was ^ v) & 1)
                c3MapAll();
            if ((was ^ v) & 0x20)
                c3TimerSet();
            break;
        case 2: case 3:
            if (r == 2)
                gIrq &= v;                              // What is not enabled any more is not pending.
            else
                gFirq &= v;
            c3Lines();
            if (c3TimEach == 0 && ((was ^ v) & INT_TMR))
                c3Int(INT_TMR);
            break;
        case 4: c3TimerSet(); break;
        case 8:
            if ((was ^ v) & 0x30)
                c3Colours = true;
            break;
        default: break;
    }
}

#define C3_FLOAT        0x1B                            // Nothing there.

#include "NabuCocoDisk.inl"

static uint8_t C3_HOT c3SlowRd(uint16_t a)
{
    if (a < 0xFF00)
        return c3FeRd[a & 0xFF];
    a &= 0xFF;
    if (a < 0x10)
        return piaRead(0, a & 3);
    if (a >= 0xE0)
        return c3Rom[0x7F00 + a];
    if (a >= 0x20 && a < 0x30)
        return piaRead(1, a & 3);
#ifdef C3_FUJI
    if (a >= 0x50 && a < 0x90)
        return a < 0x50 + sizeof(dwCode) ? dwCode[a - 0x50] : a == 0x8E ? dwHas() : a == 0x8F ? dwGet() : C3_FLOAT;
    if ((a == 0x41 || a == 0x42) && !fdHd)              // A Becker port: is there a byte, the byte.
        return a == 0x41 ? (dwHas() ? 2 : 0) : dwGet();
#endif
    if (a >= 0x40 && a < 0x50 && fdOn)
        return fdRead((uint8_t)a);
    if (a == 0x92 || a == 0x93)
    {
        uint8_t v = a == 0x92 ? gIrq : gFirq;
        if (a == 0x92)
            gIrq = 0;
        else
            gFirq = 0;
        c3Lines();
        return v;
    }
    if (a >= 0xA0 && a < 0xB0)
        return (uint8_t)((gMmu[a & 15] & 0x3F) | (C3_FLOAT & 0xC0));
    if (a >= 0xB0 && a < 0xC0)
        return (uint8_t)(gPal[a & 15] | (C3_FLOAT & 0xC0));
    return C3_FLOAT;
}

static void C3_HOT c3SlowWr(uint16_t a, uint8_t v)
{
    if (a < 0xFF00)
    {
        c3FeWr[a & 0xFF] = v;
        return;
    }
    a &= 0xFF;
    if (a < 0x10)
        piaWrite(0, a & 3, v);
    else if (a >= 0x20 && a < 0x30)
        piaWrite(1, a & 3, v);
#ifdef C3_FUJI
    else if (a == 0x8F || (a == 0x42 && !fdHd))
        dwPut(v);
#endif
    else if (a >= 0x40 && a < 0x50 && fdOn)
        fdWrite((uint8_t)a, v);
    else if (a == 0x40)
    {
        if (c3CartRom != NULL && v != c3CartBank)
        {
            c3CartBank = v;
            c3MapAll();
        }
    }
    else if (a < 0x90)
        ;
    else if (a < 0xA0)
        gWrite(a & 15, v);
    else if (a < 0xB0)
    {
        if (gMmu[a & 15] != v)
        {
            gMmu[a & 15] = v;
            c3Map(a & 7);
            if ((a & 7) == 7)
                c3Map(8);
        }
    }
    else if (a < 0xC0)
        gPal[a & 15] = v & 0x3F;
    else if (a < 0xE0)
    {
        uint16_t bit = (uint16_t)(1u << ((a - 0xC0) >> 1)), was = gSam;
        gSam = (a & 1) ? gSam | bit : gSam & (uint16_t)~bit;
        if ((was ^ gSam) & SAM_TY)
            c3MapAll();
        if ((was ^ gSam) & SAM_R1)
        {
            c3MulNext = (gSam & SAM_R1) ? 2 : 4;
            m6809_stop(&cpu9);
        }
    }
}

// ---------------------------------------------------------------------------
// The picture, a line at a time
// ---------------------------------------------------------------------------
static uint8_t gBytes[164];

static void C3_HOT gFetch(uint32_t pos, uint32_t off, int n)    // The row's n bytes; the offset wraps at 256.
{
    uint8_t *to = gBytes;
    while (n > 0)
    {
        uint32_t at = pos + (off & 0xFF);
        int      k = 256 - (int)(off & 0xFF), left = 0x2000 - (int)(at & 0x1FFF);
        if (k > n)
            k = n;
        if (k > left)
            k = left;
        memcpy(to, c3Phys(at), (size_t)k);
        to  += k;
        off += (uint32_t)k;
        n   -= k;
    }
}

// FF22's modes: 256 dots.
static int C3_HOT gOldLine(uint8_t *to)                 // Returns the bytes of a row.
{
    uint8_t m = c3Ff22, css = m & 8;
    int     gm = (m >> 4) & 7;

    if (!(m & 0x80))
    {
        const uint8_t dark = gPal[css ? 14 : 12], light = gPal[css ? 15 : 13];
        gFetch(gPos, 0, 32);
        for (int i = 0; i < 32; i++, to += 8)
        {
            uint8_t c = gBytes[i], bits, on = light, off = dark;
            int     row = gRow % 12;
            if (c & 0x80)                               // Semigraphics: four squares of one colour, on black.
            {
                bits = row < 6 ? c >> 2 : c;
                bits = (uint8_t)(((bits & 2) ? 0xF0 : 0) | ((bits & 1) ? 0x0F : 0));
                on   = gPal[(c >> 4) & 7];
                off  = gPal[8];
            }
            else
            {
                bool inv = (c & 0x40) != 0, low = !inv && (m & 0x10);
                int  g = c & 0x3F;
                bits = low && g < 32 ? (uint8_t)~c3Lores[g + 64][row] : c3Lores[g][row];
                if (inv != ((m & 0x20) != 0))
                    bits = (uint8_t)~bits;
            }
            for (int k = 0; k < 8; k++)
                to[k] = (bits & (0x80 >> k)) ? on : off;
        }
        return 32;
    }
    if (gm == 7)                                        // 256 dots of two colours: on a TV, two different ones side by side are a colour.
    {
        uint8_t c[2] = { gPal[css ? 10 : 8], gPal[css ? 11 : 9] };
        gFetch(gPos, 0, 32);
        gBytes[32] = 0;
        if (c3Rgb || c3Art == 0)
        {
            for (int i = 0; i < 32; i++, to += 8)
                for (int k = 0; k < 8; k++)
                    to[k] = c[(gBytes[i] >> (7 - k)) & 1];
            return 32;
        }
        if (c[0] != artFrom[0] || c[1] != artFrom[1])
        {
            artFrom[0] = c[0];
            artFrom[1] = c[1];
            c3Colours  = true;
        }
        uint8_t  mix[2] = { c3Art == 1 ? C3_BLUE : C3_ORANGE, c3Art == 1 ? C3_ORANGE : C3_BLUE };       // Of 01, of 10.
        unsigned was = 0;
        for (int i = 0; i < 32; i++)
        {
            unsigned v = (unsigned)(gBytes[i] << 1) | (gBytes[i + 1] >> 7);     // Bit 0: the dot after them.
            for (int k = 7; k > 0; k -= 2, to += 2)
            {
                unsigned p = (v >> k) & 3;
                if (p == 0 || p == 3)
                    to[0] = to[1] = c[p & 1];
                else if (p == 1 && ((v >> (k - 1)) & 1))                        // A wide white one begins, or ends: white.
                {
                    to[0] = c[0];
                    to[1] = c[1];
                }
                else if (p == 2 && was)
                {
                    to[0] = c[1];
                    to[1] = c[0];
                }
                else
                    to[0] = to[1] = mix[p >> 1];
                was = p & 1;
            }
        }
        return 32;
    }
    if (gm & 1)                                         // 128 dots of two.
    {
        uint8_t c[2] = { gPal[css ? 10 : 8], gPal[css ? 11 : 9] };
        gFetch(gPos, 0, 16);
        for (int i = 0; i < 16; i++, to += 16)
            for (int k = 0; k < 8; k++)
                to[k * 2] = to[k * 2 + 1] = c[(gBytes[i] >> (7 - k)) & 1];
        return 16;
    }
    int            n = gm == 0 ? 16 : 32, w = gm == 0 ? 4 : 2;
    const uint8_t *c = gPal + (css ? 4 : 0);
    gFetch(gPos, 0, n);
    for (int i = 0; i < n; i++)
        for (int k = 6; k >= 0; k -= 2, to += w)
            memset(to, c[(gBytes[i] >> k) & 3], (size_t)w);
    return n;
}

static int gOldRows(void)                               // Lines a row.
{
    static const uint8_t ff9c[16] = { 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 4, 3, 2, 1, 12 };
    if (!(c3Ff22 & 0x80))
        return (gReg[12] & 15) == 0 ? 12 : ff9c[gReg[12] & 15];
    switch (gSam & 7)
    {
        case 0:  return 12;
        case 2:  return 3;
        case 4: case 3: return 2;
        default: return 1;
    }
}

// 320 dots as 256: of five, one goes that is as the one before it (the middle one if none is): thin lines stay.
static void C3_HOT gSqueeze(uint8_t *to, const uint8_t *from)
{
    for (int i = 0; i < 64; i++, from += 5, to += 4)
    {
        int out = from[2] == from[1] ? 2 : from[3] == from[2] ? 3 : from[1] == from[0] ? 1 : from[4] == from[3] ? 4 : 2, k = 0;
        for (int j = 0; j < 5; j++)
            if (j != out)
                to[k++] = from[j];
    }
}

// Wide text: is it written at the right only? (Each row's two ends are compared with what they were.)
static bool C3_HOT gFollow(int cols, int each, uint32_t off)
{
    static uint32_t was[32][2];
    static bool     right, left;
    int             row = (c3ZoneY >> 3) & 31, n = (cols - 42) * each;
    if (gRow != 0)
        return right;
    if (row == 0)
        left = false;
    for (int s = 0; s < 2; s++)
    {
        uint32_t h = (uint32_t)cols;
        gFetch(gPos, off + (s ? 42u * (uint32_t)each : 0), n);
        for (int i = 0; i < n; i++)
            h = h * 31 + gBytes[i];
        if (h == was[row][s])
            continue;
        was[row][s] = h;
        if (s == 0)
            left = true;
        right = !left;
    }
    return right;
}

static int C3_HOT gTextLine(uint8_t *to, uint8_t border)
{
    static const uint8_t colsOf[4] = { 32, 40, 64, 80 };
    uint8_t res = gReg[9], lpr = gReg[8] & 7;
    bool    attr = (res & 1) != 0;
    int     cols = colsOf[((res >> 3) & 2) | ((res >> 2) & 1)], each = attr ? 2 : 1, first = 0, show = cols, w = 8;
    int     under = lpr == 3 ? 7 : lpr == 4 || lpr == 5 ? 8 : lpr == 6 ? 9 : -1;
    uint32_t off = (gReg[15] & 0x7F) * 2u;

    if (cols > 32 && !(c3Crop && cols == 40))           // Characters of 6 dots: 42 of them.
    {
        w = 6;
        if (cols > 42)
        {
            show  = 42;
            first = c3Pan == 1 ? 0 : cols - 42;
            if (c3Pan == 0 && (gSam & SAM_TY) && !fdHd) // Where BASIC's cursor is.
                first = c3Phys(0x7FE02)[0] >= 40 && c3Phys(0x7FE02)[0] < cols ? cols - 42 : 0;
            else if (c3Pan == 0)
                first = gFollow(cols, each, off) ? cols - 42 : 0;
        }
    }
    int      room = 256, x = (256 - show * w) / 2;
    uint8_t *end = to + room;
    if (x < 0)                                          // 40 of 8 dots: a part.
    {
        first = c3Pan == 1 ? 0 : c3Pan == 2 ? 8 : 4;
        show  = 32;
        x     = 0;
    }
    memset(to, border, (size_t)x);
    to += x;
    gFetch(gPos, off + (uint32_t)(first * each), show * each);
    for (int i = 0; i < show; i++, to += w)
    {
        uint8_t c = gBytes[i * each], a = attr ? gBytes[i * 2 + 1] : 0, fg = gPal[attr ? 8 + ((a >> 3) & 7) : 1], bg = gPal[attr ? a & 7 : 0];
        uint8_t bits = gRow < 8 ? c3Hires[c & 0x7F][gRow] : 0;
        if (attr && (a & 0x80) && gBlink)
            bits = 0;
        else if (attr && (a & 0x40) && gRow == under)
            bits = 0xFF;
        if (w == 6)
            bits = (uint8_t)(bits << 1);
        for (int k = 0; k < w; k++)
            to[k] = (bits & (0x80 >> k)) ? fg : bg;
    }
    if (to < end)
        memset(to, border, (size_t)(end - to));
    return cols * each;
}

static int C3_HOT gNewLine(uint8_t *to, uint8_t border)
{
    static const uint8_t bytesOf[8] = { 16, 20, 32, 40, 64, 80, 128, 160 };
    static uint8_t dots[640];
    uint8_t res = gReg[9];
    int     n, bpp, wide = (res & 4) != 0, full = wide ? 320 : 256, have;

    if (!(gReg[8] & 0x80))
        return gTextLine(to, border);
    n    = bytesOf[(res >> 2) & 7];
    bpp  = (res & 3) == 0 ? 1 : (res & 3) == 1 ? 2 : 4;
    have = n * 8 / bpp;
    gFetch(gPos, (gReg[15] & 0x7F) * 2u, n);
    if (have > 640)                                     // 160 bytes of single dots: no such mode; as with two bits.
    {
        bpp  = 2;
        have = n * 4;
    }
    uint8_t *d = dots;
    if (have <= full)                                   // Each as wide as it is.
    {
        int w = full / have;
        for (int i = 0; i < n; i++)
        {
            uint8_t v = gBytes[i];
            if (bpp == 4 && w == 1)
            {
                *d++ = gPal[v >> 4];
                *d++ = gPal[v & 15];
            }
            else
                for (int k = 8 - bpp; k >= 0; k -= bpp)
                {
                    uint8_t c = gPal[(v >> k) & ((1 << bpp) - 1)];
                    for (int j = 0; j < w; j++)
                        *d++ = c;
                }
        }
    }
    else                                                // Two dots as one: the one that is not as what is left of it.
    {
        uint8_t was = 0xFF;
        for (int i = 0; i < n; i++)
            for (int k = 8 - bpp; k >= bpp; k -= 2 * bpp)
            {
                uint8_t a = gPal[(gBytes[i] >> k) & ((1 << bpp) - 1)], b = gPal[(gBytes[i] >> (k - bpp)) & ((1 << bpp) - 1)];
                *d++ = was = a != was ? a : b;
            }
    }
    if (!wide)
        memcpy(to, dots, 256);
    else if (c3Crop)
        memcpy(to, dots + (c3Pan == 1 ? 0 : c3Pan == 2 ? 64 : 32), 256);
    else
        gSqueeze(to, dots);
    return n;
}

static int gNewRows(void)
{
    static const uint16_t rows[8] = { 1, 1, 2, 8, 9, 10, 11, 0xFFFF };
    return rows[gReg[8] & 7];
}

static void C3_HOT c3Draw(void)                         // The line c3Y, as the registers are now.
{
    static uint8_t none[256];
    int      y = c3Y - 1;
    uint8_t *to = y >= 0 && y < PIC_LINES ? picBuf[y] : none, border;

    if (!gOld)
        border = gReg[10] & 0x3F;
    else if (c3Ff22 & 0x80)
        border = (c3Ff22 & 8) ? 0x3F : 0x12;
    else
        border = (c3Ff22 & 0x40) ? ((c3Ff22 & 8) ? 0x26 : 0x12) : 0;
    if (c3Zone != ZN_BODY)
    {
        gRow = 0;
        memset(to, border, 256);
        c3BorderNow = border;
        return;
    }
    int pitch = gOld ? gOldLine(to) : gNewLine(to, border);
    if (!gOld && (gReg[15] & 0x80))
        pitch = 256;
    if (++gRow >= (gOld ? gOldRows() : gNewRows()))
    {
        gRow  = 0;
        gPos += (uint32_t)pitch;
    }
}

static void c3Shape(int *top, int *body)
{
    *top  = 25;
    *body = 192;
    if (!gOld)
        switch (gReg[9] & 0x60)
        {
            case 0x20: *top = 23; *body = 200; break;
            case 0x40: *top = *body = 0x7FFF;  break;
            case 0x60: *top = 8;  *body = 225; break;
            default: break;
        }
}

static void C3_HOT c3HSync(void)                        // The line is drawn, the next begins.
{
    int top, body;
    if (c3Y == 0)
    {
        c3Zone  = ZN_TOP;
        c3ZoneY = 0;
        gOld    = (gReg[0] & 0x80) != 0;
        gPos    = gOld ? ((gSam >> 3) & 0x7F) * 512u + (((uint32_t)(gReg[14] & 0x3F) << 3) | ((uint32_t)(gReg[13] & 0xE0) << 11))
                       : ((uint32_t)gReg[14] << 3) | ((uint32_t)gReg[13] << 11);
        gRow    = gOld || (gReg[12] & 15) >= gNewRows() ? 0 : gReg[12] & 15;       // Scrolled up by so many lines.
    }
    c3Shape(&top, &body);
    if (c3Zone <= ZN_BOTTOM)
    {
        uint8_t row = gRow;
        c3Draw();
        if (c3Zone == ZN_TOP)
            gRow = row;                                 // (FF9C's, till the first row.)
    }
    c3ZoneY++;
    if (c3Zone < ZN_BLANK && c3Y + 1 >= 249)
        c3Zone = ZN_BLANK;
    else if (c3Zone < ZN_RETRACE && c3Y + 1 >= 243)
        c3Zone = ZN_RETRACE;
    else if (c3Zone == ZN_TOP && c3ZoneY >= top)
    {
        c3Zone    = ZN_BODY;
        c3ZoneY   = 0;
        c3BodyTop = c3Y + 1;
        c3BodyH   = body > 240 ? 225 : body;
    }
    else if (c3Zone == ZN_BODY && c3ZoneY >= body)
    {
        c3Zone = ZN_BOTTOM;
        c3Int(INT_VBORD);
    }
    bool up = c3Y + 1 < 246 || c3Zone == ZN_BLANK;
    c3Fs = up == c3FsUp ? 0 : up ? 1 : -1;
    piaEdge(0, 0, false);
    piaEdge(0, 0, true);
    c3Int(INT_HBORD);
    if (c3CartGo)                                       // Its line is the clock.
    {
        piaEdge(1, 1, false);
        piaEdge(1, 1, true);
        c3Int(INT_CART);
    }
}

// ---------------------------------------------------------------------------
// The line
// ---------------------------------------------------------------------------
static void C3_HOT c3Run(int32_t until)
{
    while (c3T < until)
    {
        int32_t stop = until;
        if (c3TimEach != 0 && c3TimDue < stop)
            stop = c3TimDue;
        if (fdEv != FE_NONE && fdDue < stop)
            stop = fdDue;
        if (stop > c3T)
        {
            c3m6809_run(&cpu9, (stop - c3T + c3Mul - 1) / c3Mul);
            c3T     = c3Time();
            c3Now0  = m6809_now(&cpu9);
            c3Mul   = c3MulNext;
        }
        if (c3TimEach != 0 && c3T >= c3TimDue)
        {
            do
            {
                c3TimDue += c3TimEach;
                gBlink    = !gBlink;
            } while (c3TimDue <= c3T);
            c3Int(INT_TMR);
        }
        if (fdEv != FE_NONE && c3T >= fdDue)
            fdEvent();
    }
}

static void C3_HOT c3Line(void)
{
    c3Run(26);
    c3HSync();
    if (c3Fs != 0)
    {
        c3Run(186);
        c3FsUp = c3Fs > 0;
        piaEdge(0, 1, c3FsUp);
    }
    c3Run(C3_LINE);
    sndLine();
    c3T      -= C3_LINE;
    c3TimDue -= C3_LINE;
    if (fdEv != FE_NONE)
        fdDue -= C3_LINE;
    if (++fdTurn >= 3152)
        fdTurn = 0;
    if (++c3Y >= C3_LINES)
        c3Y = 0;
}

// ---------------------------------------------------------------------------
// The colours
// ---------------------------------------------------------------------------
static uint32_t c3Rgb24(int c)
{
    // The composite picture's, and with FF98's phase bit (gime.cpp's).
    static const uint32_t tv[2][64] = { {
        0x000000, 0x004c00, 0x004300, 0x0a3100, 0x2f1b00, 0x550100, 0x6c0000, 0x770006,
        0x71004b, 0x5c008b, 0x3b00b8, 0x1100ca, 0x001499, 0x002c62, 0x004011, 0x004b00,
        0x2d2d2d, 0x069800, 0x288f00, 0x537d00, 0x786700, 0xa04c00, 0xb63402, 0xc3224c,
        0xbd1693, 0xa814d5, 0x881cfe, 0x5e2cff, 0x105ee9, 0x0076b2, 0x008b60, 0x009618,
        0x747474, 0x41d714, 0x62cf00, 0x8ebd00, 0xb4a700, 0xdd8c01, 0xf5733a, 0xfe6085,
        0xfd53ce, 0xe950ff, 0xc958ff, 0x9e67ff, 0x4e9aff, 0x36b3f7, 0x26c9a3, 0x2bd558,
        0xfdfdfe, 0x88e85a, 0xa1e03f, 0xbed238, 0xd8c342, 0xf1b161, 0xfea08d, 0xfe95bf,
        0xfd8ef1, 0xef8eff, 0xd895ff, 0xb9a1ff, 0x86c4ff, 0x78d4f2, 0x71e2b6, 0xffffff }, {
        0x000000, 0x5a0e5a, 0x4f0c4f, 0x360f40, 0x0d213c, 0x003334, 0x004141, 0x004943,
        0x005409, 0x005600, 0x114c00, 0x263700, 0x392500, 0x491d00, 0x4f0f3e, 0x590e59,
        0x2d2d2d, 0xb11fb7, 0x9932c1, 0x7248c5, 0x4a5bc2, 0x1a6eba, 0x0077a9, 0x008c62,
        0x009619, 0x039700, 0x238f00, 0x467800, 0x9c4e00, 0xb23c00, 0xb92e59, 0xb6209e,
        0x747474, 0xe852ff, 0xcd60ff, 0xa677ff, 0x7d8aff, 0x4d9eff, 0x32b4ed, 0x29c7a2,
        0x2ad459, 0x39d223, 0x50c11a, 0x72a911, 0xcf831e, 0xf47733, 0xff5f85, 0xfe54d1,
        0xfdfdfc, 0xef8fff, 0xd697ff, 0xb8a4ff, 0x9eb3ff, 0x86c6ff, 0x76d4e7, 0x74ddb3,
        0x77e683, 0x80e170, 0x92d56b, 0xacc466, 0xeaac71, 0xffa385, 0xff95c1, 0xffffff } };

    if (c >= 64)                                        // Mixed: blue none of the red, half the green, all the blue; orange the other way.
    {
        uint32_t a = c3Rgb24(artFrom[0]), b = c3Rgb24(artFrom[1]), g = (((a >> 8) & 255) + ((b >> 8) & 255)) / 2;
        return c == C3_BLUE ? (a & 0xFF0000) | (g << 8) | (b & 0xFF) : (b & 0xFF0000) | (g << 8) | (a & 0xFF);
    }
    if (c3Rgb)
        return (uint32_t)((((c >> 4) & 2) | ((c >> 2) & 1)) * 0x550000 | (((c >> 3) & 2) | ((c >> 1) & 1)) * 0x5500 | (((c >> 2) & 2) | (c & 1)) * 0x55);
    uint32_t v = tv[(gReg[8] >> 5) & 1][c];
    if (gReg[8] & 0x10)                                 // Without colour.
        v = (((v >> 16) * 77 + ((v >> 8) & 255) * 150 + (v & 255) * 29) >> 8) * 0x010101;
    return v;
}

static uint16_t c3Rgb12(int c)
{
    uint32_t v = c3Rgb24(c);
    return (uint16_t)(((((v >> 16) & 255) + 8) / 17) << 8 | ((((v >> 8) & 255) + 8) / 17) << 4 | (((v & 255) + 8) / 17));
}

// ---------------------------------------------------------------------------
// The keyboard: what the NABU sends, as keys of the CoCo's
// ---------------------------------------------------------------------------
#define KC_UP           0x80
#define KC_DOWN         0x81
#define KC_LEFT         0x82
#define KC_RIGHT        0x83
#define KC_CLEAR        0x84
#define KC_BREAK        0x85
#define KC_ALT          0x86
#define KC_CTRL         0x87
#define KC_F1           0x88
#define KC_F2           0x89
#define KC_SHIFT        0x8A
#define K_NONE          0xFF

static const uint8_t c3Matrix[56] = {                   // Row (port A) by column (port B).
    '@', 'A', 'B', 'C', 'D', 'E', 'F', 'G',
    'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O',
    'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W',
    'X', 'Y', 'Z', KC_UP, KC_DOWN, KC_LEFT, KC_RIGHT, ' ',
    '0', '1', '2', '3', '4', '5', '6', '7',
    '8', '9', ':', ';', ',', '-', '.', '/',
    '\r', KC_CLEAR, KC_BREAK, KC_ALT, KC_CTRL, KC_F1, KC_F2, KC_SHIFT
};

static uint8_t c3KeyOf(uint8_t c)
{
    for (int i = 0; i < 56; i++)
        if (c3Matrix[i] == c)
            return (uint8_t)i;
    return K_NONE;
}

static bool c3KeyFor(uint8_t b, uint8_t *key, uint8_t *mod)
{
    static const char    shifted[] = "!\"#$%&'()*+<=>?[]\\_";
    static const uint8_t shiftOf[] = { '1', '2', '3', '4', '5', '6', '7', '8', '9', ':', ';', ',', '-', '.', '/', KC_DOWN, KC_RIGHT, KC_CLEAR, KC_UP };
    const char          *p;

    *mod = K_NONE;
    if (b == '\r' || b == '\n')             *key = c3KeyOf('\r');
    else if (b == 0x08 || b == 0x7F)        *key = c3KeyOf(KC_LEFT);
    else if (b == 0x1B)                     *key = c3KeyOf(KC_BREAK);
    else if (b == '^')                      *key = c3KeyOf(KC_UP);
    else if (b == 9)                        *key = c3KeyOf(KC_RIGHT);
    else if (b >= 1 && b <= 26)             { *key = c3KeyOf((uint8_t)('A' + b - 1)); *mod = c3KeyOf(KC_CTRL); }
    else if (b < 0x20 || b >= 0x7F)         return false;
    else if (b >= 'a' && b <= 'z')          *key = c3KeyOf((uint8_t)(b - 32));
    else if (b >= 'A' && b <= 'Z')          { *key = c3KeyOf(b); *mod = c3KeyOf(KC_SHIFT); }
    else if ((p = strchr(shifted, b)) != NULL) { *key = c3KeyOf(shiftOf[p - shifted]); *mod = c3KeyOf(KC_SHIFT); }
    else                                    *key = c3KeyOf(b);
    return *key != K_NONE;
}

static void c3Tap(uint8_t key, uint8_t mod)
{
    kTap[0]   = key;
    kTap[1]   = mod;
    kTapPhase = 1;
    kTapAge   = 0;
}

static const uint8_t c3Special[8] = { KC_RIGHT, KC_LEFT, KC_UP, KC_DOWN, KC_F1, KC_F2, KC_BREAK, '\r' };       // Right left up down >>> <<< NO YES.

static void fdSave(bool all);

static void c3Frame(t_Z80CPU *cpu)
{
    fdTyping();
    fdSave(false);
    if (kTapPhase != 0)
    {
        kTapAge++;
        if (kNext < 0)
            kNext = c3NextKey();
        if (kTapPhase == 1 && kTapAge >= (kNext >= 0 ? 4 : 10))         // Long enough for one that looks between two notes.
        {
            kTapPhase = 2;                              // Up, so that the same key can come again.
            kTapAge   = 0;
        }
        else if (kTapPhase == 2 && kTapAge >= 2)
            kTapPhase = 0;
    }
    while (kTapPhase == 0)
    {
        int b = kNext >= 0 ? kNext : c3NextKey();
        kNext = -1;
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
        {
            kHeld[b - 0xE0][0] = c3KeyOf(c3Special[b - 0xE0]);
            kHeldOn |= (uint8_t)(1 << (b - 0xE0));
        }
        else if (b >= 0xF0 && b < 0xF8)
            kHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xE8)
            kSym = true;
        else if (b == 0xE9)                             // PAUSE: BASIC's, SHIFT @.
            c3Tap(c3KeyOf('@'), c3KeyOf(KC_SHIFT));
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            fdSave(true);
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && kSym)
        {
            static const uint8_t sym[5] = { KC_F1, KC_F2, KC_ALT, KC_CTRL, KC_CLEAR };
            kSym = false;
            if (b >= '1' && b <= '5')
                c3Tap(c3KeyOf(sym[b - '1']), K_NONE);
            else if (b == '6')                          // Small letters, or not.
                c3Tap(c3KeyOf('0'), c3KeyOf(KC_SHIFT));
            else if (b == '9')
                c3Crop = !c3Crop;
            else if (b == '0')
                c3Pan = (uint8_t)((c3Pan + 1) % 3);
        }
        else if (b < 0x80)
        {
            uint8_t key, mod;
            if (c3KeyFor((uint8_t)b, &key, &mod))
                c3Tap(key, mod);
        }
    }
    memset(c3Keys, 0, sizeof(c3Keys));
    for (int i = 0; i < 8; i++)
        if ((kHeldOn & (1 << i)) && kHeld[i][0] != K_NONE)
            c3Keys[kHeld[i][0] & 7] |= (uint8_t)(1 << (kHeld[i][0] >> 3));
    if (kTapPhase == 1)
        for (int k = 0; k < 2; k++)
            if (kTap[k] != K_NONE)
                c3Keys[kTap[k] & 7] |= (uint8_t)(1 << (kTap[k] >> 3));

    uint8_t pad[2] = { NabuConsole_NesPad(0), NabuConsole_NesPad(1) };
    c3Fire   = 0;
    c3JoyTwo = c3JoyTwo || pad[1] != 0;
    for (int n = 0; n < 2; n++)                         // The right one (a game's first, mostly), the left one.
    {
        uint8_t p = c3JoyAs == 0 && !c3JoyTwo ? pad[0] : pad[n ^ (c3JoyAs == 2 ? 1 : 0)];
        for (int k = 0; k < 2; k++)
        {
            int d = ((p & (k ? 0x20 : 0x80)) ? 1 : 0) - ((p & (k ? 0x10 : 0x40)) ? 1 : 0);
            if (c3JoySlow)
            {
                int v = c3JoyAt[n][k] + d * 24;
                c3JoyAt[n][k] = (int16_t)(v < 0 ? 0 : v > 1023 ? 1023 : v);
            }
            else
                c3JoyAt[n][k] = d < 0 ? 0 : d > 0 ? 1023 : 512;
            c3Joy[n][k] = (uint8_t)(c3JoyAt[n][k] >> 4);
        }
        if (p & 1)
            c3Fire |= n ? 2 : 1;
        if (p & 2)
            c3Fire |= n ? 8 : 4;
    }
    uint8_t rows = c3RowsOf((uint8_t)(pia[0].out[1] | ~pia[0].ddr[1]));
    if (rows != 0x7F && c3KeyWas == 0x7F)
        c3Int(INT_KEY);
    c3KeyWas = rows;
}

// ---------------------------------------------------------------------------
// Its power
// ---------------------------------------------------------------------------
static void c3Power(void)
{
    for (int i = 0; i < C3_FAST; i++)                   // As RAM comes up: BASIC then sees that it is not a reset.
        c3Ram[i] = (i & 0x100) ? 0xFF : 0;
    for (uint32_t i = 0; i < C3_SLOW; i += 4)
        *(uint32_t *)(void *)(c3Low + i) = (i & 0x100) ? 0xFFFFFFFFu : 0;
    memset(c3Dummy, 0xFF, 0x2000);
    memset(gReg, 0, sizeof(gReg));
    memset(gPal, 0, sizeof(gPal));
    memset(pia, 0, sizeof(pia));
    for (int i = 0; i < 8; i++)
        gMmu[i] = gMmu[i + 8] = (uint8_t)(56 + i);
    gSam   = 0;
    gIrq   = gFirq = 0;
    gBlink = gOld = false;
    c3Ff22 = 0;
    c3CartBank = 0;
    fdPower();
    fdType();
#ifdef C3_FUJI
    dwReset();
#endif
    c3Mul  = c3MulNext = 4;
    c3T    = 0;
    c3TimEach = 0;
    c3Y    = 0;
    c3Zone = ZN_TOP;
    c3Fs   = 0;
    c3FsUp = true;
    c3KeyWas = 0x7F;
    for (int i = 0; i < 4; i++)
        c3JoyAt[i >> 1][i & 1] = 512;
    kTapPhase = kHeldOn = 0;
    sndDac = sndBit = 0;
    sndAcc = sndBitAcc = sndAt = 0;
    c3MapAll();
    memset(&cpu9, 0, sizeof(cpu9));
    c3Hd = c3Cpu == 2 || (c3Cpu == 0 && fdHd && hdVol == HD_OS9);
    c3m6809_reset(&cpu9);
    c3Now0 = m6809_now(&cpu9);
    c3Colours = true;
}

// ---------------------------------------------------------------------------
// The file: a cartridge, or a zip with one (unpacked after it). NULL, or why not.
// ---------------------------------------------------------------------------
static bool c3Ends(const char *name, int len, const char *ext)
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
static bool c3IsCart(const char *name, int len) { return c3Ends(name, len, ".ccc") || c3Ends(name, len, ".rom"); }
static bool c3IsDisk(const char *name, int len) { return c3Ends(name, len, ".dsk") || c3Ends(name, len, ".vdk") || c3Ends(name, len, ".jvc"); }

static const char *c3Open(uint8_t *file, uint32_t size, uint32_t room, const char *name)
{
    uint8_t *d = file;
    uint32_t n = size, to = 0x2000;
    bool     disk = c3IsDisk(name, (int)strlen(name));

    c3CartRom = NULL;
    c3CartGo  = false;
    fdOn      = false;
    fdImg     = NULL;
    fdHd      = false;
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
            bool is = c3IsDisk((const char *)dir + 46, len);
            disk = disk || is;
            n = zip32(dir + 24);
            if ((is || c3IsCart((const char *)dir + 46, len)) && from + 30 <= size && n <= 0x100000 && at + 0x100000 <= room)
            {
                from += 30u + (file[from + 26] | (file[from + 27] << 8)) + (file[from + 28] | (file[from + 29] << 8));
                if (from <= size && pk <= size - from && ((how == 0 && pk == n) || how == 8))
                {
                    if (how == 0)
                        memcpy(file + at, file + from, n);
                    if (how == 0 || zipInflate(file + from, pk, file + at, n))
                    {
                        d    = file + at;
                        disk = is;
                    }
                }
            }
            dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
        }
    }
    else if (!disk && !c3IsCart(name, (int)strlen(name)))
        d = NULL;
    if (d == NULL)
        return disk ? "Cannot unpack the disk in:" : "Not a CoCo cartridge or disk:";
    if (disk)
    {
        if (n > 0x100000 - 0x8000 || (uint32_t)(d - file) + 0x100000 > room || !fdInsert(d, n))
            return "Not a CoCo disk:";
        fdChoose();
        C3_LOG("CoCo 3 disk: %u bytes, %d tracks, %d sides, program %d", (unsigned)n, fdTracks, fdSides, c3Prog);
        return NULL;
    }
    if (n < 256 || n > 0x100000 || (uint32_t)(d - file) + 0x100000 > room)
        return "Not a CoCo cartridge:";
    while (to < n)
        to <<= 1;
    if (n < 0x1000 && n > 0x800)
        n = 0x1000;
    uint32_t one = 0x800;                               // A small one is there more than once.
    while (one < n)
        one <<= 1;
    memset(d + n, 0xFF, one - n);
    for (uint32_t i = one; i < to; i++)
        d[i] = d[i - one];
    c3CartRom  = d;
    c3CartSize = to;
    c3CartGo   = !(d[0] == 'D' && d[1] == 'K');
    fdOn       = !c3CartGo;                     // A disk ROM: BASIC itself starts it.
    C3_LOG("CoCo 3 cartridge: %u bytes%s", (unsigned)n, c3CartGo ? "" : ", a disk ROM");
    return NULL;
}

// The disk's controller, with its ROM (8K).
static void c3DiskRom(const uint8_t *rom)
{
    c3CartRom  = rom;
    c3CartSize = 0x2000;
    c3CartGo   = false;
    fdOn       = true;
}

#ifdef C3_BARE
static void fdSave(bool all) { (void)all; }
#else
// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
static int sndTimer = -1;

static void C3_HOT sndTick(void *ctx)                   // In the timer's interrupt.
{
    static uint16_t was = 0xFFFF;
    static uint8_t  skip;
    (void)ctx;
    if (!sndGo)
        return;
    uint32_t at = sndOut, left = sndIn - at;
    if (left == 0)
    {
        sndGo = false;                                  // The level stays; some ahead again first.
        return;
    }
    uint16_t v = sndRing[at % SND_RING];
    if (left < SND_AHEAD / 2 && (++skip & 15) == 0)     // Little left: one in 16 lasts twice as long.
        ;
    else
        sndOut = at + (left > SND_AHEAD * 2 && (++skip & 15) == 0 ? 2 : 1);
    for (int n = 0; n < 3; n++)
        if (((v ^ was) >> (n * 4)) & 15)
        {
            napp->out(NABU_IO_PSG_ADDR, (uint8_t)(8 + n));      // (An interrupt's register is its own: NabuNative.c.)
            napp->out(NABU_IO_PSG_DATA, (uint8_t)((v >> (n * 4)) & 15));
        }
    was = v;
}

static void sndStart(t_Z80CPU *cpu)
{
    sndTable();
    sndIn = sndOut = 0;
    sndGo = false;
    for (int n = 0; n < 3; n++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + n), 0);
    NabuConsole_Psg(cpu, 7, 0x40 | 0x3F);               // No tone, no noise: the volume is the level.
    if (sndTimer < 0 && NAPP_HAS(napp, timerStart))
        sndTimer = napp->timerStart(SND_HZ, sndTick, NULL);
}

static void c3Paint(void)
{
    c3Colours = false;
    for (int i = 0; i < PIC_COLOURS; i++)
        picRgb[i] = c3Rgb12(i);
    picRgbNew = true;
}

#ifndef NABU_HOST
static struct { uint32_t n, us, max, frames, at; } c3Prof;
#endif

void C3_HOT NabuC3_Line(t_Z80CPU *cpu)
{
    if (!c3On || !picStep(cpu))
        return;
    PIC_LINE(cpu);
#ifndef NABU_HOST
    uint32_t t0 = (uint32_t)time_us_64();
#endif
    c3Line();
    if (picY == 261)                                    // Its 263 lines in the NABU's 262.
        while (c3Y != 0)
            c3Line();
#ifndef NABU_HOST
    uint32_t us = (uint32_t)time_us_64() - t0;
    c3Prof.us += us;
    c3Prof.max = us > c3Prof.max ? us : c3Prof.max;
#endif
    if (picY == 240)
    {
        picBorder = c3BorderNow;
        if (c3Colours)
            c3Paint();
#ifdef PIC_TMS
        picTmsTop = c3BodyTop - 1;                      // A TMS9918A's 192 lines.
        picTmsH   = c3BodyH;
#endif
        c3Frames++;
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_C3Frame();
#else
        if (++c3Prof.frames == 600)
        {
            uint32_t now = (uint32_t)time_us_64();
            C3_LOG("CoCo 3: 600 frames in %u ms, %u%% of it the machine, a line %u us at most, %s, sound %u ahead\r\n", (unsigned)((now - c3Prof.at) / 1000),
                   (unsigned)(c3Prof.us / ((now - c3Prof.at) / 100 + 1)), (unsigned)c3Prof.max, c3Mul == 2 ? "1.79 MHz" : "0.89 MHz", (unsigned)(sndIn - sndOut));
            memset(&c3Prof, 0, sizeof(c3Prof));
            c3Prof.at = now;
        }
#endif
    }
    if (picY == 0)
    {
        if (c3Y > 1)                                    // (After a menu or a reset: in step again.)
            while (c3Y != 1)
                c3Line();
        c3Frame(cpu);
    }
}

#ifndef NABU_HOST
void C3_HOT NabuC3_Run(t_Z80CPU *cpu)
{
    NabuC3_Line(cpu);
    picPace();
}
#endif

// The ROM: in startDir's plugins/coco3, coco3.rom or MAME's coco3.zip. NULL, or what is missing.
static bool c3RomFile(uint8_t *rom, uint8_t *scratch, const char *startDir, const char *raw, const char *zip, uint32_t crc, uint32_t size)
{
    char file[MAX_IC_FILENAME_LEN + 48];
    for (int i = 0; i < 2; i++)
    {
        uint8_t *p = i ? scratch : rom;
        snprintf(file, sizeof(file), "%s%splugins/coco3/%s", startDir != NULL ? startDir : "", startDir != NULL && startDir[0] != '\0' ? "/" : "", i ? zip : raw);
        int n = ESP_readFile(file, NULL, NULL, NULL, &p, i ? 0x100000 : (int)size, false, 0);
        if (i == 0 && n == (int)size)
            return true;
        if (i == 1 && n > 0 && n < 0x100000 && zipRead(scratch, (uint32_t)n, raw, crc, rom, size))
            return true;
    }
    return false;
}
static const char *NabuC3_DiskRom(uint8_t *rom, uint8_t *scratch, const char *startDir)
{
    if (!c3RomFile(rom, scratch, startDir, "disk11.rom", "coco_fdc_v11.zip", 0x0B9C5415u, 0x2000))
        return "Disks need Disk BASIC's ROM, disk11.rom";
#ifdef C3_FUJI
    static const uint8_t was[4] = { 0x81, 0x22, 0x10, 0x26 };
    if (memcmp(rom + 0xA3E, was, 4) == 0)
        rom[0xA3E] = 0x7E, rom[0xA3F] = 0xFF, rom[0xA40] = 0x76;
#endif
    c3DiskRom(rom);
    return NULL;
}
static const char *NabuC3_Roms(uint8_t *rom, uint8_t *scratch, const char *startDir)
{
    if (c3RomFile(rom, scratch, startDir, "coco3.rom", "coco3.zip", 0xB4C88D6Cu, C3_ROM))
        return NULL;
    return "Needs the CoCo 3's ROM, coco3.rom";
}

// What was written, to the disk's file: a while after the last of it, a track a frame. A zip's goes to a file beside it, .sav, the whole disk first.
static char            fdPath[MAX_IC_FILENAME_LEN + 8];
static bool            fdWhole;

static bool hdIo(bool write, uint32_t at, uint8_t *p, uint32_t len)
{
    if (write)
        return NAPP_HAS(napp, sdWriteAt) && napp->sdWriteAt(fdPath, at, p, len);
    return napp->sdRead(fdPath, at, p, len) == (int)len;
}

static void fdSave(bool all)
{
    if (!fdUnsaved || fdPath[0] == 0)
        return;
    if (fdHd)
    {
        if (fdQuiet < 255) fdQuiet++;
        if (hdAge < 255)   hdAge++;
        if (all || fdQuiet >= 30 || hdAge >= 180)
        {
            fdUnsaved = hdFlush(all);
            if (!fdUnsaved)
                hdAge = 0;
        }
        return;
    }
    if (fdQuiet < 255)
        fdQuiet++;
    if (!all && fdQuiet < 30)
        return;
    bool ok = true;
    if (fdWhole)
    {
        ok      = napp->sdWrite(fdPath, fdImg - fdHead, fdHead + fdSize);
        fdWhole = false;
        memset(fdDirty, 0, sizeof(fdDirty));
        C3_LOG("CoCo 3 disk: all of it to %s: %s", fdPath, ok ? "ok" : "failed");
    }
    fdUnsaved = false;
    for (int t = 0; t < FD_TRACKS * 2; t++)
        if (fdDirty[t >> 3] & (1 << (t & 7)))
        {
            if (fdUnsaved && !all)
                return;                                 // The next one in the next frame.
            uint32_t one = fdSpt * 256u;
            fdDirty[t >> 3] &= (uint8_t)~(1 << (t & 7));
            ok = NAPP_HAS(napp, sdWriteAt) && napp->sdWriteAt(fdPath, fdHead + (uint32_t)t * one, fdImg + (uint32_t)t * one, one);
            C3_LOG("CoCo 3 disk: track %d saved: %s", t, ok ? "ok" : "failed");
            fdUnsaved = true;
        }
    fdUnsaved = false;
}

// The disk came from this file (size bytes of it): where it is saved. A zip's .sav is read, if there is one.
static void NabuC3_DiskFile(const char *file, uint32_t size)
{
    uint32_t len = fdHead + fdSize;
    int      n   = snprintf(fdPath, sizeof(fdPath), "%s", file);
    fdWhole = false;
    if (c3Ends(file, (int)strlen(file), ".zip"))
    {
        bool dir = false;
        uint32_t have = 0;
        strcpy(fdPath + n - 4, ".sav");
        fdWhole = !(napp->sdSize(fdPath, &have, &dir) && !dir && have == len && napp->sdRead(fdPath, 0, fdImg - fdHead, len) == (int)len);
        C3_LOG("CoCo 3 disk: %s", fdWhole ? "as in the zip" : "as saved in its .sav");
        if (!fdWhole)
            fdChoose();
    }
    else
        fdWhole = size != len;
}

static void NabuC3_NoFile(void)                         // It came from the network: what it writes is kept in memory only.
{
    fdPath[0] = 0;
    fdUnsaved = fdWhole = false;
    memset(fdDirty, 0, sizeof(fdDirty));
}

// A hard disk's image: too big to be read whole. NULL, or why not. *hard false: it is no such file.
static const char *NabuC3_HardDisk(const char *file, uint8_t *pool, uint32_t room, bool *hard)
{
    uint32_t size = 0;
    bool     dir = false;
    int      len = (int)strlen(file), n = len;
    *hard = (c3Ends(file, len, ".vhd") || c3IsDisk(file, len)) && napp->sdSize(file, &size, &dir) && !dir && size > 0x100000 - 0x8000;
    if (!*hard)
        return c3Ends(file, len, ".vhd") ? "Not a CoCo hard disk:" : NULL;
    if (HD_BLOCKS * HD_BLOCK + HD_TABLES > room)
        return "Not enough memory for";
    snprintf(fdPath, sizeof(fdPath), "%s", file);
    if (!hdOpen(pool, size))
        return "Not a CoCo hard disk:";
    while (n > 0 && file[n - 1] != '/')
        n--;
    memset(hdName, ' ', sizeof(hdName));
    for (int i = 0; i < 8 && file[n + i] != 0 && file[n + i] != '.'; i++)
        hdName[i] = (uint8_t)(file[n + i] >= 'a' && file[n + i] <= 'z' ? file[n + i] - 32 : file[n + i]);
    memcpy(hdName + 8, "VHD", 3);
    fdHd = true;
    hdPart(hdVol);
    C3_LOG("CoCo 3 hard disk: %u sectors, OS-9's %u, %d floppies", (unsigned)hdSecs, (unsigned)hdOs9, hdFloppies);
    return NULL;
}

static void NabuC3_Start(t_Z80CPU *cpu)
{
    c3Frames = 0;
    memset(picBuf, 0, sizeof(picBuf));
    memset(picRgb, 0, sizeof(picRgb));
    c3Power();
    c3Paint();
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
    c3On       = true;
    f18Restore = true;
}
#endif
