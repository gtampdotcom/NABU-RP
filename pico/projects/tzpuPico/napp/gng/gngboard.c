// gngboard.c - the board of Ghosts'n Goblins (Capcom, 1985), for NabuGng.c: a 6809 at 1.5 MHz (vectrex/'s), a Z80 at 3 MHz
// for the sound (galaga/'s, which is MAME's), a background of 16 x 16 tiles that scrolls, 128 sprites, a layer of characters, two
// YM2203s. Nothing of the NABU is in here: it runs alone on a PC too.
// How the board works is as in MAME's gng.cpp (BSD 3-Clause; Pierpaolo Prazzoli and others).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define GNG_LINES       262                             // A picture's lines, of 96 cycles of the 6809 and 192 of the Z80.
#define GNG_H           224                             // Those that are seen.
#define GNG_SET         0x50000                         // Bytes of the set: gngSet.
#define GNG_GFX         0x40000                         // Bytes of the graphics made of them.
#define GNG_IRQ         12500                           // The Z80's interrupt: 240 a second.

#define GNG_FAST        96

#ifndef GNG_HOT
#define GNG_HOT
#endif

typedef struct
{
    uint8_t  reg[256], at;
    uint8_t  key[3];                                    // A channel's operators that are on.
    uint8_t  struck[3];                                 // It was turned on since the driver looked.
} t_GngYm;

typedef struct
{
    uint8_t  fast[GNG_FAST][256];                       // Pages of the set that are read the most (gngOften).
    uint8_t  ram[0x3000];                               // The 6809's 0000-2FFF: sprites at 1E00, characters at 2000, the background at 2800,
    uint8_t  sram[0x800];                               // and the Z80's C000-C7FF.
    uint8_t  spr[0x200];                                // The sprites as they are shown: a picture late.
    uint8_t  pal[2][256];
    uint8_t  scroll[4], latch[8], sound, bank;
    uint8_t  in[5];                                     // 3000-3004.
    bool     rgbNew, zOn;
    uint16_t rgb[192];                                  // 0RGB: the background's 64, the sprites', the characters'.
    int32_t  owedM, owedS, irqIn;
    uint32_t frames;
    uint16_t idleM;                                     // Where the 6809 waits for work (0: not known),
    bool     idleS;                                     // and if the Z80's loop is where it was.
    uint8_t  charAny[128];                              // Characters that are not empty, a bit each.
    const uint8_t  *set;                                // The programs, 256 bytes a page: 4000-FFFF (bank 4 first), banks 0-3, the Z80's.
    const uint8_t  *at[0x1C0];                          // Where a page is: in fast, or in the set.
    const uint32_t *tile, *obj, *chr;                   // 4 bits a dot, the first lowest: 32, 32 and 8 words each.
    t_GngYm  ym[2];
} t_Gng;
static t_Gng gng;

// ---------------------------------------------------------------------------
// The 6809
// ---------------------------------------------------------------------------
typedef struct {
    uint16_t pc, x, y, u, s;
    uint8_t a, b, dp, cc;
    union {
        struct {
            uint8_t irq, firq, nmi;
            uint8_t wait;
        };
        uint32_t pending;
    };
    uint8_t wofs;
    int32_t icount;
    uint64_t end;
} m6809_t;
static inline uint64_t m6809_now(const m6809_t *c) { return c->end - (uint64_t)(int64_t)c->icount; }
enum { CC_C = 1, CC_V = 2, CC_Z = 4, CC_N = 8, CC_I = 0x10, CC_H = 0x20, CC_F = 0x40, CC_E = 0x80 };
#define NZ1(i)  ((i) & 0x80 ? CC_N : (i) == 0 ? CC_Z : 0)
#define NZ4(i)  NZ1(i), NZ1((i) + 1), NZ1((i) + 2), NZ1((i) + 3)
#define NZ16(i) NZ4(i), NZ4((i) + 4), NZ4((i) + 8), NZ4((i) + 12)
#define NZ64(i) NZ16(i), NZ16((i) + 16), NZ16((i) + 32), NZ16((i) + 48)
static uint8_t m6809_nz[256] = { NZ64(0), NZ64(64), NZ64(128), NZ64(192) };

static m6809_t        gngCpu;
static const uint8_t *gngPage[256];                     // NULL: gngRdSlow().

