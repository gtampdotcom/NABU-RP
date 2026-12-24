/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuGng.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Ghosts'n Goblins, the arcade game, on any VDP and the AY
//
//                  The board is gngboard.c. The programs and graphics come from the user's own MAME set.
//                  The picture is 256 by 224, shown as it is (a TMS9918A: 192 lines of it, gngSqueeze). A picture of the board's is
//                  one of the NABU's (59.9 Hz, not 59.6).
//                  Sound: the YM2203s' six square waves are the effects, their six FM voices the music. The AY has three
//                  voices: one is the effects' while there is music, all of them while there is none.
//                  A joystick with one button: up jumps, where there is no ladder to climb.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0; the 6809 (vectrex/) and galaga/'s Z80 are BSD 3-Clause
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#include "napp_fw.h"

#define PIC_COLOURS     193
#define PIC_PIX         uint8_t
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#include "NabuPic.inl"
#include "NabuZip.inl"

#define GNG_HOT         __attribute__((section(".time_critical.gng")))
#ifdef NABU_HOST
#undef GNG_HOT
#define GNG_HOT
#endif
#include "gng/gngboard.c"

#define GNG_TOP         8                               // picBuf's line of its first.
#define GNG_BLACK       192                             // Above and below it.
// The game's own memory, the same in each version seen.
#define GNG_MODE        gng.ram[0x0002]                 // 1 its show, 2 a game.
#define GNG_CREDITS     gng.ram[0x0023]
#define GNG_DOES        gng.ram[0x0503]                 // The player: 1 on the ground or a ladder, 2 in the air.
#define GNG_HEIGHT      (gng.ram[0x050A] << 8 | gng.ram[0x050B])

static bool     gngOn, gngUpJumps = true;
static uint8_t  gngPads0;                               // The last ones.
static int      gngWant, gngPress, gngCoins;            // Fire: players to start for, how far that is, and coins for it.
static int      gngUp, gngJump, gngFrom;                // Up: pictures since, those that the jump's button is held, the height before.

// ---------------------------------------------------------------------------
// The set
// ---------------------------------------------------------------------------
static bool gngGet(const uint8_t *zip, uint32_t size, const t_GngFile *f, uint8_t *out)
{
    return zipRead(zip, size, f->name, f->crc, out + f->at, f->size);
}

