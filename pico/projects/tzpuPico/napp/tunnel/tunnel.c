// tunnel.c - a flight down a tube that bends and twists, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// The tube's wall is drawn in squares of one colour, so that only their edges change from a picture to the next.
// Where it ends goes by how far away it is and not by its rings of squares: they come out of the dark a bit at a time. The four
// nearest rings have colours of their own each, that they keep: they get brighter bit by bit as they come nearer. (A TMS9918A's
// colours are what they are: two rings of each.)
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define NEAR        4                           // Rings with colours of their own,
#define FAR         3                           // and the shades behind them.
#define SHADES      (NEAR + FAR)
#define CUTS        (18 + FAR)                  // The rings' edges and the far shades'.
#define SIDES       12
enum { C_END = 1, C_A, C_B = C_A + SHADES };    // Two colours, seven of each.

static const float farTo[FAR] = { 6.5f, 10.5f, 17 };    // Where each ends, the last one the tube.

#define LONG        12000                       // The tube's length, its end joined to its start: whole waves.
#define WAVES(n)    (s * (2 * PI * (n) / LONG))
static float bendX(float s) { return 5.2f * nsin(WAVES(159)) + 2.6f * nsin(WAVES(363) + 1); }
static float bendY(float s) { return 3.6f * nsin(WAVES(136) + 2) + 2.2f * nsin(WAVES(325)); }

static void tmsColours(uint8_t *map, const uint8_t *five)
{
    static const uint8_t which[SHADES] = { 0, 1, 1, 1, 2, 3, 4 };
    for (int i = 0; i < SHADES; i++)
        map[C_A + i] = five[which[i]], map[C_B + i] = five[5 + which[i]];
}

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
    tmsColours(map, tms[scheme]);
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
        if (s >= LONG)
            s -= LONG;
        if (!more && frames > changeAt)
        {
            changeAt = frames + 1500;
            scheme   = (scheme + 1) % 4;
            tmsColours(map, tms[scheme]);
            sceneColours(rgb, map);
            memset(cell, 1, CELLS);
        }
        static t_P p[CUTS][SIDES];
        int   whole = (int)s, cuts = 0, ring = 0, shade = 0;
        int   ringOf[CUTS], shadeOf[CUTS];      // Of what is behind each cut.
        float part = s - (float)whole, x0 = bendX(s), y0 = bendY(s), dx = (bendX(s + 0.5f) - x0) * 2, dy = (bendY(s + 0.5f) - y0) * 2;
        for (float z = 0.3f; cuts < CUTS; cuts++)
        {
            while ((float)(ring + 1) - part <= z)
                ring++;
            while (shade < FAR && farTo[shade] <= z)
                shade++;
            ringOf[cuts]  = whole + ring;
            shadeOf[cuts] = ring >= NEAR ? NEAR + shade : more ? (whole + ring) % NEAR : ring / 2;
            float k = 88 / z, cx = 128 + (bendX(s + z) - x0 - dx * z) * k * 0.55f, cy = 96 + (bendY(s + z) - y0 - dy * z) * k * 0.55f;
            for (int j = 0; j < SIDES; j++)
            {
                float a = twist + z * 0.09f + 2 * PI * (float)j / SIDES;
                p[cuts][j] = (t_P){ cx + k * 1.25f * ncos(a), cy + k * 1.25f * nsin(a) };
            }
            if (shade == FAR)                   // The tube's end.
                break;
            float next = (float)(ring + 1) - part;
            z = next < farTo[shade] ? next : farTo[shade];
        }
        poly(p[cuts], SIDES, C_END);
        for (int i = cuts; i-- > 0;)            // From the far end.
            for (int j = 0; j < SIDES; j++)
            {
                int q = (j + 1) % SIDES;
                t_P f[4] = { p[i][j], p[i][q], p[i + 1][q], p[i + 1][j] };
                poly(f, 4, ((ringOf[i] + j) & 1 ? C_B : C_A) + shadeOf[i]);
            }
        for (int i = 0; i < CELLS; i++)
            cell[i] = 1;
        drawEnd();
        if (more)                               // Before the picture: the ring that is new among the near ones has the colours
        {                                       // of the one that has gone by, which are to be the far ones' first.
            turn = (turn + n) % 1536;
            for (int i = 0; i < SHADES; i++)
            {
                float z = i < NEAR ? clampf((float)i - part, 0, NEAR - 1) : (float)(NEAR - 1);
                int   k = i < NEAR ? (whole + i) % NEAR : i, d = i < NEAR ? 0 : i - NEAR;
                rgb[C_A + k] = hue(turn, 250 - (int)(z * 36) - d * 49, 60 - (int)(z * 8) - d * 10);
                rgb[C_B + k] = hue((turn + 700) % 1536, 150 - (int)(z * 20) - d * 31, 20);
            }
        }
        n = svSync(3);
        if (more)
            svPalette(0, rgb, 16);
        svSend();
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Tunnel");
}
