// plasma.c - a colour plasma screensaver for the NABU picoZ80 as a native program (.nap). Put it in the menu's
// screensavers/ folder and choose it in the Settings. Four waves, one of them rings round a point that wanders, added
// up and shown as colours that run round a ring. The colours change to others every 20 s. Any key or a joystick moved:
// back to the menu.
//
// How it moves at every frame (60 a second): no pixel is drawn while it runs. Each of the 32 x 24 characters is a
// piece of slope, made once: so high in its middle, so steep across and down, dithered. A frame is only the names.
//  - A TMS9918A: Graphics II, 36 heights x 7 slopes (level, and six ways round) = 252 characters: of what fits in
//    256 the nearest to these waves. Each line of one has two colours, so the 12
//    colours round the ring run into each other within it. 768 bytes a frame. New colours come a few characters a
//    frame, in no order: one picture dissolves into the other.
//  - An F18A or a PICO9918: 8 colours a character (ECM 3) out of 64 of the 4096, and an attribute for each place, with
//    flips: 16 heights x 4 x 4 slopes, 8 palettes of 7 (and black, the border's) that overlap round the ring of 24. 1536 bytes and the 64
//    colours a frame, so the colours fade from one set to the next.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

#define VDP_DATA    0xA0
#define VDP_CTRL    0xA1
#define W           32                          // Characters.
#define H           24

// A TMS9918A's (Graphics II).
#define T_PATS      0x0000                      // R4 = 03h
#define T_COLS      0x2000                      // R3 = FFh
#define T_NAMES     0x3800                      // R2 = 0Eh
#define T_SPRITES   0x3B00                      // R5 = 76h: none
#define T_RING      12                          // Colours round the ring,
#define T_HEIGHTS   36                          // heights,
#define T_SLOPES    7                           // slopes,
#define T_CHARS     (T_HEIGHTS * T_SLOPES)      // and characters.
// An F18A's.
#define F_NAMES     0x0000
#define F_ATTRS     0x0400
#define F_SPRITES   0x0780
#define F_PATS      0x0800                      // 3 planes, 2K each.
#define F_RING      24
#define F_GROUP     (65536 / 8)                 // What one of the 8 palettes is the middle of.
#define F_STEEP     (65536 / F_RING)            // The slope's step: a colour a character.

#define HOLD_MS     20000                       // A set of colours stays,
#define FADE_MS     4000                        // and the next comes in (an F18A).
#define TURN        65536                       // Round the ring, or a wave's length.

static const uint8_t bayer[8][8] = {
    {  0, 32,  8, 40,  2, 34, 10, 42 }, { 48, 16, 56, 24, 50, 18, 58, 26 },
    { 12, 44,  4, 36, 14, 46,  6, 38 }, { 60, 28, 52, 20, 62, 30, 54, 22 },
    {  3, 35, 11, 43,  1, 33,  9, 41 }, { 51, 19, 59, 27, 49, 17, 57, 25 },
    { 15, 47,  7, 39, 13, 45,  5, 37 }, { 63, 31, 55, 23, 61, 29, 53, 21 }
};

