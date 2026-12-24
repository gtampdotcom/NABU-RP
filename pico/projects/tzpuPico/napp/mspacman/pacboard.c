// pacboard.c - the Pac-Man board and the board that Ms. Pac-Man adds to it, for NabuPac.c: a Z80 of 3.072 MHz (galaga/'s, which is
// MAME's), 36 x 28 characters and eight sprites on a monitor that stands on its side, three voices. Nothing of the NABU is in here:
// it runs alone on a PC too.
// How the board works, and how Ms. Pac-Man's three ROMs are wired, is as in MAME's pacman.cpp (BSD 3-Clause; Nicola Salmoria,
// David Haywood and others).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define PAC_W           224                             // As it is seen, upright.
#define PAC_ROWS        36                              // Of 8 lines.
#define PAC_FRAME       50688                           // Cycles: 264 lines of 192.
#define PAC_SET         0x8820                          // Bytes of the set: pacSet.

#ifndef PAC_HOT
#define PAC_HOT
#endif

typedef struct
{
    uint8_t own[0x4000];                                // Pac-Man's, at 0000 and at 8000,
    uint8_t add[0x8000];                                // and Ms. Pac-Man's, 0000-3FFF and 8000-BFFF.
    uint8_t ram[0x1000];                                // 4000-4FFF.
    uint8_t spr[16], wsg[32], latch[8];
    uint8_t in0, in1, dsw;
    uint8_t vector, bank, dog;
    bool    ms;
    uint32_t frames, resets;
    int32_t owed;
    uint8_t chr[256][64], obj[64][256];                 // 0-3 a dot, upright.
    uint8_t look[128];                                  // A dot of a colour: 0-15.
    uint16_t rgb[16];
} t_Pac;
static t_Pac pac;

static PAC_HOT uint8_t pacRd(uint16_t a);
static PAC_HOT void    pacWr(uint16_t a, uint8_t d);
static PAC_HOT int     pacVector(void);
#define GZ80_CPUS            1
#define GZ80_RD(cpu, a)      pacRd(a)
#define GZ80_WR(cpu, a, d)   pacWr(a, d)
#define GZ80_OUT(cpu, p, d)  (((p) & 0xFF) == 0 ? (void)(pac.vector = (d)) : (void)0)
#define GZ80_IRQ_VECTOR(cpu) pacVector()
#define GZ80_NO_TRACE        1
#define GZ80_COMPACT         1
#if defined(__arm__) && !defined(PICO_ON_DEVICE)        // The Z80 in SRAM (its GZ80_HOT): there is room for it.
#define PICO_ON_DEVICE       1
#include "galaga/galaga/z80/gz80.c"
#undef PICO_ON_DEVICE
#else
#include "galaga/galaga/z80/gz80.c"
#endif

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
// Reading some places turns Ms. Pac-Man's ROMs on or off: the pages that have one are read by pacRd().
static bool pacTrapPage(int p)
{
    return p == 0x00 || p == 0x03 || p == 0x16 || p == 0x21 || p == 0x3F || p == 0x80 || p == 0x97;
}

static PAC_HOT void pacBank(int bank)
{
    pac.bank = (uint8_t)bank;
    for (int p = 0; p < 0x40; p++)
    {
        gz80_rd_page[0][p]        = pac.ms && pacTrapPage(p) ? NULL : bank ? &pac.add[p << 8] : &pac.own[p << 8];
        gz80_rd_page[0][p | 0x80] = pac.ms && pacTrapPage(p | 0x80) ? NULL : bank ? &pac.add[0x4000 | (p << 8)] : &pac.own[p << 8];
    }
}

