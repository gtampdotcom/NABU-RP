/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuC64.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart). How the chips work
//                  is as MAME's mos6566.cpp (Curt Coder), mos6526.cpp (Curt Coder) and mos6581.cpp (Curt Coder,
//                  the SID's reSID by Dag Lem) have it, and as Christian Bauer's "The MOS 6567/6569 video
//                  controller (VIC-II) and its application in the Commodore 64" tells it: no code of them is used.
// Description:     NABU PC - Commodore 64
//
//                  A 6510 at 1 MHz (m6502.inl, with the opcodes that are not documented), 64K of RAM,
//                  the ROMs from the card (BASIC, KERNAL, characters: the user's own), the VIC-II a line at a
//                  time (all its modes, bad lines, sprites and their collisions, the borders), the two CIAs
//                  (timers, time of day, the keyboard and the joysticks), the SID's three voices as the AY's.
//                  PAL (312 lines of 63 cycles) unless the name of the game says NTSC (263 of 65).
//                  The picture's 320 columns are shown as 256, or (SYM 9) the middle 256 of them.
//                  Disks (.d64), tapes (.t64), programs (.prg): the KERNAL's LOAD is done here, from them (device 8 and
//                  up, and 1 for a tape), and so are its serial bus routines for a disk (c64Serial: files a game
//                  opens). A fast loader of the game's own does not work. The first program is loaded when BASIC is
//                  ready, and RUN.
//                  Keys: the NABU's are the C64's. The arrows are the cursor keys, YES is RETURN, NO is RUN/STOP,
//                  PAUSE is RESTORE, >>> is F1, <<< is F7, SYM and then 1-8 are F1-F8, SYM 0 swaps the joysticks
//                  (the NABU's first is the C64's port 2).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/c64): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuC64.h"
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
#include "drivers/NABU/NabuC64.h"
#endif

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuZip.inl"

#if defined(__arm__)
#define C64_HOT         __attribute__((section(".time_critical.c64")))
#else
#define C64_HOT
#endif

#define C64_TOP         31                              // The raster line that the picture's first is.
#define C64_RENDER      14                              // The cycle of a line that it is drawn at.
#define C64_SCRATCH(cpu) (NMSX_CART(cpu) + 0x100000)    // NabuC64_Roms: a zip of them.
#ifndef C64_LOG
#define C64_LOG(...)    ((void)0)                       // The PC's test harness: what is loaded.
#endif

enum { C64_NONE = 0, C64_D64, C64_T64, C64_PRG };

// ---------------------------------------------------------------------------
// The files (no variables: NabuC64_IsFile runs before the plugin is loaded)
// ---------------------------------------------------------------------------
static int c64KindOf(const uint8_t *p, uint32_t size)
{
    if (size == 174848 || size == 175531 || size == 196608 || size == 197376)
        return C64_D64;
    if (size >= 64 && memcmp(p, "C64", 3) == 0)
        return C64_T64;
    if (size >= 3 && size <= 0x10002)
        return C64_PRG;
    return C64_NONE;
}

bool NabuC64_IsFile(const uint8_t *file, uint32_t size)
{
    return c64KindOf(file, size) != C64_NONE;
}

static int d64Sectors(int t)
{
    return t <= 17 ? 21 : t <= 24 ? 19 : t <= 30 ? 18 : 17;
}

// Where a sector is, -1: not there.
static int32_t d64At(uint32_t size, int t, int s)
{
    int32_t at = 0;
    if (t < 1 || t > 40 || s < 0 || s >= d64Sectors(t))
        return -1;
    for (int i = 1; i < t; i++)
        at += d64Sectors(i);
    at = (at + s) * 256;
    return at + 256 <= (int32_t)size ? at : -1;
}

// ---------------------------------------------------------------------------
// The ROMs (no variables)
// ---------------------------------------------------------------------------
static int c64ReadFile(const char *path, uint8_t *to, int max)
{
    uint8_t *p = to;
    return ESP_readFile(path, NULL, NULL, NULL, &p, max, false, 0);
}

// In startDir's plugins/c64, the folder of path, the ones above it, startDir and its c64.
static int c64ReadUp(const char *path, const char *startDir, const char *name, uint8_t *to, int max)
{
    char        file[MAX_IC_FILENAME_LEN + 40];
    const char *slash = strrchr(path, '/');
    int         len = slash != NULL ? (int)(slash - path) : 0, n;

    if (startDir != NULL)
    {
        snprintf(file, sizeof(file), "%s%splugins/c64/%s", startDir, startDir[0] != '\0' ? "/" : "", name);
        if ((n = c64ReadFile(file, to, max)) > 0)
            return n;
    }
    for (;;)
    {
        snprintf(file, sizeof(file), "%.*s%s%s", len, path, len > 0 ? "/" : "", name);
        if ((n = c64ReadFile(file, to, max)) > 0)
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
        if ((n = c64ReadFile(file, to, max)) > 0)
            return n;
        snprintf(file, sizeof(file), "%s/c64/%s", startDir, name);
        if ((n = c64ReadFile(file, to, max)) > 0)
            return n;
    }
    return 0;
}

static bool c64ReadOne(const char *path, const char *startDir, const char *const *names, uint8_t *to, int size)
{
    for (int i = 0; names[i] != NULL; i++)
    {
        if (c64ReadUp(path, startDir, names[i], to, size) == size)
            return true;
    }
    return false;
}

static bool c64Has(const char *s, const char *what)
{
    size_t n = strlen(what);
    for (; s != NULL && *s != '\0'; s++)
    {
        if (strncasecmp(s, what, n) == 0)
            return true;
    }
    return false;
}