// The TMS9918A's sets: its colours round the ring, next to each other what is near in hue or brightness.
static const uint8_t tSets[][T_RING] = {
    {  6,  8,  9, 10, 11,  3,  2, 12,  7,  5,  4, 13 },     // a rainbow
    {  1,  6,  8,  9, 11, 15, 15, 11, 10,  9,  8,  6 },     // fire
    {  1,  4,  5,  7, 15, 15,  7,  5,  4,  4, 13, 13 },     // deep water
    {  4, 13,  9, 11, 15, 14,  7,  5,  4, 13,  9, 13 },     // dusk
    { 12,  2,  3, 11, 10, 11,  3,  2,  7,  5,  7,  2 },     // a wood
};
// The F18A's: six colours round the ring, 0RGB of 8 bits each, what is between them mixed.
static const uint32_t fSets[][6] = {
    { 0xFF2040, 0xFFA000, 0xE8F020, 0x10D060, 0x1080FF, 0xA020F0 },
    { 0x100010, 0x901010, 0xFF5000, 0xFFE040, 0xFFFFD0, 0xC03000 },
    { 0x000830, 0x0040A0, 0x00B0D0, 0xD0FFF0, 0x2080E0, 0x301080 },
    { 0x200850, 0xC02080, 0xFF8060, 0xFFF0B0, 0x50C0D0, 0x3030A0 },
    { 0x001808, 0x108020, 0xB0F030, 0xFFFF90, 0x00A090, 0x004060 },
    { 0xFF10C0, 0x400080, 0x0010A0, 0x00F0FF, 0xF0F0FF, 0x8020FF },
};
#define T_SETS      (int)(sizeof(tSets) / sizeof(tSets[0]))
#define F_SETS      (int)(sizeof(fSets) / sizeof(fSets[0]))

// The slopes across and down, in 1/65536ths of the ring a character: level, and 3300 in six directions.
static const int16_t tSlopes[T_SLOPES][2] = { { 0, 0 }, { 3300, 0 }, { 1650, 2858 }, { -1650, 2858 }, { -3300, 0 }, { -1650, -2858 }, { 1650, -2858 } };

static int16_t  sine[1025];                     // A turn, +-32767.
static int32_t  field[H + 2][W + 2];            // The height at each character's middle, and one round them.
static uint8_t  names[W * H], attrs[W * H];
static uint8_t  order[T_CHARS];                 // The characters in no order.
static uint8_t  pairs[T_CHARS][8];              // Their lines' two places in the ring, the foreground in the top half.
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

static void vdpPut(uint16_t a, const uint8_t *p, int n)
{
    vdpAt(a);
    while (n-- > 0)
        napp->out(VDP_DATA, *p++);
}

// ---------------------------------------------------------------------------
// The field
// ---------------------------------------------------------------------------
static void sineInit(void)                      // Bhaskara's, near enough.
{
    for (int i = 0; i < 512; i++)
    {
        int64_t k = i * (512 - i);
        sine[i]       = (int16_t)(16 * k * 32767 / (5 * 262144 - 4 * k));
        sine[i + 512] = (int16_t)-sine[i];
    }
    sine[1024] = 0;
}

static int32_t sin16(uint32_t a)                // a: TURN a turn.
{
    uint32_t i = (a >> 6) & 1023;
    return sine[i] + (((sine[i + 1] - sine[i]) * (int32_t)(a & 63)) >> 6);
}

static uint32_t root(uint32_t v)
{
    uint32_t r = 0;
    for (uint32_t b = 1u << 30; b != 0; b >>= 2)
    {
        if (v >= r + b)
        {
            v -= r + b;
            r = (r >> 1) + b;
        }
        else
            r >>= 1;
    }
    return r;
}

// A place on a slow wave: ms a turn, from a part of one.
static int32_t slow(uint32_t t, uint32_t ms, uint32_t from)
{
    return sin16((uint32_t)((uint64_t)(t % ms) * TURN / ms) + from);
}

