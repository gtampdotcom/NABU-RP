// apple2e.c - an Apple IIe for the NABU picoZ80, as a native program (.nap).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
//
// An enhanced Apple IIe (65C02), or an unenhanced one (6502) if that is the ROM there is: 128K (the extended
// 80-column card), the language card, the Disk II in slot 6 with two drives (.dsk .do .po .nib, and those in a
// .zip), a ProDOS hard disk in slot 7 (.hdv, a .2mg in ProDOS order, a .po bigger than a 5.25" disk: hdTrap). Text in 40 and 80 columns (80: F18A or PICO9918), low resolution, high resolution, double high
// resolution, mixed. The graphics are drawn by the firmware's NabuPic.inl on an F18A or PICO9918; on a TMS9918A
// in its Graphics II, two colours in each 8 dots (vtMake). 80 columns need an F18A or PICO9918. The speaker is
// the AY's first voice, at the pitch the clicks have.
//
// In the menu's plugins/ folder it opens the disks its manifest.txt names (.do .po .nib anywhere; .dsk and .zip
// in a folder apple2, appleIIe and the like): the disk chosen is in drive 1. Else it asks for one.
//
// The ROMs are the user's, from the card: in a folder named as this .nap next to it (plugins/apple2e/), in the
// .nap's own folder, or in apple2/ (or appleIIe/) next to it or in the menu's folder:
//   the computer's 16K: AppleIIe.rom, or the last 16K of apple2e.rom / apple2eu.rom (32K);
//   its characters (4K): apple2e-character.rom (or apple2eu-character.rom, 342-0265-a.chr, 342-0133-a.chr);
//   the Disk II's 256 bytes: AppleIIe_DiskII.rom (or disk2-16boot.rom, 341-0027-a.p5).
//
// Keys: the NABU's are the Apple's. The arrows are the arrows, DEL is the left arrow. YES is Open Apple, NO is
// Closed Apple (held). <<< is CONTROL-RESET (with YES held: the computer starts again). >>> is the menu (disks).
// The joystick is the Apple's: the paddles 0 and 1, its button button 0; the second's button is button 1.
// TV/NABU is the menu too (Q there ends it; before the Apple starts, TV/NABU ends it). What is written to a disk goes back to its file (not to one in a .zip: that stays as it was).

#include "napp.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// ---------------------------------------------------------------------------
// What NabuPic.inl and NabuZip.inl need of the firmware, here.
// ---------------------------------------------------------------------------
typedef struct { uint8_t *RAM; } t_A2Psram;
typedef struct { t_A2Psram *_z80PSRAM; } t_A2Vdp;
#define t_Z80CPU                    t_A2Vdp
#undef  NABU_HCCA_BANK
#undef  MEMORY_PAGE_SIZE
#undef  NABU_IO_VDP_DATA
#undef  NABU_IO_VDP_CTRL
#define NABU_HCCA_BANK              0
#define MEMORY_PAGE_SIZE            0
#define NABU_IO_VDP_DATA            0xA0
#define NABU_IO_VDP_CTRL            0xA1
#undef  Z80CPU_writePhysicalIO
#undef  Z80CPU_readPhysicalIO
#define Z80CPU_writePhysicalIO(c, p, v)    napp->out((uint16_t)(p), (uint8_t)(v))
#define Z80CPU_readPhysicalIO(c, p)        napp->in((uint16_t)(p))
#undef  time_us_64
#define time_us_64()                napp->micros()
#undef  tight_loop_contents
#define tight_loop_contents()       ((void)0)
#undef  __func_in_RAM
#define __func_in_RAM(f)            f
#undef  debugf
#define debugf(...)                 ((void)0)
#define phys                        a2Phys
#define physReg                     a2PhysReg
#define physRegKnown                a2PhysRegKnown
#define physPal                     a2PhysPal
#define f18Ctl                      a2F18Ctl
#define f18RegNow                   a2F18RegNow
#define f18Reg                      a2F18Reg
#define f18Put                      a2F18Put
#define f18Colour                   a2F18Colour
#define f18Palette                  a2F18Palette
#define f18Unlock                   a2F18Unlock
#define strncasecmp                 a2Strncasecmp

static uint8_t   phys[0x4000];
static uint8_t   physReg[64];
static bool      physRegKnown[64];
static uint16_t  physPal[64];

static int a2Strncasecmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y || x == 0)
            return x - y;
    }
    return 0;
}

// As NabuF18A.c's.
static void f18Ctl(t_Z80CPU *cpu, uint8_t data)
{
    (void)cpu;
    napp->out(NABU_IO_VDP_CTRL, data);
}

static void f18RegNow(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
    f18Ctl(cpu, data);
    f18Ctl(cpu, 0x80 | r);
    physReg[r & 63]      = data;
    physRegKnown[r & 63] = true;
}

static void f18Reg(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
    if (!physRegKnown[r] || physReg[r] != data)
        f18RegNow(cpu, r, data);
}

static void f18Put(t_Z80CPU *cpu, uint32_t addr, const uint8_t *data, uint32_t len)
{
    uint32_t i = 0;
    while (i < len)
    {
        if (phys[addr + i] == data[i])
        {
            i++;
            continue;
        }
        uint32_t end = i + 1, same = 0;
        for (uint32_t k = end; k < len && same < 4; k++)
        {
            if (phys[addr + k] != data[k])
            {
                end  = k + 1;
                same = 0;
            }
            else
                same++;
        }
        f18Ctl(cpu, (uint8_t)(addr + i));
        f18Ctl(cpu, (uint8_t)(0x40 | ((addr + i) >> 8)));
        for (; i < end; i++)
        {
            napp->out(NABU_IO_VDP_DATA, data[i]);
            phys[addr + i] = data[i];
        }
    }
}

static void f18Colour(t_Z80CPU *cpu, uint8_t first, const uint16_t *rgb, int count)
{
    f18RegNow(cpu, 47, 0xC0 | first);
    for (int i = 0; i < count; i++)
    {
        napp->out(NABU_IO_VDP_DATA, (uint8_t)(rgb[i] >> 8));
        napp->out(NABU_IO_VDP_DATA, (uint8_t)rgb[i]);
        physPal[(first + i) & 63] = rgb[i];
    }
    f18RegNow(cpu, 47, 0);
}

static void f18Palette(t_Z80CPU *cpu, const uint16_t *rgb, int count)
{
    for (int i = 0; i < count; i++)
    {
        if (physPal[i] == rgb[i])
            continue;
        int end = i + 1;
        while (end < count && physPal[end] != rgb[end])
            end++;
        f18Colour(cpu, (uint8_t)i, &rgb[i], end - i);
        i = end;
    }
}

static void f18Unlock(t_Z80CPU *cpu)
{
    f18RegNow(cpu, 57, 0x1C);
    f18RegNow(cpu, 57, 0x1C);
}

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#include "../../src/drivers/NABU/NabuPic.inl"
#include "../../src/drivers/NABU/NabuZip.inl"

// FujiNet: Apple IIe, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    (void)d;
    return n >= 143360 ? NULL : "Not an Apple's disk";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".po") == 0 || strcasecmp(dot, ".do") == 0 || strcasecmp(dot, ".dsk") == 0 ||
                           strcasecmp(dot, ".2mg") == 0 || strcasecmp(dot, ".hdv") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Apple IIe: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "apple2"
#define LB_MAX              0x200000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_RAWKEY           1
// (5 Card Stud splits its lines at 0A, though a FujiNet's own is 0D here now; the other games take either.)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
#define A2_HZ           1020484u                        // Cycles a second.
#define A2_LINE         65                              // Cycles a line,
#define A2_LINES        262                             // lines a frame.
#define A2_FRAME        (A2_LINE * A2_LINES)
#define A2_FRAME_US     16688u

static t_A2Psram a2PsramBox;
static t_A2Vdp   a2Vdp;

static uint8_t   a2Main[0x10000], a2Aux[0x10000];      // D000-DFFF: the language card's bank 2; its bank 1 at C000-CFFF.
static uint8_t  *a2Rom, *a2Chr, *a2DiskRom;            // 16K C000-FFFF, 4K, 256 (NULL: no Disk II).
static bool      a2Cmos;
static uint8_t  *a2Rd[256], *a2Wr[256];                 // Pages; NULL: a2IoRead/a2IoWrite.

static bool      s80Store, sRamRd, sRamWrt, sIntCx, sAltZp, sSlotC3, s80Col, sAltChr;
static bool      sText, sMixed, sPage2, sHires, sDhires, sIntC8, sIouDis;
static bool      lcRead, lcWrite, lcBank2, lcPre;

static uint8_t   a2Key;
static bool      a2Strobe;
static uint64_t  a2KeyUntil;                            // Cycles: a key is down until then.
static uint8_t   a2Held;                                // Arrows held (their release is known).
static bool      a2Caps;                                // CAPS LOCK down, as most software wants.
static bool      a2Green;                               // A green screen monitor (its menu's G, kept in the .cfg).
static bool      a2Btn[3];
static uint8_t   a2Pdl[4] = { 127, 127, 127, 127 };
static uint64_t  a2PdlAt;
static uint64_t  a2Cyc;                                 // Cycles since it started.

// ---------------------------------------------------------------------------
// The Disk II
// ---------------------------------------------------------------------------
#define DK_TRACKS       35
#define DK_NIB          6656                            // A .nib's track.
#define DK_DSK          143360
enum { DK_NONE = 0, DK_DO, DK_PO, DK_NIB_KIND };

typedef struct
{
    int      kind;
    uint8_t *image;                                     // The file's bytes (PSRAM).
    char     path[NAPP_PATH_LEN];
    char     name[NAPP_ENT_NAME];
    bool     zipped;                                    // Not written back.
    uint8_t  trk[DK_NIB];
    int      len, pos, track, half;
    bool     dirty;
} t_A2Drive;

static t_A2Drive a2Drv[2];
static int       dkSel, dkPhases;
static bool      dkMotor, dkQ6, dkQ7, dkShifting;
static uint8_t   dkLatch;
static uint64_t  dkOffAt;                               // Cycles: when the motor was turned off (it runs on for a second).
static uint32_t  dkRand = 1;

static const uint8_t dkWrite[64] = {
    0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
    0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
    0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
    0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF
};
static uint8_t dkRead[256];                             // 0xFF: not one.
static const uint8_t dkDos[16] = { 0, 7, 14, 6, 13, 5, 12, 4, 11, 3, 10, 2, 9, 1, 8, 15 };    // A physical sector's.
static const uint8_t dkPro[16] = { 0, 8, 1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15 };

static uint32_t dkSectorAt(const t_A2Drive *d, int track, int phys)
{
    return (uint32_t)track * 4096u + (uint32_t)(d->kind == DK_PO ? dkPro[phys] : dkDos[phys]) * 256u;
}

static int dkPut44(uint8_t *o, int n, uint8_t v)
{
    o[n++] = (uint8_t)((v >> 1) | 0xAA);
    o[n++] = (uint8_t)(v | 0xAA);
    return n;
}

static int dkEncode(uint8_t *o, int n, const uint8_t *data)
{
    uint8_t buf[342], prev = 0;
    for (int i = 0; i < 256; i++)
        buf[86 + i] = data[i] >> 2;
    for (int i = 0; i < 86; i++)
    {
        uint8_t v = 0;
        for (int k = 0; k < 3; k++)
        {
            int j = i + 86 * k;
            if (j < 256)
                v |= (uint8_t)((((data[j] & 1) << 1) | ((data[j] >> 1) & 1)) << (2 * k));
        }
        buf[i] = v;
    }
    for (int k = 0; k < 342; k++)
    {
        o[n++] = dkWrite[(buf[k] ^ prev) & 63];
        prev   = buf[k];
    }
    o[n++] = dkWrite[prev & 63];
    return n;
}

// 343 nibbles to 256 bytes; false: not a sector's.
static bool dkDecode(const uint8_t *in, uint8_t *data)
{
    uint8_t buf[342], prev = 0;
    for (int k = 0; k < 343; k++)
    {
        uint8_t v = dkRead[in[k]];
        if (v == 0xFF)
            return false;
        prev ^= v;
        if (k < 342)
            buf[k] = prev;
        else if (prev != 0)
            return false;
    }
    for (int i = 0; i < 256; i++)
    {
        uint8_t two = (uint8_t)((buf[i % 86] >> (2 * (i / 86))) & 3);
        data[i] = (uint8_t)((buf[86 + i] << 2) | ((two & 1) << 1) | (two >> 1));
    }
    return true;
}

static void dkBuild(t_A2Drive *d, int track)
{
    d->track = track;
    d->pos   = 0;
    d->dirty = false;
    if (d->kind == DK_NIB_KIND)
    {
        memcpy(d->trk, d->image + (uint32_t)track * DK_NIB, DK_NIB);
        d->len = DK_NIB;
        return;
    }
    uint8_t *o = d->trk;
    int      n = 0;
    for (int i = 0; i < 48; i++)
        o[n++] = 0xFF;
    for (int s = 0; s < 16; s++)
    {
        o[n++] = 0xD5; o[n++] = 0xAA; o[n++] = 0x96;
        n = dkPut44(o, n, 254);
        n = dkPut44(o, n, (uint8_t)track);
        n = dkPut44(o, n, (uint8_t)s);
        n = dkPut44(o, n, (uint8_t)(254 ^ track ^ s));
        o[n++] = 0xDE; o[n++] = 0xAA; o[n++] = 0xEB;
        for (int i = 0; i < 6; i++)
            o[n++] = 0xFF;
        o[n++] = 0xD5; o[n++] = 0xAA; o[n++] = 0xAD;
        n = dkEncode(o, n, d->image + dkSectorAt(d, track, s));
        o[n++] = 0xDE; o[n++] = 0xAA; o[n++] = 0xEB;
        for (int i = 0; i < 27; i++)
            o[n++] = 0xFF;
    }
    d->len = n;
}

