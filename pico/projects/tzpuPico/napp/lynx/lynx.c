// lynx.c - the Atari Lynx for the NABU picoZ80 as a native program (.nap). A plugin only: the firmware has no copy.
//
//   The Lynx is Handy (K. Wilkins, zlib), as the Parrot Cart's Lynx plugin has it in C (handy/, VENDORED.md says
//   how it was altered; the plugin's code there is MIT, https://github.com/plasticbugs/parrot-plugin-lynx). The
//   65C02, Suzy's sprites and Mikey's timers, display and sound registers are Handy's; this file is the NABU's side.
//   Pace: a line of the F18A's (or of the TMS9918A's 262) is 1/15720 s of the Lynx's 16 MHz clock, so it runs at
//   its own speed; the last picture it finished is shown in each vertical blank.
//   Pictures: the F18A or PICO9918 (NabuPic.inl): 160x102 made 256x204, every line twice, which is the Lynx's
//   shape on a TV; turned a quarter turn (Klax, Gauntlet), 102x160 made 122x240. Each Lynx line's 16 colours (of
//   4096) are its own. A TMS9918A: Graphics II, 256x192 (turned, 102x192), each 8 pixels of a line in the two of
//   its 15 colours that are there most; the bytes that differ are sent between the lines.
//   Sound: Mikey's four channels as the AY's three tones and its noise, the loudest three; samples a game plays
//   (Klax, Joust, Robotron) as channel C's volume, played by a timer, its tone again when they stop.
//   Controls: joystick 1 (or the arrows) is the d-pad; A the joystick's button (space, >>> or NO), B button 2
//   (<<< or YES); 1 or TAB Option 1, 2 Option 2, RETURN or PAUSE Pause. Its menu (TV/NABU) presses them too, turns
//   the picture and swaps A and B, so a joystick of one button does everything.
//   BIOS: lynxboot.img (512 bytes), the user's, in plugins/lynx/ (or the menu's folder, or the root).
//   Cartridges: .lnx (with its header, or without), .lyx, BLL programs (.o), or a .zip with one in it.
//   ComLynx has a FujiNet on it: the picoZ80's own network (napp_fujilx.inl).
//   Not: the EEPROM a few games save to (they do not save).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0. Handy: zlib (handy/LICENSE).
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // What is seen changes in the blank.
#include "napp_fw.h"

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER
#define PIC_OUT
#endif
#include "../../src/drivers/NABU/NabuPic.inl"

#if defined(__arm__)
#define LY_HOT          __attribute__((section(".time_critical.lynx")))
#define LY_FAR          __attribute__((section(".psram.lynx")))    // Once a picture: in PSRAM.
#else
#define LY_HOT
#define LY_FAR
#endif


// FujiNet: Atari Lynx, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n > 1024 && memcmp(d, "LYNX", 4) == 0 ? NULL : "Not a Lynx cartridge";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".lnx") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Atari Lynx: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "lynx"
#define LB_MAX              0x80040
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_RAWKEY           1
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#include "../napp_fujilx.inl"
#define LYNX_COMLYNX
#include "handy/handy.c"

#define TMS_H           192
#define TMS_BYTES       6144
#define TMS_COLOURS     0x2000
#define TMS_NAMES       0x1800
#define TMS_BYTE_US     8
#define TMS_LINE_PER    7
#define LY_TOP          18                      // The F18A's first line of the picture, upright (204 of 240).
#define LY_TURN_W       122                     // Turned: 102 Lynx lines as 122 pixels (5 to 6), 160 columns as 240 lines.
#define LY_TURN_X       ((256 - LY_TURN_W) / 2)
#define LY_TMS_TURN_X   ((256 - LYNX_H) / 2)    // A TMS9918A's turned picture: 102 pixels, 160 columns as 192 lines.

static bool      lyOn, tms;
static uint32_t  lySeen;                        // lynx_frames() when the picture was last made.
static bool      frReady;                       // A new Lynx picture, not made yet.
static uint64_t  lyAcc;                         // The Lynx's ticks owed, in 1/(60000 * 262)ths.
static int       lyTurn;                        // 0 upright, LYNXPIC_RIGHT (2) clockwise, LYNXPIC_LEFT (1) anticlockwise.
static int       lyY;                           // The TMS9918A's line.
static uint8_t   xMap[256];                     // Upright: a pixel's Lynx column.
static uint8_t   tMap[LY_TURN_W];               // Turned: a pixel's Lynx line, from the left.
static uint8_t   lyIdx[LYNX_H][16];             // Each line's colours as the picture's (F18A) or the TMS9918A's.
static uint8_t   lyLut[4096] LY_FAR;            // A Lynx colour (0RGB) as the picture's colour (0: none yet).
static uint16_t  lyUsed[PIC_COLOURS];           // The colours given out this picture.
static int       lyNUsed;
static uint8_t   tmsLut[4096] LY_FAR;           // A Lynx colour as the TMS9918A's nearest (1-15).
static uint8_t  *tmsWant, *tmsHas;
static uint8_t   tmsDist[256];
static uint16_t  tmsAt, tmsNext, tmsSame;
static bool      tmsDirty, tmsAddr;
static int       tmsLate;
static uint64_t  tmsBase, tmsByteAt;
static uint32_t  tmsLine;
static char      lyKey[12];                     // The game's turn in lynx.cfg: "t" and its CRC-32.
static uint32_t  lyPics;                        // For the log: Lynx pictures, TV frames, since when.
static uint32_t  lyTv;
static uint64_t  lyT0;
static uint32_t  lyPress;                       // The menu's presses (Option 1, Option 2, Pause): Lynx bits,
static int       lyPressFor;                    // held for so many frames when it is back.

