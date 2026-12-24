// astboard.c - the board of Asteroids (Atari, 1979), for NabuAst.c: a 6502 at 1.512 MHz, Atari's digital vector generator, and
// latches for the sounds. Nothing of the NABU is in here: it runs alone on a PC too.
// How the board works is as in MAME's asteroid.cpp and avgdvg.cpp (BSD 3-Clause; Brad Oliver, Bernd Wiebelt, Mathis Rosenhauer
// and others).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define AST_CLOCK       1512000                         // The 6502's cycles a second.
#define AST_NMI         6144                            // Its interrupt: 246 a second.
#define AST_SET         0x2800                          // Bytes of the set: 0000 the program (6800-7FFF, at 0800), 2000 the vectors' ROM.
#define AST_VECTORS     1200

#ifndef AST_HOT
#define AST_HOT
#endif

typedef struct { int16_t x0, y0, x1, y1; uint8_t z; } t_AstVec;   // z: 1-15, how bright.
typedef struct { int16_t x, y; uint8_t what; } t_AstChr; // The smallest text and the spare ships are not in the lines, but here:
#define AST_C           37                              // 0-36 a blank, 0-9, A-Z, then these two.
#define AST_SHIP        38
#define AST_CHARS       120

typedef struct
{
    uint8_t  vram[0x2000];                              // 4000-5FFF: a list in RAM, the shapes in ROM at 5000.
    uint8_t  prog[0x2000];                              // 6000-7FFF.
    const uint8_t *rd[128];                             // 256 bytes each, NULL: something else.
    uint8_t       *wr[128];
    uint32_t base;                                      // Cycles until s6Cyc was 0.
    uint32_t nmiAt, busyTill;                           // The next interrupt, and when the vectors are all drawn.
    uint8_t  in0, in1, dsw;                             // Pressed: 1.
    uint8_t  out;                                       // 3200: lamps, RAM banks, coin counters.
    uint8_t  boom, thump, snd[8];                       // 3600, 3A00, 3C00-3C07 (bit 7).
    uint8_t  fired;                                     // Those of snd that came on since the driver looked.
    uint32_t pictures;
    int      count;                                     // The last one's vectors.
    bool     squash;                                    // The text at twice the smallest size is a sixth less high.
    int      chars;
    t_AstVec vec[AST_VECTORS];
    t_AstChr chr[AST_CHARS];
    uint8_t  chrOf[0x400];                              // For a word of the shapes' ROM: 1 + the character that begins there.
} t_Ast;
static t_Ast   ast;
static uint8_t s6Ram[0x400];

static uint8_t astIoRd(uint16_t a);
static void    astIoWr(uint16_t a, uint8_t v);

static inline uint8_t astRd(uint16_t a)
{
    const uint8_t *p = ast.rd[a >> 8 & 127];
    return p != NULL ? p[a & 255] : astIoRd(a & 0x7FFF);
}

static inline void astWr(uint16_t a, uint8_t v)
{
    uint8_t *p = ast.wr[a >> 8 & 127];
    if (p != NULL)
        p[a & 255] = v;
    else
        astIoWr(a & 0x7FFF, v);
}

#define S6_HOT              AST_HOT
#define S6_RD(a)            astRd(a)
#define S6_WR(a, v)         astWr(a, v)
#include "m6502.inl"

// ---------------------------------------------------------------------------
// The vector generator
// ---------------------------------------------------------------------------
static inline uint16_t dvgWord(int a)
{
    return (uint16_t)(ast.vram[(a & 0xFFF) * 2] | ast.vram[(a & 0xFFF) * 2 + 1] << 8);
}

static void dvgChar(int x, int y, int what)
{
    if (ast.chars < AST_CHARS)
        ast.chr[ast.chars++] = (t_AstChr){ (int16_t)x, (int16_t)y, (uint8_t)what };
}