static void fieldAt(uint32_t t, int size)
{
    // The waves' lengths go from 24 to 48 characters and back, each in its own time; their crests move on evenly.
    int32_t ax = 2050 + slow(t, 47000, 0) / 48, ay = 2300 + slow(t, 61000, 9000) / 45;
    int32_t dx = 1300 + slow(t, 53000, 30000) / 60, dy = slow(t, 71000, 20000) / 22;
    uint32_t p1 = t * 8, p2 = t * 11, p3 = t * 6, p4 = t * 13;
    int32_t cx = 16 * 16 + slow(t, 23000, 0) / 130, cy = 12 * 16 + slow(t, 31000, 16000) / 190;     // 1/16 characters
    int32_t wavesX[W + 2], wavesY[H + 2];
    for (int x = 0; x < W + 2; x++)
        wavesX[x] = sin16((uint32_t)((x - 17) * ax) + p1);
    for (int y = 0; y < H + 2; y++)
        wavesY[y] = sin16((uint32_t)((y - 13) * ay) - p2);
    for (int y = 0; y < H + 2; y++)
        for (int x = 0; x < W + 2; x++)
        {
            int32_t qx = x * 16 - 8 - cx, qy = y * 16 - 8 - cy;
            int32_t s  = wavesX[x] + wavesY[y] + sin16((uint32_t)((x - 17) * dx + (y - 13) * dy) + p3)
                       + sin16(root((uint32_t)(qx * qx + qy * qy) << 8) * 9 - p4);
            field[y][x] = (int32_t)(((int64_t)s * size) >> 15) + (int32_t)(t * 5);
        }
}

// ---------------------------------------------------------------------------
// A TMS9918A
// ---------------------------------------------------------------------------
// Character c's lines: the two places next to each other in the ring that are nearest its slope, and which dots are the second's.
static void tChar(int c, uint8_t *pat)
{
    int mid = (c / T_SLOPES * 2 + 1) * TURN / (2 * T_HEIGHTS), gx = tSlopes[c % T_SLOPES][0], gy = tSlopes[c % T_SLOPES][1];
    for (int y = 0; y < 8; y++)
    {
        int row = mid + gy * (2 * y - 7) / 16 + 2 * TURN;
        int at  = row * T_RING / TURN;                          // The line's middle is between this one and the next.
        pat[y]  = 0;
        for (int x = 0; x < 8; x++)
        {
            int v = (int)((int64_t)(row + gx * (2 * x - 7) / 16) * T_RING * 64 / TURN) - at * 64;
            if (v > bayer[y][x])
                pat[y] |= (uint8_t)(0x80 >> x);
        }
        pairs[c][y] = (uint8_t)(((at + 1) % T_RING) << 4 | at % T_RING);
    }
}

static void tColours(int c, int set)
{
    uint8_t b[8];
    for (int y = 0; y < 8; y++)
        b[y] = (uint8_t)(tSets[set][pairs[c][y] >> 4] << 4 | tSets[set][pairs[c][y] & 15]);
    for (int third = 0; third < 3; third++)
        vdpPut((uint16_t)(T_COLS + third * 2048 + c * 8), b, 8);
}

static void tStart(int set)
{
    static const uint8_t regs[8] = { 0x02, 0x80, T_NAMES / 0x400, 0xFF, 0x03, T_SPRITES / 0x80, 0x03, 0x01 };
    for (int r = 0; r < 8; r++)                 // Graphics II, the display off while it is set up.
        vdpReg(r, regs[r]);
    for (int c = 0; c < T_CHARS; c++)
    {
        uint8_t pat[8];
        tChar(c, pat);
        for (int third = 0; third < 3; third++)
            vdpPut((uint16_t)(T_PATS + third * 2048 + c * 8), pat, 8);
        tColours(c, set);
        order[c] = (uint8_t)c;
    }
    for (int i = T_CHARS - 1; i > 0; i--)
    {
        int     j = (int)(rnd() % (uint32_t)(i + 1));
        uint8_t k = order[i];
        order[i] = order[j];
        order[j] = k;
    }
    vdpAt(T_SPRITES);
    napp->out(VDP_DATA, 0xD0);
}

static int tSlope(int32_t gx, int32_t gy)       // The nearest.
{
    int     best = 0;
    int32_t least = INT32_MAX;
    for (int i = 0; i < T_SLOPES; i++)
    {
        int32_t dx = (gx - tSlopes[i][0]) >> 2, dy = (gy - tSlopes[i][1]) >> 2, d = dx * dx + dy * dy;
        if (d < least)
        {
            least = d;
            best  = i;
        }
    }
    return best;
}

