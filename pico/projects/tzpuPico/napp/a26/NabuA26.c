/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuA26.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart). How the chips work
//                  is as the Stella Programmer's Guide (Steve Wright), Andrew Towers' TIA hardware notes and
//                  Kevin Horton's bankswitching notes tell it: no code of an emulator is used.
// Description:     NABU PC - Atari 2600 cartridges, with any VDP and the AY
//
//                  A 6507 (m6502.inl, with the opcodes that are not documented), the TIA, the RIOT
//                  (128 bytes of RAM, the timer, the joysticks and the console's switches). The Z80 is halted.
//                  A line of the 2600's (76 of its clocks, 228 of the TIA's) is one of the F18A's: the two are
//                  NTSC, so it runs at its own speed. The TIA is drawn as the 6507 writes to it, the pixels
//                  up to that moment with what it was before, into a frame that starts with VSYNC; the last
//                  whole frame goes to the F18A with NabuPic.inl. Its 160 pixels are made 256 (a pixel is 2,
//                  2, 1, 2 and 1 wide, so that it is as wide as on a TV), and 240 of its lines are shown,
//                  around those that VBLANK does not hide. A frame of more than 290 lines is PAL: its colours.
//                  A TMS9918A (no F18A or PICO9918): 192 of those lines in Graphics II, each 8 pixels of a line in
//                  the 2 of its 15 colours that are there most (the others as the nearer of them); the bytes that
//                  differ are sent between the lines, at a TMS9918A's pace, a new frame when they are all there
//                  (or every third).
//
//                  TIA: the playfield (reflected, score mode, priority), two players (copies, sizes,
//                  reflection, vertical delay), two missiles (locked to the players), the ball, HMOVE (at
//                  once, and its black bar), the collisions, the paddles' capacitors. Not the TIA's quirks
//                  that a few games use (HMOVE late in a line, the starfield of Cosmic Ark).
//
//                  Cartridges: 2K, 4K, F8, F6, F4, EF (and with a Superchip's 128 bytes of RAM), F0, FA (CBS
//                  RAM Plus), E0 (Parker Brothers), FE (Activision), E7 (M Network), 3F (Tigervision), 3E,
//                  UA, 0840, CV (CommaVid): found out from the size and what is in it, as other emulators
//                  do. DPC (Pitfall II's chip): its 8 data fetchers, the random numbers, the 3 voices of
//                  music (on the AY's channels). The Supercharger's tapes (a file of 8448 bytes a load): its
//                  6K of RAM, written as the Supercharger is (an address F0xx, then the 5th access after
//                  it), its banks, and its loads, done at once here instead of by its BIOS (not needed).
//
//                  Controls: the joysticks (the first has the keyboard's arrows), fire is either button or
//                  the space bar. RETURN or PAUSE is Game Reset, TAB, ESC or TV/NABU is Game Select. Keys 1
//                  and 2 change the left and right difficulty, 3 colour and black and white. A game that
//                  reads paddles gets them from the joysticks: left and right turn the knob, fire is its
//                  button. As a plugin (napp/a26): TV/NABU is its help and settings
//                  (a26Redraw after it).
//
//                  Sound: the TIA's two channels are AY channels A and B: the pure tones and the buzzes at
//                  the pitch they repeat at, white noise (and the 5 into 4 bit buzz) as the AY's noise.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/a26): napp_fw.h is the firmware.
#include "napp_fw.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <stdio.h>
#include <string.h>
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuA26.h"
#include "drivers/NABU/NabuMenu.h"
#endif

#define PIC_COLOURS     128                     // The TIA's, a colour register's value / 2.
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"

#if defined(__arm__)
#define A26_HOT         __attribute__((section(".time_critical.a26")))
#else
#define A26_HOT
#endif

#define A26_CYC         76                      // The 6507's clocks in a line.
#define A26_FH          320                     // Lines of a frame that are kept.
#define A26_LOST        400                     // Lines without VSYNC that end a frame.
#define A26_PAL_LINES   290
#define A26_CART_MAX    0x80000                 // The biggest cartridge (3F, 3E). Its frames go after it.
#define A26_FRAMES      (2 * A26_FH * 160)
#define TMS_H           192
#define TMS_BYTES       6144                    // Of the patterns, and of their colours.
#define TMS_COLOURS     0x2000
#define TMS_NAMES       0x1800
#define TMS_BYTE_US     8                       // A TMS9918A's slowest.
#define TMS_LINE_PER    7                       // Bytes a line in the PC build.

// What is at a pixel.
#define O_P0            0x01
#define O_P1            0x02
#define O_M0            0x04
#define O_M1            0x08
#define O_BL            0x10
#define O_PF            0x20

enum { CT_2K, CT_4K, CT_F8, CT_F6, CT_F4, CT_EF, CT_F0, CT_FA, CT_E0, CT_FE, CT_E7, CT_3F, CT_3E, CT_UA, CT_0840, CT_CV, CT_DPC, CT_AR, CT_FN };
static const char *const a26CtName[] = { "2K", "4K", "F8", "F6", "F4", "EF", "F0", "FA", "E0", "FE", "E7", "3F", "3E", "UA", "0840", "CV", "DPC", "AR", "FujiNet" };

static bool      a26On;

// Cartridge.
static const uint8_t *rom;
static uint32_t  romSize;
static uint8_t  *cram;                                          // Its RAM (PSRAM).
static int       ct;
static bool      sc;                                            // A Superchip: 128 bytes of RAM at 1000-10FF.
static const uint8_t *rdPg[16];                                 // 1000-1FFF, 256 bytes each.
static uint8_t   rdMask[16];
static uint8_t  *wrPg[16];                                      // NULL: ROM.
static uint16_t  hotLo, hotHi;                                  // Where reading or writing switches banks, 1000-1FFF.
static uint8_t   bankNow, e0Slice[3], e7Rom, e7Ram;
static bool      feArm;                                         // FE: the stack's 01FE was used, the next byte says the bank.
static uint16_t  regHi;                                         // 1000 up to it: DPC's registers.

// DPC.
#define DPC_HZ          20000                                   // Its oscillator, for the music.
#define DPC_CPU_HZ      1193182
static const uint8_t *dpcImg;                                   // 2K the fetchers read, backwards.
static uint8_t   dpcTop[8], dpcBot[8], dpcFlag[8], dpcRand;
static uint16_t  dpcCnt[8];
static bool      dpcMus[3];                                     // Fetchers 5-7 are voices.
static uint32_t  dpcAt, dpcFrac;

// The Supercharger.
static bool      arOn;
static uint8_t   arHold, arLeft, arSeg[2];                      // arLeft: accesses till the one written to.
static bool      arWe;
static int       arLoads;

// RIOT.
static uint8_t   riotRam[128];
static uint8_t   swacnt, swbcnt, swaOut, swbOut;
static uint8_t   swcha, swchb;                                  // What the joysticks and switches say.
static uint32_t  timAt;                                         // When the timer was written.
static uint8_t   timInit, timShift;
static bool      timSeen;                                       // INTIM was read after it went past 0.

// TIA.
static uint8_t   tiaPos[5];                                     // P0 P1 M0 M1 BL: the pixel the first copy starts at.
static int8_t    tiaHm[5];
static uint8_t   tiaLate[4];                                    // P0 P1 M0 M1: lines till the first copy comes: not in the one
static bool      hmLate, hmLast, hmNext;                        // HMOVE at the last line's end; one that is the next line's.
static int16_t   tiaTail[2];                                    //   that it was placed in. A player's copy that was begun then.
static uint8_t   grp[2][2];                                     // A player's: [0] new, [1] old (vertical delay).
static bool      enbl[2];
static uint8_t   nusiz[2], colu[4];                             // colu: P0 P1 PF BK, as a colour's number.
static bool      refp[2], enam[2], resmp[2], vdelp[2], vdelbl;
static uint8_t   ctrlpf, pf[3], vblank;
static bool      vsync;
static uint64_t  pf40;                                          // The playfield's 40 pixels of 4.
static uint16_t  cx;                                            // Collisions: a register's bit 7 is bit 2r+1, bit 6 bit 2r.
static uint8_t   audc[2], audf[2], audv[2];
static bool      sndDirty;
static uint32_t  dumpOff;                                       // When the paddles' capacitors were let go.
static bool      dumping;
static bool      inLatch, fireLatch[2];

// The line.
static uint32_t  a26Base;                                       // The 6507's clocks at the line's start.
static int       tiaX;                                          // Drawn up to.
static bool      hmBlank, lineLit, vsyncDue;
static uint8_t   lnObj[160], lnCol[160];
static uint8_t   catNorm[64], catPfp[64];
static uint16_t  cxTab[64];

// Frames.
static uint8_t (*a26Frame)[A26_FH][160];                       // Two, in PSRAM after the cartridge: not in SRAM, which is full.
static int       frCur, frDone, frLines, frDoneLines, frTop, frBot;
static bool      frReady;
static int       winStart, winWant, winHold;
static bool      winFirst, pal;
static int       palCount;
static uint32_t  a26Frames;
static uint8_t   xMap[256];

// A TMS9918A: in PSRAM after the frames.
static bool      tms;
static uint8_t  *tmsWant, *tmsHas;                              // Patterns, then their colours: TMS_BYTES each.
static uint8_t  *tmsOf, *tmsDist;                               // A TIA colour's nearest; how far apart two are.
static uint16_t  tmsAt, tmsNext, tmsSame;                       // Where it looks for a byte that differs; the VDP's address;
                                                                // the bytes looked at since one did.
static bool      tmsDirty, tmsAddr;
static int       tmsY, tmsLate;
#ifndef NABU_HOST
static uint64_t  tmsBase, tmsByteAt;
static uint32_t  tmsLine;
#endif

// Controls.
static bool      fire[2], keyWas[4];
static bool      padMode;
static int       padSeen, dumpSeen, padHeld[2], padReads;      // padReads: of INPT0 and INPT1 in this frame.
static uint8_t   padPos[2];

