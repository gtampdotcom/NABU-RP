/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuXt.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - an IBM PC/XT of its own (a prototype): DOS from a floppy disk image on the SD
//                  card, with an F18A or a PICO9918.
//
//                  The machine: an 80186 in real mode (NabuXtCpu.inl) at about an XT's 4.77 MHz, 640K, a video card,
//                  the 8259 and the 8253 (the timer's channel 2 is the speaker, on the AY's channel A), the
//                  keyboard on port 60h, a game port at 201h and a mouse (the NABU's joysticks: NabuXtMouse.inl).
//
//                  The BIOS is this file's own, in C: no ROM of IBM's or anyone's. Its interrupts are short
//                  pieces of code in segment F000h that call it (0F FF nn, an opcode the 186 does not have), so
//                  that a program can take them over as on a PC. INT 13h reads and writes the disk image, which
//                  is in PSRAM; what is written goes to the card too. The character set is the menu's font with
//                  code page 437's other characters drawn (menu/mkxtfont.py).
//
//                  The video cards, one of five: NabuXtVid.inl, NabuXtVidBios.inl, NabuXtVidPic.inl.
//
//                  The disk: a .ima or .vfd, or a .img in a folder named pc or dos (else a .img is the NABU's
//                  own). 160K to 2.88M; its size gives the geometry.
//
//                  A folder named "share" beside the disk image is a drive too, D: with a hard disk (NabuXtFs.inl).
//
//                  Expanded and extended memory, some 3M, in what the PC leaves of the PSRAM: NabuXtMem.inl.
//
//                  The plugin's (napp/pc) XT_386: the CPU a 386 in real mode instead (NabuXt386.inl, c386).
//
//                  Keys: as a PC's, US layout. The arrows are the arrows; <<< and >>> PgUp and PgDn; YES and NO
//                  Insert and Delete; DEL backspace. SYM then a digit: F1-F10; SYM then a letter: Alt and it;
//                  SYM then / ? or -: \ | or ~ (the NABU has none of them); SYM then left or right: Home or End.
//                  TV/NABU: the menu.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/pc): napp_fw.h is the firmware.
#include "napp_fw.h"
#include <stdarg.h>
#include <limits.h>
#include "drivers/NABU/NabuXt.h"
#include "drivers/NABU/NabuXtFont.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <limits.h>
#include <pico/stdlib.h>

#include "hardware/sync.h"
#include "hardware/timer.h"

#include "intercore.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuXt.h"
#include "drivers/NABU/NabuXtFont.h"
#endif

#ifndef NABU_HOST
#define XT_HOT          __attribute__((section(".time_critical.xt")))
#else
#define XT_HOT
#endif

#define PIC_COLOURS     256                             // The VGA's DAC.
#define PIC_PIX         uint8_t
#define PIC_REUSE
#include "NabuPic.inl"

#define PC_LINE_CYCLES  304                             // 4.77 MHz / the NABU's 15.7 kHz lines.
#define PC_FRAME_CYCLES (PC_LINE_CYCLES * 262)
#define PC_ROM_SEG      0xF000
#define PC_KEYQ         64
#define PC_DISK_USUAL   (1760u * 1024u)                 // 1.44M, and those written with more to a track.
#define PC_HOLD_US      120000                          // A key of the NABU's that sends no release: let go so long after.

static bool       pcOn;
static t_Z80CPU  *pcCpu;
static uint32_t   pcFrames;
static uint64_t   pcCycles;                             // Of slices done.
static int32_t    pcSliceStart;                         // cLeft as the slice began.
#ifdef XT_386
// The clock (the plugin's setting): the CPU's cycles for 256 of the PC's time (an XT's 4.77 MHz, the PIT's base),
// twice as many for a 386 (its instructions take about half the 8086's cycles, that the core counts).
// The CPU's cycles and the PC's time meet at the ends of slices; within one pcNow() works it out, and the PIT's
// interrupt is due when cLeft comes down to pitIrqLeft.
static uint32_t   pcRate = 256;
static uint32_t   pcRunRem, pcTimeRem;                  // What a slice's CPU cycles, the PC's time, left over.
static int32_t    pitIrqLeft = INT32_MIN;
#endif

// Memory: 4K pages. What is not there reads FFh; ROM and what is not there take writes to nowhere.
static uint8_t   *pcRd[256], *pcWr[256];
static uint8_t   *pcRam, *pcRom, *pcDisk;
static uint8_t    pcSink[4096];
static uint8_t    pcOpen[4096];

// The disk image.
static uint32_t   pcDiskSize, pcDiskMax;                // The largest that goes in: past it is NabuXtMem.inl's.
static uint8_t    pcSpt, pcHeads, pcDriveType;
static uint16_t   pcCyls;
static char       pcDiskPath[MAX_IC_FILENAME_LEN];
static uint8_t    pcDiskStatus;
static bool       pcDiskChanged;                        // Since INT 13h last asked (AH=16h): the change line.
static char       pcFirstPath[MAX_IC_FILENAME_LEN];     // The floppy it started with: the others are named from it.
static int        pcSlice1 = 1;
static uint64_t   pcEpoch;                              // The ESP's clock as the PC started (0: none); then its cycles.                         // The host's tests: PC time a NABU line, times this.

// The hard disk: an image on the card, read and written where it is (not in PSRAM).
static char       hdPath[MAX_IC_FILENAME_LEN];
static uint32_t   hdSectors;                            // 0: none.
static uint16_t   hdCyls;
static uint8_t    hdHeads, hdSpt, hdStatus;
static uint8_t   *hdBuf;                                // 8K in PSRAM: what goes to and from the card.
#define HD_CHUNK  16                                    // Sectors a job: the ESP's most.

static void pcLog(const char *fmt, ...);

// ---------------------------------------------------------------------------
// Memory and ports, for the CPU.
// ---------------------------------------------------------------------------
#ifdef NABU_HOST
static uint32_t pcWatchA, pcWatchN;                     // XT_WATCH=<address>,<bytes> (hex): the writes there, logged.
static bool     pcWatchRd;                              // XT_WATCHRD: the reads too.
static void     pcWatch(uint32_t a, uint8_t v);
static void     pcWatchR(uint32_t a, uint8_t v);
#endif

// A0000h when the VGA's planes are not one after another (chain 4 off: Mode X, the 16 colours'): pages that are this
// go to vgaRd()/vgaWr(), the sequencer's and the graphics controller's ways.
static uint8_t  vgaTrapPg[16];
static uint8_t  vgaRd(uint32_t a);
static void     vgaWr(uint32_t a, uint8_t v);

static inline uint8_t pcRead8(uint32_t a)
{
#ifdef NABU_HOST
    if (pcWatchRd && a - pcWatchA < pcWatchN)
        pcWatchR(a, pcRd[a >> 12][a & 0xFFF]);
#endif
    if (__builtin_expect(pcRd[a >> 12] == vgaTrapPg, 0))
        return vgaRd(a);
    return pcRd[a >> 12][a & 0xFFF];
}

static inline void pcWrite8(uint32_t a, uint8_t v)
{
#ifdef NABU_HOST
    if (a - pcWatchA < pcWatchN)
        pcWatch(a, v);
#ifdef XTCPU_WRITE
    XTCPU_WRITE(a);
#endif
#endif
    if (__builtin_expect(pcWr[a >> 12] == vgaTrapPg, 0))
    {
        vgaWr(a, v);
        return;
    }
    pcWr[a >> 12][a & 0xFFF] = v;
}

static uint8_t pcIn(uint16_t port);
static void    pcOut(uint16_t port, uint8_t v);
static void    pcBiosCall(uint8_t n);
static int     pcIrq(void);

static bool fsArmed;                                    // NabuXtFs.inl: DOS's first program is to be held;
static bool fsHave, fsOn;                               // there is a folder; it is a drive.
static bool fsHook(void);
static bool msArmed;                                    // NabuXtMouse.inl: the same, for INT 33h's vector.
static void msDosHook(void);
#ifdef XT_FUJI
static bool f5Hook(void);
#define PC_DOS_HOOK(n) ((n) == 0xF5 ? f5Hook() : (n) == 0x21 && AX == 0x4B00 && (msArmed ? msDosHook() : (void)0, fsArmed && fsHook()))
#else
#define PC_DOS_HOOK(n) ((n) == 0x21 && AX == 0x4B00 && (msArmed ? msDosHook() : (void)0, fsArmed && fsHook()))
#endif
#ifdef NABU_HOST
static int  pcIntLog = -1;                              // The host's: XT_INTLOG=<lines>, the INTs programs call, logged.
static void pcIntShow(uint8_t n);
#define XTCPU_INT_HOOK(n) ((pcIntLog > 0 ? pcIntShow(n) : (void)0), PC_DOS_HOOK(n))
static int  pcTraceAt = -1;                             // XT_TRACE=<AX, hex>: at INT 10h with it, the last instructions.
static void pcTrace(void);
#ifndef XTCPU_PRE                                       // mame/picoz80xt.c's XT_DIFF: each instruction, another CPU's too.
#define XTCPU_PRE() ((void)0)
#endif
#define XTCPU_TRACE() ((pcTraceAt >= 0 ? pcTrace() : (void)0), XTCPU_PRE())
#else
#define XTCPU_INT_HOOK(n) PC_DOS_HOOK(n)
#endif

#define XTCPU_HOT       XT_HOT
#ifdef XT_386
#include "NabuXt386.inl"
#else
#include "NabuXtCpu.inl"
#endif

static inline uint64_t pcNow(void)                      // In cycles.
{
#ifdef XT_386
    return pcCycles + ((uint32_t)(pcSliceStart - cLeft) * 256u + pcTimeRem) / pcRate;
#else
    return pcCycles + (uint64_t)(int64_t)(pcSliceStart - cLeft);
#endif
}

static inline uint8_t  bda8(uint16_t off)               { return pcRam[0x400 + off]; }
static inline uint16_t bda16(uint16_t off)              { return (uint16_t)(pcRam[0x400 + off] | (pcRam[0x401 + off] << 8)); }
static inline void     bdaSet8(uint16_t off, uint8_t v) { pcRam[0x400 + off] = v; }
static inline void     bdaSet16(uint16_t off, uint16_t v)
{
    pcRam[0x400 + off] = (uint8_t)v;
    pcRam[0x401 + off] = (uint8_t)(v >> 8);
}

// ---------------------------------------------------------------------------
// The 8259
// ---------------------------------------------------------------------------
static uint8_t pic8Irr, pic8Imr, pic8Isr, pic8Base, pic8Step, pic8Icw1;
static bool    pic8ReadIsr;

static void pic8Raise(int n)
{
    pic8Irr |= (uint8_t)(1u << n);
}

