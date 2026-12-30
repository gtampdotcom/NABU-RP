// NabuChf.c - the Fairchild Channel F (1976), and the Channel F II, for the NABU picoZ80 (channelf.c: its plugin).
//   The F8 at 1.79 MHz (NabuF8.inl); a picture of 128 x 64 dots of four colours a row, as a game writes it, dot by dot; the
//   beeper with its three tones, that die away; two hand controllers, and the console's four buttons.
//   Cartridges: to 62K, those with 2K of RAM at 2800 (chess) or 1K of bits at the ports 20 or 24 (Hangman, Maze), the multi-game
//   cartridges' banks, and FujiNet's: 16K and pages of 8K at 4800, 30K of RAM at 8000, its mailbox after it.
//   What the hardware does is from MAME's src/mame/fairchild and src/devices/bus/chanf (BSD-3-Clause).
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
#define CH_HOT          __attribute__((section(".time_critical.channelf")))
#else
#define CH_HOT
#endif
#define BOX_HOT         CH_HOT
#include "../napp_box.inl"

#define CH_ALL          262                             // Lines of ours: 113 3/4 clocks each. The console has no blank to wait for.

static uint8_t       *chFile;                           // The cartridge.
static uint32_t       chSize;
static const uint8_t *chRd[32];                         // By 2K. NULL: nothing there, FF.
static uint8_t        chBios[0x800], chMore[0x800];     // The console's ROM; a cartridge's 2K of RAM.
static uint8_t        chBit[0x400];                     // The 2102's bits.
static uint8_t        vRam[64][128];
static uint8_t        chLatch[4];                       // What was written to the ports 0, 1, 4, 5.
static uint8_t        chExtra[2];
static uint16_t       chBitAt;
static uint8_t        inPanel, inRight, inLeft;         // Pressed is 1.
static bool           chOn, chMulti, chHasMore;
static int            chLineNo;
static uint32_t       chFrames;
static uint8_t        chPart;                           // Of a line's clocks, quarters.
static uint8_t        sMode, sLoud;                     // The tone; how loud, 15 to 0.
static int            sAt;                              // Lines since it began.

static uint8_t CH_HOT chGet(uint16_t a)
{
    if (a >= 0x8000 && mbOn)
        return chRam[a & 0x7FFF];
    const uint8_t *p = chRd[a >> 11];
    return p != NULL ? p[a & 0x7FF] : 0xFF;
}

static void chPage(int n)                               // A FujiNet program's page at 4800.
{
    for (int i = 0; i < 4; i++)
        chRd[9 + i] = 0x4000u + (uint32_t)(n + 1) * 0x2000 <= chSize ? chFile + 0x4000 + n * 0x2000 + i * 0x800 : NULL;
}

static void CH_HOT chPut(uint16_t a, uint8_t v)
{
    if (a >= 0x8000 && mbOn)
    {
        uint16_t o = a & 0x7FFF;
        if (o < 0x7800)
            chRam[o] = v;
        else if (o >= 0x7D00 && o < 0x7D80)
            mbReg((uint8_t)o, v);
        else if (o >= 0x7D80 && o < 0x7DF0)
            chPage(o & 0x7F);
        else if (o >= 0x7F00)
            mbTx(v);
    }
    else if (chHasMore && (a & 0xF800) == 0x2800)
        chMore[a & 0x7FF] = v;
    else if (chMulti && (a & 0xF000) == 0x3000)
    {
        uint32_t at = (v & 0x1Fu) * 0x2000 + (v & 0x20 ? 0x1000 : 0);
        for (int i = 0; i < 4; i++)
            chRd[1 + i] = at + i * 0x800 + 0x800 <= chSize ? chFile + at + i * 0x800 : NULL;
    }
}

static void CH_HOT sSet(uint8_t mode)
{
    if (mode == sMode)
        return;
    sMode = mode;
    sAt   = 0;
    sLoud = mode != 0 ? 15 : 0;
}

