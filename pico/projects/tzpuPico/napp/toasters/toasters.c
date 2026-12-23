// toasters.c - winged toasters and slices of toast that fly by, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu. The idea is an old one; the drawings are this program's own, made of shapes when it starts.
//
//  - An F18A or a PICO9918: sprites of 7 colours, 60 pictures a second.
//  - A TMS9918A has sprites of one colour, four on a line: there they are drawn in Graphics II, white and grey toasters,
//    yellow toast, black lines, and only what changes is sent: about 600 bytes a picture, at 60 a second too.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"
#include "savers/art.inl"

#define TOASTERS    5
#define TOASTS      6
#define THINGS      (TOASTERS + TOASTS)
#define WINGS       4                           // Drawings of the wings: up to down.
#define F_PATS      0x0800                      // An F18A's sprite patterns, three planes 2K apart.

typedef struct { float x, y, speed; int beat, wide; } t_Thing;  // The first TOASTERS are toasters.
static t_Thing  thing[THINGS];
static uint8_t  toaster[WINGS][32][32], toast[2][16][32];

// The colours of a toaster: 1 lines, 2-4 metal from dark to light, 5 white, 6 a feather's shade, 7 the glow in it.
static void wing(const t_Canvas *c, float x, float y, float dx, float dy, float len)
{
    // Four feathers from the front one, the longest, back; each a leaf from the root.
    for (int f = 3; f >= 0; f--)
    {
        float l = len * (1 - 0.15f * (float)f), a = 0.30f * (float)f, ca = nsin(a + PI / 2), sa = nsin(a);
        float ex = dx * ca - dy * sa, ey = dx * sa + dy * ca;       // Turned towards the back.
        t_Pt  p[5] = { { x - ey * 1.5f, y + ex * 1.5f }, { x + ex * l * 0.6f - ey * 2.6f, y + ey * l * 0.6f + ex * 2.6f }, { x + ex * l, y + ey * l },
                       { x + ex * l * 0.6f + ey * 2.2f, y + ey * l * 0.6f - ex * 2.2f }, { x + ey * 1.5f, y - ex * 1.5f } };
        shape(c, p, 5, f & 1 ? 6 : 5);
    }
}

static void toasterMake(int w)
{
    static const float to[WINGS][2] = { { 0.32f, -0.95f }, { 0.80f, -0.60f }, { 0.97f, 0.05f }, { 0.62f, 0.72f } };
    static uint8_t     back[32 * 32];
    t_Canvas c = { &toaster[w][0][0], 32, 32 }, b = { back, 32, 32 };
    wing(&c, 19, 13, to[w][0] * 0.9f, to[w][1], 15);                // The far wing, behind it.
    outline(&c, 1);
    memset(back, 0, sizeof(back));
    SHAPE(&b, 3, { 3, 15 }, { 4, 14 }, { 20, 14 }, { 21, 15 }, { 21, 28 }, { 3, 28 });          // Its side,
    SHAPE(&b, 4, { 3, 15 }, { 4, 14 }, { 20, 14 }, { 21, 15 }, { 21, 17 }, { 3, 21 });          // the light on it,
    SHAPE(&b, 5, { 4, 16 }, { 9, 15 }, { 5, 21 }, { 4, 21 });
    SHAPE(&b, 4, { 4, 14 }, { 9, 9 }, { 26, 9 }, { 20, 14 });                                   // the top,
    SHAPE(&b, 2, { 21, 14 }, { 26, 9 }, { 27, 10 }, { 27, 22 }, { 21, 28 });                    // the end.
    SHAPE(&b, 1, { 8, 13.2f }, { 9.5f, 11.8f }, { 22, 11.8f }, { 20.5f, 13.2f });               // Two slots,
    SHAPE(&b, 1, { 10.5f, 11.2f }, { 12, 9.8f }, { 24, 9.8f }, { 22.5f, 11.2f });
    SHAPE(&b, 7, { 10, 13 }, { 10.5f, 12 }, { 19, 12 }, { 18.5f, 13 });
    SHAPE(&b, 1, { 3, 26 }, { 21, 26 }, { 27, 20 }, { 27, 22 }, { 21, 28 }, { 3, 28 });         // the foot,
    SHAPE(&b, 1, { 23, 14.5f }, { 25, 12.5f }, { 25, 20 }, { 23, 22 });                         // the lever.
    SHAPE(&b, 7, { 22.5f, 16.5f }, { 26, 13.5f }, { 26, 15.5f }, { 22.5f, 18.5f });
    outline(&b, 1);
    for (int i = 0; i < 32 * 32; i++)
        if (back[i])
            c.p[i] = back[i];
    memset(back, 0, sizeof(back));                                  // The near wing, over it.
    wing(&b, 12, 20, to[w][0], to[w][1], 16);
    outline(&b, 1);
    for (int i = 0; i < 32 * 32; i++)
        if (back[i])
            c.p[i] = back[i];
}

