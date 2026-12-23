/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuXt.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - an IBM PC/XT of its own (a prototype): DOS from a floppy disk image on the SD
//                  card, with an F18A or a PICO9918.
//
//                  The machine: an 80186 in real mode (NabuXtCpu.inl) at about an XT's 4.77 MHz, 640K, a CGA,
//                  the 8259 and the 8253 (the timer's channel 2 is the speaker, on the AY's channel A), the
//                  keyboard on port 60h, a game port at 201h (the NABU's joystick 1).
//
//                  The BIOS is this file's own, in C: no ROM of IBM's or anyone's. Its interrupts are short
//                  pieces of code in segment F000h that call it (0F FF nn, an opcode the 186 does not have), so
//                  that a program can take them over as on a PC. INT 13h reads and writes the disk image, which
//                  is in PSRAM; what is written goes to the card too. The character set is the menu's font with
//                  code page 437's other characters drawn (menu/mkxtfont.py).
//
//                  The picture: CGA text as the F18A's 40 or 80 column text with a colour per position (30
//                  rows, of which 25); the graphics modes (320x200 in 4 colours, 640x200 in 2) as tiles
//                  (NabuPic.inl), 320 columns to 256.
//
//                  The disk: a .ima or .vfd, or a .img in a folder named pc or dos (else a .img is the NABU's
//                  own). 160K to 2.88M; its size gives the geometry.
//
//                  A folder named "share" beside the disk image is a drive too, D: with a hard disk (NabuXtFs.inl).
//
//                  The plugin's (napp/pc) has two settings more. XT_386: the CPU a 386 in real mode instead
//                  (NabuXt386.inl, c386). XT_VGA: a VGA instead of the CGA (pcVga): mode 13h (320x200 in 256
//                  colours, at A0000h), the DAC (3C7h-3C9h) and INT 10h's palette calls (AH=10h), and what a
//                  program asks to find a VGA (INT 10h AX=1A00h, AH=12h BL=10h); its text modes are the CGA's.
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

#ifdef XT_VGA
#define PIC_COLOURS     256                             // The VGA's DAC.
#else
#define PIC_COLOURS     16
#endif
#define PIC_PIX         uint8_t
#define PIC_REUSE
#include "NabuPic.inl"

#define PC_LINE_CYCLES  304                             // 4.77 MHz / the NABU's 15.7 kHz lines.
#define PC_FRAME_CYCLES (PC_LINE_CYCLES * 262)
#define PC_TOP          20                              // 200 lines in the middle of 240.
#define PC_ROM_SEG      0xF000
#define PC_KEYQ         64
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
static uint8_t    pcVram[16384];                        // The CGA's, at B8000h and again at BC000h.
static uint8_t    pcSink[4096];
static uint8_t    pcOpen[4096];

// The disk image.
static uint32_t   pcDiskSize;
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

#ifdef XT_VGA
// A0000h when the VGA's planes are not one after another (chain 4 off: Mode X, the 16 colours'): pages that are this
// go to vgaRd()/vgaWr(), the sequencer's and the graphics controller's ways.
static uint8_t  vgaTrapPg[16];
static uint8_t  vgaRd(uint32_t a);
static void     vgaWr(uint32_t a, uint8_t v);
#endif

static inline uint8_t pcRead8(uint32_t a)
{
#ifdef NABU_HOST
    if (pcWatchRd && a - pcWatchA < pcWatchN)
        pcWatchR(a, pcRd[a >> 12][a & 0xFFF]);
#endif
#ifdef XT_VGA
    if (__builtin_expect(pcRd[a >> 12] == vgaTrapPg, 0))
        return vgaRd(a);
#endif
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
#ifdef XT_VGA
    if (__builtin_expect(pcWr[a >> 12] == vgaTrapPg, 0))
    {
        vgaWr(a, v);
        return;
    }
#endif
    pcWr[a >> 12][a & 0xFFF] = v;
}

static uint8_t pcIn(uint16_t port);
static void    pcOut(uint16_t port, uint8_t v);
static void    pcBiosCall(uint8_t n);
static int     pcIrq(void);

static bool fsArmed;                                    // NabuXtFs.inl: DOS's first program is to be held;
static bool fsHave, fsOn;                               // there is a folder; it is a drive.
static bool fsHook(void);
#ifdef NABU_HOST
static int  pcIntLog = -1;                              // The host's: XT_INTLOG=<lines>, the INTs programs call, logged.
static void pcIntShow(uint8_t n);
#define XTCPU_INT_HOOK(n) ((pcIntLog > 0 ? pcIntShow(n) : (void)0), (n) == 0x21 && fsArmed && AX == 0x4B00 && fsHook())
static int  pcTraceAt = -1;                             // XT_TRACE=<AX, hex>: at INT 10h with it, the last instructions.
static void pcTrace(void);
#ifndef XTCPU_PRE                                       // mame/picoz80xt.c's XT_DIFF: each instruction, another CPU's too.
#define XTCPU_PRE() ((void)0)
#endif
#define XTCPU_TRACE() ((pcTraceAt >= 0 ? pcTrace() : (void)0), XTCPU_PRE())
#else
#define XTCPU_INT_HOOK(n) ((n) == 0x21 && fsArmed && AX == 0x4B00 && fsHook())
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
        pcSpeaker();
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
static uint8_t  pcJoySel, pcJoy;                        // The NABU's joystick 1: left down right up fire.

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
            if (pcJoySel == 0)
                pcJoy = b & 0x1F;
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
// The CGA's registers
// ---------------------------------------------------------------------------
static uint8_t cgaIndex, cgaReg[18], cgaMode = 0x29, cgaColour = 0x30;

#ifdef XT_VGA
#define NXT_VGA_RAM     0x410000                        // Its 256K in the PC's PSRAM: after share's (NabuXtFs.inl).
#define NXT_VGA_SIZE    0x40000
static bool     pcVga;                                  // The setting: a VGA (else the CGA).
static bool     vgaOn13;                                // Mode 13h, and Mode X (it unchained).
static uint8_t *vgaRam;                                 // The four planes, a byte of each in turn: plane p's byte o at
                                                        // o * 4 + p. Chained (mode 13h) A0000h-AFFFFh is its first 64K.
static uint8_t  vgaCrtc[32];                            // 3D4h/3D5h, as the VGA's (cgaReg the CGA's first 18).
static uint8_t  vgaLatch[4];
static uint8_t  vgaDac[256][3];                         // 6 bits each.
static uint8_t  vgaDacW, vgaDacR, vgaDacWc, vgaDacRc;   // The DAC's indexes, and which of R G B is next.
static bool     vgaDacReading;
static uint8_t  vgaPel = 0xFF;
static uint8_t  vgaSeqI, vgaSeq[8], vgaGcI, vgaGc[16], vgaAcI, vgaAc[32], vgaMisc = 0x67;
static bool     vgaAcData;                              // 3C0h: the index or the data next.

