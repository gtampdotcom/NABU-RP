// pipes.c - pipes that grow through space, for the NABU picoZ80 as a native program (.nap), a screensaver: put it in the
// menu's screensavers/ folder and choose it in the Settings. Three at a time find their way through a room of 13 x 10 x 9
// places, with round bends or a ball at each, until they are stuck; others follow until the room is full, then it starts
// again. Any key or a joystick moved: back to the menu.
//
// How they are drawn: a pipe is a ball moved along its middle. Each dot of the ball has its distance and how much light it
// gets, and is kept if nothing nearer is there, so what is behind stays behind. Only the 8 dots of a line that a ball
// touched are made into bytes again: the two of their colours that are the nearest, and dots of both for what is between.
// Graphics II on every VDP: five colours of pipe in three shades each, a TMS9918A's own or an F18A's colour registers.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"

#define NX          13                          // The room's places.
#define NY          10
#define NZ          9
#define AHEAD       3                           // Pipes that grow at a time,
#define PIPES       26                          // and in a room.
#define RADIUS      0.27f                       // A place is 1.
#define BALL        0.42f
#define SPEED       0.075f                      // Places a frame.
#define FAR         14.0f                       // From the eye to the room's front.
#define SCALE       275.0f

static uint8_t  tone[H][W];                     // How light: 0 nothing there, 64 a shade
static uint8_t  hue[H][W];
static uint16_t deep[H][W];
static uint8_t  dirty[H][W / 8];
static uint8_t  used[NZ][NY][NX];
static float    ca, sa, cb, sb;                 // The room's turn.

typedef struct
{
    bool    on, balls;
    uint8_t hue;
    int     x, y, z, dir;                       // The place it leaves, and which way (6: it has just begun)
    float   gone;                               // of the way to the next.
    int     left;                               // How many places it has still to go.
} t_Pipe;
static t_Pipe pipe[AHEAD];

static const int8_t way[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };

// The light's way, and the way half between it and the eye's, for the shine.
#define LX          -0.48f
#define LY          -0.62f
#define LZ          0.62f
#define HX          -0.27f
#define HY          -0.345f
#define HZ          0.90f

// A ball of radius r in the room.
static void ball(float x, float y, float z, float r, int h)
{
    x -= (NX - 1) / 2.0f;
    y -= (NY - 1) / 2.0f;
    z -= (NZ - 1) / 2.0f;
    float x1 = x * ca + z * sa, z1 = z * ca - x * sa;           // Round the upright, then a little down.
    float y1 = y * cb - z1 * sb, z2 = z1 * cb + y * sb;
    float d  = z2 + FAR + NZ / 2.0f, k = SCALE / d;
    float sx = W / 2 + x1 * k, sy = H / 2 + y1 * k, pr = r * k;
    int   x0 = (int)(sx - pr), x9 = (int)(sx + pr) + 1, y0 = (int)(sy - pr), y9 = (int)(sy + pr) + 1;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x9 > W - 1)
        x9 = W - 1;
    if (y9 > H - 1)
        y9 = H - 1;
    float in = 1 / pr;
    for (int py = y0; py <= y9; py++)
    {
        float ny = ((float)py + 0.5f - sy) * in;
        for (int px = x0; px <= x9; px++)
        {
            float nx = ((float)px + 0.5f - sx) * in, q = 1 - nx * nx - ny * ny;
            if (q <= 0)
                continue;
            float    nz = __builtin_sqrtf(q);
            uint16_t at = (uint16_t)((d - nz * r) * 2000);
            if (deep[py][px] <= at)
                continue;
            deep[py][px] = at;
            float l = nx * LX + ny * LY + nz * LZ, s = nx * HX + ny * HY + nz * HZ;
            l = 0.95f + (l > 0 ? l * 1.75f : 0);
            if (s > 0.93f)
                l += (s - 0.93f) * 12;
            l -= (z2 + 5) * 0.045f;             // Darker far away.
            l = l < 0.8f ? 0.8f : l > 3 ? 3 : l;
            tone[py][px] = (uint8_t)(l * 64);
            hue[py][px]  = (uint8_t)h;
            dirty[py][px >> 3] = 1;
        }
    }
}

