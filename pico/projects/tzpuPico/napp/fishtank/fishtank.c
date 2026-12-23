// fishtank.c - a fish tank for the NABU picoZ80 as a native program (.nap), a screensaver: put it in the menu's
// screensavers/ folder and choose it in the Settings. Fish of six kinds swim by, their tails beating, over sand, rocks and an
// old castle; the weeds sway and bubbles rise. Any key or a joystick moved: back to the menu.
//
// The tank is Graphics II, drawn when it starts; of the weeds only what moves is sent. The fish are sprites, each with
// patterns of its own that are made as it swims.
//  - An F18A or a PICO9918: sprites of 7 colours, and 16 colours of our own for the tank.
//  - A TMS9918A has no more than four sprites on a line: each fish keeps to its own height, of two sprites side by side in
//    one colour and one over them for its stripes and eye, which leaves one for a bubble.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"
#include "savers/art.inl"

#define FISH        6                           // The first is the tall one: 32 x 32, the others 32 x 16.
#define KINDS       6
#define BUBBLES     8
#define BEATS       8                           // Drawings of a tail's beat.
#define WEEDS_TOP   84                          // The lines the weeds are in.
#define WEEDS_END   178

// The tank's colours: water from deep to light, sand, weed, rock, coral ...
enum { T_NONE, T_W1, T_W2, T_W3, T_W4, T_SAND, T_SANDL, T_SANDD, T_WEEDD, T_WEEDL, T_ROCKD, T_ROCKL, T_CORAL, T_CORALL, T_WHITE, T_BLACK };
static const uint16_t rgbTank[16] = { 0x000, 0x026, 0x039, 0x15B, 0x38D, 0xCA6, 0xFD9, 0x874, 0x063, 0x3B4, 0x345, 0x89A, 0xC36, 0xF8A, 0xFFF, 0x012 };
static const uint8_t  tmsTank[16] = { 1, 4, 4, 4, 5, 10, 11, 6, 12, 2, 1, 14, 13, 9, 15, 1 };
static const uint16_t rgbTms[16] = { 0x000, 0x000, 0x2C4, 0x5D7, 0x55E, 0x77F, 0xD54, 0x4EF, 0xF55, 0xF77, 0xDC5, 0xEC8, 0x2B3, 0xC5B, 0xCCC, 0xFFF };

static uint8_t tank[H][W], over[H][W];          // Without the weeds; the weeds.
static uint8_t near16[16][16];                  // How far one colour is from another.

typedef struct
{
    float x, y, speed, home;                    // home: the height it swims about.
    int   kind, dir, beat, step, shown;         // dir 1: to the right.
    float bob;
} t_Fish;
static t_Fish  fish[FISH];
static uint8_t art[KINDS][32][32];              // Facing left; the small ones in the upper half.
typedef struct { float x, y; int size; bool on; } t_Bubble;
static t_Bubble bubble[BUBBLES];

// ---------------------------------------------------------------------------
// The fish. Colours: 1 body, 2 its light, 3 its dark, 4 stripes, 5 a second mark, 6 the eye's white, 7 black.
// ---------------------------------------------------------------------------
static const uint16_t rgbFish[KINDS][8] = {
    { 0, 0xDDE, 0xFFF, 0x99B, 0x223, 0xFC3, 0xFFF, 0x112 },     // Angelfish: silver, black bands, yellow
    { 0, 0xF72, 0xFA4, 0xC41, 0xFFF, 0x410, 0xFFF, 0x112 },     // Clownfish
    { 0, 0x25E, 0x6AF, 0x13A, 0x114, 0xFE3, 0xFFF, 0x112 },     // Tang: blue, its tail yellow
    { 0, 0xFD2, 0xFF9, 0xD90, 0x431, 0xFFF, 0xFFF, 0x112 },     // Butterfly fish: yellow
    { 0, 0xABC, 0xEFF, 0x678, 0x2EF, 0xF34, 0xFFF, 0x112 },     // Tetra: silver, a bright line, red
    { 0, 0xF93, 0xFD7, 0xD51, 0xFFC, 0xFB5, 0xFFF, 0x112 },     // Goldfish
};
// On a TMS9918A: the body's colour, the other's, and which numbers are the other's.
static const uint8_t tmsFish[KINDS][3] = { { 15, 1, 0x90 }, { 9, 15, 0x50 }, { 7, 1, 0x90 }, { 11, 1, 0x90 }, { 14, 8, 0xB0 }, { 10, 1, 0x80 } };