// 0RGB: NTSC's and PAL's palettes, as a colour register's value / 2.
static const uint32_t a26Ntsc[128] = {
    0x000000, 0x404040, 0x6C6C6C, 0x909090, 0xB0B0B0, 0xC8C8C8, 0xDCDCDC, 0xECECEC,
    0x444400, 0x646410, 0x848424, 0xA0A034, 0xB8B840, 0xD0D050, 0xE8E85C, 0xFCFC68,
    0x702800, 0x844414, 0x985C28, 0xAC783C, 0xBC8C4C, 0xCCA05C, 0xDCB468, 0xECC878,
    0x841800, 0x983418, 0xAC5030, 0xC06848, 0xD0805C, 0xE09470, 0xECA880, 0xFCBC94,
    0x880000, 0x9C2020, 0xB03C3C, 0xC05858, 0xD07070, 0xE08888, 0xECA0A0, 0xFCB4B4,
    0x78005C, 0x8C2074, 0xA03C88, 0xB0589C, 0xC070B0, 0xD084C0, 0xDC9CD0, 0xECB0E0,
    0x480078, 0x602090, 0x783CA4, 0x8C58B8, 0xA070CC, 0xB484DC, 0xC49CEC, 0xD4B0FC,
    0x140084, 0x302098, 0x4C3CAC, 0x6858C0, 0x7C70D0, 0x9488E0, 0xA8A0EC, 0xBCB4FC,
    0x000088, 0x1C209C, 0x3840B0, 0x505CC0, 0x6874D0, 0x7C8CE0, 0x90A4EC, 0xA4B8FC,
    0x00187C, 0x1C3890, 0x3854A8, 0x5070BC, 0x6888CC, 0x7C9CDC, 0x90B4EC, 0xA4C8FC,
    0x002C5C, 0x1C4C78, 0x386890, 0x5084AC, 0x689CC0, 0x7CB4D4, 0x90CCE8, 0xA4E0FC,
    0x003C2C, 0x1C5C48, 0x387C64, 0x509C80, 0x68B494, 0x7CD0AC, 0x90E4C0, 0xA4FCD4,
    0x003C00, 0x205C20, 0x407C40, 0x5C9C5C, 0x74B474, 0x8CD08C, 0xA4E4A4, 0xB8FCB8,
    0x143800, 0x345C1C, 0x507C38, 0x6C9850, 0x84B468, 0x9CCC7C, 0xB4E490, 0xC8FCA4,
    0x2C3000, 0x4C501C, 0x687034, 0x848C4C, 0x9CA864, 0xB4C078, 0xCCD488, 0xE0EC9C,
    0x442800, 0x644818, 0x846830, 0xA08444, 0xB89C58, 0xD0B46C, 0xE8CC7C, 0xFCE08C
};
static const uint32_t a26Pal[128] = {
    0x000000, 0x282828, 0x505050, 0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC,
    0x000000, 0x282828, 0x505050, 0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC,
    0x805800, 0x947020, 0xA8843C, 0xBC9C58, 0xCCAC70, 0xDCC084, 0xECD09C, 0xFCE0B0,
    0x445C00, 0x5C7820, 0x74903C, 0x8CAC58, 0xA0C070, 0xB0D484, 0xC4E89C, 0xD4FCB0,
    0x703400, 0x885020, 0xA0683C, 0xB48458, 0xC89870, 0xDCAC84, 0xECC09C, 0xFCD4B0,
    0x006414, 0x208034, 0x3C9850, 0x58B06C, 0x70C484, 0x84D89C, 0x9CE8B4, 0xB0FCC8,
    0x700014, 0x882034, 0xA03C50, 0xB4586C, 0xC87084, 0xDC849C, 0xEC9CB4, 0xFCB0C8,
    0x005C5C, 0x207474, 0x3C8C8C, 0x58A4A4, 0x70B8B8, 0x84C8C8, 0x9CDCDC, 0xB0ECEC,
    0x70005C, 0x842074, 0x943C88, 0xA8589C, 0xB470B0, 0xC484C0, 0xD09CD0, 0xE0B0E0,
    0x003C70, 0x1C5888, 0x3874A0, 0x508CB4, 0x68A4C8, 0x7CB8DC, 0x90CCEC, 0xA4E0FC,
    0x580070, 0x6C2088, 0x803CA0, 0x9458B4, 0xA470C8, 0xB484DC, 0xC49CEC, 0xD4B0FC,
    0x002070, 0x1C3C88, 0x3858A0, 0x5074B4, 0x6888C8, 0x7CA0DC, 0x90B4EC, 0xA4C8FC,
    0x3C0080, 0x542094, 0x6C3CA8, 0x8058BC, 0x9470CC, 0xA884DC, 0xB89CEC, 0xC8B0FC,
    0x000088, 0x20209C, 0x3C3CB0, 0x5858C0, 0x7070D0, 0x8888E0, 0xA0A0EC, 0xB4B4FC,
    0x000000, 0x282828, 0x505050, 0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC,
    0x000000, 0x282828, 0x505050, 0x747474, 0x949494, 0xB4B4B4, 0xD0D0D0, 0xECECEC
};

static uint8_t a26RdLow(uint16_t a);
static void a26WrLow(uint16_t a, uint8_t v);

#define a26Now()        (a26Base + (uint32_t)s6Cyc)        // The 6507's clocks, all along.

// ---------------------------------------------------------------------------
// Banks
// ---------------------------------------------------------------------------
static void a26Rom(int pg, int n, uint32_t at)                 // n pages from pg, from the ROM's at.
{
    for (int i = 0; i < n; i++)
    {
        rdPg[pg + i]   = rom + ((at + (uint32_t)i * 256) % romSize);
        rdMask[pg + i] = 0xFF;
        wrPg[pg + i]   = NULL;
    }
}

static void a26Ram(int rpg, int wpg, int n, uint32_t at)       // n pages of RAM, read at rpg and written at wpg.
{
    for (int i = 0; i < n; i++)
    {
        rdPg[rpg + i]   = cram + at + (uint32_t)i * 256;
        rdMask[rpg + i] = 0xFF;
        wrPg[wpg + i]   = cram + at + (uint32_t)i * 256;
    }
}

#ifdef A26_FUJI
#include "a26fuji.inl"
static int      a26Fn;                                          // fmKind(): 1 all of it is a FujiNet's, 2 the last bank.
static bool     a26FnOn;                                        // Its pages are there now.

static void A26_HOT a26FnLow(void)                              // 1000-17FF.
{
    for (int i = 0; i < 8; i++)
        rdPg[i] = fm.lowbank != NULL ? fm.lowbank + i * 256 : fmNone;
}

static void A26_HOT a26FnHigh(void)
{
    for (int i = 8; i < 16; i++)
        rdPg[i] = i == 13 || i == 14 ? fmNone : fm.win + i * 256;       // 1D00-1EFF: written only.
}
#endif

static void A26_HOT a26Bank(int b)
{
    switch (ct)
    {
        case CT_E0:
            break;
        case CT_E7:
            if (b == 7)
                a26Ram(4, 0, 4, 0);                             // 1K: written at 1000, read at 1400.
            else
                a26Rom(0, 8, (uint32_t)b * 0x800);
            e7Rom = (uint8_t)b;
            return;
        case CT_3F:
        case CT_3E:
            a26Rom(0, 8, (uint32_t)b * 0x800);
            bankNow = (uint8_t)b;
            return;
        default:
            break;
    }
    bankNow = (uint8_t)b;
    a26Rom(0, 16, (uint32_t)b * 0x1000);
    if (sc)                                                     // Written at 1000-107F, read at 1080-10FF.
    {
        rdPg[0]   = wrPg[0] = cram;
        rdMask[0] = 0x7F;
    }
#ifdef A26_FUJI
    a26FnOn = a26Fn == 2 && (uint32_t)(b + 1) * 0x1000 == romSize;
    if (a26FnOn)
        a26FnHigh();
#endif
    if (ct == CT_FA)                                            // 256 bytes: written at 1000, read at 1100.
        a26Ram(1, 0, 1, 0);
}

static void A26_HOT a26E0(int slice, int b)
{
    e0Slice[slice] = (uint8_t)b;
    a26Rom(slice * 4, 4, (uint32_t)b * 0x400);
}

static void A26_HOT a26Hot(uint16_t a)                          // 1000-1FFF.
{
    switch (ct)
    {
        case CT_F8: case CT_F6: case CT_F4: case CT_EF: case CT_FA: case CT_DPC:
            a26Bank(a - hotLo);
            break;
        case CT_F0:
            a26Bank((bankNow + 1) & 15);
            break;
        case CT_E0:
            a26E0((a >> 3) & 3, a & 7);
            break;
        case CT_E7:
            if ((a & 0xF) <= 7)
                a26Bank(a & 7);
            else if ((a & 0xF) <= 11)
            {
                e7Ram = a & 3;                                  // 256 bytes: written at 1800, read at 1900.
                a26Ram(9, 8, 1, 0x400 + (uint32_t)e7Ram * 256);
            }
            break;
        default:
            break;
    }
}

// FE: the next byte after the stack's 01FE: bit 5 is the bank (set: 0).
static inline void a26Fe(uint8_t v)
{
    feArm = false;
    a26Bank((v & 0x20) ? 0 : 1);
}

// ---------------------------------------------------------------------------
// DPC
// ---------------------------------------------------------------------------
static void a26DpcMusic(void);

