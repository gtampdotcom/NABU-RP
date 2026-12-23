// planets.c - the planets on their ways round the sun, with moons, Saturn's rings and a comet, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Their sizes and distances are not to scale, their order and which is the faster are right. It is looked at from another height
// now and then.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define PLANETS     8
enum { C_BG = 1, C_DIM, C_SUN, C_SUN2, C_GREY, C_GREY2, C_SAND, C_SAND2, C_BLUE, C_BLUE2, C_RED, C_RED2, C_CYAN, C_CYAN2, C_WHITE };

static const struct { float far, r, days; uint8_t c, dark, moons; } planet[PLANETS] = {
    { 23, 1.8f, 88, C_GREY, C_GREY2, 0 },   { 33, 2.9f, 225, C_SAND, C_SAND2, 0 }, { 46, 3.2f, 365, C_BLUE, C_BLUE2, 1 }, { 58, 2.3f, 600, C_RED, C_RED2, 0 },
    { 77, 7.5f, 1300, C_SAND, C_RED2, 4 },  { 98, 6, 2000, C_SAND, C_SAND2, 1 },   { 113, 4.4f, 3000, C_CYAN, C_CYAN2, 0 }, { 124, 4.3f, 4200, C_BLUE, C_BLUE2, 1 } };
static float at[PLANETS], tilt;

static void backMake(void)
{
    drawTo = back;
    memset(back, C_BG, sizeof(back));
    for (int i = 0; i < 110; i++)
        back[rnds(H) * W + rnds(W)] = (uint8_t)(rnds(4) ? C_DIM : C_WHITE);
    for (int p = 0; p < PLANETS; p++)           // Their ways, dotted.
    {
        int n = (int)(planet[p].far * 1.3f);
        for (int i = 0; i < n; i++)
        {
            float a = 2 * PI * (float)i / (float)n;
            dot(floori(128 + planet[p].far * ncos(a)), floori(96 + planet[p].far * tilt * nsin(a)), C_DIM);
        }
    }
    drawTo = scene;
}

static void ballDraw(float x, float y, float r, float lx, float ly, float lz, int c, int dark, int kind)   // Lit from (lx, ly, lz).
{
    for (int j = floori(y - r); j <= floori(y + r); j++)
        for (int i = floori(x - r); i <= floori(x + r); i++)
        {
            float u = (float)i + 0.5f - x, v = (float)j + 0.5f - y, q = r * r - u * u - v * v;
            if (q < 0)
                continue;
            bool lit = u * lx + v * ly + __builtin_sqrtf(q) * lz > -0.12f * r;
            int  own = c;
            if (kind == 1 && ((int)(v + 20) % 4 == 1))              // Jupiter's belts,
                own = C_RED;
            if (kind == 2 && v < -r * 0.65f)                        // Mars's ice.
                own = C_WHITE;
            dot(i, j, lit ? own : dark);
        }
}

static void ringDraw(float x, float y, float r, bool front)
{
    float open = 0.18f + tilt * 0.35f;
    for (int i = 0; i < 90; i++)
    {
        float a = PI * (float)i / 90 + (front ? 0 : PI), s = ncos(a), k = nsin(a) * open;
        for (int w = 0; w < 3; w++)
            dot(floori(x + (r + (float)w) * s - k * 0.3f * r), floori(y + (r + (float)w) * k + s * r * 0.22f), w == 1 ? C_SAND2 : C_SAND);
    }
}

