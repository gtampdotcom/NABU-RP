// ants.c - ants that dig a nest, seen from the side as in a glass box, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Each ant goes down to the end of a passage, takes a bit of soil from there, carries it up and drops it on the hill. When the
// nest is done they begin another one.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define NODES       560
#define TIPS        9
#define ANTS        14
#define GROUND      46
#define STEP        4
enum { C_SKY = 1, C_SOIL, C_SOIL2, C_STONE, C_HOLE, C_ANT, C_CRUMB, C_GRASS, C_HILL, C_CLOUD };
enum { A_DOWN, A_UP, A_OUT, A_BACK };

typedef struct { uint8_t x, y; int16_t up; } t_Node;
typedef struct { int16_t node; float way; bool on; } t_Tip;
typedef struct { int state, leg; float x, y, face; int16_t path[NODES / 2]; int len, at, tip, wait; float to; bool load; } t_Ant;
static t_Node  node[NODES];
static t_Tip   tip[TIPS];
static t_Ant   ant[ANTS];
static uint8_t hill[W];
static int     nodes, dead, roots;

static bool dug(int x, int y)
{
    return (unsigned)x < W && (unsigned)y < H && back[y * W + x] == C_HOLE;
}

static void both(void (*fn)(int, int, int), int x, int y, int r)    // Behind, and in the picture.
{
    drawTo = back;
    fn(x, y, r);
    drawTo = scene;
    fn(x, y, r);
}

static void hole(int x, int y, int r)
{
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++)
            if (i * i + j * j <= r * r + 1 && y + j >= GROUND - 1 && y + j < H - 2)
                dot(x + i, y + j, C_HOLE);
}

static void crumb(int x, int y, int r)
{
    (void)r;
    dot(x, y, C_HILL);
}

static int nodeNew(int x, int y, int up)
{
    if (nodes >= NODES)
        return -1;
    node[nodes] = (t_Node){ (uint8_t)x, (uint8_t)y, (int16_t)up };
    return nodes++;
}

static void nestMake(void)
{
    nodes = dead = 0;
    drawTo = back;
    for (int y = 0; y < H; y++)
        memset(&back[y * W], y < GROUND ? C_SKY : C_SOIL, W);
    for (int i = 0; i < 700; i++)               // Grains, and stones.
    {
        int x = rnds(W), y = GROUND + 3 + rnds(H - GROUND - 3);
        box(x, y, 1 + rnds(2), 1, C_SOIL2);
    }
    for (int i = 0; i < 16; i++)
    {
        float x = rndf(4, W - 4), y = rndf(GROUND + 20, H - 6), r = rndf(2, 5);
        disc(x, y, r, C_STONE);
        disc(x + 2, y + 1, r * 0.8f, C_STONE);
    }
    for (int i = 0; i < 3; i++)                 // Clouds.
    {
        float x = rndf(20, W - 20), y = rndf(8, 20);
        disc(x, y, 5, C_CLOUD);
        disc(x + 7, y - 2, 6, C_CLOUD);
        disc(x + 14, y + 1, 4, C_CLOUD);
        box((int)x - 3, (int)y + 2, 20, 3, C_CLOUD);
    }
    for (int x = 0; x < W; x += 2 + rnds(5))    // Grass.
        box(x, GROUND - 1 - rnds(4), 1, 5, C_GRASS);
    memset(hill, 0, sizeof(hill));
    memset(tip, 0, sizeof(tip));
    roots = 2 + rnds(2);
    for (int i = 0; i < roots; i++)
    {
        int x = W * (2 * i + 1) / (2 * roots) + rnds(30) - 15;
        nodeNew(x, GROUND, -1);
        hole(x, GROUND, 2);
        tip[i] = (t_Tip){ (int16_t)i, PI / 2 + rndf(-0.4f, 0.4f), true };
    }
    drawTo = scene;
}

static bool room(int x, int y, float way)       // Is there soil ahead, and nobody's passage near?
{
    if (x < 8 || x > W - 9 || y < GROUND + 9 || y > H - 9)
        return false;
    for (int d = 4; d <= 9; d++)
        for (int s = -4; s <= 4; s += 2)
        {
            float c = ncos(way), k = nsin(way);
            if (dug((int)((float)x + c * (float)(d - 4) - k * (float)s), (int)((float)y + k * (float)(d - 4) + c * (float)s)))
                return false;
        }
    return true;
}

