// train.c - what goes by a train's window: hills, villages, bridges, tunnels, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Each layer at its own pace, the near ones fast; what is where comes from its place's number, so nothing has to be kept.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define X0          16                          // The window.
#define X1          240
#define Y0          16
#define Y1          152
#define PLACE       2600                        // Dots of the near layer from one kind of country to the next.
enum { C_SKY = 1, C_SKY2, C_FAR, C_HILL, C_FIELD, C_FIELD2, C_NEAR, C_WALL, C_ROOF, C_DARK, C_WATER, C_LIGHT, C_FRAME, C_FRAME2, C_SEAT };
enum { P_FIELDS, P_TOWN, P_BRIDGE, P_TUNNEL, P_WOOD };

static uint32_t salt;

static uint32_t chance(int k, int what)         // A number for place k, always the same one.
{
    uint32_t h = (uint32_t)k * 2654435761u ^ (uint32_t)what * 1597334677u ^ salt;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    h *= 3266489917u;
    return h ^ h >> 16;
}

static float slope(float x, float wide, int what)      // Between -1 and 1, smooth.
{
    x /= wide;
    int   i = floori(x);
    float t = x - (float)i, a = (float)(chance(i, what) & 1023) / 512 - 1, b = (float)(chance(i + 1, what) & 1023) / 512 - 1;
    t = t * t * (3 - 2 * t);
    return a + (b - a) * t;
}

static int kindAt(int place)
{
    static const uint8_t kinds[8] = { P_FIELDS, P_TOWN, P_BRIDGE, P_WOOD, P_TOWN, P_FIELDS, P_TUNNEL, P_BRIDGE };
    return place <= 0 ? P_FIELDS : kinds[(chance(place / 8, 90) + (uint32_t)place * 3) & 7];
}

static inline void col1(int x, int y0, int y1, int c)  // A line down.
{
    if (x < X0 || x >= X1)
        return;
    for (int y = y0 < Y0 ? Y0 : y0; y < (y1 > Y1 ? Y1 : y1); y++)
        scene[y * W + x] = (uint8_t)c;
}

static void rect(int x, int y, int w, int h, int c)
{
    for (int i = 0; i < w; i++)
        col1(x + i, y, y + h, c);
}

static void tree(int x, int foot, int r, bool pine)
{
    rect(x - 1, foot - r, 2, r + 2, C_DARK);
    for (int i = -r; i <= r; i++)
    {
        int k = i < 0 ? -i : i;
        if (pine)
            col1(x + i, foot - r * 3 + k * 3, foot - r / 2, C_NEAR);
        else
        {
            int h = (int)__builtin_sqrtf((float)(r * r - i * i));
            col1(x + i, foot - r * 2 - h, foot - r * 2 + h, C_NEAR);
        }
    }
}

static void house(int x, int foot, uint32_t q)
{
    int w = 14 + (int)(q >> 4 & 3) * 4, h = 9 + (int)(q >> 6 & 3) * 2;
    if ((q & 15) == 7)                          // A church.
    {
        rect(x, foot - 26, 8, 28, C_WALL);
        for (int i = 0; i < 8; i++)
            col1(x + i, foot - 26 - (i < 4 ? i : 7 - i) * 4 - 2, foot - 26, C_ROOF);
        rect(x + 3, foot - 20, 2, 4, C_DARK);
        w = 18;
        x += 8;
        h = 11;
    }
    rect(x, foot - h, w, h + 2, C_WALL);
    for (int i = -1; i <= w; i++)
        col1(x + i, foot - h - 1 - (i < w / 2 ? i + 1 : w - i) * 2 / 3, foot - h, C_ROOF);
    for (int i = 2; i + 3 < w; i += 5)
        rect(x + i, foot - h + 3, 2, 3, (q >> (8 + i)) & 1 ? C_LIGHT : C_DARK);
}

