/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuTi.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - TI-99/4A
//
//                  A TMS9900 at 3 MHz with the console's ROM and GROMs (from the card: 994arom.bin and
//                  994agrom.bin, or ti99sim's ti-994a.ctg), 32K of memory expansion, the scratch pad, the
//                  TMS9901 (keyboard, joysticks, timer) and a cartridge: ROM in banks, GROM, or both.
//                  The TMS9918A is the NABU's own. Its VRAM is kept here too, so that reading it costs
//                  nothing; what is written goes to the VDP as the TI would write it, at the TI's pace.
//                  An F18A or PICO9918 in the NABU is the TI's as well: once a program has unlocked it, all goes to it and
//                  comes from it as in a TI (its processor writes the VRAM too).
//                  The sound chip is an SN76489 as the ColecoVision's, made into the AY's sound. Speech: the
//                  Speech Synthesizer's TMS5200 and its ROM (spchrom.bin, or cd2325a.vsm and cd2326a.vsm), its
//                  samples the AY's channel C while it talks. Its synthesis is MAME's (tms5220.cpp, tms5110r.hxx:
//                  BSD-3-Clause, Frank Palazzolo, Aaron Giles, Jonathan Gevaryahu, Raphael Nabet, Couriersud,
//                  Michael Zapf).
//                  Cartridges: ti99sim's .ctg, TOSEC's zips (.c .d .g, and their parts), V9T9's .bin.
//                  Disks: in the plugin (NabuTiDisk.inl). Not here: other cards, cassettes.
//                  The .ctg format as ti99sim (Marc Rousseau, GPL) writes it: no code of it is used.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0, the speech's synthesis BSD 3-Clause
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/ti99): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuTi.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <pico/stdlib.h>
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuTi.h"
#endif
#include "NabuZip.inl"

#define TI_HOT          __attribute__((section(".time_critical.ti")))

// The PSRAM, from NMSX_CART: what NabuTi_Load reads and makes.
#define TI_RAW(cpu)     (NMSX_CART(cpu))                // A file as it is on the card.
#define TI_RAW_MAX      0x180000
#define TI_STAGE(cpu)   (NMSX_CART(cpu) + 0x180000)     // A file from a zip, unpacked.
#define TI_STAGE_MAX    0x80000
#define TI_IMG(cpu)     (NMSX_CART(cpu) + 0x200000)     // The image NabuTi_Start takes.
#define TI_IMG_MAX      0x180000
#define TI_LZW(cpu)     (NMSX_CART(cpu) + 0x380000)     // ctg's LZW tables.

// The image: a head, the console's ROM, all 64K of GROM (0-2 the console's, 3-7 the cartridge's), the banks
// of the cartridge's ROM, 8K each, 6000h-7FFFh.
#define TI_MAGIC        0x39394954u                     // "TI99"
#define TI_H_BANKS      4                               // 2 bytes
#define TI_H_RAM        6                               // pages 6000h (bit 0) and 7000h (bit 1) are RAM
#define TI_H_INVERT     7                               // a write of bank n selects banks - 1 - n
#define TI_H_GROMS      8                               // the cartridge's GROMs
#define TI_H_CTG        9
#define TI_H_GNEXT      10                              // 2 bytes: where a GROM goes that is read next
#define TI_H_FILES      12                              // a "c" (1), a "d" (2) was read
#define TI_H_SPEECH     13                              // there is a speech ROM
#define TI_ROM_AT       32
#define TI_GROM_AT      (TI_ROM_AT + 0x2000)
#define TI_SPEECH_AT    (TI_GROM_AT + 0x10000)          // 32K
#define TI_BANKS_AT     (TI_SPEECH_AT + 0x8000)
#define TI_BANKS_MAX    ((TI_IMG_MAX - TI_BANKS_AT) / 0x2000)

#define TI_LINES        262
#define TI_LINE_CYC     191                             // 3 MHz / 15.7 kHz
#define TI_SLOW         4                               // The 8-bit bus: what a word outside the ROM and the pad costs more.

// Status bits
#define ST_LGT          0x8000
#define ST_AGT          0x4000
#define ST_EQ           0x2000
#define ST_C            0x1000
#define ST_OV           0x0800
#define ST_OP           0x0400
#define ST_X            0x0200

#ifdef NAPP_PLUGIN                                     // The disk controller
static const uint8_t  *tdRom;
static bool            tdOut;                           // This cartridge is without the controller.
static uint16_t tdWord(uint16_t a);
static void     tdWrite(uint16_t a, uint8_t b);
static void     tdCruOut(int bit, bool v);
static int      tdCruIn(int bit);
static void     tdReset(void);
static void     tdSave(bool all);
static void     tiAuto(void);
#define TI_IFDISK(does)     do { if (tdRom != NULL && !tdOut) { does; } } while (0)
#else
#define TI_IFDISK(does)     do { } while (0)
#endif

static bool            tiOn;
static t_Z80CPU       *tiCpu;
static uint8_t         tiRom[0x2000];
static uint8_t         tiGrom[0x10000];
static uint8_t         tiRam[0x8000];                   // 2000h-3FFFh, then A000h-FFFFh
static uint8_t         tiPad[0x100];
static uint8_t         tiVram[0x4000];
static uint8_t         tiCartRam[0x2000];
static uint8_t         tiCartBuf[0x20000];              // The banks, if they fit; else they are read from the PSRAM.
static const uint8_t  *tiCart, *tiBank;
static uint32_t        tiBanks;
static uint8_t         tiRamMask;
static bool            tiInvert;

// The CPU
static uint16_t        tiPC, tiWP, tiST;
static int32_t         tiCyc;                           // Of this line, to go.
static bool            tiIdle, tiNoInt;
static uint32_t        tiInstr;

// GROM
static uint16_t        tiGA;
static uint8_t         tiGBuf;
static bool            tiGHalf, tiGRHalf;

// VDP
static uint16_t        tiVA, tiVReal;                   // Where the TI is, where the VDP is (0xFFFF: not known).
static uint8_t         tiVFirst, tiVBuf, tiVSt, tiVReg[64];
static bool            tiVHalf;
static uint32_t        tiVWrites;
// An F18A
static bool            tiF18;                           // There is one.
static bool            tiVOpen, tiVKey;                 // It is unlocked; the first half of its key was written.
static bool            tiVRaw;                          // It was, since the start: the VRAM is read from it.
static bool            tiPalMod;                        // It has other colours than its own.
static bool            tiVLate;                         // Retroplex: see tiVRegister
static uint8_t         tiVSt1;                          // Status 1's line flag, seen but not read by the TI yet.
static uint8_t         tiPalFirst, tiPalLate;
static bool            tiPalHalf;
static uint16_t        tiPal[64];

// TMS9901
static uint16_t        tiMask, tiPins;
static bool            tiClockMode, tiTimerInt;
static uint16_t        tiClock, tiDec, tiDecLatch;
static int32_t         tiTimerAcc;

// Keyboard: the rows down in each column.
static uint8_t         tiTap[2];                        // A key typed, and its modifier (0xFF none): (column << 3) | row.
static uint8_t         tiTapPhase, tiTapScans, tiTapAge;   // Down until the TI has looked at it, then up until it has again.
static uint8_t         tiColsRead;                      // The columns it read in this frame.
static uint8_t         tiArrows;                        // The NABU's arrows: 0 FCTN and E S D X (the TI's arrow keys), 1 E S D X, 2 joystick 1 (the space bar its button too).
#define TI_FIRE         0x30                            // Joystick 1 is column 6: button left right down up.
static uint8_t         tiHeld[8][2];                    // E0-E7 held: what they press.
static uint8_t         tiHeldOn;
static int             tiY;
static uint32_t        tiFrames;
// Speech
static const uint8_t  *spRom;                           // NULL: no speech synthesizer.
static uint32_t        spAddr;
static uint8_t         spBit, spLa, spRdByte;
static bool            spTalk, spTalkd, spSpen, spDdis, spRdb, spLevel;
static uint8_t         spFifo[16], spFHead, spFCount, spFBits;
static uint8_t         spEIdx, spPIdx, spKIdx[10];
static int32_t         spE, spP, spK[10], spPrevE, spU[11], spX[10];
static uint16_t        spRng, spPitchCount;
static uint8_t         spIP, spPC, spSub;
static bool            spInhibit, spOldE, spOldP, spZpar, spUvZpar, spPitchZero;
static uint32_t        spFrac, spFrames;
#ifndef NABU_HOST
static bool            tiFast;                          // An F18A: no need to wait.
static uint64_t        tiBase, tiLineAt, tiVLast, tiVCtlAt;
static uint32_t        tiBaseLine;
#endif

// ---------------------------------------------------------------------------
// The VDP
// ---------------------------------------------------------------------------
static inline void TI_HOT tiVWait(uint32_t gap)
{
#ifndef NABU_HOST
    if (tiFast)
        return;
    uint64_t due = tiLineAt + (uint32_t)(TI_LINE_CYC - tiCyc) / 3, now;
    if (due < tiVLast + gap)
        due = tiVLast + gap;
    while ((now = time_us_64()) < due)
        tight_loop_contents();
    tiVLast = now;
#else
    (void)gap;
#endif
}

// Before a read: so long after the last write to the control port (a PICO9918 takes it in an interrupt, and only then has
// the answer ready), and after the last read.
static inline void TI_HOT tiVSettle(uint32_t us)
{
#ifndef NABU_HOST
    while (time_us_64() < tiVCtlAt + us)
        tight_loop_contents();
#else
    (void)us;
#endif
}

static inline void TI_HOT tiVStamp(uint32_t less)
{
#ifndef NABU_HOST
    tiVCtlAt = time_us_64() - less;
#else
    (void)less;
#endif
}

static void TI_HOT tiVCtl(uint8_t b)
{
    tiVWait(2);
    (void)NabuPC_VDP(tiCpu, false, NABU_IO_VDP_CTRL, b);
}

static void TI_HOT tiVOut(uint16_t a, uint8_t b)
{
    if (tiVReal != a)
    {
        tiVCtl((uint8_t)a);
        tiVCtl((uint8_t)((a >> 8) | 0x40));
    }
    tiVWait(8);
    (void)NabuPC_VDP(tiCpu, false, NABU_IO_VDP_DATA, b);
    tiVReal = (a + 1) & 0x3FFF;
    tiVWrites++;
}

// A register's value and its number, without looking.
static void TI_HOT tiVSet(uint8_t r, uint8_t v)
{
    tiVCtl(v);
    tiVCtl((uint8_t)(0x80 | r));
    tiVStamp(0);
}

// What the chip gets: never to interrupt the NABU. (Its flags come all the same.)
static inline uint8_t TI_HOT tiVMasked(int r, uint8_t v)
{
    return r == 1 ? (uint8_t)(v & ~0x20) : r == 0 && tiF18 ? (uint8_t)(v & ~0x10) : v;
}

// The status register n, of an unlocked one. R15 stays there.
static uint8_t TI_HOT tiVStatus(uint8_t n)
{
    tiVSet(15, (uint8_t)((tiVReg[15] & 0x10) | n));     // (its bits 5 and 6 are orders to the counter)
    tiVSettle(10);
    return NabuPC_VDP(tiCpu, true, NABU_IO_VDP_CTRL, 0);
}

static inline void TI_HOT tiVSaw(uint8_t s)
{
    if (!(tiVSt & 0x40))
        tiVSt = (tiVSt & 0xE0) | (s & 0x1F);
    tiVSt |= s & 0xE0;
}

static uint8_t TI_HOT tiVRead(bool status)
{
    tiVHalf = false;
    if (status)
    {
        uint8_t n = tiVOpen ? tiVReg[15] & 15 : 0;
        if (n != 0 || (tiVReg[47] & 0x80))              // Another one; or it ends the palette's port, as any does.
        {
            tiVSettle(10);
            uint8_t s = NabuPC_VDP(tiCpu, true, NABU_IO_VDP_CTRL, 0);
            tiVReg[47] &= 0x7F;
            tiPalHalf = false;
            if (n != 0)
            {
                if (n == 1)
                {
                    s |= tiVSt1;
                    tiVSt1 = 0;
                }
                return s;
            }
            tiVSaw(s);
        }
        uint8_t s = tiVSt;
        tiVSt &= 0x1F;
        return s;
    }
    if (tiVRaw)
    {
        tiVSettle(6);
        uint8_t v = NabuPC_VDP(tiCpu, true, NABU_IO_VDP_DATA, 0);
        tiVStamp(4);                                    // The next one 2 us from now at the earliest.
        tiVA = (uint16_t)(tiVA + (int8_t)tiVReg[48]) & 0x3FFF;
        return v;
    }
    uint8_t r = tiVBuf;
    tiVBuf = tiVram[tiVA];
    tiVA   = (tiVA + 1) & 0x3FFF;
    return r;
}