static void pic8Out(uint16_t port, uint8_t v)
{
    if ((port & 1) == 0)
    {
        if (v & 0x10)                                   // ICW1
        {
            pic8Icw1 = v;
            pic8Imr  = 0;
            pic8Isr  = 0;
            pic8Irr  = 0;
            pic8Step = 2;
            return;
        }
        if (v & 0x08)                                   // OCW3
        {
            if (v & 2)
                pic8ReadIsr = v & 1;
            return;
        }
        if (v & 0x20)                                   // EOI
        {
            if (v & 0x40)
                pic8Isr &= (uint8_t)~(1u << (v & 7));
            else
                for (int i = 0; i < 8; i++)
                    if (pic8Isr & (1u << i))
                    {
                        pic8Isr &= (uint8_t)~(1u << i);
                        break;
                    }
        }
        return;
    }
    if (pic8Step == 2)
    {
        pic8Base = v & 0xF8;
        pic8Step = (pic8Icw1 & 2) ? ((pic8Icw1 & 1) ? 4 : 0) : 3;
        return;
    }
    if (pic8Step == 3)
    {
        pic8Step = (pic8Icw1 & 1) ? 4 : 0;
        return;
    }
    if (pic8Step == 4)
    {
        pic8Step = 0;
        return;
    }
    pic8Imr = v;
}

static uint8_t pic8In(uint16_t port)
{
    if (port & 1)
        return pic8Imr;
    return pic8ReadIsr ? pic8Isr : pic8Irr;
}

// ---------------------------------------------------------------------------
// The 8253: 1.193 MHz, a CPU cycle in four. Counted from when it was loaded.
// ---------------------------------------------------------------------------
typedef struct
{
    uint32_t reload;                                    // 1-65536.
    uint8_t  mode, access;
    bool     loaded, latched, readHi, writeHi;
    uint16_t latch;
    uint8_t  low;
    uint64_t start;                                     // Ticks.
} t_PcPit;
static t_PcPit  pit[3];
static uint64_t pitNextIrq;                             // Cycles; ~0 if none.
static bool     pitOnceDone;

static inline uint64_t pitTicks(void)
{
    return pcNow() >> 2;
}

static uint16_t pitCount(int ch)
{
    t_PcPit *p = &pit[ch];
    if (!p->loaded)
        return (uint16_t)p->reload;
    uint64_t e = pitTicks() - p->start;
    uint32_t n = p->reload;
    switch (p->mode)
    {
    case 2:
        return (uint16_t)(n - (uint32_t)(e % n));
    case 3:
    {
        uint32_t half = n / 2 ? n / 2 : 1;
        return (uint16_t)(n - 2 * (uint32_t)(e % half));
    }
    default:
        return (uint16_t)(n - (uint32_t)e);
    }
}

static bool pitOut(int ch)
{
    t_PcPit *p = &pit[ch];
    if (!p->loaded)
        return true;
    uint64_t e = pitTicks() - p->start;
    if (p->mode == 3)
        return (e % p->reload) < (p->reload + 1) / 2;
    if (p->mode == 2)
        return (e % p->reload) != p->reload - 1;
    return e >= p->reload;
}

#ifdef XT_386
static void pitIrqAt(void)                              // pitIrqLeft from pitNextIrq, for this slice.
{
    if (pitNextIrq == ~(uint64_t)0)
        pitIrqLeft = INT32_MIN;
    else if (pitNextIrq <= pcCycles)
        pitIrqLeft = INT32_MAX;
    else
    {
        uint64_t d   = pitNextIrq - pcCycles;
        uint64_t cpu = d > 0x100000 ? 0x40000000 : (d * pcRate - pcTimeRem + 255) >> 8;
        if (cpu > 0x40000000)
            cpu = 0x40000000;
        pitIrqLeft = pcSliceStart - (int32_t)cpu;
    }
}
#endif

static void pitSchedule(void)
{
    t_PcPit *p = &pit[0];
    pitNextIrq = ~(uint64_t)0;
    if (p->loaded)
    {
        uint64_t e = pitTicks() - p->start;
        if (p->mode == 2 || p->mode == 3)
            pitNextIrq = (p->start + (e / p->reload + 1) * p->reload) << 2;
        else if (!pitOnceDone)
            pitNextIrq = (p->start + p->reload) << 2;
    }
#ifdef XT_386
    pitIrqAt();
#endif
}

static void pcSpeaker(void);
static void pcPulse(uint32_t n);

static void pitOut8(uint16_t port, uint8_t v)
{
    if (port == 0x43)
    {
        int ch = v >> 6;
        if (ch == 3)
            return;
        t_PcPit *p = &pit[ch];
        if ((v & 0x30) == 0)                            // Latch.
        {
            if (!p->latched)
            {
                p->latch   = pitCount(ch);
                p->latched = true;
                p->readHi  = false;
            }
            return;
        }
        p->access  = (v >> 4) & 3;
        p->mode    = (v >> 1) & 7;
        if (p->mode > 5)
            p->mode -= 4;
        p->readHi  = p->writeHi = false;
        p->latched = false;
        return;
    }
    int      ch = port & 3;
    t_PcPit *p  = &pit[ch];
    uint32_t n;
    if (p->access == 1)
        n = v;
    else if (p->access == 2)
        n = (uint32_t)v << 8;
    else if (!p->writeHi)
    {
        p->low     = v;
        p->writeHi = true;
        return;
    }
    else
    {
        n = p->low | ((uint32_t)v << 8);
        p->writeHi = false;
    }
    p->reload = n ? n : 65536;
    p->start  = pitTicks();
    p->loaded = true;
    if (ch == 0)
    {
        pitOnceDone = false;
        pitSchedule();
    }
    if (ch == 2)
    {
        pcSpeaker();
        if (p->mode == 0 && p->access == 1)
            pcPulse(n);
    }
}

static uint8_t pitIn8(uint16_t port)
{
    if (port == 0x43)
        return 0xFF;
    int      ch = port & 3;
    t_PcPit *p  = &pit[ch];
    uint16_t v  = p->latched ? p->latch : pitCount(ch);
    uint8_t  r;
    if (p->access == 1)
        r = (uint8_t)v;
    else if (p->access == 2)
        r = (uint8_t)(v >> 8);
    else
    {
        r = p->readHi ? (uint8_t)(v >> 8) : (uint8_t)v;
        p->readHi = !p->readHi;
        if (p->readHi)
            return r;
    }
    p->latched = false;
    return r;
}

// ---------------------------------------------------------------------------
// The speaker: the timer's channel 2, while port 61h lets it, as a tone of the AY's channel A.
// ---------------------------------------------------------------------------
static uint8_t  pcPort61 = 0x0C;
static uint16_t pcAyTone;
static bool     pcAyOn, pcAyKnown;

static void pcAy(uint8_t r, uint8_t v)
{
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_PSG_ADDR, r);
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_PSG_DATA, v);
}

static void pcSpeaker(void)
{
    bool     on   = (pcPort61 & 3) == 3 && pit[2].loaded && pit[2].mode == 3 && pit[2].reload >= 40;
    uint32_t tone = (pit[2].reload * 3u + 16) / 32;     // The AY: 1.79 MHz / 16; the timer: 1.19 MHz.
    if (tone > 0xFFF)
        tone = 0xFFF;
    if (tone == 0)
        tone = 1;
    if (pcAyKnown && on == pcAyOn && (!on || tone == pcAyTone))
        return;
    pcAyKnown = true;
    pcAyOn    = on;
    pcAyTone  = (uint16_t)tone;
    if (on)
    {
        pcAy(0, (uint8_t)tone);
        pcAy(1, (uint8_t)(tone >> 8));
    }
    pcAy(8, on ? 12 : 0);
}

// Samples on the speaker: a program's timer interrupt, some 10,000 or more a second, gives channel 2 each time a pulse as
// long as the sample is loud (mode 0, one byte). Here its part of the time between two is channel A's volume, written
// once a NABU line (sbLine).
static int      pcPulseLvl = -1;                        // 0-255 as last given; -1: no samples.
static uint64_t pcPulseAt;

static void pcPulse(uint32_t n)
{
    uint32_t all = pit[0].reload;
    if ((pcPort61 & 3) != 3 || all > 256)               // Not so many a second: a single click.
        return;
    pcPulseLvl = n >= all ? 255 : (int)(n * 255 / all);
    pcPulseAt  = pcNow();
}

// ---------------------------------------------------------------------------
// The keyboard: scan codes, set 1, one at a time on port 60h with IRQ 1.
// ---------------------------------------------------------------------------
static uint8_t  kbQ[PC_KEYQ], kbIn, kbOut;
static uint8_t  kbData;
static bool     kbFull;
static uint64_t kbNextAt;                               // Cycles: the next not before.
static uint8_t  kbHeld, kbHeldMod;                      // A key of the NABU's that sends no release: its scan code.
static uint64_t kbHeldUntil;
static bool     kbSym;
static uint8_t  pcJoySel, pcJoy, pcJoy2;                // The NABU's joysticks: left down right up fire.
static uint8_t  pcJoyPort;                              // The first as the game port has it: nothing while it is the mouse.
static uint32_t joyAt;                                  // The frame the game port was last asked in.
static uint8_t  msQIn, msQOut;                          // NabuXtMouse.inl: what waits for a program's mouse routine.
static void     msJoy(int n, uint8_t v);
static void     msNewMode(void);
static void     msRows(void);
static int      msIrq(void);
static void     msCall(void);

static void kbPut(uint8_t sc)
{
    if ((uint8_t)(kbIn - kbOut) < PC_KEYQ)
        kbQ[kbIn++ % PC_KEYQ] = sc;
}

static XT_HOT void kbDeliver(void)
{
    if (kbFull || kbIn == kbOut || pcNow() < kbNextAt)
        return;
    kbData = kbQ[kbOut++ % PC_KEYQ];
    kbFull = true;
    pic8Raise(1);
}

// US layout: the scan code of an ASCII character from 20h, bit 7 if it needs Shift.
static const uint8_t kbAscii[96] = {
    0x39, 0x82, 0xA8, 0x84, 0x85, 0x86, 0x88, 0x28, 0x8A, 0x8B, 0x89, 0x8D, 0x33, 0x0C, 0x34, 0x35,   //  !"#$%&'()*+,-./
    0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0xA7, 0x27, 0xB3, 0x0D, 0xB4, 0xB5,   // 0-9 :;<=>?
    0x83, 0x9E, 0xB0, 0xAE, 0xA0, 0x92, 0xA1, 0xA2, 0xA3, 0x97, 0xA4, 0xA5, 0xA6, 0xB2, 0xB1, 0x98,   // @A-O
    0x99, 0x90, 0x93, 0x9F, 0x94, 0x96, 0xAF, 0x91, 0xAD, 0x95, 0xAC, 0x1A, 0x2B, 0x1B, 0x87, 0x8C,   // P-Z [\]^_
    0x29, 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18,   // `a-o
    0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C, 0x9A, 0xAB, 0x9B, 0xA9, 0x0E,   // p-z {|}~ DEL
};

static void kbRelease(void)                             // The held key let go.
{
    if (kbHeld == 0)
        return;
    kbPut((uint8_t)(kbHeld | 0x80));
    if (kbHeldMod)
        kbPut((uint8_t)(kbHeldMod | 0x80));
    kbHeld = kbHeldMod = 0;
}

// A key that the NABU sends no release of: pressed now, let go a little later (pressed again: still held).
static void kbTap(uint8_t sc, uint8_t mod)
{
    if (kbHeld != 0 && (kbHeld != sc || kbHeldMod != mod))
        kbRelease();
    if (mod && kbHeld == 0)
        kbPut(mod);
    kbPut(sc);
    kbHeld      = sc;
    kbHeldMod   = mod;
    kbHeldUntil = time_us_64() + PC_HOLD_US;
}

static const uint8_t kbSpecial[8] = { 0x4D, 0x4B, 0x48, 0x50, 0x51, 0x49, 0x53, 0x52 };  // E0h-E7h

