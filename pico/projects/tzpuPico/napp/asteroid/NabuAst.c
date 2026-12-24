/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuAst.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Asteroids, the arcade game, on any VDP and the AY
//
//                  The board is astboard.c. The programs and shapes come from the user's own MAME set.
//                  The picture: its lines, drawn in a bitmap of 256 x 192 that the VDP shows in Graphics II; the bytes that
//                  differ are sent all the time, at the pace of a TMS9918 (as NabuVec.c does). The smallest text, the spare ships
//                  and the shots would be blurs at that size: they are drawn from a font of our own.
//                  Sound: the arcade's is made by circuits, one for each. Here: tones as measured from MAME's, and for the
//                  explosions and the thrust a tone that is never the same for long, a low noise.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#include "napp_fw.h"
#undef BRANCH
#include "NabuZip.inl"

#define AST_HOT         __attribute__((section(".time_critical.ast")))
#ifdef NABU_HOST
#undef AST_HOT
#define AST_HOT
#endif
#include "asteroid/astboard.c"

#define ASCR_BYTES      6144
#define ASCR_COLOURS    0x2000
#define ASCR_NAMES      0x1800
#define AST_STEPS       6                               // A line's: a byte for the VDP after each.
#define AST_LINES       262
#define AST_BYTE_US     8                               // A TMS9918's slowest.
#define AST_FRAME_US    16688
#define AST_TINTS       5

static bool     astOn;
static uint8_t  wantPat[ASCR_BYTES], wantCol[ASCR_BYTES];   // The picture to be.
static uint8_t  vramPat[ASCR_BYTES], vramCol[ASCR_BYTES];   // What the VDP has.
static bool     astDirty;                               // They may differ.
static uint16_t astAt, astRunN;                         // Where they are compared, the bytes to go of this run.
static bool     astRunCol;
static uint8_t  astHead[2], astHeads;                   // The address, when it is not sent yet.
static uint32_t astShown, astLate, astFrac;             // The picture drawn last, frames with another since.
static int      astY;
static uint8_t  astTint;
static int      astLow;                                 // Rev 1 has its variables a byte lower.
#ifndef NABU_HOST
static uint64_t astByteAt, astBase;
static uint32_t astBaseLine;
static struct { uint32_t at, n, pics; } astProf;
#endif

#define AST_PLAYERS     s6Ram[0x1C - astLow]            // In this game; 0: its show.
#define AST_CREDITS     s6Ram[0x70 - astLow]
#define AST_INITIALS    (AST_PLAYERS == 0 && (!(s6Ram[0x32 - astLow] & 0x80) || !(s6Ram[0x33 - astLow] & 0x80)))

// ---------------------------------------------------------------------------
// The set
// ---------------------------------------------------------------------------
typedef struct { const char *name; uint32_t crc; uint16_t at; } t_AstFile;
#define AST_VERS        3
static const t_AstFile astFiles[AST_VERS][4] =
{
    { { "035145-04e.ef2", 0xB503EAF7, 0x0800 }, { "035144-04e.h2", 0x25233192, 0x1000 }, { "035143-02.j2", 0x312CAA02, 0x1800 }, { "035127-02.np3", 0x8B71FD9E, 0x2000 } },
    { { "035145-02.ef2",  0x0CC75459, 0x0800 }, { "035144-02.h2",  0x096ED35C, 0x1000 }, { "035143-02.j2", 0x312CAA02, 0x1800 }, { "035127-02.np3", 0x8B71FD9E, 0x2000 } },
    { { "035145-01.ef2",  0xE9BFDA64, 0x0800 }, { "035144-01.h2",  0xE53C28A9, 0x1000 }, { "035143-01.j2", 0x7D4E3D05, 0x1800 }, { "035127-01.np3", 0x99699366, 0x2000 } },
};