// As after a reset (R50's bit 7): locked.
static void tiVReset(void)
{
    memset(tiVReg, 0, sizeof(tiVReg));
    tiVReg[1]  = 0x40;
    tiVReg[3]  = 0x10;
    tiVReg[4]  = 1;
    tiVReg[5]  = 0x0A;
    tiVReg[6]  = 2;
    tiVReg[7]  = 0x1F;
    tiVReg[30] = 0;                                     // (its own number of sprites a line)
    tiVReg[48] = 1;
    tiVReg[51] = 32;
    tiVReg[54] = 0x40;
    tiVOpen = tiVKey = false;
}

static void TI_HOT tiVRegister(uint8_t b, uint8_t v)
{
    int r = b & 0x3F;
    if (!tiF18)
    {
        tiVReg[r & 7] = v;                              // A TMS9918A has eight, whatever the number.
        tiVCtl(tiVMasked(r & 7, v));
        tiVCtl(b);
        return;
    }
    if (b & 0x40)                                       // No register of its.
        return;
    if (r == 57)
    {
        bool key = (v & 0xFC) == 0x1C;
        bool was = tiVOpen;
        tiVOpen = key && tiVKey;
        tiVKey  = key;
        tiVSet(57, v);
        if (tiVOpen && !was)
            tiVReg[30] = 31;                            // As many sprites a line as there are.
        if (tiVOpen && !tiVRaw)                         // From here on it knows better. Its address, the TI's.
        {
            tiVRaw = true;
            uint16_t a = (tiVA - 1) & 0x3FFF;
            tiVCtl((uint8_t)a);
            tiVCtl((uint8_t)(a >> 8));
            tiVStamp(0);
        }
        return;
    }
    tiVKey = false;
    if (!tiVOpen)
        r &= 7;
    if (r == 59 || r == 63)                             // A PICO9918's settings and its firmware: not a game's.
        return;
    // Retroplex's interrupt program lets others in before it is done. The one that waited for it while it had them off
    // comes in the middle of a picture: the next is there before it ends, and the game is lost (a fifth of its starts).
    if (r == 1 && tiVLate && (v & 0x20) && !(tiVReg[1] & 0x20))
        tiVSt &= 0x7F;
    tiVReg[r] = v;
    tiVSet(tiVOpen ? (uint8_t)r : b & 0x3F, tiVMasked(r, v));
    if (r == 47)
        tiPalHalf = false;
    else if (r == 50 && (v & 0x80))
    {
        tiVReset();
        tiVSet(1, tiVMasked(1, tiVReg[1]));
    }
}

static void TI_HOT tiVWrite(bool ctl, uint8_t b)
{
    if (!ctl)
    {
        if (tiVRaw)
        {
            tiVWrites++;
            (void)NabuPC_VDP(tiCpu, false, NABU_IO_VDP_DATA, b);
            tiVStamp(4);
            if (tiVReg[47] & 0x80)                      // The palette's: 0r, gb.
            {
                if (!tiPalHalf)
                    tiPalFirst = b & 15;
                else
                {
                    tiPal[tiVReg[47] & 63] = (uint16_t)((tiPalFirst << 8) | b);
                    tiPalMod = true;
                    if (tiVReg[47] & 0x40)
                        tiVReg[47] = (uint8_t)(0xC0 | ((tiVReg[47] + 1) & 63));
                    else
                        tiVReg[47] &= 0x7F;
                }
                tiPalHalf = !tiPalHalf;
                return;
            }
            tiVHalf = false;
            tiVram[tiVA] = b;
            tiVA = (uint16_t)(tiVA + (int8_t)tiVReg[48]) & 0x3FFF;
            return;
        }
        tiVHalf = false;
        tiVram[tiVA] = b;
        tiVBuf = b;
        tiVOut(tiVA, b);
        tiVA = (tiVA + 1) & 0x3FFF;
        return;
    }
    if (!tiVHalf)
    {
        tiVFirst = b;
        tiVHalf  = true;
        tiVA     = (tiVA & 0x3F00) | b;
        return;
    }
    tiVHalf = false;
    if (b & 0x80)                                       // A register: the VDP is told, but not to interrupt.
    {
        tiVRegister(b, tiVFirst);
        return;
    }
    tiVA = (uint16_t)(((b & 0x3F) << 8) | tiVFirst);
    if (tiVRaw)
    {
        tiVCtl(tiVFirst);
        tiVCtl(b);
        tiVStamp(0);
        if (!(b & 0x40))
            tiVA = (uint16_t)(tiVA + (int8_t)tiVReg[48]) & 0x3FFF;
        return;
    }
    if (!(b & 0x40))                                    // To read: the VDP reads ahead.
    {
        tiVBuf = tiVram[tiVA];
        tiVA   = (tiVA + 1) & 0x3FFF;
    }
}

// Its interrupts: the frame's, from the NABU's VDP; an F18A's line's.
static void TI_HOT tiVPollStatus(void)
{
    bool    line = tiVOpen && (tiVReg[0] & 0x10) != 0;
    uint8_t own  = tiVOpen ? tiVReg[15] & 15 : 0;
    bool    pal  = (tiVReg[47] & 0x80) != 0;
    if (pal && tiPalHalf && ++tiPalLate < 8)            // Between a colour's two bytes: not now.
        return;
    tiPalLate = 0;
    if (own != 0 || line)                               // To the other register and back.
    {
        bool frame = (tiY & 3) == 0;
        if (!line && !frame)
            return;
        if (frame)
            tiVSaw(own != 0 ? tiVStatus(0) : NabuPC_VDP(tiCpu, true, NABU_IO_VDP_CTRL, 0));
        if (line)
            tiVSt1 |= tiVStatus(1) & 1;
        tiVSet(15, tiVReg[15] & 0x1F);
    }
    else
        tiVSaw(NabuPC_VDP(tiCpu, true, NABU_IO_VDP_CTRL, 0));
    if (pal)                                            // A status read ended that: again where it was.
    {
        tiPalHalf = false;
        tiVSet(47, tiVReg[47]);
    }
}

static inline bool TI_HOT tiVInt(void)
{
    return ((tiVSt & 0x80) && (tiVReg[1] & 0x20)) || (tiVSt1 && (tiVReg[0] & 0x10));
}

// ---------------------------------------------------------------------------
// GROM
// ---------------------------------------------------------------------------
static inline uint16_t tiGInc(uint16_t a)
{
    return (uint16_t)((a & 0xE000) | ((a + 1) & 0x1FFF));
}

static uint8_t TI_HOT tiGRead(bool address)
{
    tiGHalf = false;
    if (address)
    {
        tiGRHalf = !tiGRHalf;
        return tiGRHalf ? (uint8_t)(tiGA >> 8) : (uint8_t)tiGA;
    }
    tiGRHalf = false;
    uint8_t r = tiGBuf;
    tiGBuf = tiGrom[tiGA];
    tiGA   = tiGInc(tiGA);
    tiCyc -= 12;                                        // GROMs are slow.
    return r;
}

static void TI_HOT tiGWrite(bool address, uint8_t b)
{
    tiGRHalf = false;
    if (!address)
        return;                                         // No GRAM.
    tiGA = (uint16_t)((tiGA << 8) | b);
    if (tiGHalf)
    {
        tiGBuf = tiGrom[tiGA];
        tiGA   = tiGInc(tiGA);
    }
    tiGHalf = !tiGHalf;
}

// ---------------------------------------------------------------------------
// The keyboard and the TMS9901
// ---------------------------------------------------------------------------
static uint8_t TI_HOT tiRows(int col)
{
    uint8_t r = 0;
    if (col >= 6)
    {
        uint8_t p = NabuConsole_NesPad(col - 6);
        r = (uint8_t)(((p & 3) ? 1 : 0) | ((p & 0x40) ? 2 : 0) | ((p & 0x80) ? 4 : 0) | ((p & 0x20) ? 8 : 0) | ((p & 0x10) ? 16 : 0));
    }
    for (int i = 0; i < 2; i++)
    {
        if (tiTap[i] != 0xFF && (tiTap[i] >> 3) == col)
            r |= (uint8_t)(1 << (tiTap[i] & 7));
    }
    for (int k = 0; k < 8; k++)
    {
        if (!(tiHeldOn & (1 << k)))
            continue;
        for (int i = 0; i < 2; i++)
        {
            if (tiHeld[k][i] != 0xFF && (tiHeld[k][i] >> 3) == col)
                r |= (uint8_t)(1 << (tiHeld[k][i] & 7));
        }
    }
    if (!(tiPins & 0x20) && col < 6)                    // Alpha lock, down.
        r |= 0x10;
    return r;
}

static inline bool TI_HOT tiIntReq(void)
{
    return ((tiMask & 4) && tiVInt()) || ((tiMask & 8) && tiTimerInt);
}

static void TI_HOT tiCruOut(uint16_t bit, int v)
{
    if (bit >= 0x400)
    {
        if ((bit & 0xF80) == 0x880)
            TI_IFDISK(tdCruOut(bit & 7, v != 0));
        return;
    }
    bit &= 31;
    if (bit == 0)
    {
        if (v && !tiClockMode)
            tiDecLatch = tiDec;
        tiClockMode = v != 0;
        return;
    }
    if (bit < 16)
    {
        if (tiClockMode)
        {
            if (bit < 15)
            {
                tiClock = (uint16_t)((tiClock & ~(1u << (bit - 1))) | ((v ? 1u : 0u) << (bit - 1)));
                tiDec   = tiClock;
            }
            return;
        }
        if (v)
            tiMask |= (uint16_t)(1u << bit);
        else
            tiMask &= (uint16_t)~(1u << bit);
        if (bit == 3)
            tiTimerInt = false;
        return;
    }
    tiClockMode = false;
    if (v)
        tiPins |= (uint16_t)(1u << (bit - 16));
    else
        tiPins &= (uint16_t)~(1u << (bit - 16));
}

static int TI_HOT tiCruIn(uint16_t bit)
{
    if (bit >= 0x400)
    {
        if ((bit & 0xF80) == 0x880)
            TI_IFDISK(return tdCruIn(bit & 7));
        return 0;
    }
    bit &= 31;
    if (bit == 0)
        return tiClockMode;
    if (bit < 16 && tiClockMode)
        return bit == 15 ? tiIntReq() : (tiDecLatch >> (bit - 1)) & 1;
    if (bit == 1)
        return 1;
    if (bit == 2)
        return !tiVInt();
    if (bit <= 10)
    {
        int col = (tiPins >> 2) & 7;
        tiColsRead |= (uint8_t)(1 << col);
        return !((tiRows(col) >> (bit - 3)) & 1);
    }
    if (bit < 16)
        return 1;
    tiClockMode = false;
    if (bit == 27)
        return 0;                                       // Cassette in.
    return (tiPins >> (bit - 16)) & 1;
}

// ---------------------------------------------------------------------------
// Speech: the TMS5200 (CD2501E) and its ROM. Frames of LPC, 200 samples each at 8 kHz, from the ROM (Speak) or
// from what the TI writes (Speak External). As MAME's tms5220.cpp makes them, its tables tms5110r.hxx's
// (T0285_2501E: TI_028X_LATER_ENERGY, TI_2501E_PITCH, TI_2801_2501E_LPC, TI_LATER_CHIRP, TI_INTERP).
// ---------------------------------------------------------------------------
static const uint8_t spEnergyTab[16] = { 0, 1, 2, 3, 4, 6, 8, 11, 16, 23, 33, 47, 63, 85, 114, 0 };
static const uint8_t spPitchTab[64] = {
      0,  14,  15,  16,  17,  18,  19,  20,  21,  22,  23,  24,  25,  26,  27,  28,
     29,  30,  31,  32,  34,  36,  38,  40,  41,  43,  45,  48,  49,  51,  54,  55,
     57,  60,  62,  64,  68,  72,  74,  76,  81,  85,  87,  90,  96,  99, 103, 107,
    112, 117, 122, 127, 133, 139, 145, 151, 157, 164, 171, 178, 186, 194, 202, 211 };
static const int16_t spKTab[10][32] = {
    { -501, -498, -495, -490, -485, -478, -469, -459, -446, -431, -412, -389, -362, -331, -295, -253,
      -207, -156, -102,  -45,   13,   70,  126,  179,  228,  272,  311,  345,  374,  399,  420,  437 },
    { -376, -357, -335, -312, -286, -258, -227, -195, -161, -124,  -87,  -49,  -10,   29,   68,  106,
       143,  178,  212,  243,  272,  299,  324,  346,  366,  384,  400,  414,  427,  438,  448,  506 },
    { -407, -381, -349, -311, -268, -218, -162, -102,  -39,   25,   89,  149,  206,  257,  302,  341 },
    { -290, -252, -209, -163, -114,  -62,   -9,   44,   97,  147,  194,  238,  278,  313,  344,  371 },
    { -318, -283, -245, -202, -156, -107,  -56,   -3,   49,  101,  150,  196,  239,  278,  313,  344 },
    { -193, -152, -109,  -65,  -20,   26,   71,  115,  158,  198,  235,  270,  301,  330,  355,  377 },
    { -254, -218, -180, -140,  -97,  -53,   -8,   36,   81,  124,  165,  204,  240,  274,  304,  332 },
    { -205, -112,  -10,   92,  187,  269,  336,  387 },
    { -249, -183, -110,  -32,   48,  126,  198,  261 },
    { -190, -133,  -73,  -10,   53,  115,  173,  227 } };
