// cube.c - a puzzle cube of three by three by three that is mixed up and then put right, turn by turn, while it tumbles, for the
// NABU picoZ80 as a native program (.nap), a screensaver: put it in the menu's screensavers/ folder and choose it in the
// Settings. Any key or a joystick moved: back to the menu.
// It does not work the puzzle out: it remembers how it was mixed up and takes that back, a little slower. Now and then it shows
// off with a chequered pattern when it is done.
// The cube is three slabs side by side along the way that is turning, one of them turned: the far one is drawn first, and of
// each the sides that face the eye.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define MIX         22                          // Turns to mix it up.
#define EYE         9.0f                        // From the eye to its middle; a small cube is 1.
#define SCALE       280.0f
enum { C_BG = 1, C_BODY, C_FACE, C_DIM = C_FACE + 6, C_INNER = 15 };

typedef struct { int8_t at[3], way[3]; uint8_t c; } t_Sticker;     // Its small cube's place, -1 to 1, and the way it faces.
typedef struct { int8_t axis, layer, turn; } t_Turn;               // turn: 1 or -1 a quarter, 2 a half.
static t_Sticker sticker[54];
static t_Turn    done[MIX];
static float     view[3][3];                    // The cube's own ways on the screen: right, down, away.
static float     midX, midY;

static void cubeMake(void)
{
    int n = 0;
    for (int a = 0; a < 3; a++)
        for (int s = -1; s <= 1; s += 2)
            for (int i = -1; i <= 1; i++)
                for (int j = -1; j <= 1; j++)
                {
                    t_Sticker *k = &sticker[n++];
                    memset(k, 0, sizeof(*k));
                    k->at[a]           = (int8_t)s;
                    k->at[(a + 1) % 3] = (int8_t)i;
                    k->at[(a + 2) % 3] = (int8_t)j;
                    k->way[a]          = (int8_t)s;
                    k->c               = (uint8_t)(a * 2 + (s > 0));
                }
}

static void quarter(int8_t *v, int axis, int dir)
{
    int b = (axis + 1) % 3, c = (axis + 2) % 3;
    int8_t t = v[b];
    v[b] = (int8_t)(-dir * v[c]);
    v[c] = (int8_t)(dir * t);
}

static void turnDone(const t_Turn *t)
{
    int times = t->turn == 2 ? 2 : 1, dir = t->turn < 0 ? -1 : 1;
    for (int i = 0; i < 54; i++)
        if (sticker[i].at[t->axis] == t->layer)
            for (int k = 0; k < times; k++)
            {
                quarter(sticker[i].at, t->axis, dir);
                quarter(sticker[i].way, t->axis, dir);
            }
}

static void viewSet(float a, float b, float c)
{
    float ca = ncos(a), sa = nsin(a), cb = ncos(b), sb = nsin(b), cc = ncos(c), sc = nsin(c);
    float m[3][3] = { { ca, 0, sa }, { sa * sb, cb, -ca * sb }, { -sa * cb, sb, ca * cb } };
    for (int i = 0; i < 3; i++)
    {
        view[0][i] = m[0][i] * cc - m[1][i] * sc;
        view[1][i] = m[0][i] * sc + m[1][i] * cc;
        view[2][i] = m[2][i];
    }
}

// A point of the cube, its slab turned by (co, si) round axis, on the screen.
static t_P show(const float *p, int axis, float co, float si)
{
    float q[3];
    int   b = (axis + 1) % 3, c = (axis + 2) % 3;
    q[axis] = p[axis];
    q[b]    = p[b] * co - p[c] * si;
    q[c]    = p[b] * si + p[c] * co;
    float k = SCALE / (EYE + view[2][0] * q[0] + view[2][1] * q[1] + view[2][2] * q[2]);
    return (t_P){ midX + k * (view[0][0] * q[0] + view[0][1] * q[1] + view[0][2] * q[2]),
                  midY + k * (view[1][0] * q[0] + view[1][1] * q[1] + view[1][2] * q[2]) };
}

// A square or an oblong on the side that faces way f (0-2) at s, from (u0, v0) to (u1, v1) along the other two.
static void side(int f, float s, float u0, float v0, float u1, float v1, int axis, float co, float si, t_P *o)
{
    float p[4][3];
    int   u = (f + 1) % 3, v = (f + 2) % 3;
    for (int i = 0; i < 4; i++)
    {
        p[i][f] = s;
        p[i][u] = i == 1 || i == 2 ? u1 : u0;
        p[i][v] = i >= 2 ? v1 : v0;
        o[i] = show(p[i], axis, co, si);
    }
}