static uint8_t CH_HOT chIn(uint8_t port)
{
    bool hands = !(chLatch[0] & 0x40);                  // Else the controllers are not there.
    switch (port)
    {
    case 0:  return (uint8_t)((~inPanel & 0x0F) | chLatch[0]);
    case 1:  return (uint8_t)((hands ? ~inRight : ~(0xC0 | inRight)) | chLatch[1]);
    case 4:  return (uint8_t)((hands ? ~inLeft : 0) | chLatch[2]);
    case 5:  return chLatch[3];
    case 0x20: case 0x24:
        if (!(chExtra[0] & 1))
            return (uint8_t)((chExtra[0] & 0x7F) | chBit[chBitAt] << 7);
        return chExtra[0];
    case 0x21: case 0x25: return chExtra[1];
    }
    return 0;
}

static void CH_HOT chOut(uint8_t port, uint8_t v)
{
    switch (port)
    {
    case 0:                                             // Bit 5: the dot is written.
        chLatch[0] = v;
        if (v & 0x20)
            vRam[~chLatch[3] & 0x3F][~chLatch[2] & 0x7F] = (uint8_t)~chLatch[1] >> 6;
        break;
    case 1: chLatch[1] = v; break;                      // Its colour.
    case 4: chLatch[2] = v; break;                      // Its column.
    case 5: chLatch[3] = v; sSet(v >> 6); break;        // Its row, and the tone.
    case 0x20: case 0x24:                               // The 2102: bit 0 to write, 3 what, 1 and 2 of the address.
        chExtra[0] = v;
        chBitAt    = (uint16_t)((chBitAt & 0x3F3) | (v & 4) | (v & 2) << 2);
        if (v & 1)
            chBit[chBitAt] = v >> 3 & 1;
        break;
    case 0x21: case 0x25:
        chExtra[1] = v;
        chBitAt    = (uint16_t)((chBitAt & 0x0C) | (v & 1) | (v >> 4 & 1) << 1 | (v >> 1 & 7) << 4 | (v >> 5 & 7) << 7);
        break;
    }
}
#define FGET(a)         chGet(a)
#define FPUT(a, v)      chPut(a, v)
#define FIN(p)          chIn(p)
#define FOUT(p, v)      chOut(p, v)
#define F_HOT           CH_HOT
#include "NabuF8.inl"

// ---------------------------------------------------------------------------
// The picture: the columns 4 to 105 and the rows 4 to 61 are on a TV, a dot 2 5/8 of the NABU's wide and 4 high.
// ---------------------------------------------------------------------------
#define CH_LEFT         4
#define CH_WIDE         102
#define CH_FIRST        3                               // The row at our line 0: it and the row 62 are not seen, only their ground.
static uint8_t        chFull;                           // 0 a dot is 2 wide, 1 it is 2 1/2: all of the line.

static void CH_HOT vDraw(uint8_t *to, int row)
{
    static uint8_t is[4][4] = { { 0, 1, 1, 1 }, { 7, 4, 2, 3 }, { 5, 4, 2, 3 }, { 6, 4, 2, 3 } };      // (Not const: in the fast part.)
    const uint8_t *from = vRam[row], *pal = is[(from[126] & 2) | (from[125] >> 1 & 1)];
    from += CH_LEFT;
    if (row < 4 || row > 61)
    {
        memset(to, pal[0], 256);
        return;
    }
    if (chFull)
    {
        for (int i = 0; i < CH_WIDE / 2; i++, from += 2, to += 5)
        {
            to[0] = to[1] = pal[from[0]];
            to[2] = to[3] = to[4] = pal[from[1]];
        }
        to[0] = pal[0];
        return;
    }
    memset(to, pal[0], 26);
    to += 26;
    for (int i = 0; i < CH_WIDE; i++, to += 2)
        to[0] = to[1] = pal[from[i]];
    memset(to, pal[0], 26);
}