static uint8_t A26_HOT a26DpcRd(uint16_t a)                    // 1000-107F.
{
    if (a >= 0x1040)
        return rdPg[0][a & 0xFF];
    uint8_t b = (uint8_t)(((dpcRand >> 7) ^ (dpcRand >> 5) ^ (dpcRand >> 4) ^ (dpcRand >> 3)) & 1);
    dpcRand = (uint8_t)((dpcRand << 1) | (b ^ 1));
    int     i = a & 7;
    uint8_t v = 0;
    if ((dpcCnt[i] & 0xFF) == dpcTop[i])
        dpcFlag[i] = 0xFF;
    else if ((dpcCnt[i] & 0xFF) == dpcBot[i])
        dpcFlag[i] = 0x00;
    switch ((a >> 3) & 7)
    {
        case 0:
            if (i < 4)
                v = dpcRand;
            else                                                // The voices' sum, for AUDV0.
            {
                static const uint8_t amp[8] = { 0x0, 0x4, 0x5, 0x9, 0x6, 0xA, 0xB, 0xF };
                a26DpcMusic();
                v = amp[(dpcMus[0] && dpcFlag[5] ? 1 : 0) | (dpcMus[1] && dpcFlag[6] ? 2 : 0) | (dpcMus[2] && dpcFlag[7] ? 4 : 0)];
            }
            break;
        case 1: v = dpcImg[2047 - dpcCnt[i]]; break;
        case 2: v = dpcImg[2047 - dpcCnt[i]] & dpcFlag[i]; break;
        case 7: v = dpcFlag[i]; break;
        default: break;
    }
    if (i < 5 || !dpcMus[i - 5])
        dpcCnt[i] = (dpcCnt[i] - 1) & 0x7FF;
    return v;
}

static void A26_HOT a26DpcWr(uint16_t a, uint8_t v)
{
    if (a < 0x1040)
        return;
    int i = a & 7;
    switch ((a >> 3) & 7)
    {
        case 0: dpcTop[i] = v; dpcFlag[i] = 0; break;
        case 1: dpcBot[i] = v; break;
        case 2:
            if (i >= 5 && dpcMus[i - 5])                        // A voice starts again from its top.
                v = dpcTop[i];
            dpcCnt[i] = (uint16_t)((dpcCnt[i] & 0x700) | v);
            break;
        case 3:
            dpcCnt[i] = (uint16_t)(((v & 7) << 8) | (dpcCnt[i] & 0xFF));
            if (i >= 5)
            {
                a26DpcMusic();
                dpcMus[i - 5] = (v & 0x10) != 0;
            }
            break;
        case 6: dpcRand = 1; break;
        default: break;
    }
    sndDirty = true;
}

// ---------------------------------------------------------------------------
// The Supercharger: 3 banks of 2K of RAM and its BIOS's 2K (here a little of our own), 2 of them at a time.
// ---------------------------------------------------------------------------
static uint8_t a26ArLoad(uint8_t n);

static void A26_HOT a26ArCfg(uint8_t c)
{
    static const uint8_t seg[8][2] = { { 2, 3 }, { 0, 3 }, { 2, 0 }, { 0, 2 }, { 2, 3 }, { 1, 3 }, { 2, 1 }, { 1, 2 } };
    arWe = (c & 2) != 0;
    for (int h = 0; h < 2; h++)
    {
        arSeg[h] = seg[(c >> 2) & 7][h];
        for (int i = 0; i < 8; i++)
        {
            rdPg[h * 8 + i]   = cram + (uint32_t)arSeg[h] * 0x800 + (uint32_t)i * 256;
            rdMask[h * 8 + i] = 0xFF;
            wrPg[h * 8 + i]   = NULL;
        }
    }
    bankNow = c;
}

static inline void a26ArTick(void)                              // An access that is not the cartridge's.
{
    if (arLeft != 0)
        arLeft--;
}

// F0xx: its low byte is held. The 5th access after it, if to 1000-1FFF, is where it is written. 1FF8: the banks.
static void A26_HOT a26ArBus(uint16_t a)
{
    bool pend = arLeft != 0;
    if (pend)
        arLeft--;
    if ((a & 0x0F00) == 0 && (!arWe || !pend))
    {
        arHold = (uint8_t)a;
        arLeft = 5;
    }
    else if (a == 0x1FF8)
    {
        arLeft = 0;
        a26ArCfg(arHold);
    }
    else if (arWe && pend && arLeft == 0)
    {
        int h = (a >> 11) & 1;
        if (arSeg[h] != 3)
            cram[(uint32_t)arSeg[h] * 0x800 + (a & 0x7FF)] = arHold;
    }
}

static uint8_t A26_HOT a26ArRd(uint16_t a)
{
    if (!(a & 0x1000))
    {
        a26ArTick();
        return a26RdLow(a);
    }
    if (a == 0x1850 && arSeg[1] == 3)                           // The BIOS's load: the one RAM's 80 says.
        return a26ArLoad(riotRam[0]);
    a26ArBus(a);
    return rdPg[(a >> 8) & 15][a & 0xFF];
}

static inline uint8_t a26Rd(uint16_t a)
{
    uint8_t v;
    a &= 0x1FFF;
    if (arOn)
        return a26ArRd(a);
    if (a & 0x1000)
    {
        if (a < regHi)
            return a26DpcRd(a);
        if (a >= hotLo && a <= hotHi)
            a26Hot(a);
        v = rdPg[(a >> 8) & 15][a & rdMask[(a >> 8) & 15]];
    }
    else
        v = a26RdLow(a);
    if (feArm)
        a26Fe(v);
    return v;
}

static inline void a26Wr(uint16_t a, uint8_t v)
{
    a &= 0x1FFF;
    if (arOn)
    {
        if (a & 0x1000)
            a26ArBus(a);
        else
        {
            a26ArTick();
            a26WrLow(a, v);
        }
        return;
    }
    if (a & 0x1000)
    {
        if (a < regHi)
        {
            a26DpcWr(a, v);
            return;
        }
#ifdef A26_FUJI
        if (a26FnOn && a >= 0x1D00 && a < 0x1F00)
        {
            if (fmWr(a, v))
                a26FnLow();
            return;
        }
#endif
        if (a >= hotLo && a <= hotHi)
            a26Hot(a);
        uint8_t *p = wrPg[(a >> 8) & 15];
        if (p != NULL)
            p[a & rdMask[(a >> 8) & 15]] = v;
    }
    else
        a26WrLow(a, v);
}

// The stack and the zero page: the RIOT's RAM, unless it is pointed at the TIA.
static inline uint8_t a26StackRd(uint16_t a)
{
    uint8_t v = (a & 0x80) ? riotRam[a & 0x7F] : a26RdLow(a);
    if (arOn)
        a26ArTick();
    if (feArm)
        a26Fe(v);
    if (ct == CT_FE && a == 0x1FE)
        feArm = true;
    return v;
}

static inline void a26StackWr(uint16_t a, uint8_t v)
{
    if (arOn)
        a26ArTick();
    if (a & 0x80)
        riotRam[a & 0x7F] = v;
    else
        a26WrLow(a, v);
    if (ct == CT_FE && a == 0x1FE)
        feArm = true;
}

static inline uint8_t a26ZpRd(uint8_t z)
{
    if (arOn)
        a26ArTick();
    return (z & 0x80) ? riotRam[z & 0x7F] : a26RdLow(z);
}

#define S6_HOT              A26_HOT
#define S6_RD(a)            a26Rd(a)
#define S6_WR(a, v)         a26Wr(a, v)
#define S6_STACK_RD(a)      a26StackRd(a)
#define S6_STACK_WR(a, v)   a26StackWr(a, v)
#define S6_ZP_RD(z)         a26ZpRd(z)
#define S6_PAGEX(a)         if (arOn) (void)a26ArRd(a)        // The Supercharger counts it.
#define S6_MORE
#include "m6502.inl"

static void A26_HOT a26DpcMusic(void)                           // The voices' counters, as the oscillator went on.
{
    uint32_t d = a26Now() - dpcAt;
    dpcAt = a26Now();
    if (d > 100000)
        d = 100000;
    uint32_t c = d * DPC_HZ + dpcFrac, n = c / DPC_CPU_HZ;
    dpcFrac = c % DPC_CPU_HZ;
    if (n == 0)
        return;
    for (int x = 5; x < 8; x++)
    {
        if (!dpcMus[x - 5])
            continue;
        int lo = 0;
        if (dpcTop[x] != 0)
        {
            lo = (int)(dpcCnt[x] & 0xFF) - (int)(n % ((uint32_t)dpcTop[x] + 1));
            if (lo < 0)
                lo += dpcTop[x] + 1;
        }
        if (lo <= dpcBot[x])
            dpcFlag[x] = 0x00;
        else if (lo <= dpcTop[x])
            dpcFlag[x] = 0xFF;
        dpcCnt[x] = (uint16_t)((dpcCnt[x] & 0x700) | (uint16_t)lo);
    }
}


// A load: [n] 8K of pages, then 256 bytes: the start, the banks, the pages, ..., its number, ...; at 10 where each
// page goes (bits 1-0 the bank, 4-2 the page). Then on at the start, as the BIOS would be: an NOP is read.
static uint8_t a26ArLoad(uint8_t n)
{
    int img = 0;
    for (int i = 0; i < arLoads; i++)
    {
        if (rom[(uint32_t)i * 8448 + 8192 + 5] == n)
        {
            img = i;
            break;
        }
    }
    const uint8_t *l = rom + (uint32_t)img * 8448, *h = l + 8192;
    for (int j = 0; j < h[3] && j < 32; j++)
    {
        uint8_t at = h[16 + j];
        if ((at & 3) < 3)
            memcpy(cram + (uint32_t)(at & 3) * 0x800 + (uint32_t)((at >> 2) & 7) * 256, l + (uint32_t)j * 256, 256);
    }
    riotRam[0]    = h[2];                                       // Where the BIOS leaves them.
    riotRam[0x7E] = h[0];
    riotRam[0x7F] = h[1];
    arLeft = 0;
    a26ArCfg(h[2]);
    s6PC = (uint16_t)(h[0] | (h[1] << 8));
    debugf("NabuA26: load %d (%d), at %04X, banks %02X\r\n", img, n, s6PC, h[2]);
    return 0xEA;
}

