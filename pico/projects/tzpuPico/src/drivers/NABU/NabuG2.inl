/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuG2.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A plugin's picture on a TMS9918A, when there is no F18A or PICO9918
//
//                  Graphics II, 256x192: each 8 dots of a line in two of its 15 colours, those that most
//                  of them are; a dot of a third colour is the nearer of the two. The driver gives it a
//                  line at a time (g2Put), as the TMS9918A's colours (g2Near). What changes is written a
//                  byte at a time, 8 us apart, at a line (g2Line) and while the driver waits for the next
//                  (g2Wait), so that it is never too soon for the VDP. NabuPic.inl's pictures and NabuNes.c's.
//
//                  Its work, G2_WORK bytes (the driver's, in PSRAM):
//                    0000-2FFF  What the VRAM should have, patterns then colours
//                    3000-5FFF  What it has
//                    6000-6FFF  A colour (0RGB) as the TMS9918A's nearest
//                    7000-70FF  How far one of its colours is from another
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUG2_INL
#define NABUG2_INL

#ifndef G2_HOT
#define G2_HOT(f)           __func_in_RAM(f)            // A driver may have them elsewhere.
#endif
#define G2_WORK             0x7100
#define G2_BYTES            6144
#define G2_COLOURS          0x2000
#define G2_NAMES            0x1800
#define G2_BYTE_US          8
#define G2_LINE_PER         7                           // Bytes at each line of the PC build's (the board's speed).

static uint8_t  *g2Want, *g2Has, *g2Lut, *g2Dist;
static uint16_t  g2At, g2Next, g2Same;
static bool      g2Dirty, g2Addr;
static uint64_t  g2ByteAt;
#ifdef NABU_HOST
static bool      g2Now;                                 // A test's: all of it at once, as the F18A's without NABU_DEFER.
#endif

static void g2Out(t_Z80CPU *cpu, uint16_t port, uint8_t v)
{
    (void)NabuPC_VDP(cpu, false, port, v);
}

static void g2Init(uint8_t *work)
{
    g2Want = work;
    g2Has  = work + 2 * G2_BYTES;
    g2Lut  = work + 4 * G2_BYTES;
    g2Dist = g2Lut + 4096;
    memset(g2Want, 0, 2 * G2_BYTES);
#ifdef NABU_HOST
    g2Now = getenv("NABU_DEFER") == NULL;
#endif
    for (int c = 0; c < 4096; c++)
    {
        int      r = (c >> 8) & 15, g = (c >> 4) & 15, b = c & 15;
        uint32_t best = 0xFFFFFFFF;
        for (int k = 1; k < 16; k++)
        {
            uint16_t t  = tmsColours[k];
            int      dr = r - (int)(t >> 8), dg = g - (int)((t >> 4) & 15), db = b - (int)(t & 15);
            uint32_t d  = (uint32_t)(3 * dr * dr + 4 * dg * dg + 2 * db * db);
            if (d < best)
            {
                best     = d;
                g2Lut[c] = (uint8_t)k;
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
            g2Dist[a * 16 + b] = (uint8_t)(d > 255 ? 255 : d);
        }
    }
}

// The TMS9918A's nearest colour (1-15) to 0RGB.
static inline uint8_t g2Near(uint16_t rgb)
{
    return g2Lut[rgb & 0xFFF];
}

// Graphics II, its VRAM cleared, names 0-255 in each third, no sprites. Then the picture again (after a plugin's menu,
// which has had the VRAM), as it was.
static void g2Start(t_Z80CPU *cpu)
{
    static const uint8_t regs[8] = { 0x02, 0xC0, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };
    memset(g2Has, 0, 2 * G2_BYTES);
    g2Out(cpu, NABU_IO_VDP_CTRL, 0x80);
    g2Out(cpu, NABU_IO_VDP_CTRL, 0x81);
    g2Out(cpu, NABU_IO_VDP_CTRL, 0x00);
    g2Out(cpu, NABU_IO_VDP_CTRL, 0x40);
    for (unsigned a = 0; a < 0x3800; a++)
    {
        uint8_t v = 0;
        if (a >= G2_NAMES && a < G2_NAMES + 768)
            v = (uint8_t)(a - G2_NAMES);
        else if (a == 0x1B00)
            v = 0xD0;
        g2Out(cpu, NABU_IO_VDP_DATA, v);
    }
    for (int i = 0; i < 8; i++)
    {
        g2Out(cpu, NABU_IO_VDP_CTRL, regs[i]);
        g2Out(cpu, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | i));
    }
    g2At = g2Next = g2Same = 0;
    g2Addr   = false;
    g2Dirty  = true;
    g2ByteAt = 0;
}

