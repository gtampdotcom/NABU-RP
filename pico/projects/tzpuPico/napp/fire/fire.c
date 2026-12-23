// fire.c - a wood fire along the bottom of the screen, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Heat that rises, cools and spreads in a field of 64 x 60; the picture has two steps of its colours in each 8 dots.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define FW          66                          // With one more at each side.
#define FH          60
#define SPARKS      18
#define TOP         72                          // The first line it can come to: two lines for each of the field's.
enum { STEPS = 13 };

typedef struct { float x, y, vx, vy; int life; } t_Spark;
static uint8_t heat[FH + 2][FW];
static t_Spark spark[SPARKS];
#define HOT         11
static float   hot[HOT], hotAt[HOT], hotV[HOT], sway;

static void burn(float wind)
{
    sway += 0.21f;
    for (int i = 0; i < HOT; i++)                 // Where it burns best goes to and fro.
    {
        hotAt[i] += hotV[i];
        if (hotAt[i] < 4 || hotAt[i] > FW - 5)
            hotV[i] = -hotV[i];
        hot[i] = clampf(hot[i] + rndf(-0.13f, 0.13f), 0.1f, 1);
    }
    for (int x = 0; x < FW; x++)
    {
        float v = 0.27f;
        for (int i = 0; i < HOT; i++)
        {
            float d = ((float)x - hotAt[i]) / 2.6f;
            v += hot[i] / (1 + d * d * d * d);
        }
        v = clampf(v, 0, 1.1f) * rndf(190, 255);
        heat[FH][x] = heat[FH + 1][x] = (uint8_t)clampf(v, 0, 255);
    }
    for (int y = 0; y < FH; y++)
    {
        // The higher, the more it is blown about.
        float up = (float)(FH - y) / FH, bend = (nsin((float)y * 0.23f + sway) + nsin((float)y * 0.11f - sway * 0.37f) - wind) * up * 0.5f;
        for (int x = 1; x < FW - 1; x++)
        {
            int k = x + floori(bend + (float)(rnd() >> 8 & 255) / 256);
            k = k < 1 ? 1 : k > FW - 2 ? FW - 2 : k;
            int v = (heat[y + 1][k - 1] + heat[y + 1][k] * 4 + heat[y + 1][k + 1] + heat[y + 2][k] * 2) / 8 - (int)(rnd() >> 8 & 7) - (y < 24 ? 3 : 0);
            heat[y][x] = (uint8_t)(v < 0 ? 0 : v);
        }
    }
}

static void fireBytes(void)
{
    for (int y = TOP; y < H; y++)
    {
        const uint8_t *h = heat[(y - TOP) >> 1], *g = heat[((y - TOP) >> 1) + ((y - TOP) & 1)];
        for (int c = 0; c < 32; c++)
        {
            int v[3], a = AT(c * 8, y);
            for (int k = 0; k < 3; k++)
                v[k] = (h[1 + c * 2 + (k > 1 && c == 31 ? 1 : k)] + g[1 + c * 2 + (k > 1 && c == 31 ? 1 : k)]) / 2;
            int mean = (v[0] + 2 * v[1] + v[2]) * (STEPS - 1), low = mean / 1024;     // The two steps it lies between,
            if (low > STEPS - 2)
                low = STEPS - 2;
            uint8_t b = 0;
            for (int i = 0; i < 8; i++)         // and which dots have the higher.
            {
                int q = i < 4 ? v[0] * (4 - i) + v[1] * i : v[1] * (8 - i) + v[2] * (i - 4);
                b = (uint8_t)(b << 1 | (q * (STEPS - 1) / 4 - low * 256 > 4 * bayer[y & 7][i] + 2));
            }
            pat[a] = b;
            col[a] = (uint8_t)(sceneMap[2 + low] << 4 | sceneMap[1 + low]);
            if (sceneMap[2 + low] == sceneMap[1 + low])
                pat[a] = 0;
        }
    }
}

static void put(int x, int y, int c)            // A dot over the bytes: a spark, where it is dark.
{
    if ((unsigned)x >= W || (unsigned)y >= H)
        return;
    int a = AT(x, y);
    if (pat[a] != 0 || (col[a] & 15) != sceneMap[1])
        return;
    pat[a] = (uint8_t)(0xC0 >> (x & 7));
    col[a] = (uint8_t)(sceneMap[c] << 4 | sceneMap[1]);
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x000, 0x200, 0x500, 0x800, 0xB10, 0xD30, 0xF50, 0xF80, 0xFA0, 0xFC1, 0xFE4, 0xFF8, 0xFFC, 0x000, 0x000 };
    static const uint8_t  tms[16] = { 1, 1, 1, 6, 6, 8, 8, 9, 10, 10, 11, 11, 11, 15, 1, 1 };
    sceneColours(rgb, tms);
    for (int i = 0; i < HOT; i++)
    {
        hotAt[i] = rndf(6, FW - 7);
        hotV[i]  = rndf(0.05f, 0.22f) * (rnds(2) ? 1 : -1);
        hot[i]   = rndf(0.4f, 1);
    }
    for (int i = 0; i < 80; i++)
        burn(0);
    int      n = 3;
    uint32_t frames = 0;
    while (!svWoken())
    {
        frames += (uint32_t)n;
        float wind = nsin((float)(frames % 100000) * 0.0043f) * 0.9f;
        burn(wind);                             // Two lines up, twice.
        burn(wind);
        memset(pat, 0, TOP / 8 * 256);
        memset(col, sceneMap[1], TOP / 8 * 256);
        fireBytes();
        for (int i = 0; i < SPARKS; i++)
        {
            t_Spark *s = &spark[i];
            if ((s->life -= n) <= 0)
            {
                if (rnds(20) == 0)
                    *s = (t_Spark){ rndf(8, W - 8), rndf(120, 160), rndf(-0.3f, 0.3f), rndf(-1.3f, -0.7f), 80 + rnds(90) };
                else
                    s->life = 0;
                continue;
            }
            s->vx += rndf(-0.05f, 0.05f) + wind * 0.006f;
            s->x  += s->vx * (float)n;
            s->y  += s->vy * (float)n;
            put((int)s->x, (int)s->y, s->life > 60 ? 10 : s->life > 25 ? 7 : 4);
        }
        n = drawShow(3, rgb);
    }
    return svEnd("Fire");
}
