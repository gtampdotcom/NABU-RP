// maze.c - a 3D brick maze screensaver for the NABU picoZ80 as a native program (.nap). Put it in the menu's
// screensavers/ folder and choose it in the Settings. A maze is made at random and walked through, a hand on the
// right-hand wall, in the first person: brick walls, a blue ceiling, a grey floor. After a while, a new maze. Any
// key or a joystick moved: back to the menu.
//
// How it is kept quick and clean, in Graphics II (the same on a TMS9918A, an F18A and a PICO9918):
//  - A ray a column finds the wall; the column is then filled in whole runs (ceiling, bricks, mortar), no work a
//    pixel. The mortar is placed on the screen, not sampled from a texture, so each line is there in every frame
//    (at least a pixel) and nothing sparkles.
//  - Each 8 pixels of a line have the brick colour as their foreground and the mortar, or the ceiling or floor
//    beside it, as their background: two colours, so nothing is lost. A colour that no pixel uses is left as the
//    VDP has it, so colours are sent only where a wall's edge moves.
//  - Only the bytes that changed are sent (a TMS9918A takes about 4.5 us a byte), from the top down from the
//    start of the vertical blank, so the beam does not catch the update: no tearing.
//  - It goes at an even pace, round corners on a curve, stopping only to turn round at a dead end.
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
#define CELLS       12                          // The maze: CELLS x CELLS rooms ...
#define MAP         (2 * CELLS + 1)             // ... in a map of blocks, walls and rooms
#define SPEED       2.4f                        // Blocks a second.
#define ROUND_US    1100000                     // Round at a dead end.
#define PASSES      200                         // Rooms passed before a new maze.
#define PI          3.14159265f
#define FRAME_US    16683                       // A frame, NTSC.

// The TMS9918A's colours.
enum { C_BLACK = 1, C_DBLUE = 4, C_DRED = 6, C_RED = 8, C_GREY = 14 };
#define CEILING     C_DBLUE
#define FLOOR       C_GREY
#define MORTAR      C_GREY
#define BRICK       0x10                        // In pix[]: a brick's pixel (the foreground) ...
#define OPEN        0x20                        // ... the ceiling's or the floor's (the background first)

static uint8_t  map[MAP][MAP];                  // 1: a wall
static uint8_t  pix[W][H];                      // The picture: a colour and BRICK or OPEN a pixel, by columns (it is
                                                // in PSRAM, behind a cache: a column drawn is a run of bytes).
static uint8_t  pat[BYTES], col[BYTES], patSent[BYTES], colSent[BYTES];
static uint8_t  open[H];                        // The ceiling's or the floor's colour a line.
static uint32_t seed;

static uint32_t rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

// sin x: folded into -pi/2..pi/2, then its series.
static float nsin(float x)
{
    while (x > PI)
        x -= 2 * PI;
    while (x < -PI)
        x += 2 * PI;
    if (x > PI / 2)
        x = PI - x;
    else if (x < -PI / 2)
        x = -PI - x;
    float x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
}

static int ifloor(float f)
{
    int i = (int)f;
    return (float)i > f ? i - 1 : i;
}

// ---------------------------------------------------------------------------
// The VDP
// ---------------------------------------------------------------------------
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

// What differs from what the VDP has in [from, to): runs, a gap of one or two bytes sent again (a new address is
// two writes too).
static void vdpSend(uint16_t base, const uint8_t *want, uint8_t *sent, int from, int to)
{
    for (int i = from; i < to;)
    {
        if (want[i] == sent[i])
        {
            i++;
            continue;
        }
        vdpAt((uint16_t)(base + i));
        for (;;)
        {
            napp->out(VDP_DATA, want[i]);
            sent[i] = want[i];
            i++;
            int j = i;
            while (j < to && j < i + 3 && want[j] == sent[j])
                j++;
            if (j >= to || j == i + 3)
                break;
            for (; i < j; i++)
                napp->out(VDP_DATA, want[i]);
        }
    }
}

// Waits for the vertical blank (the status's F), 20 ms at most.
static void vdpVblank(void)
{
    uint32_t start = napp->millis();
    while (!(napp->in(VDP_CTRL) & 0x80) && napp->millis() - start < 20)
        napp->idle();
}

