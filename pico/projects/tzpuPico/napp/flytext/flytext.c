// flytext.c - thick letters that turn and fly about, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// They say NABU, or the first line of nabu/screensavers/flytext.txt (12 letters at most).
// The letters are the menu's font, each of its dots a block: the sides that are seen from the far ones to the near ones,
// then the fronts.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define COLS_MAX    72
#define THICK       2.6f
enum { C_BG = 1, C_FRONT, C_SIDE, C_TOP };

static char    text[13] = "NABU";
static uint8_t block[8][COLS_MAX + 2];          // With an empty one at each side.
static int     wide, high, first;
static t_P     at[2][9][COLS_MAX + 1];          // The blocks' corners, front and back.

static void blocks(void)
{
    int len = (int)strlen(text), top = 8, low = -1, left = COLS_MAX, right = -1;
    for (int pass = 0; pass < 2; pass++)        // Where its dots begin and end (the font's first column is empty), then they.
        for (int r = 0; r < 8; r++)
            for (int c = 0; c < len * 6; c++)
                if (napp->font[(uint8_t)text[c / 6] * 8 + r] & (0x80 >> c % 6))
                {
                    if (pass)
                        block[r][c - left + 1] = 1;
                    top   = r < top ? r : top;
                    low   = r > low ? r : low;
                    left  = c < left ? c : left;
                    right = c > right ? c : right;
                }
    if (low < 0)
        top = 0, low = 7, left = 0, right = len * 6 - 1;
    wide  = right - left + 1;
    first = top;
    high  = low - top + 1;
}

static void face(int k0, int r0, int c0, int k1, int r1, int c1, int k2, int r2, int c2, int k3, int r3, int c3, int c)
{
    t_P p[4] = { at[k0][r0][c0], at[k1][r1][c1], at[k2][r2][c2], at[k3][r3][c3] };
    poly(p, 4, c);
}

// The blocks' corners, turned: *cx and *cy, its middle, are moved to have all of it on the screen. Bit 0: it was at the left
// or the right, 1: at the top or the bottom.
static int corners(float *cx, float *cy, float a, float b, float g, float size)
{
    float l = 1e6f, r1 = -1e6f, t = 1e6f, b1 = -1e6f;
    float sa = nsin(a), ca = ncos(a), sb = nsin(b), cb = ncos(b), sg = nsin(g), cg = ncos(g);
    float far = size * (float)wide * 1.6f + 90;                     // How far away it is looked at from.
    for (int k = 0; k < 2; k++)
        for (int r = 0; r <= high; r++)
            for (int c = 0; c <= wide; c++)
            {
                float x = ((float)c - (float)wide / 2) * size, y = ((float)r - (float)high / 2) * size * 1.15f, z = (k ? THICK : -THICK) * size / 2;
                float x1 = x * ca + z * sa, z1 = z * ca - x * sa, y1 = y * cb - z1 * sb, z2 = z1 * cb + y * sb;
                float q  = far / (far + z2);
                t_P   p  = { (x1 * cg - y1 * sg) * q, (x1 * sg + y1 * cg) * q };
                l  = p.x < l ? p.x : l;
                r1 = p.x > r1 ? p.x : r1;
                t  = p.y < t ? p.y : t;
                b1 = p.y > b1 ? p.y : b1;
                at[k][r][c] = p;
            }
    float x = clampf(*cx, 2 - l, W - 2 - r1), y = clampf(*cy, 2 - t, H - 2 - b1);
    int   hit = (x != *cx) | (y != *cy) << 1;
    *cx = x;
    *cy = y;
    for (int k = 0; k < 2; k++)
        for (int r = 0; r <= high; r++)
            for (int c = 0; c <= wide; c++)
                at[k][r][c].x += x, at[k][r][c].y += y;
    return hit;
}