static GNG_HOT uint8_t gngRdSlow(uint16_t a);
static GNG_HOT void    gngWrSlow(uint16_t a, uint8_t d);
static inline uint8_t gngRd(uint16_t a)
{
    const uint8_t *p = gngPage[a >> 8];
    return __builtin_expect(p != NULL, 1) ? p[a & 255] : gngRdSlow(a);
}
static inline void gngWr(uint16_t a, uint8_t d)
{
    if (__builtin_expect(a < 0x3000, 1))
        gng.ram[a] = d;
    else
        gngWrSlow(a, d);
}
#define M6809_HOT       GNG_HOT
#define M6809_NAME      gng6809
#define M6809_RD(a)     gngRd(a)
#define M6809_WR(a, v)  gngWr(a, v)
#include "vectrex/Nabu6809.inl"
// (Its short names are those of the Z80's too.)
#undef RD
#undef WR
#undef FETCH
#undef RD16
#undef WR16
#undef IMM8
#undef IMM16
#undef D
#undef SET_D

// ---------------------------------------------------------------------------
// The Z80
// ---------------------------------------------------------------------------
static GNG_HOT uint8_t gngSoundRd(uint16_t a);
static GNG_HOT void    gngSoundWr(uint16_t a, uint8_t d);
static GNG_HOT int     gngVector(void);
#define GZ80_CPUS            1
#define GZ80_RD(cpu, a)      gngSoundRd(a)
#define GZ80_WR(cpu, a, d)   gngSoundWr(a, d)
#define GZ80_IRQ_VECTOR(cpu) gngVector()
#define GZ80_NO_TRACE        1
// It waits for its interrupt in EI / JR to itself: the turns that a run has room for at once.
static inline void gngIdleS(int cpu);
#define GZ80_IDLE_IF(cpu, pc) ((pc) == 0x010B)
#define GZ80_IDLE(cpu, pc)   gngIdleS(cpu)
#define GZ80_COMPACT         1
#if defined(__arm__) && !defined(PICO_ON_DEVICE)        // In SRAM (its GZ80_HOT).
#define PICO_ON_DEVICE       1
#include "galaga/galaga/z80/gz80.c"
#undef PICO_ON_DEVICE
#else
#include "galaga/galaga/z80/gz80.c"
#endif

static inline void gngIdleS(int cpu)
{
    if (gng.idleS)
        gz80_idle_skip(cpu, 16, 2, 1 << 20);
}

static void gngYmReset(void)
{
    memset(gng.ym, 0, sizeof(gng.ym));
    for (int i = 0; i < 2; i++)
        gng.ym[i].reg[7] = 0x3F;
}

static GNG_HOT void gngYmWr(t_GngYm *y, int a, uint8_t d)
{
    if (a == 0)
    {
        y->at = d;
        return;
    }
    y->reg[y->at] = d;
    if (y->at == 0x28 && (d & 3) < 3)
    {
        if (d >> 4 & ~y->key[d & 3])
            y->struck[d & 3] = 1;
        y->key[d & 3] = d >> 4;
    }
}

static GNG_HOT uint8_t gngSoundRd(uint16_t a)
{
    return a == 0xC800 ? gng.sound : 0;
}

static GNG_HOT void gngSoundWr(uint16_t a, uint8_t d)
{
    if ((a & 0xFFFC) == 0xE000)
        gngYmWr(&gng.ym[a >> 1 & 1], a & 1, d);
}

static GNG_HOT int gngVector(void)
{
    gz80_set_irq(0, 0);
    return 0xFF;
}

// ---------------------------------------------------------------------------
// The 6809's memory
// ---------------------------------------------------------------------------
static GNG_HOT void gngBank(uint8_t d)
{
    int b = d == 4 ? 0 : 0xC0 + 0x20 * (d & 3);
    gng.bank = d;
    for (int p = 0; p < 0x20; p++)
        gngPage[0x40 + p] = gng.at[b + p];
}

static GNG_HOT uint8_t gngRdSlow(uint16_t a)
{
    if (a >= 0xFF00)
    {
        if (a == 0xFFF8)                                // The interrupt is taken.
            gngCpu.irq = 0;
        return gng.set[a - 0x4000];
    }
    return a >= 0x3000 && a <= 0x3004 ? gng.in[a & 7] : 0;
}