static void tPicture(void)
{
    uint8_t *n = names;
    for (int y = 1; y <= H; y++)
        for (int x = 1; x <= W; x++)
        {
            int h = (int)((uint32_t)(field[y][x] & (TURN - 1)) * T_HEIGHTS / TURN);
            *n++ = (uint8_t)(h * T_SLOPES + tSlope((field[y][x + 1] - field[y][x - 1]) / 2, (field[y + 1][x] - field[y - 1][x]) / 2));
        }
}

// ---------------------------------------------------------------------------
// An F18A or a PICO9918
// ---------------------------------------------------------------------------
// Palette p's colour i is the ring's 3p - 3 + i: a character's middle is between its colours 3 and 6. Colour 0 is black and no
// dot's: the border is palette 0's.
static void fStart(void)
{
    vdpReg(57, 0x1C);                           // Unlocked; the firmware puts all of it back after the program.
    vdpReg(57, 0x1C);
    vdpReg(1, 0x80);                            // The display off.
    static const uint8_t regs[][2] = {
        { 50, 0x00 }, { 15, 0 }, { 48, 1 }, { 0, 0 }, { 2, F_NAMES >> 10 }, { 3, F_ATTRS >> 6 }, { 4, F_PATS >> 11 },
        { 5, F_SPRITES >> 7 }, { 6, 0 }, { 7, 0 }, { 24, 0 }, { 25, 0 }, { 26, 0 }, { 27, 0 }, { 28, 0 }, { 29, 0 }, { 31, 0 },
        { 49, 0x30 },                           // 8 colours a character,
        { 50, 0x02 },                           // an attribute for each place.
    };
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
        vdpReg(regs[i][0], regs[i][1]);
    for (int plane = 0; plane < 3; plane++)
    {
        vdpAt((uint16_t)(F_PATS + plane * 2048));
        for (int c = 0; c < 256; c++)
            for (int y = 0; y < 8; y++)
            {
                uint8_t b = 0;
                for (int x = 0; x < 8; x++)
                {
                    int v = 3 * 64 + ((c >> 4) * 2 + 1) * 3 * 64 / 32               // 1/64 colours
                          + (c & 3) * (2 * x - 7) * 4 + (c >> 2 & 3) * (2 * y - 7) * 4 + bayer[y][x];
                    v = v < 64 ? 1 : v > 7 * 64 ? 7 : v >> 6;
                    b = (uint8_t)(b << 1 | (v >> plane & 1));
                }
                napp->out(VDP_DATA, b);
            }
    }
    vdpAt(F_SPRITES);
    napp->out(VDP_DATA, 0xD0);
}

static int fSlope(int32_t g)                    // Of g >= 0: 0-3.
{
    g = (g + F_STEEP / 2) / F_STEEP;
    return g > 3 ? 3 : (int)g;
}

static void fPicture(void)
{
    for (int i = 0, y = 1; y <= H; y++)
        for (int x = 1; x <= W; x++, i++)
        {
            int     h  = field[y][x] & (TURN - 1);
            int32_t gx = (field[y][x + 1] - field[y][x - 1]) / 2, gy = (field[y + 1][x] - field[y - 1][x]) / 2;
            names[i] = (uint8_t)((h % F_GROUP * 16 / F_GROUP) << 4 | fSlope(gy < 0 ? -gy : gy) << 2 | fSlope(gx < 0 ? -gx : gx));
            attrs[i] = (uint8_t)((gx < 0 ? 0x40 : 0) | (gy < 0 ? 0x20 : 0) | (h / F_GROUP) << 1);
        }
}

// The ring's colour i of a set, 8 bits a part.
static int fPart(int set, int i, int shift)
{
    int k = i / 4, f = i % 4;
    return ((int)(fSets[set][k] >> shift & 255) * (4 - f) + (int)(fSets[set][(k + 1) % 6] >> shift & 255) * f) / 4;
}