static void eye(const t_Canvas *c, int x, int y)
{
    dot(c, x, y, 6);
    dot(c, x + 1, y, 7);
    dot(c, x, y + 1, 6);
    dot(c, x + 1, y + 1, 7);
    dot(c, x, y - 1, 6);
    dot(c, x + 1, y - 1, 6);
}

// v where the body (1-3) is between two columns, sloped by lean a line.
static void band(const t_Canvas *c, float x0, float x1, float lean, uint8_t v)
{
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++)
        {
            float   f = (float)x + 0.5f - ((float)y - (float)c->h / 2) * lean;
            uint8_t b = c->p[y * c->w + x];
            if (f >= x0 && f < x1 && b >= 1 && b <= 3)
                c->p[y * c->w + x] = v;
        }
}

static void body(const t_Canvas *c, float cx, float cy, float rx, float ry)
{
    oval(c, cx, cy, rx, ry, 1);
    for (int y = 0; y < c->h; y++)              // Its back darker, its belly lighter.
        for (int x = 0; x < c->w; x++)
        {
            float dx = ((float)x + 0.5f - cx) / rx, dy = ((float)y + 0.5f - cy) / ry;
            if (dx * dx + dy * dy <= 1)
                dot(c, x, y, dy < -0.55f ? 3 : dy > 0.35f ? 2 : 1);
        }
}

static void fishMake(void)
{
    t_Canvas c[KINDS];
    for (int k = 0; k < KINDS; k++)
        c[k] = (t_Canvas){ &art[k][0][0], 32, k == 0 ? 32 : 16 };

    // Angelfish: high, long fins above and below.
    SHAPE(&c[0], 3, { 9, 9 }, { 15, 3 }, { 25, 0 }, { 20, 8 }, { 20, 12 });
    SHAPE(&c[0], 3, { 9, 23 }, { 15, 29 }, { 25, 32 }, { 20, 24 }, { 20, 20 });
    SHAPE(&c[0], 5, { 20, 16 }, { 29, 10 }, { 27, 16 }, { 29, 22 });
    body(&c[0], 12, 16, 10, 9);
    SHAPE(&c[0], 5, { 10, 22 }, { 12, 22 }, { 13, 31 });
    band(&c[0], 6, 8, 0, 4);
    band(&c[0], 12, 15, 0, 4);
    band(&c[0], 19, 21, 0, 4);
    eye(&c[0], 4, 14);

    // Clownfish: three white bands with dark edges.
    SHAPE(&c[1], 3, { 9, 4 }, { 12, 1 }, { 18, 2 }, { 21, 5 });
    SHAPE(&c[1], 3, { 12, 11 }, { 18, 15 }, { 19, 11 });
    SHAPE(&c[1], 1, { 20, 8 }, { 28, 2 }, { 30, 5 }, { 30, 11 }, { 28, 14 });
    body(&c[1], 12, 8, 11, 5.6f);
    band(&c[1], 6, 10, 0.1f, 5);
    band(&c[1], 13, 18, -0.1f, 5);
    band(&c[1], 21, 24, 0, 5);
    for (int y = 0; y < 16; y++)
        for (int x = 1; x < 31; x++)
            if (art[1][y][x] == 5 && (art[1][y][x - 1] == 5 || art[1][y][x - 1] == 4) && art[1][y][x + 1] == 5)
                art[1][y][x] = 4;
    eye(&c[1], 4, 7);

    // Tang: a dark mark along it, a yellow tail.
    SHAPE(&c[2], 3, { 6, 4 }, { 12, 1 }, { 21, 2 }, { 23, 6 });
    SHAPE(&c[2], 3, { 9, 12 }, { 15, 15 }, { 21, 14 }, { 22, 10 });
    SHAPE(&c[2], 5, { 22, 8 }, { 30, 2 }, { 28, 8 }, { 30, 14 });
    body(&c[2], 13, 8, 11, 6);
    SHAPE(&c[2], 4, { 9, 6 }, { 13, 3.5f }, { 22, 5 }, { 25, 8 }, { 22, 10 }, { 17, 10 }, { 20, 7 }, { 13, 6 });
    eye(&c[2], 5, 6);

    // Butterfly fish: a long nose, a dark band through the eye and one at the tail.
    SHAPE(&c[3], 3, { 9, 5 }, { 14, 0 }, { 22, 1 }, { 23, 6 });
    SHAPE(&c[3], 3, { 9, 11 }, { 14, 16 }, { 22, 15 }, { 23, 10 });
    SHAPE(&c[3], 5, { 22, 8 }, { 29, 4 }, { 28, 8 }, { 29, 12 });
    body(&c[3], 14, 8, 9, 6.6f);
    SHAPE(&c[3], 1, { 1, 8 }, { 8, 5.5f }, { 8, 11 }, { 1, 10 });
    band(&c[3], 7, 10, 0.1f, 4);
    band(&c[3], 20, 23, 0, 4);
    eye(&c[3], 8, 7);

    // Tetra: slim, a bright line, red behind.
    SHAPE(&c[4], 3, { 12, 5 }, { 16, 2 }, { 18, 5 });
    SHAPE(&c[4], 5, { 15, 10 }, { 20, 13 }, { 22, 9 });
    SHAPE(&c[4], 3, { 21, 8 }, { 28, 3 }, { 26, 8 }, { 28, 13 });
    body(&c[4], 12, 8, 11, 3.9f);
    SHAPE(&c[4], 5, { 12, 8.2f }, { 23, 7.5f }, { 22, 10 }, { 14, 12 });
    SHAPE(&c[4], 4, { 6, 6 }, { 21, 6.4f }, { 23, 8 }, { 6, 8 });
    eye(&c[4], 4, 7);

    // Goldfish: round, with long soft fins.
    SHAPE(&c[5], 5, { 9, 4 }, { 13, 0 }, { 20, 1 }, { 18, 5 });
    SHAPE(&c[5], 5, { 11, 12 }, { 16, 16 }, { 18, 11 });
    SHAPE(&c[5], 5, { 18, 7 }, { 26, 0 }, { 31, 1 }, { 27, 7 }, { 31, 14 }, { 25, 15 });
    SHAPE(&c[5], 4, { 21, 7.5f }, { 28, 3 }, { 25.5f, 7.5f }, { 28, 12.5f });
    body(&c[5], 11, 8, 9.5f, 5.8f);
    for (int i = 0; i < 7; i++)                 // Scales.
        dot(&c[5], 10 + i % 4 * 2 + (i > 3), 6 + i / 4 * 2, 3);
    SHAPE(&c[5], 5, { 10, 9 }, { 15, 10 }, { 13, 13 });
    eye(&c[5], 4, 6);
}