// Which colour is hue h's shade s (1-3); 0 is black.
static uint8_t vdpColour(int h, int s)
{
    static const uint8_t tms[5][3] = { { 6, 8, 9 }, { 12, 2, 3 }, { 4, 5, 7 }, { 10, 11, 15 }, { 13, 14, 15 } };
    return more ? (uint8_t)(1 + h * 3 + s - 1) : tms[h][s - 1];
}

// 8 dots as a byte and two colours.
static void bytes(int bx, int y)
{
    const uint8_t *t = &tone[y][bx * 8], *h = &hue[y][bx * 8];
    int     cn = 1, a = AT(bx * 8, y);
    uint8_t ch[13], cs[13];                     // The colours it may have: hue and shade; the first black.
    ch[0] = cs[0] = 0;
    for (int i = 0, seen = 0; i < 8; i++)
        if (t[i] && !(seen >> h[i] & 1))
        {
            seen |= 1 << h[i];
            for (int s = 1; s <= 3 && cn < 13; s++, cn++)
            {
                ch[cn] = h[i];
                cs[cn] = (uint8_t)s;
            }
        }
    if (cn == 1)
    {
        pat[a] = 0;
        col[a] = more ? 0 : 1;
        return;
    }
    int cost[13][8];                            // A dot in a colour: how far off.
    for (int c = 0; c < cn; c++)
        for (int i = 0; i < 8; i++)
        {
            int d = t[i] - cs[c] * 64;
            d = d < 0 ? -d : d;
            cost[c][i] = t[i] == 0 ? (c ? 500 : 0) : c == 0 ? 60 + t[i] : ch[c] != h[i] ? 120 + d : d;
        }
    int best = 0x7FFFFFFF, p = 0, q = 0;
    for (int c = 0; c < cn; c++)
        for (int e = c + 1; e < cn; e++)
        {
            int sum = 0;
            bool mix = c && ch[c] == ch[e] && cs[e] - cs[c] == 1;
            for (int i = 0; i < 8 && sum < best; i++)
                if (mix && t[i] && h[i] == ch[c] && t[i] >= cs[c] * 64 && t[i] <= cs[e] * 64)
                    sum += 6;
                else
                    sum += cost[c][i] < cost[e][i] ? cost[c][i] : cost[e][i];
            if (sum < best)
            {
                best = sum;
                p    = c;
                q    = e;
            }
        }
    uint8_t bits = 0;
    bool    mix = p && ch[p] == ch[q] && cs[q] - cs[p] == 1;
    for (int i = 0; i < 8; i++)
    {
        bool two = cost[q][i] < cost[p][i];
        if (mix && t[i] && h[i] == ch[p])
            two = t[i] - cs[p] * 64 > bayer[y & 7][i];
        if (two)
            bits |= (uint8_t)(0x80 >> i);
    }
    pat[a] = bits;
    col[a] = (uint8_t)(vdpColour(ch[q], cs[q]) << 4 | (p ? vdpColour(ch[p], cs[p]) : more ? 0 : 1));
}

static bool freeAt(int x, int y, int z)
{
    return x >= 0 && y >= 0 && z >= 0 && x < NX && y < NY && z < NZ && !used[z][y][x];
}

// A new one somewhere; false: there is no room.
static bool begin(t_Pipe *p, int h)
{
    for (int tries = 0; tries < 200; tries++)
    {
        int x = rnds(NX), y = rnds(NY), z = rnds(NZ);
        if (!freeAt(x, y, z))
            continue;
        used[z][y][x] = 1;
        p->on    = true;
        p->balls = rnds(2);
        p->hue   = (uint8_t)h;
        p->x     = x;
        p->y     = y;
        p->z     = z;
        p->dir   = 6;
        p->gone  = 0;
        p->left  = 14 + rnds(30);
        ball((float)x, (float)y, (float)z, BALL, h);
        return true;
    }
    return false;
}

