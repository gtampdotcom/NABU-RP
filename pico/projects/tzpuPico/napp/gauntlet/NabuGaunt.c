/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuGaunt.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart), MAME's
//                  contributors: the board is MAME's gauntlet.cpp (Aaron Giles), its slapstic.cpp (Aaron Giles,
//                  Olivier Galibert), atarimo.cpp (Aaron Giles), tms5220.cpp (tms5220.inl), the 68010
//                  Musashi (Karl Stenerud; m68k.inl)
// Description:     NABU PC - Gauntlet, the arcade game (MAME's set gauntlet, rev 14), with an F18A and the AY
//
//                  The board: a 68010 at 7.16 MHz and its slapstic (137412-104), a 6502 at 1.79 MHz for the sound,
//                  the EEPROM, the latches between them. The program and graphics come from the user's own MAME
//                  set, gauntlet.zip.
//                  The picture is 336 by 240: its 336 columns are shown as 256, or (key 3) the middle 152 of the
//                  playfield's 232 and the panel's 104 as they are.
//                  Sound: of the YM2151's eight voices and the POKEY's four, the loudest are the AY's tones (or its
//                  noise), their pitch and level from the registers. The TMS5220C's speech is channel C's volume.
//                  The EEPROM (high scores, the settings) is not kept.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0, what is in gauntlet/ BSD 3-Clause
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/gauntlet): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuGaunt.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <strings.h>
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuGaunt.h"
#endif

#define PIC_COLOURS     768
#define PIC_PIX         uint16_t
#define PIC_BIG
#define PIC_HEAL        256                             // VRAM written again a picture (NabuPic.inl picHeal).
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuZip.inl"

#if defined(__arm__)
#define GT_HOT          __attribute__((section(".time_critical.gaunt")))
#else
#define GT_HOT
#endif

// The image, from NGAUNT_IMG.
#define GT_PROG         0x000000                        // The 68010's 512K, words as the CPU has them.
#define GT_SOUND        0x080000                        // The 6502's 64K, 4000-FFFF.
#define GT_ALPHA        0x090000                        // 1024 characters: a row, 2 bits a pixel, the first lowest.
#define GT_TILES        0x094000                        // 8192 tiles: a row, 4 bits a pixel, the first lowest.
#define GT_TEMP         0x0D4000                        // While it is made: the files.
#define GT_LINE         456                             // 68010 cycles in a line (the 6502: a quarter).

// ---------------------------------------------------------------------------
// The set. This is in flash and uses no variables.
// ---------------------------------------------------------------------------
static const struct { const char *name; uint32_t crc; uint32_t size; } gtSet[] =
{
    { "136037-1307.9a", 0x46fe8743, 0x8000 }, { "136037-1308.9b", 0x276e15c4, 0x8000 },     // 0, 1
    { "136037-205.10a", 0x6d99ed51, 0x4000 }, { "136037-206.10b", 0x545ead91, 0x4000 },     // 2, 3
    { "136037-1409.7a", 0x6fb8419c, 0x8000 }, { "136037-1410.7b", 0x931bd2a0, 0x8000 },     // 4, 5
    { "136037-120.16r", 0x6ee7f3cc, 0x4000 }, { "136037-119.16s", 0xfa19861f, 0x8000 },     // 6, 7
    { "136037-104.6p",  0x6c276a1d, 0x4000 },                                               // 8
    { "136037-111.1a",  0x91700f33, 0x8000 }, { "136037-112.1b",  0x869330be, 0x8000 },     // 9-16
    { "136037-113.1l",  0xd497d0a8, 0x8000 }, { "136037-114.1mn", 0x29ef9882, 0x8000 },
    { "136037-115.2a",  0x9510b898, 0x8000 }, { "136037-116.2b",  0x11e0ac5b, 0x8000 },
    { "136037-117.2l",  0x29a5db41, 0x8000 }, { "136037-118.2mn", 0x8bf3b263, 0x8000 },
};
#define GT_FILES        (sizeof(gtSet) / sizeof(gtSet[0]))

static void gtBytes(uint8_t *prog, const uint8_t *from, uint32_t at, uint32_t n)     // Every other byte, from at.
{
    for (uint32_t i = 0; i < n; i++)
    {
        uint32_t a = at + i * 2;
        uint16_t *w = (uint16_t *)(void *)(prog + (a & ~1u));
        *w = (uint16_t)((a & 1) ? ((*w & 0xFF00) | from[i]) : ((*w & 0x00FF) | (from[i] << 8)));
    }
}

const char *NabuGaunt_Load(const uint8_t *zip, uint32_t size, uint8_t *out)
{
    const char *missing = NULL;
    unsigned    found = 0;
    uint8_t    *tmp = out + GT_TEMP, *prog = out + GT_PROG;

    memset(out, 0, GT_TEMP);
    for (unsigned i = 0; i < GT_FILES; i++)
    {
        uint8_t *to = i >= 9 ? tmp + (i - 9) * 0x8000 : tmp + 0x40000;
        bool     ok = zipRead(zip, size, gtSet[i].name, gtSet[i].crc, to, gtSet[i].size);
        if (!ok && i == 8 && zipRead(zip, size, gtSet[i].name, 0x9e2a5b59, to, 0x2000))
        {
            memset(to + 0x2000, 0, 0x2000);             // A 2764: what MAME has as the second half.
            ok = true;
        }
        if (!ok)
        {
            if (missing == NULL)
                missing = gtSet[i].name;
            continue;
        }
        found++;
        switch (i)
        {
            case 0: case 1: case 4: case 5:             // ROM_LOAD16_BYTE, 16K, then ROM_CONTINUE below it.
            {
                uint32_t at = (i >= 4 ? 0x40000 : 0) | (i & 1);
                gtBytes(prog, to, at + 0x8000, 0x4000);
                gtBytes(prog, to + 0x4000, at, 0x4000);
                break;
            }
            case 2: case 3:
                gtBytes(prog, to, 0x38000 | (i & 1), 0x4000);
                break;
            case 6:
                memcpy(out + GT_SOUND + 0x4000, to, 0x4000);
                break;
            case 7:
                memcpy(out + GT_SOUND + 0x8000, to, 0x8000);
                break;
            case 8:                                     // anlayout: planes 0 and 4, the pixels 0-3 and 8-11 of 16 bits a row.
            {
                uint16_t *a = (uint16_t *)(void *)(out + GT_ALPHA);
                for (int t = 0; t < 1024; t++)
                    for (int r = 0; r < 8; r++)
                    {
                        uint16_t row = 0;
                        for (int x = 0; x < 8; x++)
                        {
                            uint8_t b = to[t * 16 + r * 2 + (x >> 2)];
                            int     p = (((b >> (7 - (x & 3))) & 1) << 1) | ((b >> (3 - (x & 3))) & 1);
                            row |= (uint16_t)(p << (x * 2));
                        }
                        a[t * 8 + r] = row;
                    }
                break;
            }
            default:
                break;
        }
    }
    if (missing == NULL)                                // gfx_8x8x4_planar of the four quarters, the last the highest bit; inverted.
    {
        uint32_t *t = (uint32_t *)(void *)(out + GT_TILES);
        for (int n = 0; n < 8192; n++)
            for (int r = 0; r < 8; r++)
            {
                uint32_t row = 0;
                for (int q = 0; q < 4; q++)
                {
                    uint8_t b = (uint8_t)~tmp[q * 0x10000 + n * 8 + r];
                    for (int x = 0; x < 8; x++)
                        row |= (uint32_t)((b >> (7 - x)) & 1) << (x * 4 + q);
                }
                t[n * 8 + r] = row;
            }
    }
    return found == 0 ? "" : missing;
}

