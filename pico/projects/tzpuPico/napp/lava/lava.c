// lava.c - three lava lamps, for the NABU picoZ80 as a native program (.nap), a screensaver: put it in the menu's
// screensavers/ folder and choose it in the Settings. The wax rises, joins, parts and sinks again. Any key or a joystick
// moved: back to the menu.
// Graphics II, the same on every VDP; on an F18A or a PICO9918 the lamps' colours change slowly.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"
#include "savers/scene.inl"

#define LAMPS       3
#define BLOBS       6
#define TOP         30                          // The glass, from this line
#define FOOT        154                         // to this one.
#define TABLE       182
#define C_DARK      1                           // Metal,
#define C_LIGHT     2
#define C_TABLE     3
#define C_LAMP      4                           // then a lamp's four: the liquid, where it is lighter, the wax, and that lit.

typedef struct { float r, phase, rate, side, sway; } t_Blob;
static t_Blob  blob[LAMPS][BLOBS];
static uint8_t half[H];                         // The glass's half width at a line.
static const int middle[LAMPS] = { 44, 128, 212 };

static void metal(int cx, int y0, int y1, float w0, float w1)
{
    for (int y = y0; y < y1; y++)
    {
        int w = (int)(w0 + (w1 - w0) * (float)(y - y0) / (float)(y1 - y0));
        for (int x = -w; x < w; x++)
        {
            int l = 58 - (x + w / 3 < 0 ? -(x + w / 3) : x + w / 3) * 90 / w;           // Lit from the left.
            scene[y * W + cx + x] = l > bayer[y & 7][(cx + x) & 7] ? C_LIGHT : C_DARK;
        }
    }
}

static void lampsMake(void)
{
    for (int y = TOP; y < FOOT; y++)
    {
        float t = (float)(y - TOP) / (FOOT - TOP);
        half[y] = (uint8_t)(19.5f + 12 * t * (1.6f - 0.6f * t));
    }
    for (int y = TABLE; y < H; y++)
        memset(&scene[y * W], C_TABLE, W);
    for (int l = 0; l < LAMPS; l++)
    {
        metal(middle[l], 12, TOP, 13, 19);
        metal(middle[l], FOOT, 166, 32, 20);
        metal(middle[l], 166, TABLE + 4, 20, 33);
        for (int b = 0; b < BLOBS; b++)
            blob[l][b] = (t_Blob){ b < 2 ? rndf(10, 12) : rndf(5.5f, 9), rndf(0, 6.28f), 2 * PI / rndf(1300, 2800), rndf(0, 6.28f), rndf(0.004f, 0.009f) };
    }
}

static void lampDraw(int l, float wave)
{
    float bx[BLOBS], by[BLOBS], rr[BLOBS];
    int   cx = middle[l], own = C_LAMP + l * 4;
    for (int b = 0; b < BLOBS; b++)
    {
        const t_Blob *k = &blob[l][b];
        float s = 0.5f - 0.5f * nsin(k->phase + PI / 2);
        s = s * s * (3 - 2 * s);                                    // It rests at the bottom and at the top.
        by[b] = FOOT - 4 - s * (float)(FOOT - TOP - 16);
        float room = (float)half[(int)by[b]] - k->r - 5;
        bx[b] = (float)cx + (room > 0 ? room : 0) * nsin(k->side);
        rr[b] = k->r * k->r * 2;
    }
    for (int y = TOP; y < FOOT; y++)
    {
        int      h = half[y];
        uint8_t *o = &scene[y * W + cx];
        float    f[72], dy[BLOBS];
        int      bottom = FOOT - y, liquid = own + ((FOOT - y) * 64 / 70 < bayer[y & 7][(y >> 3) & 1 ? 0 : 3]);
        for (int x = 0; x < 2 * h; x++)
            f[x] = 0;
        for (int b = 0; b < BLOBS; b++)
        {
            float d = (float)y + 0.5f - by[b];
            dy[b] = d * d;
            if (dy[b] >= rr[b])
                continue;
            float inv = 1 / rr[b];
            for (int x = 0; x < 2 * h; x++)
            {
                float d2 = (float)(cx - h + x) + 0.5f - bx[b], q = 1 - (d2 * d2 + dy[b]) * inv;
                if (q > 0)
                    f[x] += q * q;
            }
        }
        float lit = 0.62f + 0.30f * (float)bottom / (FOOT - TOP);   // The lamp is below: more of the wax is bright there.
        for (int x = 0; x < 2 * h; x++)
        {
            int   side = x < h ? x : 2 * h - 1 - x;
            float v = f[x];
            if (bottom < 16)                                        // What never leaves the bottom.
                v += (float)(16 - bottom) * 0.03f + 0.05f * nsin((float)x * 0.12f + wave);
            o[x - h] = (uint8_t)(side < 3 || v < 0.25f ? liquid : v < lit ? own + 2 : own + 3);
        }
        for (int x = (cx - h) & ~7; x < cx + h; x += 8)             // 8 dots have two colours: where there is liquid as well,
        {                                                           // the wax has one, so that its edge is right.
            uint8_t *q = &scene[y * W + x];
            bool     wet = false;
            for (int i = 0; i < 8; i++)
                wet |= q[i] == liquid;
            for (int i = 0; wet && i < 8; i++)
                if (q[i] == own + 3)
                    q[i] = (uint8_t)(own + 2);
        }
    }
}

