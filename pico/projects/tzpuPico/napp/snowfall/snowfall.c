// snowfall.c - snow that falls on a village at night and lies there, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. When all of it is white, another
// village comes. Any key or a joystick moved: back to the menu.
// Graphics II, the same on every VDP; an F18A or a PICO9918 has softer colours and a sky that is lighter below.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"
#include "savers/scene.inl"

#define FLAKES      120
#define PUFFS       12
#define WINDOWS     40
enum { C_SHUT, C_SKY1, C_SKY2, C_SKY3, C_SKY4, C_HILL, C_GRASS, C_ROOF, C_WALL, C_WALL2, C_TREE, C_TREE2, C_DOOR, C_SMOKE, C_LIGHT, C_SNOW };

typedef struct { float x, y, v, sway; int down; bool near; } t_Flake;   // down: where a near one lands.
typedef struct { float x, y; int age; } t_Puff;
static t_Flake flake[FLAKES];
static t_Puff  puff[PUFFS];
static uint8_t base[BYTES], baseCol[BYTES];
static uint8_t top[W], depth[W], most[W];       // What the snow lies on, how much there is, and how much there can be.
static struct { uint8_t x, y, w, h; bool lit; } window[WINDOWS];
static uint8_t floorAt[W], drift[W];               // The ground in front of the houses, and how high the snow on it is.
static int     grass, grassAll;                    // Its dots that are not white yet, and all of them.
static int     windows, chimneyX[8], chimneyY[8], chimneys;

static void put(int x, int y, int c, int snow)  // snow: what may lie on it; -1, nothing does.
{
    if (x < 0 || x >= W || y < 0 || y >= H)
        return;
    scene[y * W + x] = (uint8_t)c;
    if (snow >= 0 && y < top[x])
    {
        top[x]  = (uint8_t)y;
        most[x] = (uint8_t)snow;
    }
}

static void box(int x, int y, int w, int h, int c, int snow)
{
    for (int k = 0; k < w * h; k++)
        put(x + k % w, y + k / w, c, snow);
}

static void windowAt(int x, int y, int w, int h)
{
    bool lit = rnds(4) != 0;
    box(x, y, w, h, lit ? C_LIGHT : C_SHUT, -1);
    if (windows < WINDOWS && x >= 0 && x + w <= W)
    {
        window[windows].x   = (uint8_t)x;
        window[windows].y   = (uint8_t)y;
        window[windows].w   = (uint8_t)w;
        window[windows].h   = (uint8_t)h;
        window[windows].lit = lit;
        windows++;
    }
}

static void chimney(int x, int y)
{
    box(x, y, 6, 14, C_WALL2, 2);
    if (chimneys < 8 && x > 0 && x < W - 8)
    {
        chimneyX[chimneys]   = x + 2;
        chimneyY[chimneys++] = y;
    }
}

static void house(int x, int foot, int w)       // w: a multiple of 8, as x, so that the walls' edges are clean.
{
    int  h = 20 + rnds(3) * 4, wall = rnds(2) ? C_WALL : C_WALL2, y = foot - h;
    bool gable = rnds(2);
    if (gable)                                  // Its roof's end to us,
    {
        int up = w / 2 + 3;
        chimney(x + w - 12, y - up + 2);
        for (int r = 0; r < up; r++)
            for (int i = -(r + 1); i < r + 1; i++)
                put(x + w / 2 + i, y - up + r, r - (i < 0 ? -i - 1 : i) < 3 ? C_ROOF : wall, 3);
        windowAt(x + w / 2 - 3, y - up / 2 + 2, 6, 6);
    }
    else                                        // or its side.
    {
        int up = 15;
        chimney(x + 8, y - up - 6);
        for (int r = 0; r < up; r++)
            for (int i = -r / 3 + 2; i < w + r / 3 - 2; i++)
                put(x + i, y - up + r, C_ROOF, 4);
    }
    box(x, y, w, foot + 12 - y, wall, -1);
    int doorAt = rnds(2) ? x + 6 : x + w - 14;
    box(doorAt, foot - 15, 8, 26, C_DOOR, -1);
    for (int i = x + 5; i + 7 < x + w; i += 12)
        if (i + 7 < doorAt - 1 || i > doorAt + 9)
            windowAt(i, foot - 15, 7, 7);
}

