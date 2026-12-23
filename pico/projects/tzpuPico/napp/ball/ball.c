// ball.c - a checkered ball that bounces and spins in a room, for the NABU picoZ80 as a native program (.nap), a screensaver:
// put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to the menu.
// The idea is an old one; the ball, the room and the code are this program's own, worked out when it starts.
//
//  - An F18A or a PICO9918: 25 sprites of 7 colours and 5 for the shadow, 60 pictures a second. The ball is drawn anew
//    for each, its squares' edges in colours between red and white: they move by less than a dot. Its patterns go to
//    the set that is not shown, and the sprites change to it in the blank.
//  - A TMS9918A: drawn in Graphics II, a smaller ball, 30 a second; only what changes is sent.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"
#include "savers/art.inl"

#define BIG         80                          // The ball, dots across: with sprites,
#define SMALL       64                          // and drawn.
#define SHADE_H     16                          // Its shadow, as wide as it.
#define FLOOR       152                         // The line where the floor starts,
#define GROUND      182                         // and the one the ball touches.
#define F_PATS      0x0800                      // An F18A's sprite patterns, three planes 2K apart: the ball's two sets of 25,
#define SHADES      50                          // then the shadow's 5.
#define SPEED       0.5f                        // Dots a frame: 1 every second one, never an uneven step.
#define BOUNCE      120                         // Frames.
#define SPIN        3                           // A frame, of 256 for two squares: about 1/3 dot in the middle.

static uint8_t ball[BIG * BIG];                 // Round it, 0-255 for two squares (the odd rows' half on); 0 for none is in
static uint8_t in[BIG * BIG];                   // here: 0 nothing, 1 ball, 2 its edge in the shade.
static uint8_t room[BYTES], roomCol[BYTES];
static uint8_t canvas[BIG * BIG], shade[SHADE_H * BIG];

static float root(float v)
{
    return v <= 0 ? 0 : __builtin_sqrtf(v);
}

static float arc(float y, float x)              // The angle of (x, y), x >= 0.
{
    float a = y < 0 ? -y : y;
    bool  steep = a > x;
    float t = steep ? x / a : x > 0 ? a / x : 0, q = t * t;
    float r = t * (0.999866f + q * (-0.3302995f + q * (0.180141f + q * (-0.085133f + q * 0.0208351f))));
    if (steep)
        r = PI / 2 - r;
    return y < 0 ? -r : r;
}

// The ball of d dots, its axis leaning: eight rows of squares, sixteen round it.
static void ballMake(int d)
{
    float r = (float)d / 2, ca = nsin(PI / 2 + 0.29f), sa = nsin(0.29f);
    for (int y = 0; y < d; y++)
        for (int x = 0; x < d; x++)
        {
            float dx = ((float)x + 0.5f - r) / r, dy = ((float)y + 0.5f - r) / r, rr = dx * dx + dy * dy;
            int   i  = y * d + x;
            in[i] = 0;
            if (rr > 1)
                continue;
            float u = dx * ca + dy * sa, v = dy * ca - dx * sa, z = root(1 - rr);
            float lat = arc(v, root(1 - v * v)) + PI / 2, lon = arc(u, z) + PI;
            int   row = (int)(lat * 8 / PI);
            ball[i] = (uint8_t)((int)(lon * 256 * 4 / PI) + (row & 1) * 128);
            float ex = dx + 0.05f, ey = dy + 0.05f;                 // The light is from the top left.
            in[i] = ex * ex + ey * ey > 1 ? 2 : 1;
        }
}

static bool wallLine(int x, int y)
{
    return (x & 15) == 0 || x == W - 1 || (y & 15) == 8 || y == FLOOR - 1;
}

static bool floorLine(int x, int y)             // Lines that come nearer: away from the middle, and further apart.
{
    int k = y - FLOOR;
    if (k == 5 || k == 13 || k == 24 || k == 38)
        return true;
    float mid = (float)x + 0.5f - W / 2, near = 1 + (float)k * 0.022f, next = near + 0.022f, half = 0.5f / near;
    float w = mid / near + 256, down = mid / next + 256;            // Across the floor, here and a line down: no gaps where
    int   a = (int)(w - half + 0.5f) / 16, b = (int)(w + half + 0.5f) / 16;     // it leans.
    return a != b || (int)(w + 0.5f) / 16 != (int)(down + 0.5f) / 16;
}