static GNG_HOT void gngColour(int i)
{
    if (i >= 192)
        return;
    gng.rgb[i] = (uint16_t)(gng.pal[0][i] << 4 | gng.pal[1][i] >> 4);
    gng.rgbNew = true;
}

static GNG_HOT void gngWrSlow(uint16_t a, uint8_t d)
{
    switch (a >> 8)
    {
        case 0x38: case 0x39:                           // RG, and B.
            if (gng.pal[a >> 8 & 1][a & 255] != d)
            {
                gng.pal[a >> 8 & 1][a & 255] = d;
                gngColour(a & 255);
            }
            break;
        case 0x3A:
            gng.sound = d;
            break;
        case 0x3B:
            if (a >= 0x3B08 && a <= 0x3B0B)
                gng.scroll[a & 3] = d;
            break;
        case 0x3D:
            if (a > 0x3D07)
                break;
            gng.latch[a & 7] = d & 1;
            if ((a & 7) == 1)                           // The Z80 runs, or is held.
            {
                bool on = d & 1;
                if (on && !gng.zOn)
                    gz80_reset(0);
                if (!on)
                    gngYmReset();
                gng.zOn = on;
            }
            break;
        case 0x3E:
            gngBank(d);
            break;
        default:
            break;
    }
}

// The end of a picture's lines: the sprites are taken, the 6809's interrupt.
static GNG_HOT void gngBlank(void)
{
    gng.frames++;
    memcpy(gng.spr, gng.ram + 0x1E00, sizeof(gng.spr));
    gngCpu.irq = 1;
}

// The 6809 waits for work in LDX <12 / LDD ,X / ASLA / BCC (there is some) / BRA. Only its interrupt can make some.
static inline bool gngWaits(void)
{
    if (gng.idleM == 0 || (uint16_t)(gngCpu.pc - gng.idleM) > 7 || gngCpu.irq || (gngCpu.cc & CC_I))
        return false;
    uint16_t dp = (uint16_t)(gngCpu.dp << 8), x = (uint16_t)(gngRd(dp | 0x12) << 8 | gngRd(dp | 0x13));
    return gngCpu.x == x && (gngRd(x) & 0x80);
}

static GNG_HOT void gngLine(void)
{
    gng.owedM += 96;
    if (gngWaits())
        gng.owedM = 0;
    else if (gng.owedM > 0)
    {
        uint64_t was = m6809_now(&gngCpu);
        gng6809_run(&gngCpu, gng.owedM);
        gng.owedM -= (int32_t)(m6809_now(&gngCpu) - was);
    }
    gng.irqIn -= 192;
    if (gng.irqIn <= 0)
    {
        gng.irqIn += GNG_IRQ;
        if (gng.zOn)
            gz80_set_irq(0, 1);
    }
    if (!gng.zOn)
        return;
    gng.owedS += 192;
    if (gng.owedS > 0)
        gng.owedS -= gz80_run(0, gng.owedS);
}