// A version of it into out: NULL. Else the name of what is missing of the one with the most; "": it is no zip of the game.
static const char *NabuAst_Load(const uint8_t *zip, uint32_t size, uint8_t *out)
{
    int         files, most = 0;
    const char *no = "";
    if (size < 22 || memcmp(zip, "PK", 2) != 0 || zipDir(zip, size, &files) == NULL)
        return "";
    for (int v = 0; v < AST_VERS; v++)
    {
        int         have = 0;
        const char *miss = NULL;
        for (int i = 0; i < 4; i++)
        {
            if (zipRead(zip, size, astFiles[v][i].name, astFiles[v][i].crc, out + astFiles[v][i].at, 0x800))
                have++;
            else if (miss == NULL)
                miss = astFiles[v][i].name;
        }
        if (have == 4)
        {
            out[0] = (uint8_t)(v == 2);
            return NULL;
        }
        if (have > most)
        {
            most = have;
            no   = miss;
        }
    }
    return no;
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
// The board's 0-1023 across, and 124-903 up.
#define PX(x)   ((x) >> 2)
#define PY(y)   (191 - (((y) - 124) * 252 >> 10))

// Bright (the ship, what it shoots), and the rest.
static const uint8_t astTints[AST_TINTS][2] = { { 0xF1, 0xE1 }, { 0xF1, 0xF1 }, { 0xF1, 0x71 }, { 0x31, 0x21 }, { 0xB1, 0xA1 } };

static inline void astDot(int x, int y, uint8_t col)
{
    if ((unsigned)x > 255 || (unsigned)y > 191)
        return;
    unsigned a = (unsigned)((y >> 3) << 8 | (x & 0xF8) | (y & 7));
    wantPat[a] |= (uint8_t)(0x80 >> (x & 7));
    wantCol[a]  = col;
}

static AST_HOT void astLine(int x0, int y0, int x1, int y1, uint8_t col)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0, sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (;;)
    {
        astDot(x0, y0, col);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * e;
        if (e2 >= dy)
        {
            e  += dy;
            x0 += sx;
        }
        if (e2 <= dx)
        {
            e  += dx;
            y0 += sy;
        }
    }
}

// 3 x 5: blank, 0-9, A-Z, as the board's own table has them. A row is three bits, the top one first.
#define G(a, b, c, d, e) ((a) << 12 | (b) << 9 | (c) << 6 | (d) << 3 | (e))
static const uint16_t astFont[37] =
{
    0, G(7,5,5,5,7), G(2,6,2,2,7), G(7,1,7,4,7), G(7,1,7,1,7), G(5,5,7,1,1), G(7,4,7,1,7), G(7,4,7,5,7), G(7,1,1,1,1), G(7,5,7,5,7), G(7,5,7,1,7),
    G(2,5,7,5,5), G(6,5,6,5,6), G(3,4,4,4,3), G(6,5,5,5,6), G(7,4,6,4,7), G(7,4,6,4,4), G(3,4,5,5,3), G(5,5,7,5,5), G(7,2,2,2,7), G(1,1,1,5,2),
    G(5,5,6,5,5), G(4,4,4,4,7), G(5,7,7,5,5), G(6,5,5,5,5), G(7,5,5,5,7), G(7,5,7,4,4), G(7,5,5,7,1), G(7,5,6,5,5), G(3,4,2,1,6), G(7,2,2,2,2),
    G(5,5,5,5,7), G(5,5,5,5,2), G(5,5,7,7,5), G(5,5,2,5,5), G(5,5,2,2,2), G(7,1,2,4,7)
};
#undef G
static const uint8_t astC[5] = { 0x1E, 0x2D, 0x29, 0x2D, 0x1E };                        // (c), 6 wide.
static const uint8_t astLife[7] = { 0x04, 0x04, 0x0A, 0x0A, 0x0A, 0x1F, 0x11 };         // A spare ship, 5 wide.

static AST_HOT void astText(uint8_t col)
{
    for (int i = 0; i < ast.chars;)
    {
        const t_AstChr *c = &ast.chr[i];
        if (c->what == AST_SHIP)
        {
            for (int y = 0; y < 7; y++)
                for (int x = 0; x < 5; x++)
                    if (astLife[y] >> (4 - x) & 1)
                        astDot(PX(c->x) - 2 + x, PY(c->y + 24) + 1 + y, col);
            i++;
            continue;
        }
        // A line of the smallest: 4 dots a character where it has 3, around the same middle.
        int n = i + 1, w = c->what == AST_C ? 8 : 4;
        while (n < ast.chars && ast.chr[n].what < AST_C && ast.chr[n].y >= c->y - 4 && ast.chr[n].y <= c->y + 4 && ast.chr[n].x > ast.chr[n - 1].x && ast.chr[n].x <= ast.chr[n - 1].x + 20)
        {
            n++;
            w += 4;
        }
        int x = (PX(c->x) + PX(ast.chr[n - 1].x + 12)) / 2 - w / 2, y = PY(ast.chr[n - 1].y + 6) - 2;
        y = y < 0 ? 0 : y > 187 ? 187 : y;
        for (; i < n; i++)
        {
            int k = ast.chr[i].what;
            for (int r = 0; r < 5; r++)
                for (int b = 0; b < 6; b++)
                    if (k == AST_C ? astC[r] >> (5 - b) & 1 : b < 3 && (astFont[k] >> ((4 - r) * 3 + 2 - b) & 1))
                        astDot(x + b, y + r, col);
            x += k == AST_C ? 8 : 4;
        }
    }
}