static void roomMake(void)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            int a = AT(x, y);
            if (y < FLOOR ? wallLine(x, y) : floorLine(x, y))
                room[a] |= (uint8_t)(0x80 >> (x & 7));
            roomCol[a] = y < FLOOR ? 0x54 : 0xFE;                   // A TMS9918A's: blues, and white on grey.
        }
}

// The room as characters: the wall's, then from the next eight the floor's, which have colours of their own.
static void roomChars(void)
{
    static uint8_t name[768];
    int n = 0, floorAt = 0;
    for (int i = 0; i < 768; i++)
    {
        if (i == FLOOR / 8 * 32)
            floorAt = n = (n + 7) & ~7;
        int k = i < FLOOR / 8 * 32 ? 0 : floorAt;
        while (k < n && memcmp(&pat[k * 8], &room[i * 8], 8) != 0)  // (pat: not used for anything else here.)
            k++;
        if (k == n && n < 256)
            memcpy(&pat[n++ * 8], &room[i * 8], 8);
        name[i] = (uint8_t)(k < 256 ? k : floorAt);
    }
    vdpPut(PATS, pat, n * 8);
    vdpPut(NAMES, name, 768);
    vdpAt(NAMES + 0x3C0);
    for (int i = 0; i < 32; i++)
        napp->out(VDP_DATA, i * 8 < floorAt ? 0x21 : 0x43);
}

static void planes(const t_Canvas *c, int sprites, int to)
{
    for (int plane = 0; plane < 3; plane++)
    {
        uint8_t o[32];
        vdpAt((uint16_t)(F_PATS + plane * 0x800 + to * 32));
        SENT(sprites * 32);
        for (int q = 0; q < sprites; q++)
        {
            plane16(c, q % 5 * 16, q / 5 * 16, plane, o);
            for (int i = 0; i < 32; i++)
                napp->out(VDP_DATA, o[i]);
        }
    }
}

static void shadowMake(void)
{
    t_Canvas s = { shade, BIG, SHADE_H };
    oval(&s, BIG / 2, SHADE_H / 2, BIG / 2 - 2, SHADE_H / 2 - 1, 1);
    for (int i = 0; i < BIG * SHADE_H; i++)
        if (i / BIG & 1)                        // Every second line: the floor is seen in it, and it does not shimmer as
            shade[i] = 0;                       // it moves across (as every second dot does).
    planes(&s, 5, SHADES);
}

// The ball as it has turned (0-255), into one of its two sets. Colours 1 red to 5 white, 3 between them where the edge of a
// square is in the middle of the dot; 7 its own edge in the shade.
static void ballDraw(uint8_t turn, int set)
{
    static uint8_t shadeOf[256];
    if (shadeOf[0] == 0)
        for (int i = 0; i < 256; i++)
        {
            int e = i < 64 ? i : i < 192 ? 128 - i : i - 256;       // How far into the red from its nearest edge, 8 a dot.
            e = 3 - (e >= 0 ? (e + 1) / 2 : -((1 - e) / 2));
            shadeOf[i] = (uint8_t)(e < 1 ? 1 : e > 5 ? 5 : e);
        }
    for (int i = 0; i < BIG * BIG; i++)
        canvas[i] = in[i] == 0 ? 0 : in[i] == 2 ? 7 : shadeOf[(uint8_t)(ball[i] + turn)];
    t_Canvas b = { canvas, BIG, BIG };
    planes(&b, 25, set * 25);
}