static void planetDraw(int p, float t)
{
    float r = planet[p].r, c = ncos(at[p]), s = nsin(at[p]), x = 128 + planet[p].far * c, y = 96 + planet[p].far * tilt * s;
    float high = __builtin_sqrtf(1 - tilt * tilt), lx = -c, ly = -s * tilt, lz = -s * high;     // Where the sun is from it.
    for (int pass = 0; pass < 2; pass++)
    {
        for (int m = 0; m < planet[p].moons; m++)                   // The moons behind it, then those in front.
        {
            float a = t * (0.05f - 0.009f * (float)m) + (float)m * 2, d = r + 4 + 2.6f * (float)m, ms = nsin(a);
            if ((ms > 0) == (pass == 1))
                box(floori(x + d * ncos(a)), floori(y + d * ms * (0.2f + tilt * 0.6f)), p == 2 ? 2 : 1, p == 2 ? 2 : 1, m & 1 ? C_SAND : C_GREY);
        }
        if (p == 5)
            ringDraw(x, y, r + 3, pass == 1);
        if (pass == 0)
            ballDraw(x, y, r, lx, ly, lz, planet[p].c, planet[p].dark, p == 4 ? 1 : p == 3 ? 2 : 0);
    }
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x001, 0x446, 0xFE5, 0xFA2, 0xBBB, 0x444, 0xEC8, 0x853, 0x5AF, 0x136, 0xE63, 0x622, 0x8EE, 0x266, 0xFFF };
    static const uint8_t  tms[16] = { 1, 1, 4, 11, 10, 14, 4, 11, 6, 5, 4, 9, 6, 7, 4, 15 };
    sceneColours(rgb, tms);
    tilt = rndf(0.3f, 0.72f);
    for (int p = 0; p < PLANETS; p++)
        at[p] = rndf(0, 6.28f);
    backMake();
    drawAll();
    int   n = 2, look = 2600, comet = 500 + rnds(600);
    float t = 0, ca = 0, turn = 0;
    while (!svWoken())
    {
        t += (float)n;
        if (t > 200000)
            t -= 200000;
        for (int p = 0; p < PLANETS; p++)
        {
            at[p] += 1.35f / planet[p].days * (float)n;
            if (at[p] > 2 * PI)
                at[p] -= 2 * PI;
        }
        if ((look -= n) <= 0)
        {
            look = 2600;
            tilt = tilt > 0.5f ? rndf(0.24f, 0.42f) : rndf(0.56f, 0.76f);
            backMake();
            memset(cell, 1, CELLS);
        }
        drawBegin();
        for (int p = 0; p < PLANETS; p++)       // Those behind the sun, the far ones first,
            if (nsin(at[PLANETS - 1 - p]) < 0)
                planetDraw(PLANETS - 1 - p, t);
        for (int i = 0; i < 12; i++)            // the sun,
        {
            float a = 2 * PI * (float)i / 12 + t * 0.004f, d = 15.5f + 2 * nsin(t * 0.05f + (float)i * 2);
            line(128 + 11 * ncos(a), 96 + 11 * nsin(a), 128 + d * ncos(a), 96 + d * nsin(a), 1, C_SUN2);
        }
        disc(128, 96, 11.5f, C_SUN2);
        disc(128, 96, 9.5f, C_SUN);
        for (int p = 0; p < PLANETS; p++)       // those in front.
            if (nsin(at[p]) >= 0)
                planetDraw(p, t);
        if (comet > 0)
        {
            if ((comet -= n) <= 0)
            {
                ca   = -2.6f;
                turn = rndf(0, 6.28f);
            }
        }
        else                                    // Round the sun and away, its tail always away from the sun; quicker when near.
        {
            float d = 34 / (1 + 0.93f * ncos(ca));
            ca += 60 / (d * d + 900) * 0.35f * (float)n;
            float x = d * ncos(ca + turn), y = d * nsin(ca + turn) * 0.8f, k = 1 / (__builtin_sqrtf(x * x + y * y) + 0.01f), len = 900 / (d + 14);
            for (int i = (int)len; i > 0; i--)
                if (i < 9 || (i & 1))
                    dot(floori(128 + x + x * k * (float)i), floori(96 + y + y * k * (float)i), i < (int)len / 2 ? C_CYAN : C_CYAN2);
            disc(128 + x, 96 + y, 1.6f, C_WHITE);
            if (ca > 2.6f)
                comet = 1500 + rnds(1500);
        }
        drawEnd();
        n = drawShow(2, rgb);
    }
    return svEnd("Solar System");
}