// What was written to the track, to the image and its file.
static void dkFlush(t_A2Drive *d)
{
    if (!d->dirty || d->kind == DK_NONE || d->track < 0)
        return;
    d->dirty = false;
    if (d->kind == DK_NIB_KIND)
    {
        memcpy(d->image + (uint32_t)d->track * DK_NIB, d->trk, DK_NIB);
        if (!d->zipped)
            napp->sdWriteAt(d->path, (uint32_t)d->track * DK_NIB, d->trk, DK_NIB);
        return;
    }
    static uint8_t nib[DK_NIB + 400];
    int len = d->len;
    memcpy(nib, d->trk, (size_t)len);
    memcpy(nib + len, d->trk, 400);                     // Round the end.
    int changed = 0;
    for (int i = 0; i < len; i++)
    {
        if (nib[i] != 0xD5 || nib[i + 1] != 0xAA || nib[i + 2] != 0x96)
            continue;
        const uint8_t *a = nib + i + 3;
        int trk = ((a[2] << 1) | 1) & a[3], sec = ((a[4] << 1) | 1) & a[5];
        if (trk != d->track || sec > 15)
            continue;
        for (int k = i + 11; k < i + 60; k++)
        {
            if (nib[k] == 0xD5 && nib[k + 1] == 0xAA && nib[k + 2] == 0xAD)
            {
                uint8_t data[256];
                uint8_t *to = d->image + dkSectorAt(d, d->track, sec);
                if (dkDecode(nib + k + 3, data) && memcmp(to, data, 256) != 0)
                {
                    memcpy(to, data, 256);
                    changed++;
                }
                break;
            }
        }
    }
    if (changed > 0 && !d->zipped)
        napp->sdWriteAt(d->path, (uint32_t)d->track * 4096u, d->image + (uint32_t)d->track * 4096u, 4096);
}

static void dkSeek(t_A2Drive *d)
{
    int t = d->half / 2;
    if (d->kind == DK_NONE || t == d->track)
        return;
    dkFlush(d);
    dkBuild(d, t);
}

static void dkPhase(int p, bool on)
{
    t_A2Drive *d = &a2Drv[dkSel];
    if (on)
    {
        dkPhases |= 1 << p;
        int cur = d->half & 3;
        if (p == ((cur + 1) & 3))
            d->half++;
        else if (p == ((cur + 3) & 3))
            d->half--;
        if (d->half < 0)
            d->half = 0;
        if (d->half > 2 * DK_TRACKS - 2)
            d->half = 2 * DK_TRACKS - 2;
        dkSeek(d);
    }
    else
        dkPhases &= ~(1 << p);
}