static const int8_t  spChirp[52] = {
    0x00, 0x03, 0x0f, 0x28, 0x4c, 0x6c, 0x71, 0x50, 0x25, 0x26, 0x4c, 0x44, 0x1a, 0x32, 0x3b, 0x13,
    0x37, 0x1a, 0x25, 0x1f, 0x1d };
static const uint8_t spKBits[10]  = { 5, 5, 4, 4, 4, 4, 4, 3, 3, 3 };
static const uint8_t spInterp[8]  = { 0, 3, 3, 3, 2, 2, 1, 1 };

static void spReset(void)
{
    spTalk = spTalkd = spSpen = spDdis = spRdb = false;
    spFHead = spFCount = spFBits = 0;
    spEIdx = spPIdx = 0;
    memset(spKIdx, 0, sizeof(spKIdx));
    spE = spP = spPrevE = 0;
    memset(spK, 0, sizeof(spK));
    memset(spU, 0, sizeof(spU));
    memset(spX, 0, sizeof(spX));
    spRng = 0x1FFF;
    spPitchCount = 0;
    spIP = 0;
    spPC = 0;
    spSub = 1;
    spInhibit = spPitchZero = false;
    spOldE = spOldP = spZpar = spUvZpar = true;
}

// Bits, the first the field's highest: from the FIFO a byte's lowest first, from the ROM (as spchrom.bin is) its highest.
static int TI_HOT spBits(int n)
{
    int v = 0;
    while (n-- > 0)
    {
        int b = 0;
        if (spDdis)
        {
            if (spFCount != 0)
            {
                b = (spFifo[spFHead] >> spFBits) & 1;
                if (++spFBits == 8)
                {
                    spFBits = 0;
                    spFHead = (spFHead + 1) & 15;
                    spFCount--;
                }
            }
        }
        else
        {
            b = (spRom[spAddr & 0x7FFF] >> (7 - spBit)) & 1;
            if (++spBit == 8)
            {
                spBit = 0;
                spAddr++;
            }
        }
        v = (v << 1) | b;
    }
    return v;
}

static void TI_HOT spParse(void)
{
    spUvZpar = spZpar = false;
    if (spDdis && spFCount == 0)                        // Nothing more to say.
    {
        spTalk = spSpen = false;
        return;
    }
    spEIdx = (uint8_t)spBits(4);
    if (spEIdx == 0 || spEIdx == 15)
        return;
    int rep = spBits(1);
    spPIdx   = (uint8_t)spBits(6);
    spUvZpar = spPIdx == 0;
    if (rep)
        return;
    for (int i = 0; i < 4; i++)
        spKIdx[i] = (uint8_t)spBits(spKBits[i]);
    if (spPIdx == 0)
        return;
    for (int i = 4; i < 10; i++)
        spKIdx[i] = (uint8_t)spBits(spKBits[i]);
}

static inline int32_t TI_HOT spMul(int32_t a, int32_t b)
{
    while (a > 511) a -= 1024;
    while (a < -512) a += 1024;
    while (b > 16383) b -= 32768;
    while (b < -16384) b += 32768;
    return (a * b) >> 9;
}

static int32_t TI_HOT spSample(void)
{
    int32_t out = 0;

    if (spTalkd)
    {
        if (spIP == 0 && spPC == 12 && spSub == 1)      // A new frame.
        {
            spParse();
            bool sil = spEIdx == 0, uv = spPIdx == 0;
            if (spEIdx == 15)
                spTalk = spSpen = false;
            spInhibit = (!spOldP && uv) || (spOldP && !uv) || (spOldE && !sil) || (spOldP && sil);
            spFrames++;
        }
        else if (spSub == 2)                            // Towards it.
        {
            int32_t keep = (spInhibit && spIP != 0) ? 0 : 1;
            int     sh = spInterp[spIP];
            if (spPC == 0)
            {
                if (spIP == 0)
                    spPitchZero = false;
                spE = (spE + (((spEnergyTab[spEIdx] - spE) * keep) >> sh)) * !spZpar;
            }
            else if (spPC == 1)
                spP = (spP + (((spPitchTab[spPIdx] - spP) * keep) >> sh)) * !spZpar;
            else if (spPC <= 11)
            {
                int k = spPC - 2;
                spK[k] = (spK[k] + (((spKTab[k][spKIdx[k]] - spK[k]) * keep) >> sh)) * !(k < 4 ? spZpar : spUvZpar);
            }
        }
        int32_t exc;
        if (spOldP)
            exc = (spRng & 1) ? ~0x3F : 0x40;
        else
            exc = spChirp[spPitchCount >= 51 ? 51 : spPitchCount];
        for (int i = 0; i < 20; i++)
            spRng = (uint16_t)((spRng << 1) | (((spRng >> 12) ^ (spRng >> 3) ^ (spRng >> 2) ^ spRng) & 1));
        // The lattice filter.
        spU[10] = spMul(spPrevE, exc << 6);
        for (int i = 9; i >= 0; i--)
            spU[i] = spU[i + 1] - spMul(spK[i], spX[i]);
        for (int i = 9; i >= 1; i--)
            spX[i] = spX[i - 1] + spMul(spK[i - 1], spU[i - 1]);
        spX[0]  = spU[0];
        spPrevE = spE;
        out = spU[0];
        while (out > 16383) out -= 32768;
        while (out < -16384) out += 32768;
        out = out > 2047 ? 2047 : out < -2048 ? -2048 : out;
    }
    spSub++;
    if (spSub == 2 && spPC == 12)
    {
        if (spIP == 7 && spInhibit)
            spPitchZero = true;
        if (spIP == 7)
        {
            spOldE  = spEIdx == 0;
            spOldP  = spPIdx == 0;
            spTalkd = spTalk;
            if (!spTalk && spSpen)
                spTalk = true;
            if (!spTalkd && !spSpen)
                spDdis = false;                         // Done: what the TI writes is a command again.
        }
        spSub = 1;
        spPC  = 0;
        spIP  = (spIP + 1) & 7;
    }
    else if (spSub == 3)
    {
        spSub = 1;
        spPC++;
    }
    spPitchCount++;
    if (spPitchCount >= spP || spPitchZero)
        spPitchCount = 0;
    spPitchCount &= 0x1FF;
    return out;
}

static void TI_HOT spStart(bool external)
{
    spDdis = external;
    spZpar = spUvZpar = true;
    spOldE = spOldP = true;
    spEIdx = spPIdx = 0;
    memset(spKIdx, 0, sizeof(spKIdx));
    spRdb  = false;
    spSpen = true;
    spTalk = !external;                                 // External: when the FIFO is fuller.
    spFHead = spFCount = spFBits = 0;
    spIP  = 7;                                          // At once, not up to a frame later.
    spPC  = 12;
    spSub = 1;
}

static uint8_t TI_HOT tiSpRead(void)
{
    if (spRom == NULL)
        return 0;
    if (spRdb)
    {
        spRdb = false;
        return spRdByte;
    }
    return (uint8_t)(((spSpen || spTalkd) ? 0x80 : 0) | (spFCount <= 8 ? 0x40 : 0) | (spFCount == 0 ? 0x20 : 0));
}

static void TI_HOT tiSpWrite(uint8_t b)
{
    if (spRom == NULL)
        return;
    if (spDdis)                                         // Speak External: the FIFO's.
    {
        if (spFCount < 16)
        {
            spFifo[(spFHead + spFCount) & 15] = b;
            spFCount++;
        }
        if (spSpen && !spTalk && spFCount > 8)
            spTalk = true;
        return;
    }
    bool busy = spSpen || spTalkd;
    switch (b & 0x70)
    {
        case 0x10:                                      // Read Byte
            if (!busy)
            {
                spRdByte = (uint8_t)spBits(8);
                spRdb    = true;
            }
            break;
        case 0x30:                                      // Read and Branch: to the 14 bits of the next two bytes (the VSM's).
            if (!busy)
            {
                uint8_t lo = spRom[spAddr & 0x7FFF], hi = spRom[(spAddr + 1) & 0x7FFF];
                uint16_t to = 0;
                for (int i = 0; i < 8; i++)
                    to |= (uint16_t)((((lo >> (7 - i)) & 1) << i) | (((hi >> (7 - i)) & 1) << (i + 8)));
                spAddr = (spAddr & ~0x3FFFu) | (to & 0x3FFF);
                spBit  = 0;
            }
            break;
        case 0x40:                                      // Load Address: a nibble, the lowest first.
            if (!busy)
            {
                uint32_t sh = spLa < 5 ? 4u * spLa : 0;
                if (spLa < 5)
                    spAddr = (spAddr & ~(0xFu << sh)) | ((uint32_t)(b & 15) << sh);
                spLa++;
                spBit = 0;
            }
            return;                                     // (spLa stays counting)
        case 0x50:                                      // Speak
            if (!busy)
                spStart(false);
            break;
        case 0x60:                                      // Speak External
            if (!busy)
                spStart(true);
            break;
        case 0x70:                                      // Reset
            spReset();
            break;
        default:
            break;
    }
    spLa = 0;
}