static void vgaDefaultDac(bool all)                     // The VGA's BIOS's: the EGA's 16, greys, then 24 hues x 9.
{
    static const uint8_t ega[16][3] = { {0,0,0}, {0,0,42}, {0,42,0}, {0,42,42}, {42,0,0}, {42,0,42}, {42,21,0}, {42,42,42},
                                        {21,21,21}, {21,21,63}, {21,63,21}, {21,63,63}, {63,21,21}, {63,21,63}, {63,63,21}, {63,63,63} };
    static const uint8_t grey[16] = { 0, 5, 8, 11, 14, 17, 20, 24, 28, 32, 36, 40, 45, 50, 56, 63 };
    static const uint8_t lv[9][5] = { {0,16,31,47,63}, {31,39,47,55,63}, {45,49,54,58,63},
                                      {0,7,14,21,28}, {14,17,21,24,28}, {20,22,24,26,28},
                                      {0,4,8,12,16}, {8,10,12,14,16}, {11,12,13,15,16} };
    memcpy(vgaDac, ega, sizeof(ega));
    if (!all)
        return;
    for (int i = 0; i < 16; i++)
        vgaDac[16 + i][0] = vgaDac[16 + i][1] = vgaDac[16 + i][2] = grey[i];
    for (int ring = 0; ring < 9; ring++)
        for (int h = 0; h < 24; h++)
        {
            // Around the wheel: blue, magenta, red, yellow, green, cyan; 4 steps between each.
            int     seg = h / 4, k = h % 4;
            uint8_t lo = lv[ring][0], hi = lv[ring][4], up = lv[ring][k], dn = lv[ring][4 - k];
            uint8_t r, g, b;
            switch (seg)
            {
            case 0:  r = up; g = lo; b = hi; break;     // blue -> magenta
            case 1:  r = hi; g = lo; b = dn; break;     // magenta -> red
            case 2:  r = hi; g = up; b = lo; break;     // red -> yellow
            case 3:  r = dn; g = hi; b = lo; break;     // yellow -> green
            case 4:  r = lo; g = hi; b = up; break;     // green -> cyan
            default: r = lo; g = dn; b = hi; break;     // cyan -> blue
            }
            uint8_t *d = vgaDac[32 + ring * 24 + h];
            d[0] = r;
            d[1] = g;
            d[2] = b;
        }
    memset(vgaDac[248], 0, 8 * 3);
}

static void vgaMap(void)                                // A0000h: the planes as one (chain 4), the trap, or nothing.
{
    for (int i = 0; i < 16; i++)
    {
        uint8_t *chained = vgaRam + i * 4096;
        pcRd[0xA0 + i] = !pcVga ? pcOpen : (vgaSeq[4] & 8) ? chained : vgaTrapPg;
        pcWr[0xA0 + i] = !pcVga ? pcSink : (vgaSeq[4] & 8) ? chained : vgaTrapPg;
    }
}

static uint8_t vgaRd(uint32_t a)                        // The latches loaded; read mode 0 a plane, 1 the colour compare.
{
    const uint8_t *m = &vgaRam[(a & 0xFFFF) << 2];
    memcpy(vgaLatch, m, 4);
    if (!(vgaGc[5] & 8))
        return m[vgaGc[4] & 3];
    uint8_t r = 0xFF;
    for (int p = 0; p < 4; p++)
        if (vgaGc[7] & (1u << p))
            r &= (uint8_t)~(m[p] ^ ((vgaGc[2] >> p) & 1 ? 0xFF : 0));
    return r;
}

static void vgaWr(uint32_t a, uint8_t v)                // Write modes 0-3: the rotate, set/reset, the ALU, the bit mask.
{
    uint8_t *m    = &vgaRam[(a & 0xFFFF) << 2];
    uint8_t  mask = vgaSeq[2] & 15, wm = vgaGc[5] & 3;
    if (wm == 0 && (vgaGc[1] & 15) == 0 && vgaGc[3] == 0 && vgaGc[8] == 0xFF)
    {                                                   // Mode X's: the byte to the planes the map mask has.
        if (mask == 15)
            m[0] = m[1] = m[2] = m[3] = v;
        else
            for (int p = 0; p < 4; p++)
                if (mask & (1u << p))
                    m[p] = v;
        return;
    }
    if (wm == 1)                                        // The latches: copying within its memory.
    {
        for (int p = 0; p < 4; p++)
            if (mask & (1u << p))
                m[p] = vgaLatch[p];
        return;
    }
    int     rot = vgaGc[3] & 7, fn = (vgaGc[3] >> 3) & 3;
    uint8_t bm  = vgaGc[8];
    if (wm != 2 && rot)
        v = (uint8_t)((v >> rot) | (v << (8 - rot)));
    if (wm == 3)
        bm &= v;
    for (int p = 0; p < 4; p++)
    {
        if (!(mask & (1u << p)))
            continue;
        uint8_t sr = (vgaGc[0] >> p) & 1 ? 0xFF : 0, x;
        if (wm == 0)
            x = (vgaGc[1] >> p) & 1 ? sr : v;
        else if (wm == 2)
            x = (v >> p) & 1 ? 0xFF : 0;
        else
            x = sr;
        if (fn == 1)
            x &= vgaLatch[p];
        else if (fn == 2)
            x |= vgaLatch[p];
        else if (fn == 3)
            x ^= vgaLatch[p];
        m[p] = (uint8_t)((x & bm) | (vgaLatch[p] & ~bm));
    }
}

static void vgaOut(uint16_t port, uint8_t v)
{
    switch (port)
    {
    case 0x3C0:
        if (vgaAcData)
            vgaAc[vgaAcI & 31] = v;
        else
            vgaAcI = v;
        vgaAcData = !vgaAcData;
        break;
    case 0x3C2: vgaMisc = v; break;
    case 0x3C4: vgaSeqI = v & 7; break;
    case 0x3C5:
        vgaSeq[vgaSeqI] = v;
        if (vgaSeqI == 4)
            vgaMap();
        break;
    case 0x3C6: vgaPel = v; break;
    case 0x3C7: vgaDacR = v; vgaDacRc = 0; vgaDacReading = true; break;
    case 0x3C8: vgaDacW = v; vgaDacWc = 0; vgaDacReading = false; break;
    case 0x3C9:
        vgaDac[vgaDacW][vgaDacWc] = v & 63;
        if (++vgaDacWc == 3)
        {
            vgaDacWc = 0;
            vgaDacW++;
        }
        break;
    case 0x3CE: vgaGcI = v & 15; break;
    case 0x3CF: vgaGc[vgaGcI] = v; break;
    default: break;
    }
}