static uint8_t dkIo(uint8_t lo, bool write, uint8_t v)
{
    t_A2Drive *d = &a2Drv[dkSel];
    switch (lo & 15)
    {
    case 0x0: case 0x1: case 0x2: case 0x3: case 0x4: case 0x5: case 0x6: case 0x7:
        dkPhase((lo >> 1) & 3, lo & 1);
        break;
    case 0x8:
        if (dkMotor)
        {
            dkFlush(&a2Drv[0]);
            dkFlush(&a2Drv[1]);
        }
        if (dkMotor)
            dkOffAt = a2Cyc;
        dkMotor = false;
        break;
    case 0x9: dkMotor = true; break;
    case 0xA: case 0xB:
        dkFlush(d);
        dkSel = lo & 1;
        d = &a2Drv[dkSel];
        if (d->kind != DK_NONE && d->track != d->half / 2)
            dkBuild(d, d->half / 2);
        break;
    case 0xC: dkQ6 = false; break;
    case 0xD: dkQ6 = true; break;
    case 0xE: dkQ7 = false; break;
    case 0xF: dkQ7 = true; break;
    }
    if (d->kind == DK_NONE)
    {
        dkRand = dkRand * 1103515245u + 12345u;
        return (uint8_t)(dkRand >> 16);
    }
    if (dkQ7)
    {
        if (write && dkQ6)                              // A byte to the disk.
        {
            dkLatch = v;
            d->trk[d->pos] = v;
            d->pos   = d->pos + 1 >= d->len ? 0 : d->pos + 1;
            d->dirty = true;
        }
        return dkLatch;
    }
    if (dkQ6)
        return 0x00;                                    // Bit 7: the write protect (none).
    if (!write && !(lo & 1))
    {
        if (!dkMotor && a2Cyc - dkOffAt > A2_HZ)        // Stopped: the latch stays.
            return dkLatch;
        if (dkShifting)                                 // As a real latch: a byte, then bit 7 clear while the next comes.
        {
            dkShifting = false;
            return dkLatch & 0x7F;
        }
        dkShifting = true;
        dkLatch    = d->trk[d->pos];
        d->pos     = d->pos + 1 >= d->len ? 0 : d->pos + 1;
        return dkLatch;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static void a2Map(void)
{
    uint8_t *zp = sAltZp ? a2Aux : a2Main;
    uint8_t *r  = sRamRd ? a2Aux : a2Main, *w = sRamWrt ? a2Aux : a2Main;
    a2Rd[0] = a2Wr[0] = zp;
    a2Rd[1] = a2Wr[1] = zp + 0x100;
    for (int p = 2; p < 0xC0; p++)
    {
        a2Rd[p] = r + p * 256;
        a2Wr[p] = w + p * 256;
    }
    if (s80Store)
    {
        uint8_t *m = sPage2 ? a2Aux : a2Main;
        for (int p = 4; p < 8; p++)
            a2Rd[p] = a2Wr[p] = m + p * 256;
        if (sHires)
            for (int p = 0x20; p < 0x40; p++)
                a2Rd[p] = a2Wr[p] = m + p * 256;
    }
    for (int p = 0xC0; p < 0xD0; p++)
        a2Rd[p] = a2Wr[p] = NULL;
    for (int p = 0xD0; p < 0x100; p++)
    {
        uint8_t *ram = zp + ((p < 0xE0 && !lcBank2) ? p - 0x10 : p) * 256;
        a2Rd[p] = lcRead ? ram : a2Rom + (p - 0xC0) * 256;
        a2Wr[p] = lcWrite ? ram : NULL;
    }
}

static void a2Lc(uint8_t lo, bool read)
{
    lcBank2 = !(lo & 8);
    lcRead  = (lo & 3) == 0 || (lo & 3) == 3;
    if (lo & 1)
    {
        if (read && lcPre)
            lcWrite = true;
        lcPre = read;
    }
    else
    {
        lcWrite = false;
        lcPre   = false;
    }
    a2Map();
}

static bool a2InVbl(void)
{
    return (uint32_t)(a2Cyc % A2_FRAME) >= 192u * A2_LINE;
}

// The speaker: each click turns it over, so a period is from a click to the one two before (not one before: many
// games play pulses, the two halves far from equal, and Karateka sweeps them). In a window: the periods' sum and
// count, and the shorter halves' sum (how narrow the pulses are). The last two clicks are kept from window to window.
#define SP_GAP          40000u                          // Cycles without a click: a new sound after.
static uint32_t spCount, spPeriods;
static uint64_t spP1, spP2, spSum, spNarrow;

// The speaker as it is (firmware with timers): each click's real time, then an interrupt turns the AY's voice A
// (no tone, no noise: its volume a level) up or down at it. A click's time: the frame's start as the main loop
// paces it (sdAnchor), its cycle in the frame, and a frame later (SD_LATE): the frame is all run by then.
#define SD_RING         4096
#define SD_HZ           40000
#define SD_LATE         (A2_FRAME_US + 3000)
#define SD_HIGH         13
#define SD_REST         20000                           // Microseconds without a click: the cone at rest (0).
static volatile uint32_t sdRing[SD_RING];               // Real times (micros' low 32 bits).
static volatile uint32_t sdHead, sdTail;                // The main loop's, the interrupt's.
static volatile bool     sdFlush;                       // The interrupt empties the ring, voice A to 0.
static uint64_t          sdAnchorCyc;
static uint32_t          sdAnchorUs;
static int               sdTimer = -1;
static uint8_t           sdLevel;
static uint32_t          sdLastUs;

static void sdIsr(void *ctx)
{
    (void)ctx;
    uint32_t now = (uint32_t)napp->micros(), tail = sdTail, head = sdHead;
    uint8_t  level = sdLevel;
    if (sdFlush)
    {
        tail    = head;
        level   = 0;
        sdFlush = false;
    }
    while (tail != head && (int32_t)(now - sdRing[tail % SD_RING]) >= 0)
    {
        level    = level ? 0 : SD_HIGH;
        sdLastUs = sdRing[tail % SD_RING];
        tail++;
    }
    if (level != 0 && tail == head && (int32_t)(now - sdLastUs) > SD_REST)
        level = 0;
    sdTail = tail;
    if (level != sdLevel)
    {
        napp->out(0x41, 8);
        napp->out(0x40, level);
        sdLevel = level;
    }
}

// The frame from cycle cyc starts (as paced) at real time us.
static void sdAnchor(uint64_t cyc, uint64_t us)
{
    sdAnchorCyc = cyc;
    sdAnchorUs  = (uint32_t)us + SD_LATE;
}

static void a2Click(void)
{
    if (sdTimer >= 0)
    {
        uint32_t head = sdHead;
        if (head - sdTail < SD_RING)                    // Else lost: the interrupt is far behind.
        {
            sdRing[head % SD_RING] = sdAnchorUs + (uint32_t)((a2Cyc - sdAnchorCyc) * 1000000u / A2_HZ);
            __asm volatile("" ::: "memory");
            sdHead = head + 1;
        }
        return;
    }
    if (spP1 != 0 && a2Cyc - spP1 > SP_GAP)
        spP1 = spP2 = 0;
    if (spP2 != 0)
    {
        uint64_t per = a2Cyc - spP2, half = a2Cyc - spP1;
        spSum    += per;
        spNarrow += half < per - half ? half : per - half;
        spPeriods++;
    }
    spP2 = spP1;
    spP1 = a2Cyc;
    spCount++;
}

static void a2Video(uint8_t lo)
{
    bool old2 = sPage2, oldH = sHires;
    switch (lo & 15)
    {
    case 0x0: sText = false; break;
    case 0x1: sText = true; break;
    case 0x2: sMixed = false; break;
    case 0x3: sMixed = true; break;
    case 0x4: sPage2 = false; break;
    case 0x5: sPage2 = true; break;
    case 0x6: sHires = false; break;
    case 0x7: sHires = true; break;
    case 0xE: sDhires = true; break;
    case 0xF: sDhires = false; break;
    }
    if (s80Store && (old2 != sPage2 || oldH != sHires))
        a2Map();
}

// ---------------------------------------------------------------------------
// The hard disk in slot 7: a ProDOS block device whose ROM is the signature ProDOS and the autostart ROM look for
// (Cn01 20, Cn03 00, Cn05 03, Cn07 3C; CnFF the driver's entry, CnFC-FD the blocks, CnFE what it does) and two
// HD_TRAP bytes: at C708 the boot (block 0 to 0800h, then 0801h with X = 70h), at C70A the driver (ProDOS's
// call: the command at 42h, the unit 43h, the buffer 44h-45h, the block 46h-47h), then RTS. The blocks come from
// the file on the card as they are asked for, and go back to it. At C70D is the SmartPort's entry, for a FujiNet's
// devices (napp_fujisp.inl): so the card is there without a disk too, and starts drive 1 of slot 6 then. Cn07 is what
// says it is a SmartPort (00), which an older autostart ROM takes to be no disk: it is so once that has been here.
// ---------------------------------------------------------------------------
#define HD_TRAP         0x02                            // A 65C02 NOP, a 6502 KIL: in nothing that runs here.
#define HD_BOOT         0x08
#define HD_ENTRY        0x0A
#define HD_SMART        0x0D
typedef struct
{
    bool        on;
    uint32_t    at, blocks;                             // Where block 0 is in the file; how many.
    uint8_t    *mem;                                    // The file is here, not on the card (an online game's).
    char        path[NAPP_PATH_LEN];
    char        name[NAPP_ENT_NAME];
} t_A2Hd;
static t_A2Hd   a2Hd;
static uint8_t  hdRom[256], hdBlk[512];

static void hdMakeRom(void)
{
    static const uint8_t head[] = { 0xA2, 0x20, 0xA0, 0x00, 0xA2, 0x03, 0xA2, 0x3C, HD_TRAP, 0xEA, HD_TRAP, 0x60, 0xEA, HD_TRAP, 0x60 };
    memset(hdRom, 0, sizeof(hdRom));
    memcpy(hdRom, head, sizeof(head));
    uint32_t n = a2Hd.blocks > 0xFFFF ? 0xFFFF : a2Hd.blocks;
    hdRom[0xFC] = (uint8_t)n;
    hdRom[0xFD] = (uint8_t)(n >> 8);
    hdRom[0xFE] = 0x07;                                 // Status, read, write; one volume, not removable.
    hdRom[0xFF] = HD_ENTRY;
}

static uint8_t a2Cx(uint16_t a)
{
    uint8_t pg = (uint8_t)(a >> 8);
    if (sIntCx)
        return a2Rom[a - 0xC000];
    if (pg < 0xC8)
    {
        if (pg == 0xC3)
            return sSlotC3 ? 0xFF : a2Rom[a - 0xC000];
        if (pg == 0xC6 && a2DiskRom != NULL && a2Drv[0].kind != DK_NONE)   // Without a disk: BASIC (PR#6 after one).
            return a2DiskRom[a & 0xFF];
        if (pg == 0xC7)
            return hdRom[a & 0xFF];
        return 0xFF;
    }
    return sIntC8 ? a2Rom[a - 0xC000] : 0xFF;
}

static void a2CxTouch(uint16_t a)
{
    if ((a >> 8) == 0xC3 && !sIntCx && !sSlotC3)
        sIntC8 = true;
    if (a == 0xCFFF)
        sIntC8 = false;
}

static uint8_t a2IoRead(uint16_t a)
{
    if (a >= 0xD000)
        return 0xFF;
    if (a >= 0xC100)
    {
        uint8_t v = a2Cx(a);
        a2CxTouch(a);
        return v;
    }
    uint8_t lo = (uint8_t)a, k = a2Key & 0x7F;
    bool    f;
    switch (lo >> 4)
    {
    case 0x0:
        return (uint8_t)(a2Key | (a2Strobe ? 0x80 : 0));
    case 0x1:
        switch (lo & 15)
        {
        case 0x0: a2Strobe = false; f = a2Held != 0 || a2Cyc < a2KeyUntil; break;
        case 0x1: f = lcBank2; break;
        case 0x2: f = lcRead; break;
        case 0x3: f = sRamRd; break;
        case 0x4: f = sRamWrt; break;
        case 0x5: f = sIntCx; break;
        case 0x6: f = sAltZp; break;
        case 0x7: f = sSlotC3; break;
        case 0x8: f = s80Store; break;
        case 0x9: f = !a2InVbl(); break;
        case 0xA: f = sText; break;
        case 0xB: f = sMixed; break;
        case 0xC: f = sPage2; break;
        case 0xD: f = sHires; break;
        case 0xE: f = sAltChr; break;
        default:  f = s80Col; break;
        }
        return (uint8_t)((f ? 0x80 : 0) | k);
    case 0x3:
        a2Click();
        return 0;
    case 0x5:
        a2Video(lo);
        return 0;
    case 0x6:
        switch (lo & 7)
        {
        case 1: case 2: case 3: return a2Btn[(lo & 7) - 1] ? 0x80 : 0;
        case 4: case 5: case 6: case 7:
            return (a2Cyc - a2PdlAt) < (uint64_t)a2Pdl[(lo & 7) - 4] * 11u ? 0x80 : 0;
        default: return 0;
        }
    case 0x7:
        if (lo == 0x7E)
            return sIouDis ? 0x80 : 0;
        if (lo == 0x7F)
            return sDhires ? 0x80 : 0;
        a2PdlAt = a2Cyc;
        return 0;
    case 0x8:
        a2Lc(lo, true);
        return 0;
    case 0xE:
        if (a2DiskRom != NULL)
            return dkIo(lo, false, 0);
        return 0;
    default:
        return 0;
    }
}

static void a2IoWrite(uint16_t a, uint8_t v)
{
    if (a >= 0xD000)
        return;
    if (a >= 0xC100)
    {
        a2CxTouch(a);
        return;
    }
    uint8_t lo = (uint8_t)a;
    switch (lo >> 4)
    {
    case 0x0:
        switch (lo)
        {
        case 0x0: s80Store = false; break;
        case 0x1: s80Store = true; break;
        case 0x2: sRamRd = false; break;
        case 0x3: sRamRd = true; break;
        case 0x4: sRamWrt = false; break;
        case 0x5: sRamWrt = true; break;
        case 0x6: sIntCx = false; break;
        case 0x7: sIntCx = true; break;
        case 0x8: sAltZp = false; break;
        case 0x9: sAltZp = true; break;
        case 0xA: sSlotC3 = false; break;
        case 0xB: sSlotC3 = true; break;
        case 0xC: s80Col = false; break;
        case 0xD: s80Col = true; break;
        case 0xE: sAltChr = false; break;
        case 0xF: sAltChr = true; break;
        }
        a2Map();
        break;
    case 0x1: a2Strobe = false; break;
    case 0x3: a2Click(); break;
    case 0x5: a2Video(lo); break;
    case 0x7:
        if (lo == 0x7E)
            sIouDis = true;
        else if (lo == 0x7F)
            sIouDis = false;
        else
            a2PdlAt = a2Cyc;
        break;
    case 0x8: a2Lc(lo, false); break;
    case 0xE:
        if (a2DiskRom != NULL)
            (void)dkIo(lo, true, v);
        break;
    }
}

static inline uint8_t RD(uint16_t a)
{
    const uint8_t *p = a2Rd[a >> 8];
    return p != NULL ? p[a & 0xFF] : a2IoRead(a);
}

static inline void WR(uint16_t a, uint8_t v)
{
    uint8_t *p = a2Wr[a >> 8];
    if (p != NULL)
        p[a & 0xFF] = v;
    else
        a2IoWrite(a, v);
}

// ---------------------------------------------------------------------------
// The 6502 / 65C02
// ---------------------------------------------------------------------------
static uint8_t  cA, cX, cY, cS, cC, cZ, cI, cD, cV, cN;  // cZ: the last result (zero: Z set). cN: bit 7.
static uint16_t cPC;
static int      cXc;                                    // Extra cycles of this instruction.

static const uint8_t cCyc[256] = {                      // NMOS, documented, as m6502.inl's.
    7,6,2,8,3,3,5,5,3,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,4,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,3,2,2,2,3,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,4,2,2,2,5,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4, 2,6,2,6,4,4,4,4,2,5,2,5,5,5,5,5,
    2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4, 2,5,2,5,4,4,4,4,2,4,2,4,4,4,4,4,
    2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7
};
static uint8_t cCycC[256];                              // The 65C02's: cCyc with its own.

static void cInitTables(void)
{
    memcpy(cCycC, cCyc, 256);
    static const uint8_t own[][2] = {
        { 0x04, 5 }, { 0x0C, 6 }, { 0x12, 5 }, { 0x14, 5 }, { 0x1A, 2 }, { 0x1C, 6 }, { 0x32, 5 }, { 0x34, 4 },
        { 0x3A, 2 }, { 0x3C, 4 }, { 0x52, 5 }, { 0x5A, 3 }, { 0x64, 3 }, { 0x72, 5 }, { 0x74, 4 }, { 0x7A, 4 },
        { 0x7C, 6 }, { 0x80, 2 }, { 0x89, 2 }, { 0x92, 5 }, { 0x9C, 4 }, { 0x9E, 5 }, { 0xB2, 5 }, { 0xD2, 5 },
        { 0xDA, 3 }, { 0xF2, 5 }, { 0xFA, 4 }, { 0x6C, 6 }, { 0x1E, 6 }, { 0x3E, 6 }, { 0x5E, 6 }, { 0x7E, 6 },
        { 0x44, 3 }, { 0x54, 4 }, { 0xD4, 4 }, { 0xF4, 4 }, { 0x5C, 8 }, { 0xDC, 4 }, { 0xFC, 4 },
        { 0x02, 2 }, { 0x22, 2 }, { 0x42, 2 }, { 0x62, 2 }, { 0x82, 2 }, { 0xC2, 2 }, { 0xE2, 2 }
    };
    for (unsigned i = 0; i < sizeof(own) / sizeof(own[0]); i++)
        cCycC[own[i][0]] = own[i][1];
    for (int i = 0; i < 256; i++)
        if ((i & 3) == 3)
            cCycC[i] = 1;
}

#define FE()        RD(cPC++)
#define PUSH(v)     WR((uint16_t)(0x100 | cS--), (uint8_t)(v))
#define POP()       RD((uint16_t)(0x100 | (uint8_t)++cS))
#define NZ(v)       (cZ = cN = (uint8_t)(v))

static inline uint16_t FE16(void)
{
    uint8_t l = FE();
    return (uint16_t)(l | (FE() << 8));
}

static inline uint8_t cFlags(bool b)
{
    return (uint8_t)((cN & 0x80) | (cV ? 0x40 : 0) | 0x20 | (b ? 0x10 : 0) | (cD ? 8 : 0) | (cI ? 4 : 0) | (cZ == 0 ? 2 : 0) | cC);
}

static inline void cSetFlags(uint8_t p)
{
    cN = p & 0x80;
    cV = (p >> 6) & 1;
    cD = (p >> 3) & 1;
    cI = (p >> 2) & 1;
    cZ = (p & 2) ? 0 : 1;
    cC = p & 1;
}

static inline uint16_t aZpInd(uint8_t z)
{
    return (uint16_t)(RD(z) | (RD((uint8_t)(z + 1)) << 8));
}

static inline uint16_t aIdx(uint16_t b, uint8_t i, bool read)
{
    uint16_t a = (uint16_t)(b + i);
    if (read && ((a ^ b) & 0xFF00))
        cXc++;
    return a;
}

static void cAdc(uint8_t v)
{
    if (!cD)
    {
        unsigned s = cA + v + cC;
        cV = (~(cA ^ v) & (cA ^ s) & 0x80) != 0;
        cC = s > 0xFF;
        cA = (uint8_t)s;
        NZ(cA);
        return;
    }
    unsigned al = (cA & 15) + (v & 15) + cC;
    if (al > 9)
        al += 6;
    unsigned ah = (cA >> 4) + (v >> 4) + (al > 15);
    if (!a2Cmos)
    {
        cZ = (uint8_t)(cA + v + cC);
        cN = (uint8_t)(ah << 4);
    }
    cV = (~(cA ^ v) & (cA ^ (ah << 4)) & 0x80) != 0;
    if (ah > 9)
        ah += 6;
    cC = ah > 15;
    cA = (uint8_t)((ah << 4) | (al & 15));
    if (a2Cmos)
    {
        NZ(cA);
        cXc++;
    }
}

static void cSbc(uint8_t v)
{
    if (!cD)
    {
        cAdc(v ^ 0xFF);
        return;
    }
    unsigned b = cC ? 0 : 1;
    unsigned diff = (unsigned)cA - v - b;
    cV = ((cA ^ v) & (cA ^ diff) & 0x80) != 0;
    uint8_t old = cA;
    if (!a2Cmos)
    {
        int al = (old & 15) - (v & 15) - (int)b, ah = (old >> 4) - (v >> 4);
        if (al & 0x10)
        {
            al -= 6;
            ah--;
        }
        if (ah & 0x10)
            ah -= 6;
        NZ(diff);
        cC = !(diff & 0xFF00);
        cA = (uint8_t)((ah << 4) | (al & 15));
        return;
    }
    uint8_t al = (uint8_t)((old & 15) - (v & 15) - b);
    if ((int8_t)al < 0)
        al -= 6;
    uint8_t ah = (uint8_t)((old >> 4) - (v >> 4) - ((int8_t)al < 0));
    if ((int8_t)ah < 0)
        ah -= 6;
    cC = !(diff & 0xFF00);
    cA = (uint8_t)((ah << 4) | (al & 15));
    NZ(cA);
    cXc++;
}

static inline void cCmp(uint8_t r, uint8_t v)
{
    cC = r >= v;
    NZ(r - v);
}

static inline void cBit(uint8_t v)
{
    cZ = cA & v;
    cN = v;
    cV = (v >> 6) & 1;
}

static inline void cBranch(bool take)
{
    int8_t o = (int8_t)FE();
    if (take)
    {
        uint16_t t = (uint16_t)(cPC + o);
        cXc += 1 + (((t ^ cPC) & 0xFF00) ? 1 : 0);
        cPC = t;
    }
}

static uint8_t cAsl(uint8_t v) { cC = v >> 7; v = (uint8_t)(v << 1); NZ(v); return v; }
static uint8_t cLsr(uint8_t v) { cC = v & 1; v >>= 1; NZ(v); return v; }
static uint8_t cRol(uint8_t v) { uint8_t c = cC; cC = v >> 7; v = (uint8_t)((v << 1) | c); NZ(v); return v; }
static uint8_t cRor(uint8_t v) { uint8_t c = cC; cC = v & 1; v = (uint8_t)((v >> 1) | (c << 7)); NZ(v); return v; }

// ORA AND EOR ADC STA LDA CMP SBC at a.
static void cGroup1(int op, uint16_t a)
{
    if (op == 4)
    {
        WR(a, cA);
        return;
    }
    uint8_t v = RD(a);
    switch (op)
    {
    case 0: cA |= v; NZ(cA); break;
    case 1: cA &= v; NZ(cA); break;
    case 2: cA ^= v; NZ(cA); break;
    case 3: cAdc(v); break;
    case 5: cA = v; NZ(cA); break;
    case 6: cCmp(cA, v); break;
    default: cSbc(v); break;
    }
}

// Read-modify-write at a: ASL ROL LSR ROR (0-3), DEC (6), INC (7).
static void cRmw(int op, uint16_t a)
{
    uint8_t v = RD(a);
    switch (op)
    {
    case 0: v = cAsl(v); break;
    case 1: v = cRol(v); break;
    case 2: v = cLsr(v); break;
    case 3: v = cRor(v); break;
    case 6: v--; NZ(v); break;
    default: v++; NZ(v); break;
    }
    WR(a, v);
}

static void cReset(void)
{
    cS -= 3;
    cI  = 1;
    cD  = 0;
    cPC = (uint16_t)(RD(0xFFFC) | (RD(0xFFFD) << 8));
}

static uint8_t hdBlock(bool write, uint32_t blk, uint16_t buf)      // One, there or back: 0, or the error.
{
    uint32_t at = a2Hd.at + blk * 512u;
    if (!a2Hd.on || blk >= a2Hd.blocks)
        return 0x27;
    if (write)
    {
        for (int i = 0; i < 512; i++)
            hdBlk[i] = RD((uint16_t)(buf + i));
        if (a2Hd.mem != NULL)
            memcpy(a2Hd.mem + at, hdBlk, 512);
        else if (!napp->sdWriteAt(a2Hd.path, at, hdBlk, 512))
            return 0x27;
        return 0;
    }
    if (a2Hd.mem != NULL)
        memcpy(hdBlk, a2Hd.mem + at, 512);
    else if (napp->sdRead(a2Hd.path, at, hdBlk, 512) != 512)
        return 0x27;
    for (int i = 0; i < 512; i++)
        WR((uint16_t)(buf + i), hdBlk[i]);
    return 0;
}

#define SP_WAIT             (a2Cyc += 200)
#define SP_SET_UNIT         0xFA
#define SP_BLOCK(w, b, a)   hdBlock(w, b, a)
#define SP_BLOCKS           (a2Hd.on ? a2Hd.blocks : 0u)
#include "../napp_fujisp.inl"

// The driver's call, from the zero page: 0 the error (C clear), else C set.
static uint8_t hdCall(void)
{
    uint8_t  cmd = RD(0x42), unit = RD(0x43);
    uint16_t buf = (uint16_t)(RD(0x44) | (RD(0x45) << 8));
    uint32_t blk = (uint32_t)(RD(0x46) | (RD(0x47) << 8));
    if ((unit & 0x80) || !a2Hd.on)                                    // Its drive 2: none.
        return 0x28;
    switch (cmd)
    {
    case 0:                                             // Status: the blocks in X and Y.
        cX = (uint8_t)(a2Hd.blocks > 0xFFFF ? 0xFF : a2Hd.blocks);
        cY = (uint8_t)(a2Hd.blocks > 0xFFFF ? 0xFF : a2Hd.blocks >> 8);
        return 0;
    case 1:
    case 2:
        return hdBlock(cmd == 2, blk, buf);
    case 3:                                             // Format: nothing to do.
        return 0;
    default:
        return 0x01;
    }
}

static void hdTrap(uint8_t at)
{
    if (at == HD_BOOT)
    {
        hdRom[7] = 0x00;                                // From here on a SmartPort's.
        if (!a2Hd.on)
        {
            cPC = a2DiskRom != NULL && a2Drv[0].kind != DK_NONE ? 0xC600 : 0xE000;
            return;
        }
        WR(0x42, 1);
        WR(0x43, 0x70);
        WR(0x44, 0x00);
        WR(0x45, 0x08);
        WR(0x46, 0);
        WR(0x47, 0);
        if (hdCall() == 0 && RD(0x0801) != 0)
        {
            cX  = 0x70;
            cPC = 0x0801;
        }
        else
            cPC = 0xE000;                               // Not bootable: BASIC.
        return;
    }
    if (at == HD_ENTRY)
    {
        cA = hdCall();
        cC = cA != 0;
        cZ = cN = cA;
    }
    if (at == HD_SMART)
        spTrap((uint16_t)(cPC - 1));
}

static void cUnknown(uint8_t op)
{
    if (op == HD_TRAP && !sIntCx && ((cPC - 1) >> 8) == 0xC7)
    {
        hdTrap((uint8_t)(cPC - 1));
        return;
    }
    int len;
    if (a2Cmos)
    {
        if ((op & 0x0F) == 0x02 || op == 0x44 || op == 0x54 || op == 0xD4 || op == 0xF4)
            len = 2;
        else if (op == 0x5C || op == 0xDC || op == 0xFC)
            len = 3;
        else
            len = 1;
    }
    else
    {
        int b = (op >> 2) & 7, c = op & 3;
        switch (b)
        {
        case 0: len = (c == 2 && op != 0x82 && op != 0xC2 && op != 0xE2) ? 1 : 2; break;
        case 1: case 4: case 5: len = (b == 4 && c == 2) ? 1 : 2; break;
        case 2: len = (c == 0 || c == 2) ? 1 : 2; break;
        case 6: len = (c == 0 || c == 2) ? 1 : 3; break;
        default: len = 3; break;
        }
    }
    cPC = (uint16_t)(cPC + len - 1);
}

static void cStep(void)
{
    uint8_t  op = FE();
    uint16_t a;
    cXc = 0;
    switch (op)
    {
    // The group 1 (ORA AND EOR ADC STA LDA CMP SBC), by the opcode's bits.
    case 0x01: case 0x21: case 0x41: case 0x61: case 0x81: case 0xA1: case 0xC1: case 0xE1:
        cGroup1(op >> 5, aZpInd((uint8_t)(FE() + cX))); break;
    case 0x05: case 0x25: case 0x45: case 0x65: case 0x85: case 0xA5: case 0xC5: case 0xE5:
        cGroup1(op >> 5, FE()); break;
    case 0x09: case 0x29: case 0x49: case 0x69: case 0xA9: case 0xC9: case 0xE9:
        cGroup1(op >> 5, cPC++); break;
    case 0x0D: case 0x2D: case 0x4D: case 0x6D: case 0x8D: case 0xAD: case 0xCD: case 0xED:
        cGroup1(op >> 5, FE16()); break;
    case 0x11: case 0x31: case 0x51: case 0x71: case 0x91: case 0xB1: case 0xD1: case 0xF1:
        a = aZpInd(FE());
        cGroup1(op >> 5, aIdx(a, cY, op != 0x91)); break;
    case 0x15: case 0x35: case 0x55: case 0x75: case 0x95: case 0xB5: case 0xD5: case 0xF5:
        cGroup1(op >> 5, (uint8_t)(FE() + cX)); break;
    case 0x19: case 0x39: case 0x59: case 0x79: case 0x99: case 0xB9: case 0xD9: case 0xF9:
        cGroup1(op >> 5, aIdx(FE16(), cY, op != 0x99)); break;
    case 0x1D: case 0x3D: case 0x5D: case 0x7D: case 0x9D: case 0xBD: case 0xDD: case 0xFD:
        cGroup1(op >> 5, aIdx(FE16(), cX, op != 0x9D)); break;
    case 0x12: case 0x32: case 0x52: case 0x72: case 0x92: case 0xB2: case 0xD2: case 0xF2:
        if (!a2Cmos) { cUnknown(op); break; }
        cGroup1(op >> 5, aZpInd(FE())); break;

    // Shifts, DEC, INC.
    case 0x06: case 0x26: case 0x46: case 0x66: case 0xC6: case 0xE6: cRmw(op >> 5, FE()); break;
    case 0x0E: case 0x2E: case 0x4E: case 0x6E: case 0xCE: case 0xEE: cRmw(op >> 5, FE16()); break;
    case 0x16: case 0x36: case 0x56: case 0x76: case 0xD6: case 0xF6: cRmw(op >> 5, (uint8_t)(FE() + cX)); break;
    case 0x1E: case 0x3E: case 0x5E: case 0x7E: case 0xDE: case 0xFE:
        a = FE16();
        if (a2Cmos && op < 0x80 && ((a ^ (uint16_t)(a + cX)) & 0xFF00))
            cXc++;
        cRmw(op >> 5, (uint16_t)(a + cX)); break;
    case 0x0A: cA = cAsl(cA); break;
    case 0x2A: cA = cRol(cA); break;
    case 0x4A: cA = cLsr(cA); break;
    case 0x6A: cA = cRor(cA); break;

    // Loads, stores, transfers.
    case 0xA2: cX = FE(); NZ(cX); break;
    case 0xA6: cX = RD(FE()); NZ(cX); break;
    case 0xB6: cX = RD((uint8_t)(FE() + cY)); NZ(cX); break;
    case 0xAE: cX = RD(FE16()); NZ(cX); break;
    case 0xBE: cX = RD(aIdx(FE16(), cY, true)); NZ(cX); break;
    case 0xA0: cY = FE(); NZ(cY); break;
    case 0xA4: cY = RD(FE()); NZ(cY); break;
    case 0xB4: cY = RD((uint8_t)(FE() + cX)); NZ(cY); break;
    case 0xAC: cY = RD(FE16()); NZ(cY); break;
    case 0xBC: cY = RD(aIdx(FE16(), cX, true)); NZ(cY); break;
    case 0x86: WR(FE(), cX); break;
    case 0x96: WR((uint8_t)(FE() + cY), cX); break;
    case 0x8E: WR(FE16(), cX); break;
    case 0x84: WR(FE(), cY); break;
    case 0x94: WR((uint8_t)(FE() + cX), cY); break;
    case 0x8C: WR(FE16(), cY); break;
    case 0xAA: cX = cA; NZ(cX); break;
    case 0x8A: cA = cX; NZ(cA); break;
    case 0xA8: cY = cA; NZ(cY); break;
    case 0x98: cA = cY; NZ(cA); break;
    case 0xBA: cX = cS; NZ(cX); break;
    case 0x9A: cS = cX; break;
    case 0xCA: cX--; NZ(cX); break;
    case 0xE8: cX++; NZ(cX); break;
    case 0x88: cY--; NZ(cY); break;
    case 0xC8: cY++; NZ(cY); break;

    // Compares, BIT.
    case 0xE0: cCmp(cX, FE()); break;
    case 0xE4: cCmp(cX, RD(FE())); break;
    case 0xEC: cCmp(cX, RD(FE16())); break;
    case 0xC0: cCmp(cY, FE()); break;
    case 0xC4: cCmp(cY, RD(FE())); break;
    case 0xCC: cCmp(cY, RD(FE16())); break;
    case 0x24: cBit(RD(FE())); break;
    case 0x2C: cBit(RD(FE16())); break;

    // Branches, jumps.
    case 0x10: cBranch(!(cN & 0x80)); break;
    case 0x30: cBranch(cN & 0x80); break;
    case 0x50: cBranch(!cV); break;
    case 0x70: cBranch(cV); break;
    case 0x90: cBranch(!cC); break;
    case 0xB0: cBranch(cC); break;
    case 0xD0: cBranch(cZ != 0); break;
    case 0xF0: cBranch(cZ == 0); break;
    case 0x4C: cPC = FE16(); break;
    case 0x6C:
        a = FE16();
        if (a2Cmos)
            cPC = (uint16_t)(RD(a) | (RD((uint16_t)(a + 1)) << 8));
        else
            cPC = (uint16_t)(RD(a) | (RD((uint16_t)((a & 0xFF00) | ((a + 1) & 0xFF))) << 8));
        break;
    case 0x20:
        a = FE16();
        cPC--;
        PUSH(cPC >> 8);
        PUSH(cPC);
        cPC = a;
        break;
    case 0x60: a = POP(); a |= (uint16_t)(POP() << 8); cPC = (uint16_t)(a + 1); break;
    case 0x40: cSetFlags(POP()); a = POP(); a |= (uint16_t)(POP() << 8); cPC = a; break;
    case 0x00:
        cPC++;
        PUSH(cPC >> 8);
        PUSH(cPC);
        PUSH(cFlags(true));
        cI = 1;
        if (a2Cmos)
            cD = 0;
        cPC = (uint16_t)(RD(0xFFFE) | (RD(0xFFFF) << 8));
        break;

    // The stack, the flags.
    case 0x48: PUSH(cA); break;
    case 0x68: cA = POP(); NZ(cA); break;
    case 0x08: PUSH(cFlags(true)); break;
    case 0x28: cSetFlags(POP()); break;
    case 0x18: cC = 0; break;
    case 0x38: cC = 1; break;
    case 0x58: cI = 0; break;
    case 0x78: cI = 1; break;
    case 0xB8: cV = 0; break;
    case 0xD8: cD = 0; break;
    case 0xF8: cD = 1; break;
    case 0xEA: break;

    // The 65C02's own.
    default:
        if (!a2Cmos)
        {
            cUnknown(op);
            break;
        }
        switch (op)
        {
        case 0x80: cBranch(true); break;
        case 0x89: cZ = cA & FE(); break;
        case 0x34: cBit(RD((uint8_t)(FE() + cX))); break;
        case 0x3C: cBit(RD(aIdx(FE16(), cX, true))); break;
        case 0x1A: cA++; NZ(cA); break;
        case 0x3A: cA--; NZ(cA); break;
        case 0x5A: PUSH(cY); break;
        case 0x7A: cY = POP(); NZ(cY); break;
        case 0xDA: PUSH(cX); break;
        case 0xFA: cX = POP(); NZ(cX); break;
        case 0x64: WR(FE(), 0); break;
        case 0x74: WR((uint8_t)(FE() + cX), 0); break;
        case 0x9C: WR(FE16(), 0); break;
        case 0x9E: WR((uint16_t)(FE16() + cX), 0); break;
        case 0x04: case 0x0C: case 0x14: case 0x1C:
        {
            a = (op & 8) ? FE16() : FE();
            uint8_t v = RD(a);
            cZ = cA & v;
            WR(a, (op & 0x10) ? (uint8_t)(v & ~cA) : (uint8_t)(v | cA));
            break;
        }
        case 0x7C:
            a = (uint16_t)(FE16() + cX);
            cPC = (uint16_t)(RD(a) | (RD((uint16_t)(a + 1)) << 8));
            break;
        default:
            cUnknown(op);
            break;
        }
        break;
    }
    int n = (a2Cmos ? cCycC : cCyc)[op] + cXc;
    a2Cyc += (uint64_t)n;
}

static void a2Run(uint64_t until)
{
    while (a2Cyc < until)
        cStep();
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
enum { VM_NONE, VM_TEXT40, VM_TEXT80, VM_GFX, VM_TMSGFX };
static int       vMode;
static bool      vF18;                                  // F18A or PICO9918: 80 columns and the graphics.
static uint32_t  vFrames;
static uint8_t   vNames[80 * 24], vPats[2048];
static uint8_t   vSix[128];                             // 7 bits lit (bit 0 the left) to the VDP's 6 (bit 7).

static const uint16_t a2Rgb[16] = {                     // The low resolution's colours.
    0x000, 0xD26, 0x64B, 0xF4F, 0x0A6, 0x999, 0x1CF, 0xCCF, 0x670, 0xF64, 0x999, 0xFAD, 0x1F4, 0xDD8, 0x7FD, 0xFFF
};
// Colour i (0RGB, 4 bits each); on a green screen its brightness in a phosphor's green.
static uint16_t a2Colour(int i)
{
    uint16_t c = a2Rgb[i];
    if (!a2Green)
        return c;
    unsigned y = (unsigned)(((c >> 8) & 15) * 30 + ((c >> 4) & 15) * 59 + (c & 15) * 11 + 50) / 100;
    return (uint16_t)(((y * 3 / 15) << 8) | (y << 4) | (y * 4 / 15));
}

static const uint16_t vTextPal[16] = {
    0x000, 0x000, 0x2C3, 0x5D6, 0x54F, 0x76F, 0xD54, 0x4EF, 0xF54, 0xF76, 0xDC3, 0xED6, 0x2B2, 0xC5C, 0xCCC, 0xFFF
};

static void vRaw(uint16_t addr, const uint8_t *data, int n, uint8_t fill)
{
    napp->out(NABU_IO_VDP_CTRL, (uint8_t)addr);
    napp->out(NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (addr >> 8)));
    for (int i = 0; i < n; i++)
    {
        uint8_t v = data != NULL ? data[i] : fill;
        napp->out(NABU_IO_VDP_DATA, v);
        phys[(addr + i) & 0x3FFF] = v;
    }
}

static void vReg(uint8_t r, uint8_t v)
{
    f18RegNow(&a2Vdp, r, v);
}

static void vText(int cols)
{
    (void)napp->in(NABU_IO_VDP_CTRL);
    if (vF18)
    {
        f18Unlock(&a2Vdp);
        vReg(1, 0x80);
        vReg(50, 0x00);
        vReg(49, 0x00);
        vReg(29, 0x00);
        vReg(24, 0x00);
        vReg(31, 0x00);
        f18Colour(&a2Vdp, 0, vTextPal, 16);
    }
    else
        cols = 40;
    vReg(1, 0x90);
    vReg(0, cols == 80 ? 0x04 : 0x00);
    vReg(2, cols == 80 ? 0x04 : 0x06);
    vReg(3, 0x80);
    vReg(4, 0x01);
    vReg(5, 0x76);
    vReg(6, 0x00);
    vReg(7, a2Green ? 0x30 : 0xF0);                     // Light green or white, on black.
    vRaw(0x0800, NULL, 2048, 0);
    vRaw(cols == 80 ? 0x1000 : 0x1800, NULL, cols * 24, 0xA0);
    const uint8_t mark[2] = { 'M', (uint8_t)cols };     // For the tests (mame/test.py).
    vRaw(0x3FFE, mark, 2, 0);
    vReg(1, 0xD0);
    vMode = cols == 80 ? VM_TEXT80 : VM_TEXT40;
}

static void vGraphics(void)
{
    (void)napp->in(NABU_IO_VDP_CTRL);
    f18Unlock(&a2Vdp);
    vReg(1, 0x80);
    vReg(49, 0x00);
    vReg(50, 0x00);
    vRaw(0, NULL, 0x4000, 0);                           // picStart() takes the VRAM to be clear.
    picStart(&a2Vdp);
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    for (int i = 0; i < 16; i++)
        picRgb[i] = a2Colour(i);
    picRgbNew = true;
    picBorder = 0;
    vMode     = VM_GFX;
}

// ---------------------------------------------------------------------------
// The graphics on a TMS9918A: Graphics II, 256x192, two colours in each 8 dots of a line. The picture is made
// as for the F18A (picBuf), then into patterns and colours (vtPat, vtCol): the two colours used most in the 8
// dots, the others as the nearer of them. Only the bytes that differ from what the VDP has (vtPatOn, vtColOn)
// are written, in the time the frame would wait, a byte each VT_US (a TMS9918A's slowest, as NabuA26.c).
// ---------------------------------------------------------------------------
#define VT_BYTES        6144
#define VT_US           8u
static uint8_t  *vtPat, *vtCol, *vtPatOn, *vtColOn;     // PSRAM (napp_alloc): the SRAM is the CPU's.
static int       vtAt;                                  // Where the writing goes on from.
static bool      vtPending;                             // Bytes may differ.
static int       vtClean;                               // Bytes found the same since the last written.
static uint64_t  vtNext;                                // The next byte not before.
static const uint8_t vtOf[16] = {                       // The Apple's colours as the TMS9918A's.
    1, 6, 4, 13, 12, 14, 7, 5, 10, 8, 14, 9, 2, 11, 7, 15
};
static uint8_t vtMap(int i)                             // On a green screen: black, then the TMS9918A's
{                                                       // three greens by brightness.
    if (!a2Green)
        return vtOf[i];
    unsigned y = (a2Colour(i) >> 4) & 15;
    return (uint8_t)(y < 3 ? 1 : y < 7 ? 12 : y < 10 ? 2 : 3);
}
static uint8_t vtNow[16];                               // vtMap's, from vtGraphics.
static const uint8_t vtRgb[16][3] = {                   // The TMS9918A's, roughly: for the nearer of two.
    {0,0,0}, {0,0,0}, {2,12,3}, {5,13,6}, {5,4,15}, {7,6,15}, {13,5,4}, {4,14,15},
    {15,5,4}, {15,7,6}, {13,12,3}, {14,13,6}, {2,11,2}, {12,5,12}, {12,12,12}, {15,15,15}
};

static void vtOut(uint8_t port, uint8_t v, unsigned us)
{
#ifndef NAPP_HOST
    while (napp->micros() < vtNext)
        ;
    vtNext = napp->micros() + us;
#else
    (void)us;
#endif
    napp->out(port, v);
}

static void vtAddr(uint16_t addr)
{
    napp->out(NABU_IO_VDP_CTRL, (uint8_t)addr);
    napp->out(NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (addr >> 8)));
}

static void vtGraphics(void)
{
    for (int i = 0; i < 16; i++)
        vtNow[i] = vtMap(i);
    (void)napp->in(NABU_IO_VDP_CTRL);
    vReg(1, 0x80);                                      // Blank while it is cleared: the VDP is quicker then.
    vReg(0, 0x02);
    vReg(2, 0x0E);                                      // Names 3800h, colours 2000h, patterns 0000h.
    vReg(3, 0xFF);
    vReg(4, 0x03);
    vReg(5, 0x76);                                      // Sprites at 3B00h: none.
    vReg(6, 0x03);
    vReg(7, 0x01);
    vtAddr(0x0000);
    for (int i = 0; i < 0x4000; i++)
        vtOut(NABU_IO_VDP_DATA, i >= 0x2000 && i < 0x2000 + VT_BYTES ? 0x11 : 0, 2);
    vtAddr(0x3800);
    for (int i = 0; i < 768; i++)
        vtOut(NABU_IO_VDP_DATA, (uint8_t)i, 2);
    vtAddr(0x3B00);
    vtOut(NABU_IO_VDP_DATA, 0xD0, 2);
    memset(vtPatOn, 0, VT_BYTES);
    memset(vtColOn, 0x11, VT_BYTES);
    vReg(1, 0xC0);
    vtAt      = 0;
    vtPending = false;
    vMode     = VM_TMSGFX;
}

// picBuf's 192 lines into vtPat and vtCol.
static void vtMake(void)
{
    for (int y = 0; y < 192; y++)
    {
        const uint8_t *ln = picBuf[24 + y];
        for (int cx = 0; cx < 32; cx++)
        {
            uint8_t c[8], cnt[16] = {0};
            for (int k = 0; k < 8; k++)
                cnt[c[k] = vtNow[ln[cx * 8 + k] & 15]]++;
            int a = c[0], b = -1;
            for (int k = 1; k < 16; k++)
                if (cnt[k] > cnt[a])
                    a = k;
            for (int k = 1; k < 16; k++)
                if (k != a && cnt[k] != 0 && (b < 0 || cnt[k] > cnt[b]))
                    b = k;
            uint8_t pat = 0, fg = (uint8_t)(b < 0 ? a : (a > b ? a : b)), bg = (uint8_t)(b < 0 ? a : (a > b ? b : a));
            for (int k = 0; k < 8; k++)
            {
                bool on = c[k] == fg;
                if (c[k] != fg && c[k] != bg)
                {
                    int df = 0, db = 0;
                    for (int j = 0; j < 3; j++)
                    {
                        int e = vtRgb[c[k]][j] - vtRgb[fg][j], f = vtRgb[c[k]][j] - vtRgb[bg][j];
                        df += e * e;
                        db += f * f;
                    }
                    on = df < db;
                }
                if (on)
                    pat |= (uint8_t)(0x80 >> k);
            }
            if (fg == bg)
                pat = 0;
            int i = (y >> 3) * 256 + cx * 8 + (y & 7);
            vtPat[i] = pat;
            vtCol[i] = (uint8_t)(fg << 4 | bg);
        }
    }
    vtPending = true;
    vtClean   = 0;
}

// Write what differs until the time is up (on the host: all of it). A whole round with nothing to write: done.
static void vtPump(uint64_t until)
{
    while (vtPending)
    {
#ifndef NAPP_HOST
        if (napp->micros() + 2 * VT_US >= until)
            return;
#else
        (void)until;
#endif
        int  i = vtAt;
        bool wrote = false;
        vtAt = vtAt + 1 >= VT_BYTES ? 0 : vtAt + 1;
        if (vtPat[i] != vtPatOn[i])
        {
            vtAddr((uint16_t)i);
            vtOut(NABU_IO_VDP_DATA, vtPat[i], VT_US);
            vtPatOn[i] = vtPat[i];
            wrote = true;
        }
        if (vtCol[i] != vtColOn[i])
        {
            vtAddr((uint16_t)(0x2000 + i));
            vtOut(NABU_IO_VDP_DATA, vtCol[i], VT_US);
            vtColOn[i] = vtCol[i];
            wrote = true;
        }
        vtClean = wrote ? 0 : vtClean + 1;
        if (vtClean >= VT_BYTES)
            vtPending = false;
    }
}

static inline uint16_t vRow(int r)
{
    return (uint16_t)((r & 7) * 128 + (r >> 3) * 40);
}

// A character's 8 lines, lit bits (bit 0 the left), as the screen has it.
static inline uint8_t vGlyph(uint8_t code, int line)
{
    uint8_t rom = code;
    bool    inv = false;
    if (!sAltChr && code >= 0x40 && code < 0x80)
    {
        rom = code & 0x3F;
        inv = (vFrames >> 4) & 1;                        // Flashing.
    }
    uint8_t lit = (uint8_t)(~a2Chr[rom * 8 + line] & 0x7F);
    return inv ? (uint8_t)(lit ^ 0x7F) : lit;
}

static void vTextFrame(void)
{
    int      cols = (s80Col && vF18) ? 80 : 40;
    if (vMode != (cols == 80 ? VM_TEXT80 : VM_TEXT40))
        vText(cols);
    uint16_t base = (sPage2 && !s80Store) ? 0x800 : 0x400;
    for (int r = 0; r < 24; r++)
    {
        uint16_t a = (uint16_t)(base + vRow(r));
        for (int c = 0; c < 40; c++)
        {
            if (cols == 80)
            {
                vNames[r * 80 + c * 2]     = a2Aux[a + c];
                vNames[r * 80 + c * 2 + 1] = a2Main[a + c];
            }
            else
                vNames[r * 40 + c] = a2Main[a + c];
        }
    }
    for (int ch = 0; ch < 256; ch++)
        for (int l = 0; l < 8; l++)
            vPats[ch * 8 + l] = vSix[vGlyph((uint8_t)ch, l)];
    f18Put(&a2Vdp, 0x0800, vPats, 2048);
    f18Put(&a2Vdp, cols == 80 ? 0x1000 : 0x1800, vNames, (uint32_t)(cols * 24));
}

// A line of the picture: w (140, 280 or 560) colours, to 256.
static void vScale(const uint8_t *ln, int w, uint8_t *out)
{
    for (int x = 0; x < 256; x++)
    {
        int i0 = x * w / 256, i1 = ((x + 1) * w - 1) / 256;
        uint8_t c = ln[i0];
        for (int i = i0 + 1; c == 0 && i <= i1; i++)
            c = ln[i];
        out[x] = c;
    }
}

static int vTextLine(int y, uint8_t *ln)
{
    uint16_t base = (sPage2 && !s80Store) ? 0x800 : 0x400, a = (uint16_t)(base + vRow(y >> 3));
    int      n = 0;
    for (int c = 0; c < 40; c++)
    {
        for (int half = s80Col ? 0 : 1; half < 2; half++)
        {
            uint8_t g = vGlyph(half == 0 ? a2Aux[a + c] : a2Main[a + c], y & 7);
            for (int k = 0; k < 7; k++)
                ln[n++] = (g >> k) & 1 ? 15 : 0;
        }
    }
    return n;
}

static inline uint8_t vHiColour(int x, int pal)
{
    return (x & 1) ? (pal ? 9 : 12) : (pal ? 6 : 3);
}

// A line of the graphics, or of the text: the colours' numbers into ln (562 bytes); how many.
static int vGfxLine(int y, uint8_t *ln)
{
    uint8_t on[282], pal[280];
    bool    p2 = sPage2 && !s80Store, dbl = sDhires && s80Col;
    int     w;
    if (sText || (sMixed && y >= 160))
        w = vTextLine(y, ln);
    else if (sHires)
    {
        uint16_t a = (uint16_t)((p2 ? 0x4000 : 0x2000) + (y & 7) * 0x400 + ((y >> 3) & 7) * 0x80 + (y >> 6) * 0x28);
        if (dbl)                                    // 140 of 16 colours.
        {
            uint8_t dots[560];
            int     n = 0;
            for (int x = 0; x < 40; x++)
            {
                for (int k = 0; k < 7; k++)
                    dots[n++] = (a2Aux[a + x] >> k) & 1;
                for (int k = 0; k < 7; k++)
                    dots[n++] = (a2Main[a + x] >> k) & 1;
            }
            for (int g = 0; g < 140; g++)
                ln[g] = (uint8_t)(dots[g * 4] | (dots[g * 4 + 1] << 1) | (dots[g * 4 + 2] << 2) | (dots[g * 4 + 3] << 3));
            w = 140;
        }
        else
        {
            on[0] = on[281] = 0;
            for (int x = 0; x < 40; x++)
            {
                uint8_t b = a2Main[a + x];
                for (int k = 0; k < 7; k++)
                {
                    on[1 + x * 7 + k] = (b >> k) & 1;
                    pal[x * 7 + k]    = b >> 7;
                }
            }
            for (int i = 0; i < 280; i++)
            {
                const uint8_t *p = &on[i + 1];
                if (p[0])
                    ln[i] = (p[-1] || p[1]) ? 15 : vHiColour(i, pal[i]);
                else if (i > 0 && p[-1] && p[1] && !(i > 1 && p[-2]))
                    ln[i] = vHiColour(i - 1, pal[i - 1]);
                else
                    ln[i] = 0;
            }
            w = 280;
        }
    }
    else                                            // Low resolution, or double (80 columns of it).
    {
        uint16_t a = (uint16_t)((p2 ? 0x800 : 0x400) + vRow(y >> 3));
        int      sh = (y & 4) ? 4 : 0, n = 0;
        for (int x = 0; x < 40; x++)
        {
            if (dbl)
            {
                uint8_t c = (a2Aux[a + x] >> sh) & 15;
                c = (uint8_t)(((c << 1) | (c >> 3)) & 15);
                for (int k = 0; k < 7; k++)
                    ln[n++] = c;
            }
            uint8_t c = (a2Main[a + x] >> sh) & 15;
            for (int k = 0; k < 7; k++)
                ln[n++] = c;
        }
        w = n;
    }
    return w;
}

static void vGfxFrame(void)
{
    if (vMode != (vF18 ? VM_GFX : VM_TMSGFX))
    {
        if (vF18)
            vGraphics();
        else
            vtGraphics();
    }
    static uint8_t ln[562];
    for (int y = 0; y < 192; y++)
    {
        int w = vGfxLine(y, ln);
        vScale(ln, w, picBuf[24 + y]);
    }
    if (vF18)
        picShow(&a2Vdp);
    else
        vtMake();
}

// The menu's screenshot: 560 across (the Apple's 280 or 140 dots wider), so each line twice.
static void vShotLine(int y, uint16_t *rgb)
{
    uint8_t ln[562];
    int     w = vGfxLine(y >> 1, ln), each = 560 / w;
    for (int x = 0; x < 560; x++)
        rgb[x] = a2Colour(ln[x / each] & 15);
}

static const char *a2ShotName(void);
static bool vShot(t_NappShot *s)
{
    s->w    = 560;
    s->h    = 384;
    s->line = vShotLine;
    s->file = a2ShotName();
    s->work = phys;                                     // The VRAM's copy: made again after the menu.
    return true;
}

static void vFrame(void)
{
    vFrames++;
    if (sText)
        vTextFrame();
    else
        vGfxFrame();
}

// ---------------------------------------------------------------------------
// The sound: the speaker's clicks as the AY's voice A.
// ---------------------------------------------------------------------------
static uint16_t sndTone;
static uint8_t  sndVol;
static bool     sndOn;

static void sndAy(uint8_t r, uint8_t v)
{
    napp->out(0x41, r);
    napp->out(0x40, v);
}

static void sndWindow(void)
{
    if (sdTimer >= 0)                                   // The speaker as it is: nothing to do here.
        return;
    static uint64_t per;                                // The last period found: a low note's lasts past a
    static uint8_t  vol;                                // window without a click.
    bool     on   = false;
    uint32_t tone = sndTone;
    if (spPeriods > 0 && spSum > 0)
    {
        per = spSum / spPeriods;
        uint32_t hz = (uint32_t)((uint64_t)A2_HZ * spPeriods / spSum);
        if (hz >= 30 && hz <= 15000)
        {
            on   = true;
            tone = 111861u / hz;                                    // 1.79 MHz / 16.
            if (tone < 1)
                tone = 1;
            if (tone > 0xFFF)
                tone = 0xFFF;
            uint32_t duty = (uint32_t)(spNarrow * 100 / spSum);     // 0-50: % of the period the pulse is.
            vol = (uint8_t)(6 + (duty > 50 ? 50 : duty) * 7 / 50);  // Narrow pulses are quieter.
        }
    }
    else if (spP1 != 0 && sndOn && a2Cyc - spP1 < per + per / 4)  // A low note between its clicks.
        on = true;
    spCount = spPeriods = 0;
    spSum   = spNarrow = 0;
    if (on != sndOn || (on && (tone != sndTone || vol != sndVol)))
    {
        if (on && tone != sndTone)
        {
            sndAy(0, (uint8_t)tone);
            sndAy(1, (uint8_t)(tone >> 8));
        }
        sndAy(8, on ? vol : 0);
        sndOn   = on;
        sndTone = (uint16_t)tone;
        sndVol  = on ? vol : 0;
    }
}

static void sndInit(void)
{
    napp->out(0x41, 7);
    uint8_t mix = napp->in(0x40);
    sndAy(8, 0);
    sndOn   = false;
    sdLevel = 0;
    sdHead  = sdTail = 0;
    sdTimer = napp_timer(SD_HZ, sdIsr, NULL);           // -1 (older firmware): a tone at the clicks' pitch.
    sndAy(7, (uint8_t)((mix & 0xC0) | (sdTimer >= 0 ? 0x3F : 0x3E)));
    napp->log(sdTimer >= 0 ? "apple2e: speaker as it is (timer)" : "apple2e: speaker as a tone");
}

// ---------------------------------------------------------------------------
// Files: the ROMs, the disks.
// ---------------------------------------------------------------------------
static char a2Dir[NAPP_PATH_LEN];                       // The .nap's folder.
static char a2Own[NAPP_PATH_LEN];                       // Its own: the .nap's path without the ending.

static bool fileExt(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ext) == 0;
}