// Its samples at 8 kHz, about one a line in two, as the volume of channel C. Silent, the tones have it again.
static void TI_HOT tiSpLine(t_Z80CPU *cpu)
{
    static const uint8_t edge[15] = { 1, 2, 4, 6, 8, 11, 16, 23, 33, 46, 65, 92, 130, 184, 220 };   // Between the levels.

    if (spRom == NULL)
        return;
    if (!spSpen && !spTalkd && !spTalk)
    {
        if (spLevel)
        {
            NabuConsole_Talk(cpu, -1);
            spLevel = false;
        }
        return;
    }
    spFrac += 8000u * 65536u / 15734u;
    if (spFrac < 65536)
        return;
    int32_t s = 0;
    while (spFrac >= 65536)
    {
        spFrac -= 65536;
        s = spSample();
    }
    s = (s >> 3) + 128;
    s = s < 0 ? 0 : s > 255 ? 255 : s;
    int vol = 0;
    while (vol < 15 && s >= edge[vol])
        vol++;
    NabuConsole_Talk(cpu, vol);
    spLevel = true;
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static inline uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

static uint8_t TI_HOT tiDevRead(uint16_t a)
{
    switch (a & 0xFC00)
    {
        case 0x8800: return tiVRead((a & 2) != 0);
        case 0x9000: return tiSpRead();
        case 0x9800: return tiGRead((a & 2) != 0);
        default:     return 0;                          // Sound, writes.
    }
}

static void TI_HOT tiDevWrite(uint16_t a, uint8_t b)
{
    switch (a & 0xFC00)
    {
        case 0x8400: NabuConsole_Sn(tiCpu, b); break;
        case 0x8C00: tiVWrite((a & 2) != 0, b); break;
        case 0x9400: tiSpWrite(b); break;
        case 0x9C00: tiGWrite((a & 2) != 0, b); break;
        default:     break;
    }
}

static void TI_HOT tiCartSelect(uint32_t sel)
{
    uint32_t bank = sel % tiBanks;
    if (tiInvert)
        bank = tiBanks - 1 - bank;
    tiBank = tiCart + bank * 0x2000;
}

static uint16_t TI_HOT tiRW(uint16_t a)
{
    a &= 0xFFFE;
    switch (a >> 13)
    {
        case 0:
            return be16(tiRom + a);
        case 1:
            tiCyc -= TI_SLOW;
            return be16(tiRam + (a - 0x2000));
        case 2:
            tiCyc -= TI_SLOW;
            TI_IFDISK(return tdWord(a));
            return 0;
        case 3:
        {
            uint32_t o = a & 0x1FFF;
            tiCyc -= TI_SLOW;
            return (tiRamMask & (1 << (o >> 12))) ? be16(tiCartRam + o) : be16(tiBank + o);
        }
        case 4:
            if (a < 0x8400)
                return be16(tiPad + (a & 0xFE));
            tiCyc -= TI_SLOW;
            return (uint16_t)(tiDevRead(a) << 8);
        default:
            tiCyc -= TI_SLOW;
            return be16(tiRam + (a - 0x8000));
    }
}

static inline uint8_t TI_HOT tiRB(uint16_t a)
{
    uint16_t w = tiRW(a);
    return (a & 1) ? (uint8_t)w : (uint8_t)(w >> 8);
}

static void TI_HOT tiWW(uint16_t a, uint16_t v)
{
    a &= 0xFFFE;
    switch (a >> 13)
    {
        case 0:
            return;
        case 1:
            tiCyc -= TI_SLOW;
            put16(tiRam + (a - 0x2000), v);
            return;
        case 2:
            tiCyc -= TI_SLOW;
            TI_IFDISK(tdWrite(a, (uint8_t)(v >> 8)));
            return;
        case 3:
        {
            uint32_t o = a & 0x1FFF;
            tiCyc -= TI_SLOW;
            if (tiRamMask & (1 << (o >> 12)))
                put16(tiCartRam + o, v);
            else
                tiCartSelect(a >> 1);
            return;
        }
        case 4:
            if (a < 0x8400)
            {
                put16(tiPad + (a & 0xFE), v);
                return;
            }
            tiCyc -= TI_SLOW;
            tiDevWrite(a, (uint8_t)(v >> 8));
            return;
        default:
            tiCyc -= TI_SLOW;
            put16(tiRam + (a - 0x8000), v);
            return;
    }
}

// The 9900 reads the word, then writes it with the byte in it: the devices only see the even byte.
static void TI_HOT tiWB(uint16_t a, uint8_t v)
{
    switch (a >> 13)
    {
        case 0:
            return;
        case 1:
            tiCyc -= 2 * TI_SLOW;
            tiRam[a - 0x2000] = v;
            return;
        case 2:
            tiCyc -= 2 * TI_SLOW;
            TI_IFDISK(tdWrite(a, v));
            return;
        case 3:
        {
            uint32_t o = a & 0x1FFF;
            tiCyc -= 2 * TI_SLOW;
            if (tiRamMask & (1 << (o >> 12)))
                tiCartRam[o] = v;
            else
                tiCartSelect(a >> 1);
            return;
        }
        case 4:
            if (a < 0x8400)
            {
                tiPad[a & 0xFF] = v;
                return;
            }
            tiCyc -= 2 * TI_SLOW;
            if (!(a & 1))
                tiDevWrite(a, v);
            return;
        default:
            tiCyc -= 2 * TI_SLOW;
            tiRam[a - 0x8000] = v;
            return;
    }
}

// ---------------------------------------------------------------------------
// The TMS9900
// ---------------------------------------------------------------------------
static inline uint16_t TI_HOT tiFetch(void)
{
    uint16_t v = tiRW(tiPC);
    tiPC += 2;
    return v;
}

static inline uint16_t TI_HOT tiReg(int n) { return tiRW((uint16_t)(tiWP + 2 * n)); }
static inline void TI_HOT tiSetReg(int n, uint16_t v) { tiWW((uint16_t)(tiWP + 2 * n), v); }

static inline void TI_HOT tiLAE(uint16_t v)
{
    tiST &= (uint16_t)~(ST_LGT | ST_AGT | ST_EQ);
    if (v == 0)
        tiST |= ST_EQ;
    else
        tiST |= (v & 0x8000) ? ST_LGT : (ST_LGT | ST_AGT);
}

static inline void TI_HOT tiLAEB(uint8_t v)
{
    tiLAE((uint16_t)(int16_t)(int8_t)v);
    tiST &= (uint16_t)~ST_OP;
    if (__builtin_parity(v))
        tiST |= ST_OP;
}

static inline void TI_HOT tiCmp(uint16_t s, uint16_t d)
{
    tiST &= (uint16_t)~(ST_LGT | ST_AGT | ST_EQ);
    if (s == d)
        tiST |= ST_EQ;
    else
    {
        if (s > d)
            tiST |= ST_LGT;
        if ((int16_t)s > (int16_t)d)
            tiST |= ST_AGT;
    }
}

static inline void TI_HOT tiCmpB(uint8_t s, uint8_t d)
{
    tiST &= (uint16_t)~(ST_LGT | ST_AGT | ST_EQ | ST_OP);
    if (s == d)
        tiST |= ST_EQ;
    else
    {
        if (s > d)
            tiST |= ST_LGT;
        if ((int8_t)s > (int8_t)d)
            tiST |= ST_AGT;
    }
    if (__builtin_parity(s))
        tiST |= ST_OP;
}

static inline uint16_t TI_HOT tiAdd(uint16_t s, uint16_t d)
{
    uint32_t r = (uint32_t)s + d;
    tiST &= (uint16_t)~(ST_C | ST_OV);
    if (r > 0xFFFF)
        tiST |= ST_C;
    if ((s ^ r) & (d ^ r) & 0x8000)
        tiST |= ST_OV;
    tiLAE((uint16_t)r);
    return (uint16_t)r;
}

static inline uint16_t TI_HOT tiSub(uint16_t s, uint16_t d)    // d - s
{
    uint16_t r = (uint16_t)(d - s);
    tiST &= (uint16_t)~(ST_C | ST_OV);
    if (d >= s)
        tiST |= ST_C;
    if ((d ^ s) & (d ^ r) & 0x8000)
        tiST |= ST_OV;
    tiLAE(r);
    return r;
}

static inline uint8_t TI_HOT tiAddB(uint8_t s, uint8_t d)
{
    uint32_t r = (uint32_t)s + d;
    tiST &= (uint16_t)~(ST_C | ST_OV);
    if (r > 0xFF)
        tiST |= ST_C;
    if ((s ^ r) & (d ^ r) & 0x80)
        tiST |= ST_OV;
    tiLAEB((uint8_t)r);
    return (uint8_t)r;
}

static inline uint8_t TI_HOT tiSubB(uint8_t s, uint8_t d)
{
    uint8_t r = (uint8_t)(d - s);
    tiST &= (uint16_t)~(ST_C | ST_OV);
    if (d >= s)
        tiST |= ST_C;
    if ((d ^ s) & (d ^ r) & 0x80)
        tiST |= ST_OV;
    tiLAEB(r);
    return r;
}

// An operand's address: T (mode) and S (register).
static uint16_t TI_HOT tiEA(int t, int r, bool byte)
{
    switch (t)
    {
        case 0:
            return (uint16_t)(tiWP + 2 * r);
        case 1:
            tiCyc -= 4;
            return tiReg(r);
        case 2:
        {
            uint16_t a = tiFetch();
            tiCyc -= 8;
            if (r)
                a += tiReg(r);
            return a;
        }
        default:
        {
            uint16_t ra = (uint16_t)(tiWP + 2 * r), a = tiRW(ra);
            tiCyc -= byte ? 6 : 8;
            tiWW(ra, (uint16_t)(a + (byte ? 1 : 2)));
            return a;
        }
    }
}

static void TI_HOT tiSwitch(uint16_t wp, uint16_t pc)
{
    uint16_t owp = tiWP, opc = tiPC, ost = tiST;
    tiWP = wp & 0xFFFE;
    tiPC = pc & 0xFFFE;
    tiSetReg(13, owp);
    tiSetReg(14, opc);
    tiSetReg(15, ost);
}

static inline uint16_t TI_HOT tiCruBase(void)
{
    return (uint16_t)((tiReg(12) >> 1) & 0xFFF);
}

static void TI_HOT tiExec(uint16_t op);

static void TI_HOT tiFormat1(uint16_t op)
{
    bool     byte = (op & 0x1000) != 0;
    uint16_t sa = tiEA((op >> 4) & 3, op & 15, byte);
    uint16_t sv = byte ? tiRB(sa) : tiRW(sa);
    uint16_t da = tiEA((op >> 10) & 3, (op >> 6) & 15, byte);
    int      kind = op >> 13;                           // 2 SZC, 3 S, 4 C, 5 A, 6 MOV, 7 SOC

    tiCyc -= 14;
    if (byte)
    {
        uint8_t s = (uint8_t)sv, d, r;
        if (kind == 6)
        {
            tiLAEB(s);
            tiWB(da, s);
            return;
        }
        d = tiRB(da);
        switch (kind)
        {
            case 2: r = (uint8_t)(d & ~s); tiLAEB(r); break;
            case 3: r = tiSubB(s, d); break;
            case 4: tiCmpB(s, d); return;
            case 5: r = tiAddB(s, d); break;
            default: r = (uint8_t)(d | s); tiLAEB(r); break;
        }
        tiWB(da, r);
        return;
    }
    if (kind == 6)
    {
        tiLAE(sv);
        tiWW(da, sv);
        return;
    }
    uint16_t d = tiRW(da), r;
    switch (kind)
    {
        case 2: r = (uint16_t)(d & ~sv); tiLAE(r); break;
        case 3: r = tiSub(sv, d); break;
        case 4: tiCmp(sv, d); return;
        case 5: r = tiAdd(sv, d); break;
        default: r = (uint16_t)(d | sv); tiLAE(r); break;
    }
    tiWW(da, r);
}

static void TI_HOT tiFormat3(uint16_t op)                // COC CZC XOR XOP LDCR STCR MPY DIV
{
    int sub = (op >> 10) & 7, d = (op >> 6) & 15, t = (op >> 4) & 3, s = op & 15;

    if (sub == 4 || sub == 5)                           // LDCR, STCR
    {
        int      count = d ? d : 16;
        bool     byte = count <= 8;
        uint16_t a = tiEA(t, s, byte), base = tiCruBase();
        if (sub == 4)
        {
            uint16_t v = byte ? tiRB(a) : tiRW(a);
            if (byte)
                tiLAEB((uint8_t)v);
            else
                tiLAE(v);
            for (int i = 0; i < count; i++)
                tiCruOut((uint16_t)((base + i) & 0xFFF), (v >> i) & 1);
            tiCyc -= 20 + 2 * count;
        }
        else
        {
            uint16_t v = 0;
            for (int i = 0; i < count; i++)
                v |= (uint16_t)(tiCruIn((uint16_t)((base + i) & 0xFFF)) << i);
            if (byte)
            {
                tiWB(a, (uint8_t)v);
                tiLAEB((uint8_t)v);
            }
            else
            {
                tiWW(a, v);
                tiLAE(v);
            }
            tiCyc -= 42 + 2 * count;
        }
        return;
    }
    uint16_t a = tiEA(t, s, false);
    if (sub == 3)                                       // XOP
    {
        tiSwitch(tiRW((uint16_t)(0x40 + 4 * d)), tiRW((uint16_t)(0x42 + 4 * d)));
        tiSetReg(11, a);
        tiST   |= ST_X;
        tiNoInt = true;
        tiCyc  -= 36;
        return;
    }
    uint16_t sv = tiRW(a), dv = tiReg(d);
    switch (sub)
    {
        case 0:                                         // COC
            tiST = (uint16_t)(((sv & dv) == sv) ? (tiST | ST_EQ) : (tiST & ~ST_EQ));
            tiCyc -= 14;
            break;
        case 1:                                         // CZC
            tiST = (uint16_t)(((sv & dv) == 0) ? (tiST | ST_EQ) : (tiST & ~ST_EQ));
            tiCyc -= 14;
            break;
        case 2:                                         // XOR
            dv ^= sv;
            tiLAE(dv);
            tiSetReg(d, dv);
            tiCyc -= 14;
            break;
        case 6:                                         // MPY
        {
            uint32_t p = (uint32_t)sv * dv;
            tiSetReg(d, (uint16_t)(p >> 16));
            tiWW((uint16_t)(tiWP + 2 * d + 2), (uint16_t)p);
            tiCyc -= 52;
            break;
        }
        default:                                        // DIV
            if (sv <= dv)
            {
                tiST  |= ST_OV;
                tiCyc -= 16;
            }
            else
            {
                uint32_t n = ((uint32_t)dv << 16) | tiRW((uint16_t)(tiWP + 2 * d + 2));
                tiST &= (uint16_t)~ST_OV;
                tiSetReg(d, (uint16_t)(n / sv));
                tiWW((uint16_t)(tiWP + 2 * d + 2), (uint16_t)(n % sv));
                tiCyc -= 108;
            }
            break;
    }
}

static void TI_HOT tiJump(uint16_t op)
{
    int8_t disp = (int8_t)op;
    bool   go;

    switch ((op >> 8) & 15)
    {
        case 0x0: go = true; break;                                                 // JMP
        case 0x1: go = !(tiST & (ST_AGT | ST_EQ)); break;                           // JLT
        case 0x2: go = !(tiST & ST_LGT) || (tiST & ST_EQ); break;                   // JLE
        case 0x3: go = (tiST & ST_EQ) != 0; break;                                  // JEQ
        case 0x4: go = (tiST & (ST_LGT | ST_EQ)) != 0; break;                       // JHE
        case 0x5: go = (tiST & ST_AGT) != 0; break;                                 // JGT
        case 0x6: go = !(tiST & ST_EQ); break;                                      // JNE
        case 0x7: go = !(tiST & ST_C); break;                                       // JNC
        case 0x8: go = (tiST & ST_C) != 0; break;                                   // JOC
        case 0x9: go = !(tiST & ST_OV); break;                                      // JNO
        case 0xA: go = !(tiST & (ST_LGT | ST_EQ)); break;                           // JL
        case 0xB: go = (tiST & ST_LGT) && !(tiST & ST_EQ); break;                   // JH
        case 0xC: go = (tiST & ST_OP) != 0; break;                                  // JOP
        default:
        {
            uint16_t bit = (uint16_t)((tiCruBase() + disp) & 0xFFF);
            int      k = (op >> 8) & 15;
            tiCyc -= 12;
            if (k == 0xD)
                tiCruOut(bit, 1);                                                   // SBO
            else if (k == 0xE)
                tiCruOut(bit, 0);                                                   // SBZ
            else
                tiST = (uint16_t)(tiCruIn(bit) ? (tiST | ST_EQ) : (tiST & ~ST_EQ)); // TB
            return;
        }
    }
    if (go)
    {
        tiPC  += (uint16_t)(disp * 2);
        tiCyc -= 10;
    }
    else
        tiCyc -= 8;
}

static void TI_HOT tiFormat6(uint16_t op)                // BLWP B X CLR NEG INV INC INCT DEC DECT BL SWPB SETO ABS
{
    int      sub = (op >> 6) & 15;
    uint16_t a = tiEA((op >> 4) & 3, op & 15, false), v;

    switch (sub)
    {
        case 0x0:                                       // BLWP
            tiSwitch(tiRW(a), tiRW((uint16_t)(a + 2)));
            tiNoInt = true;
            tiCyc  -= 26;
            return;
        case 0x1:                                       // B
            tiPC   = a & 0xFFFE;
            tiCyc -= 8;
            return;
        case 0x2:                                       // X
            tiCyc -= 8;
            tiExec(tiRW(a));
            return;
        case 0x3:                                       // CLR
            tiWW(a, 0);
            tiCyc -= 10;
            return;
        case 0x4:                                       // NEG
            tiWW(a, tiSub(tiRW(a), 0));
            tiCyc -= 12;
            return;
        case 0x5:                                       // INV
            v = (uint16_t)~tiRW(a);
            tiLAE(v);
            tiWW(a, v);
            tiCyc -= 10;
            return;
        case 0x6: tiWW(a, tiAdd(tiRW(a), 1)); tiCyc -= 10; return;          // INC
        case 0x7: tiWW(a, tiAdd(tiRW(a), 2)); tiCyc -= 10; return;          // INCT
        case 0x8: tiWW(a, tiAdd(tiRW(a), 0xFFFF)); tiCyc -= 10; return;     // DEC
        case 0x9: tiWW(a, tiAdd(tiRW(a), 0xFFFE)); tiCyc -= 10; return;     // DECT
        case 0xA:                                       // BL
            tiSetReg(11, tiPC);
            tiPC   = a & 0xFFFE;
            tiCyc -= 12;
            return;
        case 0xB:                                       // SWPB
            v = tiRW(a);
            tiWW(a, (uint16_t)((v << 8) | (v >> 8)));
            tiCyc -= 10;
            return;
        case 0xC:                                       // SETO
            tiWW(a, 0xFFFF);
            tiCyc -= 10;
            return;
        case 0xD:                                       // ABS
            v = tiRW(a);
            tiST &= (uint16_t)~(ST_C | ST_OV);
            tiLAE(v);
            if (v & 0x8000)
            {
                if (v == 0x8000)
                    tiST |= ST_OV;
                tiWW(a, (uint16_t)-v);
            }
            tiCyc -= 14;
            return;
        default:
            tiCyc -= 6;
            return;
    }
}

static void TI_HOT tiShift(uint16_t op)                  // SRA SRL SLA SRC
{
    int      c = (op >> 4) & 15, r = op & 15, kind = (op >> 8) & 3;
    uint16_t v = tiReg(r), out;
    bool     carry, ov = false;

    if (c == 0)
    {
        c = tiReg(0) & 15;
        if (c == 0)
            c = 16;
        tiCyc -= 8;
    }
    switch (kind)
    {
        case 0:                                         // SRA
            carry = ((int32_t)(int16_t)v >> (c - 1)) & 1;
            out   = (uint16_t)((int32_t)(int16_t)v >> c);
            break;
        case 1:                                         // SRL
            carry = (v >> (c - 1)) & 1;
            out   = (uint16_t)((uint32_t)v >> c);
            break;
        case 2:                                         // SLA
            out = v;
            carry = false;
            for (int i = 0; i < c; i++)
            {
                uint16_t n = (uint16_t)(out << 1);
                carry = (out & 0x8000) != 0;
                if ((n ^ out) & 0x8000)
                    ov = true;
                out = n;
            }
            break;
        default:                                        // SRC
            out   = (uint16_t)((v >> (c & 15)) | (v << ((16 - c) & 15)));
            carry = (out & 0x8000) != 0;
            break;
    }
    tiST &= (uint16_t)~(ST_C | (kind == 2 ? ST_OV : 0));
    if (carry)
        tiST |= ST_C;
    if (ov)
        tiST |= ST_OV;
    tiLAE(out);
    tiSetReg(r, out);
    tiCyc -= 12 + 2 * c;
}

static void TI_HOT tiExec(uint16_t op)
{
    tiInstr++;
    if (op >= 0x4000)
    {
        tiFormat1(op);
        return;
    }
    if (op >= 0x2000)
    {
        tiFormat3(op);
        return;
    }
    if (op >= 0x1000)
    {
        tiJump(op);
        return;
    }
    if (op >= 0x0C00)
    {
        tiCyc -= 6;                                     // Not an instruction.
        return;
    }
    if (op >= 0x0800)
    {
        tiShift(op);
        return;
    }
    if (op >= 0x0400)
    {
        tiFormat6(op);
        return;
    }
    if (op < 0x0200)
    {
        tiCyc -= 6;
        return;
    }
    int r = op & 15;
    switch ((op >> 5) & 15)
    {
        case 0x0: { uint16_t v = tiFetch(); tiSetReg(r, v); tiLAE(v); tiCyc -= 12; return; }                // LI
        case 0x1: { uint16_t v = tiFetch(); tiSetReg(r, tiAdd(v, tiReg(r))); tiCyc -= 14; return; }        // AI
        case 0x2: { uint16_t v = (uint16_t)(tiFetch() & tiReg(r)); tiLAE(v); tiSetReg(r, v); tiCyc -= 14; return; }   // ANDI
        case 0x3: { uint16_t v = (uint16_t)(tiFetch() | tiReg(r)); tiLAE(v); tiSetReg(r, v); tiCyc -= 14; return; }   // ORI
        case 0x4: { uint16_t v = tiFetch(); tiCmp(tiReg(r), v); tiCyc -= 14; return; }                     // CI
        case 0x5: tiSetReg(r, tiWP); tiCyc -= 8; return;                                                    // STWP
        case 0x6: tiSetReg(r, tiST); tiCyc -= 8; return;                                                    // STST
        case 0x7: tiWP = tiFetch() & 0xFFFE; tiCyc -= 10; return;                                           // LWPI
        case 0x8: tiST = (uint16_t)((tiST & ~15) | (tiFetch() & 15)); tiCyc -= 16; return;                  // LIMI
        case 0xA: tiIdle = true; tiCyc -= 12; return;                                                       // IDLE
        case 0xB: tiST &= (uint16_t)~15; tiCyc -= 12; return;                                               // RSET
        case 0xC:                                                                                           // RTWP
        {
            uint16_t st = tiReg(15), pc = tiReg(14), wp = tiReg(13);
            tiST = st;
            tiPC = pc & 0xFFFE;
            tiWP = wp & 0xFFFE;
            tiCyc -= 14;
            return;
        }
        default: tiCyc -= 12; return;                                                                       // CKON CKOF LREX
    }
}

static void TI_HOT tiRun(void)
{
    while (tiCyc > 0)
    {
        // (Retroplex writes the VDP's registers with interrupts on, and its interrupt program reads the status: one between a
        // register's two bytes, and all that follow are wrong. So it waits for the second.)
        if (!tiNoInt && (tiST & 15) != 0 && !(tiVLate && tiVHalf && !tiIdle) && tiIntReq())
        {
            tiSwitch(tiRW(4), tiRW(6));
            tiST  &= (uint16_t)~15;
            tiIdle = false;
            tiCyc -= 22;
        }
        tiNoInt = false;
        if (tiIdle)
        {
            tiCyc = 0;
            break;
        }
        tiExec(tiFetch());
    }
}

// ---------------------------------------------------------------------------
// The keyboard: what the NABU sends, as keys of the TI's.
// ---------------------------------------------------------------------------
#define K(col, row)     (uint8_t)(((col) << 3) | (row))
#define K_FCTN          K(0, 4)
#define K_SHIFT         K(0, 5)
#define K_CTRL          K(0, 6)
#define K_NONE          0xFF

static const char tiMatrix[6][9] = { "= \r\1\1\1\1\1", ".LO92SWX", ",KI83DEC", "MJU74FRV", "NHY65GTB", "/;P01AQZ" };
static const char tiShifted[]    = "+<>:-!@#$%^&*()";
static const char tiShiftOf[]    = "=,.;/1234567890";
static const char tiFctn[]       = "?'\"|`{}[]_~\\";
static const char tiFctnOf[]     = "IOPACFGRTUWZ";

static uint8_t tiKeyOf(char c)
{
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 32);
    for (int col = 0; col < 6; col++)
    {
        for (int row = 0; row < 8; row++)
        {
            if (tiMatrix[col][row] == c)
                return K(col, row);
        }
    }
    return K_NONE;
}