// ---------------------------------------------------------------------------
// The sound: 1000 and 500 times a second, or 250 with a gap each 8 ms; it is half as loud after 9 ms.
// ---------------------------------------------------------------------------
static void CH_HOT sLine(void)
{
    static uint16_t period[4] = { 112, 112, 224, 448 };
    boxMade++;
    if (sLoud > 0 && sAt > 0 && sAt % 71 == 0)
        sLoud--;
    boxPeriod(0, period[sMode]);
    boxPut(7, 0x40 | 0x3E);
    boxPut(8, sMode == 3 && (sAt / 126 & 1) ? 0 : sLoud);
    sAt++;
}

// ---------------------------------------------------------------------------
// The controls. A hand controller's stick goes four ways, turns, and is pushed down and pulled up.
// ---------------------------------------------------------------------------
enum { CK_RIGHT = 1, CK_LEFT = 2, CK_BACK = 4, CK_FORWARD = 8, CK_TURNL = 0x10, CK_TURNR = 0x20, CK_PULL = 0x40, CK_PUSH = 0x80 };
enum { CP_TIME, CP_HOLD, CP_MODE, CP_START, CP_PUSH, CP_PULL, CP_TURNL, CP_TURNR, CP_ALL };
static uint8_t        kLeft[CP_ALL];                    // Pictures that it stays down.
static uint8_t        inFire;                           // The button: 0 push, 1 pull, 2 turn left, 3 turn right.
static bool           inTurn;                           // Left and right turn it.
static bool           inOther;                          // Player 1 has the left controller.

static void chTap(int key) { kLeft[key] = 7; }

static void chKey(int b)
{
    static const char keys[] = "1234";
    const char *p = b != 0 ? strchr(keys, b) : NULL;
    if (p != NULL)
        chTap((int)(p - keys));
    else if (b == 0x84)                                 // A joystick's button 2.
        chTap(CP_PULL);
    else if (b == ' ')
        chTap(CP_PUSH);
    else if (b == 13)
        chTap(CP_START);
}

static uint8_t chHand(uint8_t s)
{
    static const uint8_t fire[4] = { CK_PUSH, CK_PULL, CK_TURNL, CK_TURNR };
    return (uint8_t)((s & NFW_UP ? CK_FORWARD : 0) | (s & NFW_DOWN ? CK_BACK : 0) | (s & NFW_LEFT ? inTurn ? CK_TURNL : CK_LEFT : 0) |
                     (s & NFW_RIGHT ? inTurn ? CK_TURNR : CK_RIGHT : 0) | (s & NFW_BTN_L ? fire[inFire] : 0));
}

static void chControls(t_Z80CPU *cpu)
{
    static const uint8_t too[4] = { CK_PUSH, CK_PULL, CK_TURNL, CK_TURNR };
    if (!boxControls(cpu, chKey))
        return;
    uint8_t one = chHand(boxPad[0]), two = chHand(boxPad[1]);
    one |= (uint8_t)((boxHeld & 0x10 ? CK_TURNR : 0) | (boxHeld & 0x20 ? CK_TURNL : 0) | (boxHeld & 0x40 ? CK_PULL : 0) | (boxHeld & 0x80 ? CK_PUSH : 0));
    inPanel = 0;
    for (int i = 0; i < CP_ALL; i++)
        if (kLeft[i] > 0)
        {
            kLeft[i]--;
            if (i < CP_PUSH)
                inPanel |= (uint8_t)(1 << i);
            else
                one |= too[i - CP_PUSH];
        }
    inRight = inOther ? two : one;
    inLeft  = inOther ? one : two;
}

// ---------------------------------------------------------------------------
static bool chIsNet(const uint8_t *d, uint32_t n)
{
    return n >= 0x4000 && n <= 0x10000 && (n & 0x1FFF) == 0 && memcmp(d + 0x3FFC, "FUJI", 4) == 0;
}