static void pathJoin(char *out, size_t size, const char *dir, const char *name)
{
    snprintf(out, size, "%s%s%s", dir, dir[0] != '\0' ? "/" : "", name);
}

// The bytes of the first of names that is in one of the folders; its size, 0 if none.
static uint32_t romFind(const char *const *names, uint8_t *to, uint32_t max)
{
    char dirs[7][NAPP_PATH_LEN], path[NAPP_PATH_LEN];
    int  n = 0;
    napp_strlcpy(dirs[n++], a2Own, NAPP_PATH_LEN);
    napp_strlcpy(dirs[n++], a2Dir, NAPP_PATH_LEN);
    pathJoin(dirs[n++], NAPP_PATH_LEN, a2Dir, "apple2");
    pathJoin(dirs[n++], NAPP_PATH_LEN, a2Dir, "appleIIe");
    napp_strlcpy(dirs[n++], napp->startDir, NAPP_PATH_LEN);
    pathJoin(dirs[n++], NAPP_PATH_LEN, napp->startDir, "apple2");
    pathJoin(dirs[n++], NAPP_PATH_LEN, napp->startDir, "appleIIe");
    for (int i = 0; names[i] != NULL; i++)
    {
        for (int d = 0; d < n; d++)
        {
            uint32_t size;
            bool     isDir;
            pathJoin(path, sizeof(path), dirs[d], names[i]);
            if (!napp->sdSize(path, &size, &isDir) || isDir || size == 0)
                continue;
            uint32_t at = size > max ? size - max : 0;   // The last of a bigger one: a 32K ROM's upper 16K.
            int      got = napp->sdRead(path, at, to, size - at);
            if (got > 0)
            {
                char msg[NAPP_PATH_LEN + 32];
                snprintf(msg, sizeof(msg), "apple2e: %s", path);
                napp->log(msg);
                return (uint32_t)got;
            }
        }
    }
    return 0;
}

