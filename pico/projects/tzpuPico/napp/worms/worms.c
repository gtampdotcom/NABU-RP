// worms.c - long coloured worms that wriggle over the screen, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define WORMS       7
#define LONG        96                          // Points of a worm's body, 2 dots apart, at most.
enum { C_BG = 1, C_EYE = 14, C_PUPIL = 15 };

typedef struct { t_P body[LONG]; int len, at; float x, y, way, turn, wave, r; int c; } t_Worm;
static t_Worm worm[WORMS];

static void wormMove(t_Worm *w)
{
    w->wave += 0.16f;
    w->turn += rndf(-0.012f, 0.012f);
    w->turn  = clampf(w->turn, -0.05f, 0.05f);
    float to = w->way + w->turn + 0.085f * nsin(w->wave);
    // Near an edge: to the middle, the shorter way round.
    if (w->x < 26 || w->x > W - 26 || w->y < 26 || w->y > H - 26)
    {
        float cx = W / 2 - w->x, cy = H / 2 - w->y, side = ncos(w->way) * cy - nsin(w->way) * cx, on = ncos(w->way) * cx + nsin(w->way) * cy;
        if (on < 0 || fabs1(side) > on * 0.7f)
            to += side > 0 ? 0.13f : -0.13f;
        w->turn *= 0.9f;
    }
    w->way = to > PI ? to - 2 * PI : to < -PI ? to + 2 * PI : to;
    w->x += 2 * ncos(w->way);
    w->y += 2 * nsin(w->way);
    w->at++;
    w->body[w->at % LONG] = (t_P){ w->x, w->y };
}

static void wormDraw(const t_Worm *w)
{
    int have = w->at < w->len ? w->at : w->len;
    for (int i = have - 1; i >= 0; i--)         // From the tail. The rings stay where they were made: only its ends change.
    {
        int   k = w->at - i;
        float r = i > have - 14 ? w->r * (0.35f + 0.65f * (float)(have - 1 - i) / 13) : w->r;
        disc(w->body[k % LONG].x, w->body[k % LONG].y, r, w->c + (k % 9 < 3));
    }
    float cx = ncos(w->way), sy = nsin(w->way);
    disc(w->x + cx, w->y + sy, w->r + 1, w->c);
    for (int s = -1; s <= 1; s += 2)
    {
        float x = w->x + cx * 2 - sy * (float)s * 2.6f, y = w->y + sy * 2 + cx * (float)s * 2.6f;
        disc(x, y, 1.7f, C_EYE);
        dot(floori(x + cx * 0.8f), floori(y + sy * 0.8f), C_PUPIL);
    }
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x000, 0xF46, 0xB13, 0x4D5, 0x182, 0x5AF, 0x25C, 0xFC3, 0xC81, 0xC6F, 0x83B, 0x4EE, 0x199, 0xFFF, 0x000 };
    static const uint8_t  tms[16] = { 1, 1, 9, 6, 3, 12, 5, 4, 11, 10, 13, 6, 7, 5, 15, 1 };
    static const uint8_t  own[WORMS] = { 2, 4, 6, 8, 10, 12, 8 };
    sceneColours(rgb, tms);
    memset(back, C_BG, sizeof(back));
    drawAll();
    for (int i = 0; i < WORMS; i++)
    {
        t_Worm *w = &worm[i];
        *w = (t_Worm){ .len = 46 + rnds(LONG - 50), .x = rndf(40, W - 40), .y = rndf(40, H - 40), .way = rndf(-3, 3), .wave = rndf(0, 6), .r = rndf(3.2f, 5), .c = own[i] };
        for (int k = 0; k < 30; k++)
            wormMove(w);
    }
    int n = 2, rest = 0;
    while (!svWoken())
    {
        for (rest += n; rest >= 2; rest -= 2)
            for (int i = 0; i < WORMS; i++)
                wormMove(&worm[i]);
        drawBegin();
        for (int i = 0; i < WORMS; i++)
            wormDraw(&worm[i]);
        drawEnd();
        n = drawShow(2, rgb);
    }
    return svEnd("Worms");
}
