// stars.c - a starfield screensaver for the NABU picoZ80 as a native program (.nap). Put it in the menu's
// screensavers/ folder and choose it in the Settings. Stars come out of the middle of the screen at you: far ones
// dim and slow, near ones bright and two pixels wide. Graphics II (the bitmap mode), so it is the same on a
// TMS9918A, an F18A and a PICO9918. Only the bytes that change are sent to the VDP, a frame at its frame flag. Any
// key or a joystick moved: back to the menu.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

#define VDP_DATA    0xA0
#define VDP_CTRL    0xA1
#define PATS        0x0000                      // Graphics II: the patterns, 6K (R4 = 03h)
#define COLS        0x2000                      // their colours, 6K (R3 = FFh)
#define NAMES       0x3800                      // the names, 768 (R2 = 0Eh)
#define SPRITES     0x3B00                      // the sprites' table (R5 = 76h): none
#define BYTES       6144

#define W           256
#define H           192
#define STARS       200
#define ZFAR        (1024 << 8)                 // Depth, 24.8 fixed point.
#define ZNEAR       (24 << 8)
#define SPREAD      (W * 4)                     // How wide the field is, at the far end.
#define FOCAL       96

typedef struct
{
    int32_t  x, y, z;                           // x, y: -SPREAD..SPREAD; z: ZNEAR..ZFAR (24.8)
    uint16_t at[2];                             // The bytes it was drawn in, 0xFFFF none.
    uint8_t  bit[2];
} t_Star;

static t_Star   star[STARS];
static uint8_t  pat[BYTES], col[BYTES];         // What the VDP is to have.
static uint8_t  patSent[BYTES], colSent[BYTES]; // What it has.
static uint16_t dirty[STARS * 4 + 8];
static uint8_t  isDirty[BYTES];
static int      dirtyN;
static uint32_t seed;

static uint32_t rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void vdpReg(int r, uint8_t v)
{
    napp->out(VDP_CTRL, v);
    napp->out(VDP_CTRL, (uint8_t)(0x80 | r));
}

static void vdpAt(uint16_t a)                   // To write from a.
{
    napp->out(VDP_CTRL, (uint8_t)a);
    napp->out(VDP_CTRL, (uint8_t)(0x40 | (a >> 8)));
}

static void vdpFill(uint16_t a, uint8_t v, int n)
{
    vdpAt(a);
    for (int i = 0; i < n; i++)
        napp->out(VDP_DATA, v);
}

static void mark(uint16_t a)
{
    if (!isDirty[a])
    {
        isDirty[a] = 1;
        dirty[dirtyN++] = a;
    }
}

// Pixel (x, y) in Graphics II: the third of the screen, the character's 8 bytes, the line in it.
static void plot(t_Star *s, int k, int x, int y, uint8_t colour)
{
    uint16_t a = (uint16_t)((y >> 6) * 2048 + ((y >> 3) & 7) * 256 + (x >> 3) * 8 + (y & 7));
    uint8_t  b = (uint8_t)(0x80 >> (x & 7));
    pat[a] |= b;
    if ((col[a] >> 4) < (colour >> 4) || !(patSent[a] | (pat[a] & ~b)))    // The brightest in the byte wins.
        col[a] = colour;
    s->at[k]  = a;
    s->bit[k] = b;
    mark(a);
}

static void unplot(t_Star *s)
{
    for (int k = 0; k < 2; k++)
    {
        if (s->at[k] == 0xFFFF)
            continue;
        pat[s->at[k]] &= (uint8_t)~s->bit[k];
        mark(s->at[k]);
        s->at[k] = 0xFFFF;
    }
}

static void spawn(t_Star *s, bool anywhere)
{
    s->x = (int32_t)(rnd() % (2 * SPREAD)) - SPREAD;
    s->y = (int32_t)(rnd() % (2 * SPREAD * H / W)) - SPREAD * H / W;
    s->z = anywhere ? ZNEAR + (int32_t)(rnd() % (ZFAR - ZNEAR)) : ZFAR - (int32_t)(rnd() % (ZFAR / 8));
}

// What ends it: a key pressed or a joystick moved (not the joysticks' selects, nor keys let go).
static bool woken(uint8_t joyWas[2])
{
    for (int b; (b = napp->key()) >= 0;)
    {
        if (b < 0x80 || (b >= 0xE0 && b < 0xF0))
            return true;
        if (b >= 0xA0 && b < 0xC0 && (b & 0x1F) != 0)
            return true;
    }
    for (int n = 0; n < 2; n++)
        if (joy_get(n) != joyWas[n])
            return true;
    return false;
}