static uint8_t vgaIn(uint16_t port)
{
    switch (port)
    {
    case 0x3C0: return vgaAcI;
    case 0x3C1: return vgaAc[vgaAcI & 31];
    case 0x3C4: return vgaSeqI;
    case 0x3C5: return vgaSeq[vgaSeqI];
    case 0x3C6: return vgaPel;
    case 0x3C7: return vgaDacReading ? 3 : 0;
    case 0x3C8: return vgaDacW;
    case 0x3C9:
    {
        uint8_t v = vgaDac[vgaDacR][vgaDacRc];
        if (++vgaDacRc == 3)
        {
            vgaDacRc = 0;
            vgaDacR++;
        }
        return v;
    }
    case 0x3CC: return vgaMisc;
    case 0x3CE: return vgaGcI;
    case 0x3CF: return vgaGc[vgaGcI];
    default: return 0xFF;
    }
}
#endif

static uint8_t cgaStatus(void)
{
    uint32_t at   = (uint32_t)(pcNow() % PC_FRAME_CYCLES);
    uint32_t line = at / PC_LINE_CYCLES, x = at % PC_LINE_CYCLES;
    bool     v    = line >= 224 && line < 240;
    return (uint8_t)((v ? 0x08 : 0) | (v || line >= 200 || x >= 240 ? 0x01 : 0));
}

// ---------------------------------------------------------------------------
// Ports
// ---------------------------------------------------------------------------
static uint64_t joyStart;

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
    if (n == 0x28 || n == 0x2A || (n == 0x16 && (AH == 1 || AH == 0x11)) || (n == 0x21 && (AH == 0x0B || AH == 0x2C)))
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
    case 0x201:                                         // The game port: the one-shots, then the buttons (0: pressed).
    {
        uint64_t e = pcNow() - joyStart;
        uint32_t x = (pcJoy & 1) ? 100 : (pcJoy & 4) ? 5000 : 2400;
        uint32_t y = (pcJoy & 8) ? 100 : (pcJoy & 2) ? 5000 : 2400;
        return (uint8_t)(0xE0 | ((pcJoy & 0x10) ? 0 : 0x10) | (e < x ? 1 : 0) | (e < y ? 2 : 0));
    }
    case 0x3D5:
#ifdef XT_VGA
        if (pcVga)
            return vgaCrtc[cgaIndex];
#endif
        return cgaIndex < 18 ? cgaReg[cgaIndex] : 0xFF;
    case 0x3DA:
#ifdef XT_VGA
        vgaAcData = false;                              // The attribute controller's index next.
#endif
        return cgaStatus();
    default:
#ifdef XT_SB
        if (sbOn)
        {
            int r = sbIn(port);
            if (r >= 0)
                return (uint8_t)r;
        }
#endif
#ifdef XT_VGA
        if (pcVga && port >= 0x3C0 && port <= 0x3CF)
            return vgaIn(port);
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
    case 0x201: joyStart = pcNow(); break;
    case 0x3D4: cgaIndex = v & 31; break;
    case 0x3D5:
#ifdef XT_VGA
        vgaCrtc[cgaIndex] = v;
#endif
        if (cgaIndex < 18)
            cgaReg[cgaIndex] = v;
        break;
    case 0x3D8: cgaMode = v; break;
    case 0x3D9: cgaColour = v; break;
    default:
#ifdef XT_SB
        if (sbOn && sbOut(port, v))
            break;
#endif
#ifdef XT_VGA
        if (pcVga && port >= 0x3C0 && port <= 0x3CF)
        {
            vgaOut(port, v);
            break;
        }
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
        return -1;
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
#define ROM_FONT_HI     0xC000                          // Characters 80h-FFh (INT 1Fh).
#define ROM_STUBS       0xD000
#define ROM_DISKPARM    0xEFC7
#define ROM_HDPARM      0xE401                          // Drive C:'s (INT 41h).
#define ROM_FONT        0xFA6E                          // 00h-7Fh, where a PC has them.
#define ROM_VIDPARM     0xF0A4

enum { CB_FS = 0xF0, CB_FS1, CB_FS2, CB_FS3, CB_POST = 0xFE };      // 0F FF nn: the calls into C.
static void fsRom(void);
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
    const uint8_t services[] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x17, 0x18, 0x19, 0x1A };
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

// ---------------------------------------------------------------------------
// INT 10h: the CGA's.
// ---------------------------------------------------------------------------
static bool vidGraphics(void)
{
    uint8_t m = bda8(0x49);
    return (m >= 4 && m <= 6) || m == 0x13;
}

static uint16_t vidCols(void)
{
    return bda16(0x4A);
}

static void vidCursorHw(void)
{
    uint8_t  page = bda8(0x62);
    uint16_t pos  = bda16(0x50 + page * 2);
    uint16_t at   = (uint16_t)(bda16(0x4E) / 2 + (pos >> 8) * vidCols() + (pos & 0xFF));
    cgaReg[14] = (uint8_t)(at >> 8);
    cgaReg[15] = (uint8_t)at;
}