static PAC_HOT uint8_t pacRd(uint16_t a)
{
    if (!(a & 0x4000))
    {
        if (pac.ms)
        {
            switch (a & 0xFFF8)
            {
                case 0x0038: case 0x03B0: case 0x1600: case 0x2120: case 0x3FF0: case 0x8000: case 0x97F0:
                    if (pac.bank != 0)
                        pacBank(0);
                    break;
                case 0x3FF8:
                    if (pac.bank != 1)
                        pacBank(1);
                    break;
                default:
                    break;
            }
        }
        return pac.bank ? pac.add[(a & 0x3FFF) | (a >> 15 << 14)] : pac.own[a & 0x3FFF];
    }
    if (!(a & 0x1000))                                  // 4800-4BFF: nothing there.
        return (a & 0xC00) == 0x800 ? 0xBF : pac.ram[a & 0xFFF];
    switch (a & 0xC0)
    {
        case 0x00: return pac.in0;
        case 0x40: return pac.in1;
        case 0x80: return pac.dsw;
        default:   return 0xFF;
    }
}

static PAC_HOT void pacWr(uint16_t a, uint8_t d)
{
    if (!(a & 0x4000))
        return;
    if (!(a & 0x1000))
    {
        pac.ram[a & 0xFFF] = d;
        return;
    }
    a &= 0xFF;
    if (a < 0x40)
    {
        pac.latch[a & 7] = d & 1;
        if ((a & 7) == 0 && !(d & 1))
            gz80_set_irq(0, 0);
    }
    else if (a < 0x60)
        pac.wsg[a & 31] = d & 15;
    else if (a < 0x70)
        pac.spr[a & 15] = d;
    else if (a >= 0xC0)
        pac.dog = 0;
}

static PAC_HOT int pacVector(void)
{
    gz80_set_irq(0, 0);
    return pac.vector;
}

static void pacReset(void)
{
    memset(pac.latch, 0, sizeof(pac.latch));
    pac.dog = 0;
    pacBank(pac.ms);
    gz80_set_irq(0, 0);
    gz80_reset(0);
}

// A picture's time, from its end to the next one's: the interrupt first.
static PAC_HOT void pacBlank(void)
{
    pac.frames++;
    if (++pac.dog >= 16)                                // Nobody has fed it.
    {
        pac.resets++;
        pacReset();
    }
    if (pac.latch[0])
        gz80_set_irq(0, 1);
}

static PAC_HOT void pacRun(int cycles)
{
    pac.owed += cycles;
    if (pac.owed > 0)
        pac.owed -= gz80_run(0, pac.owed);
}

// ---------------------------------------------------------------------------
// The set
// ---------------------------------------------------------------------------
static const struct { const char *name; uint32_t crc; uint16_t at, size; } pacSet[] =
{
    { "pacman.6e",  0xc1e6ab10, 0x0000, 0x1000 }, { "pacman.6f",  0x1a6fb2d4, 0x1000, 0x1000 }, { "pacman.6h", 0xbcdd1beb, 0x2000, 0x1000 },
    { "pacman.6j",  0x817d94e3, 0x3000, 0x1000 }, { "82s123.7f",  0x2fc650bd, 0x4000, 0x0020 }, { "82s126.4a", 0x3eb3a8e4, 0x4020, 0x0100 },
    { "82s126.1m",  0xa9cc86bf, 0x4120, 0x0100 },
    { "u5",         0xf45fbbcd, 0x4220, 0x0800 }, { "u6",         0xa90e7000, 0x4A20, 0x1000 }, { "u7",        0xc82cd714, 0x5A20, 0x1000 },
    { "5e",         0x5c281d01, 0x6A20, 0x1000 }, { "5f",         0x615af909, 0x7A20, 0x1000 },
};
static const struct { const char *name; uint32_t crc; uint16_t at, size; } pacOwn[2] =         // Pac-Man's, in place of the last two.
    { { "pacman.5e", 0x0c944964, 0x6A20, 0x1000 }, { "pacman.5f", 0x958fedf9, 0x7A20, 0x1000 } };

static uint32_t pacBits(uint32_t v, const uint8_t *from, int n)     // Bit from[0] is the highest.
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++)
        r = r << 1 | (v >> from[i] & 1);
    return r;
}