// ---------------------------------------------------------------------------
// The board
// ---------------------------------------------------------------------------
static bool       gtOn, gtNarrow, gtKey;
static const uint16_t *gtProg;
static const uint8_t  *gtSnd;
static const uint16_t *gtAlpha;
static const uint32_t *gtTiles;

static uint16_t   gtRam[0x1000];                        // 800000-801FFF
static uint16_t   gtVid[0x3000];                        // 900000-905FFF: the playfield, the objects, spare, the characters.
static uint16_t   gtPal[0x400];                         // 910000-9107FF
static uint16_t   gtXScroll;
static uint8_t    gtEep[0x200];
static bool       gtEepOpen, gtPalNew;
static uint8_t    gtOut;                                // The 68010's LS259.
static uint8_t    gtSndLatch, gtMainLatch;
static bool       gtSndFull, gtMainFull, gtVblank;
static uint16_t   gtIn[4];
static uint8_t    gtCoin, gtCoinHeld[2];
static int        gtCoinFrames[2];
uint8_t           s6Ram[0x1000];
static uint8_t    gtCtl;                                // The 6502's LS259: q0 YM reset, q1 /WS, q2 /RS, q3 squeak.
static uint8_t    gtTmsLatch, gtMixer;
static bool       gtTmsPending;
static int        gtTmsWait;                            // Slices that /READY is high after a write.
static int32_t    gt6Until;
static int        gt6Lines;
static uint32_t   gtFrames, gtSpFrac;
static int32_t    gtSpOwed;                             // The 5220C's samples to make, by its own time (< 0: ahead).
static bool       gtSpLevel;                            // Speech has channel C (its tone and noise off).
static uint8_t    gtYm[256], gtYmAddr, gtYmKey[8];
static uint8_t    gtPokey[16];
static uint16_t   gtRng = 1;
#ifdef GT_DEBUG
static uint32_t   gtDbg[8];                             // Sound latch writes, its reads, YM writes, IRQ acks, main latch writes.
#define GT_DBG(i)       (gtDbg[i]++)
#else
#define GT_DBG(i)       ((void)0)
#endif
#define GT_YSCROLL      gtVid[0x2FB7]                   // 905F6E
#define GT_SLIP         (&gtVid[0x2FC0])                // 905F80

// The 6502.
#define S6_HOT              GT_HOT
#define TMS_HOT             GT_HOT
static uint8_t GT_HOT gtS6Read(uint16_t a);
static void GT_HOT gtS6Write(uint16_t a, uint8_t v);
#define S6_RD(a)            gtS6Read(a)
#define S6_WR(a, v)         gtS6Write(a, v)
#include "m6502.inl"
#include "tms5220.inl"

// The slapstic, 137412-104 (slapstic.cpp: its 103-110 kind), sees every address the 68010 reads and writes.
enum { SL_IDLE, SL_ACTIVE, SL_ALT_VALID, SL_ALT_SELECT, SL_ALT_COMMIT, SL_BIT_LOAD, SL_BIT_ODD, SL_BIT_EVEN };
static uint8_t    slState, slBank, slLoaded;
#define SL_RM           0xFFD78000u                     // ~(0x7FFF | 0x280000)
#define SL_IN(m, v)     ((a & (SL_RM | ((m) << 1))) == (0x38000u | ((v) << 1)))
#define SL_ANY(m, v)    ((a & ((m) << 1)) == ((v) << 1))
#define SL_RESET        ((a & (SL_RM | 0x7FFEu)) == 0x38000u)
#define SL_BANK(b)      ((a & (SL_RM | 0x7FFEu)) == (0x38000u | ((b) << 1)))

static void GT_HOT slTest(uint32_t a)
{
    switch (slState)
    {
        case SL_IDLE:
            if (SL_RESET)
                slState = SL_ACTIVE;
            break;
        case SL_ACTIVE:
            if (SL_BANK(0x20))      { slBank = 0; slState = SL_IDLE; }
            else if (SL_BANK(0x28)) { slBank = 1; slState = SL_IDLE; }
            else if (SL_BANK(0x30)) { slBank = 2; slState = SL_IDLE; }
            else if (SL_BANK(0x38)) { slBank = 3; slState = SL_IDLE; }
            else if (SL_ANY(0x7F, 0x69))      slState = SL_ALT_VALID;
            else if (SL_IN(0x3FF0, 0x3D90))   slState = SL_BIT_LOAD;
            break;
        case SL_ALT_VALID:
            slState = SL_RESET ? SL_ACTIVE : SL_IN(0x3FFF, 0x3735) ? SL_ALT_SELECT : SL_ACTIVE;
            break;
        case SL_ALT_SELECT:
            if (SL_RESET)
                slState = SL_ACTIVE;
            else if (SL_IN(0x3FFC, 0x3764))
            {
                slLoaded = (uint8_t)((a >> 1) & 3);
                slState  = SL_ALT_COMMIT;
            }
            else
                slState = SL_ACTIVE;
            break;
        case SL_ALT_COMMIT:
            if (SL_RESET)
                slState = SL_ACTIVE;
            else if (SL_IN(0x3FE7, 0x0020))
            {
                slBank  = slLoaded;
                slState = SL_IDLE;
            }
            break;
        case SL_BIT_LOAD:
            if (SL_RESET)
                slState = SL_ACTIVE;
            else if (SL_IN(0x3FE7, 0x0020))
            {
                slLoaded = slBank;
                slState  = SL_BIT_ODD;
            }
            break;
        default:                                        // SL_BIT_ODD, SL_BIT_EVEN
        {
            bool    odd = slState == SL_BIT_ODD;
            uint8_t next = odd ? SL_BIT_EVEN : SL_BIT_ODD;
            if (SL_RESET)
                slState = SL_ACTIVE;
            else if (odd ? SL_IN(0x3FF3, 0x3D90) : SL_IN(0x3FF3, 0x3D93)) { slLoaded &= (uint8_t)~1; slState = next; }  // clear 0
            else if (odd ? SL_IN(0x3FF3, 0x3D91) : SL_IN(0x3FF3, 0x3D92)) { slLoaded |= 1;           slState = next; }  // set 0
            else if (odd ? SL_IN(0x3FF3, 0x3D92) : SL_IN(0x3FF3, 0x3D91)) { slLoaded &= (uint8_t)~2; slState = next; }  // clear 1
            else if (odd ? SL_IN(0x3FF3, 0x3D93) : SL_IN(0x3FF3, 0x3D90)) { slLoaded |= 2;           slState = next; }  // set 1
            else if (SL_IN(0x3FF8, 0x3DA0))
            {
                slBank  = slLoaded;
                slState = SL_IDLE;
            }
            break;
        }
    }
}

