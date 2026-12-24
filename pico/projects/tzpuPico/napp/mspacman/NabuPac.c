/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuPac.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Ms. Pac-Man and Pac-Man, the arcade games, on any VDP and the AY
//
//                  The board is pacboard.c. The programs, graphics and PROMs come from the user's own MAME sets.
//                  The monitor is upright, 224 by 288. The scores and the row of lives are shown as they are (8 lines a row);
//                  the 248 lines of the maze between them in 208, of two lines that become one the pixels win over black;
//                  or (key 4) 208 of them one for one, following the player. The 224 columns are shown as they are, or
//                  (key 3) as 168, as narrow as the monitor was.
//                  A TMS9918A has 192 lines: 8 or 16 of them for the scores, 12 or 16 for the lives, and the maze the rest.
//                  A picture of the board's is one of the NABU's (59.9 Hz, not 60.6), drawn between two of them.
//                  Sound: the three voices are the AY's tones, at their waveform's loudest pitch.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0; galaga/'s Z80 is BSD 3-Clause (galaga/THIRD-PARTY.md)
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#include "napp_fw.h"

#define PIC_COLOURS     128
#define PIC_PIX         uint8_t
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#include "NabuPic.inl"
#include "NabuZip.inl"

#define PAC_HOT         __attribute__((section(".time_critical.pac")))
#ifdef NABU_HOST
#undef PAC_HOT
#define PAC_HOT
#endif
#include "mspacman/pacboard.c"

#define PAC_LINE_Q8     49527                           // The CPU's cycles in one of the NABU's 262 lines, << 8.
#define PAC_TOP         3                               // The maze's first row,
#define PAC_LINES       248                             // its lines,
#define PAC_MODE        pac.ram[0xE00]                  // The game's own: 1 its show, 2 a coin is in, 3 a game.
#define PAC_CREDITS     pac.ram[0xE6E]

static bool     pacOn, pacNarrow, pacFollow, pacKey3, pacKey4;
static uint32_t pacFrac;
static uint8_t  pacCol[PAC_W];                          // Where a column goes.
static int      pacFrom;                                // Following: the maze's first line shown,
static bool     pacNear;                                // if it is.
static bool     pacTms;                                 // A TMS9918A.
static uint8_t  pacDiv[8];                              // A waveform's repeats.
static bool     pacFlat[8];
static uint8_t  pacPads0;                               // The last ones,
static uint8_t  pacWay;                                 // and the one way of them that counts.
static int      pacWant, pacPress, pacCoins;            // Fire: players to start for, how far that is, and coins for it.

// ---------------------------------------------------------------------------
// The set
// ---------------------------------------------------------------------------
static bool pacIsMs;