// Where the sprites' patterns are: the tall fish's four, then two each, then the bubbles' (TMS9918A: and one more each).
static int slotOf(int i)
{
    int each = more ? 2 : 3;
    return i == 0 ? 0 : (more ? 4 : 6) + (i - 1) * each;
}
#define BUBBLE_SLOT (more ? 14 : 21)

// A fish's patterns at its tail's beat: each column moved up or down, more the nearer the tail.
static void fishShow(const t_Fish *f, int i)
{
    static uint8_t p[32 * 32];
    int      h = i == 0 ? 32 : 16;
    t_Canvas c = { p, 32, h };
    float    t = (float)f->beat * 2 * PI / BEATS;
    for (int x = 0; x < 32; x++)
    {
        float k = (float)x / 31, d = 2.6f * k * k * nsin(t - k * 2.2f);
        int   by = (int)(d + 16.5f) - 16, to = f->dir && !more ? 31 - x : x;
        for (int y = 0; y < h; y++)
            p[y * 32 + to] = y - by >= 0 && y - by < h ? art[f->kind][y - by][x] : 0;
    }
    uint8_t o[32];
    int     slot = slotOf(i), parts = h / 8;
    if (more)
    {
        for (int plane = 0; plane < 3; plane++)
        {
            vdpAt((uint16_t)(SPRPATS + plane * 512 + slot * 32));
            for (int q = 0; q < parts; q++)
            {
                plane16(&c, (q & 1) * 16, (q >> 1) * 16, plane, o);
                for (int b = 0; b < 32; b++)
                    napp->out(VDP_DATA, o[b]);
            }
        }
        return;
    }
    // The other colour's dots, of the 16 columns from the third on (from the nose); then all of it as the body's.
    static uint8_t q1[32 * 32];
    t_Canvas m = { q1, 32, h };
    for (int k = 0; k < 32 * h; k++)
        q1[k] = tmsFish[f->kind][2] >> p[k] & 1 && p[k];
    vdpAt((uint16_t)(SPRPATS + slot * 32));
    for (int r = 0; r < h / 16; r++)
    {
        plane16(&m, f->dir ? 13 : 3, r * 16, 0, o);
        for (int b = 0; b < 32; b++)
            napp->out(VDP_DATA, o[b]);
    }
    for (int k = 0; k < 32 * h; k++)
        q1[k] = p[k] != 0;
    for (int q = 0; q < parts; q++)
    {
        plane16(&m, (q & 1) * 16, (q >> 1) * 16, 0, o);
        for (int b = 0; b < 32; b++)
            napp->out(VDP_DATA, o[b]);
    }
}