// ---------------------------------------------------------------------------
// The TIA's picture
// ---------------------------------------------------------------------------
static const uint8_t copyMask[8] = { 1, 3, 5, 7, 9, 1, 13, 1 };     // NUSIZ: which of the copies at 0, 16, 32, 64.
static const uint8_t copyOff[4]  = { 0, 16, 32, 64 };

static void A26_HOT a26Paint(int s, int w, int x0, int x1, uint8_t bit)
{
    s %= 160;
    for (int i = 0; i < w; i++)
    {
        int x = s + i;
        if (x >= 160)
            x -= 160;
        if (x >= x0 && x < x1)
            lnObj[x] |= bit;
    }
}

static void A26_HOT a26Player(int p, int x0, int x1)
{
    uint8_t g = grp[p][vdelp[p] ? 1 : 0];
    if (g == 0)
        return;
    int     mode = nusiz[p] & 7, sh = mode == 5 ? 1 : mode == 7 ? 2 : 0;
    uint8_t cm = copyMask[mode], bit = (uint8_t)(O_P0 << p);
    if (tiaTail[p] > -100)
    {
        for (int i = 0; i < (8 << sh); i++)
        {
            int b = i >> sh, x = tiaTail[p] + i;
            if (x >= x0 && x < x1 && (refp[p] ? (g >> b) & 1 : (g >> (7 - b)) & 1))
                lnObj[x] |= bit;
        }
    }
    for (int c = 0; c < 4; c++)
    {
        if (!(cm & (1 << c)) || (c == 0 && tiaLate[p]))
            continue;
        int s = tiaPos[p] + copyOff[c] + (sh ? 1 : 0);          // The wide ones start a pixel later.
        for (int i = 0; i < (8 << sh); i++)
        {
            int b = i >> sh;
            if (refp[p] ? (g >> b) & 1 : (g >> (7 - b)) & 1)
            {
                int x = (s + i) % 160;
                if (x >= x0 && x < x1)
                    lnObj[x] |= bit;
            }
        }
    }
}

static void A26_HOT a26Missile(int m, int x0, int x1)
{
    if (!enam[m] || resmp[m])
        return;
    int     mode = nusiz[m] & 7, w = 1 << ((nusiz[m] >> 4) & 3);
    uint8_t cm = copyMask[mode];
    for (int c = 0; c < 4; c++)
    {
        if ((cm & (1 << c)) && !(c == 0 && tiaLate[2 + m]))
            a26Paint(tiaPos[2 + m] + copyOff[c], w, x0, x1, (uint8_t)(O_M0 << m));
    }
}

// Pixels x0 to x1 with the TIA as it is.
static void A26_HOT a26Draw(int x0, int x1)
{
    for (int x = x0; x < x1; x++)
        lnObj[x] = (uint8_t)(((pf40 >> (x >> 2)) & 1) << 5);
    a26Player(0, x0, x1);
    a26Player(1, x0, x1);
    a26Missile(0, x0, x1);
    a26Missile(1, x0, x1);
    if (vdelbl ? enbl[1] : enbl[0])
        a26Paint(tiaPos[4], 1 << ((ctrlpf >> 4) & 3), x0, x1, O_BL);

    const uint8_t *cat = (ctrlpf & 4) ? catPfp : catNorm;
    bool    score = (ctrlpf & 6) == 2;
    uint8_t cols[5] = { colu[3], colu[0], colu[1], colu[2], colu[2] };
    uint16_t c = 0;
    for (int x = x0; x < x1; x++)
    {
        if (score)
            cols[3] = x < 80 ? colu[0] : colu[1];
        uint8_t o = lnObj[x];
        c |= cxTab[o];
        lnCol[x] = cols[cat[o]];
    }
    cx |= c;
    if (vblank & 2)
        memset(lnCol + x0, 0, (size_t)(x1 - x0));
    else
        lineLit = true;
    if (hmBlank && x0 < 8)
        memset(lnCol + x0, 0, (size_t)((x1 < 8 ? x1 : 8) - x0));
}

static void A26_HOT a26Catch(int to)
{
    if (to > 160)
        to = 160;
    if (to > tiaX)
    {
        a26Draw(tiaX, to);
        tiaX = to;
    }
}

static void a26Pf(void)
{
    uint32_t p1 = 0, l, r;
    for (int i = 0; i < 8; i++)                                 // PF0 and PF2 are drawn from bit 0, PF1 from bit 7.
        p1 |= (uint32_t)((pf[1] >> i) & 1) << (7 - i);
    l = r = (uint32_t)(pf[0] >> 4) | (p1 << 4) | ((uint32_t)pf[2] << 12);
    if (ctrlpf & 1)
    {
        r = 0;
        for (int i = 0; i < 20; i++)
            r |= ((l >> i) & 1) << (19 - i);
    }
    pf40 = (uint64_t)l | ((uint64_t)r << 20);
}

// ---------------------------------------------------------------------------
// The TIA's and the RIOT's registers
// ---------------------------------------------------------------------------
// It counts down at the next clock, then every 1, 8, 64 or 1024; past 0, at every clock.
static inline bool a26TimerPast(uint32_t d)
{
    return d >= 1 + ((uint32_t)timInit << timShift);
}

static uint8_t A26_HOT a26Timer(void)
{
    uint32_t d = a26Now() - timAt;
    if (d == 0)
        return timInit;
    if (!a26TimerPast(d))
        return (uint8_t)(timInit - 1 - ((d - 1) >> timShift));
    return (uint8_t)(0xFF - (d - 1 - ((uint32_t)timInit << timShift)));
}

static uint8_t A26_HOT a26Paddle(int i)
{
    if (dumping || !padMode)
        return 0x00;
    int lines = (int)((a26Now() - dumpOff) / A26_CYC);
    return lines >= 1 + padPos[i & 1] * 3 / 4 ? 0x80 : 0x00;
}

static uint8_t A26_HOT a26RdLow(uint16_t a)
{
    if (ct == CT_UA && ((a & 0x12FF) == 0x0220 || (a & 0x12FF) == 0x0240))
        a26Bank((a >> 6) & 1);
    else if (ct == CT_0840 && (a & 0x1800) == 0x0800)
        a26Bank((a >> 6) & 1);
    if (!(a & 0x80))                                            // The TIA. Bits 5-0: what was on the bus.
    {
        int     r = a & 0x0F;
        uint8_t v = a & 0x3F;
        if (r < 8)
            return (uint8_t)(v | (((cx >> (r * 2)) & 3) << 6));
        if (r < 12)
        {
            if (r < 10)
                padReads++;
            return (uint8_t)(v | a26Paddle(r - 8));
        }
        if (r < 14)
        {
            int  p = r - 12;
            bool down = padMode ? false : fire[p];
            if (inLatch)
                down = fireLatch[p] = fireLatch[p] || down;
            return (uint8_t)(v | (down ? 0 : 0x80));
        }
        return v;
    }
    if (!(a & 0x200))
        return riotRam[a & 0x7F];
    if (a & 4)
    {
        bool past = a26TimerPast(a26Now() - timAt);
        if (a & 1)
            return past ? 0x80 : 0x00;                          // TIMINT.
        uint8_t v = a26Timer();
        if (past)                                               // Read past 0: on again from here at its interval.
        {
            timInit = v;
            timAt   = a26Now();
        }
        return v;
    }
    switch (a & 3)
    {
        case 0:  return (uint8_t)((swcha & ~swacnt) | (swaOut & swacnt));
        case 1:  return swacnt;
        case 2:  return (uint8_t)((swchb & ~swbcnt) | (swbOut & swbcnt));
        default: return swbcnt;
    }
}

// An object placed in the blank at a line's start, the next line's too if the CPU is there already.
static inline bool a26InBlank(void)  { return s6Cyc * 3 < 68 || s6Cyc >= A26_CYC; }
static int a26Pulses(int i)                                     // What a late HMOVE has yet to move it then: one each 4 clocks.
{
    if (!hmLate || hmLast == (s6Cyc >= A26_CYC))                 // Not in the line before.
        return 0;
    int n = 8 + tiaHm[i] - ((s6Cyc >= A26_CYC ? s6Cyc - A26_CYC : s6Cyc) * 3 + 3) / 4;
    return n > 0 ? n : 0;
}