// The picture as Graphics II: each 8 pixels of a line the brick colour most of its bricks have on what is not
// brick, the ceiling's or floor's colour if any is there, else the mortar's. A colour no pixel uses: as sent.
static void toVdp(void)
{
    for (int cx = 0; cx < W / 8; cx++)          // 8 columns at a time, down them.
    {
        const uint8_t *c = pix[cx * 8];
        for (int y = 0; y < H; y++)
        {
            int            at = (y >> 6) * 2048 + ((y >> 3) & 7) * 256 + cx * 8 + (y & 7);
            const uint8_t *p = c + y;
            uint8_t        bits = 0, fg = 0, bg = 0;
            int            nRed = 0, nDred = 0;
            bool           isOpen = false;
            for (int i = 0; i < 8; i++)
            {
                uint8_t v = p[i * H];
                if (v & BRICK)
                {
                    bits |= (uint8_t)(0x80 >> i);
                    if ((v & 15) == C_RED)
                        nRed++;
                    else
                        nDred++;
                }
                else if (v & OPEN)
                    isOpen = true;
                else
                    bg = v & 15;
            }
            fg = nRed >= nDred ? C_RED : C_DRED;
            if (isOpen)
                bg = open[y];
            if (bits == 0)
                fg = colSent[at] >> 4;
            else if (bits == 0xFF)
                bg = colSent[at] & 15;
            pat[at] = bits;
            col[at] = (uint8_t)(fg << 4 | bg);
        }
    }
}

// ---------------------------------------------------------------------------
// The maze: the rooms at odd places of the map, joined by a walk that goes back when it is stuck.
// ---------------------------------------------------------------------------
static const int dx[4] = { 1, 0, -1, 0 }, dy[4] = { 0, 1, 0, -1 };   // East, south, west, north (y down)

static void makeMaze(void)
{
    static uint8_t stack[CELLS * CELLS][2];
    memset(map, 1, sizeof(map));
    int sp = 0;
    map[1][1] = 0;
    stack[sp][0] = 0;
    stack[sp][1] = 0;
    sp++;
    while (sp > 0)
    {
        int x = stack[sp - 1][0], y = stack[sp - 1][1];
        int ways[4], n = 0;
        for (int d = 0; d < 4; d++)
        {
            int nx = x + dx[d], ny = y + dy[d];
            if (nx >= 0 && ny >= 0 && nx < CELLS && ny < CELLS && map[2 * ny + 1][2 * nx + 1])
                ways[n++] = d;
        }
        if (n == 0)
        {
            sp--;
            continue;
        }
        int d = ways[rnd() % (uint32_t)n];
        map[2 * y + 1 + dy[d]][2 * x + 1 + dx[d]] = 0;
        x += dx[d];
        y += dy[d];
        map[2 * y + 1][2 * x + 1] = 0;
        stack[sp][0] = (uint8_t)x;
        stack[sp][1] = (uint8_t)y;
        sp++;
    }
}

// ---------------------------------------------------------------------------
// The view from (px, py) looking at angle a: a ray a column, then the columns drawn.
// ---------------------------------------------------------------------------
typedef struct
{
    float   dist, top, hgt, u;                  // u: where along the wall, in blocks (not wrapped at a block)
    int     face;                               // The wall's plane, the way it faces: blocks side by side are one.
    uint8_t side;
} t_Col;
static t_Col cols[W];

static void fill(int x, int y0, int y1, uint8_t v)
{
    if (y0 < 0)
        y0 = 0;
    if (y1 > H)
        y1 = H;
    for (int y = y0; y < y1; y++)
        pix[x][y] = v;
}