static int swims(int i, int kind)               // How many others of its kind there are.
{
    int n = 0;
    for (int k = 1; k < FISH; k++)
        n += k != i && fish[k].kind == kind;
    return n;
}

static void fishEnter(int i, bool first)
{
    static const uint8_t home[FISH] = { 62, 6, 30, 100, 122, 144 };     // 32 lines for the tall one: 62-94.
    t_Fish *f = &fish[i];
    int     was = f->kind;
    if (i == 0)
        f->kind = 0;
    else
        do
            f->kind = 1 + rnds(KINDS - 1);
        while (f->kind == was || rnds(3) < swims(i, f->kind) * 2);
    f->dir   = rnds(2);
    f->speed = i == 0 ? rndf(0.22f, 0.34f) : rndf(0.3f, 0.8f);
    f->home  = home[i];
    f->x     = first ? rndf(0, W - 32) : f->dir ? -32 - rndf(0, 60) : W + rndf(0, 60);
    f->bob   = rndf(0, 6);
    f->shown = -1;
}

// ---------------------------------------------------------------------------
// The tank
// ---------------------------------------------------------------------------
static void coral(const t_Canvas *c, float x, float y, float a, float len, int deep)
{
    float dx = nsin(a), dy = -nsin(a + PI / 2);
    for (float s = 0; s < len; s += 0.5f)
        for (int w = 0; w < (deep > 2 ? 3 : 2); w++)
            dot(c, (int)(x + dx * s) + w, (int)(y + dy * s), w == 0 ? T_CORALL : T_CORAL);
    if (deep > 0)
    {
        coral(c, x + dx * len, y + dy * len, a - rndf(0.25f, 0.6f), len * 0.78f, deep - 1);
        coral(c, x + dx * len, y + dy * len, a + rndf(0.25f, 0.6f), len * 0.78f, deep - 1);
    }
}

static void rock(const t_Canvas *c, float cx, float cy, float rx, float ry)
{
    for (int y = (int)(cy - ry); y <= (int)(cy + ry); y++)
        for (int x = (int)(cx - rx); x <= (int)(cx + rx); x++)
        {
            float dx = ((float)x + 0.5f - cx) / rx, dy = ((float)y + 0.5f - cy) / ry, d = dx * dx + dy * dy;
            d += 0.12f * nsin((float)x * 0.7f + cy) * nsin((float)y * 0.9f);
            if (d <= 1)
                dot(c, x, y, (-dx * 0.5f - dy * 0.9f) * 40 + 30 > bayer[y & 7][x & 7] ? T_ROCKL : T_ROCKD);
        }
}

static void tower(const t_Canvas *c, int x0, int x1, int top, int foot)
{
    for (int y = top; y < foot; y++)
        for (int x = x0; x < x1; x++)
        {
            if (y < top + 4 && (x - x0) / 3 % 2)            // Its battlements.
                continue;
            int  r = (y - top) / 5;
            bool joint = (y - top) % 5 == 4 || ((x - x0 + (r & 1) * 4) % 8 == 7);
            bool shade = (x - x0) * 64 / (x1 - x0) > 40 + bayer[y & 7][x & 7] / 3;
            dot(c, x, y, joint || shade ? T_ROCKD : T_ROCKL);
        }
}