static bool pcDiskLoad(void);
static bool pvPanKey(int dir);
static uint32_t pcFileSize(const char *path);

// The floppy disks are the one it started with and those named as it with another number (disk1.img, disk2.img...),
// in order, and after the last none. With no number in its name: that one, and none.
static bool pcFloppyName(char *out, int n)              // The one numbered n, if it is there.
{
    const char *base = strrchr(pcFirstPath, '/'), *end = NULL, *start;
    for (const char *p = base != NULL ? base + 1 : pcFirstPath; *p; p++)
        if (*p >= '0' && *p <= '9')
            end = p + 1;
    if (end == NULL)
        return false;
    for (start = end; start > pcFirstPath && start[-1] >= '0' && start[-1] <= '9'; start--)
        ;
    snprintf(out, MAX_IC_FILENAME_LEN, "%.*s%d%s", (int)(start - pcFirstPath), pcFirstPath, n, end);
    return n >= 0 && pcFileSize(out) != 0;
}

static int pcFloppyNumber(const char *path)             // The number in its name; -1: none.
{
    const char *base = strrchr(path, '/'), *end = NULL, *start;
    for (const char *p = base != NULL ? base + 1 : path; *p; p++)
        if (*p >= '0' && *p <= '9')
            end = p + 1;
    if (end == NULL)
        return -1;
    for (start = end; start > path && start[-1] >= '0' && start[-1] <= '9'; start--)
        ;
    return atoi(start);
}

static void pcFloppySwap(int dir)
{
    char name[MAX_IC_FILENAME_LEN];
    int  now = pcDiskPath[0] ? pcFloppyNumber(pcDiskPath) : -2, next = -2;   // -2: no disk.
    if (pcFloppyNumber(pcFirstPath) < 0)                // Its name has no number: in and out.
        next = now == -2 ? 0 : -2;
    else if (now != -2)
        next = pcFloppyName(name, now + dir) ? now + dir : -2;
    else if (dir > 0)
        next = pcFloppyName(name, 0) ? 0 : pcFloppyName(name, 1) ? 1 : pcFloppyNumber(pcFirstPath);
    else
        for (int n = 99; n >= 0 && next == -2; n--)
            if (pcFloppyName(name, n))
                next = n;
    if (next == -2)
        pcDiskPath[0] = 0;
    else if (pcFloppyNumber(pcFirstPath) < 0)
        snprintf(pcDiskPath, sizeof(pcDiskPath), "%s", pcFirstPath);
    else
    {
        pcFloppyName(name, next);
        snprintf(pcDiskPath, sizeof(pcDiskPath), "%s", name);
    }
    if (!pcDiskLoad())
        pcDiskPath[0] = 0;
    pcDiskChanged = true;
    pcLog("NabuXt: A: %s", pcDiskPath[0] ? pcDiskPath : "(empty)");
}

static void pcKeys(void)
{
    if (kbHeld != 0 && time_us_64() >= kbHeldUntil)
        kbRelease();
    int b;
    while ((b = NabuConsole_Key()) >= 0)
    {
#ifdef XT_KEYLOG
        pcLog("NabuXt: key %02X", b);
#endif
        if (b == 0xEA)                                 // TV/NABU: the menu.
        {
            NabuMenu_Return(pcCpu);
            return;
        }
        if (b >= 0x80 && b < 0x84)
        {
            pcJoySel = b & 3;
            continue;
        }
        if (b >= 0xA0 && b < 0xC0)
        {
            if (pcJoySel < 2)
                msJoy(pcJoySel, b & 0x1F);
            continue;
        }
        if (b == 0xE8)                                  // SYM: the next key with Alt, or an F key.
        {
            kbSym = true;
            continue;
        }
        if (kbSym && (b == 0xE4 || b == 0xE5))          // SYM with >>> or <<<: the next floppy disk, or the one before.
        {
            kbSym = false;
            pcFloppySwap(b == 0xE4 ? 1 : -1);
            continue;
        }
        if (kbSym && (b == 0xE2 || b == 0xE3) && pvPanKey(b == 0xE2 ? -1 : 1))
        {
            kbSym = false;
            continue;
        }
        if (b >= 0xE0 && b < 0xE8)                      // Pressed; F0h-F7h let go.
        {
            uint8_t s = kbSpecial[b - 0xE0];
            if (kbSym && b == 0xE0)
                s = 0x4F;
            else if (kbSym && b == 0xE1)
                s = 0x47;
            kbSym = false;
            kbRelease();
            kbPut(s);
            continue;
        }
        if (b >= 0xF0 && b < 0xF8)
        {
            kbPut((uint8_t)(kbSpecial[b - 0xF0] | 0x80));
            if (b == 0xF0 || b == 0xF1)                 // SYM's End and Home: a release of one that is not down
            {                                           // does nothing.
                kbPut(0x4F | 0x80);
                kbPut(0x47 | 0x80);
            }
            continue;
        }
        if (b >= 0x80)
            continue;
        if (kbSym)
        {
            kbSym = false;
            if (b >= '1' && b <= '9')
            {
                kbTap((uint8_t)(0x3B + b - '1'), 0);
                continue;
            }
            if (b == '0')
            {
                kbTap(0x44, 0);
                continue;
            }
            if (b == '/' || b == '?' || b == '-')     // \ | and ~, which the NABU has not.
            {
                uint8_t k = kbAscii[(b == '/' ? '\\' : b == '?' ? '|' : '~') - 0x20];
                kbTap(k & 0x7F, (k & 0x80) ? 0x2A : 0);
                continue;
            }
            if (b >= 0x20 && b < 0x7F)
            {
                kbTap(kbAscii[(b >= 'A' && b <= 'Z' ? b | 0x20 : b) - 0x20] & 0x7F, 0x38);     // Alt.
                continue;
            }
        }
        if (b == 0x1B)
            kbTap(0x01, 0);
        else if (b == 0x0D)
            kbTap(0x1C, 0);
        else if (b == 0x09)
            kbTap(0x0F, 0);
        else if (b == 0x08 || b == 0x7F)
            kbTap(0x0E, 0);
        else if (b >= 1 && b <= 26)                     // CTRL and a letter.
            kbTap(kbAscii['a' - 0x20 + b - 1] & 0x7F, 0x1D);
        else if (b >= 0x20)
        {
            uint8_t k = kbAscii[b - 0x20];
            kbTap(k & 0x7F, (k & 0x80) ? 0x2A : 0);
        }
    }
}

// ---------------------------------------------------------------------------
// The video cards
// ---------------------------------------------------------------------------
#include "NabuXtVid.inl"

// ---------------------------------------------------------------------------
// Ports
// ---------------------------------------------------------------------------
static uint64_t joyStart;
static uint8_t  cmosAt;
static uint16_t xmsAll(void);

#ifdef NABU_HOST
static uint8_t pcPortSeen[8192];

static void pcPortLog(uint16_t port, bool out, uint8_t v)
{
    if (pcIntLog < 0 || (pcPortSeen[port >> 3] & (1 << (port & 7))))
        return;
    pcPortSeen[port >> 3] |= (uint8_t)(1 << (port & 7));
    pcLog("XTP %s %04X %02X at %04X:%04X", out ? "OUT" : "IN", port, v, cS[S_CS], cIp);
}

static struct { uint16_t cs, ip, ax, bx, cx, dx, si, di, ds, es, sp, f; } pcTr[4096];
static unsigned pcTrN;

static int pcTraceCs = -2;                              // XT_TRACECS=<segment, hex>: each instruction in it, logged.

static void pcTrace(void)
{
    if (pcTraceCs == -2)
        pcTraceCs = getenv("XT_TRACECS") != NULL ? (int)strtol(getenv("XT_TRACECS"), NULL, 16) : -1;
    if (cS[S_CS] == pcTraceCs)
    {
        uint32_t a = ((uint32_t)cS[S_CS] << 4) + cIp;
        pcLog("XTS %04X %02X %02X %02X %02X %02X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X F=%04X", cIp,
              pcRead8(a), pcRead8(a + 1), pcRead8(a + 2), pcRead8(a + 3), pcRead8(a + 4), AX, BX, CX, DX, SI, DI, cF);
    }
    pcTr[pcTrN++ & 4095] = (typeof(pcTr[0])){ cS[S_CS], cIp, AX, BX, CX, DX, SI, DI, cS[S_DS], cS[S_ES], SP, cF };
}

static void pcWatch(uint32_t a, uint8_t v)
{
    static int n;
    if (n++ < 400)
        pcLog("XTW %05X=%02X at %04X:%04X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X", a, v, cS[S_CS], cIp0, AX, BX, CX, DX, SI, DI);
}

static void pcWatchR(uint32_t a, uint8_t v)
{
    static int n;
    if (n++ < 400)
        pcLog("XTR %05X=%02X at %04X:%04X", a, v, cS[S_CS], cIp0);
}

static void pcIntShow(uint8_t n)
{
    static int dumpAt = -2;                             // XT_MEMDUMP=<AX, hex>: at INT 10h with it, the memory to SEGAREF/mem.bin.
    if (dumpAt == -2)
        dumpAt = getenv("XT_MEMDUMP") != NULL ? (int)strtol(getenv("XT_MEMDUMP"), NULL, 16) : -1;
    if (n == 0x10 && dumpAt >= 0 && AX == dumpAt && getenv("SEGAREF") != NULL)
    {
        char path[300];
        snprintf(path, sizeof(path), "%s/mem.bin", getenv("SEGAREF"));
        FILE *f = fopen(path, "wb");
        for (uint32_t a = 0; f != NULL && a < 0x100000; a++)
            fputc(pcRead8(a), f);
        if (f != NULL)
            fclose(f);
        dumpAt = -1;
    }
    if (n == 0x10 && pcTraceAt >= 0 && AX == pcTraceAt)
    {
        pcTraceAt = -1;
        for (unsigned i = pcTrN - 4096; i != pcTrN; i++)
        {
            typeof(pcTr[0]) *t = &pcTr[i & 4095];
            uint32_t a = ((uint32_t)t->cs << 4) + t->ip;
            pcLog("XTT %04X:%04X %02X %02X %02X %02X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X DS=%04X ES=%04X SP=%04X F=%04X",
                  t->cs, t->ip, pcRead8(a), pcRead8(a + 1), pcRead8(a + 2), pcRead8(a + 3), t->ax, t->bx, t->cx, t->dx, t->si, t->di, t->ds, t->es, t->sp, t->f);
        }
    }
    if (n == 0x28 || n == 0x2A || (n == 0x16 && (AH == 1 || AH == 2 || AH == 0x11)) || (n == 0x21 && (AH == 0x0B || AH == 0x2C)))
        return;
    pcIntLog--;
    pcLog("XTI %02X AX=%04X BX=%04X CX=%04X DX=%04X DS=%04X ES=%04X at %04X:%04X", n, AX, BX, CX, DX, cS[S_DS], cS[S_ES], cS[S_CS], cIp);
}
#else
#define pcPortLog(port, out, v) ((void)0)
#endif

#ifdef XT_SB
#include "NabuXtSb.inl"
#endif