static void slab(int axis, int layer, float angle)
{
    float co = ncos(angle), si = nsin(angle);
    if (angle == 0)
        co = 1, si = 0;
    for (int f = 0; f < 3; f++)
        for (int s = -1; s <= 1; s += 2)
        {
            float lo[3] = { -1.5f, -1.5f, -1.5f }, hi[3] = { 1.5f, 1.5f, 1.5f };
            lo[axis] = (float)layer - 0.5f;
            hi[axis] = (float)layer + 0.5f;
            int   u = (f + 1) % 3, v = (f + 2) % 3;
            float at = s < 0 ? lo[f] : hi[f];
            t_P   p[4];
            side(f, at, lo[u], lo[v], hi[u], hi[v], axis, co, si, p);
            float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[1].y - p[0].y) * (p[2].x - p[0].x);
            if (area * (float)s >= 0)           // It faces away.
                continue;
            if (f == axis && layer * s != 1)    // Inside.
            {
                poly(p, 4, C_INNER);
                continue;
            }
            poly(p, 4, C_BODY);
            float way[3] = { 0, 0, 0 };         // How much light it gets, from above, the left and the eye.
            way[f] = (float)s;
            if (f != axis)
            {
                int b = (axis + 1) % 3, c = (axis + 2) % 3;
                float wb = way[b], wc = way[c];
                way[b] = wb * co - wc * si;
                way[c] = wb * si + wc * co;
            }
            float l = 0;
            for (int i = 0; i < 3; i++)
                l += way[i] * (-0.35f * view[0][i] - 0.62f * view[1][i] - 0.70f * view[2][i]);
            for (int i = 0; i < 54; i++)
            {
                const t_Sticker *k = &sticker[i];
                if (k->way[f] != s || k->at[axis] != layer)
                    continue;
                side(f, at, (float)k->at[u] - 0.41f, (float)k->at[v] - 0.41f, (float)k->at[u] + 0.41f, (float)k->at[v] + 0.41f, axis, co, si, p);
                poly(p, 4, (l > 0.42f ? C_FACE : C_DIM) + k->c);
            }
        }
}

static void cubeDraw(const t_Turn *t, float angle)
{
    int   axis = t->axis;
    float eye = -EYE * view[2][axis];           // Where the eye is along it.
    int   first = eye > 0 ? -1 : 1;             // The slab the farthest from it.
    if (eye < 0.5f && eye > -0.5f)                    // The eye is level with the middle one: that is the nearest.
    {
        slab(axis, -1, t->layer == -1 ? angle : 0);
        slab(axis, 1, t->layer == 1 ? angle : 0);
        slab(axis, 0, t->layer == 0 ? angle : 0);
        return;
    }
    for (int i = 0, k = first; i < 3; i++, k -= first)
        slab(axis, k, t->layer == k ? angle : 0);
}

NAPP_MAIN
{
    svInit(api);
    // Orange, red; white, yellow; green, blue: across from each other. Then the same in the shade.
    static const uint16_t rgb[16] = { 0x000, 0x000, 0x112, 0xF80, 0xE12, 0xFFF, 0xFE1, 0x0C4, 0x15F, 0xB50, 0x901, 0xAAB, 0xBA0, 0x082, 0x029, 0x334 };
    static const uint8_t  tms[16] = { 1, 1, 1, 13, 8, 15, 11, 3, 5, 13, 6, 14, 10, 2, 4, 1 };
    sceneColours(rgb, tms);
    cubeMake();
    memset(back, C_BG, sizeof(back));
    drawAll();
    enum { REST, MIXING, LOOK, SOLVING, SHOW, SHOWN, UNSHOW } state = REST;
    int    n = 2, wait = 120, k = 0;
    float  a = rndf(0, 6.28f), b = 0, t = rndf(0, 100), part = 0, quick = 1;
    t_Turn turn = { 0, 0, 0 };                  // turn.turn 0: none now.
    while (!svWoken())
    {
        // The next turn, or what comes after them.
        if (turn.turn == 0 && (wait -= n) <= 0)
        {
            part = 0;
            switch (state)
            {
                case REST:
                    state = MIXING;
                    k     = 0;
                    break;
                case MIXING:
                    if (k == MIX)
                    {
                        state = LOOK;
                        wait  = 110;
                        break;
                    }
                    do                          // Not the same slab again.
                        done[k] = (t_Turn){ (int8_t)rnds(3), (int8_t)(rnds(5) ? rnds(2) * 2 - 1 : 0), (int8_t)(rnds(5) == 0 ? 2 : rnds(2) * 2 - 1) };
                    while (k > 0 && done[k].axis == done[k - 1].axis);
                    turn = done[k++];
                    break;
                case LOOK:
                    state = SOLVING;
                    break;
                case SOLVING:
                    if (k == 0)
                    {
                        state = rnds(2) ? SHOW : REST;
                        wait  = state == SHOW ? 100 : 300;
                        break;
                    }
                    turn = done[--k];
                    if (turn.turn != 2)
                        turn.turn = (int8_t)-turn.turn;
                    wait = 9;
                    break;
                case SHOW:                      // The middle of each way half round: chequers. Once more: as it was.
                case UNSHOW:
                    if (k == 3)
                    {
                        wait  = 260;
                        k     = 0;
                        state = state == SHOW ? SHOWN : REST;
                        break;
                    }
                    turn = (t_Turn){ (int8_t)k++, 0, 2 };
                    wait = 6;
                    break;
                case SHOWN:
                    state = UNSHOW;
                    break;
            }
            quick = (state == MIXING ? 1 / 15.0f : 1 / 26.0f) / (turn.turn == 2 ? 1.6f : 1);
        }
        float angle = 0;
        if (turn.turn != 0)
        {
            part += quick * (float)n;
            if (part >= 1)
            {
                turnDone(&turn);
                turn.turn = 0;
            }
            else
                angle = part * part * (3 - 2 * part) * (PI / 2) * (float)turn.turn;
        }

        t += (float)n;
        if (t > 100000)
            t -= 100000;
        a += (0.0085f + 0.004f * nsin(t * 0.0021f)) * (float)n;
        if (a > 2 * PI)
            a -= 2 * PI;
        b = 0.56f * nsin(t * 0.0061f) + 0.12f;
        viewSet(a, b, 0.22f * nsin(t * 0.0043f));
        midX = 128 + 34 * nsin(t * 0.0037f);
        midY = 96 + 9 * nsin(t * 0.0089f);
        drawBegin();
        cubeDraw(&turn, angle);
        drawEnd();
        n = drawShow(2, rgb);
    }
    return svEnd("Puzzle Cube");
}