const char *NabuC64_Roms(t_Z80CPU *cpu, uint8_t *roms, const char *path, const char *game, const char *startDir)
{
    static const char *const basic[]  = { "basic.901226-01.bin", "901226-01.u3", "basic.bin", "basic.rom", "basic", NULL };
    static const char *const kernal[] = { "kernal.901227-03.bin", "901227-03.u4", "kernal.901227-02.bin", "901227-02.u4",
                                          "kernal.901227-01.bin", "901227-01.u4", "kernal.bin", "kernal.rom", "kernal", NULL };
    static const char *const chars[]  = { "characters.901225-01.bin", "901225-01.u5", "chargen.bin", "chargen", "characters.bin",
                                          "char.rom", NULL };
    static const char *const both[]   = { "64c.251913-01.bin", "251913-01.u4", NULL };   // A C64C's: BASIC and the KERNAL.
    bool hasB = c64ReadOne(path, startDir, basic, roms + NC64_BASIC_AT, 0x2000);
    bool hasK = c64ReadOne(path, startDir, kernal, roms + NC64_KERNAL_AT, 0x2000);
    bool hasC = c64ReadOne(path, startDir, chars, roms + NC64_CHARS_AT, 0x1000);

    if ((!hasB || !hasK) && c64ReadOne(path, startDir, both, roms + NC64_BASIC_AT, 0x4000))
        hasB = hasK = true;
    if (!hasB || !hasK || !hasC)                        // MAME's set.
    {
        uint8_t *zip = C64_SCRATCH(cpu);
        int      n = c64ReadUp(path, startDir, "c64.zip", zip, 0x100000);
        if (n > 0 && n < 0x100000)
        {
            if (!hasB)
                hasB = zipRead(zip, (uint32_t)n, "901226-01.u3", 0xF833D117u, roms + NC64_BASIC_AT, 0x2000);
            if (!hasK)
                hasK = zipRead(zip, (uint32_t)n, "901227-03.u4", 0xDBE3E7C7u, roms + NC64_KERNAL_AT, 0x2000);
            if (!hasC)
                hasC = zipRead(zip, (uint32_t)n, "901225-01.u5", 0xEC4272EEu, roms + NC64_CHARS_AT, 0x1000);
        }
    }
    if (!hasB || !hasK || !hasC)
        return !hasK ? "Needs the C64's kernal ROM" : !hasB ? "Needs the C64's basic ROM" : "Needs the C64's characters ROM";
    roms[NC64_FLAGS_AT] = c64Has(game, "ntsc") || c64Has(path, "ntsc") ? 0 : 1;
    return NULL;
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static bool            c64On, c64Pal, c64Narrow, c64Swap, c64Ready, c64Booted;
static uint8_t         s6Ram[0x10000];
static uint8_t         c64Basic[0x2000], c64Kernal[0x2000], c64Chars[0x1000], c64Colour[0x400];
static const uint8_t  *c64Map[256];                     // What is read: NULL, the I/O.
static uint8_t         c64IoPg[256];                    // Writes that are the I/O's.
static uint8_t         c64Ddr, c64Port, c64Mode;
static const uint8_t  *c64File;
static uint32_t        c64FileSize;
static int             c64Kind, c64TapeNext;
static uint16_t        c64LoadAt, c64WaitAt;            // The traps: 0, none.
static bool            c64Bus;                          // The KERNAL's serial bus is done here (c64Serial).
static int             c64Lines, c64LineCyc, c64TodLines;
static uint32_t        c64Frames;
static uint8_t         c64Pic[PIC_LINES][256];          // The C64's frame, as it is drawn.
static uint8_t         c64Restore;                      // Frames that RESTORE is held.

// VIC-II
static uint8_t         vic[0x40];
static uint16_t        vicLine, vicCmp, vicVc, vicVcBase, vicBank;
static uint8_t         vicRc, vicIrq, vicMask, vicSS, vicSB;
static bool            vicDisplay, vicDen30, vicVBorder;
static uint8_t         vicMatrix[40], vicColourRow[40];
static uint8_t         sprDma, sprExp, sprLoaded, sprMcBase[8];
static uint32_t        sprData[8];
static uint8_t         vicLb[320 + 16], vicFg[320 + 16], vicSm[320];
static uint16_t        vicSq[256];

// CIAs
typedef struct
{
    uint8_t  pra, prb, ddra, ddrb, cra, crb, icr, mask, sdr;
    uint16_t ta, tb, la, lb;
    uint8_t  tod[4], alarm[4], latch[4];
    bool     latched, todStop;
    int32_t  at;                                        // s6Cyc that it is up to.
} t_Cia;
static t_Cia           cia[2];
static int             ciaTodCount;

// SID
static uint8_t         sid[0x20];
static uint32_t        sidEnv[3], sidAcc3;
static uint8_t         sidStage[3];                     // 0 off, 1 attack, 2 decay and sustain, 3 release.
static uint32_t        sidAtk[16], sidDec[16];
static uint16_t        sidRng = 0xACE1;

// Keys
static uint8_t         c64Keys[8];                      // A column's rows down.
static uint8_t         c64Joy[2];                       // Ports 1 and 2: their lines, low when on.
static uint8_t         kTap[2], kTapPhase, kTapAge;     // A key typed and what it is typed with (0xFF none).
static uint8_t         kHeld[8][2], kHeldOn;
static bool            kSym;

static void c64Irqs(void);
static uint8_t C64_HOT c64IoRd(uint16_t a);
static void C64_HOT c64WrSlow(uint16_t a, uint8_t v);
static void C64_HOT c64Jam(uint8_t op);

static inline uint8_t c64Rd(uint16_t a)
{
    const uint8_t *p = c64Map[a >> 8];
    return p != NULL ? p[a & 0xFF] : c64IoRd(a);
}

static inline void c64Wr(uint16_t a, uint8_t v)
{
    if (__builtin_expect(a < 2 || c64IoPg[a >> 8] != 0, 0))
        c64WrSlow(a, v);
    else
        s6Ram[a] = v;
}

#define S6_HOT              C64_HOT
#define S6_RD(a)            c64Rd(a)
#define S6_WR(a, v)         c64Wr(a, v)
#define S6_DUMMY(a, v)      do { if (c64IoPg[(a) >> 8]) c64WrSlow(a, v); } while (0)
#define S6_JAM(op)          c64Jam(op)
#define S6_MORE
#ifdef C64_STEP
#define S6_STEP()           C64_STEP()                  // The PC's test harness.
#endif
#include "m6502.inl"

// What the CPU's port says is where.
static void C64_HOT c64Banks(void)
{
    uint8_t m = (uint8_t)((c64Port | ~c64Ddr) & 7);
    bool    lo = (m & 1) != 0, hi = (m & 2) != 0;

    s6Ram[0] = c64Ddr;
    s6Ram[1] = (uint8_t)((c64Port & c64Ddr) | (0x17 & ~c64Ddr));
    if (m == c64Mode)
        return;
    c64Mode = m;
    for (int p = 0xA0; p < 0x100; p++)
    {
        c64Map[p]  = &s6Ram[p << 8];
        c64IoPg[p] = 0;
    }
    if (lo && hi)
        for (int p = 0xA0; p < 0xC0; p++)
            c64Map[p] = &c64Basic[(p - 0xA0) << 8];
    if (hi)
        for (int p = 0xE0; p < 0x100; p++)
            c64Map[p] = &c64Kernal[(p - 0xE0) << 8];
    if (lo || hi)
        for (int p = 0xD0; p < 0xE0; p++)
        {
            if (m & 4)
            {
                c64Map[p]  = NULL;
                c64IoPg[p] = 1;
            }
            else
                c64Map[p] = &c64Chars[(p - 0xD0) << 8];
        }
}

// ---------------------------------------------------------------------------
// The CIAs
// ---------------------------------------------------------------------------
// n cycles of a timer: how many times it ran out.
static inline uint32_t C64_HOT ciaCount(uint16_t *t, uint16_t latch, uint32_t n, uint8_t *cr)
{
    uint32_t v = *t;
    if (n <= v)
    {
        *t = (uint16_t)(v - n);
        return 0;
    }
    if (*cr & 8)                                        // One shot.
    {
        *cr &= (uint8_t)~1;
        *t = latch;
        return 1;
    }
    n -= v + 1;
    uint32_t p = (uint32_t)latch + 1;
    *t = (uint16_t)(latch - n % p);
    return 1 + n / p;
}

static void C64_HOT ciaAdvance(t_Cia *c, uint32_t n)
{
    uint32_t ua = 0;
    if ((c->cra & 0x21) == 0x01)
    {
        ua = ciaCount(&c->ta, c->la, n, &c->cra);
        if (ua)
            c->icr |= 1;
    }
    if (c->crb & 1)
    {
        uint32_t ub = 0;
        int      m = (c->crb >> 5) & 3;
        if (m == 0)
            ub = ciaCount(&c->tb, c->lb, n, &c->crb);
        else if (m >= 2 && ua)
            ub = ciaCount(&c->tb, c->lb, ua, &c->crb);
        if (ub)
            c->icr |= 2;
    }
}

static void C64_HOT ciaSync(void)
{
    for (int i = 0; i < 2; i++)
    {
        int32_t n = s6Cyc - cia[i].at;
        if (n > 0)
        {
            ciaAdvance(&cia[i], (uint32_t)n);
            cia[i].at = s6Cyc;
        }
    }
    c64Irqs();
}

// Cycles from c->at until a timer that may interrupt runs out, -1: none.
static int32_t C64_HOT ciaDue(const t_Cia *c)
{
    int32_t best = -1;
    if ((c->cra & 0x21) == 0x01 && (c->mask & 1))
        best = (int32_t)c->ta + 1;
    if ((c->crb & 1) && (c->mask & 2))
    {
        int     m = (c->crb >> 5) & 3;
        int64_t b = -1;
        if (m == 0)
            b = (int64_t)c->tb + 1;
        else if (m >= 2 && (c->cra & 0x21) == 0x01)
            b = (int64_t)c->ta + 1 + (int64_t)c->tb * ((int64_t)c->la + 1);
        if (b > 0x100000)
            b = 0x100000;
        if (b >= 0 && (best < 0 || b < best))
            best = (int32_t)b;
    }
    return best;
}

static inline uint8_t bcdInc(uint8_t v)
{
    v++;
    if ((v & 15) == 10)
        v += 6;
    return v;
}

static void C64_HOT ciaTod(t_Cia *c)
{
    uint8_t *t = c->tod;
    if (c->todStop)
        return;
    t[0] = (uint8_t)((t[0] + 1) & 15);
    if (t[0] >= 10)
    {
        t[0] = 0;
        t[1] = bcdInc(t[1]);
        if (t[1] >= 0x60)
        {
            t[1] = 0;
            t[2] = bcdInc(t[2]);
            if (t[2] >= 0x60)
            {
                uint8_t h = t[3] & 0x1F, pm = t[3] & 0x80;
                t[2] = 0;
                if (h == 0x11)
                {
                    pm ^= 0x80;
                    h = 0x12;
                }
                else if (h == 0x12)
                    h = 1;
                else
                    h = bcdInc(h);
                t[3] = (uint8_t)(h | pm);
            }
        }
    }
    if (memcmp(t, c->alarm, 4) == 0)
        c->icr |= 4;
}

// The keyboard and the joysticks: what PA and PB read.
static uint8_t C64_HOT cia1Port(bool b)
{
    t_Cia  *c  = &cia[0];
    uint8_t pa = (uint8_t)((c->pra | ~c->ddra) & c64Joy[1]);
    uint8_t pb = (uint8_t)((c->prb | ~c->ddrb) & c64Joy[0]);
    if (b)
    {
        for (int col = 0; col < 8; col++)
            if (!(pa & (1 << col)))
                pb &= (uint8_t)~c64Keys[col];
        return pb;
    }
    for (int col = 0; col < 8; col++)
        if (c64Keys[col] & ~pb)
            pa &= (uint8_t)~(1 << col);
    return pa;
}

static uint8_t C64_HOT ciaRead(int n, int r)
{
    t_Cia  *c = &cia[n];
    uint8_t v;
    ciaSync();
    switch (r)
    {
        case 0:
            if (n == 0)
                return cia1Port(false);
            v = (uint8_t)(c->pra | ~c->ddra);           // The serial bus: CLK and DATA are high if nothing pulls them.
            v = (uint8_t)((v & 0x3F) | (v & 0x10 ? 0 : 0x40) | (v & 0x20 ? 0 : 0x80));
            return (uint8_t)((v & ~c->ddra) | (c->pra & c->ddra));
        case 1:  return n == 0 ? cia1Port(true) : (uint8_t)(c->prb | ~c->ddrb);
        case 2:  return c->ddra;
        case 3:  return c->ddrb;
        case 4:  return (uint8_t)c->ta;
        case 5:  return (uint8_t)(c->ta >> 8);
        case 6:  return (uint8_t)c->tb;
        case 7:  return (uint8_t)(c->tb >> 8);
        case 8:
            v = c->latched ? c->latch[0] : c->tod[0];
            c->latched = false;
            return v;
        case 9:
        case 10: return c->latched ? c->latch[r - 8] : c->tod[r - 8];
        case 11:
            if (!c->latched)
                memcpy(c->latch, c->tod, 4);
            c->latched = true;
            return c->latch[3];
        case 12: return c->sdr;
        case 13:
            v = (uint8_t)(c->icr | ((c->icr & c->mask & 0x1F) ? 0x80 : 0));
            c->icr = 0;
            c64Irqs();
            return v;
        case 14: return (uint8_t)(c->cra & ~0x10);
        default: return (uint8_t)(c->crb & ~0x10);
    }
}

static void C64_HOT ciaWrite(int n, int r, uint8_t v)
{
    t_Cia *c = &cia[n];
    ciaSync();
    switch (r)
    {
        case 0: c->pra = v; break;
        case 1: c->prb = v; break;
        case 2: c->ddra = v; break;
        case 3: c->ddrb = v; break;
        case 4: c->la = (uint16_t)((c->la & 0xFF00) | v); break;
        case 5:
            c->la = (uint16_t)((c->la & 0xFF) | (v << 8));
            if (!(c->cra & 1))
                c->ta = c->la;
            break;
        case 6: c->lb = (uint16_t)((c->lb & 0xFF00) | v); break;
        case 7:
            c->lb = (uint16_t)((c->lb & 0xFF) | (v << 8));
            if (!(c->crb & 1))
                c->tb = c->lb;
            break;
        case 8: case 9: case 10: case 11:
        {
            uint8_t *t = (c->crb & 0x80) ? c->alarm : c->tod;
            t[r - 8] = r == 8 ? (uint8_t)(v & 15) : r == 11 ? (uint8_t)(v & 0x9F) : (uint8_t)(v & 0x7F);
            if (!(c->crb & 0x80))
                c->todStop = r == 11 ? true : r == 8 ? false : c->todStop;
            break;
        }
        case 12:
            c->sdr = v;
            if (c->cra & 0x40)                          // Out: it is gone at once.
                c->icr |= 8;
            break;
        case 13:
            if (v & 0x80)
                c->mask |= (uint8_t)(v & 0x1F);
            else
                c->mask &= (uint8_t)~v;
            break;
        case 14:
            if (v & 0x10)
                c->ta = c->la;
            c->cra = (uint8_t)(v & ~0x10);
            break;
        default:
            if (v & 0x10)
                c->tb = c->lb;
            c->crb = (uint8_t)(v & ~0x10);
            break;
    }
    if (n == 1 && (r == 0 || r == 2))
        vicBank = (uint16_t)(((~(c->pra | ~c->ddra)) & 3) << 14);
    c64Irqs();
}

static void C64_HOT c64Irqs(void)
{
    s6Irq = (vicIrq & vicMask & 15) != 0 || (cia[0].icr & cia[0].mask & 0x1F) != 0;
    s6SetNmi((cia[1].icr & cia[1].mask & 0x1F) != 0 || c64Restore != 0);
}

// ---------------------------------------------------------------------------
// The SID
// ---------------------------------------------------------------------------
static void C64_HOT sidWrite(int r, uint8_t v)
{
    if (r == 4 || r == 11 || r == 18)
    {
        int     n = r / 7;
        uint8_t old = sid[r];
        if ((v & 1) && !(old & 1))
            sidStage[n] = 1;
        else if (!(v & 1) && (old & 1))
            sidStage[n] = 3;
    }
    sid[r] = v;
}

static uint8_t C64_HOT sidRead(int r)
{
    switch (r)
    {
        case 0x19:
        case 0x1A: return 0xFF;                         // No paddles.
        case 0x1B:
        {
            uint8_t ctl = sid[18];
            if (ctl & 0x80)
            {
                sidRng = (uint16_t)((sidRng >> 1) ^ (-(sidRng & 1) & 0xB400u));
                return (uint8_t)sidRng;
            }
            if (ctl & 0x20)
                return (uint8_t)(sidAcc3 >> 16);
            if (ctl & 0x10)
            {
                uint32_t t = (sidAcc3 >> 15) & 0x1FF;
                return (uint8_t)(t < 0x100 ? t : 0x1FF - t);
            }
            if (ctl & 0x40)
                return ((sidAcc3 >> 12) & 0xFFF) >= (uint32_t)(sid[16] | ((sid[17] & 15) << 8)) ? 0xFF : 0;
            return 0;
        }
        case 0x1C: return (uint8_t)(sidEnv[2] >> 16);
        default:   return 0;
    }
}

// A line of the envelopes.
static void C64_HOT sidLine(void)
{
    for (int n = 0; n < 3; n++)
    {
        const uint8_t *r = &sid[n * 7];
        uint32_t       e = sidEnv[n], sus = (uint32_t)((r[6] >> 4) * 0x11) << 16;
        switch (sidStage[n])
        {
            case 1:
                e += sidAtk[r[5] >> 4];
                if (e >= 0xFF0000u)
                {
                    e = 0xFF0000u;
                    sidStage[n] = 2;
                }
                break;
            case 2:
                if (e > sus)
                {
                    uint32_t d = sidDec[r[5] & 15];
                    e = e - sus > d ? e - d : sus;
                }
                break;
            case 3:
            {
                uint32_t d = sidDec[r[6] & 15];
                e = e > d ? e - d : 0;
                if (e == 0)
                    sidStage[n] = 0;
                break;
            }
            default: break;
        }
        sidEnv[n] = e;
    }
    sidAcc3 = (sidAcc3 + (uint32_t)(sid[14] | (sid[15] << 8)) * (uint32_t)c64LineCyc) & 0xFFFFFF;
}

// The voices as the AY's tones (or its noise).
static void C64_HOT c64Sound(t_Z80CPU *cpu)
{
    static const uint8_t level[16] = { 255, 180, 128, 90, 64, 45, 32, 23, 16, 11, 8, 6, 4, 3, 2, 1 };
    uint8_t  mixer = 0x3F;
    bool     noiseSet = false;
    int      vol = sid[0x18] & 15;
    uint32_t clk = c64Pal ? 3848 : 3995;                // The clock / 256.

    for (int n = 0; n < 3; n++)
    {
        const uint8_t *r = &sid[n * 7];
        uint8_t        ctl = r[4], lv = 0;
        uint32_t       hz = ((uint32_t)(r[0] | (r[1] << 8)) * clk) >> 16;
        int            amp = (int)(sidEnv[n] >> 16) * vol / 15;
        if ((ctl & 0xF0) == 0 || (ctl & 8) || (n == 2 && (sid[0x18] & 0x80)) || hz == 0)
            amp = 0;
        for (int i = 0; i < 16; i++)
        {
            if (amp >= level[i])
            {
                lv = (uint8_t)(15 - i);
                break;
            }
        }
        if (lv > 0 && (ctl & 0x80))
        {
            if (!noiseSet)
            {
                uint32_t p = 111861 / (16 * hz);
                NabuConsole_Psg(cpu, 6, (uint8_t)(p < 1 ? 1 : p > 31 ? 31 : p));
                noiseSet = true;
            }
            mixer &= (uint8_t)~(8 << n);
        }
        else if (lv > 0)
        {
            uint32_t p = 111861 / hz;
            if (p < 1)
                p = 1;
            if (p > 4095)
                p = 4095;
            NabuConsole_Psg(cpu, (uint8_t)(n * 2), (uint8_t)p);
            NabuConsole_Psg(cpu, (uint8_t)(n * 2 + 1), (uint8_t)(p >> 8));
            mixer &= (uint8_t)~(1 << n);
        }
        NabuConsole_Psg(cpu, (uint8_t)(8 + n), lv);
    }
    NabuConsole_Psg(cpu, 7, mixer);
}

// ---------------------------------------------------------------------------
// The VIC-II
// ---------------------------------------------------------------------------
static inline uint8_t vicRd(uint16_t a)
{
    a &= 0x3FFF;
    if ((a & 0x3000) == 0x1000 && !(vicBank & 0x4000))  // Banks 0 and 2 have the characters there.
        return c64Chars[a & 0xFFF];
    return s6Ram[vicBank | a];
}

static uint8_t C64_HOT vicRead(int r)
{
    uint8_t v;
    switch (r)
    {
        case 0x11: return (uint8_t)((vic[0x11] & 0x7F) | ((vicLine & 0x100) >> 1));
        case 0x12: return (uint8_t)vicLine;
        case 0x13:
        case 0x14: return 0;
        case 0x16: return (uint8_t)(vic[0x16] | 0xC0);
        case 0x18: return (uint8_t)(vic[0x18] | 0x01);
        case 0x19: return (uint8_t)(vicIrq | 0x70 | ((vicIrq & vicMask & 15) ? 0x80 : 0));
        case 0x1A: return (uint8_t)(vicMask | 0xF0);
        case 0x1E: v = vicSS; vicSS = 0; return v;
        case 0x1F: v = vicSB; vicSB = 0; return v;
        default:
            if (r >= 0x2F)
                return 0xFF;
            if (r >= 0x20)
                return (uint8_t)(vic[r] | 0xF0);
            return vic[r];
    }
}

static void C64_HOT vicWrite(int r, uint8_t v)
{
    vic[r] = v;
    switch (r)
    {
        case 0x11:
            if (vicLine == 0x30 && (v & 0x10))
                vicDen30 = true;
            // fall through
        case 0x12:
        {
            uint16_t cmp = (uint16_t)(vic[0x12] | ((vic[0x11] & 0x80) << 1));
            if (cmp != vicCmp && cmp == vicLine)
                vicIrq |= 1;
            vicCmp = cmp;
            break;
        }
        case 0x19: vicIrq &= (uint8_t)~v; break;
        case 0x1A: vicMask = v & 15; break;
        default: return;
    }
    c64Irqs();
}

static inline void vicHires(uint8_t *p, uint8_t *f, uint8_t g, uint8_t c1, uint8_t c0)
{
    for (int k = 0; k < 8; k++, g <<= 1)
    {
        p[k] = (g & 0x80) ? c1 : c0;
        f[k] = g >> 7;
    }
}

static inline void vicMulti(uint8_t *p, uint8_t *f, uint8_t g, uint8_t c0, uint8_t c1, uint8_t c2, uint8_t c3)
{
    for (int k = 0; k < 8; k += 2, g <<= 2)
    {
        int     pair = g >> 6;
        uint8_t c = pair == 0 ? c0 : pair == 1 ? c1 : pair == 2 ? c2 : c3;
        p[k] = p[k + 1] = c;
        f[k] = f[k + 1] = (uint8_t)(pair >> 1);
    }
}

static void C64_HOT vicSprites(void)
{
    uint8_t ss = 0, sb = 0;
    memset(vicSm, 0, sizeof(vicSm));
    for (int n = 0; n < 8; n++)
    {
        uint8_t bit = (uint8_t)(1 << n);
        if (!(sprLoaded & bit))
            continue;
        int      x  = (vic[n * 2] | (((vic[0x10] >> n) & 1) << 8)) - 24;
        uint32_t d  = sprData[n];
        int      w  = (vic[0x1D] & bit) ? 2 : 1;
        bool     mc = (vic[0x1C] & bit) != 0, pri = (vic[0x1B] & bit) != 0;
        uint8_t  sc = vic[0x27 + n] & 15, m0 = vic[0x25] & 15, m1 = vic[0x26] & 15;
        if (d == 0 || x >= 320 || x + 24 * w <= 0)
            continue;
        for (int k = 0; k < 24; k++)
        {
            int c;
            if (mc)
            {
                int pair = (int)((d >> (22 - (k & ~1))) & 3);
                c = pair == 0 ? -1 : pair == 1 ? m0 : pair == 2 ? sc : m1;
            }
            else
                c = (d >> (23 - k)) & 1 ? sc : -1;
            if (c < 0)
                continue;
            for (int r = 0; r < w; r++)
            {
                int px = x + k * w + r;
                if ((unsigned)px >= 320)
                    continue;
                if (vicSm[px])
                    ss |= (uint8_t)(vicSm[px] | bit);
                if (vicFg[px])
                    sb |= bit;
                if (!vicSm[px] && !(pri && vicFg[px]))
                    vicLb[px] = (uint8_t)c;
                vicSm[px] |= bit;
            }
        }
    }
    if (ss)
    {
        if (!vicSS)
            vicIrq |= 4;
        vicSS |= ss;
    }
    if (sb)
    {
        if (!vicSB)
            vicIrq |= 2;
        vicSB |= sb;
    }
    if (ss || sb)
        c64Irqs();
}

// The line, as it is now.
static void C64_HOT vicDraw(uint8_t *out)
{
    uint8_t border = vic[0x20] & 15;
    if (vicVBorder)
    {
        memset(out, border, 256);
        return;
    }
    uint8_t  mode = (uint8_t)(((vic[0x11] & 0x60) | (vic[0x16] & 0x10)) >> 4);
    int      xs = vic[0x16] & 7;
    uint8_t  b0 = vic[0x21] & 15, b1 = vic[0x22] & 15, b2 = vic[0x23] & 15;
    uint16_t cb = (uint16_t)((vic[0x18] & 0x0E) << 10), bm = (uint16_t)((vic[0x18] & 0x08) << 10);
    uint8_t  idle = vicRd((vic[0x11] & 0x40) ? 0x39FF : 0x3FFF);

    memset(vicLb, b0, (size_t)xs);
    memset(vicFg, 0, (size_t)xs);
    for (int i = 0; i < 40; i++)
    {
        uint8_t c = 0, col = 0, g = idle;
        if (vicDisplay)
        {
            c   = vicMatrix[i];
            col = vicColourRow[i];
            if (mode & 2)
            {
                uint16_t a = (uint16_t)(bm | (((vicVc + i) & 0x3FF) << 3) | vicRc);
                g = vicRd(mode & 4 ? (uint16_t)(a & 0x39FF) : a);
            }
            else
                g = vicRd((uint16_t)(cb | ((mode & 4 ? c & 0x3F : c) << 3) | vicRc));
        }
        uint8_t *p = vicLb + xs + i * 8, *f = vicFg + xs + i * 8;
        switch (mode)
        {
            case 0: vicHires(p, f, g, col, b0); break;
            case 1:
                if (col & 8)
                    vicMulti(p, f, g, b0, b1, b2, col & 7);
                else
                    vicHires(p, f, g, col & 7, b0);
                break;
            case 2: vicHires(p, f, g, c >> 4, c & 15); break;
            case 3: vicMulti(p, f, g, b0, c >> 4, c & 15, col); break;
            case 4: vicHires(p, f, g, col, vic[0x21 + (c >> 6)] & 15); break;
            case 5:
                if (col & 8)
                    vicMulti(p, f, g, 0, 0, 0, 0);
                else
                    vicHires(p, f, g, 0, 0);
                break;
            case 6: vicHires(p, f, g, 0, 0); break;
            default: vicMulti(p, f, g, 0, 0, 0, 0); break;
        }
    }
    if (sprLoaded)
        vicSprites();
    if (!(vic[0x16] & 8))                               // 38 columns.
    {
        memset(vicLb, border, 7);
        memset(vicLb + 311, border, 9);
    }
    if (c64Narrow)
        memcpy(out, vicLb + 32, 256);
    else
        for (int i = 0; i < 256; i++)
            out[i] = vicLb[vicSq[i]];
}

// Cycles 55-58: the sprites of the next line.
static int C64_HOT vicSpriteFetch(void)
{
    uint8_t  ye = vic[0x17], en = vic[0x15], ras = (uint8_t)vicLine;
    uint16_t vm = (uint16_t)((vic[0x18] & 0xF0) << 6);
    int      stolen = 0;

    for (int n = 0; n < 8; n++)
    {
        uint8_t bit = (uint8_t)(1 << n);
        if (ye & bit)
            sprExp ^= bit;
        else
            sprExp |= bit;
        if ((en & bit) && vic[1 + 2 * n] == ras && !(sprDma & bit))
        {
            sprDma |= bit;
            sprMcBase[n] = 0;
            if (ye & bit)
                sprExp &= (uint8_t)~bit;
        }
        if (sprDma & bit)
        {
            uint8_t  mc   = sprMcBase[n];
            uint16_t base = (uint16_t)(vicRd((uint16_t)(vm | 0x3F8 | n)) << 6);
            sprData[n] = ((uint32_t)vicRd((uint16_t)(base + mc)) << 16) | ((uint32_t)vicRd((uint16_t)(base + mc + 1)) << 8) |
                         vicRd((uint16_t)(base + mc + 2));
            sprLoaded |= bit;
            stolen += 2;
        }
    }
    return stolen;
}

// ---------------------------------------------------------------------------
// The I/O
// ---------------------------------------------------------------------------
static uint8_t C64_HOT c64IoRd(uint16_t a)
{
    switch ((a >> 8) & 0x0F)
    {
        case 0: case 1: case 2: case 3: return vicRead(a & 0x3F);
        case 4: case 5: case 6: case 7: return sidRead(a & 0x1F);
        case 8: case 9: case 10: case 11: return (uint8_t)(c64Colour[a & 0x3FF] | 0xF0);
        case 12: return ciaRead(0, a & 15);
        case 13: return ciaRead(1, a & 15);
        default: return 0xFF;
    }
}

static void C64_HOT c64WrSlow(uint16_t a, uint8_t v)
{
    if (a < 2)
    {
        if (a == 0)
            c64Ddr = v;
        else
            c64Port = v;
        c64Banks();
        return;
    }
    if (!c64IoPg[a >> 8])
    {
        s6Ram[a] = v;
        return;
    }
    switch ((a >> 8) & 0x0F)
    {
        case 0: case 1: case 2: case 3: vicWrite(a & 0x3F, v); break;
        case 4: case 5: case 6: case 7: sidWrite(a & 0x1F, v); break;
        case 8: case 9: case 10: case 11: c64Colour[a & 0x3FF] = v & 15; break;
        case 12: ciaWrite(0, a & 15, v); break;
        case 13: ciaWrite(1, a & 15, v); break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// The KERNAL's LOAD, from the disk, the tape or the program
// ---------------------------------------------------------------------------
typedef struct
{
    const uint8_t *name;                                // Padded with 0xA0 (a disk) or spaces (a tape).
    int            type, blocks;                        // 0x82: a closed PRG.
    int            t, s;                                // A disk's first sector.
    uint32_t       at, size;                            // A tape's data, its address.
    uint16_t       addr;
} t_C64Entry;

// The i-th file, false: there is none.
static bool c64Entry(int i, t_C64Entry *e)
{
    memset(e, 0, sizeof(*e));
    if (c64Kind == C64_D64)
    {
        int t = 18, s = 1;
        for (int k = 0; k < 40 && t != 0; k++)
        {
            int32_t at = d64At(c64FileSize, t, s);
            if (at < 0)
                return false;
            const uint8_t *sec = c64File + at;
            for (int j = 0; j < 8; j++)
            {
                const uint8_t *d = sec + j * 32;
                if (d[2] == 0)
                    continue;
                if (i-- == 0)
                {
                    e->name   = d + 5;
                    e->type   = d[2];
                    e->t      = d[3];
                    e->s      = d[4];
                    e->blocks = d[30] | (d[31] << 8);
                    return true;
                }
            }
            t = sec[0];
            s = sec[1];
        }
        return false;
    }
    if (c64Kind == C64_T64)
    {
        int max = c64File[0x22] | (c64File[0x23] << 8);
        for (int k = 0; k < max && 0x40 + (uint32_t)k * 32 + 32 <= c64FileSize; k++)
        {
            const uint8_t *d = c64File + 0x40 + k * 32;
            uint32_t       at = d[8] | (d[9] << 8) | ((uint32_t)d[10] << 16) | ((uint32_t)d[11] << 24);
            uint16_t       start = (uint16_t)(d[2] | (d[3] << 8)), end = (uint16_t)(d[4] | (d[5] << 8));
            if (d[0] == 0 || at >= c64FileSize)
                continue;
            if (i-- == 0)
            {
                uint32_t size = (uint32_t)(uint16_t)(end - start);
                if (size == 0 || at + size > c64FileSize)
                    size = c64FileSize - at;
                for (int m = 0; m < max && 0x40 + (uint32_t)m * 32 + 32 <= c64FileSize; m++)
                {
                    const uint8_t *o = c64File + 0x40 + m * 32;
                    uint32_t       oat = o[8] | (o[9] << 8) | ((uint32_t)o[10] << 16) | ((uint32_t)o[11] << 24);
                    if (o[0] != 0 && oat > at && oat - at < size)   // The next one starts there.
                        size = oat - at;
                }
                e->name   = d + 16;
                e->type   = 0x82;
                e->at     = at;
                e->size   = size;
                e->addr   = start;
                e->blocks = (int)((size + 253) / 254);
                return true;
            }
        }
        return false;
    }
    if (c64Kind == C64_PRG && i == 0)
    {
        e->name   = (const uint8_t *)"FILE\xA0\xA0\xA0\xA0\xA0\xA0\xA0\xA0\xA0\xA0\xA0\xA0";
        e->type   = 0x82;
        e->at     = 2;
        e->size   = c64FileSize - 2;
        e->addr   = (uint16_t)(c64File[0] | (c64File[1] << 8));
        e->blocks = (int)((c64FileSize + 253) / 254);
        return true;
    }
    return false;
}

static int c64NameLen(const uint8_t *name)
{
    int n = 16;
    while (n > 0 && (name[n - 1] == 0xA0 || (c64Kind != C64_D64 && name[n - 1] == ' ')))
        n--;
    return n;
}

static bool c64Match(const uint8_t *pat, int plen, const t_C64Entry *e)
{
    int nlen = c64NameLen(e->name);
    if (c64Kind == C64_PRG)
        return true;
    for (int i = 0; i < plen; i++)
    {
        if (pat[i] == '*')
            return true;
        if (i >= nlen || (pat[i] != '?' && pat[i] != e->name[i]))
            return false;
    }
    return plen == nlen;
}

// The file into memory, at addr (or its own if own). The end, -1: it is not there.
static int32_t c64LoadEntry(const t_C64Entry *e, bool own, uint16_t addr)
{
    uint32_t a;
    if (c64Kind != C64_D64)
    {
        uint32_t n = e->size;
        a = own ? e->addr : addr;
        for (uint32_t i = 0; i < n && a < 0x10000; i++)
            s6Ram[a++] = c64File[e->at + i];
        return (int32_t)a;
    }
    int  t = e->t, s = e->s, got = 0;
    bool first = true;
    a = addr;
    for (int k = 0; k < 800 && t != 0; k++)
    {
        int32_t at = d64At(c64FileSize, t, s);
        if (at < 0)
            return -1;
        const uint8_t *sec = c64File + at;
        int            last = sec[0] == 0 ? sec[1] : 255;
        for (int i = 2; i <= last; i++)
        {
            if (first)
            {
                got = got | (sec[i] << (i == 2 ? 0 : 8));
                if (i == 3)
                {
                    first = false;
                    if (own)
                        a = (uint16_t)got;
                }
                continue;
            }
            if (a < 0x10000)
                s6Ram[a++] = sec[i];
        }
        t = sec[0];
        s = sec[1];
    }
    return (int32_t)a;
}

// A BASIC line of the directory at o (as if at addr): its number, its text.
static int c64DirLine(uint8_t *o, int at, uint16_t addr, int num, const uint8_t *text, int len)
{
    uint16_t next = (uint16_t)(addr + at + 4 + len + 1);
    o[at]     = (uint8_t)next;
    o[at + 1] = (uint8_t)(next >> 8);
    o[at + 2] = (uint8_t)num;
    o[at + 3] = (uint8_t)(num >> 8);
    memcpy(o + at + 4, text, (size_t)len);
    o[at + 4 + len] = 0;
    return at + 4 + len + 1;
}

// "$": the directory as BASIC has it, to o, for memory at addr. The end there.
static int32_t c64DirTo(uint8_t *o, uint16_t addr, uint32_t room)
{
    static const char *types[8] = { "DEL", "SEQ", "PRG", "USR", "REL", "???", "???", "???" };
    uint8_t     text[40];
    int         at = 0, free = 0, n;
    t_C64Entry  e;
    int32_t     bam = c64Kind == C64_D64 ? d64At(c64FileSize, 18, 0) : -1;

    text[0] = 0x12;
    text[1] = '"';
    if (bam >= 0)
    {
        memcpy(text + 2, c64File + bam + 0x90, 16);
        for (int i = 2; i < 18; i++)
            if (text[i] == 0xA0)
                text[i] = ' ';
        text[18] = '"';
        text[19] = ' ';
        memcpy(text + 20, c64File + bam + 0xA2, 2);
        text[22] = ' ';
        memcpy(text + 23, c64File + bam + 0xA5, 2);
        n = 25;
        for (int t = 1; t <= 35; t++)
            if (t != 18)
                free += c64File[bam + 4 * t];
    }
    else
    {
        memcpy(text + 2, c64Kind == C64_T64 ? "TAPE            \" T6 4A" : "PROGRAM         \" PR 2A", 23);
        n = 25;
    }
    at = c64DirLine(o, at, addr, 0, text, n);
    for (int i = 0; c64Entry(i, &e) && (uint32_t)at + 48 < room; i++)
    {
        int len = c64NameLen(e.name), k = 0;
        int pad = e.blocks < 10 ? 3 : e.blocks < 100 ? 2 : 1;
        for (; k < pad; k++)
            text[k] = ' ';
        text[k++] = '"';
        memcpy(text + k, e.name, (size_t)len);
        k += len;
        text[k++] = '"';
        for (int j = len; j < 16; j++)
            text[k++] = ' ';
        text[k++] = (e.type & 0x80) ? ' ' : '*';
        memcpy(text + k, types[e.type & 7], 3);
        k += 3;
        if (e.type & 0x40)
            text[k++] = '<';
        at = c64DirLine(o, at, addr, e.blocks, text, k);
    }
    memcpy(text, "BLOCKS FREE.             ", 25);
    at = c64DirLine(o, at, addr, free, text, 25);
    o[at++] = 0;
    o[at++] = 0;
    return addr + at;
}

static int32_t c64Directory(uint16_t addr)
{
    return c64DirTo(&s6Ram[addr], addr, 0x10000u - addr - 64);
}

// Done: as the KERNAL leaves it.
static void c64Loaded(int32_t end)
{
    s6X        = (uint8_t)end;
    s6Y        = (uint8_t)(end >> 8);
    s6Ram[0xAE] = (uint8_t)end;
    s6Ram[0xAF] = (uint8_t)(end >> 8);
    s6Ram[0x90] = 0x40;
    s6C = 0;
}

static void c64Rts(void)
{
    uint8_t lo = S6POP();
    s6PC = (uint16_t)((lo | (S6POP() << 8)) + 1);
}

// LOAD (A: 0 load, else verify), from $F4A5: STA $93.
static void c64Load(uint16_t at)
{
    uint8_t    dev = s6Ram[0xBA], sa = s6Ram[0xB9], len = s6Ram[0xB7];
    uint16_t   np = (uint16_t)(s6Ram[0xBB] | (s6Ram[0xBC] << 8));
    uint16_t   addr = (uint16_t)(s6Ram[0xC3] | (s6Ram[0xC4] << 8));
    uint8_t    name[20];
    int        plen = 0;
    t_C64Entry e;

    s6Ram[0x93] = s6A;
    if (c64Kind == C64_NONE || !(dev >= 8 || (dev == 1 && c64Kind == C64_T64)))
    {
        s6PC = (uint16_t)(at + 2);                      // As it was.
        return;
    }
    s6Ram[0x90] = 0;
    for (int i = 0; i < len && plen < 18; i++)
        name[plen++] = c64Rd((uint16_t)(np + i));
    if (plen >= 2 && name[1] == ':')                    // 0:NAME
    {
        memmove(name, name + 2, (size_t)(plen - 2));
        plen -= 2;
    }
    else if (plen >= 1 && name[0] == ':')
    {
        memmove(name, name + 1, (size_t)(plen - 1));
        plen--;
    }
    c64Rts();
    if (plen == 0 && dev != 1)
    {
        s6A = 8;                                        // MISSING FILE NAME
        s6C = 1;
        return;
    }
    if (s6Ram[0x93] != 0)                               // VERIFY: it is.
    {
        c64Loaded(addr);
        return;
    }
    if (plen == 1 && name[0] == '$' && dev != 1)
    {
        c64Loaded(c64Directory(sa != 0 ? 0x0401 : addr));
        return;
    }
    for (int i = dev == 1 && plen == 0 ? c64TapeNext : 0; c64Entry(i, &e); i++)
    {
        if ((e.type & 7) != 2 || (plen > 0 && !c64Match(name, plen, &e)))
            continue;
        int32_t end = c64LoadEntry(&e, sa != 0, addr);
        if (end < 0)
            break;
        c64TapeNext = i + 1;
        c64Loaded(end);
        C64_LOG("LOAD \"%.*s\",%d,%d: to %04X\n", plen, name, dev, sa, (unsigned)end);
        return;
    }
    C64_LOG("LOAD \"%.*s\",%d,%d: not found\n", plen, name, dev, sa);
    s6A = 4;                                            // FILE NOT FOUND
    s6C = 1;
}

// BASIC is ready: the first program, and RUN it.
static void c64Boot(void)
{
    t_C64Entry e;
    for (int i = 0; c64Entry(i, &e); i++)
    {
        if ((e.type & 7) != 2)
            continue;
        uint16_t own = e.addr;
        if (c64Kind == C64_D64)
        {
            int32_t at = d64At(c64FileSize, e.t, e.s);
            if (at < 0)
                return;
            own = (uint16_t)(c64File[at + 2] | (c64File[at + 3] << 8));
        }
        int32_t end = c64LoadEntry(&e, true, own);
        if (end < 0)
            return;
        c64TapeNext = i + 1;
        s6Ram[0x90] = 0x40;                             // As LOAD"*",8,1 leaves it: games load the rest from $BA.
        s6Ram[0xB8] = s6Ram[0xB9] = 1;
        s6Ram[0xBA] = c64Kind == C64_T64 ? 1 : 8;
        s6Ram[0xAE] = (uint8_t)end;
        s6Ram[0xAF] = (uint8_t)(end >> 8);
        if (own == 0x0801)
        {
            for (int k = 0x2D; k <= 0x31; k += 2)       // Where its variables go.
            {
                s6Ram[k]     = (uint8_t)end;
                s6Ram[k + 1] = (uint8_t)(end >> 8);
            }
            memcpy(&s6Ram[0x277], "RUN\r", 4);
            s6Ram[0xC6] = 4;
        }
        else                                            // It starts itself, through a vector it loaded over.
        {
            s6Ram[0x277] = '\r';
            s6Ram[0xC6]  = 1;
        }
        return;
    }
}

// ---------------------------------------------------------------------------
// The disk drive, as the KERNAL's serial bus routines see it (OPEN, GET#, INPUT#, and games that call them): files
// and the directory to read, sectors (U1, with a "#" channel), the status. The disk is write protected. Programs for
// the drive's own processor (M-W, M-E: fast loaders) are not run.
// ---------------------------------------------------------------------------
enum { DRV_NONE = 0, DRV_FILE, DRV_MEM };
typedef struct
{
    uint8_t  kind, t, s, at, last;                      // DRV_FILE: the sector, the byte that is next, its last one.
    uint16_t pos, end;                                  // DRV_MEM: in c64DrvMem.
} t_DrvChan;
static t_DrvChan       drvCh[16];
static uint8_t         drvTalk, drvListen, drvSec, drvCmd[48], drvCmdLen;      // Device 8 talks, listens; to what.
static bool            drvOpening;
static char            drvSt[40];                       // Channel 15: what it says.
static uint8_t         drvStAt;

#define DRV_ROOM        0x2000                          // c64DrvMem: the directory, then the channels' 256 bytes.
static inline uint8_t *c64DrvMem(void) { return (uint8_t *)c64File + 0x80000; }     // A disk is under 200K.

static void drvSay(int code, const char *text, int t, int s)
{
    snprintf(drvSt, sizeof(drvSt), "%02d,%s,%02d,%02d\r", code, text, t, s);
    drvStAt = 0;
}

static void drvReset(void)
{
    memset(drvCh, 0, sizeof(drvCh));
    drvTalk = drvListen = drvSec = drvCmdLen = 0;
    drvOpening = false;
    drvSay(73, "CBM DOS V2.6 1541", 0, 0);
}

static bool drvSector(t_DrvChan *c, int t, int s)
{
    int32_t at = d64At(c64FileSize, t, s);
    c->kind = DRV_NONE;
    if (at < 0)
        return false;
    c->kind = DRV_FILE;
    c->t    = (uint8_t)t;
    c->s    = (uint8_t)s;
    c->at   = 2;
    c->last = c64File[at] == 0 ? c64File[at + 1] : 255;
    return true;
}

// A byte of channel ch; *eoi: its last one. False: there is none.
static bool drvRead(int ch, uint8_t *v, bool *eoi)
{
    t_DrvChan *c = &drvCh[ch];
    *eoi = false;
    if (ch == 15)
    {
        *v = (uint8_t)drvSt[drvStAt++];
        if (drvSt[drvStAt] == 0)
        {
            *eoi = true;
            drvSay(0, " OK", 0, 0);
        }
        return true;
    }
    if (c->kind == DRV_MEM)
    {
        *v   = c64DrvMem()[c->pos++];
        *eoi = c->pos >= c->end;
        if (*eoi && c->end > DRV_ROOM)                  // A sector's: round again.
            c->pos = (uint16_t)(c->end - 256);
        else if (*eoi)
            c->kind = DRV_NONE;
        return true;
    }
    if (c->kind != DRV_FILE)
        return false;
    const uint8_t *sec = c64File + d64At(c64FileSize, c->t, c->s);
    *v = sec[c->at];
    if (c->at++ >= c->last)
    {
        if (sec[0] == 0 || !drvSector(c, sec[0], sec[1]))
        {
            c->kind = DRV_NONE;
            *eoi    = true;
        }
    }
    return true;
}

// The next number of a command, -1: none.
static int drvNum(int *i)
{
    int n = -1;
    while (*i < drvCmdLen && (drvCmd[*i] < '0' || drvCmd[*i] > '9'))
        (*i)++;
    while (*i < drvCmdLen && drvCmd[*i] >= '0' && drvCmd[*i] <= '9')
        n = (n < 0 ? 0 : n * 10) + drvCmd[(*i)++] - '0';
    return n;
}

// What was sent to channel 15.
static void drvCommand(void)
{
    uint8_t a, b;
    int     i = 2;

    if (drvCmdLen > 0 && drvCmd[drvCmdLen - 1] == '\r' && memcmp(drvCmd, "M-", 2) != 0)
        drvCmdLen--;
    if (drvCmdLen == 0)
        return;
    a = drvCmd[0];
    b = drvCmdLen > 1 ? drvCmd[1] : 0;
    bool read = (a == 'U' && (b == '1' || b == 'A')) || (drvCmdLen > 2 && memcmp(drvCmd, "B-R", 3) == 0);
    if (read)
    {
        int ch = drvNum(&i), drive = drvNum(&i), t = drvNum(&i), s = drvNum(&i);
        (void)drive;
        int32_t at = t < 0 || s < 0 ? -1 : d64At(c64FileSize, t, s);
        if (ch < 0 || ch > 14 || drvCh[ch].kind != DRV_MEM || drvCh[ch].end <= DRV_ROOM)
            drvSay(70, "NO CHANNEL", 0, 0);
        else if (at < 0)
            drvSay(66, "ILLEGAL TRACK OR SECTOR", t < 0 ? 0 : t, s < 0 ? 0 : s);
        else
        {
            drvCh[ch].pos = (uint16_t)(drvCh[ch].end - 256);
            memcpy(c64DrvMem() + drvCh[ch].pos, c64File + at, 256);
            drvSay(0, " OK", 0, 0);
        }
    }
    else if (drvCmdLen > 2 && memcmp(drvCmd, "B-P", 3) == 0)
    {
        i = 3;
        int ch = drvNum(&i), to = drvNum(&i);
        if (ch >= 0 && ch < 15 && to >= 0 && drvCh[ch].kind == DRV_MEM && drvCh[ch].end > DRV_ROOM)
            drvCh[ch].pos = (uint16_t)(drvCh[ch].end - 256 + (to & 255));
        drvSay(0, " OK", 0, 0);
    }
    else if (a == 'U' && (b == 'I' || b == 'J' || b == '9' || b == ':'))
        drvSay(73, "CBM DOS V2.6 1541", 0, 0);
    else if (a == 'I' || a == 'V' || (a == 'M' && b == '-'))
        drvSay(0, " OK", 0, 0);
    else if (a == 'U' || a == 'B' || a == 'S' || a == 'R' || a == 'N' || a == 'C')
        drvSay(26, "WRITE PROTECT ON", 18, 0);
    else
        drvSay(31, "SYNTAX ERROR", 0, 0);
}

// OPEN: the name that was sent, to the channel it was sent to.
static void drvOpen(void)
{
    uint8_t    ch = drvSec & 15, *name = drvCmd;
    int        n = drvCmdLen, len;
    t_DrvChan *c = &drvCh[ch];
    t_C64Entry e;

    if (ch == 15)
    {
        drvCommand();
        return;
    }
    c->kind = DRV_NONE;
    if (n == 0)
        return;
    if (name[0] == '#')
    {
        c->kind = DRV_MEM;
        c->pos  = (uint16_t)(DRV_ROOM + ch * 256);
        c->end  = (uint16_t)(c->pos + 256);
        memset(c64DrvMem() + c->pos, 0, 256);
        drvSay(0, " OK", 0, 0);
        return;
    }
    if (name[0] == '$' && ch == 0)
    {
        uint8_t *o = c64DrvMem();
        o[0]    = 0x01;
        o[1]    = 0x04;
        c->kind = DRV_MEM;
        c->pos  = 0;
        c->end  = (uint16_t)(c64DirTo(o + 2, 0x0401, DRV_ROOM - 64) - 0x0401 + 2);
        drvSay(0, " OK", 0, 0);
        return;
    }
    bool writes = ch == 1 || name[0] == '@';
    for (int i = 0; i < n && i < 3; i++)                // 0:NAME
    {
        if (name[i] == ':')
        {
            name += i + 1;
            n    -= i + 1;
            break;
        }
    }
    for (len = 0; len < n && name[len] != ','; len++)
        ;
    for (int i = len; i + 1 < n; i++)                   // ,S,W
        if (name[i] == ',' && (name[i + 1] == 'W' || name[i + 1] == 'A'))
            writes = true;
    if (writes)
    {
        drvSay(26, "WRITE PROTECT ON", 18, 0);
        return;
    }
    for (int i = 0; len > 0 && c64Entry(i, &e); i++)
    {
        if ((e.type & 7) == 0 || !c64Match(name, len, &e))
            continue;
        if (drvSector(c, e.t, e.s))
        {
            C64_LOG("OPEN \"%.*s\",%d: %d blocks\n", len, name, ch, e.blocks);
            drvSay(0, " OK", 0, 0);
            return;
        }
        break;
    }
    C64_LOG("OPEN \"%.*s\",%d: not found\n", len, name, ch);
    drvSay(62, "FILE NOT FOUND", 0, 0);
}

// The KERNAL's serial bus routines, and how each one starts in every version of it.
static const struct
{
    uint16_t at;
    uint8_t  is[4];
} c64BusAt[] = {
    { 0xED09, { 0x09, 0x40, 0x2C, 0x09 } },             // TALK
    { 0xED0C, { 0x09, 0x20, 0x20, 0xA4 } },             // LISTEN
    { 0xEDB9, { 0x85, 0x95, 0x20, 0x36 } },             // SECOND
    { 0xEDC7, { 0x85, 0x95, 0x20, 0x36 } },             // TKSA
    { 0xEDDD, { 0x24, 0x94, 0x30, 0x05 } },             // CIOUT
    { 0xEDEF, { 0x78, 0x20, 0x8E, 0xEE } },             // UNTLK
    { 0xEDFE, { 0xA9, 0x3F, 0x20, 0x11 } },             // UNLSN
    { 0xEE13, { 0x78, 0xA9, 0x00, 0x85 } },             // ACPTR
};

// The routine at at, done. False: it is none of them.
static bool c64Serial(uint16_t at)
{
    uint8_t v = 0;
    bool    eoi;

    switch (at)
    {
        case 0xED09:
        case 0xED0C:
            drvTalk = drvListen = 0;
#ifdef C64_FUJI
            if (ieWaits())                              // It answers no one until it is done.
            {
                s6PC = at;
                s6Cyc += 40;
                return true;
            }
            ieListen(0);
            ieTalk(0);
            if (ieIs(s6A & 31))
            {
                if (at == 0xED09)
                    ieTalk(s6A & 31);
                else
                    ieListen(s6A & 31);
            }
            else
#endif
            if ((s6A & 31) != 8 || c64Kind != C64_D64)
                s6Ram[0x90] |= 0x80;                    // DEVICE NOT PRESENT
            else if (at == 0xED09)
                drvTalk = 1;
            else
                drvListen = 1;
            drvSec     = 0x60;
            drvOpening = false;
            drvCmdLen  = 0;
            break;
        case 0xEDB9:
#ifdef C64_FUJI
            ieSecond(s6A);
#endif
            drvSec     = s6A;
            drvOpening = (s6A & 0xF0) == 0xF0;
            drvCmdLen  = 0;
            if (drvListen && (s6A & 0xF0) == 0xE0)      // CLOSE
            {
                if ((s6A & 15) == 15)
                    memset(drvCh, 0, sizeof(drvCh));
                else
                    drvCh[s6A & 15].kind = DRV_NONE;
            }
            break;
        case 0xEDC7:
            drvSec = s6A;
            break;
        case 0xEDDD:
#ifdef C64_FUJI
            if (ie.dev != 0)
                iePut(s6A);
            else
#endif
            if (!drvListen)
                s6Ram[0x90] |= 0x80;
            else if ((drvOpening || (drvSec & 15) == 15) && drvCmdLen < sizeof(drvCmd))
                drvCmd[drvCmdLen++] = s6A;
            break;
        case 0xEDFE:
#ifdef C64_FUJI
            ieEnd();
#endif
            if (drvListen && drvOpening)
                drvOpen();
            else if (drvListen && (drvSec & 0xFF) == 0x6F)
                drvCommand();
            drvListen  = 0;
            drvOpening = false;
            drvCmdLen  = 0;
            break;
        case 0xEDEF:
#ifdef C64_FUJI
            ieTalk(0);
#endif
            drvTalk = 0;
            break;
        case 0xEE13:
#ifdef C64_FUJI
            if (ie.talker != 0)
            {
                int got = ieGet(&v, &eoi);
                if (got < 0)
                {
                    s6PC = at;
                    s6Cyc += 40;
                    return true;
                }
                s6Ram[0x90] |= got == 0 ? 0x42 : eoi ? 0x40 : 0;
                s6A = v;
                S6NZ(v);
                break;
            }
#endif
            if (!drvTalk || !drvRead(drvSec & 15, &v, &eoi))
                s6Ram[0x90] |= 0x42;                    // Nothing came.
            else if (eoi)
                s6Ram[0x90] |= 0x40;
            s6A = v;
            S6NZ(v);
            break;
        default:
            return false;
    }
    s6C = 0;
    s6I = 0;
    c64Rts();
    return true;
}

static void C64_HOT c64Jam(uint8_t op)
{
    uint16_t at = (uint16_t)(s6PC - 1);
    bool     kernal = (c64Mode & 2) != 0;
    if (op == 0x02 && kernal && at == c64LoadAt && at != 0)
    {
        c64Load(at);
        return;
    }
    if (op == 0x02 && kernal && at == c64WaitAt && at != 0)    // LDA $C6: the keyboard's buffer is looked at.
    {
        if (!c64Booted)
        {
            c64Booted = true;
            c64Boot();
        }
        s6A = s6Ram[0xC6];
        S6NZ(s6A);
        s6PC = (uint16_t)(at + 2);
        return;
    }
    if (op == 0x02 && kernal && c64Bus && c64Serial(at))
        return;
    s6PC = at;                                          // A real JAM: it stops.
}

// Where in the KERNAL its LOAD starts (STA $93), and the screen editor waits for a key (LDA $C6 STA $CC STA $0292).
static void c64Traps(void)
{
    static const uint8_t wait[7] = { 0xA5, 0xC6, 0x85, 0xCC, 0x8D, 0x92, 0x02 };
    uint16_t             load = (uint16_t)(c64Kernal[0x1D30 + 0x1C] | (c64Kernal[0x1D30 + 0x1D] << 8));

    c64LoadAt = c64WaitAt = 0;
    if (load >= 0xE000 && c64Kernal[load - 0xE000] == 0x85 && c64Kernal[load - 0xE000 + 1] == 0x93)
    {
        c64LoadAt = load;
        c64Kernal[load - 0xE000] = 0x02;
    }
    for (int i = 0; i + 7 <= 0x2000; i++)
    {
        if (memcmp(&c64Kernal[i], wait, 7) == 0)
        {
            c64WaitAt = (uint16_t)(0xE000 + i);
            c64Kernal[i] = 0x02;
            break;
        }
    }
    drvReset();
#ifdef C64_FUJI
    ieReset();
    c64Bus = true;
#else
    c64Bus = c64Kind == C64_D64;
#endif
    for (unsigned i = 0; i < sizeof(c64BusAt) / sizeof(c64BusAt[0]); i++)
        if (memcmp(&c64Kernal[c64BusAt[i].at - 0xE000], c64BusAt[i].is, 4) != 0)
            c64Bus = false;                             // Not a KERNAL that is known: as it was.
    for (unsigned i = 0; c64Bus && i < sizeof(c64BusAt) / sizeof(c64BusAt[0]); i++)
        c64Kernal[c64BusAt[i].at - 0xE000] = 0x02;
}

// ---------------------------------------------------------------------------
// The keyboard: what the NABU sends, as keys of the C64's
// ---------------------------------------------------------------------------
#define KC_DEL          0x80
#define KC_CRT          0x81
#define KC_F7           0x82
#define KC_F1           0x83
#define KC_F3           0x84
#define KC_F5           0x85
#define KC_CDN          0x86
#define KC_LSH          0x87
#define KC_HOME         0x88
#define KC_RSH          0x89
#define KC_CTRL         0x8A
#define KC_CBM          0x8B
#define KC_STOP         0x8C
#define KC_POUND        0x8D
#define KC_UPAR         0x8E
#define KC_LFAR         0x8F
#define K_NONE          0xFF

static const uint8_t c64Matrix[64] = {                  // Column (PA) by row (PB).
    KC_DEL, '\r', KC_CRT, KC_F7, KC_F1, KC_F3, KC_F5, KC_CDN,
    '3', 'W', 'A', '4', 'Z', 'S', 'E', KC_LSH,
    '5', 'R', 'D', '6', 'C', 'F', 'T', 'X',
    '7', 'Y', 'G', '8', 'B', 'H', 'U', 'V',
    '9', 'I', 'J', '0', 'M', 'K', 'O', 'N',
    '+', 'P', 'L', '-', '.', ':', '@', ',',
    KC_POUND, '*', ';', KC_HOME, KC_RSH, '=', KC_UPAR, '/',
    '1', KC_LFAR, KC_CTRL, '2', ' ', KC_CBM, 'Q', KC_STOP
};

static uint8_t c64KeyOf(uint8_t c)
{
    for (int i = 0; i < 64; i++)
        if (c64Matrix[i] == c)
            return (uint8_t)i;
    return K_NONE;
}

static bool c64KeyFor(uint8_t b, uint8_t *key, uint8_t *mod)
{
    static const char shifted[] = "!\"#$%&'()<>?[]";
    static const char shiftOf[] = "123456789,./:;";
    const char       *p;

    *mod = K_NONE;
    if (b >= 'a' && b <= 'z')
        b = (uint8_t)(b - 32);
    if (b == '\r' || b == '\n')             *key = c64KeyOf('\r');
    else if (b == 0x08 || b == 0x7F)        *key = c64KeyOf(KC_DEL);
    else if (b == 0x1B)                     *key = c64KeyOf(KC_STOP);
    else if (b == '\\')                     *key = c64KeyOf(KC_POUND);
    else if (b == '^')                      *key = c64KeyOf(KC_UPAR);
    else if (b == '_')                      *key = c64KeyOf(KC_LFAR);
    else if (b >= 1 && b <= 26 && b != 9)   { *key = c64KeyOf((uint8_t)('A' + b - 1)); *mod = c64KeyOf(KC_CTRL); }
    else if (b < 0x20 || b >= 0x7F)         return false;
    else if ((p = strchr(shifted, b)) != NULL) { *key = c64KeyOf((uint8_t)shiftOf[p - shifted]); *mod = c64KeyOf(KC_LSH); }
    else                                    *key = c64KeyOf(b);
    return *key != K_NONE;
}

static void c64Tap(uint8_t key, uint8_t mod)
{
    kTap[0]   = key;
    kTap[1]   = mod;
    kTapPhase = 1;
    kTapAge   = 0;
}

// Right left up down >>> <<< NO YES.
static const uint8_t c64Special[8][2] = {
    { KC_CRT, 0 }, { KC_CRT, KC_LSH }, { KC_CDN, KC_LSH }, { KC_CDN, 0 }, { KC_F1, 0 }, { KC_F7, 0 }, { KC_STOP, 0 }, { '\r', 0 }
};

static void c64Frame(t_Z80CPU *cpu)
{
    if (kTapPhase != 0)
    {
        kTapAge++;
        if (kTapPhase == 1 && kTapAge >= 3)
        {
            kTapPhase = 2;                              // Up, so that the same key can come again.
            kTapAge   = 0;
        }
        else if (kTapPhase == 2 && kTapAge >= 2)
            kTapPhase = 0;
    }
    if (c64Restore > 0)
        c64Restore--;
    while (kTapPhase == 0)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
        {
            kHeld[b - 0xE0][0] = c64KeyOf(c64Special[b - 0xE0][0]);
            kHeld[b - 0xE0][1] = c64Special[b - 0xE0][1] ? c64KeyOf(c64Special[b - 0xE0][1]) : K_NONE;
            kHeldOn |= (uint8_t)(1 << (b - 0xE0));
        }
        else if (b >= 0xF0 && b < 0xF8)
            kHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xE8)
            kSym = true;
        else if (b == 0xE9)                             // PAUSE: RESTORE
            c64Restore = 2;
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && kSym)
        {
            static const uint8_t fkey[8] = { KC_F1, KC_F1, KC_F3, KC_F3, KC_F5, KC_F5, KC_F7, KC_F7 };
            kSym = false;
            if (b >= '1' && b <= '8')
                c64Tap(c64KeyOf(fkey[b - '1']), (b - '1') & 1 ? c64KeyOf(KC_LSH) : K_NONE);
            else if (b == '9')
                c64Narrow = !c64Narrow;
            else if (b == '0')
                c64Swap = !c64Swap;
        }
        else if (b < 0x80)
        {
            uint8_t key, mod;
            if (c64KeyFor((uint8_t)b, &key, &mod))
                c64Tap(key, mod);
        }
    }
    memset(c64Keys, 0, sizeof(c64Keys));
    for (int i = 0; i < 8; i++)
    {
        if (!(kHeldOn & (1 << i)))
            continue;
        for (int k = 0; k < 2; k++)
            if (kHeld[i][k] != K_NONE)
                c64Keys[kHeld[i][k] >> 3] |= (uint8_t)(1 << (kHeld[i][k] & 7));
    }
    if (kTapPhase == 1)
        for (int k = 0; k < 2; k++)
            if (kTap[k] != K_NONE)
                c64Keys[kTap[k] >> 3] |= (uint8_t)(1 << (kTap[k] & 7));
    for (int p = 0; p < 2; p++)
    {
        uint8_t pad = NabuConsole_NesPad(p), j = 0xFF;
        if (pad & 0x10) j &= (uint8_t)~0x01;
        if (pad & 0x20) j &= (uint8_t)~0x02;
        if (pad & 0x40) j &= (uint8_t)~0x04;
        if (pad & 0x80) j &= (uint8_t)~0x08;
        if (pad & 0x03) j &= (uint8_t)~0x10;
        c64Joy[(p == 0) != c64Swap ? 1 : 0] = j;        // The NABU's first: port 2.
    }
    c64Irqs();
}