static void tankMake(void)
{
    t_Canvas c = { &tank[0][0], W, H };
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            // Lighter to the top, and where the light comes down in shafts.
            float s = nsin(((float)x + (float)y * 0.55f) * 0.052f) + nsin(((float)x + (float)y * 0.5f) * 0.023f + 1);
            float l = 3.7f - (float)y * 0.021f + (s > 0.7f ? (s - 0.7f) * 0.5f : 0);
            int   v = (int)(l * 64) + bayer[y & 7][x & 7];
            v = v < 64 ? 64 : v > 4 * 64 ? 4 * 64 : v;
            tank[y][x] = (uint8_t)(v / 64);
        }
    rock(&c, 150, 172, 17, 12);
    rock(&c, 134, 175, 11, 7);
    // The castle: a wall and its gate between two towers.
    tower(&c, 196, 226, 134, 178);
    tower(&c, 186, 202, 112, 178);
    tower(&c, 222, 236, 122, 178);
    oval(&c, 211.5f, 160, 6.5f, 8, T_BLACK);
    for (int y = 160; y < 178; y++)
        for (int x = 205; x < 218; x++)
            dot(&c, x, y, T_BLACK);
    for (int k = 0; k < 2; k++)
        for (int y = 0; y < 6; y++)
            for (int x = 0; x < 3; x++)
                dot(&c, (k ? 227 : 192) + x, (k ? 134 : 124) + y, T_BLACK);
    coral(&c, 82, 172, -0.1f, 10, 4);
    for (int x = 0; x < W; x++)                             // The sand, in low hills.
    {
        int top = (int)(170 + 3 * nsin((float)x * 0.045f) + 2 * nsin((float)x * 0.11f + 2));
        for (int y = top; y < H; y++)
        {
            int k = 42 - (y - top) * 3 + (int)(18 * nsin((float)x * 0.12f + (float)y * 0.6f));
            tank[y][x] = k > bayer[y & 7][x & 7] ? T_SANDL : T_SAND;
        }
    }
    for (int i = 0; i < 26; i++)                            // Pebbles.
    {
        int x = rnds(W), y = 180 + rnds(11);
        oval(&c, (float)x, (float)y, 2.2f, 1.3f, rnds(3) ? T_SANDD : T_ROCKL);
    }
    SHAPE(&c, T_CORAL, { 48, 179 }, { 50.5f, 183 }, { 55, 183.5f }, { 51.5f, 186 }, { 53, 190.5f }, { 48.5f, 188 }, { 44, 190.5f }, { 45.5f, 186 },
          { 42, 183.5f }, { 46.5f, 183 });                  // A starfish.
}

typedef struct { int16_t x, foot; uint8_t tall, wide, kind; } t_Weed;
static const t_Weed weeds[] = {
    {  12, 176, 78, 5, 0 }, {  20, 178, 60, 5, 0 }, {  28, 177, 88, 6, 0 }, {  37, 178, 50, 5, 0 },
    { 104, 176, 40, 4, 1 }, { 111, 177, 56, 4, 1 }, { 119, 177, 44, 4, 1 },
    { 170, 177, 66, 5, 0 }, { 177, 178, 48, 5, 0 }, { 243, 177, 74, 5, 0 }, { 250, 178, 52, 5, 0 },
};

static void weedsDraw(float t)
{
    memset(over[WEEDS_TOP], 0, (WEEDS_END - WEEDS_TOP) * W);
    for (unsigned i = 0; i < sizeof(weeds) / sizeof(weeds[0]); i++)
    {
        const t_Weed *w = &weeds[i];
        for (int s = 0; s < w->tall; s++)
        {
            float up = (float)s / w->tall;
            float x  = w->x + (nsin(t + (float)i * 0.9f - up * 2.6f) * 7 + nsin(t * 0.6f + (float)i) * 3) * up * up + nsin(up * 14 + (float)i) * 1.6f;
            float hw = w->wide * 0.5f * (1 - up * up * up);
            if (w->kind == 1)                               // Leaves on a stalk.
                hw = 0.6f + (float)(4 - s % 8 > 0 ? 4 - s % 8 : s % 8 - 4) * (1 - up * 0.6f);
            int y = w->foot - s, x0 = (int)(x - hw), x1 = (int)(x + hw + 0.5f);
            if (y < WEEDS_TOP || y >= WEEDS_END)
                continue;
            for (int k = x0; k <= x1; k++)
                if (k >= 0 && k < W)
                    over[y][k] = k > (x0 + x1) / 2 ? T_WEEDD : T_WEEDL;
        }
    }
}

