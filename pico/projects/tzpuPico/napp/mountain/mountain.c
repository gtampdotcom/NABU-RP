// mountain.c - mountains drawn from the far ones to the near ones, others each time, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define N           64
#define ROWS        60
enum { C_SKY1 = 1, C_SKY2, C_SKY3, C_SUN, C_SEA, C_SEA2, C_SAND, C_GRASS, C_GRASS2, C_WOOD, C_ROCK, C_ROCK2, C_SNOW, C_SNOW2 };

static float land[N + 1][N + 1];

static void landMake(float rough)               // Halved again and again, each time with less by chance.
{
    float most = -1e9f, least = 1e9f;
    for (int y = 0; y <= N; y += N)
        for (int x = 0; x <= N; x += N)
            land[y][x] = rndf(-0.5f, 0.5f);
    land[N / 2][N / 2] = rndf(0.5f, 1);
    float k = 0.8f;
    for (int s = N; s > 1; s /= 2, k *= rough)
    {
        int h = s / 2;
        for (int y = h; y < N; y += s)
            for (int x = h; x < N; x += s)
                if (s < N)
                    land[y][x] = (land[y - h][x - h] + land[y - h][x + h] + land[y + h][x - h] + land[y + h][x + h]) / 4 + rndf(-k, k);
        for (int y = 0; y <= N; y += h)
            for (int x = (y / h & 1) ? 0 : h; x <= N; x += s)
            {
                float v = 0;
                int   c = 0;
                if (y >= h)     v += land[y - h][x], c++;
                if (y + h <= N) v += land[y + h][x], c++;
                if (x >= h)     v += land[y][x - h], c++;
                if (x + h <= N) v += land[y][x + h], c++;
                land[y][x] = v / (float)c + rndf(-k, k) * 0.7f;
            }
    }
    for (int y = 0; y <= N; y++)
        for (int x = 0; x <= N; x++)
        {
            most  = land[y][x] > most ? land[y][x] : most;
            least = land[y][x] < least ? land[y][x] : least;
        }
    float sea = rndf(0.18f, 0.42f);
    for (int y = 0; y <= N; y++)                // 0 the sea, 1 the top; lower towards us, so that it can all be seen.
        for (int x = 0; x <= N; x++)
        {
            float v = (land[y][x] - least) / (most - least);
            v = (v - sea) / (1 - sea);
            v = v > 0 ? v * (0.55f + 0.45f * v) : v * 0.4f;
            land[y][x] = v * (0.45f + 0.65f * (float)y / N);
        }
}

static float sunX, sunY;
static void skyDraw(void)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            float t = (float)y / 40 + (float)bayer[y & 7][x & 7] / 64 * 0.8f;
            scene[y * W + x] = (uint8_t)(t < 1 ? C_SKY1 : t < 2 ? C_SKY2 : C_SKY3);
        }
    memset(cell, 1, CELLS);
    disc(sunX, sunY, 9, C_SUN);
}

static void part(const t_P *p, float a, float b, float c, float lit, int row)      // A triangle, by its corners' heights.
{
    float v = (a + b + c) / 3, top = p[0].y, low = p[0].y, left = p[0].x, right = p[0].x;
    int   one, two;
    if (a <= 0 && b <= 0 && c <= 0)
    {
        poly(p, 3, row & 2 ? C_SEA : C_SEA2);
        return;
    }
    if (v < 0.035f)
        one = two = C_SAND;
    else if (v < 0.30f)
        one = C_GRASS, two = C_GRASS2;
    else if (v < 0.42f)
        one = C_GRASS2, two = C_WOOD;
    else if (v < 0.64f)
        one = C_ROCK, two = C_ROCK2;
    else
        one = C_SNOW, two = C_SNOW2;
    if (lit > 0.62f || lit < 0.38f)
    {
        poly(p, 3, lit > 0.5f ? one : two);
        return;
    }
    for (int i = 1; i < 3; i++)
    {
        top   = p[i].y < top ? p[i].y : top;
        low   = p[i].y > low ? p[i].y : low;
        left  = p[i].x < left ? p[i].x : left;
        right = p[i].x > right ? p[i].x : right;
    }
    poly(p, 3, one);                            // Between: some dots of the other.
    for (int y = (int)clampf(top, 0, H); y < (int)clampf(low + 1, 0, H); y++)
        for (int x = (int)clampf(left, 0, W); x < (int)clampf(right + 1, 0, W); x++)
        {
            bool  in = true;
            float turn = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[1].y - p[0].y) * (p[2].x - p[0].x);
            for (int i = 0; i < 3 && in; i++)
            {
                const t_P *q = &p[i], *r = &p[(i + 1) % 3];
                float s = (r->x - q->x) * ((float)y + 0.5f - q->y) - (r->y - q->y) * ((float)x + 0.5f - q->x);
                in = turn > 0 ? s >= 0 : s <= 0;
            }
            if (in && (float)bayer[y & 7][x & 7] / 64 > (lit - 0.38f) / 0.24f)
                dot(x, y, two);
        }
}