static inline void GT_HOT slTap(uint32_t a)
{
    if (slState != SL_IDLE || (a & 0xD7FFFE) == 0x38000)
        slTest(a);
}

static void GT_HOT gtSoundReset(bool run)
{
    if (!run)
    {
        s6Reset      = true;
        gtCtl        = 0;                               // Cleared: the YM, and the TMS (both /WS and /RS low).
        gtMainFull   = false;
        gtMixer      = 0;
        gtTmsPending = false;
        tmsReset();
    }
    else if (s6Reset)
    {
        s6Reset = false;
        s6ResetCpu();
    }
}

static void gtIrqs(void);
static uint32_t GT_HOT gtRead16(uint32_t a);
static uint32_t GT_HOT gtFetch16(uint32_t a);
static uint32_t GT_HOT gtRead8(uint32_t a);
static void GT_HOT gtWrite(uint32_t a, uint32_t v, uint16_t mask);
#define M68K_READ8(a)       gtRead8(a)
#define M68K_READ16(a)      gtRead16(a)
#define M68K_FETCH16(a)     gtFetch16(a)
#define M68K_WRITE8(a, v)   gtWrite((a) & ~1u, (a) & 1 ? (v) : (v) << 8, (a) & 1 ? 0x00FF : 0xFF00)
#define M68K_WRITE16(a, v)  gtWrite(a, v, 0xFFFF)
// The handlers its programs use (gauntlet/m68k_hot.txt) in RAM, the rest in flash.
#if defined(__arm__)
#define M68K_HOT(name)      __attribute__((section(".time_critical.gaunt68"))) name
#else
#define M68K_HOT(name)      name
#endif
#define M68K_OP(name)       __attribute__((noinline)) name
#include "m68k.inl"

// The 68010's reads: a is 24 bits.
static uint32_t GT_HOT gtRead16(uint32_t a)
{
    uint32_t v = 0xFFFF;

    if (a < 0x800000)
    {
        a &= 0x7FFFF;
        v = (a & 0x78000) == 0x38000 ? gtProg[(0x38000 + slBank * 0x2000 + (a & 0x1FFE)) >> 1] : gtProg[a >> 1];
    }
    else
    {
        uint32_t m = a & ~0x200000u;
        if ((m & 0xF00000) == 0x800000)
        {
            uint32_t r = m & 0x3FFF;
            if (r < 0x2000)
                v = gtRam[r >> 1];
            else if (r < 0x3000)
                v = 0xFF00 | gtEep[(r >> 1) & 0x1FF];
            else if ((r & 0x100) == 0)
            {
                switch (r & 0x0F)
                {
                    case 0x0: case 0x1: v = gtIn[0]; break;
                    case 0x2: case 0x3: v = gtIn[1]; break;
                    case 0x4: case 0x5: v = gtIn[2]; break;
                    case 0x6: case 0x7: v = gtIn[3]; break;
                    case 0x8: case 0x9:
                        v = 0x08 | (gtMainFull ? 0x10 : 0) | (gtSndFull ? 0x20 : 0) | (gtVblank ? 0 : 0x40);
                        break;
                    case 0xE: case 0xF:
                        v = 0xFF00 | gtMainLatch;
#ifdef GT_DEBUG
                        if (getenv("YMLOG"))
                            printf("f%u MLREAD %02X 68pc %06X\n", (unsigned)gtFrames, gtMainLatch, M68.ppc);
#endif
                        gtMainFull = false;
                        gtIrqs();
                        break;
                    default: break;
                }
            }
        }
        else if ((m & 0xF00000) == 0x900000)
        {
            uint32_t s = (m >> 16) & 3, r = m & 0x7FFF;
            if (s == 0 && r < 0x6000)
                v = gtVid[r >> 1];
            else if (s == 1)
                v = gtPal[(m & 0x7FF) >> 1];
        }
    }
    slTap(a);
    return v;
}

static uint32_t GT_HOT gtFetch16(uint32_t a)
{
    if (a < 0x800000 && (a & 0x78000) != 0x38000 && slState == SL_IDLE)
        return gtProg[(a & 0x7FFFF) >> 1];
    return gtRead16(a);
}

static uint32_t GT_HOT gtRead8(uint32_t a)
{
    uint32_t v = gtRead16(a & ~1u);
    slTap(a);                                           // (the second: as an odd byte, which the slapstic does not tell apart)
    return (a & 1) ? (v & 0xFF) : (v >> 8);
}

