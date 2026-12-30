// NabuStudio2.c - the RCA Studio II (1977) for the NABU picoZ80 (studio2.c: its plugin).
//   The 1802 at 1.76 MHz (NabuCdp1802.inl), 512 bytes of RAM; the CDP1861: 64 dots of 128 lines, which the processor fetches from the
//   memory for it by DMA; two keypads of ten keys, a beeper.
//   Cartridges: .st2 (blocks of 256 bytes, each with its page) and plain ones to 1K, and FujiNet's, which draw the picture themselves:
//   what they do then is the FujiNet cartridge's own code, not changed (cart/, from fujinet-firmware, GNU General Public License v3.0).
//   What the console does is from MAME's src/mame/rca/studio2.cpp, src/devices/video/cdp1861.cpp and src/devices/cpu/cosmac
//   (BSD-3-Clause; Curt Coder, Manfred Schneider, Robbbert).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp_fw.h"

#define PIC_COLOURS     2
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuZip.inl"

#if defined(__arm__)
#define S2_FAST         __attribute__((section(".time_critical.studio2")))
#else
#define S2_FAST
#endif
#define BOX_HOT         S2_FAST
#include "../napp_box.inl"

// The cartridge's own code.
#include "cart/fuji_crc.h"
#define fuji_crc32(c, p, n) ((void)(c), boxCrc(p, n))
#include "cart/s2_cart.h"
#include "cart/s2_font.c"
#pragma GCC push_options
#pragma GCC optimize ("O2")
#include "cart/s2map.c"
#include "cart/s2_text.c"
#pragma GCC pop_options

#define S2_ALL          262                             // Lines of 14 machine cycles.
#define S2_WIDE         14
#define S2_TOP          80                              // The first line that is seen, of 128.
#define S2_AHEAD        60                              // The machine's line is so far before the picture's: a line is there when it is shown.

static uint8_t        s2Bios[0x800], s2Ram[0x200];
static s2map_plan_t   s2Plan;                           // Which pages are the cartridge's.
static s2_view_t      s2View;
static s2_bus_t       s2Bus;
static s2_copy_t      s2Copy;
static s2_text_t      s2Text;
static uint8_t        s2Sel;                            // The mailbox's register.
static uint8_t        s2Latch;                          // The key that is looked at.
static uint16_t       inKeys[2];                        // Pressed is 1, by its number.
static bool           s2On, s2Shown;                    // The 1861's picture is on.
static bool           s2Asks;                           // It was at the interrupt's line.
static int            s2LineNo;
static uint32_t       s2Base, s2Frames;                 // The machine cycle at which the picture started.
static uint64_t       s2Past;                           // The machine cycles before those of c18.at.
static uint8_t        vRow[S2_LINES][S2_WIDE];

// ---------------------------------------------------------------------------
// The memory
// ---------------------------------------------------------------------------
static void S2_FAST s2Event(uint16_t a)                 // A read that tells the cartridge something.
{
    uint8_t v = (uint8_t)a;
    if (a >= FN_TEXT_BASE)
    {
        s2_text_event(&s2Text, a);
        return;
    }
    switch ((a - FN_ARENA_BASE) & FN_H_PAGE_MASK)
    {
    case FN_H_REGSEL:
        if (v < 0x80)
            s2Sel = v;
        break;
    case FN_H_REGDATA:
        if (s2map_copy_reg(&s2Copy, &s2View, s2Sel, v))
            s2Mail[FN_R_COPYDONE] = s2Copy.done;
        else if (s2Sel < FN_REG_PLATFORM)
            mbReg(s2Sel, v);
        break;
    case FN_H_DATA: mbTx(v); break;
    }
}

static uint32_t c18At(void);
static uint32_t s2Now(void) { return (uint32_t)((s2Past + c18At()) * 50 / 11); }  // In us: 1.76 MHz, 8 clocks.