// Toast: 1 its edge's dark, 2 crust, 3-5 bread from brown to light, 6 its side.
static void toastMake(int t)
{
    t_Canvas c = { &toast[t][0][0], 32, 16 };
    SHAPE(&c, 6, { 2, 12 }, { 21, 12 }, { 29, 3 }, { 29, 6 }, { 21, 15 }, { 2, 15 });
    SHAPE(&c, 2, { 2, 12 }, { 3, 9 }, { 7, 5 }, { 7.5f, 2 }, { 11, 1 }, { 27, 1 }, { 29.5f, 3 }, { 21, 12.6f }, { 3, 12.8f });
    SHAPE(&c, 4, { 4.5f, 11.4f }, { 5, 9.4f }, { 9, 5.5f }, { 9.5f, 2.8f }, { 12, 2 }, { 26, 2 }, { 27, 3 }, { 20, 11.4f });
    for (int y = 0; y < 16; y++)                                    // Browner towards one side, a few holes.
        for (int x = 0; x < 32; x++)
            if (toast[t][y][x] == 4)
            {
                int v = x * 2 + y * 3 + bayer[y & 7][x & 7] / 3;
                toast[t][y][x] = v < 38 ? 3 : v > 72 ? 5 : 4;
                if ((x * 7 + y * 13 + t * 5) % 41 == 0)
                    toast[t][y][x] = 3;
            }
    if (t)                                                          // The other has butter on it.
    {
        SHAPE(&c, 7, { 12, 8 }, { 15, 4.5f }, { 21, 4.5f }, { 18, 8 });
    }
    outline(&c, 1);
}

// In from the top or the right, somewhere the others are not; at the start anywhere.
static void enter(int i, bool first)
{
    t_Thing *t = &thing[i];
    t->wide  = 32;
    t->speed = i < TOASTERS ? 0.55f + 0.16f * (float)rnds(4) : 0.45f + 0.15f * (float)rnds(3);
    t->beat  = rnds(48);
    for (int tries = 0; tries < 30; tries++)
    {
        float along = rndf(0, W + H * 1.4f);
        if (along < W)
        {
            t->x = along + 40;
            t->y = -34;
        }
        else
        {
            t->x = W + 2;
            t->y = (along - W) / 1.4f - 34;
        }
        if (first)
        {
            float go = rndf(0, 260);
            t->x -= go;
            t->y += go * 0.5f;
        }
        else                                    // (Not all at once.)
        {
            float go = rndf(0, 60);
            t->x += go;
            t->y -= go * 0.5f;
        }
        bool clear = true;
        for (int k = 0; k < THINGS && clear; k++)
            if (k != i && thing[k].wide)
            {
                float dx = thing[k].x - t->x, dy = thing[k].y - t->y;
                clear = dx * dx > 38 * 38 || dy * dy > 34 * 34;
            }
        if (clear)
            return;
    }
}

static int wingOf(const t_Thing *t)             // 0-3 and back.
{
    static const uint8_t f[6] = { 0, 1, 2, 3, 2, 1 };
    return f[t->beat / 8 % 6];
}

// A TMS9918A's: a drawing at (x, y) in the picture. What it covers is black first; then its light dots, each line's in a
// colour of its own.
static void put(const uint8_t *p, int h, int x, int y, const uint8_t *light, const uint8_t *colour)
{
    for (int r = 0; r < h; r++, p += 32)
    {
        int yy = y + r;
        if (yy < 0 || yy >= H)
            continue;
        for (int i = 0; i < 32; i++)
        {
            int xx = x + i;
            if (p[i] == 0 || xx < 0 || xx >= W)
                continue;
            int     a = AT(xx, yy);
            uint8_t b = (uint8_t)(0x80 >> (xx & 7));
            if (light[p[i]] > ((xx - x + r) & 1))           // 2 lit, 1 every other dot, 0 black.
            {
                pat[a] |= b;
                col[a]  = colour[r];
            }
            else
                pat[a] &= (uint8_t)~b;
        }
    }
}