// A TMS9918A's picture: the room, the shadow on it, the ball. Eight dots have two colours: at the ball's edge those are the
// room's and the one most of the ball's dots have.
static void draw(int bx, int by, int sx, uint8_t t)
{
    memcpy(pat, room, BYTES);
    memcpy(col, roomCol, BYTES);
    for (int r = 0; r < 12; r++)
    {
        float dy = ((float)r + 0.5f - 6) / 6;
        int   half = (int)(root(1 - dy * dy) * (SMALL / 2 - 2)), y = GROUND - 6 + r;
        for (int x = sx + SMALL / 2 - half; x < sx + SMALL / 2 + half; x++)
            if (x >= 0 && x < W)
            {
                int a = AT(x, y);
                if (col[a] != 0x1E)
                {
                    col[a] = 0x1E;
                    pat[a] = 0;
                }
                pat[a] |= (uint8_t)(0x80 >> (x & 7));
            }
    }
    for (int y = 0; y < SMALL; y++)
    {
        int yy = by + y;
        if (yy < 0 || yy >= H)
            continue;
        for (int cell = bx & ~7; cell < bx + SMALL; cell += 8)
        {
            uint8_t red = 0, white = 0;
            int     nr = 0, nw = 0;
            for (int i = 0; i < 8; i++)
            {
                int x = cell + i - bx;
                if (x < 0 || x >= SMALL || in[y * SMALL + x] == 0)
                    continue;
                if ((uint8_t)(ball[y * SMALL + x] + t) < 128)
                {
                    red |= (uint8_t)(0x80 >> i);
                    nr++;
                }
                else
                {
                    white |= (uint8_t)(0x80 >> i);
                    nw++;
                }
            }
            if (nr + nw == 0 || cell < 0 || cell >= W)
                continue;
            int a = AT(cell, yy);
            if (nr + nw == 8)
            {
                pat[a] = red;
                col[a] = 0x8F;
            }
            else
            {
                pat[a] = red | white;
                col[a] = (uint8_t)((nr >= nw ? 0x80 : 0xF0) | (col[a] & 0x0F));
            }
        }
    }
}

NAPP_MAIN
{
    svInit(api);
    int d = more ? BIG : SMALL;
    ballMake(d);
    roomMake();
    if (more)
    {
        static const uint16_t rgb[5] = { 0x000, 0x113, 0x35A, 0x334, 0x779 }, dark[2] = { 0x711, 0x000 },
                              ballRgb[5] = { 0xE22, 0xE55, 0xE88, 0xFCC, 0xFFF };
        svPalette(0, rgb, 5);
        svPalette(17, ballRgb, 5);
        svPalette(23, dark, 1);
        svPalette(25, dark + 1, 1);
        static const uint8_t regs[][2] = { { 0, 0 }, { 3, (NAMES + 0x3C0) / 64 }, { 4, 0 }, { 6, F_PATS / 0x800 }, { 29, 0 }, { 30, 31 }, { 49, 0x03 } };
        for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)   // Graphics I.
            vdpReg(regs[i][0], regs[i][1]);
        roomChars();
        shadowMake();
    }

    static uint8_t sat[32 * 4];
    float x = rndf(0, (float)(W - d)), dx = rnd() & 256 ? SPEED : -SPEED;
    float fall = BOUNCE, t = rndf(0, BOUNCE), high = (float)(GROUND - d - 6);   // A bounce's frames, and how high it is.
    int   n = 1, turn = 0, set = 0;
    while (!svWoken())
    {
        x += dx * (float)n;
        if (x < 0 || x > (float)(W - d))        // Off the wall, and it spins the other way.
        {
            x  = x < 0 ? 0 : (float)(W - d);
            dx = -dx;
        }
        t += (float)n;
        if (t >= fall)
            t -= fall;
        turn = (turn + (dx > 0 ? -SPIN : SPIN) * n) & 255;
        float half = 2 * t / fall - 1, up = high * (1 - half * half);
        int   bx = (int)x, by = GROUND - d - (int)(up + 0.5f), sx = bx + (int)(up * 0.12f);
        if (more)
        {
            uint8_t *s = sat;
            set ^= 1;
            ballDraw((uint8_t)turn, set);
            for (int q = 0; q < 25; q++)
                s = spriteAt(s, bx + q % 5 * 16, by + q / 5 * 16, (uint8_t)((set * 25 + q) * 4), 2 * 2);
            for (int q = 0; q < 5; q++)
                s = spriteAt(s, sx + q * 16, GROUND - SHADE_H / 2, (uint8_t)((SHADES + q) * 4), 3 * 2);
            *s = 0xD0;
        }
        else
            draw(bx, by, sx, (uint8_t)turn);
        n = svSync(more ? 1 : 2);
        if (more)
            vdpPut(SPRITES, sat, 30 * 4 + 1);
        else
            svSend();
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Checkered Ball");
}
