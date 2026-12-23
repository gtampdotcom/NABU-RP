// life.c - Conway's Game of Life for the NABU picoZ80 as a native program (.nap), a screensaver: put it in the menu's
// screensavers/ folder and choose it in the Settings. A world of 128 x 96 cells whose edges meet. A cell with three
// neighbours is born, one with two or three lives on, the others die. The new cells are white, then yellow, green and blue
// as they grow old. When it has settled (nothing but still lifes and what goes round in a few steps), a new world comes in
// from the side. Any key or a joystick moved: back to the menu.
// Graphics II, 2 x 2 dots a cell; only what changes is sent.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"

#define CW          128
#define CH          96
#define STEP        4                           // Frames a generation: 15 a second.
#define LONGEST     3600                        // Generations of a world, at most: 4 minutes.
#define AGES        8

static uint8_t  cell[CH][CW], next[CH][CW], fresh[CH][CW];  // 0 dead, else its age, 1 on
static uint32_t past[64];                       // The last generations' sums, to see them again.
static uint8_t  shade[256];                     // An age's colour, in the top half.

static void worldMake(uint8_t w[CH][CW])
{
    int kind = rnds(5), fill = 20 + rnds(18);
    memset(w, 0, CW * CH);
    if (kind == 4)                              // A few small seeds that grow for a long time (the R-pentomino).
    {
        static const uint8_t r[5][2] = { { 1, 0 }, { 2, 0 }, { 0, 1 }, { 1, 1 }, { 1, 2 } };
        for (int n = 5 + rnds(4); n > 0; n--)
        {
            int x = rnds(CW), y = rnds(CH), t = rnds(8);
            for (int i = 0; i < 5; i++)
            {
                int a = r[i][0], b = r[i][1];
                if (t & 1)
                    a = 2 - a;
                if (t & 2)
                    b = 2 - b;
                w[(y + (t & 4 ? a : b)) % CH][(x + (t & 4 ? b : a)) % CW] = 1;
            }
        }
        return;
    }
    for (int y = 0; y < CH; y++)                // Cells at random; two in four worlds are mirrored, and stay so.
        for (int x = 0; x < CW; x++)
            w[y][x] = rnds(100) < fill;
    if (kind >= 2)
        for (int y = 0; y < CH; y++)
            for (int x = 0; x < CW / 2; x++)
                w[y][CW - 1 - x] = w[y][x];
    if (kind == 3)
        for (int y = 0; y < CH / 2; y++)
            memcpy(w[CH - 1 - y], w[y], CW);
}

// The next generation; a sum of where its cells are, and how many.
static uint32_t generation(int *alive)
{
    uint32_t sum = 0;
    int      n = 0;
    for (int y = 0; y < CH; y++)
    {
        const uint8_t *u = cell[(y + CH - 1) % CH], *m = cell[y], *d = cell[(y + 1) % CH];
        uint8_t       *o = next[y];
        int            l = (u[CW - 1] != 0) + (m[CW - 1] != 0) + (d[CW - 1] != 0), c = (u[0] != 0) + (m[0] != 0) + (d[0] != 0);
        for (int x = 0; x < CW; x++)
        {
            int q = x == CW - 1 ? 0 : x + 1, r = (u[q] != 0) + (m[q] != 0) + (d[q] != 0);
            int a = l + c + r;                  // Three columns of three, the cell among them.
            uint8_t v = 0;
            if (a == 3 || (a == 4 && m[x]))
            {
                v   = m[x] == 0 ? 1 : m[x] < 255 ? (uint8_t)(m[x] + 1) : 255;
                sum = (sum ^ (uint32_t)(y * CW + x + 1)) * 16777619u;
                n++;
            }
            o[x] = v;
            l = c;
            c = r;
        }
    }
    memcpy(cell, next, sizeof(cell));
    *alive = n;
    return sum;
}

// The cells as dots: four to a byte, in the youngest one's colour.
static void draw(void)
{
    for (int y = 0; y < CH; y++)
        for (int x = 0; x < CW; x += 4)
        {
            const uint8_t *c = &cell[y][x];
            uint8_t        bits = 0, young = 255;
            for (int i = 0; i < 4; i++)
                if (c[i])
                {
                    bits |= (uint8_t)(0xC0 >> (2 * i));
                    if (c[i] < young)
                        young = c[i];
                }
            int a = AT(x * 2, y * 2);
            pat[a] = pat[a + 1] = bits;
            if (bits)
                col[a] = col[a + 1] = (uint8_t)(shade[young] | (more ? 0 : 1));
        }
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0xFFF, 0xFFA, 0xFE4, 0xAF3, 0x3E4, 0x0C8, 0x09C, 0x26B };
    static const uint8_t  tms[AGES] = { 15, 11, 10, 3, 2, 7, 5, 4 };
    static const uint8_t  from[AGES] = { 1, 2, 4, 7, 12, 22, 45, 100 };    // The age each colour starts at.
    for (int a = 0; a < 256; a++)
        for (int k = 0; k < AGES; k++)
            if (a >= from[k])
                shade[a] = (uint8_t)((more ? k + 1 : tms[k]) << 4);
    if (more)
        svPalette(0, rgb, 16);

    int  wipe = 0, age = 0, hold = 0;           // wipe: the columns the new world has come to; CW all.
    bool quiet = false;
    worldMake(fresh);
    while (!svWoken())
    {
        if (wipe < CW)                          // The new world comes in, a bright edge in front.
        {
            for (int y = 0; y < CH; y++)
                for (int x = wipe; x < wipe + 4; x++)
                    cell[y][x] = fresh[y][x];
            wipe += 4;
            age   = 0;
            quiet = false;
        }
        else
        {
            int      alive;
            uint32_t sum = generation(&alive);
            if (!quiet)
                for (int i = 0; i < 64 && i < age; i++)     // As it was some steps ago: it goes round.
                    if (past[i] == sum)
                    {
                        quiet = true;
                        hold  = 45;             // 3 s more.
                    }
            past[age & 63] = sum;
            if (++age >= LONGEST || alive == 0 || (quiet && --hold <= 0))
            {
                char s[60];
                snprintf(s, sizeof(s), "Life: a new world after %d generations", age);
                api->log(s);
                worldMake(fresh);
                wipe = 0;
            }
        }
        draw();
        svSync(wipe < CW ? 2 : STEP);
        svSend();
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Life");
}
