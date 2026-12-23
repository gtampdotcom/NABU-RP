// mandel.c - a dive into the Mandelbrot set for the NABU picoZ80 as a native program (.nap), a screensaver: put it in the
// menu's screensavers/ folder and choose it in the Settings. It zooms in without a stop, about 100000 times, on a place at
// the set's edge where there is always more to see, its colours going round; then the next place. Any key or a joystick
// moved: back to the menu.
//
// How it zooms smoothly: a picture is worked out twice as fine as it is shown (key[], 256 x 384 points). While the view
// goes from the whole of it to its middle half, which is only a choice of which points to show, the next picture, twice as
// deep, is worked out in the time between frames. Its speed is what the last ones took.
//  - A TMS9918A: Graphics II, each 8 dots of a line in their two commonest colours.
//  - An F18A or a PICO9918: its bitmap layer, 128 x 192 in 16 colours, whose colour registers turn.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"

#define KW          256                         // Points of a picture,
#define KH          384
#define START_W     4.0                         // how wide the first is,
#define LEVELS      17                          // and each half as wide as the one before.
#define FRAC        27                          // The numbers: 4 bits and a sign before the point, 27 after it.
#define LEVEL_MS    5000                        // Twice as deep in this time, or in what the work takes.
#define BMAP        12288                       // The bitmap layer's bytes: 2 dots each.

// Places where a point of the set's edge comes back to itself (Misiurewicz points, worked out with Newton's method): the
// same shapes at every depth, turned and smaller.
static const double places[][2] = {
    { -0.7756837680090538,  0.1364673682946901 },
    { -0.1010963638456222,  0.9562865108091415 },
    { -0.5622026215230372,  0.6428171490727753 },
    { -0.2397161902231344,  0.8455033137002887 },
    {  0.1646797517077920,  0.6303018322724425 },
    { -0.170337, 1.06506 }, { -1.62917, -0.0203968 }, { 0.42884, -0.231345 },   // (These three only near one.)
};
#define PLACES      (int)(sizeof(places) / sizeof(places[0]))

static uint8_t  key[2][KH][KW];                 // 0: in the set; else its colour: how soon a point left it
static uint8_t  bm[BMAP], bmSent[BMAP];
static uint8_t  order[768 / 3];
static uint8_t  shade[1024];                    // The steps to a colour's number: as their logarithm, so that near the edge,
                                                // where they are many and jump, the colours still run into each other.
static int32_t  cr0, ci0, stepR, stepI;         // The picture being worked out: its top left point, and between two,
static int      most, workX, workY;             // the most steps for a point, and where it is.
static int32_t  rowI;

// Of a place's picture so deep.
static void keyStart(int place, int level)
{
    double w = START_W / (double)(1 << level), one = (double)(1 << FRAC);
    stepR = (int32_t)(w / KW * one);
    stepI = stepR / 2;
    cr0   = (int32_t)(places[place][0] * one) - stepR * (KW / 2);
    ci0   = (int32_t)(places[place][1] * one) - stepI * (KH / 2);
    most  = 150 + level * 45;
    workX = workY = 0;
    rowI  = ci0;
}

static uint8_t point(int32_t cr, int32_t ci)
{
    int32_t x = cr, y = ci, sx = 0, sy = 0;
    int     check = 8;
    for (int n = 0; n < most; n++)
    {
        int64_t xx = (int64_t)x * x, yy = (int64_t)y * y;
        if (xx + yy > (int64_t)4 << (2 * FRAC))
            return shade[n];
        y = (int32_t)(((int64_t)x * y) >> (FRAC - 1)) + ci;
        x = (int32_t)((xx - yy) >> FRAC) + cr;
        if (x == sx && y == sy)                 // Where it was: it stays in the set for ever.
            return 0;
        if (n == check)
        {
            sx     = x;
            sy     = y;
            check *= 2;
        }
    }
    return 0;
}

// Works on k until the time is until; true when it is all there.
static bool keyWork(uint8_t k[KH][KW], uint64_t until)
{
    while (workY < KH)
    {
        for (int i = 0; i < 8; i++, workX++)
            k[workY][workX] = point(cr0 + stepR * workX, rowI);
        if (workX == KW)
        {
            workX = 0;
            workY++;
            rowI += stepI;
        }
        if (napp->micros() >= until)
            return workY >= KH;
    }
    return true;
}

// 2 to the f, 0 to 1.
static float two(float f)
{
    return 1 + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * 0.0096181f)));
}

// ---------------------------------------------------------------------------
// The view: k from the whole (zoom 0) to its middle half (1).
// ---------------------------------------------------------------------------
static uint8_t at[W];                           // The point of each dot across.
static uint16_t down[H];