static void render(float px, float py, float a)
{
    float dirX = nsin(a + PI / 2), dirY = nsin(a);
    float plX = -dirY * 0.66f, plY = dirX * 0.66f;
    for (int x = 0; x < W; x++)
    {
        float cam = (2.0f * (float)x + 1.0f) / W - 1.0f;
        float rx = dirX + plX * cam, ry = dirY + plY * cam;
        int   mx = (int)px, my = (int)py;
        float ddx = rx == 0 ? 1e30f : (rx < 0 ? -1 / rx : 1 / rx);
        float ddy = ry == 0 ? 1e30f : (ry < 0 ? -1 / ry : 1 / ry);
        int   sx = rx < 0 ? -1 : 1, sy = ry < 0 ? -1 : 1;
        float sdx = rx < 0 ? (px - (float)mx) * ddx : ((float)mx + 1 - px) * ddx;
        float sdy = ry < 0 ? (py - (float)my) * ddy : ((float)my + 1 - py) * ddy;
        int   side = 0;
        for (int k = 0; k < 4 * MAP; k++)
        {
            if (sdx < sdy)
            {
                sdx += ddx;
                mx += sx;
                side = 0;
            }
            else
            {
                sdy += ddy;
                my += sy;
                side = 1;
            }
            if (mx < 0 || my < 0 || mx >= MAP || my >= MAP || map[my][mx])
                break;
        }
        t_Col *c = &cols[x];
        c->dist = side == 0 ? sdx - ddx : sdy - ddy;
        if (c->dist < 0.05f)
            c->dist = 0.05f;
        c->hgt  = (float)H / c->dist;
        c->top  = ((float)H - c->hgt) / 2;
        c->u    = side == 0 ? py + c->dist * ry : px + c->dist * rx;
        c->side = (uint8_t)side;
        c->face = ((side ? my : mx) << 2) | (side << 1) | (side ? sy < 0 : sx < 0);
    }

    for (int x = 0; x < W; x++)
    {
        const t_Col *c = &cols[x], *l = x > 0 ? &cols[x - 1] : c, *r = x < W - 1 ? &cols[x + 1] : c;
        float hgt = c->hgt, top = c->top;
        int   y0  = (int)(top + 0.5f), y1 = (int)(top + hgt + 0.5f);
        if (y0 < 0)
            y0 = 0;
        if (y1 > H)
            y1 = H;
        for (int y = 0; y < y0; y++)
            pix[x][y] = OPEN;
        for (int y = y1; y < H; y++)
            pix[x][y] = OPEN;
        uint8_t brick = (uint8_t)(BRICK | (c->side ? C_DRED : C_RED));
        fill(x, y0, y1, brick);

        // Where two walls meet (a corner, or one in front of another), a line of mortar on the farther one.
        if ((l->face != c->face && l->dist <= c->dist) || (r->face != c->face && r->dist < c->dist))
        {
            fill(x, y0, y1, MORTAR);
            continue;
        }
        if (hgt < 12)                           // Too far for bricks to be seen.
            continue;
        int t = (int)(hgt * 0.022f + 0.5f);     // The mortar's width, a pixel at least.
        if (t < 1)
            t = 1;
        int rowY[5];
        for (int k = 0; k <= 4; k++)
            rowY[k] = (int)(top + hgt * (float)k * 0.25f + 0.5f);
        for (int k = 0; k < 4; k++)             // Under each row of bricks.
            fill(x, rowY[k + 1] - t, rowY[k + 1], MORTAR);
        // The joints: two bricks a row, every other row half a brick along. A joint is where u, in bricks, comes to
        // a whole number since the column before (on the same wall), or is a little past one.
        for (int p = 0; p < 2; p++)
        {
            float uu = c->u * 2 + (p ? 0.5f : 0), w = (float)t / hgt * 2;
            bool  j  = uu - (float)ifloor(uu) < w;
            if (!j && l->face == c->face)
                j = ifloor(uu) != ifloor(l->u * 2 + (p ? 0.5f : 0));
            if (j)
                for (int k = p; k < 4; k += 2)
                    fill(x, rowY[k], rowY[k + 1], MORTAR);
        }
    }
}

// ---------------------------------------------------------------------------
// The walk: right hand on the wall, room to room at an even pace. A room is passed from the middle of the way in
// to the middle of the way out (each a block from its middle): straight on, or round a corner on a quarter circle
// (it turns as it goes, never facing a wall up close), or at a dead end to the middle, round where it stands and
// back, slowing to stop and starting again gently.
// ---------------------------------------------------------------------------
typedef struct
{
    int x, y;                                   // The room, in the map
    int in, out;                                // The ways it faces coming in and going out
} t_Pass;

static t_Pass   pass;
static uint64_t passAt;
static int      passes;

static bool openFrom(int x, int y, int d)
{
    return map[y + dy[d]][x + dx[d]] == 0;
}

// The way out of room (x, y) come into facing in: the right if it is open, else on, else the left, else back.
static int wayOut(int x, int y, int in)
{
    for (int turn = 1; turn >= -2; turn--)
    {
        int d = (in + turn) & 3;
        if (openFrom(x, y, d))
            return d;
    }
    return (in + 2) & 3;
}

static float passUs(const t_Pass *p)
{
    if (p->out == p->in)
        return 2 * 1e6f / SPEED;
    if (p->out == ((p->in + 2) & 3))
        return 2 * 1e6f / SPEED + ROUND_US;
    return PI / 2 * 1e6f / SPEED;
}

static void nextPass(void)
{
    int x = pass.x + 2 * dx[pass.out], y = pass.y + 2 * dy[pass.out];
    pass.in  = pass.out;
    pass.x   = x;
    pass.y   = y;
    pass.out = wayOut(x, y, pass.in);
}

static void startMaze(uint64_t now)
{
    makeMaze();
    pass.x = pass.y = 1;                        // As if come into the corner room from the wall behind it.
    pass.in = openFrom(1, 1, 0) ? 0 : 1;
    pass.out = wayOut(1, 1, pass.in);
    passAt = now;
    passes = 0;
}