static void vidSetMode(uint8_t mode)
{
    static const uint8_t modeReg[7] = { 0x2C, 0x28, 0x2D, 0x29, 0x2A, 0x2E, 0x1E };
    bool keep = mode & 0x80;
    mode &= 0x7F;
#ifdef XT_VGA
    vgaOn13 = false;
    if (pcVga)
    {
        vgaDefaultDac(mode == 0x13);
        vgaPel = 0xFF;
        static const uint8_t gc[9] = { 0, 0, 0, 0, 0, 0x40, 0x05, 0x0F, 0xFF };
        memcpy(vgaGc, gc, sizeof(gc));
        if (mode != 0x13)
            vgaGc[5] = 0x10, vgaGc[6] = 0x0E;
        vgaSeq[2] = 0x0F;
        vgaSeq[4] = mode == 0x13 ? 0x0E : 0x02;
        memset(vgaCrtc, 0, sizeof(vgaCrtc));
        vgaCrtc[0x09] = mode == 0x13 ? 0x41 : 0x4F;
        vgaCrtc[0x12] = 0x8F;                           // 400 lines (and 0x07's bit 1).
        vgaCrtc[0x07] = 0x1F;
        vgaCrtc[0x13] = 40;
        vgaCrtc[0x14] = mode == 0x13 ? 0x40 : 0x1F;
        vgaCrtc[0x17] = 0xA3;
        vgaMap();
        bdaSet8(0x87, 0x60);                            // The EGA's and the VGA's bytes: 256K, a colour monitor.
        bdaSet8(0x88, 0x09);
        bdaSet8(0x89, 0x51);
        bdaSet8(0x8A, 0x08);
    }
    if (pcVga && mode == 0x13)
    {
        vgaOn13 = true;
        bdaSet8(0x49, 0x13);
        bdaSet16(0x4A, 40);
        bdaSet16(0x4C, 0xFA00);
        bdaSet16(0x4E, 0);
        for (int p = 0; p < 8; p++)
            bdaSet16(0x50 + p * 2, 0);
        bdaSet8(0x62, 0);
        bdaSet16(0x63, 0x3D4);
        bdaSet8(0x84, 24);
        bdaSet16(0x85, 8);
        cgaMode = 0x0A;                                 // Graphics, on: for what reads the CGA's (the tests').
        memset(cgaReg, 0, sizeof(cgaReg));
        if (!keep)
            memset(vgaRam, 0, NXT_VGA_SIZE);
        return;
    }
#endif
    if (mode > 6)
        mode = 3;                                       // A monochrome mode, or one of the EGA's: the nearest.
    bdaSet8(0x49, mode);
    bdaSet16(0x4A, mode == 0 || mode == 1 || mode == 4 || mode == 5 ? 40 : 80);
    bdaSet16(0x4C, mode <= 1 ? 2048 : mode <= 3 ? 4096 : 16384);
    bdaSet16(0x4E, 0);
    for (int p = 0; p < 8; p++)
        bdaSet16(0x50 + p * 2, 0);
    bdaSet16(0x60, 0x0607);
    bdaSet8(0x62, 0);
    bdaSet16(0x63, 0x3D4);
    bdaSet8(0x65, modeReg[mode]);
    bdaSet8(0x66, mode == 6 ? 0x3F : 0x30);
    bdaSet8(0x84, 24);
    bdaSet16(0x85, 8);
    cgaMode   = modeReg[mode];
    cgaColour = mode == 6 ? 0x3F : 0x30;
    memset(cgaReg, 0, sizeof(cgaReg));
    cgaReg[10] = 6;
    cgaReg[11] = 7;
    if (!keep)
    {
        if (mode <= 3)
            for (int i = 0; i < 16384; i += 2)
            {
                pcVram[i]     = ' ';
                pcVram[i + 1] = 7;
            }
        else
            memset(pcVram, 0, sizeof(pcVram));
    }
}

// Graphics: a pixel's byte, and its place in it.
static uint8_t *vidPix(int x, int y, int *shift, bool hi)
{
    uint32_t a = (uint32_t)((y & 1) * 0x2000 + (y >> 1) * 80 + (hi ? x >> 3 : x >> 2));
    *shift = hi ? 7 - (x & 7) : (3 - (x & 3)) * 2;
    return &pcVram[a & 0x3FFF];
}

static void vidPlot(int x, int y, uint8_t c)
{
#ifdef XT_VGA
    if (vgaOn13)
    {
        if (x >= 0 && y >= 0 && x < 320 && y < 200)
        {
            uint8_t *p = &vgaRam[y * 320 + x];
            *p = (c & 0x80) ? (uint8_t)(*p ^ (c & 0x7F)) : c;
        }
        return;
    }
#endif
    bool hi = bda8(0x49) == 6;
    int  sh;
    if (x < 0 || y < 0 || y >= 200 || x >= (hi ? 640 : 320))
        return;
    uint8_t *p = vidPix(x, y, &sh, hi);
    uint8_t  m = hi ? 1 : 3;
    if (c & 0x80)
        *p ^= (uint8_t)((c & m) << sh);
    else
        *p = (uint8_t)((*p & ~(m << sh)) | ((c & m) << sh));
}

static uint8_t vidPoint(int x, int y)
{
#ifdef XT_VGA
    if (vgaOn13)
        return x >= 0 && y >= 0 && x < 320 && y < 200 ? vgaRam[y * 320 + x] : 0;
#endif
    bool hi = bda8(0x49) == 6;
    int  sh;
    if (x < 0 || y < 0 || y >= 200 || x >= (hi ? 640 : 320))
        return 0;
    return (uint8_t)((*vidPix(x, y, &sh, hi) >> sh) & (hi ? 1 : 3));
}

static const uint8_t *vidGlyph(uint8_t ch)
{
    if (ch < 128)
        return &xtFont[ch * 8];
    uint16_t off = (uint16_t)(pcRead8(0x7C) | (pcRead8(0x7D) << 8)), seg = (uint16_t)(pcRead8(0x7E) | (pcRead8(0x7F) << 8));
    uint32_t a   = (((uint32_t)seg << 4) + off + (ch - 128) * 8u) & 0xFFFFF;
    static uint8_t g[8];
    for (int i = 0; i < 8; i++)
        g[i] = pcRead8((a + (uint32_t)i) & 0xFFFFF);
    return g;
}

static void vidCharAt(int col, int row, uint8_t ch, uint8_t attr, bool setAttr, uint8_t page)
{
    if (vidGraphics())
    {
        const uint8_t *g = vidGlyph(ch);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
            {
                bool on = (g[y] >> (7 - x)) & 1;
#ifdef XT_VGA
                if (vgaOn13)
                {
                    vidPlot(col * 8 + x, row * 8 + y, on ? attr : 0);
                    continue;
                }
#endif
                if (attr & 0x80)
                {
                    if (on)
                        vidPlot(col * 8 + x, row * 8 + y, attr);
                }
                else
                {
                    vidPlot(col * 8 + x, row * 8 + y, on ? attr : 0);
                }
            }
        return;
    }
    uint32_t a = (uint32_t)(page * bda16(0x4C) + (row * vidCols() + col) * 2) & 0x3FFF;
    pcVram[a] = ch;
    if (setAttr)
        pcVram[a + 1] = attr;
}

static void vidScroll(int lines, bool up, uint8_t attr, int top, int left, int bottom, int right)
{
    int cols = vidCols();
    if (right >= cols)
        right = cols - 1;
    if (bottom > 24)
        bottom = 24;
    if (top > bottom || left > right)
        return;
    int h = bottom - top + 1;
    if (lines == 0 || lines > h)
        lines = h;
#ifdef XT_VGA
    if (vgaOn13)
    {
        for (int r = 0; r < h; r++)
        {
            int dst = up ? top + r : bottom - r;
            int src = up ? dst + lines : dst - lines;
            for (int y = 0; y < 8; y++)
            {
                uint8_t *d = &vgaRam[(dst * 8 + y) * 320 + left * 8];
                if (up ? src > bottom : src < top)
                    memset(d, attr, (size_t)((right - left + 1) * 8));
                else
                    memmove(d, &vgaRam[(src * 8 + y) * 320 + left * 8], (size_t)((right - left + 1) * 8));
            }
        }
        return;
    }
#endif
    if (vidGraphics())
    {
        bool hi  = bda8(0x49) == 6;
        int  bpc = hi ? 1 : 2;                          // Bytes of a character's row.
        for (int r = 0; r < h; r++)
        {
            int dst = up ? top + r : bottom - r;
            int src = up ? dst + lines : dst - lines;
            for (int y = 0; y < 8; y++)
            {
                int      py = dst * 8 + y, sy = src * 8 + y;
                uint8_t *d  = &pcVram[((py & 1) * 0x2000 + (py >> 1) * 80 + left * bpc) & 0x3FFF];
                if (up ? src > bottom : src < top)
                    memset(d, hi ? 0 : (attr & 3) * 0x55, (size_t)((right - left + 1) * bpc));
                else
                    memmove(d, &pcVram[((sy & 1) * 0x2000 + (sy >> 1) * 80 + left * bpc) & 0x3FFF], (size_t)((right - left + 1) * bpc));
            }
        }
        return;
    }
    uint32_t base = bda16(0x4E);
    for (int r = 0; r < h; r++)
    {
        int dst = up ? top + r : bottom - r;
        int src = up ? dst + lines : dst - lines;
        for (int c = left; c <= right; c++)
        {
            uint32_t d = (base + (uint32_t)(dst * cols + c) * 2) & 0x3FFF;
            if (up ? src > bottom : src < top)
            {
                pcVram[d]     = ' ';
                pcVram[d + 1] = attr;
            }
            else
            {
                uint32_t s = (base + (uint32_t)(src * cols + c) * 2) & 0x3FFF;
                pcVram[d]     = pcVram[s];
                pcVram[d + 1] = pcVram[s + 1];
            }
        }
    }
}