static AST_HOT void astPicture(void)
{
    memset(wantPat, 0, sizeof(wantPat));
    astText(astTints[astTint][1]);
    // The bright ones last: where both are in eight dots, theirs is the colour.
    for (int bright = 0; bright < 2; bright++)
    {
        uint8_t col = astTints[astTint][1 - bright];
        for (int i = 0; i < ast.count; i++)
        {
            const t_AstVec *v = &ast.vec[i];
            if ((v->z >= 11) != bright)
                continue;
            int x0 = PX(v->x0), y0 = PY(v->y0);
            if (v->x0 == v->x1 && v->y0 == v->y1)       // A shot; what is left of something is not as bright.
            {
                astDot(x0, y0, col);
                if (bright)
                {
                    astDot(x0 + 1, y0, col);
                    astDot(x0, y0 + 1, col);
                    astDot(x0 + 1, y0 + 1, col);
                }
            }
            else
                astLine(x0, y0, PX(v->x1), PY(v->y1), col);
        }
    }
    astDirty = true;
}

// ---------------------------------------------------------------------------
// To the VDP (NabuVec.c's way)
// ---------------------------------------------------------------------------
static inline uint8_t astColWant(unsigned i)
{
    return wantPat[i] ? wantCol[i] : vramCol[i];        // Without dots any will do.
}

static inline bool astDiffers(unsigned i)
{
    return wantPat[i] != vramPat[i] || astColWant(i) != vramCol[i];
}

// Finds the next byte that differs, or gives up for now.
static AST_HOT void astFind(void)
{
    unsigned i = astAt;

    for (int n = 0; n < 200; n++)
    {
        uint32_t w, v;
        memcpy(&w, &wantPat[i & ~3u], 4);
        memcpy(&v, &vramPat[i & ~3u], 4);
        if ((w | v) == 0)
            i = (i & ~3u) + 4;
        else if (astDiffers(i))
        {
            astRunCol = astColWant(i) != vramCol[i];
            astRunN   = 1;
            for (unsigned k = i + 1, gap = 0; k < ASCR_BYTES && gap < 3 && k - i < 64; k++)
            {
                if (astRunCol ? astColWant(k) != vramCol[k] : wantPat[k] != vramPat[k])
                {
                    astRunN = (uint16_t)(k - i + 1);
                    gap     = 0;
                }
                else
                    gap++;
            }
            unsigned a = (astRunCol ? ASCR_COLOURS : 0) + i;
            astHead[0] = (uint8_t)a;
            astHead[1] = (uint8_t)((a >> 8) | 0x40);
            astHeads   = 2;
            astAt      = (uint16_t)i;
            return;
        }
        else
            i++;
        if (i >= ASCR_BYTES)
        {
            astAt    = 0;                               // It may have begun in the middle.
            astDirty = false;
            for (unsigned k = 0; k < ASCR_BYTES && !astDirty; k++)
                astDirty = astDiffers(k);
            return;
        }
    }
    astAt = (uint16_t)i;
}

// A byte, if there is one to send.
static AST_HOT void astSend(t_Z80CPU *cpu)
{
    if (astRunN == 0)
    {
        if (!astDirty)
            return;
        astFind();
        if (astRunN == 0)
            return;
    }
#ifndef NABU_HOST
    uint64_t now;
    while ((now = time_us_64()) < astByteAt)
        tight_loop_contents();
    astByteAt = now + AST_BYTE_US;
#endif
    if (astHeads > 0)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, astHead[0]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, astHead[1]);
        astHeads = 0;
        return;
    }
    uint8_t v = astRunCol ? (vramCol[astAt] = astColWant(astAt)) : (vramPat[astAt] = wantPat[astAt]);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, v);
    astAt++;
    if (--astRunN == 0)
    {
        if (astRunCol)                                  // Their pattern bytes.
            astAt = (uint16_t)(astAt > 64 ? astAt - 64 : 0);
        else if (astAt >= ASCR_BYTES)
            astAt = 0;
    }
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
#define AST_TICK        22                              // Lines: 715 times a second.
#define AST_TICKS       715
static uint32_t astRand = 1;
static uint16_t astWarble, astShot[2];                  // Ticks since: a saucer's tone began, the ship and it shot.
static bool     astShooting[2];

static inline uint32_t astDice(uint32_t n)              // 0 to n - 1.
{
    astRand = astRand * 1103515245u + 12345u;
    return (uint32_t)(((uint64_t)(astRand >> 8) * n) >> 24);
}