static void tipNew(t_Tip *t)                    // A passage that begins at the side of another.
{
    t->on = false;
    for (int i = 0; i < 60; i++)
    {
        int   k = rnds(nodes);
        if (node[k].up < 0 || node[k].y < GROUND + 14)
            continue;
        const t_Node *u = &node[node[k].up];
        float dx = (float)(node[k].x - u->x), dy = (float)(node[k].y - u->y), s = rnds(2) ? 1 : -1, x = -dy * s, y = dx * s;
        float l = __builtin_sqrtf(x * x + y * y);
        if (l < 1)
            continue;
        x /= l;
        y /= l;
        float way = 0, best = -2;               // The angle whose direction that is.
        for (int q = 0; q < 24; q++)
        {
            float a = 2 * PI * (float)q / 24, v = ncos(a) * x + nsin(a) * y;
            if (v > best)
                best = v, way = a;
        }
        if (nsin(way) < -0.45f || !room(node[k].x + (int)(x * 9), node[k].y + (int)(y * 9), way))
            continue;
        *t = (t_Tip){ (int16_t)k, way, true };
        return;
    }
}

static bool dig(t_Tip *t)                       // One bit further. False: it is at its end.
{
    const t_Node *o = &node[t->node];
    for (int i = 0; i < 6; i++)
    {
        float way = t->way + rndf(-0.3f, 0.3f) * (float)(1 + i);
        if (nsin(way) < -0.3f)
            continue;
        int x = floori((float)o->x + STEP * ncos(way) + 0.5f), y = floori((float)o->y + STEP * nsin(way) + 0.5f);
        if (o->up >= 0 && !room(x + (int)(3 * ncos(way)), y + (int)(3 * nsin(way)), way))
            continue;
        int k = nodeNew(x, y, t->node);
        if (k < 0)
            return false;
        both(hole, x, y, 2);
        if (rnds(26) == 0 && y > GROUND + 24 && y < H - 14)         // A room.
        {
            for (int q = -4; q <= 4; q += 2)
                if (x + q > 10 && x + q < W - 10)
                    both(hole, x + q, y + (q & 2 ? 1 : 0), 4);
        }
        t->node = (int16_t)k;
        t->way  = way * 0.8f + (rnds(3) ? t->way : rndf(0, PI)) * 0.2f;
        return rnds(34) != 0;
    }
    return false;
}

static void drop(int x)                         // On the hill: where it is lowest about there.
{
    x = x < 2 ? 2 : x > W - 3 ? W - 3 : x;
    for (int i = 0; i < 40; i++)
    {
        int l = hill[x - 1], r = hill[x + 1], h = hill[x];
        if (x > 2 && l < h && (l <= r || x >= W - 3))
            x--;
        else if (x < W - 3 && r < h)
            x++;
        else
            break;
    }
    if (hill[x] > 22 || dug(x, GROUND))
        return;
    hill[x]++;
    both(crumb, x, GROUND - hill[x], 0);
}

static void antGo(t_Ant *a)                     // From the door down to a passage's end.
{
    int k = -1;
    for (int i = 0; i < 12 && k < 0; i++)
    {
        int q = rnds(TIPS);
        if (tip[q].on)
            k = q;
    }
    a->tip = k;
    int o = k >= 0 ? tip[k].node : rnds(nodes);
    a->len = 0;
    for (int i = o; i >= 0 && a->len < NODES / 2; i = node[i].up)
        a->path[a->len++] = (int16_t)i;
    a->at    = a->len - 1;
    a->state = A_BACK;
    a->to    = (float)node[a->path[a->at]].x;
    a->load  = false;
}

static bool walk(t_Ant *a, float x, float y, float v)
{
    float dx = x - a->x, dy = y - a->y, d = __builtin_sqrtf(dx * dx + dy * dy);
    if (d <= v)
    {
        a->x = x;
        a->y = y;
        return true;
    }
    a->x += dx / d * v;
    a->y += dy / d * v;
    a->face = fabs1(dx) > fabs1(dy) ? (dx > 0 ? 0 : 2) : dy > 0 ? 1 : 3;
    return false;
}