static void A26_HOT a26Tia(int r, uint8_t v)
{
    int xw = s6Cyc * 3 - 68;                                    // The pixel of the colour clock that it is written at.

    if (r != 0x02 && r != 0x15 && r != 0x16 && r != 0x17 && r != 0x18 && r != 0x19 && r != 0x1A)
        a26Catch(xw + ((r >= 0x1B && r <= 0x1F) || r == 0x0B || r == 0x0C));    // Pictures change a pixel later.
    switch (r)
    {
        case 0x00:
            if ((v & 2) && !vsync)
                vsyncDue = true;
            vsync = (v & 2) != 0;
            break;
        case 0x01:
            if ((vblank & 0x80) && !(v & 0x80))
                dumpOff = a26Now();
            dumping = (v & 0x80) != 0;
            if (dumping)
                dumpSeen = 120;
            inLatch = (v & 0x40) != 0;
            if (!inLatch)
                fireLatch[0] = fireLatch[1] = false;
            vblank = v;
            break;
        case 0x02:                                              // WSYNC: till the line's end.
            s6Cyc = (s6Cyc <= A26_CYC) ? A26_CYC : 2 * A26_CYC;
            break;
        case 0x04: case 0x05: nusiz[r - 4] = v; break;
        case 0x06: case 0x07: case 0x08: case 0x09: colu[r - 6] = v >> 1; break;
        case 0x0A: ctrlpf = v; a26Pf(); break;
        case 0x0B: case 0x0C: refp[r - 0x0B] = (v & 8) != 0; break;
        case 0x0D: case 0x0E: case 0x0F: pf[r - 0x0D] = v; a26Pf(); break;
        case 0x10: case 0x11:
        {
            int p = r - 0x10, mode = nusiz[p] & 7, sh = mode == 5 ? 1 : mode == 7 ? 2 : 0;
            tiaTail[p] = -100;                                  // A copy that is being drawn is drawn to its end. It is begun
            for (int c = 0; c < 4 && xw >= 0; c++)              // 5 clocks before; placed in the first 4, it begins again.
            {
                int s = (tiaPos[p] + copyOff[c] + (sh ? 1 : 0)) % 160;
                if ((copyMask[mode] & (1 << c)) && !(c == 0 && tiaLate[p]) && xw >= s - 5 && xw < s + (8 << sh))
                    tiaTail[p] = (int16_t)(xw < s - 1 ? xw + 5 : s);
            }
            tiaLate[p] = xw + 5 >= 160 ? 2 : 1;
            tiaPos[p]  = (uint8_t)((a26InBlank() ? 163 - a26Pulses(p) : xw + 5) % 160);
            break;
        }
        case 0x12: case 0x13: case 0x14:
            if (r != 0x14)                                      // The ball comes at once.
                tiaLate[r - 0x10] = xw + 4 >= 160 ? 2 : 1;
            tiaPos[r - 0x10] = (uint8_t)((a26InBlank() ? 162 - a26Pulses(r - 0x10) : xw + 4) % 160);
            break;
        case 0x15: case 0x16: audc[r - 0x15] = v & 15; sndDirty = true; break;
        case 0x17: case 0x18: audf[r - 0x17] = v & 31; sndDirty = true; break;
        case 0x19: case 0x1A: audv[r - 0x19] = v & 15; sndDirty = true; break;
        case 0x1B: grp[0][0] = v; grp[1][1] = grp[1][0]; break;
        case 0x1C: grp[1][0] = v; grp[0][1] = grp[0][0]; enbl[1] = enbl[0]; break;
        case 0x1D: case 0x1E: enam[r - 0x1D] = (v & 2) != 0; break;
        case 0x1F: enbl[0] = (v & 2) != 0; break;
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: tiaHm[r - 0x20] = (int8_t)((int8_t)v >> 4); break;
        case 0x25: case 0x26: vdelp[r - 0x25] = (v & 1) != 0; break;
        case 0x27: vdelbl = (v & 1) != 0; break;
        case 0x28: case 0x29:
        {
            int m = r - 0x28, mode = nusiz[m] & 7;
            if (resmp[m] && !(v & 2))                           // Let go: where the player's middle is.
                tiaPos[2 + m] = (uint8_t)((tiaPos[m] + (mode == 5 ? 6 : mode == 7 ? 10 : 3)) % 160);
            resmp[m] = (v & 2) != 0;
            break;
        }
        case 0x2A:                                              // HMOVE: at once. Early in the line, a black bar.
            for (int i = 0; i < 5; i++)
                tiaPos[i] = (uint8_t)((tiaPos[i] - tiaHm[i] - (s6Cyc >= 73 && s6Cyc < A26_CYC ? 8 : 0) + 160) % 160);     // Late: 8 more.
            if (s6Cyc >= 73 && s6Cyc < A26_CYC)
                hmLate = true;
            else if (s6Cyc >= A26_CYC)
                hmNext = true;
            if (xw < 0)
                hmBlank = true;
            break;
        case 0x2B: memset(tiaHm, 0, sizeof(tiaHm)); break;
        case 0x2C: cx = 0; break;
        default: break;
    }
}

static void A26_HOT a26WrLow(uint16_t a, uint8_t v)
{
    if (ct == CT_UA && ((a & 0x12FF) == 0x0220 || (a & 0x12FF) == 0x0240))
        a26Bank((a >> 6) & 1);
    else if (ct == CT_0840 && (a & 0x1800) == 0x0800)
        a26Bank((a >> 6) & 1);
    if (!(a & 0x80))
    {
        if ((ct == CT_3F || ct == CT_3E) && (a & 0x3F) == 0x3F)
            a26Bank(v % (romSize / 0x800));
        else if (ct == CT_3E && (a & 0x3F) == 0x3E)            // 1K of RAM: read at 1000, written at 1400.
        {
            a26Ram(0, 4, 4, ((uint32_t)v & 31) * 0x400);
            bankNow = 0x80 | (v & 31);
        }
        a26Tia(a & 0x3F, v);
        return;
    }
    if (!(a & 0x200))
    {
        riotRam[a & 0x7F] = v;
        return;
    }
    if (a & 4)
    {
        if (a & 0x10)                                           // The timer: 1, 8, 64 or 1024 clocks.
        {
            static const uint8_t shift[4] = { 0, 3, 6, 10 };
            timInit  = v;
            timShift = shift[a & 3];
            timAt    = a26Now();
            timSeen  = false;
        }
        return;
    }
    switch (a & 3)
    {
        case 0: swaOut = v; break;
        case 1: swacnt = v; break;
        case 2: swbOut = v; break;
        default: swbcnt = v; break;
    }
}

// ---------------------------------------------------------------------------
// Lines and frames
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// A TMS9918A
// ---------------------------------------------------------------------------
// Colour i of the palette (NTSC or PAL) as 0xRRGGBB; on a green screen (a26Green, the plugin's setting) its
// brightness in a phosphor's green.
static bool a26Green;
static uint32_t a26Rgb(int i)
{
    uint32_t c = pal ? a26Pal[i] : a26Ntsc[i];
    if (!a26Green)
        return c;
    uint32_t y = (((c >> 16) & 255) * 30 + ((c >> 8) & 255) * 59 + (c & 255) * 11) / 100;
    return ((y * 0x30 / 255) << 16) | (y << 8) | (y * 0x40 / 255);
}

static void a26PicColours(void)
{
    for (int i = 0; i < 128; i++)
    {
        uint32_t c = a26Rgb(i);
        picRgb[i]  = (uint16_t)((((c >> 20) & 15) << 8) | (((c >> 12) & 15) << 4) | ((c >> 4) & 15));
    }
    picRgbNew = true;
}

static void a26TmsColours(void)
{
    for (int i = 0; i < 128; i++)
    {
        uint32_t c = a26Rgb(i), best = 0xFFFFFFFF;
        int      r = (int)((c >> 16) & 255), g = (int)((c >> 8) & 255), b = (int)(c & 255);
        if (a26Green)                                   // Its brightness: black, then the three greens (all
        {                                               // bright: the nearest would be one of them for most).
            tmsOf[i] = (uint8_t)(g < 40 ? 1 : g < 100 ? 12 : g < 160 ? 2 : 3);
            continue;
        }
        for (int k = 1; k < 16; k++)
        {
            uint16_t t = tmsColours[k];
            int dr = r - (int)((t >> 8) * 17), dg = g - (int)(((t >> 4) & 15) * 17), db = b - (int)((t & 15) * 17);
            uint32_t d = (uint32_t)(3 * dr * dr + 4 * dg * dg + 2 * db * db);
            if (d < best)
            {
                best     = d;
                tmsOf[i] = (uint8_t)k;
            }
        }
    }
    for (int a = 0; a < 16; a++)
    {
        for (int b = 0; b < 16; b++)
        {
            uint16_t x = tmsColours[a], y = tmsColours[b];
            int dr = (int)(x >> 8) - (int)(y >> 8), dg = (int)((x >> 4) & 15) - (int)((y >> 4) & 15), db = (int)(x & 15) - (int)(y & 15);
            int d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
            tmsDist[a * 16 + b] = (uint8_t)(d > 255 ? 255 : d);
        }
    }
    tmsDirty = true;
    tmsSame  = 0;
}

// The last whole frame, its 192 lines in the middle of the 240.
// Line r of the last whole frame. A FujiNet's text of 36 columns has half of each letter in one frame and half in the next:
// both, where either is not the line's background (what most of it is).
static const uint8_t *a26FrameRow(int r)
{
    const uint8_t *a = a26Frame[frDone][r];
#ifdef A26_FUJI
    static uint8_t both[160];
    if (mbOn && fm.k36 != NULL)
    {
        const uint8_t *b = a26Frame[frDone ^ 1][r];
        uint8_t        most = 0;
        int            n = 0;
        if (memcmp(a, b, 160) == 0)
            return a;
        for (int x = 0; x < 160; x++)
        {
            if (n == 0)
                most = a[x];
            n += a[x] == most ? 1 : -1;
        }
        for (int x = 0; x < 160; x++)
            both[x] = a[x] == most ? b[x] : a[x];
        return both;
    }
#endif
    return a;
}

static void a26TmsBuild(void)
{
    int top = winStart + (PIC_LINES - TMS_H) / 2;
    for (int y = 0; y < TMS_H; y++)
    {
        int            r = top + y;
        const uint8_t *s = r >= 0 && r < frDoneLines && r < A26_FH ? a26FrameRow(r) : NULL;
        for (int cx = 0; cx < 32; cx++)
        {
            uint8_t px[8], n[16] = { 0 }, a = 1, b = 0, pat = 0;
            for (int i = 0; i < 8; i++)
            {
                px[i] = s != NULL ? tmsOf[s[xMap[cx * 8 + i]]] : 1;
                n[px[i]]++;
            }
            for (int k = 1; k < 16; k++)
            {
                if (n[k] > n[a])
                    a = (uint8_t)k;
            }
            for (int k = 1; k < 16; k++)
            {
                if (k != a && n[k] > 0 && (b == 0 || n[k] > n[b]))
                    b = (uint8_t)k;
            }
            if (b == 0)
                b = a;
            else
            {
                for (int i = 0; i < 8; i++)
                {
                    if (px[i] == a || (px[i] != b && tmsDist[px[i] * 16 + a] < tmsDist[px[i] * 16 + b]))
                        pat |= (uint8_t)(0x80 >> i);
                }
            }
            unsigned at = (unsigned)(((y >> 3) * 32 + cx) * 8 + (y & 7));
            tmsWant[at]             = pat;
            tmsWant[TMS_BYTES + at] = (uint8_t)((a << 4) | b);
        }
    }
    tmsDirty = true;
    tmsSame  = 0;
}