static XT_HOT uint8_t pcIn(uint16_t port)
{
    switch (port)
    {
    case 0x20: case 0x21: return pic8In(port);
    case 0x40: case 0x41: case 0x42: case 0x43: return pitIn8(port);
    case 0x60:
        if (kbFull)
        {
            kbFull   = false;
            kbNextAt = pcNow() + 3000;
        }
        return kbData;
    case 0x61:
        return (uint8_t)((pcPort61 & 0x0F) | (pitOut(2) ? 0x20 : 0) | ((pcNow() / 72) & 1 ? 0x10 : 0));
    case 0x62:
        return (uint8_t)(pitOut(2) ? 0x20 : 0);
    case 0x71:                                          // An AT's memory of its settings: how much extended memory.
        return cmosAt == 0x17 || cmosAt == 0x30 ? (uint8_t)xmsAll() : cmosAt == 0x18 || cmosAt == 0x31 ? (uint8_t)(xmsAll() >> 8) : 0xFF;
    case 0x201:                                         // The game port: the one-shots, then the buttons (0: pressed).
    {
        uint64_t e = pcNow() - joyStart;
        uint32_t x = (pcJoyPort & 1) ? 100 : (pcJoyPort & 4) ? 5000 : 2400;
        uint32_t y = (pcJoyPort & 8) ? 100 : (pcJoyPort & 2) ? 5000 : 2400;
        return (uint8_t)(0xE0 | ((pcJoyPort & 0x10) ? 0 : 0x10) | (e < x ? 1 : 0) | (e < y ? 2 : 0));
    }
    default:
        if (port >= 0x3B0 && port <= 0x3DF)
        {
            int r = vidIn(port);
            if (r >= 0)
                return (uint8_t)r;
        }
#ifdef XT_SB
        if (sbOn)
        {
            int r = sbIn(port);
            if (r >= 0)
                return (uint8_t)r;
        }
#endif
        pcPortLog(port, false, 0xFF);
        return 0xFF;
    }
}

static XT_HOT void pcOut(uint16_t port, uint8_t v)
{
    switch (port)
    {
    case 0x20: case 0x21: pic8Out(port, v); break;
    case 0x40: case 0x41: case 0x42: case 0x43: pitOut8(port, v); break;
    case 0x61:
        if ((v & 0x80) && kbFull)                       // The XT's: the byte taken.
        {
            kbFull   = false;
            kbNextAt = pcNow() + 3000;
        }
        pcPort61 = v;
        pcSpeaker();
        break;
    case 0x70: cmosAt = v & 0x7F; break;
    case 0x201: joyStart = pcNow(); joyAt = pcFrames; break;
    default:
        if (port >= 0x3B0 && port <= 0x3DF && vidOut(port, v))
            break;
#ifdef XT_SB
        if ((port & 0xFFF8) == 0xC0 && pcCard == PC_TANDY)
        {
            tsOut(v);
            break;
        }
        if (sbOn && sbOut(port, v))
            break;
#endif
        pcPortLog(port, true, v);
        break;
    }
}

static XT_HOT int pcIrq(void)
{
#ifdef XT_386
    if (cLeft <= pitIrqLeft)
#else
    if (pcNow() >= pitNextIrq)
#endif
    {
        pic8Raise(0);
        if (pit[0].mode != 2 && pit[0].mode != 3)
            pitOnceDone = true;
        pitSchedule();
    }
    kbDeliver();
    uint8_t pend = pic8Irr & (uint8_t)~pic8Imr;
    if (pend == 0)
        return msQIn != msQOut ? msIrq() : -1;
    int n = __builtin_ctz(pend);
    if (pic8Isr & ((2u << n) - 1))                      // One as high is being served.
        return -1;
    pic8Irr &= (uint8_t)~(1u << n);
    pic8Isr |= (uint8_t)(1u << n);
    return pic8Base + n;
}

// ---------------------------------------------------------------------------
// The BIOS: its pieces of code in F000h, what they call.
// ---------------------------------------------------------------------------
#define ROM_FONT_HI     0xC100                          // Characters 80h-FFh (INT 1Fh).
#define ROM_STUBS       0xD000
#define ROM_DISKPARM    0xEFC7
#define ROM_HDPARM      0xE401                          // Drive C:'s (INT 41h).
#define ROM_FONT        0xFA6E                          // 00h-7Fh, where a PC has them.
#define ROM_VIDPARM     0xF0A4

enum { CB_FS = 0xF0, CB_FS1, CB_FS2, CB_FS3, CB_MS, CB_MS1, CB_EMS, CB_EMS1, CB_XMS, CB_FUJI, CB_POST = 0xFE };      // 0F FF nn: the calls into C.
static void fsRom(void);
static void msRom(void);
static void xmsRom(void);
static void emReset(void);
static void emDevice(uint32_t lol);
static bool xms2f(void);
static void int67(void);
static void xmsCall(void);
static void emDevDo(void);
static bool xmsOn(void);
static uint16_t emDevEs, emDevBx;
static void fs2f(void);
static void fsBootStep(uint8_t n);

static uint16_t romAt;                                  // Where the next piece goes.
static uint16_t romVec[256];

static uint16_t romPut(const uint8_t *code, int n)
{
    uint16_t at = romAt;
    memcpy(&pcRom[at], code, (size_t)n);
    romAt = (uint16_t)(romAt + n);
    return at;
}

#pragma GCC push_options                                // Not in a hurry: small.
#pragma GCC optimize ("Os")
static void romBuild(void)
{
    memset(pcRom, 0xFF, 65536);
    romAt = ROM_STUBS;
    const uint8_t iret[] = { 0xCF };
    uint16_t      dummy  = romPut(iret, 1);
    const uint8_t eoi[] = { 0x50, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF };
    uint16_t      irq   = romPut(eoi, sizeof(eoi));
    for (int i = 0; i < 256; i++)
        romVec[i] = dummy;
    for (int i = 0x0A; i <= 0x0F; i++)
        romVec[i] = irq;
    const uint8_t services[] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x17, 0x18, 0x19, 0x1A, 0x33 };
    for (unsigned i = 0; i < sizeof(services); i++)
    {
        uint8_t code[] = { 0x0F, 0xFF, services[i], 0xCF };
        romVec[services[i]] = romPut(code, sizeof(code));
    }
    const uint8_t i16[] = { 0xFB, 0x0F, 0xFF, 0x16, 0xCF };                                 // STI: it may wait.
    romVec[0x16] = romPut(i16, sizeof(i16));
    // The timer's, as IBM's: DS, AX and DX kept and DS 0040h for INT 1Ch, whose handlers count on it (BASIC's
    // compiler's runtime clears DX in its own and saves none of them).
    const uint8_t i08[] = { 0xFB, 0x1E, 0x50, 0x52, 0xB8, 0x40, 0x00, 0x8E, 0xD8, 0x0F, 0xFF, 0x08, 0xCD, 0x1C,
                            0xFA, 0xB0, 0x20, 0xE6, 0x20, 0x5A, 0x58, 0x1F, 0xCF };
    romVec[0x08] = romPut(i08, sizeof(i08));
    const uint8_t i09[] = { 0x50, 0xE4, 0x60, 0x0F, 0xFF, 0x09, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF };
    romVec[0x09] = romPut(i09, sizeof(i09));
    const uint8_t post[] = { 0x0F, 0xFF, CB_POST, 0xF4, 0xEB, 0xFD };                        // HLT if it did not boot.
    uint16_t      postAt = romPut(post, sizeof(post));
    fsRom();
    msRom();
    xmsRom();

    memcpy(&pcRom[ROM_FONT], xtFont, 1024);
    memcpy(&pcRom[ROM_FONT_HI], xtFont + 1024, 1024);
    const uint8_t parm[11] = { 0xDF, 0x02, 0x25, 0x02, 0x12, 0x1B, 0xFF, 0x54, 0xF6, 0x0F, 0x08 };
    memcpy(&pcRom[ROM_DISKPARM], parm, sizeof(parm));
    pcRom[ROM_DISKPARM + 4] = pcSpt ? pcSpt : 18;
    memset(&pcRom[ROM_VIDPARM], 0, 64);
    uint8_t *hp = &pcRom[ROM_HDPARM];
    memset(hp, 0, 16);
    hp[0]  = (uint8_t)hdCyls;
    hp[1]  = (uint8_t)(hdCyls >> 8);
    hp[2]  = hdHeads;
    hp[5]  = hp[6] = 0xFF;                              // No write precompensation.
    hp[8]  = hdHeads > 8 ? 0x08 : 0x00;
    hp[12] = (uint8_t)hdCyls;
    hp[13] = (uint8_t)(hdCyls >> 8);
    hp[14] = hdSpt;

    const uint8_t reset[] = { 0xEA, (uint8_t)postAt, (uint8_t)(postAt >> 8), 0x00, 0xF0 };
    memcpy(&pcRom[0xFFF0], reset, sizeof(reset));
    memcpy(&pcRom[0xFFF5], "12/10/26", 8);
    pcRom[0xFFFE] = 0xFE;                               // An XT.
    if (pcCard == PC_TANDY)                             // A Tandy 1000 by these two.
    {
        pcRom[0xFFFE] = 0xFF;
        pcRom[0xC000] = 0x21;
    }
}

// The flags the caller gets back: CF and ZF as they are now.
static void biosFlags(void)
{
    uint16_t at = (uint16_t)(SP + 4);
    uint16_t f  = cRd16(S_SS, at);
    f = (uint16_t)((f & ~(F_CF | F_ZF)) | (cF & (F_CF | F_ZF)));
    cWr16(S_SS, at, f);
}

static void biosCarry(bool on)
{
    cSetF(F_CF, on);
}

#include "NabuXtVidBios.inl"
#include "NabuXtMouse.inl"

// ---------------------------------------------------------------------------
// INT 13h: the disk image, drive A:.
// ---------------------------------------------------------------------------
static void pcDiskGeometry(void)
{
    static const struct { uint16_t k; uint8_t spt, heads, type; uint16_t cyls; } g[] = {
        { 160, 8, 1, 1, 40 }, { 180, 9, 1, 1, 40 }, { 320, 8, 2, 1, 40 }, { 360, 9, 2, 1, 40 },
        { 720, 9, 2, 3, 80 }, { 1200, 15, 2, 2, 80 }, { 1440, 18, 2, 4, 80 }, { 2880, 36, 2, 6, 80 } };
    pcSpt = 0;
    for (unsigned i = 0; i < sizeof(g) / sizeof(g[0]); i++)
        if (pcDiskSize == g[i].k * 1024u)
        {
            pcSpt       = g[i].spt;
            pcHeads     = g[i].heads;
            pcCyls      = g[i].cyls;
            pcDriveType = g[i].type;
        }
    if (pcSpt == 0 && pcDiskSize >= 512)                // The boot sector's BPB, if it has one.
    {
        uint16_t spt = (uint16_t)(pcDisk[24] | (pcDisk[25] << 8)), heads = (uint16_t)(pcDisk[26] | (pcDisk[27] << 8));
        if (spt > 0 && spt <= 63 && heads > 0 && heads <= 2)
        {
            pcSpt       = (uint8_t)spt;
            pcHeads     = (uint8_t)heads;
            pcCyls      = (uint16_t)(pcDiskSize / 512 / spt / heads);
            pcDriveType = 4;
        }
    }
}

static void pcDiskWrite(uint32_t at, uint32_t len);

static void int13hd(void);