static uint8_t S2_FAST s2Get(uint16_t a)
{
    uint8_t type = s2View.type[a >> 8];
    if (type == S2PG_ROM)
        return s2View.page[a >> 8][a & 0xFF];
    if (type != S2PG_NONE)
    {
        uint8_t v = 0xFF;
        if (s2_bus_read(&s2Bus, &s2View, a, s2Now(), &v) & S2_HOT_EV)
            s2Event(a);
        return v;
    }
    if (a < 0x400)
        return s2Bios[a];
    return a >= 0x800 && !(a & 0x200) ? s2Ram[a & 0x1FF] : 0xFF;
}
static inline void S2_FAST s2Put(uint16_t a, uint8_t v) // A cartridge does not see that it is written.
{
    if (a >= 0x800 && !(a & 0x200))
        s2Ram[a & 0x1FF] = v;
}

static inline int S2_FAST s2Cycle(uint32_t at)          // Of the picture.
{
    int c = (int)(at - s2Base);
    return c >= S2_ALL * S2_WIDE ? c - S2_ALL * S2_WIDE : c;
}
static bool S2_FAST s2Dma(uint32_t at)                  // Eight cycles of each line, asked for at the end of the one before.
{
    int c = s2Cycle(at - 1), line = c / S2_WIDE, x = c % S2_WIDE;
    return s2Shown && line >= S2_TOP && line < S2_TOP + (int)S2_LINES && x >= 2 && x < 10;
}
static bool S2_FAST s2Int(uint32_t at)                  // The two lines before the picture.
{
    int line = s2Cycle(at - 1) / S2_WIDE;
    return s2Asks && line >= S2_TOP - 2 && line < S2_TOP;
}
static void S2_FAST s2Fetched(uint32_t at, uint8_t v)
{
    int c = s2Cycle(at), line = c / S2_WIDE - S2_TOP;
    if (line >= 0 && line < (int)S2_LINES)
        vRow[line][c % S2_WIDE] = v;
}
static bool S2_FAST s2Flag(int n, uint32_t at)          // EF1: the 4 lines before the picture and its last 4. EF3, EF4: a key.
{
    if (n == 0)
    {
        int line = s2Cycle(at) / S2_WIDE;
        return (line >= S2_TOP - 4 && line < S2_TOP) || (line >= S2_TOP + (int)S2_LINES - 4 && line < S2_TOP + (int)S2_LINES);
    }
    return n >= 2 && (inKeys[n - 2] >> s2Latch & 1);
}
static uint8_t S2_FAST s2In(int port)
{
    if (port == 1)
        s2Shown = true;
    return 0xFF;
}

#define CGET(a)         s2Get(a)
#define CPUT(a, v)      s2Put(a, v)
#define CIN(p)          s2In(p)
#define COUT(p, v)      do { if ((p) == 2) s2Latch = (v) & 15; } while (0)
#define CEF(n)          s2Flag(n, c18.at)
#define CQ(v)           ((void)(v))
#define CDMA(v)         s2Fetched(c18.at, v)
#define CWANT_DMA(c)    s2Dma(c)
#define CWANT_INT(c)    s2Int(c)
#define C_HOT           S2_FAST
#include "NabuCdp1802.inl"
static uint32_t c18At(void) { return c18.at; }

// ---------------------------------------------------------------------------
// The picture: as on a TV, a dot is three of the NABU's wide and a line high; or a third larger, of all that the NABU has.
// ---------------------------------------------------------------------------
static uint8_t        vLarge;

