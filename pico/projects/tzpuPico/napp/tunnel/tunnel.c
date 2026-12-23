// tunnel.c - a flight down a tube that bends and twists, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// The tube's wall is drawn in squares of one colour, so that only their edges change from a picture to the next.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define RINGS       18
#define SIDES       12
enum { C_END = 1, C_A, C_B = C_A + 5 };         // Two colours, five of each from the near end to the far one.

static float bendX(float s) { return 5.2f * nsin(s * 0.083f) + 2.6f * nsin(s * 0.19f + 1); }
static float bendY(float s) { return 3.6f * nsin(s * 0.071f + 2) + 2.2f * nsin(s * 0.17f); }

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tms[4][10] = { { 7, 7, 5, 4, 4, 4, 4, 4, 1, 1 }, { 11, 11, 10, 6, 6, 8, 8, 6, 1, 1 }, { 3, 3, 2, 12, 12, 12, 12, 12, 1, 1 }, { 15, 9, 13, 13, 6, 13, 13, 6, 1, 1 } };
    uint8_t  map[16];
    uint16_t rgb[16];
    memset(map, 1, sizeof(map));
    memset(rgb, 0, sizeof(rgb));
    int   scheme = rnds(4), turn = rnds(1536), n = 3;
    float s = rndf(0, 300), twist = 0;
    memcpy(&map[C_A], tms[scheme], 10);
    sceneColours(rgb, map);
    memset(back, C_END, sizeof(back));
    drawAll();
    uint32_t changeAt = 1500;
    uint32_t frames = 0;
    while (!svWoken())
    {
        frames += (uint32_t)n;
        s      += 0.052f * (float)n;
        twist  += (0.006f + 0.010f * nsin((float)(frames % 36000) * 0.0035f)) * (float)n;
        if (s > 12000)
            s -= 12000;
        if (!more && frames > changeAt)
        {
            changeAt = frames + 1500;
            scheme   = (scheme + 1) % 4;
            memcpy(&map[C_A], tms[scheme], 10);
            sceneColours(rgb, map);
            memset(cell, 1, CELLS);
        }
        t_P   p[RINGS][SIDES];
        int   whole = (int)s;
        float part = s - (float)whole, x0 = bendX(s), y0 = bendY(s), dx = (bendX(s + 0.5f) - x0) * 2, dy = (bendY(s + 0.5f) - y0) * 2;
        for (int i = 0; i < RINGS; i++)
        {
            float z = (float)i - part + 0.12f;  // The first may be behind us: close is enough.
            if (z < 0.3f)
                z = 0.3f;
            float at = (float)(whole + i), k = 88 / z, cx = 128 + (bendX(at) - x0 - dx * z) * k * 0.55f, cy = 96 + (bendY(at) - y0 - dy * z) * k * 0.55f;
            for (int j = 0; j < SIDES; j++)
            {
                float a = twist + z * 0.09f + 2 * PI * (float)j / SIDES;
                p[i][j] = (t_P){ cx + k * 1.25f * ncos(a), cy + k * 1.25f * nsin(a) };
            }
        }
        for (int i = RINGS - 1; i-- > 0;)       // From the far end.
        {
            int shade = i < 2 ? 0 : i < 4 ? 1 : i < 7 ? 2 : i < 11 ? 3 : 4;
            for (int j = 0; j < SIDES; j++)
            {
                int q = (j + 1) % SIDES;
                t_P f[4] = { p[i][j], p[i][q], p[i + 1][q], p[i + 1][j] };
                poly(f, 4, ((whole + i + j) & 1 ? C_B : C_A) + shade);
            }
            if (i == RINGS - 2)
                poly(p[i + 1], SIDES, C_END);
        }
        for (int i = 0; i < CELLS; i++)
            cell[i] = 1;
        drawEnd();
        n = drawShow(3, rgb);
        if (more)
        {
            turn = (turn + n) % 1536;
            for (int i = 0; i < 5; i++)
            {
                rgb[C_A + i] = hue(turn, 250 - i * 48, 60 - i * 10);
                rgb[C_B + i] = hue((turn + 700) % 1536, 150 - i * 32, 20);
            }
            svPalette(0, rgb, 16);
        }
    }
    return svEnd("Tunnel");
}