// Writes. mask: the bytes, 0xFF00 the even.
static void GT_HOT gtWrite(uint32_t a, uint32_t v, uint16_t mask)
{
    if (a >= 0x800000)
    {
        uint32_t m = a & ~0x200000u;
        if ((m & 0xF00000) == 0x800000)
        {
            uint32_t r = m & 0x3FFF;
            if (r < 0x2000)
                gtRam[r >> 1] = (uint16_t)((gtRam[r >> 1] & ~mask) | (v & mask));
            else if (r < 0x3000)
            {
                if ((mask & 0xFF) && gtEepOpen)
                {
                    gtEep[(r >> 1) & 0x1FF] = (uint8_t)v;
                    gtEepOpen = false;
                }
            }
            else if (r & 0x100)
            {
                switch (r & 0x70)
                {
                    case 0x20:                          // The LS259: data bit 0.
#ifdef GT_DEBUG
                        printf("f%u LS259 %06X %04X mask %04X\n", (unsigned)gtFrames, (unsigned)a, (unsigned)v, mask);
#endif
                        if (mask & 0xFF)
                        {
                            int bit = (r >> 1) & 7;
                            uint8_t old = gtOut;
                            gtOut = (uint8_t)((gtOut & ~(1 << bit)) | ((v & 1) << bit));
                            if (bit == 7 && old != gtOut)       // As MAME's LS259: on a change.
                            {
                                gtSoundReset(v & 1);
                                gtIrqs();
                            }
                        }
                        break;
                    case 0x40:                          // VBLANK's interrupt is seen.
                        m68k_set_irq(4, false);
                        break;
                    case 0x50:
                        gtEepOpen = true;
                        break;
                    case 0x70:
                        if (mask & 0xFF)
                        {
                            gtSndLatch = (uint8_t)v;
                            gtSndFull  = true;
                            GT_DBG(0);
#ifdef GT_DEBUG
                            if (getenv("YMLOG"))
                                printf("f%u SL %04X\n", (unsigned)gtFrames, (unsigned)(v & 0xFFFF));
#endif
                            s6SetNmi(true);
                        }
                        break;
                    default:                            // The watchdog.
                        break;
                }
            }
        }
        else if ((m & 0xF00000) == 0x900000)
        {
            uint32_t s = (m >> 16) & 3, r = m & 0x7FFF;
            if (s == 0 && r < 0x6000)
                gtVid[r >> 1] = (uint16_t)((gtVid[r >> 1] & ~mask) | (v & mask));
            else if (s == 1)
            {
                uint16_t *p = &gtPal[(m & 0x7FF) >> 1];
                *p = (uint16_t)((*p & ~mask) | (v & mask));
                gtPalNew = true;
            }
            else if (s == 3)
                gtXScroll = (uint16_t)((gtXScroll & ~mask) | (v & mask));
        }
    }
    slTap(a);
}


static void GT_HOT gtIrqs(void)
{
    m68k_set_irq(6, gtMainFull);
}

static void GT_HOT gtTmsTry(void)
{
    if (gtTmsPending && tmsWrite(gtTmsLatch))
    {
        gtTmsPending = false;
        gtTmsWait    = 0;
    }
}

static uint8_t GT_HOT gtS6Read(uint16_t a)
{
    if (a >= 0x4000)
        return gtSnd[a];
    if ((a & 0x1000) == 0)
        return s6Ram[a & 0x0FFF];
    if ((a & 0x0800) == 0)
    {
        switch (a & 0x30)
        {
            case 0x00:
                return 0xFF;
            case 0x10:
                GT_DBG(1);
                gtSndFull = false;
                s6SetNmi(false);
                return gtSndLatch;
            case 0x20:
                return (uint8_t)~gtCoin;
            default:                                    // 1030
            {
                uint8_t v = 0x30;
                if (gtSndFull) v ^= 0x80;
                if (gtMainFull) v ^= 0x40;
                gtTmsTry();
                if (!gtTmsPending && gtTmsWait == 0) v ^= 0x20;   // /READY is low.
                return v;
            }
        }
    }
    switch (a & 0x30)
    {
        case 0x00:                                      // The POKEY.
            if ((a & 0x0F) == 0x0A)
            {
                gtRng = (uint16_t)((gtRng >> 1) ^ (-(gtRng & 1) & 0xB400u));
                return (uint8_t)gtRng;
            }
            return (a & 0x0F) >= 0x0E ? 0xFF : 0x00;
        case 0x10:                                      // The YM2151: never busy.
            return 0x00;
        case 0x30:
            s6Irq = false;
            return 0xFF;
        default:
            return 0xFF;
    }
}

