// draw.inl - drawing for the screensavers with a scene that moves (flytext, bounce, city, storm, worms, kaleido, spiro, tunnel,
// mountain, fire, clock, planets, ants, train), over scene.inl: shapes, what is behind them put back, and only the cells of
// 8 x 8 dots that were drawn on made into the VDP's bytes.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"
#include "savers/scene.inl"

#define CELLS       768
typedef struct { float x, y; } t_P;

static uint8_t back[H * W];                     // What is behind what moves.
static uint8_t cell[CELLS];                     // Bit 0: drawn on in this picture; 1: in the last one.
static uint8_t *drawTo = scene;                 // scene, or back.

static inline float ncos(float x) { return nsin(x + PI / 2); }
static inline float fabs1(float x) { return x < 0 ? -x : x; }
static inline float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static inline int   floori(float x) { int i = (int)x; return (float)i > x ? i - 1 : i; }

static inline void dot(int x, int y, int c)
{
    if ((unsigned)x < W && (unsigned)y < H)
    {
        drawTo[y * W + x] = (uint8_t)c;
        cell[(y >> 3) * 32 + (x >> 3)] |= 1;
    }
}

static inline void span(int x0, int x1, int y, int c)       // From x0 to before x1.
{
    if (x0 < 0)
        x0 = 0;
    if (x1 > W)
        x1 = W;
    if ((unsigned)y >= H || x0 >= x1)
        return;
    memset(&drawTo[y * W + x0], c, (size_t)(x1 - x0));
    for (int k = x0 >> 3; k <= (x1 - 1) >> 3; k++)
        cell[(y >> 3) * 32 + k] |= 1;
}

static inline void box(int x, int y, int w, int h, int c)
{
    for (int i = 0; i < h; i++)
        span(x, x + w, y + i, c);
}

static inline void disc(float cx, float cy, float r, int c)
{
    for (int y = floori(cy - r); y <= floori(cy + r); y++)
    {
        float d = (float)y + 0.5f - cy, q = r * r - d * d;
        if (q <= 0)
            continue;
        q = __builtin_sqrtf(q);
        span(floori(cx - q + 0.5f), floori(cx + q + 0.5f), y, c);
    }
}

// Corners all round, no dent in it. A dot is in it if its middle is, so two side by side leave no gap.
static inline void poly(const t_P *p, int n, int c)
{
    float top = p[0].y, low = p[0].y;
    for (int i = 1; i < n; i++)
    {
        top = p[i].y < top ? p[i].y : top;
        low = p[i].y > low ? p[i].y : low;
    }
    int y0 = floori(clampf(top, -1, H) + 0.5f), y1 = floori(clampf(low, -1, H) + 0.5f);
    for (int y = y0 < 0 ? 0 : y0; y < y1; y++)
    {
        float at = (float)y + 0.5f, l = 1e6f, r = -1e6f;
        for (int i = 0, j = n - 1; i < n; j = i++)
        {
            if ((p[i].y <= at) == (p[j].y <= at))
                continue;
            float x = p[i].x + (p[j].x - p[i].x) * (at - p[i].y) / (p[j].y - p[i].y);
            l = x < l ? x : l;
            r = x > r ? x : r;
        }
        if (l <= r)
            span(floori(clampf(l, -1, W + 1) + 0.5f), floori(clampf(r, -1, W + 1) + 0.5f), y, c);
    }
}

static inline void line(float x0, float y0, float x1, float y1, int w, int c)   // w: 1, or so many dots wide.
{
    float dx = x1 - x0, dy = y1 - y0, m = fabs1(dx) > fabs1(dy) ? fabs1(dx) : fabs1(dy);
    int   n = (int)clampf(m, 0, 1000) + 1;
    for (int i = 0; i <= n; i++)
    {
        int x = floori(x0 + dx * (float)i / (float)n + 0.5f) - w / 2, y = floori(y0 + dy * (float)i / (float)n + 0.5f) - w / 2;
        if (w == 1)
            dot(x, y, c);
        else
            box(x, y, w, w, c);
    }
}

// The menu's font, a letter 6 dots wide and 8 high, k times as big.
static inline void letters(int x, int y, const char *s, int k, int c)
{
    for (; *s; s++, x += 6 * k)
        for (int r = 0; r < 8; r++)
            for (int b = 0; b < 6; b++)
                if (napp->font[(uint8_t)*s * 8 + r] & (0x80 >> b))
                    box(x + b * k, y + r * k, k, k, c);
}

// A picture's start: what the last one drew on is put back.
static inline void drawBegin(void)
{
    for (int i = 0; i < CELLS; i++)
    {
        cell[i] = (uint8_t)(cell[i] << 1 & 2);
        if (cell[i])
            for (int y = 0; y < 8; y++)
                memcpy(&scene[((i >> 5) * 8 + y) * W + (i & 31) * 8], &back[((i >> 5) * 8 + y) * W + (i & 31) * 8], 8);
    }
}

static inline void drawEnd(void)                // Its bytes.
{
    for (int i = 0; i < CELLS; i++)
        if (cell[i])
            sceneBytes((i & 31) * 8, (i & 31) * 8 + 8, (i >> 5) * 8, (i >> 5) * 8 + 8, pat, col);
}

static inline void drawAll(void)                // All of back is new.
{
    memcpy(scene, back, sizeof(scene));
    memset(cell, 1, CELLS);
}

// Waits, sends the picture: how many frames it was. The first one: the colours, and the display on.
static inline int drawShow(int every, const uint16_t *rgb)
{
    int n = svSync(every);
    svSend();
    if (svFrames == 1)
    {
        if (more)
            svPalette(0, rgb, 16);
        svShow();
    }
    return n;
}

// Round the colours, h 0-1535, at v of 256 with s of 256 of white in it: 0RGB.
static inline uint16_t hue(int h, int v, int s)
{
    int k = (h >> 8) % 6, f = h & 255, r = 0, g = 0, b = 0;
    switch (k)
    {
        case 0:  r = 255;     g = f;       break;
        case 1:  r = 255 - f; g = 255;     break;
        case 2:  g = 255;     b = f;       break;
        case 3:  g = 255 - f; b = 255;     break;
        case 4:  r = f;       b = 255;     break;
        default: r = 255;     b = 255 - f; break;
    }
    r += (255 - r) * s >> 8;
    g += (255 - g) * s >> 8;
    b += (255 - b) * s >> 8;
    return (uint16_t)((r * v >> 12) << 8 | (g * v >> 12) << 4 | (b * v >> 12));
}

static inline uint16_t blend(uint16_t a, uint16_t b, int t)     // t of 256 of b.
{
    int o = 0;
    for (int s = 0; s < 12; s += 4)
        o |= (((a >> s & 15) * (256 - t) + (b >> s & 15) * t + 128) >> 8) << s;
    return (uint16_t)o;
}

// A text file of the user's beside the screensavers: its first line, at most max - 1 letters. False: none.
static inline bool userLine(const char *name, char *to, int max)
{
    char path[80];
    snprintf(path, sizeof(path), "nabu/screensavers/%s", name);
    int n = napp->sdRead(path, 0, to, (uint32_t)(max - 1));
    if (n <= 0)
        return false;
    for (int i = 0; i < n; i++)
        if ((uint8_t)to[i] < ' ')
            n = i;
    while (n > 0 && to[n - 1] == ' ')
        n--;
    to[n] = 0;
    return n > 0;
}