#ifdef NABU_HOST
static void lyHostFrame(void);                  // mame/picoz80nap_lynx.c, after this.
#endif

// ---------------------------------------------------------------------------
// The picture's colours
// ---------------------------------------------------------------------------
static uint8_t lyNear(uint16_t c)               // When there are more than 255: the nearest of those given out.
{
    int best = 1, bd = 1 << 30;
    for (int i = 1; i < lyNUsed; i++)
    {
        uint16_t u = lyUsed[i];
        int dr = (int)(c >> 8) - (int)(u >> 8), dg = (int)((c >> 4) & 15) - (int)((u >> 4) & 15), db = (int)(c & 15) - (int)(u & 15);
        int d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
        if (d < bd)
        {
            bd   = d;
            best = i;
        }
    }
    return (uint8_t)best;
}

// The Lynx picture's colours as the picture's: those of the last one keep their numbers (NabuPic.inl then has
// the same palettes), the new ones get those that are free. When they run out, all again from the start.
static void lyColours(void)
{
    const uint16_t(*pal)[16] = lynx_palette();
    if (tms)
    {
        for (int y = 0; y < LYNX_H; y++)
            for (int i = 0; i < 16; i++)
                lyIdx[y][i] = tmsLut[pal[y][i] & 0xFFF];
        return;
    }
    bool again = false;
    for (int y = 0; y < LYNX_H; y++)
    {
        for (int i = 0; i < 16; i++)
        {
            uint16_t c = pal[y][i] & 0xFFF;
            if (lyLut[c] == 0)
            {
                if (lyNUsed >= PIC_COLOURS)
                {
                    again = true;
                    lyIdx[y][i] = lyNear(c);
                    continue;
                }
                lyUsed[lyNUsed] = c;
                picRgb[lyNUsed] = c;
                lyLut[c]        = (uint8_t)lyNUsed++;
                picRgbNew       = true;
            }
            lyIdx[y][i] = lyLut[c];
        }
    }
    if (again)                                  // Next time from the start (the faded ones go).
    {
        for (int i = 1; i < lyNUsed; i++)
            lyLut[lyUsed[i]] = 0;
        lyNUsed = 1;
    }
}

static void lyColoursStart(void)
{
    memset(lyLut, 0, sizeof(lyLut));
    lyNUsed   = 1;                              // 0 is the black around the picture.
    lyUsed[0] = 0;
    memset(picRgb, 0, sizeof(picRgb));
    picRgbNew = true;
}

static inline int lyPix(const uint8_t *pic, int x, int y)
{
    uint8_t b = pic[y * 80 + (x >> 1)];
    return (x & 1) ? (b & 15) : (b >> 4);
}

// The Lynx's pixel at the screen's column x of the turned picture's line, from the top (t, the Lynx's column),
// across (l, its line from the left of the picture).
static inline int lyTurned(const uint8_t *pic, int t, int l, uint8_t *idx)
{
    int x, y;
    if (lyTurn == 2)                            // Clockwise: its column x the line x, its line 101 the left.
    {
        x = t;
        y = LYNX_H - 1 - l;
    }
    else                                        // Anticlockwise: its column 159 the top, its line 0 the left.
    {
        x = LYNX_W - 1 - t;
        y = l;
    }
    *idx = lyIdx[y][lyPix(pic, x, y)];
    return 0;
}

// The last Lynx picture into NabuPic.inl's.
static void LY_HOT lyShow(void)
{
    const uint8_t *pic = lynx_picture();
    lyColours();
    if (lyTurn == 0)
    {
        for (int y = 0; y < PIC_LINES; y++)
        {
            int ly = (y - LY_TOP) >> 1;
            if (y < LY_TOP || ly >= LYNX_H)
            {
                memset(picBuf[y], 0, 256);
                continue;
            }
            if (((y - LY_TOP) & 1) != 0)
            {
                memcpy(picBuf[y], picBuf[y - 1], 256);
                continue;
            }
            uint8_t        row[LYNX_W];
            const uint8_t *s = pic + ly * 80, *c = lyIdx[ly];
            for (int i = 0; i < 80; i++)
            {
                row[2 * i]     = c[s[i] >> 4];
                row[2 * i + 1] = c[s[i] & 15];
            }
            uint8_t *d = picBuf[y];
            for (int x = 0; x < 256; x++)
                d[x] = row[xMap[x]];
        }
    }
    else
    {
        for (int y = 0; y < PIC_LINES; y++)
        {
            uint8_t *d = picBuf[y];
            int      t = y * 2 / 3;                 // 160 columns as 240 lines.
            memset(d, 0, LY_TURN_X);
            memset(d + LY_TURN_X + LY_TURN_W, 0, 256 - LY_TURN_X - LY_TURN_W);
            if (y > 0 && (y * 2 / 3) == ((y - 1) * 2 / 3))
            {
                memcpy(d + LY_TURN_X, picBuf[y - 1] + LY_TURN_X, LY_TURN_W);
                continue;
            }
            for (int x = 0; x < LY_TURN_W; x++)
                (void)lyTurned(pic, t, tMap[x], &d[LY_TURN_X + x]);
        }
    }
    picBorder = 0;
}