// A byte from the NABU's keyboard: the key and the modifier it is typed with.
static bool tiKeyFor(uint8_t b, uint8_t *key, uint8_t *mod)
{
    const char *p;
    *mod = K_NONE;
    if (b == 0x1B)                      { *key = tiKeyOf('9'); *mod = K_FCTN; }     // BACK
    else if (b == 0x08 || b == 0x7F)    { *key = tiKeyOf('S'); *mod = K_FCTN; }     // left
    else if (b == '\t')                 { *key = tiKeyOf('7'); *mod = K_FCTN; }     // AID
    else if (b == '\r' || b == '\n')    { *key = tiKeyOf('\r'); }
    else if (b >= 1 && b <= 26)         { *key = tiKeyOf((char)('A' + b - 1)); *mod = K_CTRL; }
    else if (b < 0x20 || b >= 0x7F)     return false;
    else if ((p = strchr(tiShifted, b)) != NULL)  { *key = tiKeyOf(tiShiftOf[p - tiShifted]); *mod = K_SHIFT; }
    else if ((p = strchr(tiFctn, b)) != NULL)     { *key = tiKeyOf(tiFctnOf[p - tiFctn]); *mod = K_FCTN; }
    else                                *key = tiKeyOf((char)b);
    return *key != K_NONE;
}

// E0-E7: right left up down >>> <<< NO YES, as FCTN D S E X 8 9 4 6 (REDO BACK CLEAR PROC'D).
static const char tiSpecial[8] = "DSEX8946";

static void tiFrame(t_Z80CPU *cpu)
{
    tiFrames++;
    if (tiTapPhase != 0)
    {
        tiTapAge++;
        // Its column, in a scan of them all: the interrupt only looks at column 0, for QUIT.
        uint8_t col = tiTap[0] != K_NONE ? (uint8_t)(tiTap[0] >> 3) : 1;
        if (((tiColsRead & (1 << col)) && (tiColsRead & 0x3E)) ||
            (tiArrows == 2 && (tiColsRead & 0x40) && (tiTapPhase == 2 || tiTap[1] == TI_FIRE)))    // It reads the joystick.
            tiTapScans++;
        if (tiTapPhase == 1 && (tiTapScans >= 3 || tiTapAge > 90))
        {
            tiTap[0]   = tiTap[1] = K_NONE;             // Up, so that the same key can come again.
            tiTapPhase = 2;
            tiTapScans = tiTapAge = 0;
        }
        else if (tiTapPhase == 2 && (tiTapScans >= 2 || tiTapAge > 30))
            tiTapPhase = 0;
    }
    tiColsRead = 0;
#ifdef NAPP_PLUGIN
    tdSave(false);
    tiAuto();
#endif
    while (tiTapPhase == 0)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
        {
            static const uint8_t stick[4] = { TI_FIRE + 2, TI_FIRE + 1, TI_FIRE + 4, TI_FIRE + 3 };    // Right left up down
            tiHeld[b - 0xE0][0] = b < 0xE4 && tiArrows == 2 ? stick[b - 0xE0] : tiKeyOf(tiSpecial[b - 0xE0]);
            tiHeld[b - 0xE0][1] = b < 0xE4 && tiArrows != 0 ? K_NONE : K_FCTN;
            tiHeldOn |= (uint8_t)(1 << (b - 0xE0));
        }
        else if (b >= 0xF0 && b < 0xF8)
            tiHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xE9)                             // PAUSE: QUIT
        {
            tiTap[0]   = tiKeyOf('=');
            tiTap[1]   = K_FCTN;
            tiTapPhase = 1;
            tiTapScans = tiTapAge = 0;
        }