static AST_HOT void astTone(t_Z80CPU *cpu, int c, uint32_t hz, int vol)
{
    uint32_t p = hz < 28 ? 4095 : 111861u / hz;
    NabuConsole_Psg(cpu, (uint8_t)(c * 2), (uint8_t)p);
    NabuConsole_Psg(cpu, (uint8_t)(c * 2 + 1), (uint8_t)(p >> 8));
    NabuConsole_Psg(cpu, (uint8_t)(8 + c), (uint8_t)vol);
}

static AST_HOT void astSound(t_Z80CPU *cpu)
{
    static const uint8_t  thump[16] = { 81, 84, 86, 87, 87, 87, 87, 85, 82, 79, 76, 73, 68, 64, 58, 52 };      // Hz.
    static const uint8_t  boom[16]  = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 14, 14, 14, 14, 15, 15, 15 };
    static const uint16_t low[4]    = { 32, 38, 44, 36 };
    struct { uint32_t hz; int vol; } t[5];
    int n = 0;

    // Noise: 3600's volume, and the ship's engine.
    int  v = boom[ast.boom >> 2 & 15];
    bool noise = true;
    if (v > 0)
        astTone(cpu, 2, low[ast.boom >> 6] + astDice(170), v);
    else if (ast.snd[3] & 0x80)
        astTone(cpu, 2, 34 + astDice(80), 12);
    else
        noise = false;

    // Tones, the first the most important.
    if (ast.snd[5] & 0x80)                              // A ship more.
        t[n].hz = 3000, t[n++].vol = 11;
    for (int i = 0; i < 2; i++)                         // The ship's shot (4), a saucer's (1): they fall.
    {
        const int on = i ? 1 : 4;
        if (ast.fired >> on & 1)
        {
            astShot[i]     = 0;
            astShooting[i] = true;
        }
        if (!(ast.snd[on] & 0x80))
            astShooting[i] = false;
        if (astShooting[i])
        {
            const uint32_t at = astShot[i]++;
            uint32_t hz  = i ? 830 - at * 720 / AST_TICKS : 830 - at * 2580 / AST_TICKS;
            int      vol = i ? 10 - (int)(at * 7 / AST_TICKS) : 10 - (int)(at * 20 / AST_TICKS);
            if (i && at * 720 / AST_TICKS > 200)
                hz = 630;
            if (vol < 4 || at > AST_TICKS / 4 * (i ? 4 : 1))
                astShooting[i] = false;
            else
                t[n].hz = hz, t[n++].vol = vol;
        }
    }
    ast.fired = 0;
    if (ast.snd[0] & 0x80)                              // A saucer: up and down.
    {
        const bool     big    = ast.snd[2] & 0x80;
        const uint32_t period = big ? 118 : 80, half = period / 2, from = big ? 522 : 780, to = big ? 1395 : 1635;
        uint32_t       at     = astWarble++ % period;
        at = at < half ? at : period - at;
        t[n].hz = from + (to - from) * at / half, t[n++].vol = 9;
    }
    else
        astWarble = 0;
    if (ast.thump & 0x10)
        t[n].hz = thump[ast.thump & 15], t[n++].vol = 13;

    const int have = noise ? 2 : 3;
    for (int c = 0; c < have; c++)
        if (c < n)
            astTone(cpu, c, t[c].hz, t[c].vol);
        else
            NabuConsole_Psg(cpu, (uint8_t)(8 + c), 0);
    NabuConsole_Psg(cpu, 7, 0x38);
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static int     astWant, astPress;                       // Fire: players to start for, and how far that is.
static uint8_t astPads0;
static bool    astDown = true;                          // Down is hyperspace.
static uint8_t astDsw  = 0x84;

