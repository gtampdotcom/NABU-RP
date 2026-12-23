// storm.c - a thunderstorm at night, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Rain, clouds and forked lightning. What a flash lights is a colour that changes (an F18A or a PICO9918), or the border's that
// shows through (a TMS9918A). It is never white and never quick, for eyes that do not bear flicker.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define DROPS       64
#define PUFFS       26
#define POINTS      220
enum { C_SKY, C_CLOUD = 2, C_EDGE, C_RAIN, C_BOLT, C_HILL, C_FIELD, C_BLACK, C_LIT, C_GLOW };

typedef struct { float x, y, v; } t_Drop;
typedef struct { float x, y, r, v; } t_Puff;
typedef struct { int16_t x, y; bool on; uint8_t w; } t_Point;
static t_Drop  drop[DROPS];
static t_Puff  puff[PUFFS];
static t_Point bolt[POINTS];
static int     points;
static uint8_t land[W];

static void forks(float x, float y, float lean, int w, int low)      // Down to low, with arms.
{
    bool on = false;
    while (y < (float)low && points < POINTS)
    {
        bolt[points++] = (t_Point){ (int16_t)x, (int16_t)y, on, (uint8_t)w };
        on = true;
        y += rndf(3, 7);
        x += lean + rndf(-5, 5);
        if (rnds(w > 1 ? 4 : 12) == 0 && y < (float)low - 24)
        {
            int k = points;
            forks(x, y, rndf(0.6f, 2.4f) * (rnds(2) ? 1 : -1), 1, (int)y + 14 + rnds(40));
            if (points > k && points < POINTS)
                bolt[points++] = (t_Point){ (int16_t)x, (int16_t)y, false, (uint8_t)w };    // On from where it parted.
        }
    }
}

static void skyMake(void)                       // Sky, clouds and land, behind it all.
{
    drawTo = back;
    memset(back, C_SKY, sizeof(back));
    box(0, 0, W, 26, C_CLOUD);
    for (int i = 0; i < PUFFS; i++)
        disc(puff[i].x, puff[i].y + 2, puff[i].r, C_EDGE);
    for (int i = 0; i < PUFFS; i++)
        disc(puff[i].x - 1, puff[i].y - 1, puff[i].r, C_CLOUD);
    for (int x = 0; x < W; x++)
    {
        for (int y = land[x]; y < H; y++)
            back[y * W + x] = y < 168 ? C_HILL : C_FIELD;
    }
    box(192, 150, 24, 20, C_BLACK);             // A farm: somebody is up,
    t_P roof[3] = { { 188, 150 }, { 204, 136 }, { 220, 150 } };
    poly(roof, 3, C_BLACK);
    box(198, 156, 4, 5, C_LIT);
    box(60, 132, 4, 40, C_BLACK);               // and a tree.
    line(62, 150, 50, 134, 2, C_BLACK);
    line(62, 146, 76, 128, 2, C_BLACK);
    line(62, 138, 56, 120, 2, C_BLACK);
    line(56, 126, 48, 122, 1, C_BLACK);
    line(70, 135, 80, 134, 1, C_BLACK);
    line(63, 134, 68, 116, 1, C_BLACK);
    line(52, 137, 44, 136, 1, C_BLACK);
    line(75, 129, 77, 118, 1, C_BLACK);
    drawTo = scene;
}

static void light(uint16_t *rgb, int v)         // v: 0-256, how much of a flash there is.
{
    static const uint16_t dark[16] = { 0x013, 0x000, 0x223, 0x446, 0x77A, 0xFFF, 0x021, 0x132, 0x000, 0xFB4, 0xFFF };
    static const uint16_t flash[16] = { 0x55B, 0x000, 0x66A, 0xAAD, 0xBBE, 0xFFF, 0x146, 0x264, 0x000, 0xFD8, 0xFFF };
    for (int i = 0; i < 16; i++)
        rgb[i] = blend(dark[i], flash[i], v);
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tms[16] = { 0, 1, 4, 5, 14, 15, 1, 12, 1, 11, 15, 1, 1, 1, 1, 1 };
    uint16_t rgb[16];
    light(rgb, 0);
    sceneColours(rgb, tms);
    for (int i = 0; i < PUFFS; i++)
        puff[i] = (t_Puff){ rndf(-20, W + 20), rndf(20, 42), rndf(11, 21), rndf(0.03f, 0.1f) };
    float a = rndf(0, 6), b = rndf(0, 6);
    for (int x = 0; x < W; x++)
        land[x] = (uint8_t)(156 + 7 * nsin((float)x * 0.025f + a) + 4 * nsin((float)x * 0.06f + b));
    for (int i = 0; i < DROPS; i++)
        drop[i] = (t_Drop){ rndf(0, W + 40), rndf(30, H), rndf(3.4f, 5) };
    skyMake();
    drawAll();
    int  n = 2, wait = 120 + rnds(120), age = -1, drift = 0, shown = -1;
    int  again = 0;
    while (!svWoken())
    {
        if ((drift += n) >= 16)                 // The clouds move on, slowly.
        {
            for (int i = 0; i < PUFFS; i++)
            {
                puff[i].x += puff[i].v * (float)drift;
                if (puff[i].x > W + 24)
                    puff[i].x = -24;
            }
            drift = 0;
            skyMake();
            memcpy(scene, back, 80 * W);
            memset(cell, 3, 10 * 32);
        }
        drawBegin();
        for (int i = 0; i < DROPS; i++)
        {
            t_Drop *d = &drop[i];
            d->y += d->v * (float)n;
            d->x -= d->v * 0.22f * (float)n;
            if (d->y > H || d->x < -4)
                *d = (t_Drop){ rndf(0, W + 40), rndf(20, 44), rndf(3.4f, 5) };
            for (int k = 0; k < 6; k++)
                dot((int)(d->x + 8) - 8 + (6 - k) / 4, (int)d->y + k - 6, C_RAIN);
        }
        int v = 0;
        if (age >= 0)                           // A flash: it comes in two frames, goes in 40; a weaker one may follow.
        {
            age += n;
            v = age < 44 ? 256 - age * 256 / 44 : 0;
            if (again == 2)
                v = v * 5 / 8;
            for (int i = 1; i < points && age < 26; i++)
                if (bolt[i].on && (age < 14 || bolt[i].w > 1))
                    line(bolt[i - 1].x, bolt[i - 1].y, bolt[i].x, bolt[i].y, age < 14 ? bolt[i].w : 1, C_BOLT);
            if (age > 60)
            {
                age = -1;
                if (again == 0 && rnds(3) == 0)
                    again = 2, wait = 4;
                else
                    again = 0, wait = 160 + rnds(420);
            }
        }
        else if ((wait -= n) <= 0)
        {
            age = 0;
            if (again == 0)
            {
                float x = rndf(24, W - 24);
                points = 0;
                forks(x, rndf(34, 46), rndf(-0.8f, 0.8f), 2, land[(int)x]);
            }
            v = again == 2 ? 160 : 256;
        }
        drawEnd();
        n = drawShow(2, rgb);
        if (more)
        {
            light(rgb, v);
            svPalette(0, rgb, 16);
        }
        else
        {
            int c = v > 130 ? 5 : v > 40 ? 4 : 1;
            if (c != shown)
                vdpReg(7, (uint8_t)c);
            shown = c;
        }
    }
    return svEnd("Lightning Storm");
}