static void church(int x, int foot)
{
    box(x, foot - 52, 16, 64, C_WALL, 2);
    for (int r = 0; r < 34; r++)                // The spire,
        for (int i = -(r / 4 + 1); i < r / 4 + 1; i++)
            put(x + 8 + i, foot - 86 + r, C_ROOF, 1);
    box(x + 7, foot - 94, 2, 9, C_SMOKE, -1);   // its cross,
    box(x + 5, foot - 92, 6, 2, C_SMOKE, -1);
    for (int r = 0; r < 16; r++)                // the nave.
        for (int i = 16; i < 42 + r / 3; i++)
            put(x + i, foot - 40 + r, C_ROOF, 4);
    box(x + 16, foot - 24, 24, 36, C_WALL, -1);
    windowAt(x + 5, foot - 44, 6, 10);
    box(x + 4, foot - 14, 8, 26, C_DOOR, -1);
    windowAt(x + 20, foot - 19, 5, 11);
    windowAt(x + 30, foot - 19, 5, 11);
}

static void tree(int x, int foot, int h)
{
    box(x - 1, foot - 6, 3, 14, C_DOOR, -1);
    int body = h - 6;
    for (int r = 0; r < body; r++)              // Three tiers, each wider than the one above.
    {
        int tier = r * 3 / body, in = r - tier * body / 3, w = tier * h / 14 + in * h / (body + 4) + 1;
        for (int i = -w; i <= w; i++)
            put(x + i, foot - h + r, i * 3 < -w + (in & 1) ? C_TREE2 : C_TREE, 2);
    }
}

static void snowman(int x, int foot)
{
    static const struct { int8_t y, r; } ball[3] = { { 0, 7 }, { -10, 5 }, { -18, 4 } };
    for (int k = 0; k < 3; k++)
        for (int y = -ball[k].r; y <= ball[k].r; y++)
            for (int i = -ball[k].r; i <= ball[k].r; i++)
                if (i * i + y * y <= ball[k].r * ball[k].r + 1)
                    put(x + i, foot - 5 + ball[k].y + y, C_SNOW, -1);
    box(x - 3, foot - 32, 7, 5, C_ROOF, 1);     // Hat, eyes, nose, buttons.
    box(x - 5, foot - 27, 11, 1, C_ROOF, -1);
    put(x - 2, foot - 24, C_ROOF, -1);
    put(x + 1, foot - 24, C_ROOF, -1);
    box(x, foot - 22, 4, 1, C_DOOR, -1);
    put(x, foot - 16, C_ROOF, -1);
    put(x, foot - 13, C_ROOF, -1);
}

static int ground(int x, float a, float b)
{
    return (int)(172 + 3 * nsin((float)x * 0.03f + a) + 2 * nsin((float)x * 0.071f + b));
}

static void villageMake(void)
{
    float a = rndf(0, 6), b = rndf(0, 6), c = rndf(0, 6);
    int   moon = 24 + rnds(208);
    windows = chimneys = 0;
    memset(top, H, W);
    memset(depth, 0, W);
    for (int y = 0; y < H; y++)
        memset(&scene[y * W], y < 48 ? C_SKY1 : y < 84 ? C_SKY2 : y < 112 ? C_SKY3 : C_SKY4, W);
    for (int i = 0; i < 40; i++)
        scene[rnds(90) * W + rnds(W)] = C_SMOKE;
    for (int y = -11; y <= 11; y++)
        for (int x = -11; x <= 11; x++)
            if (x * x + y * y <= 122 && (x - 5) * (x - 5) + (y + 3) * (y + 3) > 96)
                put(moon + x, 24 + y, C_LIGHT, -1);
    for (int x = 0; x < W; x++)
    {
        int h = (int)(134 + 9 * nsin((float)x * 0.021f + c) + 5 * nsin((float)x * 0.049f + a));
        for (int y = h; y < H; y++)
            scene[y * W + x] = C_HILL;
    }
    for (int i = 0; i < 9; i++)                 // Small trees on the hills.
    {
        int x = rnds(W), y = (int)(136 + 9 * nsin((float)x * 0.021f + c) + 5 * nsin((float)x * 0.049f + a)), h = 8 + rnds(6);
        for (int r = 0; r < h; r++)
            for (int k = -r / 3; k <= r / 3; k++)
                put(x + k, y - h + r, C_HILL, -1);
    }
    // The village, from the left: a church somewhere in it, trees between.
    int at = rnds(3) * 8, holy = 1 + rnds(3), k = 0, man = 1 + rnds(3);
    while (at < W - 24)
    {
        int foot = 172, w = k == holy ? 48 : 32 + rnds(3) * 8;
        if (at + w > W)
            break;
        if (k == holy)
            church(at, foot);
        else
            house(at, foot, w);
        at += w + 8;
        if (k == man && at < W - 40)
        {
            snowman(at + 12, ground(at + 12, a, b) + 2);
            at += 32;
        }
        else if (at < W - 16)
        {
            tree(at + 8, ground(at + 8, a, b) + 1, 30 + rnds(22));
            at += 24;
        }
        k++;
    }
    for (int x = 0; x < W; x++)
    {
        int g = ground(x, a, b);
        for (int y = g; y < H; y++)
            scene[y * W + x] = C_GRASS;
        if (top[x] >= g)
        {
            top[x]  = (uint8_t)g;
            most[x] = (uint8_t)(9 + 3 * nsin((float)x * 0.05f + c));
        }
    }
    tree(6 + rnds(20), 188, 46);                // Two in front.
    tree(W - 6 - rnds(20), 189, 52);
    grass = 0;
    for (int x = 0; x < W; x++)
    {
        floorAt[x] = (uint8_t)ground(x, a, b);
        drift[x]   = 0;
        for (int y = floorAt[x]; y < H; y++)
            grass += scene[y * W + x] == C_GRASS;
    }
    grassAll = grass;
}