static void S2_FAST vDraw(uint8_t *to, int y)
{
    int line = vLarge ? (y - 24) * 2 / 3 : y - 56, wide = vLarge ? 4 : 3;
    memset(to, 0, 256);
    if (y < 24 || line < 0 || line >= (int)S2_LINES || !s2Shown)
        return;
    if (!vLarge)
        to += 32;
    const uint8_t *from = &vRow[line][3];               // The BIOS starts so that the first is fetched in the cycle 3.
    for (int i = 0; i < 8; i++)
        for (uint32_t v = from[i], b = 0x80; b != 0; b >>= 1, to += wide)
            if (v & b)
            {
                to[0] = to[1] = to[2] = 1;
                if (wide == 4)
                    to[3] = 1;
            }
}

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static uint8_t        kLeft[2][10];                     // Pictures that a key stays down.
static uint8_t        kFire;
static uint8_t        inFire = 5;                       // The button's key.
static uint8_t        inHand;                           // Player 1 has: 0 both, till a second joystick is used; 1 the left pad, 2 the right.
static bool           inTwo;
static bool           s2Clear;                          // The key CLEAR.

static void s2Tap(int pad, int key) { kLeft[pad][key] = 7; }

static void s2Key(int b)
{
    static const char right[] = "pqwertyuio";           // The right pad: P is its 0, Q its 1.
    if (b >= 'A' && b <= 'Z')
        b += 32;
    const char *p = b != 0 ? strchr(right, b) : NULL;
    if (b >= '0' && b <= '9')
    {
        s2Tap(0, b - '0');
        if (inHand == 0 && !inTwo)
            s2Tap(1, b - '0');
    }
    else if (p != NULL)
        s2Tap(1, (int)(p - right));
    else if (b == ' ')
        kFire = 7;
    else if (b == 0x84)                                 // A joystick's button 2.
        s2Tap(inHand == 2, 0);
    else if (b == 0x7F || b == 8)
        s2Clear = true;
}
static uint16_t s2Hand(uint8_t s)                       // The keys that the way of a stick is.
{
    return (uint16_t)((s & NFW_UP ? 1 << 2 : 0) | (s & NFW_DOWN ? 1 << 8 : 0) | (s & NFW_LEFT ? 1 << 4 : 0) | (s & NFW_RIGHT ? 1 << 6 : 0) |
                      (s & NFW_BTN_L ? 1 << inFire : 0));
}
static void s2Reset(void);
static void s2Controls(t_Z80CPU *cpu)
{
    if (!boxControls(cpu, s2Key))
        return;
    uint16_t one = s2Hand(boxPad[0]), two = s2Hand(boxPad[1]);
    if (boxHeld & 0x80)
        one |= (uint16_t)(1 << inFire);
    if (kFire > 0)
    {
        kFire--;
        one |= (uint16_t)(1 << inFire);
    }
    if (two != 0)
        inTwo = true;
    inKeys[0] = inHand == 2 ? two : one;
    inKeys[1] = inHand == 1 || (inHand == 0 && inTwo) ? two : one;
    for (int i = 0; i < 20; i++)
        if (kLeft[i / 10][i % 10] > 0)
        {
            kLeft[i / 10][i % 10]--;
            inKeys[i / 10] |= (uint16_t)(1 << i % 10);
        }
    if (s2Clear)
        s2Reset();
}

// ---------------------------------------------------------------------------
static void s2Reset(void)                               // CLEAR: the processor and the 1861; the RAM stays.
{
    s2Clear = s2Shown = s2Asks = false;
    s2map_bank(&s2View, 0);
    s2_bus_reset(&s2Bus);
    c18Reset();
}

static void s2Power(void)
{
    memset(s2Ram, 0, sizeof(s2Ram));
    memset(vRow, 0, sizeof(vRow));
    memset(kLeft, 0, sizeof(kLeft));
    memset(boxHas, 0xFF, sizeof(boxHas));
    memset(&c18, 0, sizeof(c18));
    boxOut   = boxIn;
    kFire    = 0;
    s2Base   = s2Frames = 0;
    s2LineNo = 0;
    s2Past   = 0;
    s2Latch  = s2Sel = 0;
    memset(&s2Copy, 0, sizeof(s2Copy));
    if (mbOn)
    {
        memset(s2Mail, 0, FN_H_REGSEL);
        memset(s2Mail + FN_H_REGSEL, 0xFF, FN_ARENA_SIZE - FN_H_REGSEL);
        mbStart();
        s2Mail[FN_R_MODE] = FN_MODE_APP;
        s2Mail[FN_R_LINK] = 1;
        s2_text_init(&s2Text, s2Mail + FN_R_DATA);
    }
    s2Reset();
}