static AST_HOT void astPads(void)
{
    const uint8_t p = NabuConsole_NesPad(0) | NabuConsole_NesPad(1), fresh = (uint8_t)(p & ~astPads0);
    const bool game = AST_PLAYERS != 0, letters = AST_INITIALS;
    bool coin = (p & 0x04) || NabuConsole_Digit(5), one = (p & 0x08) || NabuConsole_Digit(1), two = NabuConsole_Digit(2);
    bool fire = game && (p & 0x01), hyper = p & 0x02;

    astPads0 = p;
    if (letters)                                        // The letter is right: fire says so too.
    {
        hyper  |= p & 0x01;
        astWant = 0;
    }
    else if (!game && (fresh & 0x03) && astWant == 0)   // A coin or two, then the start. With the stick up: for two.
    {
        astWant  = (p & 0x10) ? 2 : 1;
        astPress = 0;
    }
    if (astWant != 0)
    {
        if (game || ++astPress > 900)
            astWant = 0;
        else if (astPress % 48 < 8)
        {
            if (AST_CREDITS < astWant)
                coin = true;
            else if (astWant == 2)
                two = true;
            else
                one = true;
        }
    }
    if (game && astDown && (p & 0xF0) == 0x20)          // Down, and nothing else.
        hyper = true;
    ast.in0 = (uint8_t)((hyper ? 0x08 : 0) | (fire ? 0x10 : 0));
    ast.in1 = (uint8_t)((coin ? 0x01 : 0) | (one ? 0x08 : 0) | (two ? 0x10 : 0) | (game && (p & 0x10) ? 0x20 : 0) | ((p & 0x80) ? 0x40 : 0) | ((p & 0x40) ? 0x80 : 0));
    ast.dsw = astDsw;
    ast.squash = letters;                               // Its lines of text would touch.
}

static AST_HOT void astFrame(void)
{
    // A new picture when the last is there, or every third frame.
    if (ast.pictures != astShown)
        astLate++;
    if (astLate > 0 && (!astDirty || astLate >= 3))
    {
        astPicture();
        astLate  = 0;
        astShown = ast.pictures;
#ifndef NABU_HOST
        astProf.pics++;
#endif
    }
#ifdef NABU_HOST
    NabuHost_AstFrame();
#else
    if (++astProf.n == 600)
    {
        char     text[100];
        uint32_t now = (uint32_t)napp->micros();
        snprintf(text, sizeof(text), "Asteroids: 600 frames in %u ms (10013 is right), %u pictures", (unsigned)((now - astProf.at) / 1000), (unsigned)astProf.pics);
        napp->log(text);
        astProf.at = now;
        astProf.n = astProf.pics = 0;
    }
#endif
    astPads();
}

static AST_HOT void NabuAst_Line(t_Z80CPU *cpu)
{
    if (!astOn)
        return;
    for (int i = 0; i < AST_STEPS; i++)
    {
        astFrac += (uint32_t)((uint64_t)AST_CLOCK * AST_FRAME_US * 65536 / 1000000 / (AST_LINES * AST_STEPS));
        astRun((int)(astFrac >> 16));
        astFrac &= 0xFFFF;
        astSend(cpu);
    }
    if (++astY % AST_TICK == 0)
        astSound(cpu);
    if (astY >= AST_LINES)
    {
        astY = 0;
        astFrame();
    }
}

#ifndef NABU_HOST
static AST_HOT void NabuAst_Run(t_Z80CPU *cpu)
{
    NabuAst_Line(cpu);
    astBaseLine++;
    uint64_t now = time_us_64(), due = astBase + astBaseLine * (uint64_t)AST_FRAME_US / AST_LINES;
    if (now > due + 50000)                              // Too late to catch up.
    {
        astBase     = now;
        astBaseLine = 0;
    }
    while (time_us_64() < due)
        tight_loop_contents();
}
#endif

// Graphics II with the names 0-255 three times, no sprites: on VRAM that is all zeros.
static void astScreen(t_Z80CPU *cpu)
{
    static const uint8_t regs[8] = { 0x02, 0xC0, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)ASCR_NAMES);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)((ASCR_NAMES >> 8) | 0x40));
    for (int i = 0; i <= 768; i++)                      // The last: no sprites.
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, i == 768 ? 0xD0 : (uint8_t)i);
    for (int i = 0; i < 8; i++)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, regs[i]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | i));
    }
}

// The VDP again after the plugin's menu had it (its VRAM is cleared): the picture is sent whole.
static void astRedraw(t_Z80CPU *cpu)
{
    astScreen(cpu);
    memset(vramPat, 0, sizeof(vramPat));
    memset(vramCol, 0, sizeof(vramCol));
    astAt    = astRunN = 0;
    astHeads = 0;
    astDirty = true;
    astLate  = 99;
}

static void NabuAst_Start(t_Z80CPU *cpu, const uint8_t *set)
{
    memset(wantPat, 0, sizeof(wantPat));
    memset(wantCol, 0, sizeof(wantCol));
    astLow = set[0];
    astStart(set);
    ast.dsw  = astDsw;
    astRand  = (uint32_t)time_us_64() | 1;
    astShown = astFrac = 0;
    astY     = 0;
    astRedraw(cpu);
#ifndef NABU_HOST
    astByteAt   = 0;
    astBase     = time_us_64();
    astBaseLine = 0;
    memset(&astProf, 0, sizeof(astProf));
    astProf.at  = (uint32_t)napp->micros();
#endif
    astOn = true;
}
