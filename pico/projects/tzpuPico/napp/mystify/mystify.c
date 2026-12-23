// mystify.c - bouncing polygons for the NABU picoZ80 as a native program (.nap), a screensaver: put it in the menu's
// screensavers/ folder and choose it in the Settings. Two shapes of four corners; each corner goes its own way and bounces
// off the edges, and the last few places of each shape stay as its trail. Their colours change as they go. Any key or a
// joystick moved: back to the menu.
// Graphics II, the same lines on every VDP. A TMS9918A has its own colours, a new one now and then that runs back along the
// trail; on an F18A or a PICO9918 each line of a trail has a colour register: they fade along it and go round the rainbow.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"

#define SHAPES      2
#define CORNERS     4
#define TRAIL       7

typedef struct { float x, y, dx, dy; } t_Corner;
static t_Corner corner[SHAPES][CORNERS];
static uint8_t  px[SHAPES][TRAIL][CORNERS], py[SHAPES][TRAIL][CORNERS], colour[SHAPES][TRAIL];
static uint8_t  tmsHue[SHAPES];
static int      newest, have;

// A TMS9918A's bright colours in an order that goes round.
static const uint8_t ring[] = { 9, 11, 3, 7, 5, 13, 8, 10, 2, 15 };

static void line(int x0, int y0, int x1, int y1, uint8_t c)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x1 > x0 ? 1 : -1, sy = y1 > y0 ? 1 : -1, err = dx - dy;
    for (;;)
    {
        int a = AT(x0, y0);
        pat[a] |= (uint8_t)(0x80 >> (x0 & 7));
        col[a]  = c;
        if (x0 == x1 && y0 == y1)
            return;
        int e = 2 * err;
        if (e > -dy)
        {
            err -= dy;
            x0  += sx;
        }
        if (e < dx)
        {
            err += dx;
            y0  += sy;
        }
    }
}

// Round the colours, h 0-1535, at v of 256: 0RGB.
static uint16_t hue(int h, int v)
{
    int k = (h >> 8) % 6, f = h & 255, r, g, b;
    switch (k)
    {
        case 0:  r = 255;     g = f;       b = 0;       break;
        case 1:  r = 255 - f; g = 255;     b = 0;       break;
        case 2:  r = 0;       g = 255;     b = f;       break;
        case 3:  r = 0;       g = 255 - f; b = 255;     break;
        case 4:  r = f;       g = 0;       b = 255;     break;
        default: r = 255;     g = 0;       b = 255 - f; break;
    }
    r = 40 + r * 215 / 255;                     // Not too deep: blue on black is hard to see on a TV.
    g = 40 + g * 215 / 255;
    b = 40 + b * 215 / 255;
    return (uint16_t)((r * v >> 12) << 8 | (g * v >> 12) << 4 | (b * v >> 12));
}

static void bounce(float *p, float *d, float most, float by)
{
    *p += *d * by;
    if (*p < 0 || *p > most)                    // Back in, at another speed: the shapes never repeat.
    {
        *p = *p < 0 ? 0 : most;
        *d = *d < 0 ? rndf(0.7f, 1.9f) : -rndf(0.7f, 1.9f);
    }
}

NAPP_MAIN
{
    svInit(api);
    for (int s = 0; s < SHAPES; s++)
    {
        tmsHue[s] = (uint8_t)(rnds(5) + s * 5);
        for (int c = 0; c < CORNERS; c++)
        {
            t_Corner *k = &corner[s][c];
            k->x  = rndf(0, W - 1);
            k->y  = rndf(0, H - 1);
            k->dx = rndf(0.7f, 1.9f) * (rnd() & 256 ? 1 : -1);
            k->dy = rndf(0.7f, 1.9f) * (rnd() & 256 ? 1 : -1);
        }
    }
    uint32_t turn = rnd() % 1536, nextHue = api->millis() + 3000;
    int      n = 2;
    while (!svWoken())
    {
        // A new place for each shape; the oldest goes.
        newest = (newest + 1) % TRAIL;
        if (have < TRAIL)
            have++;
        if ((int32_t)(api->millis() - nextHue) >= 0)
        {
            int s = rnds(SHAPES);
            tmsHue[s] = (uint8_t)((tmsHue[s] + 1) % sizeof(ring));
            if (tmsHue[s] == tmsHue[1 - s])     // Never both the same.
                tmsHue[s] = (uint8_t)((tmsHue[s] + 1) % sizeof(ring));
            nextHue += 2500;
        }
        for (int s = 0; s < SHAPES; s++)
        {
            for (int c = 0; c < CORNERS; c++)
            {
                t_Corner *k = &corner[s][c];
                bounce(&k->x, &k->dx, W - 1, (float)n);
                bounce(&k->y, &k->dy, H - 1, (float)n);
                px[s][newest][c] = (uint8_t)k->x;
                py[s][newest][c] = (uint8_t)k->y;
            }
            colour[s][newest] = (uint8_t)((more ? 1 + s * TRAIL + newest : ring[tmsHue[s]]) << 4 | (more ? 0 : 1));
        }
        memset(pat, 0, BYTES);
        for (int age = have - 1; age >= 0; age--)   // The newest last: its colour where they cross.
            for (int s = 0; s < SHAPES; s++)
            {
                int g = (newest - age + TRAIL) % TRAIL;
                for (int c = 0; c < CORNERS; c++)
                    line(px[s][g][c], py[s][g][c], px[s][g][(c + 1) % CORNERS], py[s][g][(c + 1) % CORNERS], colour[s][g]);
            }
        uint16_t rgb[16] = { 0 };
        turn += (uint32_t)n * 2;
        for (int s = 0; s < SHAPES; s++)
            for (int age = 0; age < TRAIL; age++)
                rgb[1 + s * TRAIL + (newest - age + TRAIL) % TRAIL] = hue((int)((turn + (uint32_t)(s * 700 - age * 24 + 1536)) % 1536), 256 - age * 30);

        n = svSync(2);
        if (more)
            svPalette(0, rgb, 16);
        svSend();
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Mystify");
}