// Ms. Pac-Man's ROMs have their address and data lines crossed.
static void pacUncross(uint8_t *to, const uint8_t *from, int n, int at, const uint8_t *lines, int nl)
{
    static const uint8_t data[8] = { 0, 4, 5, 7, 6, 3, 2, 1 };
    for (int i = 0; i < n; i++)
        to[i] = (uint8_t)pacBits(from[at + pacBits((uint32_t)i, lines, nl)], data, 8);
}

static void pacRoms(const uint8_t *set)
{
    // Where Ms. Pac-Man's board puts 8 bytes of its own in the place of Pac-Man's: at, and from (8000 on).
    static const uint16_t put[40][2] = {
        { 0x0410, 0x008 }, { 0x08E0, 0x1D8 }, { 0x0A30, 0x118 }, { 0x0BD0, 0x0D8 }, { 0x0C20, 0x120 }, { 0x0E58, 0x168 }, { 0x0EA8, 0x198 }, { 0x1000, 0x020 },
        { 0x1008, 0x010 }, { 0x1288, 0x098 }, { 0x1348, 0x048 }, { 0x1688, 0x088 }, { 0x16B0, 0x188 }, { 0x16D8, 0x0C8 }, { 0x16F8, 0x1C8 }, { 0x19A8, 0x0A8 },
        { 0x19B8, 0x1A8 }, { 0x2060, 0x148 }, { 0x2108, 0x018 }, { 0x21A0, 0x1A0 }, { 0x2298, 0x0A0 }, { 0x23E0, 0x0E8 }, { 0x2418, 0x000 }, { 0x2448, 0x058 },
        { 0x2470, 0x140 }, { 0x2488, 0x080 }, { 0x24B0, 0x180 }, { 0x24D8, 0x0C0 }, { 0x24F8, 0x1C0 }, { 0x2748, 0x050 }, { 0x2780, 0x090 }, { 0x27B8, 0x190 },
        { 0x2800, 0x028 }, { 0x2B20, 0x100 }, { 0x2B30, 0x110 }, { 0x2BF0, 0x1D0 }, { 0x2CC0, 0x0D0 }, { 0x2CD8, 0x0E0 }, { 0x2CF0, 0x1E0 }, { 0x2D60, 0x160 } };
    static const uint8_t l12[12] = { 11, 3, 7, 9, 10, 8, 6, 5, 4, 2, 1, 0 }, l11[11] = { 8, 7, 5, 9, 10, 6, 3, 4, 2, 1, 0 };

    memcpy(pac.own, set, 0x4000);
    uint8_t *m = pac.add;
    memcpy(m, set, 0x3000);
    pacUncross(m + 0x3000, set + 0x5A20, 0x1000, 0, l12, 12);
    pacUncross(m + 0x4000, set + 0x4220, 0x800, 0, l11, 11);
    pacUncross(m + 0x4800, set + 0x4A20, 0x800, 0x800, l12, 12);
    pacUncross(m + 0x5000, set + 0x4A20, 0x800, 0, l12, 12);
    memcpy(m + 0x5800, set + 0x1800, 0x800);
    memcpy(m + 0x6000, set + 0x2000, 0x2000);
    for (int i = 0; i < 40; i++)
        memcpy(m + put[i][0], m + 0x4000 + put[i][1], 8);
}

static uint8_t pacDot(const uint8_t *b, int x)         // Of four in a byte, two bits each.
{
    return (uint8_t)((b[0] >> (7 - x) & 1) << 1 | (b[0] >> (3 - x) & 1));
}

