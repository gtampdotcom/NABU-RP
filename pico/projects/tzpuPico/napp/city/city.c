// city.c - a town at night whose windows light up one by one, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// A shooting star now and then, cars in the street. When nearly all windows are lit they go out again, and another town comes.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define WINS        560
#define STREET      182
#define CARS        5
enum { C_SKY = 1, C_SKY2, C_FAR, C_WALL, C_WALL2, C_STAR, C_DIM, C_MOON, C_YELLOW, C_WHITE, C_BLUE, C_ROAD, C_RED, C_LAMP };

typedef struct { uint8_t x, y, h, c; bool lit; } t_Win;
typedef struct { float x, v; } t_Car;
static t_Win win[WINS];
static t_Car car[CARS];
static int   wins, lit, beaconX, beaconY;

static void tower(int x, int w, int h, int wall)    // Its left edge and width: whole cells, so that its colours are its own.
{
    int top = STREET - 4 - h, kind = rnds(4), light = rnds(5) < 3 ? C_YELLOW : rnds(2) ? C_WHITE : C_BLUE;
    box(x, top, w, h + 4, wall);
    if (kind == 1)                              // Steps at the top,
    {
        box(x + 4, top - 5, w - 8, 5, wall);
        box(x + 8, top - 9, w - 16, 4, wall);
    }
    else if (kind == 2)                         // a mast,
        box(x + w / 2, top - 14, 1, 14, wall);
    else if (kind == 3 && w > 16)               // a tank.
    {
        box(x + 5, top - 8, 9, 6, wall);
        box(x + 6, top - 2, 1, 2, wall);
        box(x + 12, top - 2, 1, 2, wall);
    }
    int high = kind == 1 ? top - 9 : kind == 2 ? top - 14 : top;
    if (high < beaconY)
    {
        beaconY = high;
        beaconX = x + w / 2;
    }
    int step = 5 + rnds(3), tall = step - 3;
    for (int y = top + 4; y + tall < STREET - 6; y += step)
        for (int i = x + 1; i + 2 < x + w; i += 4)
            if (wins < WINS)
                win[wins++] = (t_Win){ (uint8_t)i, (uint8_t)y, (uint8_t)tall, (uint8_t)light, false };
}

static void townMake(void)
{
    drawTo = back;
    wins = lit = 0;
    beaconY = H;
    for (int y = 0; y < H; y++)
        memset(&back[y * W], y < 104 ? C_SKY : C_SKY2, W);
    for (int i = 0; i < 90; i++)
        back[rnds(120) * W + rnds(W)] = (uint8_t)(rnds(3) ? C_DIM : C_STAR);
    int mx = 24 + rnds(208), my = 20 + rnds(14);
    disc((float)mx, (float)my, 11, C_MOON);
    disc((float)mx + 5, (float)my - 3, 10, C_SKY);
    for (int x = 0; x < W;)                     // The far ones, with no windows.
    {
        int w = 10 + rnds(18), h = 60 + rnds(66);
        box(x, STREET - h, w, h, C_FAR);
        if (rnds(3) == 0)
            box(x + w / 2, STREET - h - 8, 1, 8, C_FAR);
        x += w + (rnds(3) ? 0 : 4);
    }
    int last = -1;
    for (int x = rnds(2) * 8; x < W - 16;)
    {
        int w = 16 + rnds(4) * 8, h = 30 + rnds(9) * 11;
        if (x + w > W)
            break;
        last = last == C_WALL ? C_WALL2 : C_WALL;
        tower(x, w, h, last);
        x += w + (rnds(3) ? 0 : 8);
    }
    box(0, STREET, W, H - STREET, C_ROAD);
    for (int x = 12; x < W; x += 40)            // Lamps.
    {
        box(x, STREET - 9, 1, 11, C_DIM);
        box(x, STREET - 10, 4, 1, C_LAMP);
    }
    for (int x = 4; x < W; x += 16)
        box(x, STREET + 5, 7, 1, C_DIM);
    drawTo = scene;
}