// ---------------------------------------------------------------------------
// A TMS9918A: Graphics II.
// ---------------------------------------------------------------------------
static void lyTmsColours(void)
{
    for (int c = 0; c < 4096; c++)
    {
        int      r = (c >> 8) & 15, g = (c >> 4) & 15, b = c & 15;
        uint32_t best = 0xFFFFFFFF;
        for (int k = 1; k < 16; k++)
        {
            uint16_t t  = tmsColours[k];
            int      dr = r - (int)(t >> 8), dg = g - (int)((t >> 4) & 15), db = b - (int)(t & 15);
            uint32_t d  = (uint32_t)(3 * dr * dr + 4 * dg * dg + 2 * db * db);
            if (d < best)
            {
                best      = d;
                tmsLut[c] = (uint8_t)k;
            }
        }
    }
    for (int a = 0; a < 16; a++)
    {
        for (int b = 0; b < 16; b++)
        {
            uint16_t x = tmsColours[a], y = tmsColours[b];
            int dr = (int)(x >> 8) - (int)(y >> 8), dg = (int)((x >> 4) & 15) - (int)((y >> 4) & 15), db = (int)(x & 15) - (int)(y & 15);
            int d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
            tmsDist[a * 16 + b] = (uint8_t)(d > 255 ? 255 : d);
        }
    }
}

static void LY_HOT lyTmsBuild(void)
{
    const uint8_t *pic = lynx_picture();
    lyColours();
    for (int y = 0; y < TMS_H; y++)
    {
        uint8_t line[256];
        if (lyTurn == 0)
        {
            int            ly = y * LYNX_H / TMS_H;
            const uint8_t *c  = lyIdx[ly];
            for (int x = 0; x < 256; x++)
                line[x] = c[lyPix(pic, xMap[x], ly)];
        }
        else
        {
            int t = y * LYNX_W / TMS_H;
            memset(line, 1, sizeof(line));
            for (int x = 0; x < LYNX_H; x++)
                (void)lyTurned(pic, t, x, &line[LY_TMS_TURN_X + x]);
        }
        for (int cx = 0; cx < 32; cx++)
        {
            uint8_t *px = &line[cx * 8], n[16] = { 0 }, a = 1, b = 0, pat = 0;
            for (int i = 0; i < 8; i++)
                n[px[i]]++;
            for (int k = 1; k < 16; k++)
                if (n[k] > n[a])
                    a = (uint8_t)k;
            for (int k = 1; k < 16; k++)
                if (k != a && n[k] > 0 && (b == 0 || n[k] > n[b]))
                    b = (uint8_t)k;
            if (b == 0)
                b = a;
            else
            {
                for (int i = 0; i < 8; i++)
                    if (px[i] == a || (px[i] != b && tmsDist[px[i] * 16 + a] < tmsDist[px[i] * 16 + b]))
                        pat |= (uint8_t)(0x80 >> i);
            }
            unsigned at = (unsigned)(((y >> 3) * 32 + cx) * 8 + (y & 7));
            tmsWant[at]             = pat;
            tmsWant[TMS_BYTES + at] = (uint8_t)((a << 4) | b);
        }
    }
    tmsDirty = true;
    tmsSame  = 0;
}

static bool LY_HOT lyTmsSend(t_Z80CPU *cpu)
{
    if (!tmsDirty)
        return false;
    unsigned i = tmsAt;
    for (int n = 0; n < 512; n++, i++)
    {
        if (i >= 2 * TMS_BYTES)
            i = 0;
        if (tmsWant[i] == tmsHas[i])
        {
            if (++tmsSame >= 2 * TMS_BYTES)
            {
                tmsAt    = (uint16_t)i;
                tmsDirty = false;
                return false;
            }
            continue;
        }
        tmsSame = 0;
        unsigned a = i < TMS_BYTES ? i : TMS_COLOURS + i - TMS_BYTES;
        if (!tmsAddr || tmsNext != a)
        {
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)a);
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)((a >> 8) | 0x40));
            tmsAddr = true;
        }
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, tmsWant[i]);
        tmsHas[i] = tmsWant[i];
        tmsNext   = (uint16_t)(a + 1);
        tmsAt     = (uint16_t)(i + 1);
        return true;
    }
    tmsAt = (uint16_t)i;
    return true;
}