// ---------------------------------------------------------------------------
// The line
// ---------------------------------------------------------------------------
// The CPU, till the line's cycle until; the CIAs' timers interrupt in time.
static void C64_HOT c64Run(int32_t until)
{
    while (s6Cyc < until)
    {
        int32_t stop = until;
        for (int i = 0; i < 2; i++)
        {
            int32_t n = ciaDue(&cia[i]);
            if (n >= 0 && cia[i].at + n < stop)
                stop = cia[i].at + n;
        }
        if (stop <= s6Cyc)
            stop = s6Cyc + 1;
        s6Run(stop);
        ciaSync();
    }
}

static void C64_HOT c64Line(void)
{
    if (++vicLine >= c64Lines)
    {
        vicLine   = 0;
        vicVcBase = 0;
        vicDen30  = false;
    }
    if (vicLine == vicCmp)
    {
        vicIrq |= 1;
        c64Irqs();
    }
    uint8_t d011 = vic[0x11];
    if (vicLine == ((d011 & 8) ? 251 : 247))
        vicVBorder = true;
    else if (vicLine == ((d011 & 8) ? 51 : 55) && (d011 & 0x10))
        vicVBorder = false;

    c64Run(C64_RENDER);

    d011 = vic[0x11];
    if (vicLine == 0x30 && (d011 & 0x10))
        vicDen30 = true;
    bool bad = vicLine >= 0x30 && vicLine <= 0xF7 && vicDen30 && (vicLine & 7) == (d011 & 7);
    vicVc = vicVcBase;
    if (bad)
    {
        uint16_t vm = (uint16_t)((vic[0x18] & 0xF0) << 6);
        vicRc      = 0;
        vicDisplay = true;
        for (int i = 0; i < 40; i++)
        {
            uint16_t a = (uint16_t)((vicVc + i) & 0x3FF);
            vicMatrix[i]    = vicRd((uint16_t)(vm | a));
            vicColourRow[i] = c64Colour[a];
        }
        s6Cyc += 40;
    }
    int row = vicLine - C64_TOP;
    if (row < 0)
        row += c64Lines;
    if (row < PIC_LINES)
    {
        vicDraw(c64Pic[row]);
        if (row == PIC_LINES - 1)
            c64Ready = true;
    }
    for (int n = 0; n < 8; n++)                         // Cycles 15 and 16.
    {
        uint8_t bit = (uint8_t)(1 << n);
        if (sprDma & bit)
        {
            if (sprExp & bit)
                sprMcBase[n] = (uint8_t)(sprMcBase[n] + 3);
            if (sprMcBase[n] >= 63)
                sprDma &= (uint8_t)~bit;
        }
    }
    sprLoaded = 0;
    if (vicDisplay)
        vicVc = (uint16_t)((vicVc + 40) & 0x3FF);
    if (vicRc == 7)
    {
        vicVcBase = vicVc;
        if (!bad)
            vicDisplay = false;
    }
    if (vicDisplay)
        vicRc = (uint8_t)((vicRc + 1) & 7);

    c64Run(c64LineCyc);
    s6Cyc += vicSpriteFetch();
    sidLine();
    ciaSync();
    s6Cyc -= c64LineCyc;
    cia[0].at -= c64LineCyc;
    cia[1].at -= c64LineCyc;
    if (++ciaTodCount >= c64TodLines)
    {
        ciaTodCount = 0;
        ciaTod(&cia[0]);
        ciaTod(&cia[1]);
        c64Irqs();
    }
}