static void window(t_Win *w, bool on)
{
    int c = on ? w->c : back[(w->y - 1) * W + w->x];
    drawTo = back;
    box(w->x, w->y, 2, w->h, c);
    drawTo = scene;
    box(w->x, w->y, 2, w->h, c);
    w->lit = on;
    lit += on ? 1 : -1;
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x002, 0x114, 0x226, 0x113, 0x224, 0xFFF, 0x779, 0xFFC, 0xFD5, 0xFFE, 0x9DF, 0x111, 0xF33, 0xFC8, 0x000 };
    static const uint8_t  tms[16] = { 1, 1, 1, 4, 1, 1, 15, 14, 11, 11, 15, 7, 1, 8, 10, 1 };
    sceneColours(rgb, tms);
    townMake();
    drawAll();
    for (int i = 0; i < CARS; i++)
        car[i] = (t_Car){ rndf(-20, W + 20), i & 1 ? rndf(0.35f, 0.8f) : -rndf(0.35f, 0.8f) };
    for (int i = 0; i < 12; i++)
        window(&win[rnds(wins)], true);
    lit = 0;
    for (int i = 0; i < wins; i++)
        lit += win[i].lit;
    int      n = 2, next = 20, star = 300 + rnds(400), wipe = W / 8, hold = 0;
    bool     out = false;
    float    sx = 0, sy = 0, dx = 0, dy = 0;
    int      fly = 0;
    uint32_t frames = 0;
    while (!svWoken())
    {
        frames += (uint32_t)n;
        drawBegin();
        if (wipe < W / 8)                       // The next town, from the left.
        {
            for (int y = 0; y < H; y++)
                memcpy(&scene[y * W + wipe * 8], &back[y * W + wipe * 8], 8);
            for (int r = 0; r < 24; r++)
                cell[r * 32 + wipe] |= 1;
            wipe++;
        }
        else if (hold > 0)
            hold -= n;
        else if ((next -= n) <= 0 && wins > 0)
        {
            int k = rnds(wins), i = 0;
            while (i < wins && win[k].lit != out)
                k = (k + 1) % wins, i++;
            if (i < wins)
                window(&win[k], !out);
            next = out ? 1 : 9 + rnds(26);
            if (!out && rnds(9) == 0)           // Somebody goes to bed.
            {
                k = rnds(wins);
                if (win[k].lit)
                    window(&win[k], false);
            }
            if (!out && lit * 100 >= wins * 88)
            {
                out  = true;
                hold = 500;
                napp->log("Starry Night: all lit");
            }
            else if (out && lit <= 0)
            {
                out = false;
                townMake();
                wipe = 0;
            }
        }
        if (fly > 0)                            // The shooting star, its tail shorter and shorter.
        {
            fly -= n;
            sx += dx * (float)n;
            sy += dy * (float)n;
            for (int i = 0; i < 26; i++)
            {
                int x = (int)(sx - dx * (float)i * 0.45f), y = (int)(sy - dy * (float)i * 0.45f);
                if (i > fly * 2 || x < 0 || x >= W || y < 0 || y >= H || back[y * W + x] > C_SKY2)
                    continue;
                dot(x, y, i < 9 ? C_STAR : C_DIM);
            }
        }
        else if ((star -= n) <= 0)
        {
            star = 500 + rnds(1200);
            fly  = 42;
            sx   = rndf(30, W - 30);
            sy   = rndf(4, 40);
            dx   = (rnds(2) ? 1 : -1) * rndf(1.8f, 2.9f);
            dy   = rndf(0.5f, 1.1f);
        }
        if (wipe >= W / 8)
        {
            if (frames % 90 < 45)
                box(beaconX, beaconY - 1, 2, 2, C_RED);
            for (int i = 0; i < CARS; i++)      // Headlights to one side, tail lights to the other.
            {
                t_Car *c = &car[i];
                c->x += c->v * (float)n;
                if (c->x < -24 || c->x > W + 24)
                {
                    c->v = (c->v < 0 ? -1 : 1) * rndf(0.35f, 0.8f);
                    c->x = c->v < 0 ? W + 20 : -20;
                }
                int x = (int)(c->x + 32) - 32, y = c->v < 0 ? STREET + 3 : STREET + 7;
                box(c->v < 0 ? x : x + 7, y, 2, 1, C_WHITE);
                box(c->v < 0 ? x + 8 : x, y, 1, 1, C_RED);
            }
        }
        drawEnd();
        n = drawShow(2, rgb);
    }
    return svEnd("Starry Night");
}