static void lyTmsStart(t_Z80CPU *cpu)
{
    static const uint8_t regs[8] = { 0x02, 0xC0, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };
    memset(tmsWant, 0, 2 * TMS_BYTES);
    memset(tmsHas, 0, 2 * TMS_BYTES);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x80);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x81);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x00);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x40);
    for (unsigned a = 0; a < 0x3800; a++)
    {
        uint8_t v = 0;
        if (a >= TMS_NAMES && a < TMS_NAMES + 768)
            v = (uint8_t)(a - TMS_NAMES);
        else if (a == 0x1B00)
            v = 0xD0;                                           // No sprites.
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, v);
    }
    for (int i = 0; i < 8; i++)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, regs[i]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | i));
    }
    tmsAt   = tmsNext = tmsSame = 0;
    tmsAddr = false;
    tmsLate = 0;
    tmsDirty = false;
#ifndef NABU_HOST
    tmsBase   = time_us_64();
    tmsLine   = 0;
    tmsByteAt = 0;
#endif
}

// ---------------------------------------------------------------------------
// The sound: Mikey's channels as the AY's.
// ---------------------------------------------------------------------------
#define LY_AY_HZ        1789773u                // The NABU's AY-3-8910.
#define DAC_RING        2048                    // Samples: (Lynx clock, level) as the game wrote them.
#define DAC_HZ          15720                   // The timer plays them, as the lines make them.
#define DAC_AHEAD       256

static uint8_t           ayWas[16];
static bool              ayKnown[16];
static volatile bool     dacTalk;               // Channel C is the samples'.
static uint8_t           dacRing[DAC_RING];
static volatile uint32_t dacIn, dacOut;
static volatile bool     dacGo;                 // The timer plays (DAC_AHEAD were there).
static int               dacTimer = -1;
static uint32_t          dacLast;               // Frames since the last sample: back to the tone after 4.
static int               dacLevel;
static uint8_t           dacVol[64];            // A level (of 64) as the AY's volume.

static void lyAy(int r, uint8_t v)
{
    if (ayKnown[r] && ayWas[r] == v)
        return;
    ayKnown[r] = true;
    ayWas[r]   = v;
    NabuConsole_Psg(&nfwCpu, r, v);
}

static uint8_t lyVolume(int level)              // 0-127, as the swing, as the AY's 0-15 (3 dB a step).
{
    if (level <= 0)
        return 0;
    int v = 15;
    for (int a = 127 * 10; v > 0 && level * 10 < a * 7 / 10; a = a * 7 / 10)
        v--;
    return (uint8_t)v;
}

static void lySound(void)
{
    lynx_voice_t v[4];
    lynx_sound(v);
    for (int i = 0; i < 4; i++)                 // Above what is heard (a timer run as fast as it goes): none.
        if (v[i].hz_x16 > 16000u * 16u)
            v[i].level = 0;
    int order[4] = { 0, 1, 2, 3 };
    for (int i = 0; i < 4; i++)                 // The loudest first.
        for (int j = i + 1; j < 4; j++)
            if (v[order[j]].level > v[order[i]].level)
            {
                int t    = order[i];
                order[i] = order[j];
                order[j] = t;
            }
    int     chans = dacTalk ? 2 : 3;
    uint8_t mix = 0x3F, noiseP = 0;
    bool    noiseSet = false;
    for (int c = 0; c < 3; c++)
    {
        if (c >= chans)
            continue;
        const lynx_voice_t *s = &v[order[c]];
        uint8_t vol = s->hz_x16 != 0 ? lyVolume(s->level) : 0;
        if (vol != 0 && !s->noise)
        {
            uint32_t p = s->hz_x16 != 0 ? LY_AY_HZ / s->hz_x16 : 0;   // clock / (16 f), f = hz_x16 / 16.
            if (p < 1)
                p = 1;
            if (p > 4095)
                vol = 0;
            else
            {
                lyAy(c * 2, (uint8_t)p);
                lyAy(c * 2 + 1, (uint8_t)(p >> 8));
                mix &= (uint8_t)~(1 << c);
            }
        }
        else if (vol != 0)
        {
            if (!noiseSet)
            {
                uint32_t p = LY_AY_HZ / s->hz_x16;                      // The noise's rate, as the AY's: its LFSR
                noiseP     = (uint8_t)(p < 1 ? 1 : p > 31 ? 31 : p);   // clocks at the same /16.
                noiseSet   = true;
            }
            mix &= (uint8_t)~(8 << c);
        }
        lyAy(8 + c, vol);
    }
    if (noiseSet)
        lyAy(6, noiseP);
    if (dacTalk)
        mix |= 0x24;                                            // C: neither (its volume is the samples').
    lyAy(7, (uint8_t)(0x40 | mix));                              // The NABU's port directions: A out, B in.
}

static void lySoundAgain(void)                                  // After the help, which silenced it.
{
    memset(ayKnown, 0, sizeof(ayKnown));
    for (int r = 0; r < 14; r++)
        NabuConsole_PsgForget(r);
    lySound();
}

// Handy's: a game's samples (the four outputs added, -1024 to 1016) when they change. Only the last of each line
// is kept, so they are at most the lines' rate.
void lynx_dac(uint64_t clock, int level)
{
    (void)clock;
    dacLevel = level;
    dacLast  = 0;
    if (!dacTalk)
        dacTalk = true;
}