// A byte that differs to the VDP, if there is one: false if not.
static bool A26_HOT a26TmsSend(t_Z80CPU *cpu)
{
    if (!tmsDirty)
        return false;
    unsigned i = tmsAt;
    for (int n = 0; n < 512; n++, i++)
    {
        if (i >= 2 * TMS_BYTES)
            i = 0;
        if (tmsWant[i] == tmsHas[i])
        {
            if (++tmsSame >= 2 * TMS_BYTES)                     // All of them: the VDP has the picture.
            {
                tmsAt    = (uint16_t)i;
                tmsDirty = false;
                return false;
            }
            continue;
        }
        tmsSame = 0;
        unsigned a = i < TMS_BYTES ? i : TMS_COLOURS + i - TMS_BYTES;
        if (!tmsAddr || tmsNext != a)
        {
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)a);
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)((a >> 8) | 0x40));
            tmsAddr = true;
        }
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, tmsWant[i]);
        tmsHas[i] = tmsWant[i];
        tmsNext   = (uint16_t)(a + 1);
        tmsAt     = (uint16_t)(i + 1);
        return true;
    }
    tmsAt = (uint16_t)i;
    return true;
}

static void a26TmsStart(t_Z80CPU *cpu)
{
    static const uint8_t regs[8] = { 0x02, 0xC0, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };
    uint8_t *at = NMSX_CART(cpu) + A26_CART_MAX + A26_FRAMES;

    tmsWant = at;
    tmsHas  = at + 2 * TMS_BYTES;
    tmsOf   = at + 4 * TMS_BYTES;
    tmsDist = tmsOf + 128;
    memset(tmsWant, 0, 2 * TMS_BYTES);
    memset(tmsHas, 0, 2 * TMS_BYTES);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x80);   // Blank while VRAM is cleared.
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x81);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x00);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x40);
    for (unsigned a = 0; a < 0x3800; a++)
    {
        uint8_t v = 0;
        if (a >= TMS_NAMES && a < TMS_NAMES + 768)
            v = (uint8_t)(a - TMS_NAMES);
        else if (a == TMS_NAMES + 768)
            v = 0xD0;                                           // No sprites.
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, v);
    }
    for (int i = 0; i < 8; i++)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, regs[i]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | i));
    }
    tmsAt    = tmsNext = tmsSame = 0;
    tmsAddr  = false;
    tmsY     = tmsLate = 0;
    a26TmsColours();
    tmsDirty = false;
#ifndef NABU_HOST
    tmsBase   = time_us_64();
    tmsLine   = 0;
    tmsByteAt = 0;
#endif
}

static void A26_HOT a26FrameEnd(void)
{
    frDoneLines = frLines;
    frDone      = frCur;
    frCur      ^= 1;
    frReady     = true;
    if (frTop >= 0 && frBot - frTop >= 16)                     // Which 240 lines: those that are lit, in the middle.
    {
        int n    = frBot - frTop + 1;
        int want = n <= PIC_LINES ? frTop - (PIC_LINES - n) / 2 : frTop + (n - PIC_LINES) / 2;
        if (want < 0)
            want = 0;
        if (want == winWant)
        {
            if (winHold < 1000)
                winHold++;
        }
        else
        {
            winWant = want;
            winHold = 0;
        }
        if (winFirst || winHold == 6)                           // The same for a while: not a frame that is odd.
        {
            winStart = want;
            winFirst = false;
        }
    }
    bool isPal = frLines > A26_PAL_LINES;
    if (isPal != pal)
    {
        if (++palCount >= 30)
        {
            pal      = isPal;
            palCount = 0;
            a26PicColours();
            if (tms)
                a26TmsColours();
        }
    }
    else
        palCount = 0;
    frLines = 0;
    frTop   = frBot = -1;
}

static void A26_HOT a26Scanline(void)
{
#ifdef A26_FUJI
    if (mbOn)
        fmDraw();
#endif
    s6Run(A26_CYC);
    a26Catch(160);
    if (frLines < A26_FH)
        memcpy(a26Frame[frCur][frLines], lnCol, 160);
    if (lineLit)
    {
        if (frTop < 0)
            frTop = frLines;
        frBot = frLines;
    }
    frLines++;
    if (vsyncDue || frLines >= A26_LOST)
    {
        vsyncDue = false;
        a26FrameEnd();
    }
    tiaX    = 0;
    tiaTail[0] = tiaTail[1] = -100;
    for (int i = 0; i < 4; i++)
        if (tiaLate[i] != 0)
            tiaLate[i]--;
    hmBlank = hmNext;
    hmNext  = lineLit = false;
    if (hmLate && hmLast)
        hmLate = false;
    hmLast  = hmLate;
    s6Cyc  -= A26_CYC;
    a26Base += A26_CYC;
}

// The last whole frame into the picture.
static void a26Show(void)
{
    for (int y = 0; y < PIC_LINES; y++)
    {
        int      r = winStart + y;
        uint8_t *d = picBuf[y];
        if (r >= frDoneLines || r >= A26_FH)
        {
            memset(d, 0, 256);
            continue;
        }
        const uint8_t *s = a26FrameRow(r);
        for (int x = 0; x < 256; x++)
            d[x] = s[xMap[x]];
    }
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
static void a26Sound(t_Z80CPU *cpu)
{
    static const uint8_t level[16] = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15 };
    uint8_t  mixer = 0x3F, noise = 0xFF, noiseLev = 0;
    bool     mus = ct == CT_DPC && (dpcMus[0] || dpcMus[1] || dpcMus[2]), bUsed = false;

    for (int i = 0; i < 2; i++)
    {
        if (mus && (i == 0 || audv[1] == 0 || audc[1] == 0 || audc[1] == 11))
            continue;                                           // Channel 0 is the voices' sum: they are A, B, C.
        if (i == 1)
            bUsed = true;
        uint32_t ticks;                                         // Of 31.4 kHz (the colour clock / 114) that it repeats in.
        uint8_t  lev = level[audv[i]];
        bool     isNoise = false;
        uint32_t f = (uint32_t)audf[i] + 1;
        switch (audc[i])
        {
            case 0: case 11:    lev = 0; ticks = 1; break;
            case 1:             ticks = 15 * f; break;
            case 2:             ticks = 225 * f; break;
            case 3: case 8:     isNoise = true; ticks = f; break;
            case 4: case 5:     ticks = 2 * f; break;
            case 6: case 10:    ticks = 31 * f; break;
            case 7: case 9:     ticks = 31 * f; break;
            case 12: case 13:   ticks = 6 * f; break;
            case 14:            ticks = 93 * f; break;
            default:            ticks = 186 * f; break;
        }
        if (isNoise)
        {
            uint32_t n = ticks * 57 / 16;
            if (lev > noiseLev)
            {
                noiseLev = lev;
                noise    = (uint8_t)(n < 1 ? 1 : n > 31 ? 31 : n);
            }
            if (lev != 0)
                mixer &= (uint8_t)~(8 << i);
        }
        else
        {
            uint32_t p = ticks * 57 / 16;                       // The AY's period: 1.79 MHz / 16.
            while (p > 4095)
                p >>= 1;                                        // An octave up.
            if (p < 8)
                lev = 0;                                        // Too high to hear.
            if (lev != 0)
            {
                mixer &= (uint8_t)~(1 << i);
                NabuConsole_Psg(cpu, (uint8_t)(i * 2), (uint8_t)p);
                NabuConsole_Psg(cpu, (uint8_t)(i * 2 + 1), (uint8_t)(p >> 8));
            }
        }
        NabuConsole_Psg(cpu, (uint8_t)(8 + i), lev);
    }
    if (noise != 0xFF)
        NabuConsole_Psg(cpu, 6, noise);
    uint8_t levC = 0;
    for (int v = 0; mus && v < 3; v++)
    {
        int ch = v == 0 ? 0 : v == 1 ? 1 : 2;
        if (ch == 1 && bUsed)
            continue;
        uint8_t lev = 0;
        if (dpcMus[v] && dpcTop[5 + v] != 0 && dpcBot[5 + v] < dpcTop[5 + v])
        {
            uint32_t p = ((uint32_t)dpcTop[5 + v] + 1) * 179 / 32;     // 1.79 MHz / 16 / (20 kHz / (top + 1)).
            NabuConsole_Psg(cpu, (uint8_t)(ch * 2), (uint8_t)p);
            NabuConsole_Psg(cpu, (uint8_t)(ch * 2 + 1), (uint8_t)(p >> 8));
            mixer &= (uint8_t)~(1 << ch);
            lev = v == 0 ? 12 : 13;
        }
        if (ch == 2)
            levC = lev;
        else
            NabuConsole_Psg(cpu, (uint8_t)(8 + ch), lev);
    }
    NabuConsole_Psg(cpu, 10, levC);
    NabuConsole_Psg(cpu, 7, (uint8_t)(0x40 | mixer));           // The NABU's directions: A out, B in.
}