// Round the colours, h 0-1535, at v of 256 with s of 256 of white in it: 0RGB.
static uint16_t hue(int h, int v, int s)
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
    r += (255 - r) * s >> 8;
    g += (255 - g) * s >> 8;
    b += (255 - b) * s >> 8;
    return (uint16_t)((r * v >> 12) << 8 | (g * v >> 12) << 4 | (b * v >> 12));
}

static void colours(uint16_t *rgb, int turn)
{
    rgb[0] = 0x000;
    rgb[C_DARK]  = 0x445;
    rgb[C_LIGHT] = 0xBBC;
    rgb[C_TABLE] = 0x421;
    for (int l = 0; l < LAMPS; l++)
    {
        int h = (turn + l * 520) % 1536, o = (h + 900) % 1536;      // The liquid: a colour that is not the wax's.
        rgb[C_LAMP + l * 4]     = hue(o, 70, 20);
        rgb[C_LAMP + l * 4 + 1] = hue(o, 105, 20);
        rgb[C_LAMP + l * 4 + 2] = hue(h, 235, 20);
        rgb[C_LAMP + l * 4 + 3] = hue((h + 90) % 1536, 256, 110);
    }
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tms[16] = { 1, 14, 15, 10, 6, 6, 11, 15, 4, 4, 7, 15, 12, 12, 3, 11 };
    uint16_t rgb[16];
    int      turn = more ? rnds(1536) : 0, n = 2, change = 0;
    colours(rgb, turn);
    sceneColours(rgb, tms);
    for (int l = 0; l < LAMPS; l++)             // Wax is wax, lit or not: never taken for the liquid.
    {
        int a = sceneMap[C_LAMP + l * 4 + 2], b = sceneMap[C_LAMP + l * 4 + 3];
        sceneNear[a][b] = sceneNear[b][a] = 1;
    }
    lampsMake();
    sceneBytes(0, W, 0, H, pat, col);
    float wave = 0;
    while (!svWoken())
    {
        wave += 0.01f * (float)n;
        for (int l = 0; l < LAMPS; l++)
        {
            for (int b = 0; b < BLOBS; b++)
            {
                t_Blob *k = &blob[l][b];
                k->phase += k->rate * (float)n;
                k->side  += k->sway * (float)n;
                if (k->phase > 2 * PI)
                {
                    k->phase -= 2 * PI;                             // At the bottom: another speed.
                    k->rate   = 2 * PI / rndf(1300, 2800);
                }
                if (k->side > 2 * PI)
                    k->side -= 2 * PI;
            }
            lampDraw(l, wave + (float)l);
            sceneBytes(middle[l] - 36, middle[l] + 36, TOP, FOOT, pat, col);
        }
        n = svSync(2);
        if (more && (change += n) >= 24)
        {
            change = 0;
            turn   = (turn + 1) % 1536;
            colours(rgb, turn);
            svPalette(0, rgb, 16);
        }
        svSend();
        if (svFrames == 1)
        {
            if (more)
                svPalette(0, rgb, 16);
            svShow();
        }
    }
    return svEnd("Lava Lamp");
}
