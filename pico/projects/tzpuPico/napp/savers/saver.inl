// saver.inl - what the newer screensavers share (mandel, life, pipes, mystify, toasters, fishtank): the VDP in Graphics II,
// a copy of what it has so that only the bytes that change are sent, an even pace, and what ends them.
// The picture goes out from the top at the start of the vertical blank, so that no half of it is seen and nothing flickers.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

#define VDP_DATA    0xA0
#define VDP_CTRL    0xA1
#define PATS        0x0000                      // Graphics II: the patterns, 6K (R4 = 03h)
#define SPRPATS     0x1800                      // the sprites' patterns, 2K (R6 = 03h)
#define COLS        0x2000                      // the colours, 6K (R3 = FFh)
#define NAMES       0x3800                      // the names, 768 (R2 = 0Eh)
#define SPRITES     0x3B00                      // the sprites' table (R5 = 76h)
#define BYTES       6144
#define W           256
#define H           192
#define FRAME_US    16683                       // A frame, NTSC.
#define PI          3.14159265f

static uint8_t  pat[BYTES], col[BYTES];         // What the VDP is to have (each 8 dots: foreground << 4 | background),
static uint8_t  patSent[BYTES], colSent[BYTES]; // and what it has.
static bool     more;                           // An F18A or a PICO9918: colours of our own.
static uint32_t seed;
static uint8_t  svJoy[2];
static uint32_t svBegan, svFrames, svMost;
static uint64_t svAt;
#ifdef NAPP_HOST                                // The PC build takes no time for them: how many bytes a picture sends.
static uint32_t svOut, svOutMost, svOutAll;
#define SENT(n)     (svOut += (uint32_t)(n))
#else
#define SENT(n)     ((void)0)
#endif

// The byte of 8 dots x / 8 across, line y.
#define AT(x, y)    ((((y) >> 3) << 8) + (((x) >> 3) << 3) + ((y) & 7))

static const uint8_t bayer[8][8] = {
    {  0, 32,  8, 40,  2, 34, 10, 42 }, { 48, 16, 56, 24, 50, 18, 58, 26 },
    { 12, 44,  4, 36, 14, 46,  6, 38 }, { 60, 28, 52, 20, 62, 30, 54, 22 },
    {  3, 35, 11, 43,  1, 33,  9, 41 }, { 51, 19, 59, 27, 49, 17, 57, 25 },
    { 15, 47,  7, 39, 13, 45,  5, 37 }, { 63, 31, 55, 23, 61, 29, 53, 21 }
};

static inline uint32_t rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static inline int rnds(int n)                   // 0 to n - 1.
{
    return (int)((rnd() >> 8) % (uint32_t)n);
}

static inline float rndf(float a, float b)      // Between a and b.
{
    return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f;
}

// sin x: folded into -pi/2..pi/2, then its series.
static inline float nsin(float x)
{
    x -= 2 * PI * (float)(int)(x / (2 * PI));
    if (x > PI)
        x -= 2 * PI;
    else if (x < -PI)
        x += 2 * PI;
    if (x > PI / 2)
        x = PI - x;
    else if (x < -PI / 2)
        x = -PI - x;
    float x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
}

static inline void vdpReg(int r, uint8_t v)
{
    napp->out(VDP_CTRL, v);
    napp->out(VDP_CTRL, (uint8_t)(0x80 | r));
}

static inline void vdpAt(uint16_t a)            // To write from a.
{
    SENT(2);
    napp->out(VDP_CTRL, (uint8_t)a);
    napp->out(VDP_CTRL, (uint8_t)(0x40 | (a >> 8)));
}

static inline void vdpFill(uint16_t a, uint8_t v, int n)
{
    vdpAt(a);
    SENT(n);
    while (n-- > 0)
        napp->out(VDP_DATA, v);
}

static inline void vdpPut(uint16_t a, const uint8_t *p, int n)
{
    vdpAt(a);
    SENT(n);
    while (n-- > 0)
        napp->out(VDP_DATA, *p++);
}

// What differs from what the VDP has in [from, to): runs, a gap of one or two bytes sent again (a new address is two
// writes too).
static inline void vdpSend(uint16_t base, const uint8_t *want, uint8_t *sent, int from, int to)
{
    for (int i = from; i < to;)
    {
        if (want[i] == sent[i])
        {
            i++;
            continue;
        }
        vdpAt((uint16_t)(base + i));
        int first = i;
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
        SENT(i - first);
        (void)first;
    }
}

// The picture's changes, from the top: a row's colours and patterns together. A byte with no dot, or all of them, shows
// one of its two colours: the other stays as the VDP has it.
static inline void svSend(void)
{
    for (int row = 0; row < 24; row++)
    {
        int a = row * 256;
        for (int i = a; i < a + 256; i++)
            if (pat[i] == 0)
                col[i] = (uint8_t)((colSent[i] & 0xF0) | (col[i] & 0x0F));
            else if (pat[i] == 0xFF)
                col[i] = (uint8_t)((colSent[i] & 0x0F) | (col[i] & 0xF0));
        vdpSend(COLS, col, colSent, a, a + 256);
        vdpSend(PATS, pat, patSent, a, a + 256);
    }
}

// An F18A's or a PICO9918's colours from first: 0RGB, 4 bits each.
static inline void svPalette(int first, const uint16_t *rgb, int n)
{
    vdpReg(47, (uint8_t)(0xC0 | first));
    for (int i = 0; i < n; i++)
    {
        napp->out(VDP_DATA, (uint8_t)(rgb[i] >> 8));
        napp->out(VDP_DATA, (uint8_t)rgb[i]);
    }
    vdpReg(47, 0);
}