static void GT_HOT gtS6Write(uint16_t a, uint8_t v)
{
    if (a >= 0x4000)
        return;
    if ((a & 0x1000) == 0)
    {
        s6Ram[a & 0x0FFF] = v;
        return;
    }
    if ((a & 0x0800) == 0)
    {
        switch (a & 0x30)
        {
            case 0x00:
                GT_DBG(4);
#ifdef GT_DEBUG
                if (getenv("YMLOG"))
                    printf("f%u ML %02X pc %04X line %d 68pc %06X mask %X\n", (unsigned)gtFrames, v, s6PC, picY, M68.pc, M68.int_mask >> 8);
#endif
                gtMainLatch = v;
                gtMainFull  = true;
                gtIrqs();
                break;
            case 0x20:
                gtMixer = v;
                break;
            case 0x30:                                  // The LS259: data bit 7.
            {
                if (s6Reset)
                    break;
                int     bit = a & 7;
                uint8_t old = gtCtl;
                gtCtl = (uint8_t)((gtCtl & ~(1 << bit)) | (((v >> 7) & 1) << bit));
                if ((old & 2) && !(gtCtl & 2) && (gtCtl & 4))   // /WS falls: the latch is written.
                {
                    gtTmsPending = true;
                    gtTmsTry();
                }
                if ((old & 6) != 0 && (gtCtl & 6) == 0)          // Both low: the 5220C is reset.
                {
                    tmsReset();
                    gtTmsPending = false;
                }
                if (!(gtCtl & 1))
                    memset(gtYmKey, 0, sizeof(gtYmKey));
                break;
            }
            default:
                break;
        }
        return;
    }
    switch (a & 0x30)
    {
        case 0x00:
            gtPokey[a & 0x0F] = v;
            break;
        case 0x10:
            if ((a & 1) == 0)
                gtYmAddr = v;
            else
            {
                GT_DBG(2);
#ifdef GT_DEBUG
                if (getenv("YMLOG") && (gtYmAddr != 8 || v > 7))
                    printf("f%u YM %02X=%02X\n", (unsigned)gtFrames, gtYmAddr, v);
#endif
                gtYm[gtYmAddr] = v;
                if (gtYmAddr == 0x08)                   // Key on: the voice, its slots M1 C1 M2 C2 as M1 M2 C1 C2.
                    gtYmKey[v & 7] = (uint8_t)(((v >> 3) & 1) | ((v >> 4) & 2) | ((v >> 2) & 4) | ((v >> 3) & 8));
            }
            break;
        case 0x20:
#ifdef GT_DEBUG
            if (getenv("YMLOG"))
                printf("f%u TMS %02X\n", (unsigned)gtFrames, v);
#endif
            gtTmsLatch = v;
            break;
        default:                                        // 1830
            GT_DBG(3);
            s6Irq = false;
            break;
    }
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
// A voice of the YM2151: the level and the envelope of its carriers, roughly. dB << 4.
static int        gtEnv[8], gtEnvStage[8];              // Stage: 0 off, 1 decay, 2 sustain, 3 release.
static uint8_t    gtKeyWas[8];

static int gtRateDb(int rate, int kc)                   // dB << 4 a frame that a rate (0-31) goes down.
{
    if (rate == 0)
        return 0;
    int r = rate * 2 + ((kc >> 3) & 3);                 // KS of 1, roughly.
    if (r > 60) r = 60;                                 // Rates past 60 are the fastest, all of them.
    if (r < 20) r = 20;
    // 96 dB in 2^((60 - r) / 4) * 6.6 ms, about.
    int ms10 = 66 << ((60 - r) >> 2);
    int d    = (int)((96 * 16 * 167L) / ms10);
    return d < 1 ? 1 : d;
}

typedef struct { uint32_t hz; int level; bool noise; } t_GtVoice;

static int gtYmVoices(t_GtVoice *v)
{
    static const uint8_t carriers[8] = { 8, 8, 8, 8, 12, 14, 14, 15 };     // M1 M2 C1 C2, bits 0-3.
    static const uint8_t note[16] = { 0, 1, 2, 2, 3, 4, 5, 5, 6, 7, 8, 8, 9, 10, 11, 11 };
    int n = 0;

    if (!(gtCtl & 1))
        return 0;
    for (int ch = 0; ch < 8; ch++)
    {
        uint8_t kc = gtYm[0x28 + ch], kf = gtYm[0x30 + ch], con = gtYm[0x20 + ch] & 7, keys = gtYmKey[ch];
        bool    on = (keys & carriers[con]) != 0;
        int     att = 127, mul = 1;

        for (int s = 0; s < 4; s++)
        {
            if (!(carriers[con] & (1 << s)))
                continue;
            int tl = gtYm[0x60 + ch + 8 * s] & 0x7F;
            if (tl < att)
            {
                att = tl;
                mul = gtYm[0x40 + ch + 8 * s] & 0x0F;
            }
        }
        int slot = 0;                                   // The envelope of the first carrier.
        while (!(carriers[con] & (1 << slot)))
            slot++;
        int r = ch + 8 * slot;
        if (on && !gtKeyWas[ch])
        {
            gtEnv[ch] = 0;
            gtEnvStage[ch] = 1;
        }
        else if (!on && gtKeyWas[ch])
            gtEnvStage[ch] = 3;
        gtKeyWas[ch] = on;
        int d1l = ((gtYm[0xE0 + r] >> 4) & 15) * 3 * 16;
        if (d1l == 15 * 3 * 16)
            d1l = 96 * 16;
        switch (gtEnvStage[ch])
        {
            case 1:
                gtEnv[ch] += gtRateDb(gtYm[0xA0 + r] & 0x1F, kc);
                if (gtEnv[ch] >= d1l)
                {
                    gtEnv[ch] = d1l;
                    gtEnvStage[ch] = 2;
                }
                break;
            case 2:
                gtEnv[ch] += gtRateDb(gtYm[0xC0 + r] & 0x1F, kc);
                break;
            case 3:
                gtEnv[ch] += gtRateDb(((gtYm[0xE0 + r] & 0x0F) << 1) | 1, kc);
                break;
            default:
                gtEnv[ch] = 96 * 16;
                break;
        }
        if (gtEnv[ch] > 96 * 16)
        {
            gtEnv[ch] = 96 * 16;
            gtEnvStage[ch] = 0;
        }
        int db16 = att * 12 + gtEnv[ch];                // TL: 0.75 dB a step.
        int gain = gtMixer & 7;
        if (gain == 0)
            continue;
        db16 += (7 - gain) * 16;
        int level = 15 - db16 / 48;                     // The AY: about 3 dB a step.
        if (level <= 0)
            continue;
        int  semi = (kc >> 4) * 12 + note[kc & 15];
        // A4, 440 Hz, is octave 4's note 10: semitone 56, with the 3.58 MHz clock.
        long cents = (long)(semi - 56) * 100 + ((kf >> 2) * 100 >> 6);
        uint32_t hz = 440;
        long     c  = cents;
        uint32_t f  = 440 << 8;
        while (c >= 1200) { f <<= 1; c -= 1200; }
        while (c < 0)     { f >>= 1; c += 1200; }
        // 2^(c/1200), from a table of semitones.
        static const uint16_t semis[13] = { 256, 271, 287, 304, 323, 342, 362, 384, 406, 431, 456, 483, 512 };
        f = (uint32_t)((uint64_t)f * (semis[c / 100] + (semis[c / 100 + 1] - semis[c / 100]) * (c % 100) / 100) >> 8);
        hz = f >> 8;
        hz = mul == 0 ? hz / 2 : hz * (uint32_t)mul;
        bool noise = ch == 7 && (gtYm[0x0F] & 0x80);
        v[n].hz = noise ? 2000 + (gtYm[0x0F] & 0x1F) * 1000 : hz;
        v[n].level = level;
        v[n].noise = noise;
        n++;
    }
    return n;
}

static int gtPokeyVoices(t_GtVoice *v)
{
    uint8_t ctl = gtPokey[8];
    int     n = 0, gain = (gtMixer >> 3) & 3;

    if (gain == 0)
        return 0;
    for (int ch = 0; ch < 4; ch++)
    {
        uint8_t c = gtPokey[ch * 2 + 1];
        int     vol = c & 0x0F;
        if (vol == 0 || (c & 0x10))
            continue;
        if ((ch == 0 && (ctl & 0x10)) || (ch == 2 && (ctl & 0x08)))
            continue;                                   // The low half of a pair.
        uint32_t div, clk = (ctl & 1) ? 15700 : 63921;
        if ((ch == 0 && (ctl & 0x40)) || (ch == 2 && (ctl & 0x20)))
        {
            clk = 1789773;
            div = gtPokey[ch * 2] + 4u;
        }
        else
            div = gtPokey[ch * 2] + 1u;
        if ((ch == 1 && (ctl & 0x10)) || (ch == 3 && (ctl & 0x08)))
        {
            div = (uint32_t)gtPokey[ch * 2] * 256u + gtPokey[ch * 2 - 2];
            div += ((ch == 1 && (ctl & 0x40)) || (ch == 3 && (ctl & 0x20))) ? 7 : 1;
            if ((ch == 1 && (ctl & 0x40)) || (ch == 3 && (ctl & 0x20)))
                clk = 1789773;
        }
        v[n].hz    = clk / (2 * div);
        v[n].level = vol - (3 - gain) * 2;
        v[n].noise = (c & 0x20) == 0;
        if (v[n].level > 0)
            n++;
    }
    return n;
}

// Once a frame.
static GT_HOT void gtSound(t_Z80CPU *cpu)
{
    t_GtVoice v[12];
    int       n = gtYmVoices(v);
    uint8_t   vol[3] = { 0, 0, 0 }, mixer = 0x3F;
    int       used = 0;
    bool      noiseSet = false;

    n += gtPokeyVoices(v + n);
    int chans = gtSpLevel ? 2 : 3;                      // Channel C is the speech's while it talks.
    for (int k = 0; k < chans; k++)
    {
        int best = -1;
        for (int i = 0; i < n; i++)
            if (v[i].level > 0 && (best < 0 || v[i].level > v[best].level))
                best = i;
        if (best < 0)
            break;
        if (v[best].noise)
        {
            if (!noiseSet)
            {
                uint32_t p = v[best].hz > 0 ? 111861 / v[best].hz : 31;
                NabuConsole_Psg(cpu, 6, (uint8_t)(p < 1 ? 1 : p > 31 ? 31 : p));
                noiseSet = true;
            }
            mixer &= (uint8_t)~(8 << k);
        }
        else
        {
            uint32_t p = v[best].hz > 27 ? 111861 / v[best].hz : 4095;
            if (p == 0) p = 1;
            if (p > 4095) p = 4095;
            NabuConsole_Psg(cpu, (uint8_t)(k * 2), (uint8_t)p);
            NabuConsole_Psg(cpu, (uint8_t)(k * 2 + 1), (uint8_t)(p >> 8));
            mixer &= (uint8_t)~(1 << k);
        }
        vol[k] = (uint8_t)(v[best].level > 15 ? 15 : v[best].level);
        v[best].level = 0;
        used++;
    }
    NabuConsole_Psg(cpu, 7, mixer);
    for (int k = 0; k < chans; k++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + k), vol[k]);
}