// Line y (0-191) of the picture: 256 of the TMS9918A's colours (1-15).
static void G2_HOT(g2Put)(int y, const uint8_t *line)
{
    for (int cx = 0; cx < 32; cx++)
    {
        const uint8_t *px = &line[cx * 8];
        uint8_t        n[16] = { 0 }, a = 1, b = 0, pat = 0;
        for (int i = 0; i < 8; i++)
            n[px[i] & 15]++;
        for (int k = 1; k < 16; k++)
            if (n[k] > n[a])
                a = (uint8_t)k;
        for (int k = 1; k < 16; k++)
            if (k != a && n[k] > 0 && (b == 0 || n[k] > n[b]))
                b = (uint8_t)k;
        if (b == 0)
            b = a;
        else
        {
            for (int i = 0; i < 8; i++)
            {
                uint8_t v = px[i] & 15;
                if (v == a || (v != b && g2Dist[v * 16 + a] < g2Dist[v * 16 + b]))
                    pat |= (uint8_t)(0x80 >> i);
            }
        }
        unsigned at  = (unsigned)(((y >> 3) * 32 + cx) * 8 + (y & 7));
        uint8_t  col = (uint8_t)((a << 4) | b);
        if (g2Want[at] != pat || g2Want[G2_BYTES + at] != col)
        {
            g2Want[at]            = pat;
            g2Want[G2_BYTES + at] = col;
            g2Dirty = true;
            g2Same  = 0;
        }
    }
}

// A byte that is not as it should be, into the VRAM. False: there is none.
static bool G2_HOT(g2Send)(t_Z80CPU *cpu)
{
    if (!g2Dirty)
        return false;
    unsigned i = g2At;
    for (int n = 0; n < 512; n++, i++)
    {
        if (i >= 2 * G2_BYTES)
            i = 0;
        if (g2Want[i] == g2Has[i])
        {
            if (++g2Same >= 2 * G2_BYTES)
            {
                g2At    = (uint16_t)i;
                g2Dirty = false;
                return false;
            }
            continue;
        }
        g2Same = 0;
        unsigned a = i < G2_BYTES ? i : G2_COLOURS + i - G2_BYTES;
        if (!g2Addr || g2Next != a)
        {
            g2Out(cpu, NABU_IO_VDP_CTRL, (uint8_t)a);
            g2Out(cpu, NABU_IO_VDP_CTRL, (uint8_t)((a >> 8) | 0x40));
            g2Addr = true;
        }
        g2Out(cpu, NABU_IO_VDP_DATA, g2Want[i]);
        g2Has[i] = g2Want[i];
        g2Next   = (uint16_t)(a + 1);
        g2At     = (uint16_t)(i + 1);
        return true;
    }
    g2At = (uint16_t)i;
    return true;
}

// A picture is done: the PC build's tests have it at once (g2Now).
static void __attribute__((unused)) g2Shown(t_Z80CPU *cpu)
{
#ifdef NABU_HOST
    while (g2Now && g2Send(cpu))
        ;
#else
    (void)cpu;
#endif
}

// At a line: the PC build's share of it; on the board one, if it is time.
static void G2_HOT(g2Line)(t_Z80CPU *cpu)
{
#ifdef NABU_HOST
    for (int i = 0; i < G2_LINE_PER; i++)
        (void)g2Send(cpu);
#else
    uint64_t now = time_us_64();
    if (now >= g2ByteAt && g2Send(cpu))
        g2ByteAt = now + G2_BYTE_US;
#endif
}

#ifndef NABU_HOST
// Waiting for the next line (until due, or limit): bytes meanwhile.
static void G2_HOT(g2Wait)(t_Z80CPU *cpu, uint64_t due, uint64_t limit)
{
    uint64_t now;
    while ((now = time_us_64()) < due && now < limit)
    {
        if (now >= g2ByteAt && g2Send(cpu))
            g2ByteAt = now + G2_BYTE_US;
    }
}
#endif

#endif  // NABUG2_INL