// Lines y0 to y1 of the tank and the weeds as bytes: of each 8 dots the two commonest colours, a third is the nearer's;
// where water meets something, one of the water's and one of the other's, so that the edge between them stays.
static void tankBytes(int y0, int y1)
{
    for (int y = y0; y < y1; y++)
        for (int x = 0; x < W; x += 8)
        {
            uint8_t v[8], n[16] = { 0 }, water = 0;
            for (int i = 0; i < 8; i++)
            {
                uint8_t k = over[y][x + i] ? over[y][x + i] : tank[y][x + i];
                v[i] = more ? k : tmsTank[k];
                n[v[i]]++;
                water = (uint8_t)(water << 1 | (k <= T_W4));
            }
            int p = v[0], q = -1, a = AT(x, y);
            if (water != 0 && water != 0xFF)
            {
                p = -1;
                for (int i = 0; i < 8; i++)
                {
                    int *to = water >> (7 - i) & 1 ? &q : &p;
                    if (*to < 0 || n[v[i]] > n[*to])
                        *to = v[i];
                }
                bool turn = p < q;
                pat[a] = turn ? water : (uint8_t)~water;
                col[a] = (uint8_t)(turn ? q << 4 | p : p << 4 | q);
                continue;
            }
            for (int i = 1; i < 8; i++)
                if (n[v[i]] > n[p])
                    p = v[i];
            for (int i = 0; i < 8; i++)
                if (v[i] != p && (q < 0 || n[v[i]] > n[q]))
                    q = v[i];
            if (q < 0)
            {
                pat[a] = 0;
                col[a] = (uint8_t)p;
                continue;
            }
            if (p < q)
            {
                int t = p;
                p = q;
                q = t;
            }
            uint8_t b = 0;
            for (int i = 0; i < 8; i++)
                if (near16[v[i]][p] < near16[v[i]][q])
                    b |= (uint8_t)(0x80 >> i);
            pat[a] = b;
            col[a] = (uint8_t)(p << 4 | q);
        }
}

// ---------------------------------------------------------------------------
static void bubblesMake(void)                   // Three sizes: rings with a light spot. (Colour 6, white, or a TMS9918A's.)
{
    static uint8_t p[16 * 16];
    t_Canvas c = { p, 16, 16 };
    uint8_t  o[32];
    for (int s = 0; s < (more ? 2 : 3); s++)
    {
        float r = more ? 2.6f + (float)s * 1.4f : 1.6f + (float)s;
        memset(p, 0, sizeof(p));
        oval(&c, 8, 8, r, r, 2);
        oval(&c, 8, 8, r - 1, r - 1, 0);
        dot(&c, 7, 7, 6);
        if (more)
            oval(&c, 8, 8, r - 1, r - 1, 1), dot(&c, 7, 6, 6), dot(&c, 6, 7, 6);
        for (int plane = 0; plane < (more ? 3 : 1); plane++)
        {
            plane16(&c, 0, 0, more ? plane : 1, o);
            vdpPut((uint16_t)(SPRPATS + plane * 512 + (BUBBLE_SLOT + s) * 32), o, 32);
        }
    }
}