// All of it into out: NULL. Else the name of what is missing; "": it is no zip of the game.
static const char *NabuGng_Load(const uint8_t *zip, uint32_t size, uint8_t *out)
{
    int         files, found = 0;
    const char *no = NULL;
    if (size < 22 || memcmp(zip, "PK", 2) != 0 || zipDir(zip, size, &files) == NULL)
        return "";
    for (unsigned i = 0; i < sizeof(gngSet) / sizeof(gngSet[0]); i++)
    {
        const t_GngFile *f = &gngSet[i];
        if (gngGet(zip, size, f, out) || (i == 8 && gngGet(zip, size, &gngOther[0], out)) || (i == 11 && gngGet(zip, size, &gngOther[1], out)))
            found++;
        else if (no == NULL)
            no = f->name;
    }
    if (found == 0)
        return "";
    if (no != NULL)
        return no;
    const char *part = NULL;
    for (int v = 0; v < GNG_VERS; v++)
    {
        int n = 0, have = 0;
        for (; n < 5 && gngMain[v][n].size != 0; n++)
        {
            if (gngGet(zip, size, &gngMain[v][n], out))
                have++;
            else if (part == NULL)
                part = gngMain[v][n].name;
        }
        if (have == n)
            return NULL;
    }
    return part;
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
#ifndef GNG_LOW
#define GNG_LOW         80                              // Hz: lower notes go up by octaves.
#endif
#ifndef GNG_FM_TL
#define GNG_FM_TL       30                              // An operator this far down (0.75 dB) does not change what is heard.
#endif
typedef struct { uint32_t hz; int level; } t_GngVoice;     // hz: 1/16ths. level: the AY's, in 1/16ths.
static int32_t gngEnv[6];                               // How far down a voice is, 1/256 dB,
static uint8_t gngStage[6];                             // and why: 1 its first fall, 2 its second, 3 let go.

// A picture's worth of an envelope's fall, 1/256 dB. r: 0-63.
static GNG_HOT int32_t gngFall(int r)
{
    if (r <= 0)
        return 0;
    if (r > 63)
        r = 63;
    int32_t v = 347 * (4 + (r & 3)) * 16;               // 651 dB a second * (4 + r % 4) / 8 * 2^(r / 4 - 11), of 60; 256 a dB.
    v >>= 15 - (r >> 2);
    return v != 0 ? v : 1;
}

// The FM voices that sound: their pitch, and the level of the loudest operator that is heard.
static GNG_HOT int gngFm(t_GngVoice *v)
{
    static const uint8_t heard[8] = { 8, 8, 8, 8, 0xA, 0xE, 0xE, 0xF };     // Operators 1, 2, 3, 4: bits 0-3.
    static const uint8_t slot[4]  = { 0, 8, 4, 12 };
    int n = 0;
    for (int c = 0; c < 6; c++)
    {
        t_GngYm       *y = &gng.ym[c / 3];
        const int      ch = c % 3;
        const uint8_t *r = y->reg;
        int best = -1, tl = 128;
        for (int o = 0; o < 4; o++)
            if ((heard[r[0xB0 + ch] & 7] >> o & 1) && (r[0x40 + ch + slot[o]] & 127) < tl)
            {
                tl   = r[0x40 + ch + slot[o]] & 127;
                best = slot[o] + ch;
            }
        if (y->struck[ch])
        {
            y->struck[ch] = 0;
            gngEnv[c]     = 0;
            gngStage[c]   = 1;
        }
        else if (gngStage[c] != 0)
        {
            int block = r[0xA4 + ch] >> 3 & 7, code = block << 2 | (r[0xA4 + ch] >> 1 & 3), ks = code >> (3 - (r[0x50 + best] >> 6));
            int low = (r[0x80 + best] >> 4) * 3 * 256;
            if (low == 45 * 256)
                low = 93 * 256;
            if (y->key[ch] == 0)
                gngStage[c] = 3;
            int d = gngStage[c] == 1 ? r[0x60 + best] & 31 : gngStage[c] == 2 ? r[0x70 + best] & 31 : (r[0x80 + best] & 15) * 2 + 1;
            gngEnv[c] += d == 0 ? 0 : gngFall(d * 2 + ks);
            if (gngStage[c] == 1 && gngEnv[c] >= low)
                gngStage[c] = 2;
            if (gngEnv[c] >= 60 * 256)
                gngStage[c] = 0;
        }
        if (gngStage[c] == 0)
            continue;
        int db = gngEnv[c] + tl * 192;                  // 0.75 dB a step.
        int level = 14 * 16 - db / 48;                  // The AY's: about 3 dB a step.
        uint32_t f = (uint32_t)((r[0xA4 + ch] & 7) << 8 | r[0xA0 + ch]) << (r[0xA4 + ch] >> 3 & 7);
        // The pitch that is heard is what the operators' have in common (in halves: a multiple of 0 is one).
        int mul = 0;
        for (int o = 0; o < 4; o++)
            if (slot[o] + ch == best || (r[0x40 + ch + slot[o]] & 127) < GNG_FM_TL)
            {
                int a = (r[0x30 + ch + slot[o]] & 15) * 2;
                for (a = a == 0 ? 1 : a; a != 0;)
                {
                    int b = mul % a;
                    mul = a;
                    a   = b;
                }
            }
        f = f * (uint32_t)mul * 41 >> 9;                // 20833 Hz / 2^21, in 1/16 Hz: 0.159.
        if (level < 16 || f == 0)
            continue;
        while (f < GNG_LOW * 16)                            // Its drones: what is heard of them is their overtones.
            f *= 2;
        // The same note again only makes it louder.
        int same = 0;
        while (same < n && !(v[same].hz * 100 > f * 98 && v[same].hz * 100 < f * 102))
            same++;
        if (same < n)
        {
            if (level > v[same].level)
                v[same].level = level;
            v[same].level += v[same].level < 15 * 16 ? 8 : 0;
            continue;
        }
        v[n].hz    = f;
        v[n].level = level;
        n++;
    }
    return n;
}

static GNG_HOT void gngTone(t_Z80CPU *cpu, int ch, uint32_t p)
{
    while (p > 4095)
        p /= 2;
    if (p == 0)
        p = 1;
    NabuConsole_Psg(cpu, (uint8_t)(ch * 2), (uint8_t)p);
    NabuConsole_Psg(cpu, (uint8_t)(ch * 2 + 1), (uint8_t)(p >> 8));
}

// Once a frame.
static GNG_HOT void gngSound(t_Z80CPU *cpu)
{
    t_GngVoice v[6];
    int        n = gngFm(v);
    uint8_t    vol[3] = { 0, 0, 0 }, mixer = 0x3F;
    int        used = 0;

    // The effects: the square waves that are loud enough, the loudest first.
    struct { uint32_t p; int level; bool tone, noise; int noiseP; } e[6];
    int m = 0;
    for (int c = 0; c < 6; c++)
    {
        const uint8_t *r = gng.ym[c / 3].reg;
        const int      ch = c % 3, a = r[8 + ch] & 0x10 ? 11 : r[8 + ch] & 15;
        bool tone = !(r[7] >> ch & 1), noise = !(r[7] >> (ch + 3) & 1);
        if (a == 0 || !(tone || noise))
            continue;
        int at = m++;
        while (at > 0 && (e[at - 1].level < a || (e[at - 1].level == a && noise && !e[at - 1].noise)))
        {
            e[at] = e[at - 1];
            at--;
        }
        e[at].p      = ((uint32_t)(r[ch * 2 + 1] & 15) << 8 | r[ch * 2]) * 611 >> 8;    // 111861 / 46875 of the YM2203's.
        e[at].level  = a;
        e[at].tone   = tone;
        e[at].noise  = noise;
        e[at].noiseP = (r[6] & 31) * 611 >> 8;
    }
    int effects = n == 0 ? 3 : n == 1 ? 2 : 1;
    bool hiss = false;
    for (int i = 0; i < m && used < effects; i++)
    {
        if (e[i].tone && e[i].p != 0)
        {
            gngTone(cpu, used, e[i].p);
            mixer &= (uint8_t)~(1 << used);
        }
        if (e[i].noise && !hiss)
        {
            NabuConsole_Psg(cpu, 6, (uint8_t)(e[i].noiseP < 1 ? 1 : e[i].noiseP > 31 ? 31 : e[i].noiseP));
            mixer &= (uint8_t)~(8 << used);
            hiss = true;
        }
        vol[used++] = (uint8_t)(e[i].level > 13 ? 15 : e[i].level + 2);
    }

    // The music: of the voices that are not much quieter than the loudest, the highest, the lowest, then the loudest.
    int loud = 0;
    for (int i = 0; i < n; i++)
        if (v[i].level > loud)
            loud = v[i].level;
    for (int turn = 0; used < 3 && n > 0; turn++)
    {
        int best = -1;
        for (int i = 0; i < n; i++)
        {
            if (v[i].level == 0 || (turn < 2 && v[i].level < loud - 5 * 16))
                continue;
            if (best < 0 || (turn == 0 ? v[i].hz > v[best].hz : turn == 1 ? v[i].hz < v[best].hz : v[i].level > v[best].level))
                best = i;
        }
        if (best < 0)
        {
            if (turn < 2)
                continue;
            break;
        }
        gngTone(cpu, used, 1789773u / v[best].hz);
        mixer &= (uint8_t)~(1 << used);
        vol[used++] = (uint8_t)(v[best].level > 15 * 16 ? 15 : v[best].level / 16);
        v[best].level = 0;
    }
    NabuConsole_Psg(cpu, 7, mixer);
    for (int k = 0; k < 3; k++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + k), vol[k]);
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
// A TMS9918A's colour for one of the game's: the nearest hue. (The nearest colour makes the grey hills red.)
static uint16_t gngTms(uint16_t c)
{
    static const uint16_t has[12] = { 0x2C4, 0x6D8, 0x55E, 0x77F, 0xD54, 0x4EF, 0xF55, 0xF77, 0xDC5, 0xEC8, 0x2B3, 0xC5B };
    int v[3] = { c >> 8 & 15, c >> 4 & 15, c & 15 }, top = 0, low = 15, best = 0x7FFFFFFF;
    for (int i = 0; i < 3; i++)
    {
        top = v[i] > top ? v[i] : top;
        low = v[i] < low ? v[i] : low;
    }
    if (top < 3)
        return 0;
    if ((top - low) * 4 <= top)
        return top < 5 ? 0 : top < 12 ? 0xCCC : 0xFFF;
    uint16_t is = 0;
    for (int k = 0; k < 12; k++)
    {
        int w[3] = { has[k] >> 8 & 15, has[k] >> 4 & 15, has[k] & 15 }, t = 0, d = 0;
        for (int i = 0; i < 3; i++)
            t = w[i] > t ? w[i] : t;
        for (int i = 0; i < 3; i++)
        {
            int e = v[i] * 15 / top - w[i] * 15 / t;
            d += e * e * 3;
        }
        d += (top - t) * (top - t);
        if (d < best)
        {
            best = d;
            is   = has[k];
        }
    }
    return is;
}

// A TMS9918A's 192 lines: the rows that have characters are whole, the 32 lines too many are the others'.
static GNG_HOT void gngSqueeze(void)
{
    uint32_t text = 0;
    int      rest = 0, at = 0, acc = 0;
    for (int r = 0; r < GNG_H / 8; r++)
    {
        for (int c = 0; c < 32 && !(text >> r & 1); c++)
        {
            int code = gng.ram[0x2040 + r * 32 + c] | (gng.ram[0x2440 + r * 32 + c] & 0xC0) << 2;
            if (gng.charAny[code >> 3] & 1 << (code & 7))
                text |= 1u << r;
        }
        rest += text >> r & 1 ? 0 : 8;
    }
    if (rest < 64)                                      // Nearly all of it text.
    {
        text = 0;
        rest = GNG_H;
    }
    for (int y = 0; y < GNG_H && at < 192; y++)
    {
        if (!(text >> (y >> 3) & 1) && (acc += 32) >= rest)
        {
            acc -= rest;
            continue;
        }
        memcpy(picBuf[at++], picBuf[GNG_TOP + y], 256);
    }
    for (; at < 192; at++)
        memset(picBuf[at], GNG_BLACK, 256);
}

static GNG_HOT void gngShow(void)
{
    gngPicture(picBuf[GNG_TOP], 256);
    if (picTms)
        gngSqueeze();
    if (gng.rgbNew)
    {
        gng.rgbNew = false;
        if (picTms)
            for (int i = 0; i < 192; i++)
                picRgb[i] = gngTms(gng.rgb[i]);
        else
            memcpy(picRgb, gng.rgb, sizeof(gng.rgb));
        picRgbNew = true;
    }
    if (picTms)
        return;
    // Where the background moves, its tiles stay the same for NabuPic.inl. Rows of it that are all one tile (the sky, behind
    // the scores) need not.
    const int sx = gng.scroll[0] | (gng.scroll[1] & 1) << 8, sy = gng.scroll[2] | (gng.scroll[3] & 1) << 8;
    for (int r = 0; r < GNG_H / 8; r++)
    {
        bool plain = true;
        for (int y = r * 8; y < r * 8 + 8 && plain; y += 7)
        {
            const uint8_t *t = &gng.ram[0x2800 + ((y + 16 + sy) >> 4 & 31)];
            const int      first = sx >> 4 & 31;
            for (int c = 1; c < 17 && plain; c++)
                plain = t[((first + c) & 31) << 5] == t[first << 5] && t[0x400 + (((first + c) & 31) << 5)] == t[0x400 + (first << 5)];
        }
        for (int y = r * 8; y < r * 8 + 8; y++)
        {
            t_PicLine *l = &picLine[GNG_TOP + y];
            l->hs = plain ? 0 : (uint8_t)sx;
            l->v  = (int16_t)(plain ? GNG_TOP + y : (GNG_TOP + y + sy) & 511);
        }
    }
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static GNG_HOT void gngPads(void)
{
    uint8_t p = NabuConsole_NesPad(0) | NabuConsole_NesPad(1), fresh = (uint8_t)(p & ~gngPads0);
    bool    coin = (p & 0x04) || NabuConsole_Digit(5), one = (p & 0x08) || NabuConsole_Digit(1), two = NabuConsole_Digit(2);
    bool    jump = p & 0x02, up = p & 0x10, game = GNG_MODE == 2;

    gngPads0 = p;
    // Fire: as many coins as it takes, then the start. With the stick up: for two.
    if ((fresh & 0x03) && gngWant == 0 && GNG_MODE == 1)
    {
        gngWant  = up ? 2 : 1;
        gngPress = 0;
        gngCoins = GNG_CREDITS < gngWant ? gngWant - GNG_CREDITS : 0;
    }
    if (gngWant != 0)
    {
        if (game || ++gngPress > 600)
            gngWant = 0;
        else if (gngPress % 24 >= 4 && gngPress % 24 < 12)
        {
            if (gngPress / 24 < gngCoins)
                coin = true;
            else
                one |= gngWant == 1, two |= gngWant == 2;
        }
    }
    // Up: a ladder is climbed at once. If nothing was, it is the jump.
    if (gngJump > 0)
        gngJump--;
    if (!up || !game || !gngUpJumps)
        gngUp = 0;
    else if (fresh & 0x10)
    {
        gngUp   = 1;
        gngFrom = GNG_HEIGHT;
    }
    else if (gngUp > 0 && ++gngUp == 4)
    {
        if (GNG_DOES == 1 && GNG_HEIGHT == gngFrom)
            gngJump = 6;
        gngUp = 0;
    }
    if (gngJump > 0)
    {
        jump = true;
        up   = false;
    }
    gng.in[0] = (uint8_t)~((one ? 0x01 : 0) | (two ? 0x02 : 0) | (coin ? 0x40 : 0));
    gng.in[1] = gng.in[2] = (uint8_t)~((p >> 7 & 1) | (p >> 5 & 2) | (p >> 3 & 4) | (up ? 8 : 0) | ((p & 1) ? 0x10 : 0) | (jump ? 0x20 : 0));
}

#ifndef NABU_HOST
static struct { uint32_t at, us, pics, n; } gngProf;
#endif

static void GNG_HOT NabuGng_Line(t_Z80CPU *cpu)
{
    if (!gngOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (picY == 240)                                    // Its picture is ready: then its interrupt, and the next.
    {
        if (PIC_DUE())
        {
            gngShow();
            PIC_SHOW(cpu);
#ifndef NABU_HOST
            gngProf.pics++;
#endif
        }
#ifdef NABU_HOST
        NabuHost_GngFrame();
#else
        if (++gngProf.n == 600)
        {
            char     text[120];
            uint32_t now = (uint32_t)napp->micros(), ms = (now - gngProf.at) / 1000;
            snprintf(text, sizeof(text), "Ghosts'n Goblins: 600 frames in %u ms (10000 is right), %u pictures, %u%% of it the board", (unsigned)ms,
                     (unsigned)gngProf.pics, (unsigned)(gngProf.us / (ms * 10 + 1)));
            napp->log(text);
            memset(&gngProf, 0, sizeof(gngProf));
            gngProf.at = now;
        }
#endif
        gngPads();
        gngBlank();
    }
#ifndef NABU_HOST
    uint32_t t = (uint32_t)napp->micros();
    gngLine();
    gngProf.us += (uint32_t)napp->micros() - t;
#else
    gngLine();
#endif
    if (picY == 232)
        gngSound(cpu);
}

#ifndef NABU_HOST
static void GNG_HOT NabuGng_Run(t_Z80CPU *cpu)
{
    NabuGng_Line(cpu);
    picPace();
}
#endif

// work: the set, and room for its graphics.
static void NabuGng_Start(t_Z80CPU *cpu, uint8_t *work, uint8_t dsw)
{
    gngStart(work, (uint32_t *)(void *)(work + GNG_SET));
    gng.in[4] = dsw;
    memset(gngEnv, 0, sizeof(gngEnv));
    memset(gngStage, 0, sizeof(gngStage));
    memset(picRgb, 0, sizeof(picRgb));
    memset(picBuf, GNG_BLACK, sizeof(picBuf));
    picTmsTop = 0;
    picTmsH   = 192;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = (int16_t)y;
    }
    picBorder  = GNG_BLACK;
    gngOn      = true;
    f18Restore = true;
}