static void int13(void)
{
    uint8_t ah = AH, al = AL, dl = (uint8_t)DX;
    uint8_t status = 0;
    if (dl >= 0x80)
    {
        int13hd();
        return;
    }
    if (dl == 0 && ah == 0x15)                          // A: is there, and tells a change of disk.
    {
        AH = 0x02;
        biosCarry(false);
        return;
    }
    if (dl == 0 && ah == 0x16)
    {
        AH = pcDiskChanged ? 0x06 : 0x00;
        biosCarry(pcDiskChanged);
        pcDiskChanged = false;
        return;
    }
    if (dl == 0 && ah == 0x08)                          // The drive's, with a disk in it or not.
    {
        uint8_t type = pcDriveType ? pcDriveType : 4;
        static const uint8_t spt[7] = { 18, 9, 15, 9, 18, 18, 36 }, cyl[7] = { 80, 40, 80, 80, 80, 80, 80 };
        AX = 0;
        BX = (uint16_t)((BX & 0xFF00) | type);
        CX = (uint16_t)(((cyl[type] - 1) << 8) | spt[type]);
        DX = (uint16_t)(((type == 1 ? 1 : 1) << 8) | 1);
        cS[S_ES] = PC_ROM_SEG;
        DI = ROM_DISKPARM;
        biosCarry(false);
        return;
    }
    if (dl != 0 || pcSpt == 0)
    {
        if (ah == 0x15)
        {
            AH = 0;                                     // Not there.
            biosCarry(false);
            return;
        }
        status = dl != 0 ? 0x80 : (ah == 0x00 ? 0x00 : 0x80);     // No B:; no disk in A:.
        if (dl == 0 && pcDiskChanged && status != 0)
            status = 0x06;
        AH = status;
        bdaSet8(0x41, status);
        biosCarry(status != 0);
        return;
    }
    switch (ah)
    {
    case 0x00:
        break;
    case 0x01:
        AL = pcDiskStatus;
        break;
    case 0x02:
    case 0x03:
    case 0x04:
    {
        unsigned cyl = (uint8_t)(CX >> 8) | ((CX & 0xC0) << 2), sec = CX & 0x3F, head = (uint8_t)(DX >> 8);
        if (sec == 0 || sec > pcSpt || head >= pcHeads || cyl >= pcCyls)
        {
            status = 0x04;
            AL     = 0;
            break;
        }
        uint32_t lba  = ((uint32_t)cyl * pcHeads + head) * pcSpt + (sec - 1);
        uint16_t buf  = BX;
        unsigned done = 0;
        for (; done < al; done++, lba++)
        {
            if ((lba + 1) * 512 > pcDiskSize)
            {
                status = 0x04;
                break;
            }
            if (ah == 0x02)
                for (int i = 0; i < 512; i++)
                    cWr8(S_ES, (uint16_t)(buf + i), pcDisk[lba * 512 + (uint32_t)i]);
            else if (ah == 0x03)
            {
                for (int i = 0; i < 512; i++)
                    pcDisk[lba * 512 + (uint32_t)i] = cRd8(S_ES, (uint16_t)(buf + i));
                pcDiskWrite(lba * 512, 512);
            }
            buf = (uint16_t)(buf + 512);
        }
        AL = (uint8_t)done;
        cLeft -= (int32_t)(done * 2000);                // Not a real drive's time: less.
        break;
    }
    case 0x05:
        break;
    case 0x17:
    case 0x18:
        break;
    default:
        status = 0x01;
        break;
    }
    pcDiskStatus = status;
    bdaSet8(0x41, status);
    AH = status;
    biosCarry(status != 0);
}

// The hard disk, drive C: (80h).
static bool hdJob(bool write, uint32_t lba, unsigned n);

static void int13hd(void)
{
    uint8_t ah = AH, dl = (uint8_t)DX;
    uint8_t status = 0;
    if (dl != 0x80 || hdSectors == 0)
    {
        AH = 0x01;
        if (dl == 0x80 || ah != 0x15)
            bdaSet8(0x74, 0x01);
        else
            AH = 0;                                     // AH=15h: not there.
        biosCarry(ah != 0x15);
        return;
    }
    switch (ah)
    {
    case 0x00: case 0x04: case 0x09: case 0x0C: case 0x0D: case 0x10: case 0x11: case 0x14:
        break;
    case 0x01:
        AL = hdStatus;
        break;
    case 0x02:
    case 0x03:
    {
        unsigned cyl = (uint8_t)(CX >> 8) | ((CX & 0xC0) << 2), sec = CX & 0x3F, head = (uint8_t)(DX >> 8), n = AL;
        if (sec == 0 || sec > hdSpt || head >= hdHeads || cyl >= hdCyls || n == 0)
        {
            status = 0x04;
            AL     = 0;
            break;
        }
        uint32_t lba  = ((uint32_t)cyl * hdHeads + head) * hdSpt + (sec - 1);
        uint32_t lin  = ((uint32_t)cS[S_ES] << 4) + BX;
        unsigned done = 0;
        if (lba + n > hdSectors)
            n = hdSectors > lba ? (unsigned)(hdSectors - lba) : 0;
        while (done < n)
        {
            unsigned k   = n - done < HD_CHUNK ? n - done : HD_CHUNK;
            uint32_t len = k * 512u, at = (lin + done * 512u) & 0xFFFFF;
            bool     flat = at + len <= 0xA0000 && (uint32_t)BX + done * 512u + len <= 0x10000;
            if (ah == 0x03)
            {
                if (flat)
                    memcpy(hdBuf, pcRam + at, len);
                else
                    for (uint32_t i = 0; i < len; i++)
                        hdBuf[i] = cRd8(S_ES, (uint16_t)(BX + done * 512u + i));
            }
            if (!hdJob(ah == 0x03, lba + done, k))
            {
                status = ah == 0x03 ? 0xCC : 0x10;
                break;
            }
            if (ah == 0x02)
            {
                if (flat)
                    memcpy(pcRam + at, hdBuf, len);
                else
                    for (uint32_t i = 0; i < len; i++)
                        cWr8(S_ES, (uint16_t)(BX + done * 512u + i), hdBuf[i]);
            }
            done += k;
        }
        if (status == 0 && done < AL)
            status = 0x04;
        AL = (uint8_t)done;
        cLeft -= (int32_t)(done * 1000);
        break;
    }
    case 0x08:
    {
        unsigned c = hdCyls - 1u;
        AX = 0;
        CX = (uint16_t)(((c & 0xFF) << 8) | ((c >> 2) & 0xC0) | hdSpt);
        DX = (uint16_t)(((hdHeads - 1) << 8) | 1);
        biosCarry(false);
        return;
    }
    case 0x15:
        AH = 0x03;
        CX = (uint16_t)(hdSectors >> 16);
        DX = (uint16_t)hdSectors;
        biosCarry(false);
        return;
    default:                                            // The IBM/MS extensions (41h...) and the rest: not here.
        status = 0x01;
        break;
    }
    hdStatus = status;
    bdaSet8(0x74, status);
    AH = status;
    biosCarry(status != 0);
}

// ---------------------------------------------------------------------------
// INT 09h and 16h: the keyboard.
// ---------------------------------------------------------------------------
static const char kbNormal[0x3A] = "\0\x1b" "1234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
static const char kbShift[0x3A]  = "\0\x1b" "!@#$%^&*()_+\b\0QWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";

static bool kbBufPut(uint16_t w)
{
    uint16_t head = bda16(0x1A), tail = bda16(0x1C), start = bda16(0x80), end = bda16(0x82);
    uint16_t next = (uint16_t)(tail + 2);
    if (next >= end)
        next = start;
    if (next == head)
        return false;
    bdaSet16(tail, w);
    bdaSet16(0x1C, next);
    return true;
}