// ---------------------------------------------------------------------------
// The set
// ---------------------------------------------------------------------------
typedef struct { const char *name; uint32_t crc; uint32_t at, size; } t_GngFile;
static const t_GngFile gngSet[] =                       // What the versions share.
{
    { "gg2.bin",  0x615f5b6f, 0x14000, 0x8000 }, { "gg1.bin",  0xecfccf07, 0x1C000, 0x4000 },
    { "gg11.bin", 0xddd56fa9, 0x20000, 0x4000 }, { "gg10.bin", 0x7302529d, 0x24000, 0x4000 }, { "gg9.bin",  0x20035bda, 0x28000, 0x4000 },
    { "gg8.bin",  0xf12ba271, 0x2C000, 0x4000 }, { "gg7.bin",  0xe525207d, 0x30000, 0x4000 }, { "gg6.bin",  0x2d77e9b2, 0x34000, 0x4000 },
    { "gg17.bin", 0x93e50a8f, 0x38000, 0x4000 }, { "gg16.bin", 0x06d7e5ca, 0x3C000, 0x4000 }, { "gg15.bin", 0xbc1fe02d, 0x40000, 0x4000 },
    { "gg14.bin", 0x6aaf12f9, 0x44000, 0x4000 }, { "gg13.bin", 0xe80c3fca, 0x48000, 0x4000 }, { "gg12.bin", 0x7780a925, 0x4C000, 0x4000 },
};
#define GNG_VERS        7
static const t_GngFile gngMain[GNG_VERS][5] =           // The program: MAME's gng, gnga, gngc, gngt, makaimur, makaimurc, makaimurg.
{
    { { "gg4.bin", 0x66606beb, 0, 0x4000 }, { "gg3.bin", 0x9e01c65e, 0x4000, 0x8000 }, { "gg5.bin", 0xd6397b2b, 0xC000, 0x8000 } },
    { { "gng.n10", 0x60343188, 0, 0x4000 }, { "gng.n9", 0xb6b91cfb, 0x4000, 0x4000 }, { "gng.n8", 0xa5cfa928, 0x8000, 0x4000 },
      { "gng.n13", 0xfd9a8dda, 0xC000, 0x4000 }, { "gng.n12", 0x13cf6238, 0x10000, 0x4000 } },
    { { "mm_c_04", 0x4f94130f, 0, 0x4000 }, { "mm_c_03", 0x1def138a, 0x4000, 0x8000 }, { "mm_c_05", 0xed28e86e, 0xC000, 0x8000 } },
    { { "mmt04d.10n", 0x652406f6, 0, 0x4000 }, { "mmt03d.8n", 0xfb040b42, 0x4000, 0x8000 }, { "mmt05d.13n", 0x8f7cff61, 0xC000, 0x8000 } },
    { { "10n.rom", 0x81e567e0, 0, 0x4000 }, { "8n.rom", 0x9612d66c, 0x4000, 0x8000 }, { "12n.rom", 0x65a6a97b, 0xC000, 0x8000 } },
    { { "mj04c.bin", 0x1294edb1, 0, 0x4000 }, { "mj03c.bin", 0xd343332d, 0x4000, 0x8000 }, { "mj05c.bin", 0x535342c2, 0xC000, 0x8000 } },
    { { "mj04g.bin", 0x757c94d3, 0, 0x4000 }, { "mj03g.bin", 0x61b043bb, 0x4000, 0x8000 }, { "mj05g.bin", 0xf2fdccf5, 0xC000, 0x8000 } },
};
static const t_GngFile gngOther[2] =                    // The Japanese versions' own sprites, in place of gg17 and gg14.
    { { "gng13.n4", 0x4613afdc, 0x38000, 0x4000 }, { "gng16.l4", 0x608d68d5, 0x44000, 0x4000 } };

static void gngGfx(const uint8_t *set, uint32_t *out)
{
    const uint8_t *c = set + 0x1C000, *t = set + 0x20000, *s = set + 0x38000;
    uint32_t      *tile = out, *obj = tile + 1024 * 32, *chr = obj + 768 * 32;
    memset(gng.charAny, 0, sizeof(gng.charAny));
    for (int i = 0; i < 1024 * 8; i++)
    {
        uint32_t v = 0;
        for (int x = 0; x < 8; x++)
        {
            uint32_t b = c[i * 2 + (x >> 2)], n = 3 - (x & 3);
            v |= ((b >> n & 1) << 1 | (b >> (n + 4) & 1)) << (x * 4);
        }
        chr[i] = v;
        if (v != 0x33333333)
            gng.charAny[i >> 6] |= (uint8_t)(1 << (i >> 3 & 7));
    }
    for (int i = 0; i < 1024 * 16; i++)
        for (int h = 0; h < 2; h++)
        {
            uint32_t v = 0, at = (uint32_t)(i >> 4) * 32 + (uint32_t)(i & 15) + (uint32_t)h * 16;
            for (int x = 0; x < 8; x++)
            {
                int      n = 7 - x;
                uint32_t p = (uint32_t)((t[0x10000 + at] >> n & 1) << 2 | (t[0x8000 + at] >> n & 1) << 1 | (t[at] >> n & 1));
                if (p != 0 && p != 6)                   // Bit 3: in front of the sprites, where the tile says so.
                    p |= 8;
                v |= p << (x * 4);
            }
            tile[i * 2 + h] = v;
        }
    for (int i = 0; i < 768 * 16; i++)
        for (int h = 0; h < 2; h++)
        {
            uint32_t v = 0, at = (uint32_t)(i >> 4) * 64 + (uint32_t)(i & 15) * 2 + (uint32_t)h * 32;
            for (int x = 0; x < 8; x++)
            {
                uint32_t a = s[at + (uint32_t)(x >> 2)], b = s[0xC000 + at + (uint32_t)(x >> 2)], n = 3 - (x & 3);
                v |= ((b >> n & 1) << 3 | (b >> (n + 4) & 1) << 2 | (a >> n & 1) << 1 | (a >> (n + 4) & 1)) << (x * 4);
            }
            obj[i * 2 + h] = v;
        }
    gng.tile = tile;
    gng.obj  = obj;
    gng.chr  = chr;
}