// The cursor at (col, row), on to the next row past the last column, the screen scrolled past the last row.
static void vidAdvance(uint8_t page, int col, int row)
{
    int cols = vidCols();
    if (col >= cols)
    {
        col = 0;
        row++;
    }
    if (row > 24)
    {
        uint8_t attr = 0;
        if (!vidGraphics())
            attr = pcVram[(bda16(0x4E) + (uint32_t)(24 * cols) * 2 + 1) & 0x3FFF];
        vidScroll(1, true, attr, 0, 0, 24, cols - 1);
        row = 24;
    }
    bdaSet16(0x50 + page * 2, (uint16_t)((row << 8) | col));
    if (page == bda8(0x62))
        vidCursorHw();
}

static void vidTeletype(uint8_t ch, uint8_t colour)
{
    uint8_t  page = bda8(0x62);
    uint16_t pos  = bda16(0x50 + page * 2);
    int      col = pos & 0xFF, row = pos >> 8;
    switch (ch)
    {
    case 7: return;
    case 8: if (col > 0) col--; break;
    case 10: row++; break;
    case 13: col = 0; break;
    default:
        vidCharAt(col, row, ch, colour, vidGraphics(), page);
        col++;
        break;
    }
    vidAdvance(page, col, row);
}

static void int10(void)
{
    uint8_t ah = AH, al = AL;
    uint8_t bh = (uint8_t)(BX >> 8), bl = (uint8_t)BX;
    uint8_t ch = (uint8_t)(CX >> 8), cl = (uint8_t)CX, dh = (uint8_t)(DX >> 8), dl = (uint8_t)DX;
    switch (ah)
    {
    case 0x00:
        vidSetMode(al);
        AL = 0x30;                                      // As a PC's BIOS leaves it.
        break;
    case 0x01:
        bdaSet16(0x60, CX);
        cgaReg[10] = ch;
        cgaReg[11] = cl;
        break;
    case 0x02:
        bdaSet16(0x50 + (bh & 7) * 2, DX);
        if ((bh & 7) == bda8(0x62))
            vidCursorHw();
        break;
    case 0x03:
        DX = bda16(0x50 + (bh & 7) * 2);
        CX = bda16(0x60);
        break;
    case 0x04:
        AH = 0;
        break;
    case 0x05:
        if (!vidGraphics())
        {
            bdaSet8(0x62, al & 7);
            bdaSet16(0x4E, (uint16_t)((al & 7) * bda16(0x4C)));
            uint16_t s = bda16(0x4E) / 2;
            cgaReg[12] = (uint8_t)(s >> 8);
            cgaReg[13] = (uint8_t)s;
            vidCursorHw();
        }
        break;
    case 0x06:
    case 0x07:
        vidScroll(al, ah == 6, bh, ch, cl, dh, dl);
        break;
    case 0x08:
        if (vidGraphics())
            AX = 0;
        else
        {
            uint16_t pos = bda16(0x50 + (bh & 7) * 2);
            uint32_t a   = ((bh & 7) * bda16(0x4C) + (uint32_t)((pos >> 8) * vidCols() + (pos & 0xFF)) * 2) & 0x3FFF;
            AL = pcVram[a];
            AH = pcVram[a + 1];
        }
        break;
    case 0x09:
    case 0x0A:
    {
        uint8_t  page = vidGraphics() ? 0 : bh & 7;
        uint16_t pos  = bda16(0x50 + page * 2);
        int      col = pos & 0xFF, row = pos >> 8;
        for (unsigned n = 0; n < CX && row < 25; n++)
        {
            vidCharAt(col, row, al, bl, ah == 9 || vidGraphics(), page);
            if (++col >= vidCols())
            {
                col = 0;
                row++;
            }
        }
        break;
    }
    case 0x0B:
        if (bh == 0)
            cgaColour = (uint8_t)((cgaColour & 0x20) | (bl & 0x1F));
        else
            cgaColour = (uint8_t)((cgaColour & 0x1F) | ((bl & 1) ? 0x20 : 0));
        bdaSet8(0x66, cgaColour);
        break;
    case 0x0C:
        vidPlot(CX, DX, al);
        break;
    case 0x0D:
        AL = vidPoint(CX, DX);
        break;
    case 0x0E:
        vidTeletype(al, bl);
        break;
    case 0x0F:
        AL = bda8(0x49);
        AH = (uint8_t)vidCols();
        BX = (uint16_t)((bda8(0x62) << 8) | bl);
        break;
    case 0x11:
        if (al == 0x30)
        {
            CX = 8;
            DX = (uint16_t)((DX & 0xFF00) | 24);
            cS[S_ES] = PC_ROM_SEG;
            BP = ROM_FONT;
        }
        break;
    case 0x13:
    {
        uint8_t  page = bh & 7;
        uint16_t save = bda16(0x50 + page * 2);
        bdaSet16(0x50 + page * 2, DX);
        uint16_t at = BP;
        for (unsigned n = 0; n < CX; n++)
        {
            uint8_t c = cRd8(S_ES, at++), a = bl;
            if (al & 2)
                a = cRd8(S_ES, at++);
            if (c == 7 || c == 8 || c == 10 || c == 13)
                vidTeletype(c, a);
            else
            {
                uint16_t pos = bda16(0x50 + page * 2);
                vidCharAt(pos & 0xFF, pos >> 8, c, a, true, page);
                vidAdvance(page, (pos & 0xFF) + 1, pos >> 8);
            }
        }
        if (!(al & 1))
            bdaSet16(0x50 + page * 2, save);
        vidCursorHw();
        break;
    }
#ifdef XT_VGA
    case 0x10:                                          // The palette: the attribute controller's and the DAC's.
        if (!pcVga)
            break;
        switch (al)
        {
        case 0x00: if (bl < 16) vgaAc[bl] = bh; break;
        case 0x01: vgaAc[0x11] = bh; break;
        case 0x02:
            for (int i = 0; i < 17; i++)
                vgaAc[i == 16 ? 0x11 : i] = cRd8(S_ES, (uint16_t)(DX + i));
            break;
        case 0x03: cgaMode = (uint8_t)((cgaMode & ~0x20) | (bl ? 0x20 : 0)); break;
        case 0x07: BX = (uint16_t)((vgaAc[bl & 31] << 8) | bl); break;
        case 0x08: BX = (uint16_t)((vgaAc[0x11] << 8) | bl); break;
        case 0x09:
            for (int i = 0; i < 17; i++)
                cWr8(S_ES, (uint16_t)(DX + i), vgaAc[i == 16 ? 0x11 : i]);
            break;
        case 0x10:
            vgaDac[bl][0] = dh & 63;
            vgaDac[bl][1] = ch & 63;
            vgaDac[bl][2] = cl & 63;
            break;
        case 0x12:
            for (unsigned i = 0; i < CX && BX + i < 256; i++)
                for (int k = 0; k < 3; k++)
                    vgaDac[BX + i][k] = cRd8(S_ES, (uint16_t)(DX + i * 3 + k)) & 63;
            break;
        case 0x15:
            DX = (uint16_t)((vgaDac[bl][0] << 8) | (DX & 0xFF));
            CX = (uint16_t)((vgaDac[bl][1] << 8) | vgaDac[bl][2]);
            break;
        case 0x17:
            for (unsigned i = 0; i < CX && BX + i < 256; i++)
                for (int k = 0; k < 3; k++)
                    cWr8(S_ES, (uint16_t)(DX + i * 3 + k), vgaDac[BX + i][k]);
            break;
        case 0x1A: BX = 0; break;
        case 0x1B:                                      // To greys, as the VGA's: 30% red, 59% green, 11% blue.
            for (unsigned i = 0; i < CX && BX + i < 256; i++)
            {
                uint8_t *d = vgaDac[BX + i];
                uint8_t  y = (uint8_t)((d[0] * 77 + d[1] * 151 + d[2] * 28 + 128) >> 8);
                d[0] = d[1] = d[2] = y;
            }
            break;
        default: break;
        }
        break;
    case 0x12:                                          // The EGA's and the VGA's information.
        if (!pcVga)
            break;
        if (bl == 0x10)
        {
            BX = 0x0003;                                // Colour, 256K.
            CX = 0x0009;
        }
        else
        {
            AL = 0x12;                                  // Taken.
        }
        break;
    case 0x1A:                                          // What there is: a VGA, colour.
        if (!pcVga)
            break;
        if (al <= 1)
        {
            if (al == 0)
                BX = 0x0008;
            AL = 0x1A;
        }
        break;
#endif
    default:                                            // The EGA's and the VGA's: not here.
        break;
    }
}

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
    fsArmed = fsHave;                                   // The folder: a drive again once DOS is there.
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

    vidSetMode(3);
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
    case 0x15: AH = 0x86; biosCarry(true); biosFlags(); break;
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