static void int09(void)
{
    uint8_t sc = AL, flags = bda8(0x17);
    bool    up = sc & 0x80;
    uint8_t k  = sc & 0x7F;
    static const uint8_t modBit[] = { 0x36, 0x01, 0x2A, 0x02, 0x1D, 0x04, 0x38, 0x08 };
    for (int i = 0; i < 8; i += 2)
        if (k == modBit[i])
        {
            bdaSet8(0x17, up ? (uint8_t)(flags & ~modBit[i + 1]) : (uint8_t)(flags | modBit[i + 1]));
            return;
        }
    if (up)
        return;
    if (k == 0x53 && (flags & 0x0C) == 0x0C)            // Ctrl+Alt+Del: start again (the disks stay).
    {
        bdaSet16(0x72, 0x1234);
        cS[S_CS] = 0xFFFF;
        cIp      = 0;
        return;
    }
    if (k == 0x3A)
    {
        bdaSet8(0x17, flags ^ 0x40);
        return;
    }
    if (k == 0x45)
    {
        bdaSet8(0x17, flags ^ 0x20);
        return;
    }
    if (k == 0x53 && (flags & 0x0C) == 0x0C)           // CTRL ALT DEL
    {
        bdaSet16(0x72, 0x1234);
        cReset();
        return;
    }
    bool    shift = flags & 3, ctrl = flags & 4, alt = flags & 8;
    uint8_t ascii = 0, scan = k;
    if (k >= 0x3B && k <= 0x44)                         // F1-F10
        scan = (uint8_t)(alt ? k + 0x2D : ctrl ? k + 0x23 : shift ? k + 0x19 : k);
    else if (k >= 0x47 && k <= 0x53)                    // The keypad: as the arrows and the like.
    {
        if (k == 0x4A)
            ascii = '-';
        else if (k == 0x4E)
            ascii = '+';
        else if (ctrl)
        {
            static const uint8_t ctl[13] = { 0x77, 0x8D, 0x84, 0, 0x73, 0x8F, 0x74, 0, 0x75, 0x91, 0x76, 0x92, 0x93 };
            scan = ctl[k - 0x47];
        }
    }
    else if (k < 0x3A)
    {
        char c = shift ? kbShift[k] : kbNormal[k];
        if ((flags & 0x40) && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            c ^= 0x20;
        ascii = (uint8_t)c;
        if (alt)
        {
            ascii = 0;
            if (k >= 0x02 && k <= 0x0D)
                scan = (uint8_t)(k + 0x76);
        }
        else if (ctrl)
        {
            char n = kbNormal[k];
            if (n >= 'a' && n <= 'z')
                ascii = (uint8_t)(n - 'a' + 1);
            else if (k == 0x1C)
                ascii = 10;
            else if (k == 0x0E)
                ascii = 0x7F;
            else if (k == 0x1A || k == 0x1B || k == 0x2B)
                ascii = (uint8_t)(k == 0x1A ? 0x1B : k == 0x1B ? 0x1D : 0x1C);
            else if (k == 0x0C)
                ascii = 0x1F;
            else if (k == 0x03)
                ascii = 0;
            else if (k != 0x01 && k != 0x39)
                return;
        }
        else if (k == 0x0F && shift)
            ascii = 0;
    }
    else
    {
        return;
    }
    kbBufPut((uint16_t)((scan << 8) | ascii));
}

static void int16(void)
{
    uint8_t  ah = AH;
    uint16_t head = bda16(0x1A), tail = bda16(0x1C);
    switch (ah & 0xEF)
    {
    case 0x00:
        if (head == tail)
        {
            cIp     -= 3;                               // Again, after an interrupt.
            cHalted  = true;
            return;
        }
        AX = bda16(head);
        head = (uint16_t)(head + 2);
        if (head >= bda16(0x82))
            head = bda16(0x80);
        bdaSet16(0x1A, head);
        break;
    case 0x01:
        if (head == tail)
            cF |= F_ZF;
        else
        {
            AX  = bda16(head);
            cF &= ~F_ZF;
        }
        biosFlags();
        return;
    case 0x02:
        AL = bda8(0x17);
        if (ah == 0x12)
            AH = bda8(0x18);
        break;
    case 0x05:
        AL = kbBufPut(CX) ? 0 : 1;
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// The rest of the BIOS.
// ---------------------------------------------------------------------------
static void pcText(const char *s)
{
    for (; *s; s++)
        vidTeletype((uint8_t)*s, 7);
}

static void pcBoot(void)                                // The first sector of A:, or of C:, at 0000:7C00.
{
    uint8_t drive = 0;
    if (pcSpt != 0)
        memcpy(&pcRam[0x7C00], pcDisk, 512);
    else if (hdSectors != 0 && hdJob(false, 0, 1) && hdBuf[510] == 0x55 && hdBuf[511] == 0xAA)
    {
        memcpy(&pcRam[0x7C00], hdBuf, 512);
        drive = 0x80;
    }
    else
    {
        pcText(hdSectors != 0 ? "No boot disk: drive C: has no system, and A: is empty.\r\n" : "No boot disk.\r\n");
        return;
    }
    cS[S_CS] = cS[S_DS] = cS[S_ES] = cS[S_SS] = 0;
    SP  = 0x7C00;
    cIp = 0x7C00;
    DX  = drive;
    cF |= F_IF;
    pcLog("NabuXt: booting from %c:", drive ? 'C' : 'A');
}

static uint8_t pcBcd(uint32_t v)
{
    return (uint8_t)(((v / 10) % 10) << 4 | (v % 10));
}

static void pcPost(void)
{
    memset(pcRam, 0, 0x500);
    fsArmed = true;                                     // The folder a drive, the memory's device: once DOS is there.
    fsOn    = false;
    for (int i = 0; i < 256; i++)
    {
        pcRam[i * 4]     = (uint8_t)romVec[i];
        pcRam[i * 4 + 1] = (uint8_t)(romVec[i] >> 8);
        pcRam[i * 4 + 2] = (uint8_t)PC_ROM_SEG;
        pcRam[i * 4 + 3] = (uint8_t)(PC_ROM_SEG >> 8);
    }
    for (int i = 0x60; i < 0x68; i++)                   // The user's: 0.
        memset(&pcRam[i * 4], 0, 4);
    emReset();
    pcRam[0x1D * 4]     = (uint8_t)ROM_VIDPARM;
    pcRam[0x1D * 4 + 1] = (uint8_t)(ROM_VIDPARM >> 8);
    pcRam[0x1E * 4]     = (uint8_t)ROM_DISKPARM;
    pcRam[0x1E * 4 + 1] = (uint8_t)(ROM_DISKPARM >> 8);
    pcRam[0x1F * 4]     = (uint8_t)ROM_FONT_HI;
    pcRam[0x1F * 4 + 1] = (uint8_t)(ROM_FONT_HI >> 8);

    pcRam[0x41 * 4]     = (uint8_t)ROM_HDPARM;
    pcRam[0x41 * 4 + 1] = (uint8_t)(ROM_HDPARM >> 8);
    bdaSet8(0x75, hdSectors != 0 ? 1 : 0);              // Hard disks.
    bdaSet16(0x10, 0x0021);                             // A floppy disk drive, 80x25 in colour.
    if (pcEpoch != 0)                                   // The time of day, in ticks.
    {
        uint32_t sod   = (uint32_t)((pcEpoch + pcCycles / 4772727u) % 86400u);
        uint32_t ticks = (uint32_t)((uint64_t)sod * 1193180u / 65536u);
        bdaSet16(0x6C, (uint16_t)ticks);
        bdaSet16(0x6E, (uint16_t)(ticks >> 16));
    }
    bdaSet16(0x13, 640);
    bdaSet16(0x1A, 0x1E);
    bdaSet16(0x1C, 0x1E);
    bdaSet16(0x80, 0x1E);
    bdaSet16(0x82, 0x3E);

    pic8Base = 8;
    pic8Imr  = 0xBC;
    pic8Irr  = pic8Isr = 0;
    pic8Step = 0;
    memset(pit, 0, sizeof(pit));
    for (int i = 0; i < 3; i++)
    {
        pit[i].reload = 65536;
        pit[i].mode   = 3;
        pit[i].access = 3;
    }
    pit[0].loaded = true;
    pit[0].start  = pitTicks();
    pit[2].reload = 0x533;
    pitOnceDone   = false;
    pitSchedule();
    pcPort61 = 0x0C;
    kbFull   = false;

    vidStart(pcCard);
    msStart();
    pcText("NABU-RP PC (prototype)\r\n\r\n");
    pcBoot();
}

static void pcBiosCall(uint8_t n)
{
    switch (n)
    {
    case 0x08:
    {
        uint32_t t = (uint32_t)bda16(0x6C) | ((uint32_t)bda16(0x6E) << 16);
        if (++t >= 0x1800B0)
        {
            t = 0;
            bdaSet8(0x70, 1);
        }
        bdaSet16(0x6C, (uint16_t)t);
        bdaSet16(0x6E, (uint16_t)(t >> 16));
        if (bda8(0x40) > 0)
            bdaSet8(0x40, (uint8_t)(bda8(0x40) - 1));
        break;
    }
    case 0x09: int09(); break;
    case 0x10: int10(); break;
    case 0x11: AX = bda16(0x10); break;
    case 0x12: AX = bda16(0x13); break;
    case 0x13: int13(); biosFlags(); break;
    case 0x14: AX = 0x8000; break;                      // No serial port.
    case 0x15:
        if (AH == 0x88 && xmsOn())                      // Extended memory: all of it is XMS's.
        {
            AX = 0;
            biosCarry(false);
        }
        else
        {
            AH = 0x86;
            biosCarry(true);
        }
        biosFlags();
        break;
    case 0x16: int16(); break;
    case 0x17: AH = 0x29; break;                        // No printer.
    case 0x18: pcText("No ROM BASIC.\r\n"); break;
    case 0x19: pcPost(); break;                         // All again: DOS has hooked the vectors.
    case 0x1A:
        if (AH == 0)
        {
            CX = bda16(0x6E);
            DX = bda16(0x6C);
            AL = bda8(0x70);
            bdaSet8(0x70, 0);
            biosCarry(false);
        }
        else if (AH == 1)
        {
            bdaSet16(0x6E, CX);
            bdaSet16(0x6C, DX);
            biosCarry(false);
        }
        else if ((AH == 2 || AH == 4) && pcEpoch != 0) // A clock chip (an AT's), from the ESP's time.
        {
            uint64_t t    = pcEpoch + pcCycles / 4772727u;
            uint32_t days = (uint32_t)(t / 86400u), sod = (uint32_t)(t % 86400u);
            if (AH == 2)
            {
                CX = (uint16_t)((pcBcd(sod / 3600) << 8) | pcBcd(sod / 60 % 60));
                DX = (uint16_t)(pcBcd(sod % 60) << 8);
            }
            else
            {
                int32_t  z = (int32_t)days + 719468, era = z / 146097;          // Days to a date (H. Hinnant's).
                uint32_t doe = (uint32_t)(z - era * 146097);
                uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
                uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
                uint32_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
                uint32_t y = yoe + (uint32_t)era * 400 + (m <= 2);
                CX = (uint16_t)((pcBcd(y / 100) << 8) | pcBcd(y % 100));
                DX = (uint16_t)((pcBcd(m) << 8) | pcBcd(d));
            }
            biosCarry(false);
        }
        else if ((AH == 3 || AH == 5) && pcEpoch != 0)
        {
            biosCarry(false);                           // Taken, and not kept: the ESP's clock is the clock.
        }
        else
        {
            biosCarry(true);                            // No clock chip, as an XT.
        }
        biosFlags();
        break;
    case 0x33: int33(); break;
    case 0x67: int67(); break;
#ifdef XT_FUJI
    case CB_FUJI: f5Hook(); break;                        // (By its address: the CPU's own has been here already.)
#endif
    case CB_EMS: emDevEs = cS[S_ES]; emDevBx = BX; break;
    case CB_EMS1: emDevDo(); break;
    case CB_XMS: xmsCall(); break;
    case CB_MS: msCall(); break;
    case CB_MS1: msIn = false; break;
    case CB_POST: pcPost(); break;
    case CB_FS: fs2f(); break;
    case CB_FS1: case CB_FS2: case CB_FS3: fsBootStep(n); break;
    default: break;
    }
}

// ---------------------------------------------------------------------------
// The disk on the SD card: Core 0's jobs.
// ---------------------------------------------------------------------------
enum { PJ_READ, PJ_SIZE, PJ_WRITE, PJ_BURST, PJ_TIME, PJ_DIR, PJ_WFILE, PJ_STAT };
typedef struct
{
    uint8_t   op;
    bool      ok;
    char      path[MAX_IC_FILENAME_LEN];
    uint32_t  at, len;
    uint8_t  *buf;
    int       got;
    uint32_t  id;
    uint64_t  epoch;
} t_PcJob;
static t_PcJob pcJob;

static void pcJobRun(void *ctx)
{
    t_PcJob *j   = ctx;
    bool     dir = false;
    switch (j->op)
    {
    case PJ_READ:
        j->got = ESP_readFileAt(j->path, j->at, j->buf, j->len);
        j->ok  = j->got >= 0;
        break;
    case PJ_SIZE:
        j->ok = ESP_fileSize(j->path, &j->len, &dir) && !dir;
        break;
    case PJ_WRITE:
        j->ok = ESP_writeSector(j->path, (int)j->at, j->buf, (int)j->len);
        break;
    case PJ_BURST:
        j->ok = ESP_writeBurstSectors(j->path, (int)j->at, j->buf, (int)(j->len / 512));
        break;
    case PJ_DIR:                                        // A page of the listing, from entry at.
        j->got = ESP_readDirAt(j->path, j->at, (char *)j->buf, (int)j->len);
        j->ok  = j->got >= 0;
        break;
    case PJ_WFILE:                                      // Made, or emptied, with len bytes.
        j->ok = ESP_writeFile(j->path, j->buf, (int)j->len);
        break;
    case PJ_STAT:
        j->ok = ESP_fileSize(j->path, &j->len, &dir);
        j->at = dir;
        break;
    case PJ_TIME:
    {
        bool synced = false;
        j->ok = ESP_getTime(&j->epoch, &synced) && synced && j->epoch > 1600000000ull;
        break;
    }
    }
    __dmb();
}

static bool pcJobDo(void)
{
    t_Z80CPU *cpu = pcCpu;
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &pcJob;
        msg.requestId = ++pcJob.id;
        msg.jobOp.fn  = pcJobRun;
        msg.jobOp.ctx = &pcJob;
        pcJob.ok      = false;
        __dmb();
        if (!queue_try_add(&cpu->requestQueue, &msg))
            continue;
        uint64_t until = time_us_64() + 4000000;
        while (time_us_64() < until)
        {
#ifdef NABU_HOST
            NabuHost_Core0();
#endif
            NabuConsole_Idle(cpu);
            if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE)
            {
#ifndef NABU_HOST
                tight_loop_contents();
#endif
                continue;
            }
            queue_try_remove(&cpu->responseQueue, &msg);
            if (msg.context == &pcJob && msg.requestId == pcJob.id)
            {
                __dmb();
                return pcJob.ok;
            }
        }
    }
    return false;
}

static void pcDiskWrite(uint32_t at, uint32_t len)
{
    if (pcDiskPath[0] == 0)                             // The network's: only here.
        return;
    pcJob.op  = PJ_WRITE;
    snprintf(pcJob.path, sizeof(pcJob.path), "%s", pcDiskPath);
    pcJob.at  = at;
    pcJob.len = len;
    pcJob.buf = &pcDisk[at];
    if (!pcJobDo())
        pcLog("NabuXt: the disk image could not be written");
}

static bool hdJob(bool write, uint32_t lba, unsigned n)
{
    pcJob.op  = write ? PJ_BURST : PJ_READ;
    snprintf(pcJob.path, sizeof(pcJob.path), "%s", hdPath);
    pcJob.at  = lba * 512u;
    pcJob.len = n * 512u;
    pcJob.buf = hdBuf;
    return pcJobDo() && (write || pcJob.got == (int)pcJob.len);
}

static uint32_t pcFileSize(const char *path)            // 0: not there.
{
    pcJob.op = PJ_SIZE;
    snprintf(pcJob.path, sizeof(pcJob.path), "%s", path);
    return pcJobDo() ? pcJob.len : 0;
}

// C:, from its size and its partition table if it has one (the geometry it was made with), else 16 heads of 63.
static void hdOpen(const char *path, uint32_t size)
{
    snprintf(hdPath, sizeof(hdPath), "%s", path);
    hdSectors = size / 512;
    hdHeads   = 16;
    hdSpt     = 63;
    if (hdJob(false, 0, 1) && hdBuf[510] == 0x55 && hdBuf[511] == 0xAA)
    {
        uint8_t heads = 0, spt = 0;
        for (int i = 0; i < 4; i++)
        {
            const uint8_t *e = &hdBuf[446 + i * 16];
            if (e[4] == 0)
                continue;
            if (e[5] + 1 > heads)
                heads = (uint8_t)(e[5] + 1);
            if ((e[6] & 63) > spt)
                spt = e[6] & 63;
        }
        if (heads > 0 && spt > 0)
        {
            hdHeads = heads;
            hdSpt   = spt;
        }
    }
    uint32_t cyls = hdSectors / ((uint32_t)hdHeads * hdSpt);
    hdCyls = (uint16_t)(cyls > 1024 ? 1024 : cyls);
    if (hdCyls == 0)
        hdSectors = 0;
    pcLog("NabuXt: C: %s, %lu sectors, %u cylinders %u heads %u sectors", hdPath, (unsigned long)hdSectors, hdCyls, hdHeads, hdSpt);
}

#include "NabuXtFs.inl"
#include "NabuXtMem.inl"

static bool pcDiskLoad(void)
{
    pcSpt      = 0;
    pcDiskSize = 0;
    if (pcDiskPath[0] == 0)                             // No disk in A:.
        return true;
    pcJob.op = PJ_SIZE;
    snprintf(pcJob.path, sizeof(pcJob.path), "%s", pcDiskPath);
    if (!pcJobDo() || pcJob.len < 512 || pcJob.len > pcDiskMax)
        return false;
    pcDiskSize = pcJob.len;
    for (uint32_t at = 0; at < pcDiskSize; at += 32768)
    {
        pcJob.op  = PJ_READ;
        pcJob.at  = at;
        pcJob.len = pcDiskSize - at < 32768 ? pcDiskSize - at : 32768;
        pcJob.buf = &pcDisk[at];
        if (!pcJobDo() || pcJob.got != (int)pcJob.len)
            return false;
    }
    pcDiskGeometry();
    return pcSpt != 0;
}

#ifdef XT_FUJI
#include "NabuXtFuji.inl"
#endif

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
#pragma GCC pop_options
#include "NabuXtVidPic.inl"

// ---------------------------------------------------------------------------
// The clock, before the PC starts: from a NABU adapter on the HCCA port, else the ESP32's.
//   1. DJ's internet adapter (RetroNET's BA 15: the date and time as text, as asked): all of it.
//   2. The ESP32's clock, if it has been set (Wi-Fi, or the web page).
//   3. Any adapter's time packet (image 7FFFFFh, as the NABU's own software asks): the month, the day and
//      the time; its year is 84 in all of them, so the year is the one the firmware was built in (the next
//      if the date is before the build's).
// A byte at a time, a little each NABU line (under MAME the line moves only between them); a step that
// gets nothing in a while gives up.
// ---------------------------------------------------------------------------
enum { CK_IA, CK_PKT1, CK_PKT2, CK_PKT3, CK_DONE };
static struct
{
    int      phase;
    uint8_t  tx[24];
    int      txLen, txAt;
    uint8_t  rx[48];
    int      rxLen;
    bool     esc;
    uint64_t until;
    uint64_t esp;                                       // The ESP32's, if it was set; else 0.
    char     how[32];
} ck;

static void ckPsg(uint8_t reg, uint8_t v)
{
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_PSG_ADDR, reg);
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_PSG_DATA, v);
}