#ifdef NAPP_PLUGIN
        else if (b == 0xE8)                             // SYM: the joysticks swapped.
            nfwSwap ^= 1;
#endif
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && tiKeyFor((uint8_t)b, &tiTap[0], &tiTap[1]))
        {
            if (b == ' ' && tiArrows == 2)
                tiTap[1] = TI_FIRE;
            tiTapPhase = 1;
            tiTapScans = tiTapAge = 0;
        }
    }
#ifdef NABU_HOST
    NabuHost_TiFrame();
#endif
}

// ---------------------------------------------------------------------------
// The line
// ---------------------------------------------------------------------------
void TI_HOT NabuTi_Line(t_Z80CPU *cpu)
{
    if (!tiOn)
        return;
    tiCyc += TI_LINE_CYC;
    tiRun();
    tiTimerAcc += TI_LINE_CYC;
    while (tiTimerAcc >= 64)                            // The 9901's clock: 3 MHz / 64.
    {
        tiTimerAcc -= 64;
        if (tiClock != 0 && --tiDec == 0)
        {
            tiDec      = tiClock;
            tiTimerInt = true;
        }
    }
    tiVPollStatus();
    tiSpLine(cpu);
    if (++tiY == TI_LINES)
    {
        tiY = 0;
        tiFrame(cpu);
    }
}