// A flake has come down at x: on the lowest snow about it. True if there was room.
static bool lie(int x)
{
    int best = -1, least = 1000;
    for (int k = 0; k < 9; k++)
    {
        int q = x + (k & 1 ? (k + 1) / 2 : -k / 2);
        if (q < 0 || q >= W || depth[q] >= most[q])
            continue;
        int d = top[q] > top[x] + 8 || top[q] + 8 < top[x] ? 1000 : depth[q] * 64 / most[q];
        if (d < least)
        {
            least = d;
            best  = q;
        }
    }
    if (best < 0)
        return false;
    depth[best]++;
    int y = top[best] - depth[best];
    if (y < 0)
        return false;
    scene[y * W + best] = C_SNOW;
    sceneBytes(best & ~7, (best & ~7) + 8, y, y + 1, base, baseCol);
    return true;
}

// A flake that has come down in front of the houses, at (x, y): the ground is white there. Where it was, the snow gets higher.
static void whiten(int x, int y)
{
    bool was = true;
    for (int k = 0; k < 13; k++)                // 5 dots, 5 and 3.
    {
        int xx = x - 2 + (k < 10 ? k % 5 : k - 9), yy = y + (k < 10 ? k / 5 : -1);
        if (xx < 0 || xx >= W || yy < floorAt[xx] || yy >= H || scene[yy * W + xx] != C_GRASS)
            continue;
        scene[yy * W + xx] = C_SNOW;
        sceneBytes(xx & ~7, (xx & ~7) + 8, yy, yy + 1, base, baseCol);
        grass--;
        was = false;
    }
    if (!was || x < 2 || x >= W - 2)
        return;
    int low = x;
    for (int k = -2; k <= 2; k++)
        if (drift[x + k] < drift[low])
            low = x + k;
    x = low;
    int up = floorAt[x] - drift[x] - 1;
    if (drift[x] >= 4 + (int)(2 * nsin((float)x * 0.06f)) || scene[up * W + x] == C_TREE || scene[up * W + x] == C_TREE2)
        return;
    drift[x]++;
    scene[up * W + x] = C_SNOW;
    sceneBytes(x & ~7, (x & ~7) + 8, up, up + 1, base, baseCol);
}

static void spot(int x, int y, int w, uint8_t c)    // Dots of w x w in front of what has one colour there, or that colour too.
{
    for (int k = 0; k < w * w; k++)
    {
        int xx = x + k % w, yy = y + k / w;
        if (xx < 0 || xx >= W || yy < 0 || yy >= H)
            continue;
        int     a = AT(xx, yy);
        uint8_t b = (uint8_t)(0x80 >> (xx & 7));
        if (pat[a] == 0 && (col[a] & 15) != c)
        {
            pat[a] = b;
            col[a] = (uint8_t)(c << 4 | (col[a] & 15));
        }
        else if (col[a] >> 4 == c)
            pat[a] |= b;
        else if ((col[a] & 15) == c)
            pat[a] &= (uint8_t)~b;
    }
}