static void pacGfx(const uint8_t *chars, const uint8_t *sprites, const uint8_t *colours, const uint8_t *look)
{
    static const uint8_t quarter[4] = { 8, 16, 24, 0 };
    // The board draws lying on its side: x of its is y here, and its y goes from right to left.
    for (int c = 0; c < 256; c++)
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                pac.chr[c][y * 8 + x] = pacDot(&chars[c * 16 + (7 - x) + (y < 4 ? 8 : 0)], y & 3);
    for (int c = 0; c < 64; c++)
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
            {
                int v = 15 - x;
                pac.obj[c][y * 16 + x] = pacDot(&sprites[c * 64 + (v & 7) + (v & 8) * 4 + quarter[y >> 2]], y & 3);
            }
    for (int i = 0; i < 128; i++)
        pac.look[i] = look[i] & 15;
    for (int i = 0; i < 16; i++)
    {
        int v = colours[i], r = (v & 1) * 0x21 + (v >> 1 & 1) * 0x47 + (v >> 2 & 1) * 0x97, g = (v >> 3 & 1) * 0x21 + (v >> 4 & 1) * 0x47 + (v >> 5 & 1) * 0x97,
            b = (v >> 6 & 1) * 0x51 + (v >> 7 & 1) * 0xAE;
        pac.rgb[i] = (uint16_t)((r + 8) / 17 << 8 | (g + 8) / 17 << 4 | (b + 8) / 17);
    }
}

static void pacStart(const uint8_t *set, bool ms)
{
    memset(&pac, 0, sizeof(pac));
    pac.ms  = ms;
    pac.in0 = pac.in1 = 0xFF;
    pac.dsw = 0xC9;
    pacRoms(set);
    pacGfx(set + 0x6A20, set + 0x7A20, set + 0x4000, set + 0x4020);
    for (int p = 0; p < 256; p++)
    {
        gz80_rd_page[0][p] = NULL;
        gz80_wr_page[0][p] = NULL;
        if ((p & 0x50) == 0x40 && (p & 0x0C) != 0x08)
            gz80_rd_page[0][p] = gz80_wr_page[0][p] = &pac.ram[(p & 0x0F) << 8];
    }
    gz80_start(0);
    pacReset();
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
// Row r's eight lines, as numbers of pac.rgb.
static PAC_HOT void pacRow(int r, uint8_t to[8][PAC_W])
{
    for (int c = 0; c < 28; c++)
    {
        int at = r < 2 ? 0x3DD - c + r * 0x20 : r >= 34 ? 0x1D - c + (r - 34) * 0x20 : (29 - c) * 0x20 + r - 2;
        const uint8_t *from = pac.chr[pac.ram[at]], *look = &pac.look[(pac.ram[0x400 | at] & 31) * 4];
        for (int y = 0; y < 8; y++, from += 8)
        {
            uint8_t *p = &to[y][c * 8];
            for (int x = 0; x < 8; x++)
                p[x] = look[from[x]];
        }
    }
    if (r < 2 || r >= 34)
        return;
    const uint8_t *s = &pac.ram[0xFF0];
    for (int n = 7; n >= 0; n--)                        // The first is in front.
    {
        const uint8_t *look = &pac.look[(s[n * 2 + 1] & 31) * 4];
        int  left = 239 - pac.spr[n * 2] - (n < 3), top = 272 - pac.spr[n * 2 + 1] - r * 8;
        bool fx = s[n * 2] & 2, fy = s[n * 2] & 1;      // The board's y is our x.
        const uint8_t *obj = pac.obj[s[n * 2] >> 2];
        if (top >= 256 - r * 8)                         // It comes in at the other side.
            top -= 256;
        for (int again = 0; again < 2; again++, top += 256)
        {
            for (int y = top < 0 ? 0 : top; y < 8 && y < top + 16; y++)
            {
                const uint8_t *line = &obj[(fy ? 15 - (y - top) : y - top) * 16];
                for (int x = 0; x < 16; x++)
                {
                    uint8_t v = look[line[fx ? 15 - x : x]];
                    if (v != 0 && (unsigned)(left + x) < PAC_W)
                        to[y][left + x] = v;
                }
            }
        }
    }
}
