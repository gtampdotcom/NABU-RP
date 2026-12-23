// solids.c - solids of lines that turn, float about and become one another, for the NABU picoZ80 as a native program (.nap),
// a screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back
// to the menu.
// Graphics I with a square of 128 x 128 dots of its own characters, in two sets: the next picture is drawn in the one that
// is not shown, and the screen changes to it in the blank, so nothing flickers. The names move the square by 8 dots, the
// drawing in it by the rest. A TMS9918A: one plane, a new colour that runs down a solid as it changes. An F18A or a
// PICO9918: two planes, what is further away darker, and a rainbow down it.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"

#define EDGES       30                          // All have as many: some of the simpler solids' are there twice or more.
#define KINDS       10
#define RADIUS      55
#define HOLD        330                         // Frames a solid stays,
#define MORPH       100                         // and those it takes to become the next.
#define SET         0x1000                      // The two sets' patterns: 0000h and 1000h, each two planes of 2K;
#define NAMES2      0x2000                      // their names, 2000h and 2400h,
#define COLS2       0x2800                      // and the colours of both.

typedef struct { float x, y, z; } t_V;
typedef struct { t_V a, b; } t_Edge;
static t_Edge  from[EDGES], to[EDGES];
static uint8_t plane[2][2048];
static uint8_t names[768], sent[2][768];