// A cartridge of n bytes in d, with room for S2MAP_BUF_MAX; 0: none, the games in the console. Else what is wrong.
static const char *s2Cart(uint8_t *d, uint32_t n)
{
    mbOn = false;
    memset(&s2View, 0, sizeof(s2View));
    if (n == 0)
    {
        for (int i = 4; i < 8; i++)
            s2View.type[i] = S2PG_ROM, s2View.page[i] = s2Bios + i * 256;
        return NULL;
    }
    if (n > S2MAP_IMAGE_MAX || s2map_plan(d, n, false, &s2Plan) != S2MAP_OK)
        return "Not a Studio II cartridge:";
    s2map_layout(d, &s2Plan);
    mbOn = s2Plan.claim;
    s2map_view_init(&s2View, d, &s2Plan, s2Mail, &s2Text.disp, mbOn);
    debugf("Studio II: cartridge %u bytes, crc %08x, %u blocks%s", (unsigned)n, (unsigned)s2Plan.crc, s2Plan.blocks, mbOn ? ", a FujiNet program" : "");
    return NULL;
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_S2Frame(void);
static const uint16_t s2Rgb[PIC_COLOURS] = { 0x000, 0xFFF };
static void s2Redraw(t_Z80CPU *cpu) { picRedraw(cpu); } // After the menu.

static void S2_FAST s2Step(void)                        // A line of the machine's.
{
    int line = s2LineNo;
    if (line == S2_TOP - 2)
        s2Asks = s2Shown;
    if (line >= S2_TOP && line < S2_TOP + (int)S2_LINES)
        memset(vRow[line - S2_TOP], 0, S2_WIDE);
    c18Run(s2Base + (uint32_t)(line + 1) * S2_WIDE);
    boxMade++;
    boxPeriod(0, 373);                                  // 300 times a second.
    boxPut(7, 0x40 | 0x3E);
    boxPut(8, c18.q ? 13 : 0);
    if (++s2LineNo < S2_ALL)
        return;
    s2LineNo = 0;
    s2Base  += S2_ALL * S2_WIDE;
    s2Frames++;
    if (s2Base > 0x40000000u)                           // (Each two hours.)
    {
        s2Past += s2Base;
        c18.at -= s2Base;
        s2Base  = 0;
    }
    if (mbOn)
    {
        s2Mail[FN_R_FRAMES] = s2Bus.frames;
        s2_text_tick(&s2Text, s2Now() / 1000);
        s2_text_compose(&s2Text);
    }
}

void S2_FAST NabuS2_Line(t_Z80CPU *cpu)
{
    if (!s2On || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    int want = (picY + S2_AHEAD) % S2_ALL;              // Its line goes with the picture's: a short frame of the NABU's runs those
    while (s2LineNo != want)                            // that it misses at once.
        s2Step();
    if (picY < PIC_LINES)
        vDraw(picBuf[picY], picY);
    if (picY == 240)
    {
#ifdef PIC_TMS
        picTmsTop = 24;
        picTmsH   = 192;
#endif
        picBorder = 0;
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_S2Frame();
#endif
    }
    if (picY == 0)
        s2Controls(cpu);
}

#ifndef NABU_HOST
void S2_FAST NabuS2_Run(t_Z80CPU *cpu)
{
    NabuS2_Line(cpu);
    picPace();
}
#endif

static void NabuS2_Start(t_Z80CPU *cpu)
{
    s2Power();
    boxPicture(cpu, s2Rgb);
    boxSoundStart(cpu);
    s2On = true;
}