static bool dkKindOf(const char *name, uint32_t size, int *kind)
{
    if (size == DK_TRACKS * DK_NIB && fileExt(name, ".nib"))
        *kind = DK_NIB_KIND;
    else if (size >= DK_DSK && size < DK_DSK + 64 && fileExt(name, ".po"))
        *kind = DK_PO;
    else if (size >= DK_DSK && size < DK_DSK + 64 && (fileExt(name, ".dsk") || fileExt(name, ".do")))
        *kind = DK_DO;
    else
        return false;
    return true;
}

// A hard disk's image: .hdv, a .2mg (its header says where the blocks are; ProDOS order only), a .po bigger
// than a 5.25" disk (an 800K 3.5" one too: also blocks). 0: not one.
static int hdKind(const char *name, uint32_t size)
{
    if (fileExt(name, ".hdv") || fileExt(name, ".2mg"))
        return 1;
    return fileExt(name, ".po") && size >= DK_DSK + 64 ? 1 : 0;
}

// mem: the file is there, not on the card.
static bool hdOpen(const char *path, uint8_t *mem, uint32_t size, char *err, size_t errSize)
{
    const char *name = strrchr(path, '/') != NULL ? strrchr(path, '/') + 1 : path;
    uint32_t    at = 0, len = size;
    if (fileExt(name, ".2mg"))
    {
        uint8_t h[64];
        if (mem != NULL)
            memcpy(h, mem, 64);
        if ((mem == NULL && napp->sdRead(path, 0, h, 64) != 64) || memcmp(h, "2IMG", 4) != 0)
        {
            snprintf(err, errSize, "Not a .2mg");
            return false;
        }
        if (h[12] != 1)
        {
            snprintf(err, errSize, "A .2mg not in ProDOS order");
            return false;
        }
        at  = (uint32_t)(h[0x18] | (h[0x19] << 8) | (h[0x1A] << 16) | ((uint32_t)h[0x1B] << 24));
        len = (uint32_t)(h[0x1C] | (h[0x1D] << 8) | (h[0x1E] << 16) | ((uint32_t)h[0x1F] << 24));
        if (len == 0)
            len = (uint32_t)(h[0x14] | (h[0x15] << 8) | (h[0x16] << 16) | ((uint32_t)h[0x17] << 24)) * 512u;
        if (at > size || len > size - at)
            len = size > at ? size - at : 0;
    }
    if (len < 512 * 2)
    {
        snprintf(err, errSize, "Too small a hard disk");
        return false;
    }
    a2Hd.on     = true;
    a2Hd.mem    = mem;
    a2Hd.at     = at;
    a2Hd.blocks = len / 512;
    napp_strlcpy(a2Hd.path, path, sizeof(a2Hd.path));
    napp_strlcpy(a2Hd.name, name, sizeof(a2Hd.name));
    hdMakeRom();
    char msg[NAPP_PATH_LEN + 48];
    snprintf(msg, sizeof(msg), "apple2e: hard disk: %s, %lu blocks", path, (unsigned long)a2Hd.blocks);
    napp->log(msg);
    return true;
}