static uint8_t ckStatus(void)
{
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_PSG_ADDR, NABU_PSG_REG_PORTB);
    return Z80CPU_readPhysicalIO(pcCpu, NABU_IO_PSG_DATA);
}

static void ckSend(const uint8_t *b, int n, uint32_t ms)
{
    memcpy(ck.tx, b, (size_t)n);
    ck.txLen = n;
    ck.txAt  = 0;
    ck.rxLen = 0;
    ck.esc   = false;
    ck.until = time_us_64() + ms * 1000u;
}

static uint32_t ckDays(uint32_t y, uint32_t m, uint32_t d)        // Days since 1970 (H. Hinnant's).
{
    y -= m <= 2;
    uint32_t era = y / 400, yoe = y - era * 400;
    uint32_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void ckSet(uint32_t y, uint32_t mo, uint32_t d, uint32_t h, uint32_t mi, uint32_t s, const char *how)
{
    if (y < 1980 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59)
        return;
    pcEpoch = (uint64_t)ckDays(y, mo, d) * 86400u + h * 3600u + mi * 60u + s;
    snprintf(ck.how, sizeof(ck.how), "%s", how);
}

static void ckNext(int phase)
{
    ck.phase = phase;
    if (phase == CK_PKT1 && ck.esp != 0)                // The ESP32's is better than a packet's.
    {
        pcEpoch = ck.esp;
        snprintf(ck.how, sizeof(ck.how), "the ESP32");
        phase = ck.phase = CK_DONE;
    }
    if (phase == CK_PKT1)
    {
        static const uint8_t m[] = { 0x84 };
        ckSend(m, 1, 300);
    }
    else if (phase == CK_PKT2)
    {
        static const uint8_t m[] = { 0x00, 0xFF, 0xFF, 0x7F };       // Packet 0 of image 7FFFFFh.
        ckSend(m, 4, 300);
    }
    else if (phase == CK_PKT3)
    {
        static const uint8_t m[] = { 0x10, 0x06 };
        ckSend(m, 2, 300);
    }
    if (phase == CK_DONE)
    {
        ckPsg(NABU_PSG_REG_PORTA, 0);                   // No HCCA interrupt left asked for.
        pcLog("NabuXt: clock %s", pcEpoch != 0 ? ck.how : "none");
    }
}

// A byte from the adapter: true when the step has what it waited for.
static bool ckGot(uint8_t b)
{
    switch (ck.phase)
    {
    case CK_IA:                                         // A length, then "yyyy-MM-dd HH:mm:ss".
        ck.rx[ck.rxLen++] = b;
        if (ck.rxLen > 1 && ck.rxLen >= 1 + ck.rx[0])
        {
            const char *t = (const char *)&ck.rx[1];
            if (ck.rx[0] == 19 && t[4] == '-' && t[13] == ':')
                ckSet((uint32_t)atoi(t), (uint32_t)atoi(t + 5), (uint32_t)atoi(t + 8), (uint32_t)atoi(t + 11),
                      (uint32_t)atoi(t + 14), (uint32_t)atoi(t + 17), "the internet adapter");
            return true;
        }
        if (ck.rxLen >= (int)sizeof(ck.rx))
            return true;
        return false;
    case CK_PKT1:                                       // 10 06
    case CK_PKT2:                                       // E4, then 91: there is one (90: none)
        ck.rx[ck.rxLen++] = b;
        return ck.rxLen == 2;
    case CK_PKT3:                                       // The packet, 10 escaped, to 10 E1.
        if (ck.esc)
        {
            ck.esc = false;
            if (b == 0xE1)
            {
                if (ck.rxLen >= 25)                     // A 16-byte header, then the clock's 9.
                {
                    const uint8_t *t = &ck.rx[16];
                    uint32_t y = t[3] == 84 ? 0 : t[3] < 80 ? 2000u + t[3] : 1900u + t[3];
                    if (y == 0)
                    {
                        static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
                        const char *bd = __DATE__;      // "Mmm dd yyyy"
                        uint32_t by = (uint32_t)atoi(bd + 7), bm = 1, bdd = (uint32_t)atoi(bd + 4);
                        for (uint32_t i = 0; i < 12; i++)
                            if (strncmp(mon + i * 3, bd, 3) == 0)
                                bm = i + 1;
                        y = (t[4] < bm || (t[4] == bm && t[5] < bdd)) ? by + 1 : by;
                    }
                    ckSet(y, t[4], t[5], t[6], t[7], t[8], "an adapter's time packet");
                }
                return true;
            }
            if (b != 0x10)
                return true;                            // Not a packet.
        }
        else if (b == 0x10)
        {
            ck.esc = true;
            return false;
        }
        if (ck.rxLen < (int)sizeof(ck.rx))
            ck.rx[ck.rxLen++] = b;
        return false;
    }
    return true;
}

static void __attribute__((noinline)) ckStep(void)
{
    for (int k = 0; k < 8 && ck.phase != CK_DONE; k++)
    {
        uint8_t s = ckStatus();
        if (ck.txAt < ck.txLen)
        {
            ckPsg(NABU_PSG_REG_PORTA, NABU_INT_HCCA_TX);
            if ((s & 1) && (s & 0x0E) == NABU_VEC_HCCA_TX)
            {
                Z80CPU_writePhysicalIO(pcCpu, NABU_IO_HCCA, ck.tx[ck.txAt++]);
                if (ck.txAt == ck.txLen)
                    ckPsg(NABU_PSG_REG_PORTA, NABU_INT_HCCA_RX);
            }
        }
        else if ((s & 1) && (s & 0x0E) == NABU_VEC_HCCA_RX)
        {
            if (ckGot(Z80CPU_readPhysicalIO(pcCpu, NABU_IO_HCCA)))
            {
                bool ok = true;
                if (ck.phase == CK_PKT1)
                    ok = ck.rx[0] == 0x10 && ck.rx[1] == 0x06;
                if (ck.phase == CK_PKT2)
                    ok = ck.rx[0] == 0xE4 && ck.rx[1] == 0x91;
                if (ck.phase == CK_IA && pcEpoch == 0)
                    ckNext(CK_PKT1);
                else if (ck.phase == CK_IA || ck.phase == CK_PKT3 || !ok)
                    ckNext(CK_DONE);
                else
                    ckNext(ck.phase + 1);
                return;
            }
            ck.until = time_us_64() + 300000u;          // It is coming.
        }
        else
        {
            break;
        }
    }
    if (ck.phase != CK_DONE && time_us_64() > ck.until)
        ckNext(ck.phase == CK_IA ? CK_PKT1 : CK_DONE);
}

static void ckStart(void)
{
    static const char fmt[] = "yyyy-MM-dd HH:mm:ss";
    uint8_t m[3 + sizeof(fmt) - 1] = { 0xBA, 0x15, (uint8_t)(sizeof(fmt) - 1) };
    memcpy(&m[3], fmt, sizeof(fmt) - 1);
    ck.esp   = pcEpoch;                                 // As NabuXt_Start had it from the ESP32.
    pcEpoch  = 0;
    ck.how[0] = 0;
    ck.phase = CK_IA;
    ckSend(m, (int)sizeof(m), 300);
}

// ---------------------------------------------------------------------------
// Lines
// ---------------------------------------------------------------------------
static void pcSlice(int32_t cycles)
{
#ifdef XT_386
    uint32_t want = (uint32_t)cycles * pcRate + pcRunRem;
    int32_t  run  = (int32_t)(want >> 8);
    pcRunRem     = want & 255;
    pcSliceStart = cLeft + run;
    pitIrqAt();
    cRun(run);
    uint32_t used = (uint32_t)(pcSliceStart - cLeft) * 256u + pcTimeRem;
    pcCycles    += used / pcRate;
    pcTimeRem    = used % pcRate;
    pcSliceStart = cLeft;
    return;
#endif
    pcSliceStart = cLeft + cycles;
    cRun(cycles);
    pcCycles    += (uint64_t)(int64_t)(pcSliceStart - cLeft);
    pcSliceStart = cLeft;
}

void XT_HOT NabuXt_Line(t_Z80CPU *cpu)
{
    if (!pcOn)
        return;
    if (!picStep(cpu))
        return;
    if (ck.phase != CK_DONE)                            // The clock first: the PC starts when it is known.
    {
        ckStep();
        return;
    }
    pcSlice(PC_LINE_CYCLES * pcSlice1);
#ifdef XT_SB
    sbLine();
#endif
    if (picY == 0)
        pcFrame();
    if (pvKind == PV_GRAPHICS && picY < 240 && pcOn)
        pvLine(picY);
    if (picY == 240 && pvKind == PV_GRAPHICS && picDue())
        picShow(cpu);
#ifdef NABU_HOST
    if (picY == 240)
        NabuHost_XtFrame();
#endif
}

#ifndef NABU_HOST
void XT_HOT NabuXt_Run(t_Z80CPU *cpu)
{
    NabuXt_Line(cpu);
    picPace();
}
#endif

static bool pcExt(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ext) == 0;
}