#ifndef NABU_HOST
void TI_HOT NabuTi_Run(t_Z80CPU *cpu)
{
    tiLineAt = tiBase + (uint64_t)tiBaseLine * 16688u / TI_LINES;
    NabuTi_Line(cpu);
    tiBaseLine++;
    uint64_t now = time_us_64(), due = tiBase + (uint64_t)tiBaseLine * 16688u / TI_LINES;
    if (now > due + 50000)                              // Too late to catch up.
    {
        tiBase     = now;
        tiBaseLine = 0;
    }
    while (time_us_64() < due)
        tight_loop_contents();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
// An F18A's colours 16-63.
static const uint16_t tiPalRest[48] = {
    0x000, 0x2C3, 0x000, 0x54F, 0x000, 0xD54, 0x000, 0x4EF, 0x000, 0xCCC, 0x000, 0xDC3, 0x000, 0xC5C, 0x000, 0xFFF,
    0x000, 0x00A, 0x0A0, 0x0AA, 0xA00, 0xA0A, 0xA50, 0xAAA, 0x555, 0x55F, 0x5F5, 0x5FF, 0xF55, 0xF5F, 0xFF5, 0xFFF,
    0x000, 0x555, 0x000, 0x00A, 0x000, 0x0A0, 0x000, 0x0AA, 0x000, 0xA00, 0x000, 0xA0A, 0x000, 0xA50, 0x000, 0xFFF,
};

// An F18A's registers and colours as a menu needs them: a TMS9918A's. Unlocked before and after.
static const uint8_t tiVPlain[][2] = { { 15, 0 }, { 47, 0 }, { 50, 0 }, { 10, 0 }, { 11, 0 }, { 19, 0 }, { 24, 0 }, { 25, 0 }, { 26, 0 }, { 27, 0 }, { 28, 0 },
    { 29, 0 }, { 30, 0 }, { 31, 0 }, { 48, 1 }, { 49, 0 }, { 51, 32 } };

static void __attribute__((noinline, optimize("Os"))) tiVColours(const uint16_t *rgb, int count)
{
    tiVSet(47, 0xC0);
    for (int i = 0; i < count; i++)
    {
        (void)NabuPC_VDP(tiCpu, false, NABU_IO_VDP_DATA, (uint8_t)(rgb[i] >> 8));
        (void)NabuPC_VDP(tiCpu, false, NABU_IO_VDP_DATA, (uint8_t)rgb[i]);
    }
    tiVSet(47, 0);
}

static void __attribute__((noinline, optimize("Os"))) tiVMakePlain(void)
{
    tiVSet(57, 0x1C);
    tiVSet(57, 0x1C);
    for (unsigned i = 0; i < sizeof(tiVPlain) / 2; i++)
        tiVSet(tiVPlain[i][0], tiVPlain[i][1]);
    if (tiPalMod)
        tiVColours(tmsColours, 16);
}

// Before the menu: what the F18A's processor made of the VRAM, that the picture can come back; then its registers for the menu.
static bool tiVStopped;                                 // Its processor was in the middle of something.
static bool tiVUsed;                                    // It ran a program of ours: its start address isn't the game's.

static void __attribute__((noinline, optimize("Os"))) tiVPut(uint16_t a, const uint8_t *p, int n)
{
    tiVCtl((uint8_t)a);
    tiVCtl((uint8_t)((a >> 8) | 0x40));
    while (n-- > 0)
    {
        tiVWait(8);
        (void)NabuPC_VDP(tiCpu, false, NABU_IO_VDP_DATA, *p++);
    }
}

static void __attribute__((noinline, optimize("Os"))) tiVGet(uint16_t a, uint8_t *p, int n)
{
    tiVCtl((uint8_t)a);
    tiVCtl((uint8_t)(a >> 8));
    tiVStamp(0);
    while (n-- > 0)
    {
        tiVSettle(6);
        *p++ = NabuPC_VDP(tiCpu, true, NABU_IO_VDP_DATA, 0);
        tiVStamp(4);
    }
}

// Its processor is given time: so long, or until it is done. True: it still runs.
static bool __attribute__((noinline, optimize("Os"))) tiVRuns(uint32_t us, bool done)
{
    bool busy = (tiVStatus(2) & 0x80) != 0;
#if defined(NAPP_PLUGIN) || !defined(NABU_HOST)
    uint64_t until = time_us_64() + us;
    while ((busy || !done) && time_us_64() < until)
    {
#ifdef NABU_HOST
        napp->idle();                                   // The next line.
#endif
        busy = (tiVStatus(2) & 0x80) != 0;
    }
#endif
    return busy;
}

static void __attribute__((noinline, optimize("Os"))) tiVGo(uint16_t a)
{
    tiVSet(56, 0);
    tiVSet(54, (uint8_t)(a >> 8));
    tiVSet(55, (uint8_t)a);
}

// A PICO9918's registers and colours, which its processor may have changed: a program for it that copies them to 3F00, where
// the TI can read. (R1 and R2 as they were. Its end is for Retroplex: the stack, if that was stopped in a subroutine.)
static const uint8_t tiVLook[] = {
    0xC8, 0x01, 0x3F, 0xC2, 0xC8, 0x02, 0x3F, 0xC4,     // MOV R1,@>3FC2  MOV R2,@>3FC4
    0x02, 0x01, 0x60, 0x00, 0x02, 0x02, 0x3F, 0x00,     // LI R1,>6000  LI R2,>3F00
    0xDC, 0xB1, 0x02, 0x81, 0x60, 0x40, 0x16, 0xFC,     // MOVB *R1+,*R2+  CI R1,>6040  JNE
    0x02, 0x01, 0x50, 0x00,                             // LI R1,>5000
    0xCC, 0xB1, 0x02, 0x81, 0x50, 0x80, 0x16, 0xFC,     // MOV *R1+,*R2+  CI R1,>5080  JNE
    0xC0, 0x60, 0x3F, 0xC2, 0xC0, 0xA0, 0x3F, 0xC4,     // MOV @>3FC2,R1  MOV @>3FC4,R2
    0x03, 0x40,                                         // IDLE
    0x02, 0x0F, 0x9F, 0xFE, 0x03, 0x40                  // LI R15,>9FFE  IDLE
};
#define TI_LOOK_END 44

static void __attribute__((noinline, optimize("Os"))) tiVLookAt(bool paused)
{
    uint8_t b[192];
    tiVPut(0x3E00, tiVLook, sizeof(tiVLook));
    if (tiVStopped && tiVLate && tiVReg[54] == 0xB4)
    {
        b[0] = 0x10; b[1] = 0;                          // JMP to what is next
        tiVPut(0x3E00 + TI_LOOK_END, b, 2);
    }
    tiVPut(0x3F00, tiVLook, 1);
    tiVUsed = true;
    tiVGo(0x3E00);
    if (tiVRuns(40000, true))
        return;
    tiVGet(0x3F00, b, sizeof(b));
    if (b[1] != 0x80 || b[54] != 0x3E)                  // It did not run.
        return;
    for (int r = 2; r < 52; r++)
        if (r < 8 || r == 10 || r == 11 || (r >= 24 && r <= 36) || r == 49 || r == 51)
            tiVReg[r] = b[r];
    for (int i = 0; i < 64; i++)
    {
        uint16_t c = (uint16_t)((b[64 + i * 2] & 15) << 8 | b[65 + i * 2]);
        if (paused)                                     // (dark, as it waits: what it makes them of)
            c = (uint16_t)((tiVram[0x2F80 + i * 2] & 15) << 8 | tiVram[0x2F81 + i * 2]);
        if (c != tiPal[i])
        {
            tiPal[i] = c;
            tiPalMod = true;
        }
    }
}

static void __attribute__((unused, optimize("Os"))) tiVLeave(t_Z80CPU *cpu)
{
    static const uint8_t idle[2] = { 0x03, 0x40 };
    uint8_t was[2] = { 0, 0 };
    bool    own = false;
    tiVStopped = tiVUsed = false;
    if (!tiF18 || !tiVRaw)
        return;
    (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
    tiVSet(57, 0x1C);
    tiVSet(57, 0x1C);
    tiVSet(15, 0);
    tiVSet(47, 0);
    tiVSet(48, 1);
    // Retroplex's level is a program that runs on and on. It has a pause: there it can be stopped, and started again with
    // nothing lost. (Else the menu would get its picture, and the game an end in the middle of a move.)
    if (tiVLate && tiVReg[54] == 0xB4 && tiVReg[55] == 4 && (tiVStatus(2) & 0x80))
    {
        tiVGet(0x2F10, was, 1);
        own = (was[0] & 0x40) == 0;
        was[1] = was[0] | 0x40;
        if (own)
            tiVPut(0x2F10, was + 1, 1);
        tiVStopped = tiVRuns(70000, false);
    }
    tiVSet(1, 0x80);                                    // Blank from here on.
    tiVSet(50, 0);                                      // Not started by a line or a frame anymore.
    if (!tiVStopped)
        tiVStopped = tiVRuns(20000, true);              // It is done by then, or runs all the time.
    if (tiVStopped)                                     // (A PICO9918 may go on in spite of R56: another program stops it.)
    {
        uint8_t at[2];
        tiVGet(0x3E00, at, 2);
        tiVPut(0x3E00, idle, 2);
        tiVUsed = true;
        tiVGo(0x3E00);
        tiVRuns(20000, true);
        tiVPut(0x3E00, at, 2);
    }
    tiVSet(15, 0);
    tiVGet(0, tiVram, 0x4000);
    if (own)
        tiVram[0x2F10] = was[0];
#ifdef NAPP_PLUGIN
    if (tiVOpen && napp->vdp == NAPP_VDP_PICO9918)
        tiVLookAt(own);
#endif
    tiVSet(15, 0);
    tiVMakePlain();
}

// The VDP again after something else had it (a plugin's menu): the TI's registers and VRAM, as it has them.
static void __attribute__((unused, optimize("Os"))) tiRedraw(t_Z80CPU *cpu)
{
    (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
    tiVSet(1, 0x80);                                    // Blank meanwhile.
    if (tiF18)
        tiVMakePlain();
    tiVCtl(0x00);
    tiVCtl(0x40);
    for (int i = 0; i < 0x4000; i++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, tiVram[i]);
    if (tiF18)
    {
        bool own = false;                               // A PICO9918 takes the colours it was set to again (the menu has its own).
#ifdef NAPP_PLUGIN
        own = !tiPalMod && !tiVOpen && napp->vdp == NAPP_VDP_PICO9918;
#endif
        if (!own)
            tiVColours(tiPal, tiPalMod ? 64 : 16);
        if (tiVOpen)
        {
            for (int r = 8; r < 52; r++)
                if (r != 15 && r != 47)
                    tiVSet((uint8_t)r, r == 50 ? tiVReg[50] & 0x7F : tiVReg[r]);
        }
        else
        {
            if (own)
                tiVSet(50, 0xC0);
            tiVSet(57, 0);
        }
    }
    for (int i = 0; i < 8; i++)                         // R1 last.
    {
        uint8_t r = (uint8_t)((i + 2) & 7);
        tiVSet(r, tiVMasked(r, tiVReg[r]));
    }
    if (tiF18 && tiVOpen)                               // Its processor, now that the registers are there
    {
        if (tiVStopped)                             // That program again, from its start.
        {
            tiVSet(54, tiVReg[54]);
            tiVSet(55, tiVReg[55]);
        }
        else if (tiVUsed && tiVReg[54] < 0x40)      // Its address again. (Writing it is a start: of nothing.)
        {
            static const uint8_t idle[2] = { 0x03, 0x40 };
            uint16_t at = (uint16_t)((tiVReg[54] << 8 | tiVReg[55]) & 0x3FFE);
            tiVPut(at, idle, 2);
            tiVGo((uint16_t)(tiVReg[54] << 8 | tiVReg[55]));
            tiVRuns(1000, true);
            tiVPut(at, tiVram + at, 2);
        }
    }
    tiVStopped = tiVUsed = false;
    tiVReal = 0xFFFF;
    if (tiVRaw)                                         // Where the TI was.
    {
        uint16_t a = (uint16_t)(tiVA - (tiVOpen ? (int8_t)tiVReg[48] : 1)) & 0x3FFF;
        tiVCtl((uint8_t)a);
        tiVCtl((uint8_t)(a >> 8));
        tiVStamp(0);
    }
    if (tiVOpen)
    {
        if (tiVReg[47] & 0x80)
            tiVSet(47, tiVReg[47]);
        tiPalHalf = false;
        tiVSet(15, tiVReg[15] & 0x1F);
    }
}

void NabuTi_Start(t_Z80CPU *cpu)
{
    const uint8_t *img = TI_IMG(cpu);

    tiCpu = cpu;
    memcpy(tiRom, img + TI_ROM_AT, sizeof(tiRom));
    memcpy(tiGrom, img + TI_GROM_AT, sizeof(tiGrom));
    tiBanks   = img[TI_H_BANKS] | (img[TI_H_BANKS + 1] << 8);
    tiRamMask = img[TI_H_RAM];
    tiInvert  = img[TI_H_INVERT] != 0;
    memset(tiCartBuf, 0, sizeof(tiCartBuf));
    if (tiBanks == 0)
    {
        tiBanks = 1;
        tiCart  = tiCartBuf;
    }
    else if (tiBanks * 0x2000u <= sizeof(tiCartBuf))
    {
        memcpy(tiCartBuf, img + TI_BANKS_AT, tiBanks * 0x2000u);
        tiCart = tiCartBuf;
    }
    else
        tiCart = img + TI_BANKS_AT;
    memset(tiCartRam, 0, sizeof(tiCartRam));
    tiCartSelect(0);
    spRom = img[TI_H_SPEECH] ? img + TI_SPEECH_AT : NULL;
    tiVLate = memcmp(tiCart + 0x11, "RETROPLEX ", 10) == 0;
    tiArrows = tiVLate;                                 // It looks for FCTN first, and then sees only that.
    spReset();
    spLevel = false;
    spFrac = spFrames = 0;
    spAddr = 0;
    spBit = spLa = 0;
    memset(tiRam, 0, sizeof(tiRam));
    memset(tiPad, 0, sizeof(tiPad));
    memset(tiVram, 0, sizeof(tiVram));
    memset(tiVReg, 0, sizeof(tiVReg));
    tiVA = 0;
    tiVReal = 0xFFFF;
    tiVHalf = false;
    tiF18 = NabuF18A_Present(cpu);
    tiVOpen = tiVKey = tiVRaw = tiPalHalf = tiVStopped = false;
    tiVSt1 = tiPalLate = 0;
    if (tiF18)                                          // Locked, and as it was before a game.
    {
        (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
        tiVMakePlain();
        tiVSet(57, 0);
        memcpy(tiPal, tmsColours, sizeof(tmsColours));
        for (int i = 16; i < 64; i++)
            tiPal[i] = tiPalRest[i - 16];
    }
    tiPalMod = false;
    tiVReg[48] = 1;
    tiVReg[51] = 32;
    tiVSt = tiVBuf = tiVFirst = 0;
    tiVWrites = 0;
    tiGA = 0;
    tiGBuf = 0;
    tiGHalf = tiGRHalf = false;
    tiMask = 0;
    tiPins = 0xFFFF;
    tiClockMode = tiTimerInt = false;
    tiClock = tiDec = tiDecLatch = 0;
    tiTimerAcc = 0;
    tiTap[0] = tiTap[1] = K_NONE;
    tiTapPhase = tiTapScans = tiTapAge = 0;
    tiColsRead = 0;
    tiHeldOn = 0;
    tiY = 0;
    tiFrames = tiInstr = 0;
    tiCyc = 0;
    tiIdle = tiNoInt = false;
    tiST = 0;
    TI_IFDISK(tdReset());
    tiWP = tiRW(0) & 0xFFFE;
    tiPC = tiRW(2) & 0xFFFE;
#ifndef NABU_HOST
    tiFast     = tiF18;
    tiBase     = time_us_64();
    tiBaseLine = 0;
    tiVLast    = 0;
#endif
    tiOn = true;
    debugf("NabuTi: %lu banks%s, GROMs %02X, RAM %X%s\r\n", (unsigned long)tiBanks, tiInvert ? " inverted" : "", img[TI_H_GROMS], tiRamMask, spRom != NULL ? ", speech" : "");
}

void NabuTi_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    tiOn = false;
}

// ---------------------------------------------------------------------------
// The loader. In flash, and none of the variables above: the plugin isn't loaded while the menu runs.
// ---------------------------------------------------------------------------
// Once, at the start: small (the plugin has all of its SRAM in use).
#pragma GCC push_options
#pragma GCC optimize ("Os")
static bool tiExt(const char *path, const char *ext)
{
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    return dot != NULL && (slash == NULL || dot > slash) && strcasecmp(dot + 1, ext) == 0;
}

bool NabuTi_IsFile(const char *path, bool tiFolder)
{
    return tiExt(path, "ctg") ||
           (tiFolder && (tiExt(path, "zip") || tiExt(path, "bin") || tiExt(path, "c") || tiExt(path, "d") || tiExt(path, "g")));
}

static int tiReadFile(const char *path, uint8_t *to, int max)
{
    uint8_t *p = to;
    return ESP_readFile(path, NULL, NULL, NULL, &p, max, false, 0);
}

// In startDir's plugins/ti99, the folder of path, the ones above it, startDir.
static int tiReadUp(const char *path, const char *startDir, const char *name, uint8_t *to, int max)
{
    char        file[MAX_IC_FILENAME_LEN + 40];
    const char *slash = strrchr(path, '/');
    int         len = slash != NULL ? (int)(slash - path) : 0, n;

    if (startDir != NULL)
    {
        snprintf(file, sizeof(file), "%s%splugins/ti99/%s", startDir, startDir[0] != '\0' ? "/" : "", name);
        if ((n = tiReadFile(file, to, max)) > 0)
            return n;
    }
    for (;;)
    {
        snprintf(file, sizeof(file), "%.*s%s%s", len, path, len > 0 ? "/" : "", name);
        if ((n = tiReadFile(file, to, max)) > 0)
            return n;
        if (len == 0)
            break;
        while (len > 0 && path[len - 1] != '/')
            len--;
        if (len > 0)
            len--;
    }
    if (startDir != NULL && startDir[0] != '\0')
    {
        snprintf(file, sizeof(file), "%s/%s", startDir, name);
        if ((n = tiReadFile(file, to, max)) > 0)
            return n;
    }
    return 0;
}

static void tiImgGrom(uint8_t *img, uint32_t at, const uint8_t *p, uint32_t n)
{
    if (at >= 0x10000)
        return;
    if (at + n > 0x10000)
        n = 0x10000 - at;
    memcpy(img + TI_GROM_AT + at, p, n);
    for (uint32_t a = at & ~0x1FFFu; a < at + n; a += 0x2000)
        img[TI_H_GROMS] |= (uint8_t)(1 << (a >> 13));
}

static uint32_t tiImgBanks(const uint8_t *img)
{
    return img[TI_H_BANKS] | (img[TI_H_BANKS + 1] << 8);
}

// A ROM of n bytes, its banks from first.
static const char *tiImgRom(uint8_t *img, uint32_t first, const uint8_t *p, uint32_t n)
{
    uint32_t banks = (n + 0x1FFF) / 0x2000;
    if (first + banks > TI_BANKS_MAX)
        return "Cartridge too big";
    for (uint32_t i = 0; i < banks; i++)
    {
        uint32_t len = n - i * 0x2000 > 0x2000 ? 0x2000 : n - i * 0x2000;
        memcpy(img + TI_BANKS_AT + (first + i) * 0x2000, p + i * 0x2000, len);
    }
    if (first + banks > tiImgBanks(img))
    {
        img[TI_H_BANKS]     = (uint8_t)(first + banks);
        img[TI_H_BANKS + 1] = (uint8_t)((first + banks) >> 8);
    }
    return NULL;
}

// What a file is: c (ROM, from bank 0), d (bank 1), g (GROM), b (TOSEC's .bin: GROM while there is room, then ROM),
// 3 (ROM, banks inverted), 8 (ROM). 0: not one.
static char tiKind(const char *name, bool inZip)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL)
        return 0;
    if (strcasecmp(dot, ".c") == 0 || strcasecmp(dot, ".d") == 0 || strcasecmp(dot, ".g") == 0)
        return (char)(dot[1] | 0x20);
    if (strcasecmp(dot, ".bin") != 0)
        return 0;
    char last = dot > name ? dot[-1] : 0;
    if (last == ')' || last == ']')
        return inZip ? 'b' : 'c';
    if (dot - name >= 2)
    {
        if (strchr("cCdDgG", last) != NULL)
            return (char)(last | 0x20);
        if (last == '3' || last == '8')
            return last;
    }
    return inZip ? 'b' : 'c';
}

static const char *tiPlace(uint8_t *img, char kind, const uint8_t *p, uint32_t n)
{
    uint32_t next = img[TI_H_GNEXT] | (img[TI_H_GNEXT + 1] << 8);

    switch (kind)
    {
        case 'c':
        case '8':
            img[TI_H_FILES] |= 1;
            return tiImgRom(img, 0, p, n);
        case '3':
            img[TI_H_INVERT] = 1;
            return tiImgRom(img, 0, p, n);
        case 'd':
            img[TI_H_FILES] |= 2;
            return tiImgRom(img, 1, p, n);
        case 'g':
            if (next != 0x6000)
                return NULL;                            // One GROM file, the first.
            break;
        case 'b':
            if (next + n > 0x10000)
                return tiImgRom(img, tiImgBanks(img), p, n);
            break;
        default:
            return NULL;
    }
    tiImgGrom(img, next, p, n);
    next += n;
    img[TI_H_GNEXT]     = (uint8_t)next;
    img[TI_H_GNEXT + 1] = (uint8_t)(next >> 8);
    return NULL;
}

// ---- ti99sim's .ctg ----
#pragma GCC pop_options

static uint32_t tiRle(const uint8_t *d, uint32_t at, uint32_t size, uint8_t *out, uint32_t want)
{
    uint32_t n = 0;
    while (n < want && at + 2 <= size)
    {
        uint32_t w = d[at] | (d[at + 1] << 8);
        at += 2;
        if (w & 0x8000)
        {
            if (at >= size)
                break;
            for (uint32_t i = 0; i < (w & 0x7FFF); i++, n++)
                if (n < want)
                    out[n] = d[at];
            at++;
        }
        else
        {
            for (uint32_t i = 0; i < w && at < size; i++, n++, at++)
                if (n < want)
                    out[n] = d[at];
        }
    }
    return at;
}

// LZW, 9 to 15 bits, MSB first: 256 clears, 257 ends. Its tables in the PSRAM.
static bool tiLzw(uint8_t *tab, const uint8_t *src, uint32_t len, uint8_t *out, uint32_t want)
{
    uint16_t *pre = (uint16_t *)tab, *slen = pre + 32768;
    uint8_t  *suf = (uint8_t *)(slen + 32768), *first = suf + 32768;
    uint32_t  bit = 0, at = 0, nbits = 9, next = 258;
    int       prev = -1;

    for (;;)
    {
        if (bit + nbits > len * 8 + 16)
            return false;
        uint32_t code = 0;
        for (uint32_t i = 0; i < nbits; i++, bit++)
        {
            uint8_t byte = (bit >> 3) < len ? src[bit >> 3] : 0;
            code = (code << 1) | ((byte >> (7 - (bit & 7))) & 1);
        }
        if (code == 256)
        {
            next  = 258;
            nbits = 9;
            prev  = -1;
            continue;
        }
        if (code == 257)
            return true;
        uint32_t l;
        uint8_t  f;
        int      walk;
        if (code < 256)
        {
            l = 1;
            f = (uint8_t)code;
            walk = (int)code;
        }
        else if (code < next)
        {
            l = slen[code];
            f = first[code];
            walk = (int)code;
        }
        else if (code == next && prev >= 0)
        {
            l = (prev < 256 ? 1 : slen[prev]) + 1;
            f = prev < 256 ? (uint8_t)prev : first[prev];
            walk = prev;
            if (at + l - 1 < want)
                out[at + l - 1] = f;                    // KwKwK: the string before, and its first.
        }
        else
            return false;
        // The string, from its end.
        uint32_t pos = at + (code == next ? l - 2 : l - 1);
        while (walk >= 256)
        {
            if (pos < want)
                out[pos] = suf[walk];
            walk = pre[walk];
            pos--;
        }
        if (pos < want)
            out[pos] = (uint8_t)walk;
        if (prev >= 0 && next < 32768)
        {
            pre[next]   = (uint16_t)prev;
            suf[next]   = f;
            slen[next]  = (uint16_t)((prev < 256 ? 1 : slen[prev]) + 1);
            first[next] = prev < 256 ? (uint8_t)prev : first[prev];
            next++;
            if (next > (1u << nbits) - 1 && nbits < 15)
                nbits++;
        }
        prev = (int)code;
        at  += l;
    }
}

// console: its ROM (pages 0 and 1) and GROMs 0-2; else a cartridge's pages 6 and 7, GROMs 3-7.
#pragma GCC push_options
#pragma GCC optimize ("Os")
static const char *tiCtg(uint8_t *tab, const uint8_t *d, uint32_t size, uint8_t *img, bool console)
{
    uint8_t  v = size > 0x52 ? d[0x50] : 0;
    uint32_t at = 0x53, pages[2] = { 0, 0 };
    uint8_t *skip = tab + 0x30000;                      // What is not wanted is unpacked here.

    if (size <= 0x53 || memcmp(d, "TI-99/4A Module", 15) != 0)
        return "Not a .ctg";
    while (at + 2 <= size)
    {
        uint32_t idx = d[at++], n = d[at++];
        uint32_t bsize = idx < 0x10 ? 0x1000 : 0x2000;
        if ((v & 0xF0) == 0x20)
            n = n == 0 ? 0 : 1u << (n - 1);
        for (uint32_t j = 0; j < n; j++)
        {
            if (at >= size)
                return "Bad .ctg";
            uint8_t  type = d[at++];
            uint8_t *to = skip;
            if (console)
            {
                if (idx <= 1 && j == 0)
                    to = img + TI_ROM_AT + idx * 0x1000;
                else if (idx >= 0x10 && idx <= 0x12 && j == 0)
                    to = img + TI_GROM_AT + (idx - 0x10) * 0x2000;
            }
            else if ((idx == 6 || idx == 7) && j < TI_BANKS_MAX)
                to = img + TI_BANKS_AT + j * 0x2000 + (idx - 6) * 0x1000;
            else if (idx >= 0x13 && idx <= 0x17 && j == 0)
            {
                to = img + TI_GROM_AT + (idx - 0x10) * 0x2000;
                img[TI_H_GROMS] |= (uint8_t)(1 << (idx - 0x10));
            }
            if (type != 2)
            {
                if (!console && (idx == 6 || idx == 7) && j == 0)
                    img[TI_H_RAM] |= (uint8_t)(1 << (idx - 6));
                continue;
            }
            if ((v & 0xF0) == 0x10)
                at = tiRle(d, at, size, to, bsize);
            else
            {
                if (at + 2 > size)
                    return "Bad .ctg";
                uint32_t s = (uint32_t)(d[at] << 8) | d[at + 1];
                at += 2;
                if (s & 0x8000)
                {
                    s &= 0x7FFF;
                    if (at + s > size)
                        return "Bad .ctg";
                    if (to != skip)
                        memcpy(to, d + at, s > bsize ? bsize : s);
                }
                else
                {
                    if (at + s > size)
                        return "Bad .ctg";
                    if (to != skip && !tiLzw(tab, d + at, s, to, bsize))
                        return "Bad .ctg";
                }
                at += s;
            }
        }
        if (!console && (idx == 6 || idx == 7))
            pages[idx - 6] = n;
    }
    if (console)
        return NULL;
    uint32_t banks = pages[0] > pages[1] ? pages[0] : pages[1];
    if (banks > TI_BANKS_MAX)
        return "Cartridge too big";
    for (uint32_t b = 0; b < banks; b++)                // Fewer of one page: they repeat.
    {
        for (int p = 0; p < 2; p++)
        {
            if (pages[p] != 0 && b >= pages[p])
                memcpy(img + TI_BANKS_AT + b * 0x2000 + p * 0x1000, img + TI_BANKS_AT + (b % pages[p]) * 0x2000 + p * 0x1000, 0x1000);
        }
    }
    img[TI_H_BANKS]     = (uint8_t)banks;
    img[TI_H_BANKS + 1] = (uint8_t)(banks >> 8);
    img[TI_H_CTG]       = 1;
    return NULL;
}

// ---- zips ----
// The files in it that are a TI's, in the order of their names.
static const char *tiZip(t_Z80CPU *cpu, const uint8_t *zip, uint32_t zsize, uint8_t *img)
{
    const uint8_t *ent[8];
    int            files, n = 0;
    const uint8_t *dir = zipDir(zip, zsize, &files);
    char           name[MAX_IC_FILENAME_LEN];

    if (dir == NULL)
        return "Not a zip";
    for (int i = 0; i < files && dir + 46 <= zip + zsize && zip32(dir) == 0x02014B50; i++)
    {
        int len = dir[28] | (dir[29] << 8);
        if (dir + 46 + len > zip + zsize)
            break;
        snprintf(name, sizeof(name), "%.*s", len, (const char *)dir + 46);
        if (n < 8 && tiKind(name, true) != 0 && zip32(dir + 24) > 0)
            ent[n++] = dir;
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    for (int i = 1; i < n; i++)                         // By name.
    {
        for (int k = i; k > 0; k--)
        {
            int la = ent[k - 1][28] | (ent[k - 1][29] << 8), lb = ent[k][28] | (ent[k][29] << 8);
            int c = strncasecmp((const char *)ent[k - 1] + 46, (const char *)ent[k] + 46, (size_t)(la < lb ? la : lb));
            if (c < 0 || (c == 0 && la <= lb))
                break;
            const uint8_t *t = ent[k];
            ent[k] = ent[k - 1];
            ent[k - 1] = t;
        }
    }
    for (int i = 0; i < n; i++)
    {
        uint32_t want = zip32(ent[i] + 24);
        int      len = ent[i][28] | (ent[i][29] << 8);
        if (want > TI_STAGE_MAX)
            return "Cartridge too big";
        snprintf(name, sizeof(name), "%.*s", len, (const char *)ent[i] + 46);
        if (!zipRead(zip, zsize, "", zip32(ent[i] + 16), TI_STAGE(cpu), want))
            return "Cannot unpack the zip";
        const char *why = tiPlace(img, tiKind(name, true), TI_STAGE(cpu), want);
        if (why != NULL)
            return why;
    }
    return n == 0 ? "No TI-99 cartridge in the zip" : NULL;
}

// A file: a zip, or a part of a cartridge.
#pragma GCC pop_options

static const char *tiNear = "";                         // The file that was opened: the ROMs may be in its folder.

static const char *tiFile(t_Z80CPU *cpu, const char *path, uint8_t *img, bool must)
{
    int n = tiReadFile(path, TI_RAW(cpu), TI_RAW_MAX + 1);
    if (n <= 0)
        return must ? "File not found" : NULL;
    if (n > TI_RAW_MAX)
        return "File too big (1.5M limit)";
    if (tiExt(path, "zip"))
        return tiZip(cpu, TI_RAW(cpu), (uint32_t)n, img);
    if (tiExt(path, "ctg"))
        return tiCtg(TI_LZW(cpu), TI_RAW(cpu), (uint32_t)n, img, false);
    char kind = tiKind(path, false);
    return kind == 0 ? "Not a TI-99 cartridge" : tiPlace(img, kind, TI_RAW(cpu), (uint32_t)n);
}

const char *NabuTi_Load(t_Z80CPU *cpu, const char *path, const char *startDir)
{
    uint8_t    *img = TI_IMG(cpu);
    char        file[MAX_IC_FILENAME_LEN + 8];
    const char *why = NULL, *part;
    int         len = (int)strlen(path);
    const char *near = tiNear[0] != '\0' ? tiNear : path;

    memset(img, 0, TI_IMG_MAX);
    img[TI_H_GNEXT + 1] = 0x60;

    // The console.
    if (tiReadUp(near, startDir, "994arom.bin", img + TI_ROM_AT, 0x2000) != 0x2000 ||
        tiReadUp(near, startDir, "994agrom.bin", img + TI_GROM_AT, 0x6000) != 0x6000)
    {
        int n = tiReadUp(near, startDir, "ti-994a.ctg", TI_RAW(cpu), TI_RAW_MAX);
        if (n <= 0 || tiCtg(TI_LZW(cpu), TI_RAW(cpu), (uint32_t)n, img, true) != NULL)
            return "Needs 994arom.bin, 994agrom.bin";
    }
    if (img[TI_ROM_AT] == 0 && img[TI_ROM_AT + 1] == 0)
        return "Bad 994arom.bin";
    // The speech ROM, if it is there: as spchrom.bin has it, the bits of each byte the other way round from the VSMs'.
    if (tiReadUp(near, startDir, "spchrom.bin", img + TI_SPEECH_AT, 0x8000) == 0x8000)
        img[TI_H_SPEECH] = 1;
    else if (tiReadUp(near, startDir, "cd2325a.vsm", img + TI_SPEECH_AT, 0x4000) == 0x4000 &&
             tiReadUp(near, startDir, "cd2326a.vsm", img + TI_SPEECH_AT + 0x4000, 0x4000) == 0x4000)
    {
        for (int i = 0; i < 0x8000; i++)
        {
            uint8_t b = img[TI_SPEECH_AT + i];
            b = (uint8_t)(((b & 0xF0) >> 4) | ((b & 0x0F) << 4));
            b = (uint8_t)(((b & 0xCC) >> 2) | ((b & 0x33) << 2));
            img[TI_SPEECH_AT + i] = (uint8_t)(((b & 0xAA) >> 1) | ((b & 0x55) << 1));
        }
        img[TI_H_SPEECH] = 1;
    }

    if (path[0] == '\0')                                // The console alone: TI BASIC.
        goto ready;

    // The cartridge: a zip and the other parts of it; a file and the others of its name (C D G).
    if (len >= (int)sizeof(file))
        return "Name too long";
    part = strstr(path, "(Part ");
    if (tiExt(path, "zip") && part != NULL && part[6] >= '1' && part[6] <= '9' && strncmp(part + 7, " of ", 4) == 0 &&
        part[11] >= '1' && part[11] <= '9' && part[12] == ')')
    {
        for (char k = '1'; k <= part[11] && why == NULL; k++)
        {
            strcpy(file, path);
            file[part + 6 - path] = k;
            why = tiFile(cpu, file, img, k == part[6]);
        }
    }
    else
    {
        char kind = tiExt(path, "zip") || tiExt(path, "ctg") ? 0 : tiKind(path, false);
        why = tiFile(cpu, path, img, true);
        if (why == NULL && kind != 0 && strchr("cdg", kind) != NULL && !tiExt(path, "bin") && len > 2)
        {
            static const char other[3] = { 'c', 'd', 'g' };
            for (int i = 0; i < 3 && why == NULL; i++)  // name.c name.d name.g
            {
                if (other[i] == kind)
                    continue;
                strcpy(file, path);
                file[len - 1] = path[len - 1] >= 'a' ? other[i] : (char)(other[i] - 32);
                why = tiFile(cpu, file, img, false);
            }
        }
        else if (why == NULL && kind != 0 && strchr("cdg", kind) != NULL && len > 5 && strchr("cCdDgG", path[len - 5]) != NULL)
        {
            static const char other[3] = { 'c', 'd', 'g' };
            for (int i = 0; i < 3 && why == NULL; i++)  // nameC.bin nameD.bin nameG.bin
            {
                if (other[i] == kind)
                    continue;
                strcpy(file, path);
                file[len - 5] = path[len - 5] >= 'a' ? other[i] : (char)(other[i] - 32);
                why = tiFile(cpu, file, img, false);
            }
        }
        if (why == NULL && img[TI_H_FILES] == 2 && tiImgBanks(img) == 2)     // Only a "d": it is the one.
        {
            memcpy(img + TI_BANKS_AT, img + TI_BANKS_AT + 0x2000, 0x2000);
            img[TI_H_BANKS] = 1;
        }
    }
    if (why != NULL)
        return why;

    uint32_t banks;
    banks = tiImgBanks(img);
    if (banks == 0 && img[TI_H_GROMS] == 0 && img[TI_H_RAM] == 0)
        return "No TI-99 cartridge in it";
    // A 379's banks: the first is the last one (the one with the header) when they are inverted.
    if (!img[TI_H_CTG] && banks > 1 && img[TI_BANKS_AT] != 0xAA && img[TI_BANKS_AT + (banks - 1) * 0x2000] == 0xAA)
        img[TI_H_INVERT] = 1;
ready:
    img[0] = 'T';
    img[1] = 'I';
    img[2] = '9';
    img[3] = '9';
    return NULL;
}