// All of it into out: NULL. Else the name of what is missing; "": it is no zip of either.
static const char *NabuPac_Load(const uint8_t *zip, uint32_t size, uint8_t *out)
{
    int         files;
    unsigned    found = 0;
    const char *no = NULL;
    if (size < 22 || memcmp(zip, "PK", 2) != 0 || zipDir(zip, size, &files) == NULL)
        return "";
    for (int i = 0; i < 7; i++)
    {
        if (zipRead(zip, size, pacSet[i].name, pacSet[i].crc, out + pacSet[i].at, pacSet[i].size))
            found++;
        else if (no == NULL)
            no = pacSet[i].name;
    }
    if (found == 0)
        return "";
    if (no != NULL)
        return no;
    const char *noMs = NULL;
    for (int i = 7; i < 12; i++)
        if (!zipRead(zip, size, pacSet[i].name, pacSet[i].crc, out + pacSet[i].at, pacSet[i].size) && noMs == NULL)
            noMs = pacSet[i].name;
    pacIsMs = noMs == NULL;
    if (pacIsMs)
        return NULL;
    for (int i = 0; i < 2; i++)                         // Not Ms. Pac-Man: Pac-Man.
        if (!zipRead(zip, size, pacOwn[i].name, pacOwn[i].crc, out + pacOwn[i].at, pacOwn[i].size))
            return noMs;
    return NULL;
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
static void pacWaves(const uint8_t *prom)
{
    for (int w = 0; w < 8; w++)
    {
        const uint8_t *p = prom + w * 32;
        int low = 15, high = 0;
        for (int i = 0; i < 32; i++)
        {
            int v = p[i] & 15;
            if (v < low) low = v;
            if (v > high) high = v;
        }
        pacFlat[w] = high - low < 2;
        pacDiv[w]  = 1;
        for (int d = 2; d <= 8; d *= 2)
        {
            int n = 32 / d, off = 0;
            for (int i = n; i < 32; i++)
            {
                int e = (p[i] & 15) - (p[i - n] & 15);
                off += e < 0 ? -e : e;
            }
            if (off > 2 * (high - low))
                break;
            pacDiv[w] = (uint8_t)d;
        }
    }
}

// Once a frame.
static PAC_HOT void pacSound(t_Z80CPU *cpu)
{
    static const uint8_t level[16] = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15 };
    uint8_t vol[3], mixer = 0x78;
    for (int v = 0; v < 3; v++)
    {
        const uint8_t *r = &pac.wsg[0x10 + v * 5];
        uint32_t f = ((uint32_t)r[1] << 4) | ((uint32_t)r[2] << 8) | ((uint32_t)r[3] << 12) | ((uint32_t)r[4] << 16);
        int      w = pac.wsg[0x05 + v * 5] & 7;
        if (v == 0)
            f |= r[0];
        f *= pacDiv[w];
        vol[v] = !pac.latch[1] || pacFlat[w] || f < 298 ? 0 : level[r[5] & 15];
        if (vol[v] == 0)
            continue;
        uint32_t p = 1221841 / f;
        if (p == 0)
            p = 1;
        mixer &= (uint8_t)~(1 << v);
        NabuConsole_Psg(cpu, (uint8_t)(v * 2), (uint8_t)p);
        NabuConsole_Psg(cpu, (uint8_t)(v * 2 + 1), (uint8_t)(p >> 8));
    }
    NabuConsole_Psg(cpu, 7, mixer);
    for (int v = 0; v < 3; v++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + v), vol[v]);
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static void pacWidth(void)
{
    int left = pacNarrow ? 44 : 16;
    for (int x = 0; x < PAC_W; x++)
        pacCol[x] = (uint8_t)(left + (pacNarrow ? x * 3 / 4 : x));
}

static PAC_HOT void pacPut(uint8_t *to, const uint8_t *from)
{
    for (int x = 0; x < PAC_W; x++)
        if (from[x] != 0)
            to[pacCol[x]] = from[x];
}