// Where it is and the way it looks, us into the pass.
static void pose(float us, float *px, float *py, float *a)
{
    const t_Pass *p = &pass;
    float bx = (float)p->x + 0.5f, by = (float)p->y + 0.5f;          // The room's middle
    float ex = bx - (float)dx[p->in], ey = by - (float)dy[p->in];     // Where the pass starts
    float s  = us * SPEED / 1e6f;                                     // Blocks gone, at the even pace
    float a0 = (float)p->in * (PI / 2);
    if (p->out == p->in)
    {
        *px = ex + s * (float)dx[p->in];
        *py = ey + s * (float)dy[p->in];
        *a  = a0;
    }
    else if (p->out == ((p->in + 2) & 3))       // A dead end: in, round, out.
    {
        float t1 = 1e6f / SPEED;
        if (us < t1)
        {
            float u = us / t1, h = u + u * u - u * u * u;              // Slowing to a stop
            *px = ex + h * (float)dx[p->in];
            *py = ey + h * (float)dy[p->in];
            *a  = a0;
        }
        else if (us < t1 + ROUND_US)
        {
            float u = (us - t1) / ROUND_US;
            *px = bx;
            *py = by;
            *a  = a0 + PI * u * u * (3 - 2 * u);
        }
        else
        {
            float u = (us - t1 - ROUND_US) / t1, h = 2 * u * u - u * u * u;   // Off again
            *px = bx + h * (float)dx[p->out];
            *py = by + h * (float)dy[p->out];
            *a  = a0 + PI;
        }
    }
    else                                        // A corner: a quarter circle about the corner of the wall inside it.
    {
        float turn = p->out == ((p->in + 1) & 3) ? 1.0f : -1.0f;
        float cx = bx - (float)dx[p->in] + (float)dx[p->out], cy = by - (float)dy[p->in] + (float)dy[p->out];
        float th = s, c = nsin(th + PI / 2), sn = nsin(th);
        *px = cx - (float)dx[p->out] * c + (float)dx[p->in] * sn;
        *py = cy - (float)dy[p->out] * c + (float)dy[p->in] * sn;
        *a  = a0 + turn * th;
    }
}

// What ends it: a key pressed or a joystick moved (not the joysticks' selects, nor keys let go).
static bool woken(const uint8_t joyWas[2])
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
    memset(patSent, 0, sizeof(patSent));
    memset(colSent, 0x11, sizeof(colSent));
    for (int y = 0; y < H; y++)
        open[y] = y < H / 2 ? CEILING : FLOOR;

    uint8_t  joyWas[2] = { (uint8_t)joy_get(0), (uint8_t)joy_get(1) };
    uint32_t start = api->millis();
    while (api->millis() - start < 300)             // The key that started it, let go.
    {
        api->idle();
        while (api->key() >= 0)
            ;
    }

    startMaze(api->micros());
    uint64_t showAt = api->micros();                // When the last picture was shown
    int      every = 1, easy = 0;                   // A picture every so many frames
    uint32_t frames = 0, began = api->millis();
    bool     shown = false;
    for (;;)
    {
        if (woken(joyWas))
        {
            char s[64];
            snprintf(s, sizeof(s), "maze: %u frames in %u ms, every %d", (unsigned)frames, (unsigned)(api->millis() - began), every);
            api->log(s);
            return 0;
        }

        // Each picture is drawn for when it will be shown: every frame, or every n if one takes longer.
        uint64_t now = showAt + (uint64_t)every * FRAME_US;
        while ((float)(now - passAt) >= passUs(&pass))  // The rooms passed: the next.
        {
            passAt += (uint64_t)passUs(&pass);
            nextPass();
            if (++passes >= PASSES)
                startMaze(now);
            else if ((float)(now - passAt) > passUs(&pass))    // Far behind: from now.
                passAt = now;
        }
        float px, py, a;
        pose((float)(now - passAt), &px, &py, &a);

        uint64_t t0 = api->micros();
        render(px, py, a);
        toVdp();
        uint64_t drawn = api->micros();
        while (api->micros() + 1500 < now)          // Near the frame's start; then the vertical blank.
            api->idle();
        (void)api->in(VDP_CTRL);                    // An earlier frame's F, gone.
        vdpVblank();
        uint64_t synced = api->micros();
        for (int row = 0; row < 24; row++)          // From the top, the patterns and colours of a row together.
        {
            vdpSend(PATS, pat, patSent, row * 256, row * 256 + 256);
            vdpSend(COLS, col, colSent, row * 256, row * 256 + 256);
        }
        // What a frame takes, drawing and sending: more than the frames given, a frame more; under one less for
        // a while, a frame less.
        uint32_t busy = (uint32_t)((drawn - t0) + (api->micros() - synced));
        if (busy + 1500 > (uint32_t)every * FRAME_US && every < 4)
            every++, easy = 0;
        else if (every > 1 && busy + 3000 < (uint32_t)(every - 1) * FRAME_US && ++easy > 60)
            every--, easy = 0;
        showAt = synced;
        if (!shown)
        {
            vdpReg(1, 0xC2);                        // The display on, 16K, no interrupt: the first picture there.
            shown = true;
        }
        frames++;
    }
}