static void LY_HOT lyDacTick(void *ctx)                         // In the timer's interrupt.
{
    (void)ctx;
    uint32_t at = dacOut;
    if (!dacGo)
    {
        if (dacIn - at < DAC_AHEAD)
            return;
        dacGo = true;                                           // Some ahead first: the lines come in bursts.
    }
    if (at == dacIn)
    {
        dacGo = false;                                          // The level stays.
        return;
    }
    uint8_t v = dacRing[at % DAC_RING];
    dacOut    = at + 1;
    napp->out(NABU_IO_PSG_ADDR, 10);                            // (An interrupt's register is its own: NabuNative.c.)
    napp->out(NABU_IO_PSG_DATA, v);
}

static void LY_HOT lyDacLine(void)
{
    if (!dacTalk)
        return;
    int l = (dacLevel + 1024) >> 5;                             // 0-63
    uint8_t v = dacVol[l < 0 ? 0 : l > 63 ? 63 : l];
    if (dacTimer < 0)
    {
        NabuConsole_Psg(&nfwCpu, 10, v);
        return;
    }
    if (dacIn - dacOut < DAC_RING)
    {
        dacRing[dacIn % DAC_RING] = v;
        dacIn++;
    }
}

static void lyDacFrame(void)                                    // A frame without samples: after 4, the tone again.
{
    if (dacTalk && ++dacLast >= 4)
    {
        dacTalk = false;
        dacGo   = false;
        dacOut  = dacIn;
        ayKnown[10] = false;
    }
}

static void lyDacStart(void)
{
    static const uint16_t ay[16] = { 0, 11, 15, 22, 32, 47, 64, 108, 129, 206, 295, 377, 497, 653, 801, 1000 };   // Its levels' swing.
    for (int i = 0; i < 64; i++)                                // A level as the AY's nearest volume.
    {
        int want = i * 1000 / 63, best = 0;
        for (int v = 1; v < 16; v++)
            if (abs(ay[v] - want) < abs(ay[best] - want))
                best = v;
        dacVol[i] = (uint8_t)best;
    }
    dacTalk = false;
    dacGo   = false;
    dacIn = dacOut = 0;
    dacLast  = 0;
    dacLevel = 0;
    lynx_dac_on(true);
#ifndef NABU_HOST
    if (dacTimer < 0)
        dacTimer = napp_timer(DAC_HZ, lyDacTick, NULL);
#endif
}

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static void lyControls(void)
{
    uint8_t  p = NabuConsole_NesPad(0);                         // A 01, B 02, SELECT 04, START 08, up 10, down 20, left 40, right 80.
    uint32_t b = 0;
    bool     u = p & 0x10, d = p & 0x20, l = p & 0x40, r = p & 0x80;
    if (lyTurn == 2)                                            // Clockwise: its left at the top.
    {
        bool t = u;
        u = r; r = d; d = l; l = t;
    }
    else if (lyTurn == 1)                                       // Anticlockwise: its left at the bottom.
    {
        bool t = u;
        u = l; l = d; d = r; r = t;
    }
    if (p & 0x01) b |= LYNX_A;
    if (p & 0x02) b |= LYNX_B;
    if (p & 0x04) b |= LYNX_OPT1;
    if (p & 0x08) b |= LYNX_PAUSE;
    if (u) b |= LYNX_UP;
    if (d) b |= LYNX_DOWN;
    if (l) b |= LYNX_LEFT;
    if (r) b |= LYNX_RIGHT;
    if (NabuConsole_Digit(1)) b |= LYNX_OPT1;
    if (NabuConsole_Digit(2)) b |= LYNX_OPT2;
    if (lyPressFor > 0)
    {
        b |= lyPress;
        if (--lyPressFor == 0)
            lyPress = 0;
    }
    lynx_set_buttons(b);
}

// ---------------------------------------------------------------------------
// A line of the F18A's (or the TMS9918A's): the Lynx's share of it.
// ---------------------------------------------------------------------------
static void LY_HOT lyRun(void)
{
    lyAcc += 16000000ull * 1001u;                               // 16 MHz / (59.94 * 262)
    uint32_t ticks = (uint32_t)(lyAcc / (60000u * 262u));
    lyAcc -= (uint64_t)ticks * (60000u * 262u);
    lynx_run(ticks);
    lxPoll();
    mikie_ComLynxRx();
    lyDacLine();
}

static void lyFrame(void)                                       // Once a frame, in the vertical blank.
{
    if (++lyTv >= 300)                                          // How it keeps up: 300 frames are 5 s.
    {
        uint64_t now = napp->micros();
        char     line[100];
        snprintf(line, sizeof(line), "NabuLynx: 300 frames in %lu ms, %lu Lynx pictures", (unsigned long)((now - lyT0) / 1000),
                 (unsigned long)(lynx_frames() - lyPics));
        napp->log(line);
        lyT0   = now;
        lyPics = lynx_frames();
        lyTv   = 0;
    }
    lyControls();
    lySound();
    lyDacFrame();
    if (lynx_frames() != lySeen)
    {
        lySeen  = lynx_frames();
        frReady = true;
    }
}