// The colours, by of 256 parts the next set's.
static void fColours(int set, int next, int by, uint8_t *pal)
{
    uint16_t ring[F_RING];
    for (int i = 0; i < F_RING; i++)
    {
        ring[i] = 0;
        for (int shift = 16; shift >= 0; shift -= 8)
        {
            int v = (fPart(set, i, shift) * (256 - by) + fPart(next, i, shift) * by) / 256;
            ring[i] = (uint16_t)(ring[i] << 4 | (v * 15 + 127) / 255);
        }
    }
    for (int i = 0; i < 64; i++)
    {
        uint16_t c = (i & 7) == 0 ? 0 : ring[((i >> 3) * 3 - 3 + (i & 7) + F_RING) % F_RING];
        pal[i * 2]     = (uint8_t)(c >> 8);
        pal[i * 2 + 1] = (uint8_t)c;
    }
}

// ---------------------------------------------------------------------------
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

static int other(int set, int sets)             // Another one.
{
    return (set + 1 + (int)(rnd() % (uint32_t)(sets - 1))) % sets;
}

NAPP_MAIN
{
    napp_init(api);
    seed = (uint32_t)api->micros() | 1;
    for (int i = 0; i < 8; i++)
        (void)rnd();
    bool more = api->vdp != NAPP_VDP_TMS;
    int  sets = more ? F_SETS : T_SETS, set = (int)(rnd() % (uint32_t)sets), next = other(set, sets), done = 0;

    sineInit();
    (void)api->in(VDP_CTRL);
    if (more)
        fStart();
    else
        tStart(set);

    uint8_t  joyWas[2] = { (uint8_t)joy_get(0), (uint8_t)joy_get(1) }, pal[128];
    uint32_t start = api->millis(), since = start, from = rnd() % 1000000, frames = 0, most = 0;
    for (bool on = false;; on = true)
    {
        api->idle();
        uint32_t now = api->millis();
        if (now - start < 300)                          // The key that started it, let go.
            while (api->key() >= 0)
                ;
        else if (woken(joyWas))
            break;

        uint32_t t0 = (uint32_t)api->micros();
        fieldAt(from + (now - start), more ? 13500 : 10500);
        uint32_t age = now - since;
        if (more)
        {
            fPicture();
            int by = age < HOLD_MS ? 0 : (int)((age - HOLD_MS) * 256 / FADE_MS);
            if (by >= 256)
            {
                set   = next;
                next  = other(set, sets);
                since = now;
                by    = 0;
            }
            fColours(set, next, by, pal);
        }
        else
            tPicture();
        uint32_t took = (uint32_t)api->micros() - t0;
        most = took > most ? took : most;

        // The picture's end, then the frame, ahead of the next one's beam.
        (void)api->in(VDP_CTRL);
        uint32_t wait = (uint32_t)api->micros();
        while (!(api->in(VDP_CTRL) & 0x80) && (uint32_t)api->micros() - wait < 20000)
            api->idle();
        if (more)
        {
            vdpReg(47, 0xC0);
            for (int i = 0; i < 128; i++)
                api->out(VDP_DATA, pal[i]);
            vdpReg(47, 0);
            vdpPut(F_NAMES, names, W * H);
            vdpPut(F_ATTRS, attrs, W * H);
        }
        else
        {
            vdpPut(T_NAMES, names, W * H);
            if (age >= HOLD_MS)
                for (int i = 0; i < 2 && done < T_CHARS; i++)
                    tColours(order[done++], next);
            if (done == T_CHARS)
            {
                set   = next;
                next  = other(set, sets);
                since = now;
                done  = 0;
            }
        }
        if (!on)
            vdpReg(1, more ? 0xC0 : 0xC2);              // The display on, no interrupt: the first picture is there.
        frames++;
    }
    char     line[100];
    uint32_t ms = api->millis() - start;
    snprintf(line, sizeof(line), "Plasma: %u frames in %u ms, at most %u us to work one out", (unsigned)frames, (unsigned)ms, (unsigned)most);
    api->log(line);
    return 0;
}