static PAC_HOT void pacPicture(void)
{
    static uint8_t row[8][PAC_W];

    // Where the scores' rows, the maze and the lives go.
    const bool game  = PAC_MODE == 3;
    const int  score = !pacTms || !game ? 0 : 1, maze = 16 - score * 8, lives = !pacTms ? 224 : game ? 180 : 176, end = pacTms ? 192 : 240,
               shown = lives - maze;
    // Following: the player's sprite, the sixth, in the middle. Its place moves with it, two lines a picture at most.
    bool near = pacFollow && game;
    if (near)
    {
        int want = 280 - pac.spr[11] - PAC_TOP * 8 - shown / 2;
        want = want < 0 ? 0 : want > PAC_LINES - shown ? PAC_LINES - shown : want;
        if (pac.spr[11] == 0)                           // It is not there.
            want = pacFrom;
        int by = want - pacFrom;
        pacFrom = !pacNear ? want : pacFrom + (by > 2 ? 2 : by < -2 ? -2 : by);
    }
    pacNear = near;
    memset(picBuf, 0, sizeof(picBuf));
    for (int r = score; r < PAC_ROWS; r++)
    {
        if (r == 2)                                     // Nothing is ever in it.
            continue;
        pacRow(r, row);
        for (int l = 0; l < 8; l++)
        {
            int y = (r - PAC_TOP) * 8 + l;
            if (r < 2)
                y = (r - score) * 8 + l;
            else if (r >= 34)
                y = lives + ((r - 34) * 8 + l) * (end - lives) / 16;
            else if (!near)
                y = maze + y * shown / PAC_LINES;
            else if ((y -= pacFrom) < 0 || y >= shown)
                continue;
            else
                y += maze;
            pacPut(picBuf[y], row[l]);
        }
    }
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static PAC_HOT void pacPads(void)
{
    uint8_t p = NabuConsole_NesPad(0) | NabuConsole_NesPad(1), way = p & 0xF0, fresh = (uint8_t)(p & ~pacPads0);
    bool    coin = (p & 0x04) || NabuConsole_Digit(5), one = (p & 0x08) || NabuConsole_Digit(1), two = NabuConsole_Digit(2);

    // The arcade's stick goes one way at a time: of two, the one that is new.
    if (way & (way - 1))
    {
        uint8_t now = way & (uint8_t)~(pacPads0 & 0xF0);
        way = now != 0 && !(now & (now - 1)) ? now : way & pacWay;
        if (way == 0)                                   // Both at once: across.
            way = p & 0xC0;
        if (way & (way - 1))
            way = 0;
    }
    pacWay   = way;
    pacPads0 = p;
    // Fire: as many coins as it takes, then the start. With the stick up: for two.
    if ((fresh & 0x03) && pacWant == 0 && PAC_MODE < 3)
    {
        int has  = (PAC_CREDITS >> 4) * 10 + (PAC_CREDITS & 15);
        pacWant  = (p & 0x10) ? 2 : 1;
        pacPress = 0;
        pacCoins = has < pacWant ? pacWant - has : 0;   // Not looked at again: the game counts a coin late.
    }
    if (pacWant != 0)
    {
        if (PAC_MODE == 3 || ++pacPress > 600)
            pacWant = 0;
        else if (pacPress % 24 >= 4 && pacPress % 24 < 12)
        {
            if (pacPress / 24 < pacCoins)
                coin = true;
            else if (PAC_MODE == 2)
                one |= pacWant == 1, two |= pacWant == 2;
        }
    }
    pac.in0 = (uint8_t)~(((way & 0x10) ? 0x01 : 0) | ((way & 0x40) ? 0x02 : 0) | ((way & 0x80) ? 0x04 : 0) | ((way & 0x20) ? 0x08 : 0) | (coin ? 0x20 : 0));
    pac.in1 = (uint8_t)~((one ? 0x20 : 0) | (two ? 0x40 : 0));

    if (NabuConsole_Digit(3) != pacKey3)
    {
        pacKey3 = !pacKey3;
        if (pacKey3)
        {
            pacNarrow = !pacNarrow;
            pacWidth();
        }
    }
    if (NabuConsole_Digit(4) != pacKey4)
    {
        pacKey4 = !pacKey4;
        if (pacKey4)
            pacFollow = !pacFollow;
    }
}

static void PAC_HOT NabuPac_Line(t_Z80CPU *cpu)
{
    if (!pacOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (picY == 240)                                    // Its picture is ready: then its interrupt, and the next.
    {
        if (PIC_DUE())
        {
            pacPicture();
            PIC_SHOW(cpu);
        }
#ifdef NABU_HOST
        NabuHost_PacFrame();
#endif
        pacPads();
        pacBlank();
    }
    pacFrac += PAC_LINE_Q8;
    pacRun((int)(pacFrac >> 8));
    pacFrac &= 255;
    if (picY == 232)
        pacSound(cpu);
}

#ifndef NABU_HOST
static void PAC_HOT NabuPac_Run(t_Z80CPU *cpu)
{
    NabuPac_Line(cpu);
    picPace();
}
#endif

static void NabuPac_Start(t_Z80CPU *cpu, const uint8_t *set, uint8_t dsw)
{
    pacStart(set, pacIsMs);
    pac.dsw = dsw;
    pacWaves(set + 0x4120);
    memset(picRgb, 0, sizeof(picRgb));
    for (int i = 0; i < 16; i++)
        picRgb[i] = pac.rgb[i];
    pacTms = napp->vdp == NAPP_VDP_TMS;
    if (pacTms)                                         // The nearest of its colours make the maze grey: these are chosen.
    {
        static const uint16_t rgb[16] = { 0x000, 0xF55, 0xDC5, 0xC5B, 0x000, 0x4EF, 0x77F, 0xDC5, 0x000, 0xEC8, 0x000, 0x55E, 0x2C4, 0x2B3, 0xF77, 0xFFF };
        for (int i = 0; i < 16; i++)
            picRgb[i] = rgb[i];
        picTmsTop = 0;
        picTmsH   = 192;
    }
    pacWidth();
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder  = 0;
    pacOn      = true;
    f18Restore = true;
}