static void LY_HOT lyTmsLine(t_Z80CPU *cpu)
{
    lyRun();
    if (++lyY >= 262)
        lyY = 0;
    if (lyY == 0)
    {
        lyFrame();
        if (frReady && (!tmsDirty || ++tmsLate >= 3))
        {
            lyTmsBuild();
            frReady = false;
            tmsLate = 0;
        }
#ifdef NABU_HOST
        lyHostFrame();
#endif
    }
#ifdef NABU_HOST
    for (int i = 0; i < TMS_LINE_PER; i++)
        (void)lyTmsSend(cpu);
#endif
}

static void LY_HOT lyLine(t_Z80CPU *cpu)
{
    if (!lyOn)
        return;
    if (tms)
    {
        lyTmsLine(cpu);
        return;
    }
    if (!picStep(cpu))
        return;
    PIC_LINE(cpu);
    lyRun();
    if (picY == 240)
    {
        lyFrame();
        bool due = PIC_DUE();
        if (frReady && due)
        {
            lyShow();
            frReady = false;
        }
        if (due)
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        lyHostFrame();
#endif
    }
}

#ifndef NABU_HOST
static void LY_HOT lyRunLine(t_Z80CPU *cpu)
{
    lyLine(cpu);
    if (!tms)
    {
        picPace();
        return;
    }
    tmsLine++;
    uint64_t now = time_us_64(), due = tmsBase + (uint64_t)tmsLine * 16683u / 262u;
    if (now > due + 50000)
    {
        tmsBase = now;
        tmsLine = 0;
        due     = now;
    }
    while ((now = time_us_64()) < due)
    {
        if (now >= tmsByteAt && lyTmsSend(cpu))
            tmsByteAt = now + TMS_BYTE_US;
    }
}
#else
static void lyRunLine(t_Z80CPU *cpu) { lyLine(cpu); }
#endif

// ---------------------------------------------------------------------------
// The BIOS and the cartridge
// ---------------------------------------------------------------------------
static uint8_t lyBios[512];
static char    lyFile[NAPP_PATH_LEN];                           // The cartridge's name: in a zip, as if next to it.

static bool lyBiosRead(void)
{
    char        path[NAPP_PATH_LEN];
    const char *dir = napp->startDir != NULL ? napp->startDir : "";
    snprintf(path, sizeof(path), "%s%splugins/lynx/lynxboot.img", dir, dir[0] != 0 ? "/" : "");
    if (napp->sdRead(path, 0, lyBios, 512) == 512)
        return true;
    return nfwBios("lynxboot.img", lyBios, 512);
}

static const char *lyWhy(const uint8_t *r, uint32_t size)
{
    if (!lyBiosRead())
        return "Needs lynxboot.img in plugins/lynx/";
    snprintf(lyKey, sizeof(lyKey), "t%08lX", (unsigned long)crc32_of(r, size));
    uint32_t room = lynx_cart_room(r, size);
    static uint8_t *mem;                                        // Kept for the next one, if it is no bigger.
    static uint32_t has;
    if (room > has)
    {
        mem = napp_alloc(room);
        has = mem != NULL ? room : 0;
    }
    if (mem == NULL)
        return "Too big for the plugin's memory";
    int e = lynx_load(r, size, lyBios, mem, room);
    if (e == -3)
        return "plugins/lynx/lynxboot.img is not the Lynx's boot ROM";
    if (e == -2)
        return "Not a Lynx cartridge (its banks)";
    if (e < 0)
        return "Not a Lynx cartridge";
    return NULL;
}

static void lyPicStart(t_Z80CPU *cpu)
{
    PIC_BEGIN();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = false;
        picLine[y].hs = 0;
        picLine[y].v  = (int16_t)y;
    }
    picBorder  = 0;
    picRgbNew  = true;
    f18Restore = true;
}

static void lyStart(t_Z80CPU *cpu, const uint8_t *r, uint32_t size, uint8_t *work)
{
    (void)r;
    (void)size;
    uint8_t cols, vdp;
    int8_t  wide;
    NabuMenu_Screen(&cols, &wide, &vdp);
    tms     = wide >= 0 ? wide != 1 : !NabuF18A_Present(cpu);
    tmsWant = work;
    tmsHas  = tmsWant + 2 * TMS_BYTES;
    for (int x = 0; x < 256; x++)                               // 160 as 256: 2, 2, 1, 2, 1 wide.
        xMap[x] = (uint8_t)(x * 5 / 8);
    for (int x = 0; x < LY_TURN_W; x++)                         // 102 as 122: 5 to 6.
        tMap[x] = (uint8_t)(x * 5 / 6 < LYNX_H ? x * 5 / 6 : LYNX_H - 1);
    lyTurn = napp_cfg_get(lyKey, lynx_cart_rotation());       // As it was last time, else as its header says.
    if (lyTurn < 0 || lyTurn > 2)
        lyTurn = 0;
    lyTv   = 0;
    lyPics = 0;
    lyT0   = napp->micros();
    lynx_reset();
    lxReset();
    lySeen  = 0;
    frReady = false;
    lyAcc   = 0;
    lyY     = 0;
    lyPress = 0;
    lyPressFor = 0;
    memset(ayKnown, 0, sizeof(ayKnown));
    lyDacStart();
    memset(picBuf, 0, sizeof(picBuf));
    lyTmsColours();
    lyColoursStart();
    if (tms)
        lyTmsStart(cpu);
    else
    {
        picTimeStart();
        lyPicStart(cpu);
    }
    lyOn = true;
    char line[120];
    snprintf(line, sizeof(line), "NabuLynx: '%.32s' %s, %s, %s%s", lynx_cart_name(), lyKey, lyTurn == 0 ? "upright" : lyTurn == 2 ? "turned clockwise" : "turned anticlockwise",
             tms ? "TMS9918A" : "F18A", dacTimer >= 0 ? "" : ", samples without a timer");
    napp->log(line);
}