static void viewSet(float zoom, int dots)
{
    float s = 1 / two(zoom);
    for (int x = 0; x < dots; x++)
        at[x] = (uint8_t)(KW / 2 + s * KW * ((float)x + 0.5f - (float)dots / 2) / (float)dots);
    for (int y = 0; y < H; y++)
        down[y] = (uint16_t)(KH / 2 + s * KH * ((float)y + 0.5f - H / 2) / H);
}

static void viewBitmap(uint8_t k[KH][KW])
{
    static uint8_t lut[256];                    // 15 colours, and 0 the set's.
    if (lut[1] == 0)
        for (int i = 1; i < 256; i++)
            lut[i] = (uint8_t)(1 + (i - 1) % 15);
    uint8_t *o = bm;
    for (int y = 0; y < H; y++)
    {
        const uint8_t *r = k[down[y]];
        for (int x = 0; x < 128; x += 2)
            *o++ = (uint8_t)(lut[r[at[x]]] << 4 | lut[r[at[x + 1]]]);
    }
}

// A TMS9918A's rings of 12 colours, one after the other near in hue or brightness.
static const uint8_t rings[][12] = {
    {  4,  5,  7, 15,  7,  5,  4, 13,  9, 11,  9, 13 },
    {  6,  8,  9, 11, 15, 11,  3,  2, 12,  4,  5, 13 },
    {  4,  4,  5,  7, 15, 15, 11, 10,  8,  6,  6, 13 },
    { 12,  2,  3, 11, 15, 14,  7,  5,  4,  4, 13,  6 },
};

static void viewTiles(uint8_t k[KH][KW], int turn, const uint8_t *ring)
{
    static uint8_t mod[256];                    // Which of the 12, 1 on; 0 the set.
    if (mod[1] == 0)
        for (int i = 1; i < 256; i++)
            mod[i] = (uint8_t)(1 + (i - 1) % 12);
    uint8_t colour[13];
    colour[0] = 1;
    for (int i = 0; i < 12; i++)
        colour[1 + i] = ring[(i + turn) % 12];
    for (int y = 0; y < H; y++)
    {
        const uint8_t *r = k[down[y]];
        for (int x = 0; x < W; x += 8)
        {
            uint8_t v[8], n[13] = { 0 };
            for (int i = 0; i < 8; i++)
                n[v[i] = mod[r[at[x + i]]]]++;
            int a = AT(x, y), p = v[0], q = -1;
            if (n[p] == 8)                      // All one.
            {
                pat[a] = 0;
                col[a] = colour[p];
                continue;
            }
            for (int i = 1; i < 8; i++)
                if (n[v[i]] > n[p])
                    p = v[i];
            for (int i = 0; i < 8; i++)
                if (v[i] != p && (q < 0 || n[v[i]] > n[q]))
                    q = v[i];
            if (p < q)                          // The same way round from one picture to the next.
            {
                int t = p;
                p = q;
                q = t;
            }
            uint8_t bits = 0;
            for (int i = 0; i < 8; i++)
            {
                int dp = v[i] - p, dq = v[i] - q;   // The nearer of the two on the ring.
                dp = dp < 0 ? -dp : dp;
                dq = dq < 0 ? -dq : dq;
                if (v[i] != 0 && p != 0 && dp > 6)
                    dp = 12 - dp;
                if (v[i] != 0 && q != 0 && dq > 6)
                    dq = 12 - dq;
                if (dp <= dq)
                    bits |= (uint8_t)(0x80 >> i);
            }
            pat[a] = bits;
            col[a] = (uint8_t)(colour[p] << 4 | colour[q]);
        }
    }
}

// The bitmap layer's colours: a run of colours with no end, turn of 65536 round, light of 256.
static const uint32_t runs[][5] = {
    { 0x001060, 0x20A0FF, 0xFFFFFF, 0xFFB020, 0x801000 },
    { 0x200040, 0xC01890, 0xFFB060, 0xFFFFC0, 0x2060C0 },
    { 0x002010, 0x10A050, 0xF0FF80, 0x30C0E0, 0x101870 },
    { 0x300000, 0xF04000, 0xFFE040, 0xFFFFFF, 0x6020A0 },
};
static void colours(uint32_t turn, int run, int light)
{
    uint16_t rgb[16] = { 0 };
    for (int i = 0; i < 15; i++)
    {
        uint32_t p = ((uint32_t)i * 65536 / 15 + turn) & 65535;
        int      k = (int)(p * 5 >> 16), f = (int)(p * 5 >> 8 & 255);
        for (int shift = 16; shift >= 0; shift -= 8)
        {
            int v = ((int)(runs[run][k] >> shift & 255) * (256 - f) + (int)(runs[run][(k + 1) % 5] >> shift & 255) * f) >> 8;
            rgb[1 + i] = (uint16_t)(rgb[1 + i] << 4 | ((v * light) >> 8) * 15 / 255);
        }
    }
    svPalette(0, rgb, 16);
}

