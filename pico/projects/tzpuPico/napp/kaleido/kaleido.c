// kaleido.c - a kaleidoscope, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Coloured glass moves in a square of 64 x 64 dots, half of it the mirror of the other; the screen is that square and its
// mirrors. A TMS9918A has it as 256 characters in the three thirds alike (its registers 3 and 4 can do that), so a picture is
// 4K at most; the others get the whole screen.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define SIDE        64
#define GLASS       11
typedef struct { float x, y, px, py, vx, vy, r, turn, spin; int n, c; } t_Glass;
static t_Glass glass[GLASS];
static uint8_t tp[2048], tc[2048], tpSent[2048], tcSent[2048];

static inline uint8_t mirror(uint8_t b)
{
    b = (uint8_t)(b >> 4 | b << 4);
    b = (uint8_t)((b & 0xCC) >> 2 | (b & 0x33) << 2);
    return (uint8_t)((b & 0xAA) >> 1 | (b & 0x55) << 1);
}

static void glassDraw(void)
{
    box(0, 0, SIDE, SIDE, 1);
    for (int i = 0; i < GLASS; i++)
    {
        const t_Glass *g = &glass[i];
        if (g->n > 5)
        {
            disc(g->x, g->y, g->r * 0.8f, g->c);
            disc(g->x, g->y, g->r * 0.45f, 2 + (g->c + 4) % 14);
            continue;
        }
        t_P p[5];
        for (int k = 0; k < g->n; k++)
        {
            float a = g->turn + 2 * PI * (float)k / (float)g->n;
            p[k] = (t_P){ g->x + g->r * ncos(a), g->y + g->r * nsin(a) };
        }
        poly(p, g->n, g->c);
    }
    for (int y = 0; y < SIDE; y++)              // The mirror from corner to corner.
        for (int x = 0; x < y; x++)
            scene[y * W + x] = scene[x * W + y];
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tms[16] = { 1, 1, 8, 11, 5, 3, 13, 7, 9, 2, 10, 4, 15, 12, 6, 14 };
    uint16_t rgb[16] = { 0x000, 0x002 };
    int      turn = rnds(1536), n = 3, change = 0;
    for (int i = 2; i < 16; i++)
        rgb[i] = hue((turn + i * 439) % 1536, i & 1 ? 250 : 190, i % 3 * 50);
    sceneColours(rgb, tms);
    for (int i = 0; i < GLASS; i++)
        glass[i] = (t_Glass){ .px = rndf(0, 6.28f), .py = rndf(0, 6.28f), .vx = rndf(0.004f, 0.012f), .vy = rndf(0.004f, 0.012f), .r = i < 4 ? rndf(20, 30) : rndf(8, 17),
                              .turn = rndf(0, 6), .spin = rndf(-0.02f, 0.02f), .n = 3 + rnds(4), .c = 2 + i };
    if (!more)
    {
        vdpReg(3, 0x9F);                        // The first third's colours and patterns for all of them.
        vdpReg(4, 0x00);
        vdpAt(NAMES);
        for (int y = 0; y < 24; y++)
            for (int x = 0; x < 32; x++)
            {
                int cx = x & 15, cy = (y + 4) & 15, k = (cx > 7) | (cy > 7) << 1;
                napp->out(VDP_DATA, (uint8_t)(k * 64 + (cy > 7 ? 15 - cy : cy) * 8 + (cx > 7 ? 15 - cx : cx)));
            }
        memset(tcSent, 0x11, sizeof(tcSent));
    }
    while (!svWoken())
    {
        for (int i = 0; i < GLASS; i++)
        {
            t_Glass *g = &glass[i];
            g->px   += g->vx * (float)n;
            g->py   += g->vy * (float)n;
            g->turn += g->spin * (float)n;
            if (g->px > 2 * PI)
                g->px -= 2 * PI;
            if (g->py > 2 * PI)
                g->py -= 2 * PI;
            g->x = 32 + 34 * nsin(g->px);
            g->y = 32 + 34 * nsin(g->py);
        }
        glassDraw();
        sceneBytes(0, SIDE, 0, SIDE, tp, tc);   // In the first 8 characters of 8 rows: put together here,
        static uint8_t up[512], uc[512];
        for (int r = 0; r < 8; r++)
        {
            memcpy(&up[r * 64], &tp[r * 256], 64);
            memcpy(&uc[r * 64], &tc[r * 256], 64);
        }
        for (int k = 0; k < 4; k++)             // and its mirrors.
            for (int i = 0; i < 512; i++)
            {
                int to = k * 512 + (k & 2 ? (i & ~7) | (7 - (i & 7)) : i);
                tp[to] = k & 1 ? mirror(up[i]) : up[i];
                tc[to] = uc[i];
            }
        if (more)
        {
            for (int y = 0; y < 24; y++)
                for (int x = 0; x < 32; x++)
                {
                    int cx = x & 15, cy = (y + 4) & 15, k = (cx > 7) | (cy > 7) << 1;
                    int c  = (k * 64 + (cy > 7 ? 15 - cy : cy) * 8 + (cx > 7 ? 15 - cx : cx)) * 8;
                    memcpy(&pat[y * 256 + x * 8], &tp[c], 8);
                    memcpy(&col[y * 256 + x * 8], &tc[c], 8);
                }
            n = drawShow(3, rgb);
            if ((change += n) >= 12)
            {
                change = 0;
                turn   = (turn + 3) % 1536;
                for (int i = 2; i < 16; i++)
                    rgb[i] = hue((turn + i * 439) % 1536, i & 1 ? 250 : 190, i % 3 * 50);
                svPalette(0, rgb, 16);
            }
            continue;
        }
        n = svSync(4);
        for (int i = 0; i < 2048; i++)
            if (tp[i] == 0)
                tc[i] = (uint8_t)((tcSent[i] & 0xF0) | (tc[i] & 0x0F));
        for (int i = 0; i < 2048; i += 256)
        {
            vdpSend(COLS, tc, tcSent, i, i + 256);
            vdpSend(PATS, tp, tpSent, i, i + 256);
        }
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Kaleidoscope");
}