static void lyRedraw(t_Z80CPU *cpu)
{
    lySoundAgain();
    if (tms)
    {
        lyTmsStart(cpu);
        frReady = true;
        return;
    }
#ifndef NABU_HOST
    {
        int from = picY - 240;
        picBase  = time_us_64() - (uint32_t)((from < 0 ? from + PIC_TV_LINES : from) * PIC_FRAME_US / PIC_TV_LINES);
    }
#endif
    picRedraw(cpu);
    lyPicStart(cpu);
    lyColoursStart();
    frReady = true;
}

// ---------------------------------------------------------------------------
// The plugin: napp_cart.inl, its menu on TV/NABU.
// ---------------------------------------------------------------------------
static const char *lyTurnName(void)
{
    return lyTurn == 0 ? "Upright" : lyTurn == 2 ? "Turned right" : "Turned left";
}
static void lyTurnDo(int d)                                     // Upright, clockwise, anticlockwise.
{
    static const int next[3] = { 2, 0, 1 }, prev[3] = { 1, 2, 0 };
    lyTurn = d < 0 ? prev[lyTurn] : next[lyTurn];
    memset(picBuf, 0, sizeof(picBuf));
    napp_cfg_set(lyKey, lyTurn);
}
static const char *lyButtonsName(void) { return nfwFire ? "Fire is B" : "Fire is A"; }
static void lyButtonsDo(int d)
{
    (void)d;
    nfwFire = !nfwFire;
    napp_cfg_set("swapbuttons", nfwFire);
}
static const char *lyPressName(uint32_t bit) { return (lyPress & bit) ? "When back" : "Press"; }
static const char *lyOpt1Name(void)  { return lyPressName(LYNX_OPT1); }
static const char *lyOpt2Name(void)  { return lyPressName(LYNX_OPT2); }
static const char *lyPauseName(void) { return lyPressName(LYNX_PAUSE); }
static void lyPressDo(uint32_t bit)
{
    lyPress   ^= bit;
    lyPressFor = 10;
}
static void lyOpt1Do(int d)  { (void)d; lyPressDo(LYNX_OPT1); }
static void lyOpt2Do(int d)  { (void)d; lyPressDo(LYNX_OPT2); }
static void lyPauseDo(int d) { (void)d; lyPressDo(LYNX_PAUSE); }
static const t_NappSetting lySet[] = {
    { "Picture (saved)", lyTurnName, lyTurnDo },
    { "Buttons (saved)", lyButtonsName, lyButtonsDo },
    { "Option 1", lyOpt1Name, lyOpt1Do },
    { "Option 2", lyOpt2Name, lyOpt2Do },
    { "Pause", lyPauseName, lyPauseDo },
    LB_SETTING,
};
static const char *const lyHelp[] = {
    " Joystick 1, or the arrows: the d-pad",
    " A: fire, space bar, >>> or NO",
    " B: button 2, <<< or YES",
    " Option 1: 1 or TAB",
    " Option 2: 2",
    " Pause: RETURN or PAUSE",
    " Option 1, 2 and Pause are here too:",
    "   they are pressed when it is back.",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};

#define NAPC_TITLE          "Atari Lynx"
#define NAPC_HINT           ".lnx, or .zip in lynx/"
#define NAPC_ROM_MAX        0x100040
#define NAPC_AFTER          0
#define NAPC_WORK           (4 * TMS_BYTES)
#define NAPC_WHY(r, n)      lyWhy(r, n)
#define NAPC_START          lyStart
#define NAPC_LINE           lyLine
#define NAPC_RUN            lyRunLine
#define NAPC_HELP           lyHelp
#define NAPC_SET            lySet
#define NAPC_NSET           6
#define NAPC_REDRAW         lyRedraw
#define NAPC_ZIP            lyZip
#define NAPC_BEFORE         (nfwFire = napp_cfg_get("swapbuttons", 0) != 0)

// ---------------------------------------------------------------------------
// A .zip: its cartridge, or the one chosen of those in it.
// ---------------------------------------------------------------------------
#include "../../src/drivers/NABU/NabuZip.inl"

#define LYZ_MAX         64
#define LYZ_ZIP_MAX     (1024 * 1024)
#define LYZ_ROWS        18

typedef struct { const uint8_t *dir; char name[NAPP_ENT_NAME]; } t_LyZip;