NAPP_MAIN
{
    napp_init(api);
    seed = (uint32_t)api->micros() | 1;

    (void)api->in(VDP_CTRL);
    if (api->vdp != NAPP_VDP_TMS)                   // An F18A or a PICO9918 as a TMS9918A: as the menu left it, 80
    {                                               // columns maybe. A TMS9918A has no such registers.
        vdpReg(57, 0x1C);
        vdpReg(57, 0x1C);
        vdpReg(50, 0x00);
        vdpReg(49, 0x00);
    }
    static const uint8_t regs[8] = { 0x02, 0x80, NAMES / 0x400, 0xFF, 0x03, SPRITES / 0x80, 0x03, 0x01 };
    for (int r = 0; r < 8; r++)                     // Graphics II, the display off while it is set up.
        vdpReg(r, regs[r]);
    vdpFill(PATS, 0, BYTES);
    vdpFill(COLS, 0x11, BYTES);
    vdpAt(NAMES);
    for (int i = 0; i < 768; i++)
        api->out(VDP_DATA, (uint8_t)i);
    vdpFill(SPRITES, 0xD0, 1);
    memset(pat, 0, sizeof(pat));
    memset(patSent, 0, sizeof(patSent));
    memset(col, 0x11, sizeof(col));
    memset(colSent, 0x11, sizeof(colSent));
    for (int i = 0; i < STARS; i++)
    {
        spawn(&star[i], true);
        star[i].at[0] = star[i].at[1] = 0xFFFF;
    }
    vdpReg(1, 0xC2);                                // The display on, 16K, no interrupt.

    uint8_t joyWas[2] = { (uint8_t)joy_get(0), (uint8_t)joy_get(1) };
    uint32_t start = api->millis(), last = api->micros();
    while (api->millis() - start < 300)             // The key that started it, let go.
    {
        api->idle();
        while (api->key() >= 0)
            ;
    }

    for (;;)
    {
        api->idle();
        if (woken(joyWas))
            return 0;

        // The frame: the stars move by the time since the last one (as fast on any VDP).
        uint32_t now = api->micros(), dt = now - last;
        last = now;
        if (dt > 50000)
            dt = 50000;
        int32_t step = (int32_t)(dt * 6 * 256 / 16667);  // 6 depth units a 60th of a second.

        dirtyN = 0;
        for (int i = 0; i < STARS; i++)
            unplot(&star[i]);
        for (int i = 0; i < STARS; i++)
        {
            t_Star *s = &star[i];
            s->z -= step;
            if (s->z < ZNEAR)
                spawn(s, false);
            int x = W / 2 + (int)((int64_t)s->x * FOCAL * 256 / s->z);
            int y = H / 2 + (int)((int64_t)s->y * FOCAL * 256 / s->z);
            if (x < 0 || x >= W - 1 || y < 0 || y >= H)
            {
                spawn(s, false);
                continue;
            }
            int     depth  = s->z >> 8;              // 24..1024
            uint8_t colour = depth < 250 ? 0xF1 : depth < 600 ? 0xE1 : depth < 850 ? 0x51 : 0x41;
            plot(s, 0, x, y, colour);
            if (depth < 200)
                plot(s, 1, x + 1, y, colour);
        }

        // Its frame flag, then what changed (a frame's worth: a TMS9918A takes its time between accesses).
        uint32_t wait = api->micros();
        while (!(api->in(VDP_CTRL) & 0x80) && api->micros() - wait < 20000)
            api->idle();
        for (int i = 0; i < dirtyN; i++)
        {
            uint16_t a = dirty[i];
            isDirty[a] = 0;
            if (pat[a] == 0)
                col[a] = 0x11;
            if (col[a] != colSent[a] && pat[a] != 0)
            {
                vdpAt((uint16_t)(COLS + a));
                api->out(VDP_DATA, col[a]);
                colSent[a] = col[a];
            }
            if (pat[a] != patSent[a])
            {
                vdpAt((uint16_t)(PATS + a));
                api->out(VDP_DATA, pat[a]);
                patSent[a] = pat[a];
            }
        }
    }
}