static uint8_t *dkBuf[2], *dkZip;                       // The images; a zip's bytes.
#define DK_ZIP_MAX      (1024 * 1024)

// drive 2: the hard disk. A hard disk's image goes there whichever drive it was chosen for.
static bool dkLoad(int drive, const char *path, char *err, size_t errSize)
{
    uint32_t   size;
    bool       isDir;
    if (!napp->sdSize(path, &size, &isDir) || isDir)
    {
        snprintf(err, errSize, "Not there");
        return false;
    }
    const char *name = strrchr(path, '/') != NULL ? strrchr(path, '/') + 1 : path;
    if (hdKind(name, size))
        return hdOpen(path, NULL, size, err, errSize);
    if (drive == 2)
    {
        snprintf(err, errSize, "Not a hard disk (.hdv .2mg .po)");
        return false;
    }
    t_A2Drive *d = &a2Drv[drive];
    dkFlush(d);
    int         kind = DK_NONE;
    bool        zipped = fileExt(name, ".zip");
    if (zipped)
    {
        if (size > DK_ZIP_MAX)
        {
            snprintf(err, errSize, "Too big a zip");
            return false;
        }
        uint8_t *zip = dkZip;
        if (napp->sdRead(path, 0, zip, size) != (int)size)
        {
            snprintf(err, errSize, "Cannot read it");
            return false;
        }
        int            files;
        const uint8_t *dir = zipDir(zip, size, &files);
        bool           done = false;
        for (int i = 0; dir != NULL && i < files && !done && zip32(dir) == 0x02014B50; i++)
        {
            int      len = dir[28] | (dir[29] << 8);
            uint32_t want = zip32(dir + 24), crc = zip32(dir + 16);
            char     inner[NAPP_ENT_NAME];
            int      base = 0;
            for (int k = 0; k < len; k++)
                if (dir[46 + k] == '/')
                    base = k + 1;
            int nl = len - base < (int)sizeof(inner) - 1 ? len - base : (int)sizeof(inner) - 1;
            memcpy(inner, dir + 46 + base, (size_t)nl);
            inner[nl] = 0;
            if (want == DK_TRACKS * DK_NIB || (want >= DK_DSK && want < DK_DSK + 64))
            {
                if (!dkKindOf(inner, want, &kind))
                    kind = want == DK_TRACKS * DK_NIB ? DK_NIB_KIND : DK_DO;
                if (zipRead(zip, size, inner, crc, dkBuf[drive], want))
                    done = true;
            }
            dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
        }
        if (!done)
        {
            snprintf(err, errSize, "No disk in the zip");
            return false;
        }
    }
    else
    {
        if (!dkKindOf(name, size, &kind))
        {
            snprintf(err, errSize, "Not a disk (.dsk .do .po .nib)");
            return false;
        }
        uint32_t want = kind == DK_NIB_KIND ? DK_TRACKS * DK_NIB : DK_DSK;
        if (napp->sdRead(path, 0, dkBuf[drive], want) != (int)want)
        {
            snprintf(err, errSize, "Cannot read it");
            return false;
        }
    }
    d->kind   = kind;
    d->image  = dkBuf[drive];
    d->zipped = zipped;
    napp_strlcpy(d->path, path, sizeof(d->path));
    napp_strlcpy(d->name, name, sizeof(d->name));
    d->track = -1;
    dkBuild(d, d->half / 2);
    char msg[NAPP_PATH_LEN + 32];
    snprintf(msg, sizeof(msg), "apple2e: drive %d: %s", drive + 1, path);
    napp->log(msg);
    return true;
}