static void antMove(t_Ant *a, float v)
{
    a->leg++;
    switch (a->state)
    {
        case A_BACK:                            // Over the hill to the door,
        case A_OUT:                             // or from it with a crumb.
        {
            int x = (int)clampf(a->x, 0, W - 1);
            float y = (float)(GROUND - 2 - hill[x]);
            a->y = y;
            if (!walk(a, a->to, y, v))
                break;
            if (a->state == A_BACK)
                a->state = A_DOWN;
            else
            {
                if (a->load)
                    drop((int)a->x);
                antGo(a);
            }
            break;
        }
        case A_DOWN:
            if (!walk(a, node[a->path[a->at]].x, node[a->path[a->at]].y, v))
                break;
            if (a->at > 0)
                a->at--;
            else if (a->wait == 0)
                a->wait = 24 + rnds(30);
            else if (--a->wait == 0)
            {
                t_Tip *t = a->tip >= 0 ? &tip[a->tip] : NULL;
                if (t != NULL && t->on)
                {
                    a->load = true;
                    if (!dig(t))
                    {
                        dead++;
                        tipNew(t);
                    }
                    if (rnds(16) == 0)          // Another passage, if one is free.
                        for (int i = 0; i < TIPS; i++)
                            if (!tip[i].on)
                            {
                                tipNew(&tip[i]);
                                break;
                            }
                }
                a->state = A_UP;
            }
            break;
        default:
            if (!walk(a, node[a->path[a->at]].x, node[a->path[a->at]].y, v))
                break;
            if (a->at < a->len - 1)
                a->at++;
            else
            {
                a->state = A_OUT;
                a->to    = clampf(a->x + (rnds(2) ? 1 : -1) * rndf(7, 34), 4, W - 5);
            }
            break;
    }
}

static void antDraw(const t_Ant *a)
{
    int x = floori(a->x), y = floori(a->y), dx = a->face == 0 ? 1 : a->face == 2 ? -1 : 0, dy = a->face == 1 ? 1 : a->face == 3 ? -1 : 0, s = a->leg >> 1 & 1;
    box(x + dx * 2, y + dy * 2, 2, 2, C_ANT);   // Head, body, tail; legs.
    box(x, y, 2, 2, C_ANT);
    box(x - dx * 3, y - dy * 3, 2, 2, C_ANT);
    dot(x - dx, y - dy, C_ANT);
    dot(x + dy * 2 + (s ? dx : 0), y + dx * 2 + (s ? dy : 0), C_ANT);
    dot(x - dx * 2 + dy * 2 - (s ? dx : 0), y - dy * 2 + dx * 2 - (s ? dy : 0), C_ANT);
    if (a->load)
        box(x + dx * 4, y + dy * 4 - (dy == 0), 2, 2, C_CRUMB);
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x8CF, 0xB84, 0x963, 0x887, 0x310, 0xF53, 0xEB6, 0x4B3, 0xC95, 0xFFF, 0x000 };
    static const uint8_t  tms[16] = { 1, 7, 10, 6, 14, 1, 9, 11, 12, 11, 15, 1, 1, 1, 1, 1 };
    sceneColours(rgb, tms);
    nestMake();
    drawAll();
    for (int i = 0; i < ANTS; i++)
    {
        ant[i].x = rndf(4, W - 4);
        ant[i].y = GROUND - 2;
        antGo(&ant[i]);
    }
    int n = 2, hold = 0, wipe = W;
    while (!svWoken())
    {
        drawBegin();
        if (wipe < W)                           // The next nest's soil, from the left.
        {
            for (int y = 0; y < H; y++)
                memcpy(&scene[y * W + wipe], &back[y * W + wipe], 8);
            for (int r = 0; r < 24; r++)
                cell[r * 32 + wipe / 8] |= 1;
            wipe += 8;
        }
        else
        {
            for (int i = 0; i < ANTS; i++)
            {
                antMove(&ant[i], 0.55f * (float)n);
                antDraw(&ant[i]);
            }
            bool any = false;
            for (int i = 0; i < TIPS; i++)
                any |= tip[i].on;
            if (hold > 0)
            {
                if ((hold -= n) <= 0)
                {
                    nestMake();
                    for (int i = 0; i < ANTS; i++)
                    {
                        ant[i].y = GROUND - 2;
                        ant[i].wait = 0;
                        antGo(&ant[i]);
                    }
                    wipe = 0;
                }
            }
            else if (!any || nodes >= NODES)
            {
                hold = 900;
                napp->log("Ant Farm: the nest is done");
            }
        }
        drawEnd();
        n = drawShow(2, rgb);
    }
    return svEnd("Ant Farm");
}