#ifdef NAPP_PLUGIN
// The samples are made with the lines, and those come in bursts on the board: none while a picture is made and sent,
// then many at once. So they wait in a queue, and a timer plays them (as intv.nap's Intellivoice).
#define GT_SP_RING      2048                            // 206 ms at the faster rate.
#define GT_SP_AHEAD     384                             // 39 ms, more than two frames, before the first.
static uint8_t           gtSpRing[GT_SP_RING];
static volatile uint32_t gtSpIn, gtSpOut;
static volatile bool     gtSpGo, gtSpEnd, gtSpDry;
static uint32_t          gtSpSkip, gtSpGaps, gtSpMade, gtSpHz, gtSpHeld;
static int               gtSpTimer = -1;
static uint64_t          gtSpT0;

static GT_HOT void gtSpTick(void *ctx)                  // In the timer's interrupt.
{
    (void)ctx;
    if (!gtSpGo)
        return;
    uint32_t at = gtSpOut;
    if (at == gtSpIn)
    {
        gtSpDry = true;                                 // The level stays; some ahead again first.
        gtSpGo  = false;
        return;
    }
    uint8_t  v    = gtSpRing[at % GT_SP_RING];
    uint32_t left = gtSpIn - at;
    uint32_t each = gtSpEnd || left >= GT_SP_AHEAD / 2 ? 0 : 16;   // Little left: a sample in 16 lasts twice as long.
    if (each != 0 && ++gtSpSkip >= each)
        gtSpSkip = 0;
    else
        gtSpOut = at + 1;
    napp->out(NABU_IO_PSG_ADDR, 10);                    // (An interrupt's register is its own: NabuNative.c.)
    napp->out(NABU_IO_PSG_DATA, v);
}
#endif

// A sample to be heard: now, or (the plugin) in the queue.
static void GT_HOT gtSpPut(t_Z80CPU *cpu, int vol)
{
#ifdef NAPP_PLUGIN
    uint32_t hz = (gtCtl & 8) ? 9943u : 8135u;
    if (gtSpTimer >= 0 && hz != gtSpHz)
    {
        napp->timerStop(gtSpTimer);
        gtSpTimer = -1;
    }
    if (gtSpTimer < 0 && NAPP_HAS(napp, timerStart))
    {
        gtSpTimer = napp->timerStart(hz, gtSpTick, NULL);
        gtSpHz    = hz;
    }
    if (gtSpTimer >= 0)
    {
        if (gtSpDry)
        {
            gtSpDry = false;
            gtSpGaps++;
        }
        gtSpEnd = false;
        uint32_t in = gtSpIn;
        if (in - gtSpOut < GT_SP_RING)
        {
            gtSpRing[in % GT_SP_RING] = (uint8_t)vol;
            gtSpIn = ++in;
        }
        if (!gtSpGo && in - gtSpOut >= GT_SP_AHEAD)
            gtSpGo = true;
        return;
    }
#endif
    NabuConsole_Psg(cpu, 10, (uint8_t)vol);
}

static void GT_HOT gtSpOne(t_Z80CPU *cpu, int32_t s);

// The 5220C's samples, at its rate, as channel C's volume (its tone and noise off). Silent, the tones have it again.
static void GT_HOT gtSpeech(t_Z80CPU *cpu)
{
    gtTmsTry();
    if (!tmsBusy())
    {
        if (gtSpLevel)
        {
#ifdef NAPP_PLUGIN
            if (gtSpTimer >= 0 && gtSpOut != gtSpIn)    // Not all played yet (a short word: not begun).
            {
                gtSpEnd = true;
                gtSpGo  = true;
                return;
            }
            gtSpGo = false;
            gtSpDry = false;
            uint32_t ms = (uint32_t)((napp->micros() - gtSpT0) / 1000);
            if (gtSpTimer >= 0)
            {
                char text[80];
                snprintf(text, sizeof(text), "NabuGaunt: speech %u ms long took %u ms, %u gaps, %u%% held, %u bits short",
                         (unsigned)(gtSpMade * 1000u / gtSpHz), (unsigned)ms, (unsigned)gtSpGaps,
                         (unsigned)(gtSpMade ? (uint64_t)gtSpHeld * 100u / gtSpMade : 0), (unsigned)spStarved);
                napp->log(text);
            }
#endif
            gtSpLevel = false;
            gtSpOwed  = 0;
            NabuConsole_PsgForget(10);
            gtSound(cpu);                               // The tones have channel C again.
        }
        return;
    }
    uint32_t hz = (gtCtl & 8) ? 9943u : 8135u;
    gtSpFrac += hz * 65536u / 15720u;                   // The chip's own time: with the lines, as on the board.
    while (gtSpFrac >= 65536)
    {
        gtSpFrac -= 65536;
        gtSpOwed++;
    }
#if defined(NAPP_PLUGIN) && !defined(NABU_HOST)
    // The sound: by the clock. The emulation may be slower than the arcade board (57% while it talks): then samples
    // that hold the chip's time (tmsHold) between its own, the same voice, slower; the 6502 and the chip keep their
    // board's pace. Faster (after a stop): more of its own at once. Up to 8 a line.
    if (gtSpTimer >= 0 && gtSpLevel)
    {
        uint64_t due = (napp->micros() - gtSpT0) * hz / 1000000u;
        if (due > (uint64_t)gtSpMade + GT_SP_RING / 2)          // Far behind (a long stop): not all of it.
            gtSpMade = (uint32_t)due - GT_SP_RING / 4;
        uint32_t need  = due > gtSpMade ? (uint32_t)(due - gtSpMade) : 0;
        uint32_t ahead = gtSpOwed > 128 ? (uint32_t)gtSpOwed - 128 : 0;
        uint32_t n     = need > ahead ? need : ahead;
        n = n > 8 ? 8 : n;
        for (uint32_t i = 0; i < n; i++)
        {
            if (gtSpOwed > -(int32_t)(hz / 25))         // Up to 40 ms ahead of the 6502: a short slow time is not heard.
            {
                gtSpOwed--;
                gtSpOne(cpu, tmsSample());
            }
            else
            {
                gtSpHeld++;
                gtSpOne(cpu, tmsHold());
            }
        }
        return;
    }
#endif
    while (gtSpOwed > 0)
    {
        gtSpOwed--;
        gtSpOne(cpu, tmsSample());
    }
}