static void viewDraw(float at)
{
    int place = (int)(at / PLACE), kind = kindAt(place), next = kindAt(place + 1);
    float part = at - (float)place * PLACE;     // The near layer's edge between two kinds goes over the window.
    int   edge = (int)(PLACE - part);           // From here on, in dots from the window's left, the next one.
    float far = at * 0.012f, hills = at * 0.06f, mid = at * 0.24f;
    for (int y = Y0; y < Y1; y++)
        memset(&scene[y * W + X0], y < 52 ? C_SKY : C_SKY2, X1 - X0);
    for (int x = X0; x < X1; x++)
    {
        int  i  = x - X0;
        int  k  = i < edge ? kind : next;
        bool in = k == P_TUNNEL;
        if (in)
        {
            col1(x, Y0, Y1, C_DARK);
            int w = (i + (int)at) % 180;        // Its lamps.
            if (w < 7)
                col1(x, 60, 63, C_LIGHT);
            continue;
        }
        float f = (float)i;
        int   y = (int)(66 + 15 * slope(f + far, 46, 1) + 5 * slope(f + far, 13, 2));
        col1(x, y, 100, C_FAR);
        y = (int)(88 + 9 * slope(f + hills, 70, 3) + 3 * slope(f + hills, 23, 4));
        col1(x, y, 124, C_HILL);
        y = (int)(108 + 3 * slope(f + mid, 90, 5));
        col1(x, y, 128, (int)(chance(floori((f + mid) / 64), 6) & 1) ? C_FIELD : C_FIELD2);
        if (k == P_BRIDGE)
            col1(x, 116, Y1, C_WATER);
        else
            col1(x, 126, Y1, C_FIELD);
    }
    if (kind == P_TUNNEL && edge >= X1 - X0)
        return;
    // Trees and houses of the middle layer: one place each 26 dots.
    for (int s = floori((mid - 30) / 26); s <= floori((mid + X1 - X0 + 30) / 26); s++)
    {
        uint32_t q = chance(s, 7);
        int      x = X0 + (int)((float)s * 26 - mid) + (int)(q >> 20 & 7);
        int      e = x - X0 < edge ? kind : next, foot = (int)(110 + 3 * slope((float)(x - X0) + mid, 90, 5));
        if (e == P_TUNNEL || e == P_BRIDGE)
            continue;
        if (e == P_TOWN)
            house(x, foot + 6 + (int)(q >> 24 & 3), q);
        else if ((q & 3) != 0 || e == P_WOOD)
            tree(x, foot + 4, 4 + (int)(q >> 8 & 3), e == P_WOOD || (q & 64));
        else if ((q & 28) == 0)
            house(x, foot + 5, q);
    }
    for (int s = floori(at / 210); s <= floori((at + X1 - X0) / 210); s++)     // The posts by the line; on a bridge, its girders.
    {
        int x = X0 + (int)((float)s * 210 - at), e = x - X0 < edge ? kind : next;
        if (e == P_BRIDGE)
        {
            rect(x, Y0, 7, Y1 - Y0, C_DARK);
            for (int i = 0; i < 105; i++)
            {
                col1(x + i, Y0 + i * 130 / 105, Y0 + i * 130 / 105 + 6, C_DARK);
                col1(x + 105 + i, Y1 - 6 - i * 130 / 105, Y1 - i * 130 / 105, C_DARK);
            }
        }
        else if (e != P_TUNNEL)
        {
            rect(x, 26, 4, Y1 - 26, C_DARK);
            rect(x - 9, 34, 22, 2, C_DARK);
        }
    }
    for (int i = 0; i < X1 - X0; i++)           // The wires hang between the posts; the bridge has a rail.
    {
        int   e = i < edge ? kind : next, u = ((int)at + i) % 210;
        float t = (float)u / 105 - 1;
        if (e == P_BRIDGE)
            col1(X0 + i, 138, 142, C_DARK);
        else if (e != P_TUNNEL)
            col1(X0 + i, (int)(46 - 11 * t * t), (int)(46 - 11 * t * t) + 1, C_DARK);
        if (e == P_TUNNEL)
            continue;
        if (e != P_BRIDGE && slope((float)i + at, 36, 8) > 0.25f)  // Bushes, close by.
            col1(X0 + i, (int)(Y1 + 4 - 22 * slope((float)i + at, 36, 8)), Y1, C_NEAR);
    }
}

static void carriage(void)                      // What is round the window: it does not move.
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            scene[y * W + x] = (uint8_t)(y > 172 ? C_SEAT : C_FRAME);
    memset(cell, 0, CELLS);
    box(X0 - 8, Y0 - 8, X1 - X0 + 16, Y1 - Y0 + 16, C_FRAME2);
    box(0, 164, W, 4, C_FRAME2);                // The table's edge.
    for (int x = 8; x < W; x += 32)
        box(x, 176, 16, 16, C_FRAME);
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x6BF, 0xBEF, 0x89C, 0x496, 0x7B4, 0xCC5, 0x263, 0xEDC, 0xB43, 0x222, 0x37C, 0xFE8, 0x853, 0xB85, 0x722 };
    static const uint8_t  tms[16] = { 1, 5, 7, 4, 2, 3, 10, 12, 15, 8, 1, 4, 11, 6, 10, 8 };
    sceneColours(rgb, tms);
    salt = rnd();
    carriage();
    sceneBytes(0, W, 0, H, pat, col);
    int   n = 2;
    float at = 0, v = 0;
    int   was = -1;
    while (!svWoken())
    {
        v   = v < 2.6f ? v + 0.006f * (float)n : 2.6f;              // It leaves the station slowly.
        at += v * (float)n;
        if (at > 2000000)
            at -= PLACE * 700;
        if ((int)(at / PLACE) != was)
        {
            char s[40];
            was = (int)(at / PLACE);
            snprintf(s, sizeof(s), "Train Journey: place %d, kind %d", was, kindAt(was));
            napp->log(s);
        }
        viewDraw(at);
        sceneBytes(X0, X1, Y0, Y1, pat, col);
        n = drawShow(2, rgb);
    }
    return svEnd("Train Journey");
}