static t_P seen(int x, int y, float *v)
{
    float h = land[y][x] > 0 ? land[y][x] : 0, z = 26 + (float)y, k = 236 / z;
    *v = land[y][x];
    return (t_P){ 128 + ((float)x - N / 2.0f) * k * 1.02f, 40 + (21 - h * 30) * k };
}

static void rowDraw(int y)
{
    for (int x = 0; x < N; x++)
    {
        float a, b, c, d;
        t_P   p = seen(x, y + 1, &a), q = seen(x + 1, y + 1, &b), r = seen(x + 1, y, &c), s = seen(x, y, &d);
        float l1 = 0.5f + (b - a) * -3.6f + (a - d) * 1.6f, l2 = 0.5f + (c - d) * -3.6f + (b - c) * 1.6f;     // The sun is to the right.
        l1 = 1 - l1;
        l2 = 1 - l2;
        t_P one[3] = { p, q, s }, two[3] = { q, r, s };
        part(one, a, b, d, l1, y);
        part(two, b, c, d, l2, y);
    }
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgbs[3][16] = {
        { 0x000, 0x36B, 0x59D, 0x9CE, 0xFF9, 0x14A, 0x15B, 0xEC8, 0x5B3, 0x382, 0x153, 0xA87, 0x543, 0xFFF, 0x9AD, 0x000 },     // Noon,
        { 0x000, 0x426, 0xA45, 0xF95, 0xFE7, 0x325, 0x436, 0xC85, 0x584, 0x353, 0x132, 0xA65, 0x423, 0xFCB, 0x868, 0x000 },     // evening,
        { 0x000, 0x002, 0x114, 0x237, 0xEEC, 0x013, 0x024, 0x667, 0x243, 0x132, 0x021, 0x446, 0x223, 0xACE, 0x558, 0x000 } };   // night.
    static const uint8_t tms[3][16] = {
        { 1, 4, 5, 7, 11, 4, 4, 11, 3, 2, 12, 10, 6, 15, 14, 1 },
        { 1, 13, 8, 9, 11, 4, 4, 10, 2, 12, 12, 8, 6, 15, 14, 1 },
        { 1, 1, 1, 4, 15, 4, 4, 14, 2, 12, 12, 14, 4, 15, 14, 1 } };
    int day = rnds(3), row = -1, hold = 0, n = 2, wipe = -1;
    memset(scene, 0, sizeof(scene));
    sceneColours(rgbs[day], tms[day]);
    while (!svWoken())
    {
        for (int i = 0; i < CELLS; i++)
            cell[i] = 0;
        if (wipe >= 0)                          // The old ones go, from both sides.
        {
            for (int k = 0; k < 2; k++, wipe++)
            {
                box(wipe * 4, 0, 4, H, 0);
                box(W - 4 - wipe * 4, 0, 4, H, 0);
            }
            if (wipe >= 32)
            {
                wipe = -1;
                row  = -1;
                drawEnd();
                n = drawShow(2, rgbs[day]);
                day = (day + 1 + rnds(2)) % 3;
                sceneColours(rgbs[day], tms[day]);
                if (more)
                    svPalette(0, rgbs[day], 16);
                continue;
            }
        }
        else if (row < 0)
        {
            landMake(rndf(0.46f, 0.56f));
            sunX = rndf(150, 236);
            sunY = rndf(14, 34);
            skyDraw();
            row = ROWS;
        }
        else if (row > 0)
        {
            rowDraw(--row);
            if (row == 0)
            {
                hold = 900;
                napp->log("Fractal Landscape: drawn");
            }
        }
        else if ((hold -= n) <= 0)
            wipe = 0;
        drawEnd();
        n = drawShow(row > 0 ? 4 : 2, rgbs[day]);
    }
    return svEnd("Fractal Landscape");
}