static bool pcDiskLoad(void)
{
    pcSpt      = 0;
    pcDiskSize = 0;
    if (pcDiskPath[0] == 0)                             // No disk in A:.
        return true;
    pcJob.op = PJ_SIZE;
    snprintf(pcJob.path, sizeof(pcJob.path), "%s", pcDiskPath);
    if (!pcJobDo() || pcJob.len < 512 || pcJob.len > NXT_DISK_MAX)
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

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static const uint16_t pcRgb[16] = { 0x000, 0x00A, 0x0A0, 0x0AA, 0xA00, 0xA0A, 0xA50, 0xAAA,
                                    0x555, 0x55F, 0x5F5, 0x5FF, 0xF55, 0xF5F, 0xFF5, 0xFFF };
enum { PV_NONE, PV_TEXT, PV_GRAPHICS };
static int      pvKind;                                 // What the VDP is set up for.
static int      pvCols;
#define PV_NAMES(c)     ((c) == 80 ? 0x1000 : 0x1800)
#define PV_ATTRS        0x2000
#define PV_ROWS         25
static uint8_t  pvName[80 * PV_ROWS], pvAttr[80 * PV_ROWS];

static void pvRaw(uint16_t addr, const uint8_t *data, int n, uint8_t fill)
{
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_VDP_CTRL, (uint8_t)addr);
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (addr >> 8)));
    for (int i = 0; i < n; i++)
    {
        uint8_t v = data != NULL ? data[i] : fill;
        Z80CPU_writePhysicalIO(pcCpu, NABU_IO_VDP_DATA, v);
        phys[(addr + i) & 0x3FFF] = v;
    }
}

static void pvText(int cols)                            // F18A text, 40 or 80 columns, 30 rows, colours by position.
{
    f18Unlock(pcCpu);
    f18RegNow(pcCpu, 1, 0x80);                          // Off while it changes.
    f18RegNow(pcCpu, 0, cols == 80 ? 0x04 : 0x00);
    f18RegNow(pcCpu, 2, cols == 80 ? 0x04 : 0x06);
    f18RegNow(pcCpu, 3, 0x80);
    f18RegNow(pcCpu, 4, 0x01);
    f18RegNow(pcCpu, 7, 0x00);
    f18RegNow(pcCpu, 49, 0x40);                         // 30 rows.
    f18RegNow(pcCpu, 50, 0x02);                         // Attributes by position.
    f18Colour(pcCpu, 0, pcRgb, 16);
    pvRaw(0x0800, xtFont, 2048, 0);
    pvRaw((uint16_t)PV_NAMES(cols), NULL, cols * 30, ' ');
    pvRaw(PV_ATTRS, NULL, cols * 30, 0x70);
    const uint8_t mark[2] = { 'M', (uint8_t)cols };     // For the tests (mame/test.py).
    pvRaw(0x3FFE, mark, 2, 0);
    f18RegNow(pcCpu, 1, 0xD0);
    memset(pvName, ' ', sizeof(pvName));
    memset(pvAttr, 0x70, sizeof(pvAttr));
    pvKind = PV_TEXT;
    pvCols = cols;
}

#ifdef PIC_TMS
// A TMS9918A (NabuPic.inl's Graphics II): text as 40 columns of 6 dots, 24 rows, each in its colours. Of 80 columns or 25
// rows, the 40x24 that the cursor is in. Letters, digits and signs (20-7E) are the menu's font, the rest the PC's without
// its dots 1 and 6 (the lines of boxes still meet).
static int      pvX0, pvY0;
static bool     pvTmsNew;
static uint8_t  pvSix[256];