// First thing in the program: the VDP in Graphics II, black, the display off.
static void svInit(const t_NappApi *api)
{
    napp_init(api);
    // Its clock starts with the program: the time of day, and what was in the memory, make each start another one.
    uint64_t day = 0;
    if (NAPP_HAS(api, time))
        (void)api->time(&day, NULL);
    seed = (uint32_t)api->micros() ^ (uint32_t)day * 2654435761u;
    for (int i = 0; i < 4096; i++)
        seed = (seed ^ api->mem[i]) * 16777619u;
    seed |= 1;
    for (int i = 0; i < 8; i++)
        (void)rnd();
    more = api->vdp != NAPP_VDP_TMS;
    (void)api->in(VDP_CTRL);
    if (more)                                   // As a TMS9918A, its own registers open: as the menu left it, 80 columns
    {                                           // maybe. A TMS9918A has no such registers. The firmware puts all of it
        vdpReg(57, 0x1C);                       // back after the program.
        vdpReg(57, 0x1C);
        vdpReg(1, 0x80);
        static const uint8_t ext[][2] = { { 50, 0 }, { 49, 0 }, { 15, 0 }, { 48, 1 }, { 24, 0 }, { 25, 0 }, { 26, 0 }, { 27, 0 },
                                          { 28, 0 }, { 29, 0 }, { 31, 0 } };
        for (unsigned i = 0; i < sizeof(ext) / sizeof(ext[0]); i++)
            vdpReg(ext[i][0], ext[i][1]);
    }
    static const uint8_t regs[8] = { 0x02, 0x80, NAMES / 0x400, 0xFF, 0x03, SPRITES / 0x80, SPRPATS / 0x800, 0x01 };
    for (int r = 0; r < 8; r++)
        vdpReg(r, regs[r]);
    if (more)
        vdpReg(7, 0);                           // The border: our colour 0, black.
    vdpFill(PATS, 0, BYTES);
    vdpFill(COLS, more ? 0x00 : 0x11, BYTES);
    vdpAt(NAMES);
    for (int i = 0; i < 768; i++)
        api->out(VDP_DATA, (uint8_t)i);
    vdpFill(SPRITES, 0xD0, 1);
    memset(pat, 0, BYTES);
    memset(patSent, 0, BYTES);
    memset(col, more ? 0x00 : 0x11, BYTES);
    memset(colSent, more ? 0x00 : 0x11, BYTES);
    svJoy[0] = (uint8_t)joy_get(0);
    svJoy[1] = (uint8_t)joy_get(1);
    svBegan  = api->millis();
    svFrames = 0;
    svMost   = 0;
    svAt     = api->micros();
}

static inline void svShow(void)                 // The display on, 16K, no interrupt, sprites of 16 x 16.
{
    vdpReg(1, 0xC2);
}

// Is it to end: a key pressed or a joystick moved (not the joysticks' selects, nor keys let go)? Not in the first 0.3 s:
// that is the key that started it.
static bool svWoken(void)
{
    napp->idle();
    bool early = napp->millis() - svBegan < 300;
    for (int b; (b = napp->key()) >= 0;)
    {
        if (early)
            continue;
        if (b < 0x80 || (b >= 0xE0 && b < 0xF0))
            return true;
        if (b >= 0xA0 && b < 0xC0 && (b & 0x1F) != 0)
            return true;
    }
    for (int n = 0; n < 2; n++)
    {
        uint8_t j = (uint8_t)joy_get(n);
        if (early)
            svJoy[n] = j;
        else if (j != svJoy[n])
            return true;
    }
    return false;
}

// Waits for the start of a vertical blank, every frames after the last one it waited for or as soon after as it can: how
// many frames it was (8 at most), for what moves to move by.
static int svSync(int every)
{
    uint64_t last = svAt, due = last + (uint64_t)every * FRAME_US;
    uint32_t busy = (uint32_t)(napp->micros() - last);
    if (svFrames > 2 && busy > svMost)
        svMost = busy;
#ifdef NAPP_HOST
    if (svFrames > 2)
    {
        svOutAll += svOut;
        if (svOut > svOutMost)
            svOutMost = svOut;
    }
    svOut = 0;
#endif
    while (napp->micros() + 3000 < due)
        napp->idle();
    (void)napp->in(VDP_CTRL);                   // An earlier frame's flag, gone.
    uint32_t start = napp->millis();
    while (!(napp->in(VDP_CTRL) & 0x80) && napp->millis() - start < 20)
        napp->idle();
    svAt = napp->micros();
    svFrames++;
    int n = (int)((svAt - last + FRAME_US / 2) / FRAME_US);
    return n < 1 ? 1 : n > 8 ? 8 : n;
}

static int svEnd(const char *name)
{
    char     s[100];
    uint32_t ms = napp->millis() - svBegan;
    snprintf(s, sizeof(s), "%s: %u pictures in %u ms, at most %u us for one", name, (unsigned)svFrames, (unsigned)ms, (unsigned)svMost);
    napp->log(s);
#ifdef NAPP_HOST
    snprintf(s, sizeof(s), "%s: %u bytes sent a picture, at most %u", name, (unsigned)(svFrames ? svOutAll / svFrames : 0), (unsigned)svOutMost);
    napp->log(s);
#endif
    return 0;
}