static bool lyZipExt(const char *n)
{
    const char *dot = strrchr(n, '.');
    return dot != NULL && (strcasecmp(dot, ".lnx") == 0 || strcasecmp(dot, ".lyx") == 0 || strcasecmp(dot, ".o") == 0);
}

static int lyZipChoose(const t_LyZip *z, int n, const char *file)
{
    int sel = 0, top = 0;
    for (int i = 0; i < n; i++)
    {
        if (strstr(z[i].name, "[!]") != NULL)
        {
            sel = i;
            break;
        }
    }
    const char *slash = strrchr(file, '/');
    key_joy(true);
    con_init(0);
    con_clear();
    int w = con_cols(), k;
    for (;;)
    {
        char line[NAPP_ENT_NAME + 4];
        con_inverse(1);
        con_text(0, 0, w, " Atari Lynx: which cartridge?");
        con_inverse(0);
        con_text(0, 1, w, slash != NULL ? slash + 1 : file);
        if (sel < top)
            top = sel;
        if (sel >= top + LYZ_ROWS)
            top = sel - LYZ_ROWS + 1;
        for (int r = 0; r < LYZ_ROWS; r++)
        {
            int i = top + r;
            line[0] = 0;
            if (i < n)
                snprintf(line, sizeof(line), " %.*s", (int)(strrchr(z[i].name, '.') - z[i].name), z[i].name);
            con_inverse(i == sel);
            con_text(0, 3 + r, w, line);
            con_inverse(0);
        }
        con_text(0, 23, w, w >= 40 ? " RETURN: play it   ESC: the menu" : " RETURN: play  ESC: menu");
        con_show();
        k = key_wait();
        if (k == K_UP && sel > 0)
            sel--;
        else if (k == K_DOWN && sel + 1 < n)
            sel++;
        else if (k == K_LEFT || k == K_BACK)
            sel = sel > LYZ_ROWS ? sel - LYZ_ROWS : 0;
        else if (k == K_RIGHT || k == K_FWD)
            sel = sel + LYZ_ROWS < n ? sel + LYZ_ROWS : n - 1;
        else if (k == K_ENTER || k == K_YES || k == K_ESC || k == K_NO)
            break;
    }
    con_clear();
    con_show();
    key_joy(false);
    return k == K_ESC || k == K_NO ? -1 : sel;
}

static const char *lyZip(const char *file, uint8_t **cart, uint32_t *size)
{
    uint32_t zsize = *size;
    if (zsize > LYZ_ZIP_MAX)
        return "Too big a zip";
    uint8_t *zip = napp_alloc(zsize);
    t_LyZip *z   = napp_alloc(sizeof(t_LyZip) * LYZ_MAX);
    if (zip == NULL || z == NULL)
        return "Not enough memory";
    if (napp->sdRead(file, 0, zip, zsize) != (int)zsize)
        return "Cannot read it";
    int            files, n = 0;
    const uint8_t *dir = zipDir(zip, zsize, &files);
    for (int i = 0; dir != NULL && i < files && n < LYZ_MAX && dir + 46 <= zip + zsize && zip32(dir) == 0x02014B50; i++)
    {
        int len = dir[28] | (dir[29] << 8), base = 0;
        if (dir + 46 + len > zip + zsize)
            break;
        for (int k = 0; k < len; k++)
        {
            if (dir[46 + k] == '/')
                base = k + 1;
        }
        int      nl   = len - base < NAPP_ENT_NAME - 1 ? len - base : NAPP_ENT_NAME - 1;
        uint32_t want = zip32(dir + 24);
        memcpy(z[n].name, dir + 46 + base, (size_t)nl);
        z[n].name[nl] = 0;
        if (nl > 0 && lyZipExt(z[n].name) && want >= 16 && want <= NAPC_ROM_MAX)
            z[n++].dir = dir;
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    if (n == 0)
        return "No Lynx cartridge in the zip";
    int c = n == 1 ? 0 : lyZipChoose(z, n, file);
    if (c < 0)
        return "";
    uint32_t want = zip32(z[c].dir + 24), crc = zip32(z[c].dir + 16);
    uint8_t *out  = napp_alloc(want);
    if (out == NULL)
        return "Too big for the plugin's memory";
    if (!zipRead(zip, zsize, z[c].name, crc, out, want))
        return "Cannot unpack the zip";
    const char *slash = strrchr(file, '/');
    snprintf(lyFile, sizeof(lyFile), "%.*s%s", slash != NULL ? (int)(slash - file) + 1 : 0, file, z[c].name);
    char line[NAPP_ENT_NAME + 40];
    snprintf(line, sizeof(line), "NabuLynx: %s from the zip (%d in it)", z[c].name, n);
    napp->log(line);
    *cart = out;
    *size = want;
    return NULL;
}

static bool nfwPicShot(t_NappShot *s);
static bool nfwG2Shot(t_NappShot *s, const uint8_t *pat, const uint8_t *col);
static bool lyShot(t_NappShot *s)
{
    if (!tms)
        return nfwPicShot(s);
    return nfwG2Shot(s, tmsWant, tmsWant + TMS_BYTES);      // A TMS9918A's is not in picBuf.
}
#define NAPP_SHOT           lyShot
#include "napp_cart.inl"