// ---------------------------------------------------------------------------
// Controls
// ---------------------------------------------------------------------------
static void a26Controls(void)
{
    uint8_t p[2] = { NabuConsole_NesPad(0), NabuConsole_NesPad(1) };

    if (padReads >= 16)                                         // A paddle is read as its capacitor charges: often.
        padSeen = 120;
    else if (padSeen > 0)
        padSeen--;
    padReads = 0;
    if (dumpSeen > 0)
        dumpSeen--;
    padMode = padSeen > 0 && dumpSeen > 0;                      // It reads paddles.
    swcha   = 0xFF;
    for (int i = 0; i < 2; i++)
    {
        fire[i] = (p[i] & 0x03) != 0;
        if (padMode)
        {
            int d = (p[i] & 0x40) ? 1 : (p[i] & 0x80) ? -1 : 0;     // Left: the knob anticlockwise.
            padHeld[i] = d != 0 ? padHeld[i] + 1 : 0;
            int n = (int)padPos[i] + d * (padHeld[i] > 12 ? 6 : 3);
            padPos[i] = (uint8_t)(n < 0 ? 0 : n > 255 ? 255 : n);
            if (fire[i])
                swcha &= (uint8_t)~(0x80 >> i);                 // The paddles' buttons.
            continue;
        }
        uint8_t s = 0;
        if (p[i] & 0x10) s |= 1;                                // Up, down, left, right.
        if (p[i] & 0x20) s |= 2;
        if (p[i] & 0x40) s |= 4;
        if (p[i] & 0x80) s |= 8;
        swcha &= (uint8_t)~(s << (i == 0 ? 4 : 0));
    }
    swchb = (uint8_t)((swchb | 3) & ~(((p[0] & 0x08) ? 1 : 0) | ((p[0] & 0x04) ? 2 : 0)));     // Reset, Select.
    for (int k = 1; k <= 3; k++)
    {
        bool on = NabuConsole_Digit(k);
        if (on && !keyWas[k])
            swchb ^= k == 1 ? 0x40 : k == 2 ? 0x80 : 0x08;      // Difficulties, colour.
        keyWas[k] = on;
    }
}

// ---------------------------------------------------------------------------
// The F18A's lines
// ---------------------------------------------------------------------------
static void A26_HOT a26TmsLine(t_Z80CPU *cpu)
{
    a26Scanline();
    if (++tmsY >= 262)
        tmsY = 0;
    if (sndDirty && (tmsY & 31) == 0)
    {
        sndDirty = false;
        a26Sound(cpu);
    }
    if (tmsY == 0)
    {
        a26Controls();
        a26Frames++;
        if (frReady && (!tmsDirty || ++tmsLate >= 3))           // A new one when the last is there.
        {
            a26TmsBuild();
            frReady = false;
            tmsLate = 0;
        }
#ifdef NABU_HOST
        NabuHost_A26Frame();
#endif
    }
#ifdef NABU_HOST
    for (int i = 0; i < TMS_LINE_PER; i++)
        (void)a26TmsSend(cpu);
#endif
}