// The pages (t_Gng's at) with 99.6% of what both read, in the first level and a half: all 80 + 32K do not fit in the SRAM.
static const uint16_t gngOften[GNG_FAST] =
{
    2, 5, 16, 17, 22, 29, 33, 34, 37, 38, 39, 40, 41, 48, 49, 50, 57, 64, 65, 66, 67, 70, 71, 76, 77, 78, 79,
    80, 81, 82, 83, 84, 85, 86, 87, 88, 90, 92, 93, 94, 95, 96, 100, 101, 103, 104, 118, 119, 120, 146, 147,
    148, 157, 158, 159, 162, 163, 164, 166, 167, 169, 170, 171, 172, 173, 174, 175, 176, 177, 179, 180, 181,
    182, 183, 184, 185, 187, 188, 190, 191, 296, 304, 309, 310, 320, 321, 323, 324, 325, 326, 327, 328, 329,
    330, 331, 385
};

// gfx: GNG_GFX bytes. Both stay where they are.
static void gngStart(const uint8_t *set, uint32_t *gfx)
{
    memset(&gng, 0, sizeof(gng));
    memset(&gngCpu, 0, sizeof(gngCpu));
    memset(gng.in, 0xFF, sizeof(gng.in));
    gng.in[3] = 0xDF;                                   // The switches: a coin a game, sound in its show,
    gng.in[4] = 0xFB;                                   // three lives, not lying down.
    gng.set = set;
    for (int i = 0; i < 0x1C0; i++)
        gng.at[i] = set + (i << 8);
    for (int i = 0; i < GNG_FAST; i++)
    {
        memcpy(gng.fast[i], set + (gngOften[i] << 8), 256);
        gng.at[gngOften[i]] = gng.fast[i];
    }
    gngGfx(set, gfx);
    for (int i = 0; i < 256; i++)
    {
        static const uint8_t grey[4] = { 0, 0x55, 0xAA, 0xFF };
        gng.pal[0][i] = gng.pal[1][i] = grey[i & 3];
        gngColour(i);
        gngPage[i] = i < 0x30 ? &gng.ram[i << 8] : i >= 0x60 && i < 0xFF ? gng.at[i - 0x40] : NULL;
        gz80_rd_page[0][i] = i < 0x80 ? gng.at[0x140 + i] : (i & 0xF8) == 0xC0 ? &gng.sram[(i & 7) << 8] : NULL;
        gz80_wr_page[0][i] = (i & 0xF8) == 0xC0 ? &gng.sram[(i & 7) << 8] : NULL;
    }
    static const uint8_t loop[9] = { 0x9E, 0x12, 0xEC, 0x84, 0x48, 0x24, 0xDA, 0x20, 0xF7 };
    for (int i = 0; i < 0x1000 && gng.idleM == 0; i++)
        if (memcmp(set + 0x2000 + i, loop, 9) == 0)
            gng.idleM = (uint16_t)(0x6000 + i);
    gng.idleS = set[0x1410B] == 0xFB && set[0x1410C] == 0x18 && set[0x1410D] == 0xFD;
    gngBank(0);
    gngYmReset();
    gng.irqIn = GNG_IRQ;
    gz80_start(0);
    gz80_reset(0);
    gng6809_reset(&gngCpu);
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static inline uint32_t gngFour(uint32_t v)              // Four dots, a byte each.
{
    return (v & 0xF) | (v & 0xF0) << 4 | (v & 0xF00) << 8 | (v & 0xF000) << 12;
}
static inline uint32_t gngTurn(uint32_t v)              // Eight dots from right to left.
{
    v = __builtin_bswap32(v);
    return (v >> 4 & 0x0F0F0F0F) | (v & 0x0F0F0F0F) << 4;
}

// All of it: 224 lines of 256 numbers of gng.rgb, a line every pitch bytes.
static GNG_HOT void gngPicture(uint8_t *to, int pitch)
{
    const uint8_t *ram = gng.ram;
    const int sx = gng.scroll[0] | (gng.scroll[1] & 1) << 8, sy = gng.scroll[2] | (gng.scroll[3] & 1) << 8;

    // The background. Bit 7: this dot is in front of the sprites.
    for (int y = 0; y < GNG_H; y++)
    {
        int      v = (y + 16 + sy) & 511, u = sx, skip = u & 15;
        uint32_t line[(256 + 16) / 4], *o = line;
        for (int c = 0; c < 17; c++, u += 16, o += 4)
        {
            int      at = (u >> 4 & 31) << 5 | v >> 4, attr = ram[0x2C00 + at], row = attr & 0x20 ? 15 - (v & 15) : v & 15;
            const uint32_t *t = &gng.tile[(ram[0x2800 + at] | (attr & 0xC0) << 2) * 32 + row * 2];
            uint32_t a = t[0], b = t[1], col = (uint32_t)(attr & 7) * 0x08080808u;
            if (attr & 0x10)
            {
                uint32_t w = gngTurn(a);
                a = gngTurn(b);
                b = w;
            }
            uint32_t p[4] = { gngFour(a), gngFour(a >> 16), gngFour(b), gngFour(b >> 16) };
            if (attr & 8)
                for (int i = 0; i < 4; i++)
                    o[i] = (p[i] & 0x07070707) | (p[i] & 0x08080808) << 4 | col;
            else
                for (int i = 0; i < 4; i++)
                    o[i] = (p[i] & 0x07070707) | col;
        }
        memcpy(to + y * pitch, (const uint8_t *)line + skip, 256);
    }

    // The sprites: the first is in front.
    for (int n = 0x1FC; n >= 0; n -= 4)
    {
        const uint8_t *s = &gng.spr[n];
        int  attr = s[1], left = s[3] - ((attr & 1) << 8), top = s[2] - 16, code = s[0] | (attr << 2 & 0x300);
        if (code >= 768 || top <= -16 || top >= GNG_H || left <= -16)
            continue;
        const uint32_t *t = &gng.obj[code * 32];
        uint8_t col = (uint8_t)(0x40 | (attr & 0x30));
        for (int y = top < 0 ? -top : 0; y < 16 && top + y < GNG_H; y++)
        {
            const uint32_t *r = &t[(attr & 8 ? 15 - y : y) * 2];
            uint8_t *o = to + (top + y) * pitch + left;
            for (int h = 0; h < 2; h++, o += 8)
            {
                uint32_t v = attr & 4 ? gngTurn(r[1 - h]) : r[h];
                if (v == 0xFFFFFFFF)
                    continue;
                for (int x = 0; x < 8; x++, v >>= 4)
                {
                    int at = left + h * 8 + x;
                    if ((v & 15) != 15 && (unsigned)at < 256 && !(o[x] & 0x80))
                        o[x] = (uint8_t)(col | (v & 15));
                }
            }
        }
    }

    // The characters.
    for (int r = 0; r < GNG_H / 8; r++)
    {
        uint8_t *line = to + r * 8 * pitch;
        for (int y = 0; y < 8; y++)
        {
            uint8_t *o = line + y * pitch;
            for (int x = 0; x < 256; x += 4)
            {
                uint32_t w;
                memcpy(&w, o + x, 4);
                w &= 0x7F7F7F7F;
                memcpy(o + x, &w, 4);
            }
        }
        for (int c = 0; c < 32; c++)
        {
            int at = (r + 2) * 32 + c, attr = ram[0x2400 + at], code = ram[0x2000 + at] | (attr & 0xC0) << 2;
            if (!(gng.charAny[code >> 3] & 1 << (code & 7)))
                continue;
            const uint32_t *t = &gng.chr[code * 8];
            uint8_t col = (uint8_t)(0x80 | (attr & 15) << 2);
            for (int y = 0; y < 8; y++)
            {
                uint8_t *o = line + y * pitch + c * 8;
                uint32_t v = t[attr & 0x20 ? 7 - y : y];
                if (attr & 0x10)
                    v = gngTurn(v);
                for (int x = 0; x < 8; x++, v >>= 4)
                    if ((v & 15) != 3)
                        o[x] = (uint8_t)(col | (v & 3));
            }
        }
    }
}