static void pvTmsText(int cols)
{
    for (int b = 0; b < 256; b++)
        pvSix[b] = (uint8_t)(((b & 0x80) >> 2) | ((b & 0x3C) >> 1) | (b & 0x01));
    g2Start(pcCpu);
    memset(pvName, 0, sizeof(pvName));
    memset(pvAttr, 0, sizeof(pvAttr));
    pvX0 = pvY0 = 0;
    pvTmsNew = true;
    pvKind = PV_TEXT;
    pvCols = cols;
}

static void pvTmsFrame(int cols, uint32_t start, uint32_t cur, bool blink, bool phase, bool curOn)
{
    int ci = (int)(((cur - start) & 0x3FFF) / 2), crow = ci / cols, ccol = ci % cols;
    if (cols == 80 && ci < 80 * PV_ROWS)
        pvX0 = ccol < pvX0 ? 0 : ccol >= pvX0 + 40 ? 40 : pvX0;
    else if (cols != 80)
        pvX0 = 0;
    if (ci < cols * PV_ROWS)
        pvY0 = crow >= pvY0 + 24 ? 1 : crow < pvY0 ? 0 : pvY0;
    bool same = !pvTmsNew;
    for (int r = 0; r < 24; r++)
    {
        for (int c = 0; c < 40; c++)
        {
            int      i  = (pvY0 + r) * cols + pvX0 + c;
            uint32_t a  = (start + (uint32_t)i * 2) & 0x3FFF;
            uint8_t  ch = pcVram[a], at = pcVram[a + 1];
            uint8_t  fg = at & 15, bg = (at >> 4) & (blink ? 7 : 15);
            if (blink && (at & 0x80) && phase)
                fg = bg;
            if (curOn && a == (cur & 0x3FFF))
            {
                uint8_t t = fg;
                fg = bg;
                bg = t;
            }
            if (!(cgaMode & 8))
                fg = bg = 0;
            int k = r * 40 + c;
            uint8_t col = (uint8_t)((fg << 4) | bg);
            if (pvName[k] != ch || pvAttr[k] != col)
            {
                pvName[k] = ch;
                pvAttr[k] = col;
                same = false;
            }
        }
    }
    if (same)
        return;
    pvTmsNew = false;
    uint8_t tc[16];
    for (int i = 0; i < 16; i++)
        tc[i] = g2Near(pcRgb[i]);
    for (int r = 0; r < 24; r++)
    {
        for (int l = 0; l < 8; l++)
        {
            uint8_t line[256];
            memset(line, 1, sizeof(line));
            for (int c = 0; c < 40; c++)
            {
                int     k = r * 40 + c;
                uint8_t ch = pvName[k], fg = tc[pvAttr[k] >> 4], bg = tc[pvAttr[k] & 15];
                uint8_t bits = ch >= 0x20 && ch < 0x7F ? (uint8_t)(napp->font[ch * 8 + l] >> 2) : pvSix[xtFont[ch * 8 + l]];
                uint8_t *d = &line[8 + c * 6];
                for (int b = 0; b < 6; b++)
                    d[b] = (bits & (0x20 >> b)) ? fg : bg;
            }
            g2Put(r * 8 + l, line);
        }
    }
    g2Shown(pcCpu);
}
#endif

static void pvGraphics(void)
{
#ifdef NABU_HOST
    pcLog("XTV graphics at frame %u", (unsigned)pcFrames);
#endif
#ifdef PIC_TMS
    if (picTms)
    {
        picStart(pcCpu);                                // Graphics II, as NabuPic.inl's.
        pvKind = PV_GRAPHICS;
        return;
    }
#endif
    f18Unlock(pcCpu);
    f18RegNow(pcCpu, 1, 0x80);                          // Off while it changes.
    f18RegNow(pcCpu, 49, 0x00);
    f18RegNow(pcCpu, 50, 0x00);
    pvRaw(0, NULL, 0x4000, 0);                          // picStart() takes the VRAM to be clear: text's is not.
    picStart(pcCpu);
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    pvKind = PV_GRAPHICS;
}

static void pvTextFrame(void)
{
    int      cols  = (cgaMode & 1) ? 80 : 40;
#ifdef PIC_TMS
    if (picTms && (pvKind != PV_TEXT || pvCols != cols))
        pvTmsText(cols);
#endif
    if (pvKind != PV_TEXT || pvCols != cols)
        pvText(cols);
    uint32_t start = (uint32_t)((cgaReg[12] << 8) | cgaReg[13]) * 2;
    uint32_t cur   = (uint32_t)((cgaReg[14] << 8) | cgaReg[15]) * 2;
    bool     blink = (cgaMode & 0x20) != 0, phase = (pcFrames >> 4) & 1;
    bool     curOn = (cgaReg[10] & 0x60) != 0x20 && ((pcFrames >> 3) & 1);
#ifdef PIC_TMS
    if (picTms)
    {
        pvTmsFrame(cols, start, cur, blink, phase, curOn);
        return;
    }
#endif
    for (int i = 0; i < cols * PV_ROWS; i++)
    {
        uint32_t a  = (start + (uint32_t)i * 2) & 0x3FFF;
        uint8_t  ch = pcVram[a], at = pcVram[a + 1];
        uint8_t  fg = at & 15, bg = (at >> 4) & (blink ? 7 : 15);
        if (blink && (at & 0x80) && phase)
            fg = bg;
        if (curOn && a == (cur & 0x3FFF))
        {
            uint8_t t = fg;
            fg = bg;
            bg = t;
        }
        if (!(cgaMode & 8))
            fg = bg = 0;
        pvName[i] = ch;
        pvAttr[i] = (uint8_t)((fg << 4) | bg);
    }
    f18Put(pcCpu, (uint32_t)PV_NAMES(cols), pvName, (uint32_t)(cols * PV_ROWS));
    f18Put(pcCpu, PV_ATTRS, pvAttr, (uint32_t)(cols * PV_ROWS));
}