static void flakeNew(t_Flake *f, int i, bool first)
{
    f->near = i & 1;
    f->down = H - 1 - rnds(24);
    f->x    = rndf(-10, W + 10);
    f->y    = first ? rndf(-60, 150) : rndf(-14, -2);
    f->v    = f->near ? rndf(0.6f, 0.95f) : rndf(0.32f, 0.5f);
    f->sway = rndf(0, 6.28f);
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x001, 0x012, 0x124, 0x236, 0x113, 0x132, 0x412, 0xA74, 0x865, 0x142, 0x263, 0x521, 0x99B, 0xFD6, 0xFFF };
    static const uint8_t  tms[16] = { 1, 1, 1, 1, 1, 4, 12, 6, 14, 8, 12, 2, 6, 14, 11, 15 };
    sceneColours(rgb, tms);
    villageMake();
    sceneBytes(0, W, 0, H, base, baseCol);
    for (int i = 0; i < FLAKES; i++)
        flakeNew(&flake[i], i, true);
    for (int i = 0; i < PUFFS; i++)
        puff[i].age = -1;
    int      n = 2, wipe = W, smoke = 0, change = 200, still = 0;
    uint32_t frames = 0;
    uint8_t  white = sceneMap[C_SNOW], grey = sceneMap[C_SMOKE];
    while (!svWoken())
    {
        frames += (uint32_t)n;
        float wind = 0.18f * nsin((float)(frames % 100000) * 0.0031f) + 0.1f;
        if (wipe < W)                           // The next village comes in from the left.
        {
            sceneBytes(wipe, wipe + 8, 0, H, base, baseCol);
            wipe += 8;
        }
        else if (still > 0 && (still -= n) <= 0)
        {
            still = 0;
            villageMake();
            for (int i = 0; i < PUFFS; i++)
                puff[i].age = -1;
            wipe = 0;
        }
        change -= n;
        if (change <= 0 && windows > 0 && wipe >= W)    // Somebody goes to bed, or gets up.
        {
            int w = rnds(windows);
            window[w].lit = !window[w].lit;
            for (int y = window[w].y; y < window[w].y + window[w].h; y++)
                memset(&scene[y * W + window[w].x], window[w].lit ? C_LIGHT : C_SHUT, window[w].w);
            sceneBytes(window[w].x, window[w].x + window[w].w, window[w].y, window[w].y + window[w].h, base, baseCol);
            change = 160 + rnds(300);
        }
        memcpy(pat, base, BYTES);
        memcpy(col, baseCol, BYTES);
        smoke -= n;
        for (int i = 0; i < PUFFS; i++)
        {
            t_Puff *p = &puff[i];
            if (p->age < 0)
            {
                if (smoke <= 0 && chimneys > 0 && wipe >= W)
                {
                    int c = rnds(chimneys < 3 ? chimneys : 3);
                    *p = (t_Puff){ (float)chimneyX[c], (float)chimneyY[c] - 3, 0 };
                    smoke = 28;
                }
                continue;
            }
            p->age += n;
            p->y   -= 0.22f * (float)n;
            p->x   += (wind * 0.8f + 0.05f) * (float)n;
            if (p->age > 170)
                p->age = -1;
            else
                spot((int)p->x, (int)p->y, p->age < 50 ? 2 : 3, grey);
        }
        for (int i = 0; i < FLAKES; i++)
        {
            t_Flake *f = &flake[i];
            f->y    += f->v * (float)n;
            f->sway += 0.03f * (float)n;
            f->x    += (wind * (f->near ? 1.6f : 1) + 0.16f * nsin(f->sway)) * (float)n;
            int x = (int)(f->x + 32) - 32, y = (int)(f->y + 64) - 64;
            if (x >= 0 && x < W && y >= (f->near && f->down > floorAt[x] ? f->down : f->near ? floorAt[x] : top[x] - depth[x] - 1))
            {
                if (wipe >= W)
                {
                    if (f->near)
                        whiten(x, y);
                    else
                    {
                        lie(x);
                        lie(x + 1 < W ? x + 1 : x);
                    }
                }
                flakeNew(f, i, false);
            }
            else if (y >= H || x < -20 || x > W + 20)
                flakeNew(f, i, false);
            else
                spot(x, y, f->near ? 2 : 1, white);
        }
        if (still == 0 && wipe >= W)
        {
            int have = 0, all = 0;
            for (int x = 0; x < W; x++)
            {
                have += depth[x];
                all  += most[x];
            }
            if (have * 100 >= all * 90 && grass * 100 <= grassAll * 3)
            {
                still = 600;
                napp->log("Snowfall: all white");
            }
        }
        n = svSync(2);
        svSend();
        if (svFrames == 1)
        {
            if (more)
                svPalette(0, rgb, 16);
            svShow();
        }
    }
    return svEnd("Snowfall");
}