void C64_HOT NabuC64_Line(t_Z80CPU *cpu)
{
    if (!c64On || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    c64Line();
    if (picY == 232)
        c64Sound(cpu);
    if (picY == 240)
    {
        bool due = PIC_DUE();
        if (c64Ready && due)
        {
            memcpy(picBuf, c64Pic, sizeof(picBuf));
            picBorder = vic[0x20] & 15;
            c64Ready  = false;
        }
        c64Frames++;
        if (due)
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_C64Frame();
#endif
    }
    if (picY == 0)
        c64Frame(cpu);
}

#ifndef NABU_HOST
void C64_HOT NabuC64_Run(t_Z80CPU *cpu)
{
    NabuC64_Line(cpu);
    picPace();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
void NabuC64_Start(t_Z80CPU *cpu, const uint8_t *roms, const uint8_t *file, uint32_t size)
{
    static const uint16_t pepto[16] = { 0x000, 0xFFF, 0x633, 0x7AA, 0x748, 0x584, 0x327, 0xBC7,
                                        0x752, 0x430, 0x965, 0x444, 0x666, 0x9C8, 0x66B, 0x999 };
    static const uint16_t atk[16] = { 2, 8, 16, 24, 38, 56, 68, 80, 100, 250, 500, 800, 1000, 3000, 5000, 8000 };
    static const uint16_t dec[16] = { 6, 24, 48, 72, 114, 168, 204, 240, 300, 750, 1500, 2400, 3000, 9000, 15000, 24000 };

    memcpy(c64Basic, roms + NC64_BASIC_AT, sizeof(c64Basic));
    memcpy(c64Kernal, roms + NC64_KERNAL_AT, sizeof(c64Kernal));
    memcpy(c64Chars, roms + NC64_CHARS_AT, sizeof(c64Chars));
    c64Pal      = (roms[NC64_FLAGS_AT] & 1) != 0;
    c64Lines    = c64Pal ? 312 : 263;
    c64LineCyc  = c64Pal ? 63 : 65;
    c64TodLines = c64Pal ? 1563 : 1573;
    c64File     = file;
    c64FileSize = size;
    c64Kind     = c64KindOf(file, size);
    c64TapeNext = 0;
    c64Booted   = false;
    c64Traps();

    for (uint32_t a = 0; a < sizeof(s6Ram); a++)        // As the RAM is when it is turned on.
        s6Ram[a] = (a & 0x40) ? 0xFF : 0x00;
    memset(c64Colour, 0, sizeof(c64Colour));
    for (int p = 0; p < 256; p++)
    {
        c64Map[p]  = &s6Ram[p << 8];
        c64IoPg[p] = 0;
    }
    c64Mode = 0xFF;
    c64Ddr  = 0x2F;
    c64Port = 0x37;
    c64Banks();

    memset(vic, 0, sizeof(vic));
    vicLine = 0;
    vicCmp = 0;
    vicVc = vicVcBase = 0;
    vicBank = 0;
    vicRc = 0;
    vicIrq = vicMask = vicSS = vicSB = 0;
    vicDisplay = vicDen30 = false;
    vicVBorder = true;
    sprDma = sprExp = sprLoaded = 0;
    memset(sprMcBase, 0, sizeof(sprMcBase));
    for (int i = 0; i < 256; i++)
        vicSq[i] = (uint16_t)(i * 5 / 4);
    memset(cia, 0, sizeof(cia));
    for (int i = 0; i < 2; i++)
    {
        cia[i].ta = cia[i].tb = cia[i].la = cia[i].lb = 0xFFFF;
        cia[i].tod[3] = 1;
    }
    ciaTodCount = 0;
    memset(sid, 0, sizeof(sid));
    memset(sidEnv, 0, sizeof(sidEnv));
    memset(sidStage, 0, sizeof(sidStage));
    sidAcc3 = 0;
    for (int i = 0; i < 16; i++)                        // A line's step: 15.7 lines a millisecond.
    {
        sidAtk[i] = (0xFF0000u * 10u) / ((uint32_t)atk[i] * 157u);
        sidDec[i] = (0xFF0000u * 10u) / ((uint32_t)dec[i] * 157u);
        if (sidDec[i] == 0)
            sidDec[i] = 1;
    }
    memset(c64Keys, 0, sizeof(c64Keys));
    c64Joy[0] = c64Joy[1] = 0xFF;
    kTapPhase = 0;
    kHeldOn = 0;
    kSym = false;
    c64Restore = 0;
    c64Narrow = c64Swap = c64Ready = false;
    c64Frames = 0;

    s6Cyc = 0;
    s6Irq = s6Nmi = s6NmiLine = s6Reset = false;
    s6ResetCpu();

    memset(c64Pic, 0, sizeof(c64Pic));
    memset(picBuf, 0, sizeof(picBuf));
    memset(picRgb, 0, sizeof(picRgb));
    for (int i = 0; i < 16; i++)
        picRgb[i] = pepto[i];
    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = 20;                                    // A TMS9918A's 192 lines.
    picTmsH   = 200;
#endif
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    picBorder  = 0;
    c64On      = true;
    f18Restore = true;
}

void NabuC64_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    c64On = false;
}