NAPP_MAIN
{
    svInit(api);
    if (more)
    {
        colours(0, 0, 0);
        vdpFill(0, 0, BMAP);
        memset(bmSent, 0, BMAP);
        vdpReg(32, 0);                          // The bitmap layer at 0000, over all of the screen,
        vdpReg(33, 0);
        vdpReg(34, 0);
        vdpReg(35, 0);
        vdpReg(36, H);
        vdpReg(31, 0xD0);                       // on, above the tiles, 16 colours a dot of two.
    }
    float ln = 0;
    for (int n = 0; n < 1024; n++)
    {
        shade[n] = (uint8_t)(1 + (int)(ln * (more ? 22 : 13)));
        float q = 1 / (float)(2 * n + 3);       // ln((n + 2) / (n + 1)), its series.
        ln += 2 * q * (1 + q * q / 3 + q * q * q * q / 5);
    }
    for (int i = 0; i < 256; i++)               // The characters of a third in no order, to go away in.
        order[i] = (uint8_t)i;
    for (int i = 255; i > 0; i--)
    {
        int     j = rnds(i + 1);
        uint8_t t = order[i];
        order[i] = order[j];
        order[j] = t;
    }

    const int every = more ? 2 : 4;             // Frames a picture.
    int       place = rnds(PLACES), look = rnds(4);
    for (;; place = (place + 1 + rnds(PLACES - 1)) % PLACES, look = (look + 1 + rnds(3)) % 4)
    {
        int      now = 0, level = 1, light = 0, n = every, gone = 0;
        float    zoom = 0, speed = 0, took = 0;
        uint32_t turn = 0, spent = 0;           // spent: the frames the next picture has taken.
        bool     ready = false;
        keyStart(place, 0);
        while (!keyWork(key[0], api->micros() + 5000))
            if (svWoken())
                return svEnd("Mandelbrot");
        keyStart(place, 1);
        (void)svSync(1);
        while (gone < 256)
        {
            if (svWoken())
                return svEnd("Mandelbrot");
            // On by the frames that went by. No faster than the next picture will be ready.
            turn += (uint32_t)n;
            float full = FRAME_US / 1000.0f / LEVEL_MS, want = full;
            if (took > 0 && want > 0.8f / took)
                want = 0.8f / took;
            if (level > LEVELS)                 // The last one: to a stop, then away.
                want = zoom < 0.7f ? full : full * (1 - zoom) * 3.3f;
            speed += (want - speed) * 0.04f * (float)n;
            zoom  += speed * (float)n;
            if (zoom >= 1 && level <= LEVELS)
            {
                if (ready)
                {
                    now   = 1 - now;
                    zoom -= 1;
                    took  = (float)spent;
                    spent = 0;
                    ready = false;
                    if (++level <= LEVELS)
                        keyStart(place, level);
                }
                else
                    zoom = 0.9999f;
            }
            if (zoom > 1)
                zoom = 1;
            bool away = level > LEVELS && zoom > 0.93f;
            if (more)
            {
                light += away ? -3 * n : 4 * n;
                light  = light > 256 ? 256 : light;
                if (light <= 0)
                    gone = 256;
                viewSet(zoom, 128);
                viewBitmap(key[now]);
            }
            else
            {
                viewSet(zoom, W);
                viewTiles(key[now], (int)(turn / 12 % 12), rings[look]);
                if (away)
                    gone += 4;
                for (int i = 0; i < gone && i < 256; i++)
                    for (int third = 0; third < 3; third++)
                    {
                        memset(&pat[third * 2048 + order[i] * 8], 0, 8);
                        memset(&col[third * 2048 + order[i] * 8], 0x11, 8);
                    }
            }

            n = svSync(every);
            if (more)
            {
                colours(turn * 150, look, light < 0 ? 0 : light);
                vdpSend(0, bm, bmSent, 0, BMAP);
            }
            else
                svSend();
            if (svFrames <= 2)
                svShow();
            if (level <= LEVELS && !ready)
            {
                uint64_t until = svAt + (uint64_t)every * FRAME_US - (more ? 5500 : 7500), least = api->micros() + 5000;
                ready  = keyWork(key[1 - now], until > least ? until : least);      // Some of it always, whatever it costs.
                spent += (uint32_t)n;
            }
        }
    }
}