static void textDraw(float a, float b)
{
    float sa = nsin(a), ca = ncos(a), sb = nsin(b);
    // Which side of the slab is seen, by the way its corners go round.
    const t_P *o = &at[0][0][0], *u = &at[0][0][wide], *v = &at[0][high][0];
    bool front = (u->x - o->x) * (v->y - o->y) - (u->y - o->y) * (v->x - o->x) > 0;
    for (int i = 0; i < wide; i++)
    {
        int c = (-sa > 0) ? wide - 1 - i : i;                       // From the far ones.
        for (int j = 0; j < high; j++)
        {
            int r = (ca * sb > 0) ? high - 1 - j : j;
            if (!block[first + r][c + 1])
                continue;
            for (int s = 0; s < 4; s++)
            {
                int dr = s == 2 ? -1 : s == 3, dc = s == 0 ? -1 : s == 1;
                if (first + r + dr >= 0 && first + r + dr < 8 && r + dr >= 0 && r + dr < high && block[first + r + dr][c + 1 + dc])
                    continue;
                int cc = c + (s == 1), rr = r + (s == 3);
                t_P p0, p1, p2, p3;                                 // The side's corners: seen if they go round to the right.
                if (s < 2)
                    p0 = at[0][r][cc], p1 = at[1][r][cc], p2 = at[1][r + 1][cc], p3 = at[0][r + 1][cc];
                else
                    p0 = at[0][rr][c + 1], p1 = at[1][rr][c + 1], p2 = at[1][rr][c], p3 = at[0][rr][c];
                float turn = (p1.x - p0.x) * (p3.y - p0.y) - (p1.y - p0.y) * (p3.x - p0.x);
                if (s == 0 || s == 3)
                    turn = -turn;
                if (s >= 2)
                    turn = -turn;
                if (turn <= 0)
                    continue;
                t_P p[4] = { p0, p1, p2, p3 };
                poly(p, 4, s < 2 ? C_SIDE : C_TOP);
            }
        }
    }
    int k = front ? 0 : 1;
    for (int r = 0; r < high; r++)
        for (int c = 0; c < wide; c++)
            if (block[first + r][c + 1])
            {
                int e = c;
                while (e < wide && block[first + r][e + 1])
                    e++;
                face(k, r, c, k, r, e, k, r + 1, e, k, r + 1, c, C_FRONT);
                c = e;
            }
}

static void colours(uint16_t *rgb, int turn)
{
    memset(rgb, 0, 32);
    rgb[C_FRONT] = hue(turn, 250, 60);
    rgb[C_SIDE]  = hue((turn + 60) % 1536, 120, 10);
    rgb[C_TOP]   = hue((turn + 60) % 1536, 180, 30);
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t sets[][3] = { { 7, 4, 5 }, { 11, 6, 10 }, { 3, 12, 2 }, { 9, 6, 8 }, { 15, 5, 7 }, { 11, 12, 3 }, { 15, 13, 9 } };
    uint8_t  tms[16];
    uint16_t rgb[16];
    int      set = rnds(sizeof(sets) / 3), turn = rnds(1536), n = 2, spin = 500 + rnds(400);
    memset(tms, 1, 16);
    memcpy(&tms[C_FRONT], sets[set], 3);
    colours(rgb, turn);
    sceneColours(rgb, tms);
    (void)userLine("flytext.txt", text, sizeof(text));
    blocks();
    memset(back, C_BG, sizeof(back));
    drawAll();
    float size = 176.0f / (float)(wide < 23 ? 23 : wide), x = rndf(100, 156), y = rndf(80, 110), dx = 0.42f, dy = 0.31f;
    float ta = rndf(0, 6), tb = rndf(0, 6), tg = rndf(0, 6), extra = 0;
    while (!svWoken())
    {
        ta += 0.013f * (float)n;
        tb += 0.0091f * (float)n;
        tg += 0.0067f * (float)n;
        spin -= n;
        if (spin < 0)                           // Now and then it goes all the way round.
        {
            extra += 0.045f * (float)n;
            if (extra >= 2 * PI)
            {
                extra = 0;
                spin  = 600 + rnds(700);
            }
        }
        x += dx * (float)n;
        y += dy * (float)n;
        float a = 0.95f * nsin(ta) + extra, b = 0.5f * nsin(tb);
        int   edge = corners(&x, &y, a, b, 0.22f * nsin(tg), size);
        bool  hit = false;
        if ((edge & 1) && (x > W / 2) == (dx > 0))
            dx = -dx, hit = true;
        if ((edge & 2) && (y > H / 2) == (dy > 0))
            dy = -dy, hit = true;
        if (hit && !more)
        {
            set = (set + 1) % (int)(sizeof(sets) / 3);
            memcpy(&tms[C_FRONT], sets[set], 3);
            sceneColours(rgb, tms);
        }
        drawBegin();
        textDraw(a, b);
        drawEnd();
        n = drawShow(2, rgb);
        if (more)
        {
            turn = (turn + n) % 1536;
            colours(rgb, turn);
            svPalette(0, rgb, 16);
        }
    }
    return svEnd("Flying Text");
}