// The whole list at once: the game has just finished it. Its lines go to ast.vec; the time that they take, in cycles, is the result.
static AST_HOT uint32_t dvgRun(void)
{
    int      pc = 0, sp = 0, stack[4] = { 0 }, x = 0, y = 0, scale = 0, quiet = -1, foot = 0, flat = -1;
    uint32_t time = 0;

    ast.count = ast.chars = 0;
    for (int n = 0; n < 4000; n++)
    {
        uint16_t  w = dvgWord(pc++);
        int       op = w >> 12, dx, dy, z, s;
        if (op == 0xC || op == 0xE)                     // A character?
        {
            const int k = (w & 0xC00) == 0x800 ? ast.chrOf[w & 0x3FF] : 0;
            quiet = k != 0 && (scale == 0 || k == 1 + AST_SHIP) ? sp + (op == 0xC) : -1;
            if (quiet >= 0)
                dvgChar(x, y, k - 1);
            flat = k != 0 && scale == 1 && ast.squash ? sp + (op == 0xC) : -1;
            foot = y;
        }
        else if (w == 0xF573 && scale == 0 && dvgWord(pc) == 0xF173 && dvgWord(pc + 1) == 0xF178)
        {
            dvgChar(x, y, AST_C);                       // The (c)'s first lines: it is not in the table.
            quiet = sp;
        }
        time += 5;
        switch (op)
        {
            case 0xA:                                   // Go there, and the scale of what follows.
            {
                uint16_t v = dvgWord(pc++);
                y     = (w & 0x7FF) - (w & 0x800);
                x     = (v & 0x7FF) - (v & 0x800);
                scale = v >> 12;
                time += 4;
                continue;
            }
            case 0xB:
                return time;
            case 0xC:
                stack[sp++ & 3] = pc;
                pc = w & 0xFFF;
                continue;
            case 0xD:
                pc = stack[--sp & 3];
                if (sp < quiet)
                    quiet = -1;
                if (sp < flat)
                    flat = -1;
                continue;
            case 0xE:
                pc = w & 0xFFF;
                continue;
            case 0xF:                                   // A short one.
                dy = w & 0x300;
                dx = (w & 3) << 8;
                if (w & 0x400)
                    dy = -dy;
                if (w & 4)
                    dx = -dx;
                z = w >> 4 & 15;
                s = 2 + (w >> 2 & 2) + (w >> 11 & 1);
                break;
            default:
            {
                uint16_t v = dvgWord(pc++);
                dy = w & 0x3FF;
                dx = v & 0x3FF;
                if (w & 0x400)
                    dy = -dy;
                if (v & 0x400)
                    dx = -dx;
                z = v >> 12;
                s = op;
                time += 4;
                break;
            }
        }
        s = (s + scale) & 15;
        if (s > 9)
            s = -1;
        time += 2u << (s < 0 ? 0 : s);
        dx = dx * 128 >> (9 - s);                       // In 1/128ths, so that the end of many short ones is right.
        dy = dy * 128 >> (9 - s);
        int x1 = x + ((dx + 64) >> 7), y1 = y + ((dy + 64) >> 7);
        if (z != 0 && quiet < 0 && ast.count < AST_VECTORS)
        {
            t_AstVec *v = &ast.vec[ast.count++];
            v->x0 = (int16_t)x;  v->y0 = (int16_t)y;
            v->x1 = (int16_t)x1; v->y1 = (int16_t)y1;
            v->z  = (uint8_t)z;
            if (flat >= 0)
            {
                v->y0 = (int16_t)(foot + (y - foot) * 5 / 6);
                v->y1 = (int16_t)(foot + (y1 - foot) * 5 / 6);
            }
        }
        x = x1;
        y = y1;
    }
    return time;
}

// ---------------------------------------------------------------------------
// The rest of the board
// ---------------------------------------------------------------------------
static inline uint32_t astNow(void)
{
    return ast.base + (uint32_t)s6Cyc;
}

static void astPages(void)
{
    const int swap = ast.out >> 2 & 1;                  // Two players, each with a page.
    for (int i = 0; i < 4; i++)
        ast.rd[i] = ast.wr[i] = s6Ram + ((i < 2 ? i : i ^ swap) << 8);
}