// Where to from its place: mostly on, else any way that is free. False: it is stuck.
static bool turn(t_Pipe *p)
{
    int to[6], n = 0, was = p->dir;
    for (int d = 0; d < 6; d++)
        if (freeAt(p->x + way[d][0], p->y + way[d][1], p->z + way[d][2]))
        {
            if (d == was && rnds(100) < 68)
            {
                to[0] = d;
                n     = 1;
                break;
            }
            to[n++] = d;
        }
    if (n == 0 || p->left-- <= 0)
    {
        ball((float)p->x, (float)p->y, (float)p->z, BALL, p->hue);      // Its end.
        p->on = false;
        return false;
    }
    p->dir = to[rnds(n)];
    if (was != 6 && p->dir != was && p->balls)
        ball((float)p->x, (float)p->y, (float)p->z, BALL, p->hue);
    used[p->z + way[p->dir][2]][p->y + way[p->dir][1]][p->x + way[p->dir][0]] = 1;
    return true;
}

static void grow(t_Pipe *p, float by)
{
    while (by > 0 && p->on)
    {
        if (p->gone == 0 && !turn(p))
            return;
        float step = by < 0.03f ? by : 0.03f;   // Half a dot or less at a time.
        p->gone += step;
        by      -= step;
        bool there = p->gone >= 1;
        float g = there ? 1 : p->gone;
        ball((float)p->x + g * way[p->dir][0], (float)p->y + g * way[p->dir][1], (float)p->z + g * way[p->dir][2], RADIUS, p->hue);
        if (there)
        {
            p->x   += way[p->dir][0];
            p->y   += way[p->dir][1];
            p->z   += way[p->dir][2];
            p->gone = 0;
        }
    }
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x600, 0xD22, 0xFA9, 0x040, 0x1A3, 0xAF9, 0x028, 0x25E, 0xAEF, 0x630, 0xE90, 0xFE8, 0x446, 0x99B, 0xFFF };
    if (more)
        svPalette(0, rgb, 16);
    static uint16_t order[768];
    for (int i = 0; i < 768; i++)
        order[i] = (uint16_t)i;
    for (int i = 767; i > 0; i--)
    {
        int      j = rnds(i + 1);
        uint16_t t = order[i];
        order[i] = order[j];
        order[j] = t;
    }
    int n = 1;
    for (;;)
    {
        memset(tone, 0, sizeof(tone));
        memset(deep, 0xFF, sizeof(deep));
        memset(used, 0, sizeof(used));
        float a = rndf(-0.5f, 0.5f), b = rndf(-0.32f, 0.32f);
        ca = nsin(a + PI / 2);
        sa = nsin(a);
        cb = nsin(b + PI / 2);
        sb = nsin(b);
        int made = 0, h = rnds(5), full = 0;
        memset(pipe, 0, sizeof(pipe));
        while (full < 180)                      // 3 s as it is when it is full,
        {
            if (svWoken())
                return svEnd("Pipes");
            bool any = false;
            for (int i = 0; i < AHEAD; i++)
            {
                if (!pipe[i].on && made < PIPES && begin(&pipe[i], h))
                {
                    made++;
                    h = (h + 1 + (rnds(4) == 0)) % 5;
                }
                grow(&pipe[i], SPEED * (float)n);
                any |= pipe[i].on;
            }
            if (!any && made >= PIPES)
                full += n;
            else if (!any)
                made = PIPES;                   // No room left.
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W / 8; x++)
                    if (dirty[y][x])
                    {
                        dirty[y][x] = 0;
                        bytes(x, y);
                    }
            n = svSync(1);
            svSend();
            if (svFrames == 1)
                svShow();
        }
        for (int i = 0; i < 768; )              // then away, a few characters a frame.
        {
            if (svWoken())
                return svEnd("Pipes");
            for (int k = 0; k < 12; k++, i++)
            {
                memset(&pat[order[i] * 8], 0, 8);
                memset(&col[order[i] * 8], more ? 0 : 0x11, 8);
            }
            n = svSync(1);
            svSend();
        }
    }
}