NAPP_MAIN
{
    svInit(api);
    const uint16_t *rgb = more ? rgbTank : rgbTms;
    for (int a = 0; a < 16; a++)
        for (int b = 0; b < 16; b++)
        {
            int dr = (rgb[a] >> 8) - (rgb[b] >> 8), dg = (rgb[a] >> 4 & 15) - (rgb[b] >> 4 & 15), db = (rgb[a] & 15) - (rgb[b] & 15);
            int d  = (3 * dr * dr + 4 * dg * dg + 2 * db * db) / 9;
            near16[a][b] = (uint8_t)(a == b ? 0 : d > 254 ? 255 : d + 1);
        }
    fishMake();
    tankMake();
    weedsDraw(0);
    tankBytes(0, H);
    svSend();
    if (more)
    {
        svPalette(0, rgbTank, 16);
        for (int k = 0; k < KINDS; k++)         // Sprite palettes 2-7: a kind each. The bubbles have
            svPalette(16 + k * 8, rgbFish[k], 8);   // the first: silver and white.
        vdpReg(29, 0x80);                       // The sprites' planes 512 bytes apart.
        vdpReg(30, 31);                         // As many on a line as there are.
        vdpReg(49, 0x03);                       // 8 colours a sprite.
    }
    bubblesMake();
    for (int i = 0; i < FISH; i++)
    {
        fishEnter(i, true);
        fish[i].beat  = rnds(BEATS);
        fishShow(&fish[i], i);
        fish[i].shown = fish[i].beat;
    }

    static uint8_t sat[33 * 4];
    int      n = 1, next = 0, left = 0;         // left: the bubbles still to come of a row of them.
    uint32_t frames = 0, sway = 0, blow = 60;
    float    bx = 0;
    while (!svWoken())
    {
        frames += (uint32_t)n;
        for (int i = 0; i < FISH; i++)
        {
            t_Fish *f = &fish[i];
            f->x    += (f->dir ? f->speed : -f->speed) * (float)n;
            f->bob  += 0.017f * (float)n;
            f->y     = f->home + 1.6f * nsin(f->bob);
            f->step += n;
            int wait = f->speed > 0.6f ? 4 : f->speed > 0.4f ? 6 : 8;
            if (f->step >= wait)
            {
                f->step = 0;
                f->beat = (f->beat + 1) % BEATS;
            }
            if (f->x < -34 - 60 || f->x > W + 62 || (f->dir ? f->x > W : f->x < -32))
                fishEnter(i, false);
        }
        // Bubbles: a few, one above the other, from somewhere in the sand (often the castle's gate); all as fast, so that
        // no two are on one line.
        if (frames >= blow)
        {
            if (left == 0)
            {
                left = 3 + rnds(4);
                bx   = rnds(3) == 0 ? 204 : (float)(8 + rnds(W - 32));
            }
            for (int i = 0; i < BUBBLES; i++)
                if (!bubble[i].on)
                {
                    bubble[i] = (t_Bubble){ bx, 166, rnds(more ? 2 : 3), true };
                    break;
                }
            blow = frames + (--left ? 32 + (uint32_t)rnds(14) : 200 + (uint32_t)rnds(240));
        }
        uint8_t *s = sat;
        for (int i = 0; i < FISH; i++)
        {
            const t_Fish *f = &fish[i];
            int     x = (int)(f->x + 128) - 128, y = (int)(f->y + 0.5f), slot = slotOf(i), rows = i == 0 ? 2 : 1;
            if (more)
                for (int q = 0; q < rows * 2; q++)
                    s = spriteAt(s, x + ((q & 1) ^ f->dir) * 16, y + (q >> 1) * 16, (uint8_t)((slot + q) * 4), (uint8_t)((2 + f->kind) * 2 | (f->dir ? 0x40 : 0)));
            else
            {
                for (int r = 0; r < rows; r++)
                    s = spriteAt(s, x + (f->dir ? 13 : 3), y + r * 16, (uint8_t)((slot + r) * 4), tmsFish[f->kind][1]);
                for (int q = 0; q < rows * 2; q++)
                    s = spriteAt(s, x + (q & 1) * 16, y + (q >> 1) * 16, (uint8_t)((slot + rows + q) * 4), tmsFish[f->kind][0]);
            }
        }
        for (int i = 0; i < BUBBLES; i++)
        {
            t_Bubble *b = &bubble[i];
            if (b->on)
            {
                b->y -= 0.55f * (float)n;
                if (b->y < -8)
                    b->on = false;
            }
            s = b->on ? spriteAt(s, (int)(b->x + 2.5f * nsin(b->y * 0.09f + (float)i)), (int)(b->y + 16) - 16, (uint8_t)((BUBBLE_SLOT + b->size) * 4), more ? 2 * 2 : 15)
                      : spriteAt(s, 0, H, 0, 0);
        }
        *s = 0xD0;
        sway += (uint32_t)n;
        bool weed = sway >= 4;
        if (weed)
        {
            sway = 0;
            weedsDraw((float)(frames % 100000) * 0.02f);
            tankBytes(WEEDS_TOP, WEEDS_END);
        }

        n = svSync(1);
        vdpPut(SPRITES, sat, (int)(s - sat) + 1);
        for (int k = 0; k < FISH; k++)          // One fish's next drawing a frame.
        {
            int i = (next + k) % FISH;
            if (fish[i].shown != fish[i].beat)
            {
                fishShow(&fish[i], i);
                fish[i].shown = fish[i].beat;
                next = i + 1;
                break;
            }
        }
        if (weed)
            svSend();
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Fish Tank");
}