NAPP_MAIN
{
    svInit(api);
    for (int w = 0; w < WINGS; w++)
        toasterMake(w);
    toastMake(0);
    toastMake(1);
    if (more)
    {
        static const uint16_t rgb[16] = { 0x000, 0x223, 0x568, 0x89B, 0xBCE, 0xFFF, 0xBCF, 0xF62,
                                          0x000, 0x420, 0x952, 0xC84, 0xEB6, 0xFD8, 0x741, 0xFF5 };
        svPalette(16, rgb, 16);
        static const uint8_t regs[][2] = { { 0, 0 }, { 3, 0x3BC0 / 64 }, { 4, 0 }, { 6, F_PATS / 0x800 }, { 29, 0 }, { 30, 31 }, { 49, 0x03 } };
        for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)   // Graphics I, all of it character 0: nothing.
            vdpReg(regs[i][0], regs[i][1]);
        vdpFill(NAMES, 0, 768);
        vdpFill(0x3BC0, 0, 32);
        vdpFill(0, 0, 8);
        for (int plane = 0; plane < 3; plane++)
        {
            uint8_t o[32];
            vdpAt((uint16_t)(F_PATS + plane * 0x800));
            for (int w = 0; w < WINGS; w++)
                for (int q = 0; q < 4; q++)
                {
                    t_Canvas c = { &toaster[w][0][0], 32, 32 };
                    plane16(&c, (q & 1) * 16, (q >> 1) * 16, plane, o);
                    for (int i = 0; i < 32; i++)
                        api->out(VDP_DATA, o[i]);
                }
            for (int t = 0; t < 2; t++)
                for (int q = 0; q < 2; q++)
                {
                    t_Canvas c = { &toast[t][0][0], 32, 16 };
                    plane16(&c, q * 16, 0, plane, o);
                    for (int i = 0; i < 32; i++)
                        api->out(VDP_DATA, o[i]);
                }
        }
    }
    for (int i = 0; i < THINGS; i++)
        enter(i, true);

    static uint8_t sat[33 * 4];
    uint8_t cMetal[32], cToast[16];
    for (int r = 0; r < 32; r++)
        cMetal[r] = (uint8_t)((r < 21 ? 15 : 14) << 4 | 1);
    for (int r = 0; r < 16; r++)
        cToast[r] = (uint8_t)((r < 7 ? 11 : 10) << 4 | 1);
    static const uint8_t lMetal[8] = { 0, 0, 1, 2, 2, 2, 1, 0 }, lToast[8] = { 0, 0, 2, 1, 2, 2, 0, 1 };
    int n = 1;
    while (!svWoken())
    {
        for (int i = 0; i < THINGS; i++)
        {
            t_Thing *t = &thing[i];
            t->x    -= t->speed * (float)n;
            t->y    += t->speed * 0.5f * (float)n;
            t->beat += n;
            if (t->x < -32 || t->y > H)
                enter(i, false);
        }
        if (more)
        {
            uint8_t *s = sat;
            for (int i = 0; i < THINGS; i++)
            {
                const t_Thing *t = &thing[i];
                int x = (int)(t->x + 64) - 64, y = (int)(t->y + 128) - 128;
                if (i < TOASTERS)
                    for (int q = 0; q < 4; q++)
                        s = spriteAt(s, x + (q & 1) * 16, y + (q >> 1) * 16, (uint8_t)((wingOf(t) * 4 + q) * 4), 2 * 2);
                else
                    for (int q = 0; q < 2; q++)
                        s = spriteAt(s, x + q * 16, y, (uint8_t)((WINGS * 4 + (i & 1) * 2 + q) * 4), 3 * 2);
            }
        }
        else
        {
            memset(pat, 0, BYTES);
            for (int i = THINGS - 1; i >= 0; i--)
            {
                const t_Thing *t = &thing[i];
                int x = (int)(t->x + 64) - 64, y = (int)(t->y + 128) - 128;
                if (i < TOASTERS)
                    put(&toaster[wingOf(t)][0][0], 32, x, y, lMetal, cMetal);
                else
                    put(&toast[i & 1][0][0], 16, x, y, lToast, cToast);
            }
        }
        n = svSync(1);
        if (more)
            vdpPut(SPRITES, sat, 32 * 4);
        else
            svSend();
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Winged Toasters");
}
