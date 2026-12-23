// bounce.c - a sign that says NABU and goes from wall to wall, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// It has another colour after each wall. Now and then it meets a corner exactly: then it shows all of them.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define LW          96                          // The sign.
#define LH          48
enum { C_BG = 1, C_SIGN };

static uint8_t sign[LH][LW];

static void stroke(float x0, float y0, float x1, float y1, float r)
{
    float dx = x1 - x0, dy = y1 - y0, l = dx * dx + dy * dy;
    for (int y = 0; y < LH; y++)
        for (int x = 0; x < LW; x++)
        {
            float px = (float)x + 0.5f - x0, py = (float)y + 0.5f - y0, t = l > 0 ? clampf((px * dx + py * dy) / l, 0, 1) : 0;
            px -= dx * t;
            py -= dy * t;
            if (px * px + py * py < r * r)
                sign[y][x] = 1;
        }
}

static void arc(float cx, float cy, float rx, float ry, float from, float to, float r)
{
    for (int i = 0; i < 12; i++)
    {
        float a = from + (to - from) * (float)i / 12, b = from + (to - from) * (float)(i + 1) / 12;
        stroke(cx + rx * ncos(a), cy + ry * nsin(a), cx + rx * ncos(b), cy + ry * nsin(b), r);
    }
}

static void signMake(void)
{
    const float r = 2.7f, t = 13, b = 35;
    stroke(13, b, 13, t, r);                    // N
    stroke(13, t, 26, b, r);
    stroke(26, b, 26, t, r);
    stroke(33, b, 40, t, r);                    // A
    stroke(40, t, 47, b, r);
    stroke(36, 28.5f, 44, 28.5f, 2);
    stroke(54, t, 54, b, r);                    // B
    stroke(54, t, 60, t, r);
    stroke(54, 23.5f, 61, 23.5f, r);
    stroke(54, b, 61, b, r);
    arc(60, (t + 23.5f) / 2, 5, (23.5f - t) / 2, -PI / 2, PI / 2, r);
    arc(61, (b + 23.5f) / 2, 5.5f, (b - 23.5f) / 2, -PI / 2, PI / 2, r);
    stroke(72, t, 72, 28, r);                   // U
    stroke(84, t, 84, 28, r);
    arc(78, 28, 6, 7, PI, 0, r);
    for (int i = 0; i < 4; i++)                 // The frame, its corners round.
    {
        float x = i & 1 ? LW - 12.0f : 12, y = i & 2 ? LH - 12.0f : 12, a = i == 0 ? PI : i == 1 ? -PI / 2 : i == 2 ? PI / 2 : 0;
        arc(x, y, 10, 10, a, a + PI / 2, 1.5f);
    }
    stroke(12, 2, LW - 12, 2, 1.5f);
    stroke(12, LH - 2, LW - 12, LH - 2, 1.5f);
    stroke(2, 12, 2, LH - 12, 1.5f);
    stroke(LW - 2, 12, LW - 2, LH - 12, 1.5f);
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tone[] = { 7, 11, 9, 3, 13, 5, 15, 10, 8, 2 };
    uint8_t  tms[16];
    uint16_t rgb[16] = { 0 };
    int      k = rnds(sizeof(tone)), turn = rnds(1536), n = 2, party = 0, left = 0;
    memset(tms, 1, 16);
    tms[C_SIGN] = tone[k];
    rgb[C_SIGN] = hue(turn, 250, 70);
    sceneColours(rgb, tms);
    signMake();
    memset(back, C_BG, sizeof(back));
    drawAll();
    // Its way, from a corner it has been in: it comes back to one each lcm(W - LW, H - LH) dots.
    uint32_t way = 500 + (uint32_t)rnds(700);
    int      px = -1, py = -1;
    while (!svWoken())
    {
        way += (uint32_t)n;
        int  mx = (int)(way % (2 * (W - LW))), my = (int)(way % (2 * (H - LH)));
        int  x = mx < W - LW ? mx : 2 * (W - LW) - mx, y = my < H - LH ? my : 2 * (H - LH) - my;
        int  wx = (int)(way / (W - LW)), wy = (int)(way / (H - LH));
        if (px >= 0 && (wx != px || wy != py))  // A wall; both at once is a corner.
        {
            k = (k + 1 + rnds((int)sizeof(tone) - 1)) % (int)sizeof(tone);
            turn = (turn + 300 + rnds(900)) % 1536;
            if (wx != px && wy != py)
            {
                party = 150;
                napp->log("Bouncing Logo: a corner");
            }
        }
        px = wx;
        py = wy;
        if (party > 0)
        {
            party -= n;
            if ((left -= n) <= 0)
            {
                left = 10;
                k    = (k + 1) % (int)sizeof(tone);
                turn = (turn + 190) % 1536;
            }
        }
        tms[C_SIGN]      = tone[k];
        sceneMap[C_SIGN] = more ? C_SIGN : tone[k];
        rgb[C_SIGN]      = hue(turn, 250, 70);
        if (!more)
            sceneColours(rgb, tms);
        drawBegin();
        for (int r = 0; r < LH; r++)
            for (int c = 0; c < LW; c++)
                if (sign[r][c])
                    dot(x + c, y + r, C_SIGN);
        drawEnd();
        n = drawShow(2, rgb);
        if (more)
            svPalette(0, rgb, 16);
    }
    return svEnd("Bouncing Logo");
}