static bool pcInFolder(const char *path)                // A folder named pc or dos on the way.
{
    for (const char *p = path; p != NULL; p = strchr(p, '/') != NULL ? strchr(p, '/') + 1 : NULL)
        if (strncasecmp(p, "pc/", 3) == 0 || strncasecmp(p, "dos/", 4) == 0)
            return true;
    return false;
}

bool NabuXt_IsDisk(const char *name)
{
    return pcExt(name, ".ima") || pcExt(name, ".vfd") || (pcExt(name, ".img") && pcInFolder(name));
}

void NabuXt_Start(t_Z80CPU *cpu, const char *path)
{
    pcCpu = cpu;
    snprintf(pcDiskPath, sizeof(pcDiskPath), "%s", path);     // Before the PSRAM it is in is used.
    uint8_t *mem = NXT_MEM(cpu);
    pcRam  = mem;
    pcRom  = mem + 0xA0000;
    pcDisk = mem + 0xB0000;
    memset(pcOpen, 0xFF, sizeof(pcOpen));
    for (int i = 0; i < 256; i++)
    {
        pcRd[i] = pcOpen;
        pcWr[i] = pcSink;
    }
    for (int i = 0; i < 160; i++)
        pcRd[i] = pcWr[i] = pcRam + i * 4096;
    vgaRam    = mem + NXT_VGA_RAM;
    pcVrom    = mem + NXT_VROM;
    pvFont    = mem + NXT_PVFONT;
    pcTextMem = mem + NXT_TEXT;
    memset(vgaRam, 0, NXT_VGA_SIZE);
    memset(pcTextMem, 0, 32768);
    vromBuild();
    vidMap();
    for (int i = 0; i < 16; i++)
        pcRd[0xF0 + i] = pcRom + i * 4096;

    hdBuf      = mem + 0x400000;
    fsStart(path, mem);
    hdSectors  = 0;
    hdPath[0]  = 0;
    pcDriveType = 4;
    pcDiskChanged = false;
    uint32_t size = pcFileSize(pcDiskPath);
    if (size > NXT_DISK_MAX)                            // A hard disk's image: C:, and A: empty.
    {
        hdOpen(pcDiskPath, size);
        pcDiskPath[0] = 0;
    }
    else                                                // A floppy: and C: beside it, if there is one.
    {
        char  hd[MAX_IC_FILENAME_LEN];
        char *slash = strrchr(pcDiskPath, '/');
        int   dir   = slash != NULL ? (int)(slash - pcDiskPath) + 1 : 0;
        snprintf(hd, sizeof(hd), "%.*s%s", dir, pcDiskPath, NXT_HDD_NAME);
        uint32_t hs = pcFileSize(hd);
        if (hs >= 1024u * 1024u)
            hdOpen(hd, hs);
    }
    snprintf(pcFirstPath, sizeof(pcFirstPath), "%s", pcDiskPath);
    pcJob.op = PJ_TIME;
    pcEpoch  = pcJobDo() ? pcJob.epoch : 0;
    ckStart();
    pcDiskMax = pcDiskPath[0] == 0 ? 0 : size > PC_DISK_USUAL ? NXT_DISK_MAX : PC_DISK_USUAL;
    emStart(mem, (uint32_t)(MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE);
    if (!pcDiskLoad())
        pcLog("NabuXt: the disk image could not be read, or its size is not a floppy disk's");
#ifdef NABU_HOST
    pcSlice1 = getenv("XT_TURBO") != NULL ? atoi(getenv("XT_TURBO")) : 1;
    pcIntLog = getenv("XT_INTLOG") != NULL ? atoi(getenv("XT_INTLOG")) : -1;
    if (getenv("XT_WATCH") != NULL)
    {
        char *e;
        pcWatchA = (uint32_t)strtoul(getenv("XT_WATCH"), &e, 16);
        pcWatchN = *e == ',' ? (uint32_t)strtoul(e + 1, NULL, 16) : 1;
        pcWatchRd = getenv("XT_WATCHRD") != NULL;
    }
    pcTraceAt = getenv("XT_TRACE") != NULL ? (int)strtol(getenv("XT_TRACE"), NULL, 16) : -1;
    if (pcSlice1 < 1)
        pcSlice1 = 1;
#endif
    memset(pcRam, 0, 0xA0000);
    romBuild();

    kbIn = kbOut = 0;
    kbFull   = false;
    kbNextAt = 0;
    kbHeld = kbHeldMod = 0;
    kbSym = false;
    pcJoySel = pcJoy = pcJoy2 = pcJoyPort = 0;
    joyAt = (uint32_t)-1000;
    pcAyKnown = false;
    pcPulseLvl = -1;
    pcFrames = 0;
    pcCycles = 0;
    pcFrameAt = 0;
    cLeft = 0;
    pcSliceStart = 0;
    pitNextIrq = ~(uint64_t)0;
#ifdef XT_386
    pcRunRem = pcTimeRem = 0;
    pitIrqLeft = INT32_MIN;
#endif
    cReset();

    memset(picRgb, 0, sizeof(picRgb));
    picRgbNew = true;
    picTimeStart();
#ifdef PIC_TMS
    picTms = !NabuF18A_Present(cpu);                    // Its text is Graphics II as well (pvTmsText).
    if (picTms)
        g2Init(&cpu->_z80PSRAM->RAM[NABU_HCCA_BANK * MEMORY_PAGE_SIZE]);
    picTmsTop = 20;                                     // pvGraphicsFrame() has them from then on.
    picTmsH   = 200;
#endif
    pvKind = PV_NONE;
    pcAy(7, 0x7E);                                      // Tone A only; the NABU's directions: A out, B in.
    pcAy(8, 0);
#ifdef XT_SB
    sbStart();
#endif
    pcOn       = true;
    f18Restore = true;
    if (pcDiskPath[0] != 0)
        debugf("NabuXt: A: %s, %lu bytes, %u cylinders %u heads %u sectors\r\n", pcDiskPath, (unsigned long)pcDiskSize, pcCyls, pcHeads, pcSpt);
    else
        debugf("NabuXt: A: empty\r\n");
}

// Another video card: at once, its text screen cleared (a program finds out which when it asks again; Ctrl+Alt+Del).
// To a Tandy's or from it the PC starts again: that one's screen is in the last of its 640K, where DOS has been.
static void NabuXt_SetCard(int card)
{
    if (!pcOn)
    {
        pcCard = (uint8_t)card;
        return;
    }
    if (card == pcCard)
        return;
    bool again = card == PC_TANDY || pcCard == PC_TANDY;
    vidStart((uint8_t)card);
    romBuild();
    if (again)
    {
        bdaSet16(0x72, 0x1234);
        cS[S_CS] = 0xFFFF;
        cIp      = 0;
        cF       = (uint16_t)(cF & ~(F_IF | F_TF));
        cHalted  = false;
    }
#ifdef XT_SB
    tsOff();
#endif
}

#ifdef XT_386
static const uint16_t pcClocks[] = { 4773, 8000, 10000, 12000, 16000, 20000, 25000, 33000 };     // kHz.
#define PC_NCLOCKS ((int)(sizeof(pcClocks) / sizeof(pcClocks[0])))
static int pcClockOf[2] = { 0, 4 };                    // Of those: the 186's (an XT's 4.77 MHz), the 386's (16 MHz).
#define pcClock pcClockOf[c386]

static void pcRateSet(void)                             // Between slices.
{
    pcRate    = ((uint32_t)pcClocks[pcClock] * 256u + 2386u) / 4773u * (c386 ? 2u : 1u);
    pcTimeRem = 0;
    pitIrqAt();
}

static void NabuXt_SetClock(int n)
{
    pcClock = n < 0 ? 0 : n >= PC_NCLOCKS ? PC_NCLOCKS - 1 : n;
    pcRateSet();
}

static void NabuXt_Set386(bool on)                      // The 386, or the 186: at once.
{
    c386 = on;
    cF   = (uint16_t)(on ? ((cF & 0x0FD5) | 2) : (cF | 0xF002));
    pcRateSet();
}
#endif

void NabuXt_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    if (pcOn)
    {
        pcAy(8, 0);
#ifdef XT_SB
        pcAy(9, 0);
        pcAy(10, 0);
#endif
    }
    pcOn = false;
}

static void pcLog(const char *fmt, ...)
{
    char    text[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    debugf("%s\r\n", text);
}