static float apart(t_V a, t_V b)                // Squared.
{
    float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

// The edges of n corners: each two as near one another as the nearest two are.
static int nearest(const t_V *v, int n, t_Edge *e, int have)
{
    float least = 1e9f;
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (apart(v[i], v[j]) < least)
                least = apart(v[i], v[j]);
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (apart(v[i], v[j]) < least * 1.05f && have < EDGES)
                e[have++] = (t_Edge){ v[i], v[j] };
    return have;
}

// n corners round the axis at height y, every second one at r2.
static void ring(t_V *v, int n, float r, float r2, float y)
{
    for (int i = 0; i < n; i++)
    {
        float a = 2 * PI * (float)i / (float)n, k = i & 1 ? r2 : r;
        v[i] = (t_V){ k * nsin(a), y, k * nsin(a + PI / 2) };
    }
}

static int joined(const t_V *a, const t_V *b, int n, t_Edge *e, int have)   // Two rings: each round, and from one to the other.
{
    for (int i = 0; i < n; i++)
    {
        e[have++] = (t_Edge){ a[i], a[(i + 1) % n] };
        e[have++] = (t_Edge){ b[i], b[(i + 1) % n] };
        e[have++] = (t_Edge){ a[i], b[i] };
    }
    return have;
}

static int solid(int kind, t_Edge *e)
{
    static const float g = 1.6180340f;
    t_V v[20], w[10];
    int n = 0, have = 0;
    switch (kind)
    {
        case 0:                                 // Tetrahedron.
        case 8:                                 // Two of them, one in the other.
            for (int i = 0; i < 8; i++)
                if (((i ^ i >> 1 ^ i >> 2) & 1) == 0)
                    v[n++] = (t_V){ i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1 };
            have = nearest(v, 4, e, 0);
            for (int i = 0; i < 4; i++)
                v[i] = (t_V){ -v[i].x, -v[i].y, -v[i].z };
            if (kind == 8)
                have = nearest(v, 4, e, have);
            break;
        case 1:                                 // Cube.
            for (int i = 0; i < 8; i++)
                v[n++] = (t_V){ i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1 };
            have = nearest(v, n, e, 0);
            break;
        case 2:                                 // Octahedron.
            for (int i = 0; i < 6; i++)
            {
                float s = i & 1 ? 1 : -1;
                v[n++] = (t_V){ i / 2 == 0 ? s : 0, i / 2 == 1 ? s : 0, i / 2 == 2 ? s : 0 };
            }
            have = nearest(v, n, e, 0);
            break;
        case 3:                                 // Icosahedron,
        case 4:                                 // dodecahedron,
        case 5:                                 // cuboctahedron.
            for (int i = 0; i < 12; i++)
            {
                float s = i & 1 ? 1 : -1, t = i & 2 ? 1 : -1, p = kind == 4 ? s / g : s, q = kind == 5 ? t : t * g;
                int   k = i / 4;
                v[n++] = k == 0 ? (t_V){ 0, p, q } : k == 1 ? (t_V){ p, q, 0 } : (t_V){ q, 0, p };
            }
            if (kind == 4)
                for (int i = 0; i < 8; i++)
                    v[n++] = (t_V){ i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1 };
            have = nearest(v, n, e, 0);
            break;
        case 6:                                 // A star with sides.
            ring(v, 10, 1, 0.42f, -0.28f);
            ring(w, 10, 1, 0.42f, 0.28f);
            have = joined(v, w, 10, e, 0);
            break;
        case 7:                                 // A prism of six sides.
            ring(v, 6, 0.7f, 0.7f, -0.75f);
            ring(w, 6, 0.7f, 0.7f, 0.75f);
            have = joined(v, w, 6, e, 0);
            break;
        default:                                // A cut gem.
            ring(v, 6, 0.55f, 0.55f, -0.62f);
            ring(w, 6, 1, 1, -0.22f);
            have = joined(v, w, 6, e, 0);
            for (int i = 0; i < 6; i++)
                e[have++] = (t_Edge){ w[i], { 0, 0.95f, 0 } };
            break;
    }
    float most = 0;                             // As big as the others.
    for (int i = 0; i < have; i++)
    {
        float a = apart(e[i].a, (t_V){ 0, 0, 0 }), b = apart(e[i].b, (t_V){ 0, 0, 0 });
        most = a > most ? a : most;
        most = b > most ? b : most;
    }
    float k = 1 / __builtin_sqrtf(most);
    for (int i = 0; i < have; i++)
        e[i] = (t_Edge){ { e[i].a.x * k, e[i].a.y * k, e[i].a.z * k }, { e[i].b.x * k, e[i].b.y * k, e[i].b.z * k } };
    return have;
}

static float way(const t_Edge *s, const t_Edge *t, bool *turned)    // How far an edge has to go to be the other.
{
    float a = apart(s->a, t->a) + apart(s->b, t->b), b = apart(s->a, t->b) + apart(s->b, t->a);
    *turned = b < a;
    return b < a ? b : a;
}

// to[]: the next solid's edges, each for the one of from[] that is near it, all of them at least once.
static void become(int kind)
{
    t_Edge e[EDGES];
    bool   used[EDGES] = { false }, turned;
    int    n = solid(kind, e);
    for (int k = 0; k < EDGES; k++)
    {
        int   s = -1, t = k;
        float best = 1e9f;
        if (k < n)
        {
            for (int i = 0; i < EDGES; i++)
                if (!used[i] && way(&from[i], &e[t], &turned) < best)
                {
                    best = way(&from[i], &e[t], &turned);
                    s = i;
                }
        }
        else
        {
            for (s = 0; used[s]; s++)
                ;
            for (int i = 0; i < n; i++)
                if (way(&from[s], &e[i], &turned) < best)
                {
                    best = way(&from[s], &e[i], &turned);
                    t = i;
                }
        }
        used[s] = true;
        way(&from[s], &e[t], &turned);
        to[s] = turned ? (t_Edge){ e[t].b, e[t].a } : e[t];
    }
}

static inline void put(int x, int y, int level)
{
    if ((unsigned)x > 127 || (unsigned)y > 127)
        return;
    int     a = ((y >> 3) << 7) + ((x >> 3) << 3) + (y & 7);
    uint8_t b = (uint8_t)(0x80 >> (x & 7));
    if (!more)
    {
        plane[0][a] |= b;
        return;
    }
    int was = ((plane[0][a] & b) ? 1 : 0) | ((plane[1][a] & b) ? 2 : 0);
    if (level <= was)                           // What is nearer is brighter, and in front.
        return;
    plane[0][a] = (uint8_t)(level & 1 ? plane[0][a] | b : plane[0][a] & ~b);
    plane[1][a] = (uint8_t)(level & 2 ? plane[1][a] | b : plane[1][a] & ~b);
}

static void line(float x0, float y0, float z0, float x1, float y1, float z1)
{
    float dx = x1 - x0, dy = y1 - y0, ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int   n  = (int)(ax > ay ? ax : ay) + 1;
    float k  = 1 / (float)n;
    for (int i = 0; i <= n; i++)
    {
        float t = (float)i * k, z = z0 + (z1 - z0) * t;
        int   x = (int)(x0 + dx * t + 0.5f), y = (int)(y0 + dy * t + 0.5f), level = z < -0.3f ? 1 : z < 0.3f ? 2 : 3;
        put(x, y, level);
        if (z > 0.3f)                           // Two dots wide where it is near.
        {
            if (ax > ay)
                put(x, y + 1, level);
            else
                put(x + 1, y, level);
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
    r = 60 + r * 195 / 255;
    g = 60 + g * 195 / 255;
    b = 60 + b * 195 / 255;
    return (uint16_t)((r * v >> 12) << 8 | (g * v >> 12) << 4 | (b * v >> 12));
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t ringTms[] = { 7, 3, 11, 9, 13, 5, 15, 10, 2, 8 };
    static uint8_t cols[32];
    for (int s = 0; s < 2; s++)
    {
        vdpFill((uint16_t)(s * SET), 0, 4096);
        vdpFill((uint16_t)(NAMES2 + s * 0x400), 0, 768);
    }
    int tone = rnds(sizeof(ringTms));
    memset(cols, ringTms[tone] << 4 | 1, sizeof(cols));
    if (more)
    {
        vdpAt(COLS2);                           // A character's colours: four for each of the square's rows.
        for (int i = 0; i < 256; i++)
            api->out(VDP_DATA, (uint8_t)(i >> 4));
        vdpReg(29, 0);                          // The planes 2K apart.
        vdpReg(49, 0x20);                       // Tiles of 4 colours.
    }
    else
        vdpPut(COLS2, cols, 32);
    vdpReg(0, 0);
    vdpReg(3, COLS2 / 64);

    int kind = rnds(KINDS);
    int have = solid(kind, from);
    for (int i = have; i < EDGES; i++)
        from[i] = from[i % have];
    memcpy(to, from, sizeof(to));
    float ta = rndf(0, 6), tb = rndf(0, 6), tc = rndf(0, 6), px = (float)rnds(136), py = (float)rnds(72);
    float dx = rnd() & 256 ? 0.5f : -0.5f, dy = rnd() & 256 ? 0.5f : -0.5f;
    int   n = 2, set = 0, at = 0, turn = rnds(1536), painted = 32;
    while (!svWoken())
    {
        at += n;
        if (at >= HOLD + MORPH)
        {
            memcpy(from, to, sizeof(from));
            at = 0;
        }
        else if (at >= HOLD && at - n < HOLD)
        {
            int next = rnds(KINDS - 1);
            kind = next >= kind ? next + 1 : next;
            become(kind);
            tone = (tone + 1) % (int)sizeof(ringTms);
            painted = 0;
        }
        float m = at < HOLD ? 0 : (float)(at - HOLD) / MORPH;
        m = m * m * (3 - 2 * m);
        ta += 0.011f * (float)n;
        tb += 0.017f * (float)n;
        tc += 0.0053f * (float)n;
        px += dx * (float)n;
        py += dy * (float)n;
        if (px < 0 || px > 135)
        {
            px = px < 0 ? 0 : 135;
            dx = -dx;
        }
        if (py < 0 || py > 71)
        {
            py = py < 0 ? 0 : 71;
            dy = -dy;
        }
        int   ix = (int)px, iy = (int)py;
        float cx = (float)(60 + (ix & 7)), cy = (float)(60 + (iy & 7));
        float sa = nsin(ta), ca = nsin(ta + PI / 2), sb = nsin(tb), cb = nsin(tb + PI / 2), sc = nsin(tc), cc = nsin(tc + PI / 2);
        memset(plane, 0, sizeof(plane));
        for (int i = 0; i < EDGES; i++)
        {
            float q[2][3];
            for (int k = 0; k < 2; k++)
            {
                const t_V *u = k ? &from[i].b : &from[i].a, *v = k ? &to[i].b : &to[i].a;
                float x = u->x + (v->x - u->x) * m, y = u->y + (v->y - u->y) * m, z = u->z + (v->z - u->z) * m;
                float y1 = y * ca - z * sa, z1 = y * sa + z * ca, x2 = x * cb + z1 * sb, z2 = z1 * cb - x * sb;
                float x3 = x2 * cc - y1 * sc, y3 = x2 * sc + y1 * cc, p = RADIUS * 4 / (4 - z2);
                q[k][0] = cx + x3 * p;
                q[k][1] = cy + y3 * p;
                q[k][2] = z2;
            }
            line(q[0][0], q[0][1], q[0][2], q[1][0], q[1][1], q[1][2]);
        }
        set ^= 1;
        memset(names, 0, sizeof(names));        // Character 0, the square's corner, is always empty.
        for (int r = 0; r < 16; r++)
            for (int c = 0; c < 16; c++)
                names[((iy >> 3) + r) * 32 + (ix >> 3) + c] = (uint8_t)(r * 16 + c);
        vdpPut((uint16_t)(set * SET), plane[0], 2048);
        if (more)
            vdpPut((uint16_t)(set * SET + 0x800), plane[1], 2048);
        vdpSend((uint16_t)(NAMES2 + set * 0x400), names, sent[set], 0, 768);

        n = svSync(2);
        vdpReg(4, (uint8_t)(set * SET / 0x800));
        vdpReg(2, (uint8_t)(NAMES2 / 0x400 + set));
        if (more)
        {
            uint16_t rgb[64];
            turn = (turn + n) % 1536;
            for (int r = 0; r < 16; r++)
            {
                int h = (turn + r * 36) % 1536;
                rgb[r * 4]     = 0;
                rgb[r * 4 + 1] = hue(h, 90);
                rgb[r * 4 + 2] = hue(h, 165);
                rgb[r * 4 + 3] = hue(h, 256);
            }
            svPalette(0, rgb, 64);
        }
        else if (painted < 32)                  // The new colour, a row further.
        {
            vdpFill((uint16_t)(COLS2 + painted), (uint8_t)(ringTms[tone] << 4 | 1), 2);
            painted += 2;
        }
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Wireframe Solids");
}