static void chPower(void)
{
    memset(vRam, 0, sizeof(vRam));
    memset(chLatch, 0, sizeof(chLatch));
    memset(chMore, 0xFF, sizeof(chMore));
    memset(chBit, 0, sizeof(chBit));
    memset(kLeft, 0, sizeof(kLeft));
    memset(boxHas, 0xFF, sizeof(boxHas));
    memset(&F8, 0, sizeof(F8));
    boxOut   = boxIn;
    chFrames = 0;
    sMode    = sLoud = 0;
    if (mbOn)
    {
        memset(chRam, 0, 0x7800);
        mbStart();
        chPage(0);
    }
    f8Reset();
}

static void chCart(uint8_t *d, uint32_t n)              // n 0: none, the games in the console.
{
    chFile = d;
    chSize = n;
    mbOn      = n > 0 && chIsNet(d, n);
    chMulti   = n > 0xF800 && !mbOn;
    chHasMore = !mbOn && n <= 0x2000;
    memset(chRd, 0, sizeof(chRd));
    chRd[0] = chBios;
    if (n & 0x7FF)                                      // (It is in room enough for that.)
        memset(d + n, 0xFF, 0x800 - (n & 0x7FF));
    uint32_t seen = mbOn ? 0x4000 : chMulti ? 0x2000 : n;
    for (uint32_t i = 0; i * 0x800 < seen; i++)
        chRd[1 + i] = d + i * 0x800;
    if (chHasMore)
        chRd[5] = chMore;
    debugf("Channel F: cartridge %u bytes, crc %08x%s", (unsigned)n, (unsigned)boxCrc(d, n), mbOn ? ", a FujiNet program" : chMulti ? ", banks" : "");
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_ChfFrame(void);
static const uint16_t chRgb[16] = { 0x111, 0xFFF, 0xF35, 0x0C6, 0x43F, 0xEEE, 0x9FA, 0xCDF };
static uint8_t  chWidth;                                // The setting: 0 by the video chip, 1 even dots, 2 as on a TV.

static void chWide(void)                                // A TMS9918A has two colours in 8 dots: there a dot is two wide.
{
#ifdef PIC_TMS
    chFull = chWidth == 0 ? !picTms : chWidth == 2;
#else
    chFull = chWidth != 1;
#endif
}
static void chRedraw(t_Z80CPU *cpu) { chWide(); picRedraw(cpu); }     // After the menu.

static void CH_HOT chStep(void)                         // A line of ours.
{
    int y = chLineNo;
    f8Run(113 + ((chPart = (uint8_t)((chPart + 3) & 3)) != 3));
    if (y < PIC_LINES)
    {
        if ((y & 3) == 0)
            vDraw(picBuf[y], CH_FIRST + (y >> 2));
        else
            memcpy(picBuf[y], picBuf[y - 1], 256);
    }
    sLine();
    if (++chLineNo < CH_ALL)
        return;
    chLineNo = 0;
    chFrames++;
    if (mbOn)                                           // The cartridge's clock, 60 a second.
    {
        chRam[0x7C0E] = (uint8_t)chFrames;
        chRam[0x7C0F] = (uint8_t)(chFrames >> 8);
    }
}

void CH_HOT NabuChf_Line(t_Z80CPU *cpu)
{
    if (!chOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    int want = (picY + 1) % CH_ALL;                     // Its line is the picture's: a short frame of the NABU's runs those
    do                                                  // that it misses at once.
        chStep();
    while (chLineNo != want);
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
        NabuHost_ChfFrame();
#endif
    }
    if (picY == 0)
        chControls(cpu);
}

#ifndef NABU_HOST
void CH_HOT NabuChf_Run(t_Z80CPU *cpu)
{
    NabuChf_Line(cpu);
    picPace();
}
#endif

static void NabuChf_Start(t_Z80CPU *cpu)
{
    chPower();
    boxPicture(cpu, chRgb);
    chWide();
    chLineNo = 1;
    boxSoundStart(cpu);
    chOn = true;
}