// What the lobby or a TNFS server gave: a floppy's in drive 1, a bigger disk in slot 7. Neither is written back.
static const char *a2Online(void)
{
    static char err[64];
    int         kind;
    const char *dot = strrchr(lbName, '.');
    bool        two = dot != NULL && strcasecmp(dot, ".2mg") == 0;
    if (!two && lbSize < DK_DSK + 64 && a2DiskRom != NULL && dkKindOf(lbName, lbSize, &kind))
    {
        t_A2Drive *d = &a2Drv[0];
        dkFlush(d);
        memcpy(dkBuf[0], lbData, DK_DSK);
        d->kind   = kind;
        d->image  = dkBuf[0];
        d->zipped = true;
        d->path[0] = 0;
        napp_strlcpy(d->name, lbName, sizeof(d->name));
        d->track = -1;
        dkBuild(d, d->half / 2);
        a2Hd.on = false;
        lbTake(true);
    }
    else
    {
        if (!hdOpen(lbName, lbData, lbSize, err, sizeof(err)))
        {
            lbGo = false;
            return err;
        }
        lbTake(false);
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// The menu: a disk from the card.
// ---------------------------------------------------------------------------
#define PK_MAX          2500
static t_NappDirEnt *pkEnt;

static bool pkWanted(const t_NappDirEnt *e)
{
    return e->isDir || fileExt(e->name, ".dsk") || fileExt(e->name, ".do") || fileExt(e->name, ".po") ||
           fileExt(e->name, ".nib") || fileExt(e->name, ".zip") || fileExt(e->name, ".hdv") || fileExt(e->name, ".2mg");
}

static void pkTitle(const char *a, const char *b)
{
    con_clear();
    con_inverse(!con_colour(CON_TITLE));                // As the boot menu: the title yellow.
    con_text(0, 0, con_cols(), a);
    con_inverse(0);
    con_colour(CON_GREY);
    con_text(0, 23, con_cols(), b);
    con_colour(CON_NORMAL);
}

// s from (x, y), in lines of w (broken at a space if one is near), at most rows; the rest blank. The rows used.
static int pkWrap(int x, int y, int w, int rows, const char *s)
{
    int used = 0;
    for (int r = 0; r < rows; r++)
    {
        int n = (int)strlen(s);
        if (n > w)
        {
            n = w;
            for (int k = w; k > w * 2 / 3; k--)
                if (s[k] == ' ' || s[k] == '(')
                {
                    n = k;
                    break;
                }
        }
        char line[96];
        if (n > (int)sizeof(line) - 1)
            n = (int)sizeof(line) - 1;
        memcpy(line, s, (size_t)n);
        line[n] = 0;
        con_text(x, y + r, w, line);
        if (n > 0)
            used = r + 1;
        s += n;
        while (*s == ' ')
            s++;
    }
    return used;
}

// Where the list was: the folder and the name at the cursor (chosen last, or the folder come up from).
static char pkLastDir[NAPP_PATH_LEN], pkLastName[NAPP_ENT_NAME];

// A line of the menu or the list: at the cursor, inverse.
static void a2Item(int y, int w, const char *text, bool on)
{
    con_colour(on ? CON_SELECT : CON_NORMAL);
    con_inverse(on);
    con_text(0, y, w, text);
    con_inverse(0);
    con_colour(CON_NORMAL);
}

// A file for drive (0, 1) from dir (which it changes); 1: chosen and loaded, 0: none wanted (empty), -1: back.
static int pkChoose(int drive, char *dir)
{
    char err[64] = "";
    for (;;)
    {
        int n = napp_dir(dir, pkEnt, PK_MAX), m = 0;
        for (int i = 0; i < n; i++)
            if (pkWanted(&pkEnt[i]))
                pkEnt[m++] = pkEnt[i];
        n = m;
        // The list, then the name at the cursor in full (40 columns: three lines of it, 80: two).
        int  wide = con_cols(), nameRows = wide >= 80 ? 2 : 3, rows = 20 - nameRows;
        int  top = 0, at = 0, total = n + 2;            // 0: empty, 1: .., then the entries.
        bool again = false;
        const char *want = NULL;                        // Where it was in this folder; else the drive's disk.
        if (strcmp(pkLastDir, dir) == 0 && pkLastName[0] != 0)
            want = pkLastName;
        else if (drive < 2 ? a2Drv[drive].kind != DK_NONE : a2Hd.on)
        {
            char in[NAPP_PATH_LEN];
            napp_strlcpy(in, drive < 2 ? a2Drv[drive].path : a2Hd.path, sizeof(in));
            char *sl = strrchr(in, '/');
            if (sl != NULL)
                *sl = 0;
            else
                in[0] = 0;
            if (strcmp(in, dir) == 0)
                want = a2Drv[drive].name;
        }
        for (int i = 0; want != NULL && i < n; i++)
            if (strcmp(pkEnt[i].name, want) == 0)
            {
                at  = i + 2;
                top = at - rows / 2 > 0 ? at - rows / 2 : 0;
                break;
            }
        while (!again)
        {
            char title[128];
            if (drive < 2)
                snprintf(title, sizeof(title), " Drive %d: SD:/%s", drive + 1, dir);
            else
                snprintf(title, sizeof(title), " Hard disk: SD:/%s", dir);
            pkTitle(title, err[0] != '\0' ? err : " RETURN takes it  ESC back  a-z jumps");
            if (at < top)
                top = at;
            if (at >= top + rows)
                top = at - rows + 1;
            for (int r = 0; r < rows && top + r < total; r++)
            {
                int  i = top + r;
                char line[NAPP_ENT_NAME + 4];
                if (i == 0)
                    snprintf(line, sizeof(line), "(no disk)");
                else if (i == 1)
                    snprintf(line, sizeof(line), "../");
                else
                    snprintf(line, sizeof(line), "%s%s", pkEnt[i - 2].name, pkEnt[i - 2].isDir ? "/" : "");
                a2Item(2 + r, wide, line, i == at);
            }
            con_colour(CON_GREY);
            con_fill(0, 2 + rows, wide, '-');
            con_colour(CON_NORMAL);
            if (at >= 2)
            {
                char full[NAPP_ENT_NAME + 2];
                snprintf(full, sizeof(full), "%s%s", pkEnt[at - 2].name, pkEnt[at - 2].isDir ? "/" : "");
                pkWrap(0, 3 + rows, wide, nameRows, full);
            }
            else
                pkWrap(0, 3 + rows, wide, nameRows, "");
            con_show();
            int k = key_wait();
            err[0] = 0;
            if (k == K_UP && at > 0)
                at--;
            else if (k == K_DOWN && at + 1 < total)
                at++;
            else if (k == K_LEFT || k == K_BACK)
                at = at > rows ? at - rows : 0;
            else if (k == K_RIGHT || k == K_FWD)
                at = at + rows < total ? at + rows : total - 1;
            else if (k == K_ESC || k == K_NO)
                return -1;
            else if (k == K_ENTER || k == K_YES)
            {
                if (at == 0)
                    return 0;
                if (at == 1)
                {
                    char *slash = strrchr(dir, '/');
                    napp_strlcpy(pkLastName, slash != NULL ? slash + 1 : dir, sizeof(pkLastName));
                    if (slash != NULL)
                        *slash = 0;
                    else
                        dir[0] = 0;
                    napp_strlcpy(pkLastDir, dir, sizeof(pkLastDir));
                    again = true;
                    continue;
                }
                const t_NappDirEnt *e = &pkEnt[at - 2];
                char path[NAPP_PATH_LEN];
                pathJoin(path, sizeof(path), dir, e->name);
                napp_strlcpy(pkLastDir, dir, sizeof(pkLastDir));
                napp_strlcpy(pkLastName, e->name, sizeof(pkLastName));
                if (e->isDir)
                {
                    napp_strlcpy(dir, path, NAPP_PATH_LEN);
                    again = true;
                    continue;
                }
                con_text(0, 23, wide, " Loading...");
                con_show();
                if (dkLoad(drive, path, err, sizeof(err)))
                    return 1;
            }
            else if (k > ' ' && k < 0x7F)              // The first whose name starts so.
            {
                for (int i = 0; i < n; i++)
                    if (tolower((unsigned char)pkEnt[i].name[0]) >= tolower(k))
                    {
                        at = i + 2;
                        break;
                    }
            }
        }
    }
}

static char pkDir[NAPP_PATH_LEN];

static void pkDrive(int drive)
{
    int r = pkChoose(drive, pkDir);
    if (r == 0 && drive == 2)
        a2Hd.on = false;
    else if (r == 0)
    {
        dkFlush(&a2Drv[drive]);
        a2Drv[drive].kind = DK_NONE;
    }
}

// A screenshot is named after the disk: the first drive with one, or the hard disk.
static const char *a2ShotName(void)
{
    return a2Drv[0].kind != DK_NONE ? a2Drv[0].name : a2Hd.on ? a2Hd.name : a2Drv[1].kind != DK_NONE ? a2Drv[1].name : "Apple IIe";
}

// The menu (>>>): 0 back, 1 leave, 2 start again. By its letters, or the arrows or joystick 1 and Enter or its button.
static int a2Menu(void)
{
    static const char items[10] = { '1', '2', 'H', 'R', 'Q', 'C', 'G', 'S', 'O', K_ESC };
    int quit = 0, sel = 9;                              // Back.
    const char *said = "Save a screenshot";
    key_menu(true);
    for (;;)
    {
        pkTitle(" Apple IIe", " NABU-RP");
        int w = con_cols(), y = 2;
        for (int i = 0; i < 2; i++)                     // " 1  Disk 1:", then its name in full (two lines at most).
        {
            char line[48];
            snprintf(line, sizeof(line), " %d  Disk %d:%s", i + 1, i + 1,
                     a2Drv[i].kind == DK_NONE ? " (none)" : a2Drv[i].zipped ? " (zip: not saved)" : "");
            a2Item(y++, w, line, sel == i);
            if (a2Drv[i].kind != DK_NONE)
            {
                con_colour(CON_GREEN);
                y += pkWrap(4, y, w - 4, 2, a2Drv[i].name);
                con_colour(CON_NORMAL);
            }
            y++;
        }
        {
            char line[48];
            snprintf(line, sizeof(line), " H  Hard disk (slot 7):%s", a2Hd.on ? "" : " (none)");
            a2Item(y++, w, line, sel == 2);
            if (a2Hd.on)
            {
                con_colour(CON_GREEN);
                y += pkWrap(4, y, w - 4, 2, a2Hd.name);
                con_colour(CON_NORMAL);
            }
            y++;
        }
        a2Item(y++, w, " R  Start again (power off and on)", sel == 3);
        a2Item(y++, w, " Q  Back to the NABU's menu", sel == 4);
        a2Item(y++, w, a2Caps ? " C  CAPS LOCK: on" : " C  CAPS LOCK: off", sel == 5);
        a2Item(y++, w, a2Green ? " G  Monitor: green screen (saved)" : " G  Monitor: colour (saved)", sel == 6);
        {
            char line[56];
            snprintf(line, sizeof(line), " S  %s", said);
            a2Item(y++, w, line, sel == 7);
        }
        a2Item(y++, w, " O  Online games and disks", sel == 8);
        a2Item(y++, w, " ESC  Back to the Apple", sel == 9);
        y++;
        con_help(y++, " Keys: YES Open Apple, NO Closed Apple,");
        con_text(0, y++, w, " <<< CONTROL-RESET, >>> or TV/NABU");
        con_text(0, y++, w, " this menu.");
        con_show();
        int k = 0;
        while (k == 0 && !napp_help_asked())            // TV/NABU (no key: the firmware's) as ESC.
            k = key_get();
        if (k == 0)
            k = K_ESC;
        if (k == K_UP || k == K_DOWN)
        {
            sel = (sel + (k == K_UP ? 9 : 1)) % 10;
            continue;
        }
        if (k == K_ENTER)
            k = items[sel];
        if (k == '1' || k == '2' || k == 'h' || k == 'H')
        {
            pkDrive(k == 'h' || k == 'H' ? 2 : k - '1');
            (void)napp_help_asked();                    // Not one pressed in the list.
        }
        else if (k == 's' || k == 'S')
        {
            a2Item(y - 7, w, " S  Saving ...", true);
            con_show();
            said = napp_shot_save();
            sel  = 7;
        }
        else if (k == 'o' || k == 'O')
        {
            bool        got = lbMenu();
            const char *why = got ? a2Online() : NULL;
            if (why != NULL)
                napp_say("Apple IIe", why, lbName);
            con_init_menu(80);
            (void)napp_help_asked();
            if (got && why == NULL)
            {
                quit = 2;
                break;
            }
        }
        else if (k == 'c' || k == 'C')
            a2Caps = !a2Caps;
        else if (k == 'g' || k == 'G')
        {
            a2Green = !a2Green;
            napp_cfg_set("green", a2Green);
            napp->log(a2Green ? "apple2e: green screen" : "apple2e: colour");
        }
        else if (k == 'r' || k == 'R')
        {
            quit = 2;
            break;
        }
        else if (k == 'q' || k == 'Q')
        {
            quit = 1;
            break;
        }
        else if (k == K_ESC || k == K_NO || k == K_FWD)
            break;
    }
    key_menu(false);
    vMode = VM_NONE;                                    // The screen again.
    return quit;
}

// ---------------------------------------------------------------------------
// It
// ---------------------------------------------------------------------------
static void a2PowerOn(void)
{
    hdMakeRom();
    spReset();
    s80Store = sRamRd = sRamWrt = sIntCx = sAltZp = sSlotC3 = s80Col = sAltChr = false;
    sText = true;
    sMixed = sPage2 = sHires = sDhires = sIntC8 = sIouDis = false;
    lcRead  = false;
    lcWrite = true;
    lcBank2 = true;
    lcPre   = false;
    a2Map();
    cA = cX = cY = 0;
    cS = 0xFF;
    cReset();
}

static void a2CtrlReset(void)
{
    spReset();
    s80Store = sRamRd = sRamWrt = sIntCx = sAltZp = sSlotC3 = sIntC8 = false;
    lcRead  = false;
    lcWrite = true;
    lcBank2 = true;
    lcPre   = false;
    a2Map();
    cReset();
}

static void a2Joy(void)
{
    if (napp->size < (uint16_t)(offsetof(t_NappApi, joy) + sizeof(void *)) || napp->joy == NULL)
        return;
    for (int j = 0; j < 2; j++)
    {
        uint8_t s = napp->joy(j);
        a2Pdl[j * 2]     = (s & NAPP_JOY_LEFT) ? 0 : (s & NAPP_JOY_RIGHT) ? 255 : 127;
        a2Pdl[j * 2 + 1] = (s & NAPP_JOY_UP) ? 0 : (s & NAPP_JOY_DOWN) ? 255 : 127;
        a2Btn[2] = false;
        if (j == 0)
            a2Btn[0] = (s & NAPP_JOY_FIRE) != 0;
        else
            a2Btn[1] = (s & NAPP_JOY_FIRE) != 0;
    }
}

static bool a2YesHeld, a2NoHeld;

// The keys that came; true: the menu was asked for.
static bool a2Keys(void)
{
    bool menu = false;
    for (;;)
    {
        int k = napp->key();
        if (k < 0)
            break;
        int ap = -1;
        if (k < 0x80)
            ap = k == 0x7F ? 0x08 : (a2Caps && k >= 'a' && k <= 'z') ? k - 32 : k;
        else if (k >= 0xE0 && k <= 0xE3)
        {
            static const uint8_t arrow[4] = { 0x15, 0x08, 0x0B, 0x0A };
            ap = arrow[k - 0xE0];
            a2Held |= (uint8_t)(1 << (k - 0xE0));
        }
        else if (k >= 0xF0 && k <= 0xF3)
            a2Held &= (uint8_t)~(1 << (k - 0xF0));
        else if (k == 0xE4)
            menu = true;
        else if (k == 0xE5)
            a2CtrlReset();
        else if (k == 0xE6 || k == 0xF6)
            a2NoHeld = k == 0xE6;
        else if (k == 0xE7 || k == 0xF7)
            a2YesHeld = k == 0xE7;
        if (ap >= 0)
        {
            a2Key      = (uint8_t)(ap & 0x7F);
            a2Strobe   = true;
            a2KeyUntil = a2Cyc + A2_HZ / 10;
        }
    }
    return menu;
}

static const char *const romMain[]  = { "AppleIIe.rom", "apple2e.rom", "apple2ee.rom", "apple2eu.rom", NULL };
static const char *const romChars[] = { "apple2e-character.rom", "342-0265-a.chr", "apple2eu-character.rom", "342-0133-a.chr", NULL };
static const char *const romDisk[]  = { "AppleIIe_DiskII.rom", "disk2-16boot.rom", "341-0027-a.p5", "DISK2.rom", NULL };

static int a2Missing(const char *what, const char *const *names)
{
    con_init(40);
    pkTitle(" Apple IIe: a ROM is missing", " A key or the fire button: the menu");
    con_at(0, 2);
    con_printf("%s, one of:\n", what);
    for (int i = 0; names[i] != NULL; i++)
        con_printf("  %s\n", names[i]);
    con_printf("\nin plugins/apple2e/, the folder of\nthis .nap, or apple2/ next to it.\n");
    con_show();
    key_any();
    return 0;
}

NAPP_MAIN
{
    napp_init(api);
    // Everything from the start (the PC build keeps what it had).
    memset(a2Main, 0, sizeof(a2Main));
    memset(a2Aux, 0, sizeof(a2Aux));
    memset(a2Drv, 0, sizeof(a2Drv));
    lbWork = lbFile[0] = lbFile[1] = NULL;
    lbAt = 0;
    lbGo = lbHave = false;
    memset(physRegKnown, 0, sizeof(physRegKnown));
    memset(physPal, 0xFF, sizeof(physPal));
    a2Key = 0; a2Strobe = false; a2Held = 0; a2Cyc = 0; a2KeyUntil = 0;
    a2YesHeld = a2NoHeld = false;
    a2Caps = true;
    memset(a2Btn, 0, sizeof(a2Btn));
    dkSel = dkPhases = 0; dkMotor = dkQ6 = dkQ7 = dkShifting = false;
    dkOffAt = 0;
    vMode = VM_NONE; vFrames = 0; spCount = 0; spP1 = spP2 = 0;
    vF18 = napp->vdp != NAPP_VDP_TMS;
    for (int i = 0; i < 2; i++)
    {
        a2Drv[i].track = -1;
        a2Drv[i].half  = 0;
    }
    memset(dkRead, 0xFF, sizeof(dkRead));
    for (int i = 0; i < 64; i++)
        dkRead[dkWrite[i]] = (uint8_t)i;
    for (int m = 0; m < 128; m++)
    {
        uint8_t v = 0;
        for (int j = 0; j < 6; j++)
            if ((m >> j) & 1)
                v |= (uint8_t)(0x80 >> j);
        vSix[m] = v;
    }
    cInitTables();

    napp_strlcpy(a2Own, napp->path, sizeof(a2Own));
    if (strrchr(a2Own, '.') != NULL && strrchr(a2Own, '.') > strrchr(a2Own, '/'))
        *strrchr(a2Own, '.') = 0;
    napp_strlcpy(a2Dir, napp->path, sizeof(a2Dir));
    char *slash = strrchr(a2Dir, '/');
    if (slash != NULL)
        *slash = 0;
    else
        a2Dir[0] = 0;

    a2Rom     = napp_alloc(0x4000);
    a2Chr     = napp_alloc(0x1000);
    a2DiskRom = napp_alloc(256);
    dkBuf[0]  = napp_alloc(DK_TRACKS * DK_NIB);
    dkBuf[1]  = napp_alloc(DK_TRACKS * DK_NIB);
    dkZip     = napp_alloc(DK_ZIP_MAX);
    a2PsramBox.RAM = napp_alloc(64 * 1024);             // NabuPic.inl's work.
    vtPat   = napp_alloc(VT_BYTES);
    vtCol   = napp_alloc(VT_BYTES);
    vtPatOn = napp_alloc(VT_BYTES);
    vtColOn = napp_alloc(VT_BYTES);
    a2Vdp._z80PSRAM = &a2PsramBox;
    pkEnt = napp_alloc(sizeof(t_NappDirEnt) * PK_MAX);
    if (a2Rom == NULL || pkEnt == NULL || a2PsramBox.RAM == NULL || dkZip == NULL || vtColOn == NULL)
        return 0;
    if (romFind(romMain, a2Rom, 0x4000) != 0x4000)
        return a2Missing("The Apple IIe's 16K ROM", romMain);
    if (romFind(romChars, a2Chr, 0x1000) != 0x1000)
        return a2Missing("Its characters (4K)", romChars);
    if (romFind(romDisk, a2DiskRom, 256) != 256)
        a2DiskRom = NULL;                               // No Disk II.
    a2Cmos = a2Rom[0x3BC0] == 0xE0;                     // FBC0: E0 enhanced (65C02), EA not.

#ifdef NAPP_HOST
    {                                                   // The disk's sectors there and back (the tests read the log).
        static uint8_t sec[256], back[256], nib[400];
        for (int i = 0; i < 256; i++)
            sec[i] = (uint8_t)(i * 7 + 3);
        dkEncode(nib, 0, sec);
        napp->log(dkDecode(nib, back) && memcmp(sec, back, 256) == 0 ? "apple2e: 6&2 ok" : "apple2e: 6&2 BAD");
    }
#endif

    // The first disk: the one the menu opened it for, or else asked for.
    con_init_menu(80);                                  // 40 on a TMS9918A.
    const char *file = napp->size >= offsetof(t_NappApi, file) + sizeof(napp->file) && napp->file != NULL ? napp->file : "";
    napp_strlcpy(pkDir, file[0] != 0 ? file : a2Dir, sizeof(pkDir));
    if (file[0] != 0)
    {
        char *s = strrchr(pkDir, '/');
        if (s != NULL)
            *s = 0;
        else
            pkDir[0] = 0;
    }
    if (a2DiskRom != NULL || file[0] != 0)              // A hard disk needs no Disk II.
    {
        char err[64];
        if (file[0] == 0 || !dkLoad(0, file, err, sizeof(err)))
        {
            int r = pkChoose(0, pkDir);
            if (r < 0)
                return 0;
        }
    }

    a2Green = napp_cfg_get("green", 0) != 0;            // apple2e.cfg, next to the .nap.
    sndInit();
    a2PowerOn();
    vMode = VM_NONE;
    napp_shot(vShot);
    uint64_t t0 = napp->micros(), frames = 0;
    uint64_t base = a2Cyc - a2Cyc % A2_FRAME;           // The frame's first cycle: its lines end at base + 65 n,
    napp->log(a2Cmos ? "apple2e: running (65C02)" : "apple2e: running (6502)");   // not where the last
    for (;;)                                            // instruction ran past (that adds up: 3.7% fast).
    {
        if (a2Cyc - base > A2_FRAME)                    // After the menu (a frame cut short), or the like. On a
            base = a2Cyc - a2Cyc % A2_FRAME;            // whole frame: a2InVbl() is a2Cyc % A2_FRAME.
        sdAnchor(base, t0 + frames * A2_FRAME_US);
        a2Joy();
        a2Btn[0] = a2Btn[0] || a2YesHeld;
        a2Btn[1] = a2Btn[1] || a2NoHeld;
        bool menu = false;
        for (int l = 0; l < A2_LINES; l++)
        {
            a2Run(base + (uint64_t)(l + 1) * A2_LINE);
            if (l == 192)
                vFrame();
            if (l % 131 == 130)
                sndWindow();
#ifdef NAPP_HOST
            napp->idle();
#else
            if ((l & 15) == 15)
                napp->idle();
#endif
            menu = a2Keys() || menu;
        }
        if (napp_help_asked() || lbExit())              // TV/NABU, as every plugin's menu key: this menu.
            menu = true;
        if (menu)
        {
            sndAy(8, 0);
            sndOn   = false;
            sdFlush = true;
            dkFlush(&a2Drv[0]);
            dkFlush(&a2Drv[1]);
            if (vMode != VM_TEXT40 && vMode != VM_TEXT80)
            {
                if (vF18)                               // As the firmware's NabuF18A_Restore, and the GPU stopped
                {                                       // (a PICO9918's high resolution runs one at 0800h).
                    (void)napp->in(NABU_IO_VDP_CTRL);
                    f18Unlock(&a2Vdp);
                    vReg(50, 0);
                    vReg(56, 0);
                    for (uint8_t r = 24; r <= 29; r++)
                        vReg(r, 0);
                    vReg(51, 32);
                    vReg(15, 0);
                }
                vText(40);                              // From graphics: NabuPic's GPU, ECM, palette off first.
            }
            con_init_menu(80);
            int quit = a2Menu();
            if (quit == 1)
                break;
            if (quit == 2)                              // Power off and on.
            {
                memset(a2Main, 0, sizeof(a2Main));
                memset(a2Aux, 0, sizeof(a2Aux));
                a2PowerOn();
            }
            t0     = napp->micros();
            frames = 0;
            continue;
        }
        base += A2_FRAME;
        frames++;
        uint64_t due = t0 + frames * A2_FRAME_US, now = napp->micros();
        if (now > due + 100000)                         // Far behind: from now (what is to play, not).
        {
            sdFlush = true;
            t0     = now;
            frames = 0;
        }
        while (napp->micros() < due)
        {
            if (vMode == VM_TMSGFX)                     // The TMS9918A's picture, while it would wait.
                vtPump(napp->micros() + 1000 < due ? napp->micros() + 1000 : due);
            napp->idle();
        }
    }
    dkFlush(&a2Drv[0]);
    dkFlush(&a2Drv[1]);
    if (sdTimer >= 0)
        napp_timer_stop(sdTimer);
    sndAy(8, 0);
    return 0;
}