static uint8_t astIoRd(uint16_t a)
{
    switch (a >> 10)
    {
        case 0x2000 >> 10:
        {
            uint8_t in = (uint8_t)((ast.in0 & 0xF8) | ((astNow() & 0x100) ? 2 : 0) | ((int32_t)(ast.busyTill - astNow()) > 0 ? 4 : 0));
            return in >> (a & 7) & 1 ? 0x80 : 0x7F;
        }
        case 0x2400 >> 10:
            return ast.in1 >> (a & 7) & 1 ? 0x80 : 0x7F;
        case 0x2800 >> 10:
            return (uint8_t)(0xFC | (ast.dsw >> (2 * (3 - (a & 3))) & 3));
        default:
            return 0xFF;
    }
}

static void astIoWr(uint16_t a, uint8_t v)
{
    switch (a >> 9)
    {
        case 0x3000 >> 9:                               // A picture: the list in RAM is whole.
            ast.busyTill = astNow() + dvgRun();
            ast.pictures++;
            break;
        case 0x3200 >> 9:
            if ((ast.out ^ v) & 4)
            {
                ast.out = v;
                astPages();
            }
            ast.out = v;
            break;
        case 0x3600 >> 9:
            ast.boom = v;
            break;
        case 0x3A00 >> 9:
            ast.thump = v;
            break;
        case 0x3C00 >> 9:
            if ((v & 0x80) && !(ast.snd[a & 7] & 0x80))
                ast.fired |= (uint8_t)(1 << (a & 7));
            ast.snd[a & 7] = v;
            break;
        default:
            break;
    }
}

// Some cycles of it.
static AST_HOT void astRun(int cycles)
{
    static int owed;
    owed += cycles;
    while (owed > 0)
    {
        int n = (int)(ast.nmiAt - ast.base);
        if (n > owed)
            n = owed;
        s6Cyc = 0;
        if (n > 0)
            s6Run(n);
        n         = s6Cyc;
        owed     -= n;
        ast.base += (uint32_t)n;
        s6Cyc     = 0;
        if ((int32_t)(ast.base - ast.nmiAt) >= 0)
        {
            ast.nmiAt += AST_NMI;
            if (!(ast.in0 & 0x80))                      // Not in the self test.
                s6Nmi = true;
        }
    }
}

static void astStart(const uint8_t *set)
{
    memset(&ast, 0, sizeof(ast));
    memset(s6Ram, 0, sizeof(s6Ram));
    memcpy(ast.prog, set, sizeof(ast.prog));
    memcpy(ast.vram + 0x1000, set + 0x2000, 0x800);
    for (int i = 0; i < 128; i++)
    {
        ast.rd[i] = i >= 0x60 ? ast.prog + ((i - 0x60) << 8) : i >= 0x40 ? ast.vram + ((i - 0x40) << 8) : NULL;
        ast.wr[i] = i >= 0x40 && i < 0x48 ? ast.vram + ((i - 0x40) << 8) : NULL;
    }
    // The table of the characters: 37 calls, 0 and O the same one. A spare ship's shape is just before A's.
    for (int i = 0x800; i < 0xC00 - 37; i++)
    {
        int k = 0;
        while (k < 37 && dvgWord(i + k) >> 10 == 0x32)
            k++;
        if (k == 37 && dvgWord(i + 1) == dvgWord(i + 25))
        {
            for (k = 36; k >= 0; k--)                   // (0, not O.)
                ast.chrOf[dvgWord(i + k) & 0x3FF] = (uint8_t)(1 + k);
            ast.chrOf[(dvgWord(i + 11) - 11) & 0x3FF] = 1 + AST_SHIP;
            break;
        }
    }
    astPages();
    ast.dsw   = 0x84;                                   // English, 3 ships, a coin a game.
    ast.nmiAt = AST_NMI;
    s6Cyc     = 0;
    s6ResetCpu();
}