void A26_HOT NabuA26_Line(t_Z80CPU *cpu)
{
    if (a26On && tms)
    {
        a26TmsLine(cpu);
        return;
    }
    if (!a26On || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    a26Scanline();
    if (sndDirty && (picY & 31) == 0)
    {
        sndDirty = false;
        a26Sound(cpu);
    }
    if (picY == 240)
    {
        bool due = PIC_DUE();
        if (frReady && due)
        {
            a26Show();
            frReady = false;
        }
        a26Frames++;
        if (due)
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_A26Frame();
#endif
    }
    if (picY == 0)
        a26Controls();
}

#ifndef NABU_HOST
void A26_HOT NabuA26_Run(t_Z80CPU *cpu)
{
    NabuA26_Line(cpu);
    if (!tms)
    {
        picPace();
        return;
    }
    tmsLine++;                                                  // 262 lines in 16.688 ms; bytes for the VDP till then.
    uint64_t now = time_us_64(), due = tmsBase + (uint64_t)tmsLine * 16688u / 262u;
    if (now > due + 50000)                                      // Too late to catch up.
    {
        tmsBase = now;
        tmsLine = 0;
        due     = now;
    }
    while ((now = time_us_64()) < due)
    {
        if (now >= tmsByteAt && a26TmsSend(cpu))
            tmsByteAt = now + TMS_BYTE_US;
    }
}
#endif

// ---------------------------------------------------------------------------
// What the cartridge is
// ---------------------------------------------------------------------------
static int a26Count(const uint8_t *r, uint32_t size, const uint8_t *sig, int len)
{
    int n = 0;
    for (uint32_t i = 0; i + (uint32_t)len <= size; i++)
    {
        if (memcmp(r + i, sig, (size_t)len) == 0)
            n++;
    }
    return n;
}

static bool a26Any(const uint8_t *r, uint32_t size, const uint8_t (*sig)[5], int n, int len)
{
    for (int i = 0; i < n; i++)
    {
        if (a26Count(r, size, sig[i], len) > 0)
            return true;
    }
    return false;
}

// A Superchip's RAM: each 4K bank's first 128 bytes are its next 128 (both are where the RAM is).
static bool a26IsSc(const uint8_t *r, uint32_t size)
{
    for (uint32_t b = 0; b + 0x1000 <= size; b += 0x1000)
    {
        if (memcmp(r + b, r + b + 128, 128) != 0)
            return false;
    }
    return true;
}

static int a26Kind(const uint8_t *r, uint32_t size, bool *withSc)
{
    static const uint8_t e0[][5] = { { 0x8D, 0xE0, 0x1F }, { 0x8D, 0xE0, 0x5F }, { 0x8D, 0xE9, 0xFF }, { 0x0C, 0xE0, 0x1F },
                                     { 0xAD, 0xE0, 0x1F }, { 0xAD, 0xE9, 0xFF }, { 0xAD, 0xED, 0xFF }, { 0xAD, 0xF3, 0xBF } };
    static const uint8_t fe[][5] = { { 0x20, 0x00, 0xD0, 0xC6, 0xC5 }, { 0x20, 0xC3, 0xF8, 0xA5, 0x82 },
                                     { 0xD0, 0xFB, 0x20, 0x73, 0xFE }, { 0x20, 0x00, 0xF0, 0x84, 0xD6 } };
    static const uint8_t e7[][5] = { { 0xAD, 0xE2, 0xFF }, { 0xAD, 0xE5, 0xFF }, { 0xAD, 0xE5, 0x1F }, { 0xAD, 0xE7, 0x1F },
                                     { 0x0C, 0xE7, 0x1F }, { 0x8D, 0xE7, 0xFF }, { 0x8D, 0xE7, 0x1F } };
    static const uint8_t ua[][5] = { { 0x8D, 0x40, 0x02 }, { 0xAD, 0x40, 0x02 }, { 0xBD, 0x1F, 0x02 },
                                     { 0x2C, 0xC0, 0x02 }, { 0x8D, 0xC0, 0x02 }, { 0xAD, 0xC0, 0x02 } };
    static const uint8_t b0840[][5] = { { 0xAD, 0x00, 0x08 }, { 0xAD, 0x40, 0x08 }, { 0x2C, 0x00, 0x08 }, { 0x0C, 0x00, 0x08 },
                                        { 0x0C, 0xFF, 0x0F } };
    static const uint8_t cv[][5] = { { 0x9D, 0xFF, 0xF3 }, { 0x99, 0x00, 0xF4 } };
    static const uint8_t ef[][5] = { { 0x0C, 0xE0, 0xFF }, { 0xAD, 0xE0, 0xFF }, { 0x0C, 0xE0, 0x1F }, { 0xAD, 0xE0, 0x1F } };
    static const uint8_t sta3f[2] = { 0x85, 0x3F }, sta3e[4] = { 0x85, 0x3E, 0xA9, 0x00 };
    bool is3e = a26Count(r, size, sta3e, 4) > 0, is3f = a26Count(r, size, sta3f, 2) >= 2;

    *withSc = false;
    if (size >= 10240 && size <= 10496)                         // 8K, the 2K the fetchers read, (255 bytes).
        return CT_DPC;
    if (size % 8448 == 0 && size > 0)
        return CT_AR;
    if (size == 0x800)
        return a26Any(r, size, cv, 2, 3) ? CT_CV : CT_2K;
    if (size == 0x1000)
        return a26Any(r, size, cv, 2, 3) ? CT_CV : CT_4K;
    if (size == 0x2000)
    {
        if (a26IsSc(r, size)) { *withSc = true; return CT_F8; }
        if (a26Any(r, size, e0, 8, 3)) return CT_E0;
        if (is3e) return CT_3E;
        if (is3f) return CT_3F;
        if (a26Any(r, size, ua, 6, 3)) return CT_UA;
        if (a26Any(r, size, fe, 4, 5)) return CT_FE;
        if (a26Any(r, size, b0840, 5, 3)) return CT_0840;
        return CT_F8;
    }
    if (size == 0x3000)
        return CT_FA;
    if (size == 0x4000)
    {
        if (a26IsSc(r, size)) { *withSc = true; return CT_F6; }
        if (a26Any(r, size, e7, 7, 3)) return CT_E7;
        if (is3e) return CT_3E;
        if (is3f) return CT_3F;
        return CT_F6;
    }
    if (size == 0x8000)
    {
        if (a26IsSc(r, size)) { *withSc = true; return CT_F4; }
        if (is3e) return CT_3E;
        if (is3f) return CT_3F;
        return CT_F4;
    }
    if (size == 0x10000)
    {
        if (is3e) return CT_3E;
        if (is3f) return CT_3F;
        if (a26Any(r, size, ef, 4, 3)) { *withSc = a26IsSc(r, size); return CT_EF; }
        return CT_F0;
    }
    if (size % 0x800 == 0 && size <= A26_CART_MAX && (is3e || is3f))
        return is3e ? CT_3E : CT_3F;
    return -1;
}

const char *NabuA26_Why(const uint8_t *r, uint32_t size)
{
    bool withSc;
#ifdef A26_FUJI
    if (fmKind(r, size) != 0)
        return NULL;
#endif
    if (size == 8195)
        return "The WD bank switching is not supported";
    if (size < 0x800 || a26Kind(r, size, &withSc) < 0)
        return "Not an Atari 2600 cartridge";
    return NULL;
}

bool NabuA26_Supported(const uint8_t *r, uint32_t size)
{
    return NabuA26_Why(r, size) == NULL;
}

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
void NabuA26_Start(t_Z80CPU *cpu, const uint8_t *romIn, uint32_t size, uint8_t *work)
{
    uint8_t cols, vdp;
    int8_t  wide;
    NabuMenu_Screen(&cols, &wide, &vdp);
    tms      = wide >= 0 ? wide != 1 : !NabuF18A_Present(cpu);
    rom      = romIn;
    romSize  = size;
    a26Frame = (uint8_t (*)[A26_FH][160])(void *)(NMSX_CART(cpu) + A26_CART_MAX);
    cram    = work;
    memset(cram, 0, 0x8000);
    ct      = a26Kind(rom, size, &sc);
    if (ct < 0)
        ct = CT_4K;
#ifdef A26_FUJI
    a26Fn   = fmKind(rom, size);
    a26FnOn = false;
    mbOn    = a26Fn != 0;
    if (mbOn)
        fmStart(rom, size);
    if (a26Fn == 1)
    {
        ct = CT_FN;
        sc = false;
    }
#endif
    hotLo   = 0xFFFF;
    hotHi   = 0;
    regHi   = 0x1000;
    feArm   = false;
    arOn    = false;
    a26Rom(0, 16, 0);                                           // Every page somewhere.
    switch (ct)
    {
        case CT_F8: hotLo = 0x1FF8; hotHi = 0x1FF9; a26Bank(1); break;
        case CT_F6: hotLo = 0x1FF6; hotHi = 0x1FF9; a26Bank(0); break;
        case CT_F4: hotLo = 0x1FF4; hotHi = 0x1FFB; a26Bank(0); break;
        case CT_EF: hotLo = 0x1FE0; hotHi = 0x1FEF; a26Bank(15); break;
        case CT_FA: hotLo = 0x1FF8; hotHi = 0x1FFA; a26Bank(2); break;
        case CT_F0: hotLo = 0x1FF0; hotHi = 0x1FF0; a26Bank(15); break;
        case CT_E0:
            hotLo = 0x1FE0; hotHi = 0x1FF7;
            a26E0(0, 4); a26E0(1, 5); a26E0(2, 6);
            a26Rom(12, 4, 7 * 0x400);                           // The last 1K is always there.
            break;
        case CT_E7:
            hotLo = 0x1FE0; hotHi = 0x1FEB;
            a26Rom(8, 8, 0x3800);                               // 1800-1FFF: the last 2K, under the 256 bytes of RAM.
            a26Ram(9, 8, 1, 0x400);
            e7Ram = 0;
            a26Bank(0);
            break;
        case CT_3F: case CT_3E:
            a26Rom(8, 8, size - 0x800);                         // 1800-1FFF: the last 2K.
            a26Bank(0);
            break;
        case CT_DPC:
            hotLo = 0x1FF8; hotHi = 0x1FF9; a26Bank(1);
            regHi  = 0x1080;
            dpcImg = rom + 0x2000;
            memset(dpcTop, 0, sizeof(dpcTop));
            memset(dpcBot, 0, sizeof(dpcBot));
            memset(dpcFlag, 0, sizeof(dpcFlag));
            memset(dpcCnt, 0, sizeof(dpcCnt));
            memset(dpcMus, 0, sizeof(dpcMus));
            dpcRand = 1;
            dpcAt   = dpcFrac = 0;
            break;
        case CT_AR:
        {
            static const uint8_t boot[] = {                     // SEI CLD, 00-FF to 0 (the load in 80: 0), S FF, to the load.
                0x78, 0xD8, 0xA2, 0x00, 0x8A, 0x95, 0x00, 0xE8, 0xD0, 0xFB, 0xCA, 0x9A, 0x4C, 0x50, 0xF8 };
            uint8_t *bios = cram + 0x1800;
            memcpy(bios, boot, sizeof(boot));
            bios[0x050] = 0xEA;
            bios[0x7FC] = bios[0x7FE] = 0x00;
            bios[0x7FD] = bios[0x7FF] = 0xF8;
            arLoads = (int)(size / 8448);
            arOn    = true;
            arLeft  = arHold = 0;
            a26ArCfg(0);
            break;
        }
        case CT_CV:
            a26Rom(8, 8, 0);
            a26Ram(0, 4, 4, 0);                                 // 1K: read at 1000, written at 1400.
            break;
#ifdef A26_FUJI
        case CT_FN:
            a26FnOn = true;
            a26FnLow();
            a26FnHigh();
            break;
#endif
        default:                                                // 2K, 4K, FE, UA, 0840: 4K banks.
            a26Bank(0);
            break;
    }

    memset(riotRam, 0, sizeof(riotRam));
    swacnt = swbcnt = swaOut = swbOut = 0;
    swcha   = 0xFF;
    swchb   = 0x0B;                                             // Colour, the difficulties B.
    timAt   = 0;
    timInit = 0xFF;
    timShift = 10;
    timSeen = false;

    memset(tiaPos, 0, sizeof(tiaPos));
    memset(tiaHm, 0, sizeof(tiaHm));
    memset(tiaLate, 0, sizeof(tiaLate));
    tiaTail[0] = tiaTail[1] = -100;
    hmLate = hmLast = hmNext = false;
    memset(grp, 0, sizeof(grp));
    memset(enbl, 0, sizeof(enbl));
    memset(nusiz, 0, sizeof(nusiz));
    memset(colu, 0, sizeof(colu));
    memset(refp, 0, sizeof(refp));
    memset(enam, 0, sizeof(enam));
    memset(resmp, 0, sizeof(resmp));
    memset(vdelp, 0, sizeof(vdelp));
    memset(pf, 0, sizeof(pf));
    memset(audc, 0, sizeof(audc));
    memset(audf, 0, sizeof(audf));
    memset(audv, 0, sizeof(audv));
    vdelbl  = vsync = dumping = inLatch = false;
    ctrlpf  = vblank = 0;
    pf40    = 0;
    cx      = 0;
    dumpOff = 0;
    fireLatch[0] = fireLatch[1] = false;
    sndDirty = true;
    for (int o = 0; o < 64; o++)
    {
        catNorm[o] = (uint8_t)((o & (O_P0 | O_M0)) ? 1 : (o & (O_P1 | O_M1)) ? 2 : (o & O_PF) ? 3 : (o & O_BL) ? 4 : 0);
        catPfp[o]  = (uint8_t)((o & O_PF) ? 3 : (o & O_BL) ? 4 : (o & (O_P0 | O_M0)) ? 1 : (o & (O_P1 | O_M1)) ? 2 : 0);
        static const uint8_t pairs[16][2] = {           // By register: bit 7's pair, bit 6's.
            { O_M0, O_P1 }, { O_M0, O_P0 }, { O_M1, O_P0 }, { O_M1, O_P1 }, { O_P0, O_PF }, { O_P0, O_BL }, { O_P1, O_PF }, { O_P1, O_BL },
            { O_M0, O_PF }, { O_M0, O_BL }, { O_M1, O_PF }, { O_M1, O_BL }, { O_BL, O_PF }, { 0, 0 },       { O_P0, O_P1 }, { O_M0, O_M1 } };
        uint16_t c = 0;
        for (int r = 0; r < 8; r++)
        {
            for (int k = 0; k < 2; k++)
            {
                uint8_t a = pairs[r * 2 + k][0], b = pairs[r * 2 + k][1];
                if (a != 0 && (o & a) && (o & b))
                    c |= (uint16_t)(1 << (r * 2 + (k == 0 ? 1 : 0)));
            }
        }
        cxTab[o] = c;
    }
    for (int x = 0; x < 256; x++)
        xMap[x] = (uint8_t)(x * 5 / 8);

    a26Base  = 0;
    tiaX     = 0;
    hmBlank  = lineLit = vsyncDue = false;
    for (int b = 0; b < 2; b++)
        for (int y = 0; y < A26_FH; y++)
            memset(a26Frame[b][y], 0, 160);
    frCur    = frDone = 0;
    frLines  = frDoneLines = 0;
    frTop    = frBot = -1;
    frReady  = false;
    winStart = 30;
    winWant  = -1;
    winHold  = 0;
    winFirst = true;
    pal      = false;
    palCount = 0;
    a26Frames = 0;
    memset(fire, 0, sizeof(fire));
    memset(keyWas, 0, sizeof(keyWas));
    padMode  = false;
    padSeen  = dumpSeen = padReads = 0;
    padHeld[0] = padHeld[1] = 0;
    padPos[0] = padPos[1] = 128;

    s6Cyc = 0;
    s6Irq = s6Nmi = s6NmiLine = s6Reset = false;
    s6ResetCpu();

    memset(picBuf, 0, sizeof(picBuf));
    memset(picRgb, 0, sizeof(picRgb));
    a26PicColours();
    if (tms)
        a26TmsStart(cpu);
    else
    {
        PIC_BEGIN();
        picTimeStart();
        picStart(cpu);
        for (int y = 0; y < PIC_LINES; y++)
        {
            picLine[y].on = false;
            picLine[y].hs = 0;
            picLine[y].v  = (int16_t)y;
        }
        picBorder  = 0;
        f18Restore = true;
    }
    a26On      = true;
    debugf("NabuA26: %s%s, %luK, %s\r\n", a26CtName[ct], sc ? "SC" : "", (unsigned long)(size / 1024), tms ? "TMS9918A" : "F18A");
}

// The screen again as Start made it, the game as it is: after something else was shown (a plugin's help).
static void __attribute__((unused)) a26Redraw(t_Z80CPU *cpu)
{
    a26PicColours();                                    // A26Green may have changed.
    if (tms)
    {
        a26TmsStart(cpu);
        return;
    }
    f18Ctl(cpu, 0);                                     // picStart's copy of the VDP's memory is zeros: so it.
    f18Ctl(cpu, 0x40);
    for (uint32_t i = 0; i < 0x4000; i++)
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, 0);
#ifndef NABU_HOST
    {                                                   // The game is in the middle of a frame: its line kept,
        int from = picY - 240;                          // its time from now.
        picBase  = time_us_64() - (uint32_t)((from < 0 ? from + PIC_TV_LINES : from) * PIC_FRAME_US / PIC_TV_LINES);
    }
#endif
    PIC_BEGIN();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = false;
        picLine[y].hs = 0;
        picLine[y].v  = (int16_t)y;
    }
    picBorder  = 0;
    picRgbNew  = true;
    f18Restore = true;
}

void NabuA26_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    a26On = false;
}