static void pvGraphicsFrame(void)
{
    if (pvKind != PV_GRAPHICS)
        pvGraphics();
    bool    hi = (cgaMode & 0x10) != 0;
    uint8_t pal[4];
    uint8_t bgc = cgaColour & 15;
    if (hi)
    {
        pal[0] = 0;
        pal[1] = bgc;
    }
    else
    {
        bool i8 = (cgaColour & 0x10) != 0, set1 = (cgaColour & 0x20) != 0;
        static const uint8_t p0[3] = { 2, 4, 6 }, p1[3] = { 3, 5, 7 }, bw[3] = { 3, 4, 7 };
        const uint8_t *p = (cgaMode & 4) ? bw : set1 ? p1 : p0;
        pal[0] = bgc;
        for (int i = 0; i < 3; i++)
            pal[i + 1] = (uint8_t)(p[i] | (i8 ? 8 : 0));
    }
    if (memcmp(picRgb, pcRgb, sizeof(pcRgb)) != 0)
    {
        memcpy(picRgb, pcRgb, sizeof(pcRgb));
        picRgbNew = true;
    }
    for (int y = 0; y < 200; y++)
    {
        const uint8_t *s = &pcVram[(y & 1) * 0x2000 + (y >> 1) * 80];
        uint8_t       *d = picBuf[PC_TOP + y];
        if (!(cgaMode & 8))
        {
            memset(d, 0, 256);
            continue;
        }
        if (hi)                                         // 640 to 256: of five dots two, each lit if any of its half is.
        {
            for (int g = 0; g < 128; g++)
            {
                uint32_t x = (uint32_t)g * 5, bits = 0;
                for (uint32_t k = 0; k < 5; k++)
                    bits |= (uint32_t)((s[(x + k) >> 3] >> (7 - ((x + k) & 7))) & 1) << k;
                d[g * 2]     = pal[(bits & 0x07) ? 1 : 0];
                d[g * 2 + 1] = pal[(bits & 0x1C) ? 1 : 0];
            }
        }
        else                                            // 320 to 256: the middle of five left out (the edges stay).
        {
            for (int x = 0, o = 0; x < 320; x++)
            {
                if (x % 5 == 2)
                    continue;
                d[o++] = pal[(s[x >> 2] >> ((3 - (x & 3)) * 2)) & 3];
            }
        }
    }
    picBorder = bgc;
}

#ifdef XT_VGA
static void pvVgaFrame(void)                            // Mode 13h: 320 to 256 as the CGA's, the colours the DAC's.
{
    if (pvKind != PV_GRAPHICS)
        pvGraphics();
    bool changed = false;
    for (int i = 0; i < 256; i++)
    {
        const uint8_t *d = vgaDac[i & vgaPel];
        uint16_t       v = (uint16_t)((((d[0] * 15 + 31) / 63) << 8) | (((d[1] * 15 + 31) / 63) << 4) | ((d[2] * 15 + 31) / 63));
        if (picRgb[i] != v)
        {
            picRgb[i] = v;
            changed = true;
        }
    }
    if (changed)
        picRgbNew = true;
    // Where its rows are: the CRTC's start address and offset (Mode X's pages, its scrolling), in the planes' bytes;
    // 320 pixels of a row four planes' bytes in turn, as they are kept, chained or not. Its rows as the CRTC's
    // lines over each's scan lines (Mode X's 200, mode Y's 240: as many as there is room for).
    uint32_t start = ((uint32_t)vgaCrtc[0x0C] << 8) | vgaCrtc[0x0D];
    uint32_t pitch = (uint32_t)vgaCrtc[0x13] * 2;
    uint32_t lines = (vgaCrtc[0x12] | ((vgaCrtc[0x07] & 2) << 7) | ((vgaCrtc[0x07] & 0x40) << 3)) + 1u;
    uint32_t per   = ((vgaCrtc[0x09] & 0x1F) + 1u) << (vgaCrtc[0x09] >> 7);
    int      rows  = (int)(lines / per);
    if (rows > 200 || rows < 1)
        rows = 200;
    for (int y = 0; y < 200; y++)
    {
        uint8_t *d = picBuf[PC_TOP + y];
        if (y >= rows)
        {
            memset(d, 0, 256);
            continue;
        }
        uint32_t       at = ((start + (uint32_t)y * pitch) << 2) & (NXT_VGA_SIZE - 1);
        const uint8_t *s  = &vgaRam[at];
        if (at + 320 <= NXT_VGA_SIZE)
        {
            for (int x = 0, o = 0; x < 320; x++)
            {
                if (x % 5 == 2)
                    continue;
                d[o++] = s[x];
            }
        }
        else
            for (int x = 0, o = 0; x < 320; x++)
            {
                if (x % 5 == 2)
                    continue;
                d[o++] = vgaRam[(at + (uint32_t)x) & (NXT_VGA_SIZE - 1)];
            }
    }
    picBorder = 0;
}
#endif

static void pcFrame(void)
{
    pcFrames++;
#ifdef NABU_HOST
    static long dumpF = -2;                             // XT_MEMDUMPF=<frame>: then the memory and the CGA's, to SEGAREF.
    if (dumpF == -2)
        dumpF = getenv("XT_MEMDUMPF") != NULL ? atol(getenv("XT_MEMDUMPF")) : -1;
    if (dumpF >= 0 && pcFrames == (uint32_t)dumpF && getenv("SEGAREF") != NULL)
    {
        char path[300];
        snprintf(path, sizeof(path), "%s/memf.bin", getenv("SEGAREF"));
        FILE *f = fopen(path, "wb");
        for (uint32_t a = 0; f != NULL && a < 0x100000; a++)
            fputc(pcRead8(a), f);
        if (f != NULL)
            fclose(f);
        pcLog("XTF mode %02X colour %02X regs %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", cgaMode, cgaColour,
              cgaReg[0], cgaReg[1], cgaReg[2], cgaReg[3], cgaReg[4], cgaReg[5], cgaReg[6], cgaReg[7], cgaReg[8], cgaReg[9], cgaReg[10], cgaReg[11], cgaReg[12], cgaReg[13]);
    }
#endif
    pcKeys();
    if (!pcOn)
        return;
#ifdef XT_SB
    oplFrame();
#endif
#ifdef XT_VGA
    if (vgaOn13)
        pvVgaFrame();
    else
#endif
    if (cgaMode & 2)
        pvGraphicsFrame();
    else
        pvTextFrame();
}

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
    for (int i = 0; i < 8; i++)
        pcRd[0xB8 + i] = pcWr[0xB8 + i] = pcVram + (i & 3) * 4096;
#ifdef XT_VGA
    vgaRam  = mem + NXT_VGA_RAM;
    vgaOn13 = false;
    memset(vgaRam, 0, NXT_VGA_SIZE);
    vgaSeq[4] = 0x0E;                                   // Chained, till a mode is set.
    vgaMap();
    vgaDefaultDac(true);
#endif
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
    memset(pcVram, 0, sizeof(pcVram));
    romBuild();

    kbIn = kbOut = 0;
    kbFull   = false;
    kbNextAt = 0;
    kbHeld = kbHeldMod = 0;
    kbSym = false;
    pcJoySel = pcJoy = 0;
    pcAyKnown = false;
    pcFrames = 0;
    pcCycles = 0;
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
    picTmsTop = PC_TOP;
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

#ifdef XT_VGA
// The VGA, or the CGA: at once (a program finds out which when it asks again; Ctrl+Alt+Del).
static void NabuXt_SetVga(bool on)
{
    pcVga = on;
    if (!pcOn)
        return;
    vgaMap();
    if (!on && vgaOn13)
        vidSetMode(3);
}
#endif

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