// A sample of the 5220C's.
static void GT_HOT gtSpOne(t_Z80CPU *cpu, int32_t s)
{
    static const uint8_t edge[15] = { 1, 2, 4, 6, 8, 11, 16, 23, 33, 46, 65, 92, 130, 184, 220 };

    gtTmsTry();
    s = ((s * (gtMixer >> 5) / 7) >> 3) + 128;
    s = s < 0 ? 0 : s > 255 ? 255 : s;
    int vol = 1;
    while (vol < 15 && s >= edge[vol])
        vol++;
    if (!gtSpLevel)                                     // It begins: channel C its own, tone and noise off.
    {
        gtSpLevel = true;
        gtSound(cpu);
        NabuConsole_Psg(cpu, 10, (uint8_t)vol);
#ifdef NAPP_PLUGIN
        gtSpIn = gtSpOut = 0;
        gtSpGo = gtSpEnd = gtSpDry = false;
        gtSpGaps = gtSpMade = gtSpHeld = 0;
        spStarved = 0;
        gtSpT0 = napp->micros();
#endif
    }
#ifdef NAPP_PLUGIN
    gtSpMade++;
#endif
    gtSpPut(cpu, vol);
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static uint16_t   gtCol[256];                           // The columns that are shown.
static uint16_t   gtBand[8][336];                       // The objects of a SLIP band: 0 none.
static uint16_t   gtSeen[1024], gtSeenMark;

static void gtWidth(void)
{
    for (int i = 0; i < 256; i++)
        gtCol[i] = (uint16_t)(!gtNarrow ? (i * 21 + 10) / 16 : i < 152 ? 40 + i : 232 + (i - 152));
    if (gtCol[255] > 335)
        gtCol[255] = 335;
}

static void GT_HOT gtPalette(void)
{
    for (int i = 0; i < PIC_COLOURS; i++)
    {
        uint16_t w = gtPal[i];
        int      in = ((w >> 12) & 15) * 17;
        int      r = (in * (((w >> 8) & 15) * 17)) >> 8, g = (in * (((w >> 4) & 15) * 17)) >> 8, b = (in * ((w & 15) * 17)) >> 8;
        picRgb[i] = (uint16_t)(((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
    }
    picRgbNew = true;
}

// The objects of a band, rows y0 to y1 of the screen, to gtBand[y - y0].
static void GT_HOT gtObjects(int band, int y0, int y1)
{
    const uint16_t *mob = &gtVid[0x1000];
    int  ys = (GT_YSCROLL >> 7) & 0x1FF, xs = gtXScroll & 0x1FF;
    int  link = GT_SLIP[band & 63] & 0x3FF;

    for (int y = y0; y <= y1; y++)
        memset(gtBand[y - y0], 0, sizeof(gtBand[0]));
    if (++gtSeenMark == 0)
    {
        memset(gtSeen, 0, sizeof(gtSeen));
        gtSeenMark = 1;
    }
    for (int i = 0; i < 1024 && gtSeen[link] != gtSeenMark; i++)
    {
        uint16_t w0 = mob[link], w1 = mob[link + 0x400], w2 = mob[link + 0x800], w3 = mob[link + 0xC00];
        gtSeen[link] = gtSeenMark;
        link = w3 & 0x3FF;

        int code = (w0 & 0x7FFF) ^ 0x800, color = 0x100 + (w1 & 15) * 16;
        int width = ((w2 >> 3) & 7) + 1, height = (w2 & 7) + 1, hflip = w2 & 0x40;
        int x = (((w1 >> 7) & 0x1FF) - xs) & 0x1FF, y = (-((w2 >> 7) & 0x1FF) - ys - height * 8) & 0x1FF;
        if (x >= 456) x -= 512;
        if (y >= 262) y -= 512;
        int xadv = 8;
        if (hflip)
        {
            x += (width - 1) * 8;
            xadv = -8;
        }
        for (int ty = 0, sy = y; ty < height; ty++, sy += 8)
        {
            if (sy + 7 < y0)
            {
                code += width;
                continue;
            }
            if (sy > y1)
                break;
            for (int tx = 0, sx = x; tx < width; tx++, sx += xadv, code++)
            {
                if (sx <= -8 || sx >= 336)
                    continue;
                const uint32_t *t = &gtTiles[(code & 0x1FFF) * 8];
                for (int r = 0; r < 8; r++)
                {
                    int yy = sy + r;
                    if (yy < y0 || yy > y1)
                        continue;
                    uint32_t row = t[r];
                    uint16_t *to = gtBand[yy - y0];
                    for (int px = 0; px < 8; px++)
                    {
                        int pen = (row >> ((hflip ? 7 - px : px) * 4)) & 15, xx = sx + px;
                        if (pen != 0 && xx >= 0 && xx < 336)
                            to[xx] = (uint16_t)(color + pen);
                    }
                }
            }
        }
    }
}

static void GT_HOT gtPicture(void)
{
    int ys = (GT_YSCROLL >> 7) & 0x1FF, bank = GT_YSCROLL & 3, xs = gtXScroll;
    const uint16_t *pf = gtVid, *alpha = &gtVid[0x2800];

    if (gtPalNew)
    {
        gtPalNew = false;
        gtPalette();
    }
    for (int y = 0; y < 240;)
    {
        int b = (y + ys - 1) & 0x1FF, y0 = y, y1 = y + 7 - (b & 7);
        if (y1 > 239)
            y1 = 239;
        gtObjects(b >> 3, y0, y1);
        for (; y <= y1; y++)
        {
            int             py = (y + ys) & 0x1FF;
            uint16_t       *out = picBuf[y];
            const uint16_t *mo = gtBand[y - y0];
            const uint16_t *arow = &alpha[(y >> 3) * 64];
            for (int i = 0; i < 256; i++)
            {
                int      sx = gtCol[i], px = (sx + xs) & 0x1FF;
                uint16_t d = pf[(px >> 3) * 64 + (py >> 3)];
                int      code = ((bank * 0x1000 + (d & 0xFFF)) ^ 0x800) & 0x1FFF;
                int      cx = (d & 0x8000) ? 7 - (px & 7) : (px & 7);
                uint16_t c = (uint16_t)(0x280 + ((d >> 12) & 7) * 16 + ((gtTiles[code * 8 + (py & 7)] >> (cx * 4)) & 15));
                uint16_t m = mo[sx];
                if (m != 0)
                    c = (m & 15) == 1 ? (uint16_t)(c ^ 0x80) : m;   // Pen 1 is a shadow on the playfield.
                uint16_t a = arow[sx >> 3];
                int      pen = (gtAlpha[(a & 0x3FF) * 8 + (y & 7)] >> ((sx & 7) * 2)) & 3;
                if (pen != 0 || (a & 0x8000))
                    c = (uint16_t)((((a >> 10) & 0x0F) | ((a >> 9) & 0x20)) * 4 + pen);
                out[i] = c;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static GT_HOT void gtPads(void)
{
    for (int p = 0; p < 2; p++)
    {
        uint8_t  pad = NabuConsole_NesPad(p);
        uint16_t v = 0xFFFF;
        if (pad & 0x01) v &= (uint16_t)~0x02;           // A: fire.
        if (pad & 0x02) v &= (uint16_t)~0x01;           // B: magic.
        if (pad & 0x80) v &= (uint16_t)~0x10;
        if (pad & 0x40) v &= (uint16_t)~0x20;
        if (pad & 0x20) v &= (uint16_t)~0x40;
        if (pad & 0x10) v &= (uint16_t)~0x80;
        gtIn[p] = v;
        bool coin = (pad & 0x0C) != 0 || NabuConsole_Digit(p == 0 ? 5 : 6);
        if (coin && !gtCoinHeld[p])
            gtCoinFrames[p] = 4;
        gtCoinHeld[p] = coin;
    }
    gtIn[2] = gtIn[3] = 0xFFFF;
    gtCoin = 0;
    for (int p = 0; p < 2; p++)
        if (gtCoinFrames[p] > 0)
        {
            gtCoinFrames[p]--;
            gtCoin |= (uint8_t)(p == 0 ? 0x08 : 0x04);
        }
    if (NabuConsole_Digit(3) != gtKey)
    {
        gtKey = !gtKey;
        if (gtKey)
        {
            gtNarrow = !gtNarrow;
            gtWidth();
        }
    }
}

// The 68010 runs a line, the 6502 eight at a time: as MAME's long timeslices have them. The 68010 checks that the
// sound board answered a reset with one byte; in shorter ones it sees a burst of its bytes as two, resets it again,
// and the music never starts.
#define GT_LINES6       8

static GT_HOT void gtSlice(void)
{
    m68k_run(GT_LINE);
    if (++gt6Lines < GT_LINES6)
        return;
    gt6Lines  = 0;
    gt6Until += GT_LINES6 * GT_LINE / 4;
    s6Run(gt6Until);
    s6Cyc    -= gt6Until;
    gt6Until  = 0;
    if (gtTmsWait > 0)
        gtTmsWait--;
}

void GT_HOT NabuGaunt_Line(t_Z80CPU *cpu)
{
    if (!gtOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (picY == 0)
    {
        gtVblank = false;
        gtPads();
    }
    if ((picY & 63) == 32 && picY < 256)
        s6Irq = true;
    if (picY == 240)
    {
        static uint8_t talkPics;
        bool due = PIC_DUE();
        // While it talks, a picture in six: the board is slower than the arcade's, and the time a picture takes is
        // the speech's (else it is slowed, or hurried out of step with the 6502).
        if (due && gtSpLevel && ++talkPics % 6 != 0)
            due = false;
        if (due)
            gtPicture();
        gtVblank = true;
        m68k_set_irq(4, true);
        gtFrames++;
        if (due)
        {
            PIC_SHOW(cpu);
            picHeal(cpu);
        }
#ifdef NABU_HOST
        NabuHost_GauntFrame();
#endif
    }
    if (picY == 232)
        gtSound(cpu);
    gtSlice();
    gtSpeech(cpu);
}

#ifndef NABU_HOST
void GT_HOT NabuGaunt_Run(t_Z80CPU *cpu)
{
    NabuGaunt_Line(cpu);
    picPace();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
void NabuGaunt_Start(t_Z80CPU *cpu, const uint8_t *img)
{
    gtProg  = (const uint16_t *)(const void *)(img + GT_PROG);
    gtSnd   = img + GT_SOUND;
    gtAlpha = (const uint16_t *)(const void *)(img + GT_ALPHA);
    gtTiles = (const uint32_t *)(const void *)(img + GT_TILES);
    memset(gtRam, 0, sizeof(gtRam));
    memset(gtVid, 0, sizeof(gtVid));
    memset(gtPal, 0, sizeof(gtPal));
    memset(gtEep, 0xFF, sizeof(gtEep));
    memset(s6Ram, 0, sizeof(s6Ram));
    memset(gtYm, 0, sizeof(gtYm));
    memset(gtYmKey, 0, sizeof(gtYmKey));
    memset(gtPokey, 0, sizeof(gtPokey));
    memset(gtSeen, 0, sizeof(gtSeen));
    gtSeenMark = 0;
    gtXScroll = 0;
    gtEepOpen = false;
    gtOut = 0;
    gtSndFull = gtMainFull = gtVblank = false;
    gtSndLatch = gtMainLatch = 0;
    gtIn[0] = gtIn[1] = gtIn[2] = gtIn[3] = 0xFFFF;
    gtCoin = 0;
    gtCoinHeld[0] = gtCoinHeld[1] = 0;
    gtCoinFrames[0] = gtCoinFrames[1] = 0;
    gtFrames = 0;
    gtSpFrac = gtSpOwed = 0;
    gtSpLevel = false;
    gtTmsWait = 0;
    gt6Until = 0;
    gt6Lines = 0;
    s6Cyc = 0;
    s6Irq = s6Nmi = s6NmiLine = false;
    slState = SL_IDLE;
    slBank = 3;
    slLoaded = 0;
    memset(&M68, 0, sizeof(M68));
    m68k_reset();
    gtSoundReset(false);                                // The LS259 is 0: the 6502 is held.
    gtNarrow = gtKey = false;
    gtWidth();
    gtPalette();
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    picBorder  = 0;
    gtOn       = true;
    f18Restore = true;
}

void NabuGaunt_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    gtOn = false;
}
