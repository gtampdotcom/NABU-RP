/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuAgi.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Sierra's AGI (version 2) games: the interpreter
//
//                  Logics, pictures, views, sounds and the parser of a game whose files the one who includes
//                  it has put in agiF[]. It needs nothing else: agiFrame() 60 times a second, agiDraw() for
//                  the picture, agiHostKey() and agiHostPsg() from the includer.
//
//                  The screen is AGI's 40 by 25 characters, each of 6 by 8 dots, so 240 by 200 dots: a
//                  picture pixel (160 across) is 1 or 2 dots, 2 pixels are 3. Its colours are the 16 of EGA.
//                  The picture and the objects are drawn again each time; text and windows are on top. Then
//                  every fifth line is shown twice, 240 lines, so that it is as high as on a PC's monitor.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUAGI_INL
#define NABUAGI_INL

#ifndef AGI_HOT
#define AGI_HOT
#endif

#define AGI_W           160
#define AGI_H           168
#define AGI_OBJS        48
#define AGI_X0          8                   // Where column 0 is, in dots.
#define AGI_Y0          0
#define AGI_KEYS        50
#define AGI_LINE        40

// Files.
enum { AF_LOGDIR, AF_PICDIR, AF_VIEWDIR, AF_SNDDIR, AF_OBJECT, AF_WORDS, AF_VOL0, AF_FILES = AF_VOL0 + 16 };
static uint8_t  *agiF[AF_FILES];
static uint32_t  agiFLen[AF_FILES];

// AGI v3 (Gold Rush, KQ4, Manhunter): one <game>DIR for the four directories, 7-byte headers in <game>VOL.n,
// resources packed by LZW (kept unpacked in the arena once read) and pictures whose colours are nibbles.
// The arena: the cartridge's banks (agiAr[0], after agiWork) and what is left past the files and a saved game.
#define AGI_WORK_PIC     20480                  // agiWork: LZW's tables (20K), then a picture's bytes
#define AGI_WORK_MAX     65536
static bool      agiV3, agiResLzw, agiResNib;
static uint8_t  *agiWork;
static uint8_t  *agiAr[2];
static uint32_t  agiArLen[2], agiArAt[2];
static uint8_t  *agiLzc[4][256];
static int       agiLzN, agiLzFail, agiFlushes;
static int       agiPriBase = 48;

// From the includer.
#include <stddef.h>
static int  agiHostKey(void);               // A NABU key, 0x100 | the joystick's bits, 0x200 | a PC scan code, or -1.
static void agiHostPsg(int reg, int value);
static uint8_t *agiHostSaveBuf(uint32_t *max);                      // Room for a saved game, or NULL.
static bool     agiHostSave(int slot, const uint8_t *buf, uint32_t len);
static int      agiHostLoad(int slot, uint8_t *buf, uint32_t len);  // Bytes read from its start; -1: none.

// Object flags.
#define AO_DRAWN        0x0001
#define AO_IGNBLOCKS    0x0002
#define AO_FIXPRI       0x0004
#define AO_IGNHORIZON   0x0008
#define AO_UPDATE       0x0010
#define AO_CYCLING      0x0020
#define AO_ANIMATED     0x0040
#define AO_ONWATER      0x0100
#define AO_IGNOBJS      0x0200
#define AO_UPDATEPOS    0x0400
#define AO_ONLAND       0x0800
#define AO_DONTUPDATE   0x1000
#define AO_FIXLOOP      0x2000
#define AO_DIDNTMOVE    0x4000
#define AO_LIVE         (AO_ANIMATED | AO_UPDATE | AO_DRAWN)

enum { AM_NORMAL, AM_WANDER, AM_FOLLOW, AM_MOVETO };
enum { AC_NORMAL, AC_ENDLOOP, AC_REVLOOP, AC_REVERSE };
enum { AW_NONE, AW_PRINT, AW_STRING, AW_NUM, AW_STATUS, AW_PAUSE, AW_QUIT, AW_RESTART, AW_PRI, AW_KEY, AW_SLOT, AW_DESC, AW_MENU };

// have.key() that found none: where, so that a logic going round waiting for a key (as help screens
// do, in one cycle) waits for one instead.
static bool     agiKeyMiss;
static int      agiLoopLog = -1;
static uint16_t agiLoopIp;

typedef struct
{
    int16_t        x, y, px, py;            // Bottom left. The last ones.
    uint16_t       flags;
    uint8_t        view, loop, cel, loops, cels, xs, ys, pri;
    uint8_t        stepSize, stepTime, stepCount, cycleTime, cycleCount;
    uint8_t        dir, motion, cycle, loopFlag;
    uint8_t        p1, p2, p3, p4;          // Move to: x, y, step, flag. Follow: step, flag, count. Wander: count.
    const uint8_t *vp, *lp, *cp;            // View, loop, cel.
} t_AgiObj;

typedef struct { uint8_t *code, *msg; uint16_t size, scan; uint8_t nmsg; bool ok; } t_AgiLog;
typedef struct { uint8_t log; uint16_t ip; } t_AgiFrame;
typedef struct { const uint8_t *p; uint16_t left; uint8_t att; uint16_t div; uint8_t noise; bool done; } t_AgiVoice;

static uint8_t     agiPic[AGI_H][AGI_W];    // Low nibble the colour, high the priority.
static uint8_t     agiComp[AGI_H][AGI_W];
static uint8_t     agiVar[256], agiFlag[32];
static char        agiStr[24][AGI_LINE + 1];
static t_AgiObj    agiObj[AGI_OBJS];
static t_AgiLog    agiLog[256];
static t_AgiFrame  agiStack[24];
static int         agiSp;
static uint8_t     agiObjRoom[256];
static int         agiItems;
static uint8_t     agiKeyLo[AGI_KEYS], agiKeyHi[AGI_KEYS], agiKeyCtl[AGI_KEYS];
static int         agiKeyN;
static uint8_t     agiCtl[256];
static bool        agiPlayer, agiInput, agiStatus, agiTextMode, agiPicShown, agiBlockOn, agiDirty;
static int         agiHorizon, agiPlayTop, agiInputRow, agiStatusRow, agiBx1, agiBy1, agiBx2, agiBy2;
static uint8_t     agiFg, agiBg, agiCursor;
static uint8_t     agiChr[25][40], agiAtr[25][40];      // Attribute 0xFF: nothing there.
static uint8_t     agiSavChr[25][40], agiSavAtr[25][40];
static char        agiLine[AGI_LINE + 1];
static int         agiLineLen;
static uint16_t    agiWord[10];
static int         agiWords;
static char        agiTyped[10][24];        // The words as typed (%w), the one not known last.
static int         agiTypedN;
static int         agiFrames, agiClock;
static uint32_t    agiRnd = 12345;
static int         agiJoyDir;
static int         agiLastScore = -1, agiLastSound = -1;

// What is being waited for.
static int         agiWait, agiWaitUntil, agiWaitArg, agiWaitMax, agiWaitRow, agiWaitCol;
static bool        agiRunning;              // Logic is half way.
static struct { bool on; int r, c, w, h; char text[20][41]; } agiWin;

// Sound.
static t_AgiVoice  agiVoice[4];
static bool        agiPlaying;
static uint8_t     agiSoundFlag, agiPsgNow[16];

static uint8_t     agiDotPx[240];
static uint8_t     agiPriY[AGI_H];

#include "NabuAgiFont.h"

// ---------------------------------------------------------------------------
// Small things
// ---------------------------------------------------------------------------
static AGI_HOT bool agiGetFlag(int f) { return (agiFlag[f >> 3] >> (f & 7)) & 1; }
static AGI_HOT void agiSetFlag(int f, bool on)
{
    if (on)
        agiFlag[f >> 3] |= (uint8_t)(1 << (f & 7));
    else
        agiFlag[f >> 3] &= (uint8_t)~(1 << (f & 7));
}

static AGI_HOT int agiRandom(int n)
{
    agiRnd = agiRnd * 1103515245u + 12345u;
    return n <= 0 ? 0 : (int)((agiRnd >> 16) % (uint32_t)n);
}

static AGI_HOT uint8_t *agiArenaGet(uint32_t n)
{
    n = (n + 3) & ~3u;
    for (int k = 0; k < 2; k++)
    {
        if (agiAr[k] != NULL && agiArAt[k] + n <= agiArLen[k])
        {
            uint8_t *p = agiAr[k] + agiArAt[k];
            agiArAt[k] += n;
            return p;
        }
    }
    return NULL;
}

static AGI_HOT bool agiInArena(const uint8_t *p)
{
    for (int k = 0; k < 2; k++)
        if (agiAr[k] != NULL && p >= agiAr[k] && p < agiAr[k] + agiArLen[k])
            return true;
    return false;
}

static AGI_HOT uint32_t agiArenaFree(void)
{
    uint32_t f = 0;
    for (int k = 0; k < 2; k++)
        if (agiAr[k] != NULL)
            f += agiArLen[k] - agiArAt[k];
    return f;
}

// AGI v3's LZW, as ScummVM's agi/lzw.cpp has it: codes of 9 bits growing to 11, 256 starts over, 257 ends.
static AGI_HOT bool agiLzw(const uint8_t *in, uint32_t clen, uint8_t *out, uint32_t len)
{
    uint16_t      *prefix = (uint16_t *)agiWork;
    uint8_t       *append = agiWork + 8192, *stack = agiWork + 12288, *end = out + len;
    const uint8_t *ie = in + clen;
    uint32_t       buf = 0;
    int            cnt = 0, bits = 9, next = 257, old, nw, c;
#define AGI_CODE(r) do { while (cnt <= 24) { buf |= (uint32_t)(in < ie ? *in : 0) << cnt; in++; cnt += 8; } \
                         r = (int)(buf & ((1u << bits) - 1)); buf >>= bits; cnt -= bits; } while (0)
    AGI_CODE(old);
    c = old;
    AGI_CODE(nw);
    while (out < end && nw != 0x101)
    {
        if (nw == 0x100)                            // Start over.
        {
            next = 258;
            bits = 9;
            AGI_CODE(old);
            c = old;
            *out++ = (uint8_t)c;
            AGI_CODE(nw);
            continue;
        }
        uint8_t *s = stack;
        int      code = nw;
        if (nw >= next)                             // The code being made: the last string and its first.
        {
            *s++ = (uint8_t)c;
            code = old;
        }
        for (int i = 0; code > 255; )
        {
            if (code >= 4096 || i++ >= 4000)
                return false;
            *s++ = append[code];
            code = prefix[code];
        }
        *s = (uint8_t)code;
        c = *s;
        while (s >= stack && out < end)
            *out++ = *s--;
        if (next > (1 << bits) - 2 && bits < 11)
            bits++;
        if (next < 4096)
        {
            prefix[next] = (uint16_t)old;
            append[next] = (uint8_t)c;
        }
        next++;
        old = nw;
        AGI_CODE(nw);
    }
#undef AGI_CODE
    return true;
}

// A v3 picture with nibble colours (F0 and F2 take half a byte, the rest shifted after it) as bytes.
static AGI_HOT uint32_t agiNibPic(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t max)
{
    uint32_t i = 0, o = 0;
    bool     half = false;
    while (i < n && o + 2 <= max)
    {
        uint8_t b = in[i++];
        if (half)
            b = (uint8_t)((b << 4) | (i < n ? in[i] >> 4 : 0));
        out[o++] = b;
        if (b == 0xFF)
            break;
        if (b == 0xF0 || b == 0xF2)
        {
            if (i >= n)
                break;
            if (!half)
                out[o++] = in[i] >> 4;
            else
                out[o++] = in[i++] & 15;
            half = !half;
        }
    }
    return o;
}

static AGI_HOT uint8_t *agiRes(int type, int n, uint16_t *len)
{
    agiResLzw = agiResNib = false;
    uint8_t *d = agiF[type];
    if (d == NULL || (uint32_t)n * 3 + 3 > agiFLen[type])
        return NULL;
    d += n * 3;
    if ((d[0] >> 4) == 15)
        return NULL;
    int      v   = d[0] >> 4;
    uint32_t off = ((uint32_t)(d[0] & 15) << 16) | (d[1] << 8) | d[2];
    uint8_t *vol = agiF[AF_VOL0 + v];
    if (vol == NULL || off + 5 > agiFLen[AF_VOL0 + v])
        return NULL;
    vol += off;
    if (vol[0] != 0x12 || vol[1] != 0x34)
        return NULL;
    if (agiV3)
    {
        uint16_t ul = (uint16_t)(vol[3] | (vol[4] << 8)), cl = (uint16_t)(vol[5] | (vol[6] << 8));
        if (off + 7 + cl > agiFLen[AF_VOL0 + v])
            return NULL;
        if (vol[2] & 0x80)                          // Its colours in nibbles: agiDrawPic unpacks it.
        {
            agiResNib = true;
            *len = cl;
            return vol + 7;
        }
        if (ul == cl)
        {
            *len = ul;
            return vol + 7;
        }
        uint8_t **c = &agiLzc[type & 3][n & 255];
        if (*c == NULL)
        {
            uint8_t *o = agiArenaGet(ul + 8u);
            if (o == NULL || !agiLzw(vol + 7, cl, o, ul))
            {
                agiLzFail++;
                return NULL;
            }
            *c = o;
            agiLzN++;
        }
        agiResLzw = true;
        *len = ul;
        return *c;
    }
    *len = (uint16_t)(vol[3] | (vol[4] << 8));
    if (off + 5 + *len > agiFLen[AF_VOL0 + v])
        return NULL;
    return vol + 5;
}

static AGI_HOT void agiDecrypt(uint8_t *p, uint32_t n)
{
    static const char key[] = "Avis Durgan";
    for (uint32_t i = 0; i < n; i++)
        p[i] ^= (uint8_t)key[i % 11];
}

static AGI_HOT t_AgiLog *agiLogic(int n)
{
    t_AgiLog *l = &agiLog[n & 255];
    if (!l->ok)
    {
        uint16_t len;
        uint8_t *p = agiRes(AF_LOGDIR, n, &len);
        bool     packed = agiResLzw;
        if (p == NULL || len < 2)
            return NULL;
        uint16_t mo = (uint16_t)(p[0] | (p[1] << 8));
        if (mo + 2u + 3u > len)
            return NULL;
        l->code = p + 2;
        l->size = mo;
        l->msg  = p + 2 + mo;
        l->nmsg = l->msg[0];
        uint32_t text = 2u + mo + 3u + 2u * l->nmsg;
        if (text < len && !packed)                 // Packed (v3): its messages are not encrypted.
            agiDecrypt(p + text, len - text);
        l->ok   = true;                             // Its scan start stays: agiReset clears them.
    }
    return l;
}

static AGI_HOT const char *agiMsg(int log, int i)
{
    t_AgiLog *l = agiLogic(log);
    if (l == NULL || i < 1 || i > l->nmsg)
        return "";
    uint16_t off = (uint16_t)(l->msg[1 + 2 * i] | (l->msg[2 + 2 * i] << 8));
    return off == 0 ? "" : (const char *)l->msg + 1 + off;
}

static AGI_HOT const char *agiItemName(int i)
{
    uint8_t *o = agiF[AF_OBJECT];
    if (o == NULL || i < 0 || i >= agiItems)
        return "";
    uint32_t off = (o[3 + 3 * i] | (o[4 + 3 * i] << 8)) + 3u;
    return off < agiFLen[AF_OBJECT] ? (const char *)o + off : "";
}

static AGI_HOT bool agiItemsOk(const uint8_t *o, uint32_t len)
{
    uint32_t names = (o[0] | (o[1] << 8)) + 3u;
    if (len < 6 || (names - 3) % 3 != 0 || names > len)
        return false;
    for (uint32_t i = 3; i + 3 <= names; i += 3)
    {
        if ((o[i] | (o[i + 1] << 8)) + 3u >= len)
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
static AGI_HOT void agiPut(int row, int col, const char *s, uint8_t atr)
{
    for (; *s; s++)
    {
        if (*s == '\n' || col >= 40)
        {
            row++;
            col = 0;
            if (*s == '\n')
                continue;
        }
        if (row < 0 || row >= 25)
            return;
        agiChr[row][col] = (uint8_t)*s;
        agiAtr[row][col] = atr;
        col++;
    }
    agiDirty = true;
}

static AGI_HOT uint8_t agiAttr(void)
{
    if (agiTextMode)
        return (uint8_t)((agiFg & 15) | ((agiBg & 15) << 4));
    return agiBg ? 0xF0 : (uint8_t)(agiFg & 15);
}

static AGI_HOT void agiClearRows(int top, int bottom, int colour)
{
    uint8_t atr = agiTextMode ? (uint8_t)((colour & 15) << 4) : colour ? 0xF0 : 0x00;
    for (int r = top < 0 ? 0 : top; r <= bottom && r < 25; r++)
    {
        memset(agiChr[r], ' ', 40);
        memset(agiAtr[r], atr, 40);
    }
    agiDirty = true;
}

static AGI_HOT void agiStatusLine(void)
{
    if (agiTextMode)
        return;
    if (!agiStatus)
    {
        if (agiStatusRow < 25)
            memset(agiAtr[agiStatusRow], 0xFF, 40);
        agiDirty = true;
        return;
    }
    char s[48];
    agiClearRows(agiStatusRow, agiStatusRow, 15);
    snprintf(s, sizeof(s), " Score:%d of %d", agiVar[3], agiVar[7]);
    agiPut(agiStatusRow, 0, s, 0xF0);
    agiPut(agiStatusRow, 30, agiGetFlag(9) ? "Sound:on" : "Sound:off", 0xF0);
    agiLastScore = agiVar[3];
    agiLastSound = agiGetFlag(9);
}

static AGI_HOT void agiFormat(int log, const char *m, char *out, int size);

// The prompt (string 0) with its %g and the like, as it is shown.
static AGI_HOT const char *agiPrompt(void)
{
    static char p[48];
    agiFormat(0, agiStr[0], p, sizeof(p));
    return p;
}

static AGI_HOT void agiInputLine(void)
{
    if (agiTextMode || agiInputRow >= 25)
        return;
    memset(agiChr[agiInputRow], ' ', 40);
    memset(agiAtr[agiInputRow], agiInput ? 0x0F : 0xFF, 40);
    if (agiInput)
    {
        char s[96];
        snprintf(s, sizeof(s), "%s%s%c", agiPrompt(), agiLine, agiCursor ? agiCursor : '_');
        s[40] = 0;
        agiPut(agiInputRow, 0, s, 0x0F);
    }
    agiDirty = true;
}

// A message with its %v and the like.
static AGI_HOT void agiFormat(int log, const char *m, char *out, int size)
{
    int n = 0, depth = 0;
    while (*m && n < size - 1)
    {
        if (*m == '%' && m[1] && strchr("vmowsg", m[1]) != NULL)
        {
            char kind = m[1];
            int  num  = 0;
            m += 2;
            while (*m >= '0' && *m <= '9')
                num = num * 10 + *m++ - '0';
            char tmp[256];
            tmp[0] = 0;
            if (kind == 'v')
            {
                int width = 0;
                if (*m == '|')
                {
                    m++;
                    while (*m >= '0' && *m <= '9')
                        width = width * 10 + *m++ - '0';
                }
                snprintf(tmp, sizeof(tmp), "%0*d", width, agiVar[num & 255]);
            }
            else if (kind == 'm' && depth == 0)
                agiFormat(log, agiMsg(log, num), tmp, sizeof(tmp));
            else if (kind == 'g' && depth == 0)
                agiFormat(0, agiMsg(0, num), tmp, sizeof(tmp));
            else if (kind == 'o')
                snprintf(tmp, sizeof(tmp), "%s", agiItemName(agiVar[num & 255]));
            else if (kind == 's')
                snprintf(tmp, sizeof(tmp), "%s", agiStr[num % 24]);
            else if (kind == 'w' && num >= 1 && num <= agiTypedN)
                snprintf(tmp, sizeof(tmp), "%s", agiTyped[num - 1]);
            for (char *t = tmp; *t && n < size - 1; t++)
                out[n++] = *t;
            continue;
        }
        if (*m == '\\' && m[1])
            m++;
        out[n++] = *m++;
    }
    out[n] = 0;
}

static AGI_HOT void agiWindow(const char *text, int row, int col, int width)
{
    int  max = width > 0 ? width : 30, lines = 0, wide = 0;
    char *t;

    if (max > 38)
        max = 38;
    memset(&agiWin, 0, sizeof(agiWin));
    while (*text && lines < 20)
    {
        int n = 0, cut = -1;
        while (text[n] && text[n] != '\n' && n < max)
        {
            if (text[n] == ' ')
                cut = n;
            n++;
        }
        if (text[n] && text[n] != '\n' && text[n] != ' ' && cut > 0)
            n = cut;
        t = agiWin.text[lines++];
        memcpy(t, text, (size_t)n);
        t[n] = 0;
        while (n > 0 && t[n - 1] == ' ')
            t[--n] = 0;
        if (n > wide)
            wide = n;
        text += n;
        while (*text == ' ')
            text++;
        if (*text == '\n')
            text++;
    }
    if (wide == 0)
        wide = 1;
    agiWin.w = wide;
    agiWin.h = lines ? lines : 1;
    agiWin.c = col >= 0 ? col : (40 - wide) / 2;
    agiWin.r = row >= 0 ? row : agiPlayTop + (20 - agiWin.h - 1) / 2 + 1;
    if (agiWin.c + wide > 39)
        agiWin.c = 39 - wide;
    if (agiWin.c < 1)
        agiWin.c = 1;
    if (agiWin.r + agiWin.h > 24)
        agiWin.r = 24 - agiWin.h;
    if (agiWin.r < 1)
        agiWin.r = 1;
    agiWin.on = true;
    agiDirty  = true;
}

// ---------------------------------------------------------------------------
// Words
// ---------------------------------------------------------------------------
// The longest word of WORDS.TOK at the start of s. Its length, its number in *num.
static AGI_HOT int agiFindWord(const char *s, int *num)
{
    const uint8_t *w = agiF[AF_WORDS];
    uint32_t       len = agiFLen[AF_WORDS];
    int            best = 0;
    char           word[64];

    if (w == NULL || len < 52 || *s < 'a' || *s > 'z')
        return 0;
    uint32_t at = (w[(*s - 'a') * 2] << 8) | w[(*s - 'a') * 2 + 1];
    if (at == 0)
        return 0;
    int k = 0;
    while (at + 1 < len)
    {
        int keep = w[at++];
        if (keep > k)
            break;
        k = keep;
        uint8_t c;
        do
        {
            if (at >= len)
                return best;
            c = w[at++];
            if (k < 63)
                word[k++] = (char)((c ^ 0x7F) & 0x7F);
        } while (!(c & 0x80));
        word[k] = 0;
        if (at + 2 > len)
            break;
        int number = (w[at] << 8) | w[at + 1];
        at += 2;
        if (word[0] != *s)
            break;
        if (k > best && strncmp(s, word, (size_t)k) == 0 && (s[k] == 0 || s[k] == ' '))
        {
            best = k;
            *num = number;
        }
    }
    return best;
}

static AGI_HOT void agiParse(const char *line)
{
    char s[AGI_LINE + 2];
    int  n = 0;

    for (; *line && n < AGI_LINE; line++)
    {
        char c = *line;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (strchr(",.?!();:[]{}'`-\"", c) != NULL)
            c = ' ';
        if (c == ' ' && (n == 0 || s[n - 1] == ' '))
            continue;
        s[n++] = c;
    }
    while (n > 0 && s[n - 1] == ' ')
        n--;
    s[n] = 0;
    agiWords   = 0;
    agiTypedN  = 0;
    agiVar[9]  = 0;
    agiSetFlag(4, false);
    if (n == 0)
        return;
    for (const char *p = s; *p && agiWords < 10 && agiTypedN < 10;)
    {
        int num = 0, k = agiFindWord(p, &num);
        if (k == 0)                                 // Not known: v9 is its place among the words that count.
        {
            int w = (int)strcspn(p, " ");
            snprintf(agiTyped[agiTypedN++], sizeof(agiTyped[0]), "%.*s", w, p);
            agiVar[9] = (uint8_t)agiTypedN;
            agiWord[agiWords++] = 0xFFFF;           // As ScummVM: a word, so said() of the rest does not match.
            break;
        }
        if (num != 0)                               // 0: one to pass over ("the").
        {
            snprintf(agiTyped[agiTypedN++], sizeof(agiTyped[0]), "%.*s", k, p);
            agiWord[agiWords++] = (uint16_t)num;
        }
        p += k;
        while (*p == ' ')
            p++;
    }
    agiSetFlag(2, true);
}

// ---------------------------------------------------------------------------
// Pictures
// ---------------------------------------------------------------------------
static bool    agiPicOn, agiPriOn;
static uint8_t agiPicCol, agiPriCol, agiPen;

static AGI_HOT void agiPlot(int x, int y)
{
    if (x < 0 || x >= AGI_W || y < 0 || y >= AGI_H)
        return;
    uint8_t *p = &agiPic[y][x];
    if (agiPicOn)
        *p = (uint8_t)((*p & 0xF0) | agiPicCol);
    if (agiPriOn)
        *p = (uint8_t)((*p & 0x0F) | (agiPriCol << 4));
}

static AGI_HOT void agiLine2(int x1, int y1, int x2, int y2)
{
    if (x1 > 159) x1 = 159;
    if (x2 > 159) x2 = 159;
    if (y1 > 167) y1 = 167;
    if (y2 > 167) y2 = 167;
    if (x1 == x2)
    {
        int s = y1 < y2 ? 1 : -1;
        for (int y = y1;; y += s)
        {
            agiPlot(x1, y);
            if (y == y2)
                break;
        }
        return;
    }
    if (y1 == y2)
    {
        int s = x1 < x2 ? 1 : -1;
        for (int x = x1;; x += s)
        {
            agiPlot(x, y1);
            if (x == x2)
                break;
        }
        return;
    }
    int y = y1, x = x1, sy = 1, sx = 1, dy = y2 - y1, dx = x2 - x1, i, det, ey, ex;
    if (dy < 0) { sy = -1; dy = -dy; }
    if (dx < 0) { sx = -1; dx = -dx; }
    if (dy > dx) { i = dy; det = dy; ex = dy / 2; ey = 0; }
    else         { i = dx; det = dx; ey = dx / 2; ex = 0; }
    agiPlot(x, y);
    do
    {
        ey += dy;
        if (ey >= det) { ey -= det; y += sy; }
        ex += dx;
        if (ex >= det) { ex -= det; x += sx; }
        agiPlot(x, y);
    } while (--i > 0);
}

static AGI_HOT bool agiFillable(int x, int y)
{
    uint8_t p = agiPic[y][x];
    if (!agiPriOn && agiPicOn && agiPicCol != 15)
        return (p & 15) == 15;
    if (agiPriOn && !agiPicOn && agiPriCol != 4)
        return (p >> 4) == 4;
    return agiPicOn && (p & 15) == 15 && agiPicCol != 15;
}

// Span by span, with a stack of seeds in agiComp's room.
static AGI_HOT void agiFill(int x, int y)
{
    uint16_t *stack = (uint16_t *)agiComp;
    int       n = 0, max = (int)(sizeof(agiComp) / 2) - 4;

    if (!agiPicOn && !agiPriOn)
        return;
    if (x < 0 || x >= AGI_W || y < 0 || y >= AGI_H || !agiFillable(x, y))
        return;
    stack[n++] = (uint16_t)(y * AGI_W + x);
    while (n > 0)
    {
        int at = stack[--n];
        int sy = at / AGI_W, sx = at % AGI_W;
        if (!agiFillable(sx, sy))
            continue;
        int l = sx, r = sx;
        while (l > 0 && agiFillable(l - 1, sy))
            l--;
        while (r < AGI_W - 1 && agiFillable(r + 1, sy))
            r++;
        for (int i = l; i <= r; i++)
            agiPlot(i, sy);
        for (int d = -1; d <= 1; d += 2)
        {
            int yy = sy + d;
            if (yy < 0 || yy >= AGI_H)
                continue;
            bool in = false;
            for (int i = l; i <= r; i++)
            {
                bool f = agiFillable(i, yy);
                if (f && !in && n < max)
                    stack[n++] = (uint16_t)(yy * AGI_W + i);
                in = f;
            }
        }
    }
}

static uint16_t agiCircle[] =
{
    0x8000,
    0xE000, 0xE000, 0xE000,
    0x7000, 0xF800, 0xF800, 0xF800, 0x7000,
    0x3800, 0x7C00, 0xFE00, 0xFE00, 0xFE00, 0x7C00, 0x3800,
    0x1C00, 0x7F00, 0xFF80, 0xFF80, 0xFF80, 0xFF80, 0xFF80, 0x7F00, 0x1C00,
    0x0E00, 0x3F80, 0x7FC0, 0x7FC0, 0xFFE0, 0xFFE0, 0xFFE0, 0x7FC0, 0x7FC0, 0x3F80, 0x1F00, 0x0E00,
    0x0F80, 0x3FE0, 0x7FF0, 0x7FF0, 0xFFF8, 0xFFF8, 0xFFF8, 0xFFF8, 0xFFF8, 0x7FF0, 0x7FF0, 0x3FE0, 0x0F80,
    0x07C0, 0x1FF0, 0x3FF8, 0x7FFC, 0x7FFC, 0xFFFE, 0xFFFE, 0xFFFE, 0xFFFE, 0xFFFE, 0x7FFC, 0x7FFC, 0x3FF8, 0x1FF0, 0x07C0
};
static uint8_t agiCircleAt[] = { 0, 1, 4, 9, 16, 25, 37, 50 };

static AGI_HOT void agiPattern(int x, int y, int texture)
{
    int size = agiPen & 7, px, py, fx, fy, width;
    const uint16_t *c = &agiCircle[agiCircleAt[size]];
    uint8_t t = (uint8_t)(texture | 1);

    px = x * 2 - size;
    if (px < 0) px = 0;
    if (px >= 320 - 2 * size) px = 320 - 2 * size;
    px /= 2;
    fx = px;
    py = y - size;
    if (py < 0) py = 0;
    if (py >= 167 - 2 * size) py = 167 - 2 * size;
    fy = py + 2 * size + 1;
    width = (2 * size + 1) * 2;
    for (; py < fy; py++)
    {
        uint16_t word = *c++;
        for (int k = 0; k <= width; k += 4)
        {
            if ((agiPen & 0x10) || ((0x8000 >> (k >> 1)) & word))
            {
                if (agiPen & 0x20)
                {
                    bool odd = t & 1;
                    t >>= 1;
                    if (odd)
                        t ^= 0xB8;
                }
                if (!(agiPen & 0x20) || (t & 3) == 2)
                    agiPlot(px, py);
            }
            px++;
        }
        px = fx;
    }
}

static AGI_HOT void agiDrawPic(int n, bool clear)
{
    uint16_t len;
    uint8_t *p = agiRes(AF_PICDIR, n, &len), *end;
    int      x = 0, y = 0;

    bool     nib = agiResNib;
    if (clear)
        memset(agiPic, 0x4F, sizeof(agiPic));
    if (p == NULL)
        return;
    if (nib)
    {
        len = (uint16_t)agiNibPic(p, len, agiWork + AGI_WORK_PIC, AGI_WORK_MAX - AGI_WORK_PIC);
        p   = agiWork + AGI_WORK_PIC;
    }
    end = p + len;
    agiPicOn = agiPriOn = false;
    agiPicCol = 15;
    agiPriCol = 4;
    agiPen = 0;
#define AGI_NEXT(v)  do { if (p >= end || *p >= 0xF0) goto again; v = *p++; } while (0)
    while (p < end)
    {
        uint8_t c = *p++;
    again:
        if (p > end)
            break;
        if (c == 0xFF)
            break;
        switch (c)
        {
        case 0xF0: agiPicCol = *p++ & 15; agiPicOn = true; break;
        case 0xF1: agiPicOn = false; break;
        case 0xF2: agiPriCol = *p++ & 15; agiPriOn = true; break;
        case 0xF3: agiPriOn = false; break;
        case 0xF4:
        case 0xF5:
        {
            bool yturn = c == 0xF4;
            int  nx, ny;
            if (p + 1 >= end || p[0] >= 0xF0 || p[1] >= 0xF0)
                break;
            x = *p++;
            y = *p++;
            agiPlot(x, y);
            for (;;)
            {
                if (p >= end || *p >= 0xF0)
                    break;
                if (yturn)
                {
                    ny = *p++;
                    agiLine2(x, y, x, ny);
                    y = ny;
                }
                else
                {
                    nx = *p++;
                    agiLine2(x, y, nx, y);
                    x = nx;
                }
                yturn = !yturn;
            }
            break;
        }
        case 0xF6:
            if (p + 1 >= end || p[0] >= 0xF0 || p[1] >= 0xF0)
                break;
            x = *p++;
            y = *p++;
            agiPlot(x, y);
            while (p + 1 < end && p[0] < 0xF0 && p[1] < 0xF0)
            {
                int nx = *p++, ny = *p++;
                agiLine2(x, y, nx, ny);
                x = nx;
                y = ny;
            }
            break;
        case 0xF7:
            if (p + 1 >= end || p[0] >= 0xF0 || p[1] >= 0xF0)
                break;
            x = *p++;
            y = *p++;
            agiPlot(x, y);
            while (p < end && *p < 0xF0)
            {
                uint8_t b = *p++;
                int dx = (b >> 4) & 7, dy = b & 7;
                if (b & 0x80) dx = -dx;
                if (b & 0x08) dy = -dy;
                agiLine2(x, y, x + dx, y + dy);
                x += dx;
                y += dy;
            }
            break;
        case 0xF8:
            while (p + 1 < end && p[0] < 0xF0 && p[1] < 0xF0)
            {
                x = *p++;
                y = *p++;
                agiFill(x, y);
            }
            break;
        case 0xF9: agiPen = *p++; break;
        case 0xFA:
            for (;;)
            {
                int tex = 0;
                if (agiPen & 0x20)
                {
                    if (p >= end || *p >= 0xF0)
                        break;
                    tex = (*p++ >> 1) & 0x7F;
                }
                if (p + 1 >= end || p[0] >= 0xF0 || p[1] >= 0xF0)
                    break;
                x = *p++;
                y = *p++;
                agiPattern(x, y, tex);
            }
            break;
        default:
            break;                          // Data where a command should be: skipped.
        }
    }
#undef AGI_NEXT
}

// ---------------------------------------------------------------------------
// Views and objects
// ---------------------------------------------------------------------------
static AGI_HOT void agiSetCel(t_AgiObj *o, int c)
{
    if (o->lp == NULL)
        return;
    if (c >= o->cels)
        c = o->cels ? o->cels - 1 : 0;
    o->cel = (uint8_t)c;
    o->cp  = o->lp + (o->lp[1 + 2 * c] | (o->lp[2 + 2 * c] << 8));
    o->xs  = o->cp[0];
    o->ys  = o->cp[1];
    if (o->x + o->xs > AGI_W)
    {
        o->flags |= AO_UPDATEPOS;
        o->x = (int16_t)(AGI_W - o->xs);
    }
    if (o->y - o->ys < -1)
    {
        o->flags |= AO_UPDATEPOS;
        o->y = (int16_t)(o->ys - 1);
    }
    if (o->y > AGI_H - 1)
    {
        o->flags |= AO_UPDATEPOS;
        o->y = AGI_H - 1;
    }
}

static AGI_HOT void agiSetLoop(t_AgiObj *o, int l)
{
    if (o->vp == NULL)
        return;
    if (l >= o->loops)
        l = o->loops ? o->loops - 1 : 0;
    o->loop = (uint8_t)l;
    o->lp   = o->vp + (o->vp[5 + 2 * l] | (o->vp[6 + 2 * l] << 8));
    o->cels = o->lp[0];
    if (o->cel >= o->cels)
        o->cel = 0;
    agiSetCel(o, o->cel);
}

static AGI_HOT void agiSetView(t_AgiObj *o, int v)
{
    uint16_t len;
    uint8_t *p = agiRes(AF_VIEWDIR, v, &len);
    if (p == NULL)
        return;
    o->view  = (uint8_t)v;
    o->vp    = p;
    o->loops = p[2];
    agiSetLoop(o, o->loop >= o->loops ? 0 : o->loop);
}

// Under a control line: the first priority below it.
static AGI_HOT int agiLookDown(uint8_t (*buf)[AGI_W], int x, int y)
{
    for (int yy = y + 1; yy < AGI_H; yy++)
    {
        int p = buf[yy][x] >> 4;
        if (p > 2)
            return p;
    }
    return 0;
}

// A cel at x (left) and y (bottom).
static AGI_HOT void agiCel(uint8_t (*buf)[AGI_W], const uint8_t *cel, int loop, int x, int y, int pri)
{
    int  w = cel[0], h = cel[1], set = cel[2], trans = set & 15, top = y - h + 1;
    bool mirror = (set & 0x80) && ((set >> 4) & 7) != loop;
    const uint8_t *d = cel + 3;

    for (int r = 0; r < h; r++)
    {
        int yy = top + r, px = 0;
        for (;;)
        {
            uint8_t b = *d++;
            if (b == 0)
                break;
            int col = b >> 4, n = b & 15;
            for (; n > 0; n--, px++)
            {
                int xx = mirror ? x + w - 1 - px : x + px;
                if (col == trans || yy < 0 || yy >= AGI_H || xx < 0 || xx >= AGI_W)
                    continue;
                uint8_t *q = &buf[yy][xx];
                int      p = *q >> 4;
                if (p <= 2)
                {
                    if (agiLookDown(buf, xx, yy) <= pri)
                        *q = (uint8_t)((*q & 0xF0) | col);
                }
                else if (p <= pri)
                    *q = (uint8_t)((pri << 4) | col);
            }
        }
    }
}

static AGI_HOT int agiObjPri(const t_AgiObj *o)
{
    return (o->flags & AO_FIXPRI) ? o->pri : agiPriY[o->y < 0 ? 0 : o->y > 167 ? 167 : o->y];
}

static AGI_HOT bool agiCheckPos(const t_AgiObj *o)
{
    return !(o->x < 0 || o->x + o->xs > AGI_W || o->y - o->ys < -1 || o->y >= AGI_H ||
             (!(o->flags & AO_IGNHORIZON) && o->y <= agiHorizon));
}

static AGI_HOT bool agiCollide(const t_AgiObj *o)
{
    if (o->flags & AO_IGNOBJS)
        return false;
    for (int i = 0; i < AGI_OBJS; i++)
    {
        const t_AgiObj *u = &agiObj[i];
        if (u == o || (u->flags & (AO_ANIMATED | AO_DRAWN)) != (AO_ANIMATED | AO_DRAWN) || (u->flags & AO_IGNOBJS))
            continue;
        if (o->x + o->xs < u->x || o->x > u->x + u->xs)
            continue;
        if (o->y == u->y || (o->y > u->y && o->py < u->py) || (o->y < u->y && o->py > u->py))
            return true;
    }
    return false;
}

static AGI_HOT bool agiControl(t_AgiObj *o)
{
    bool water = true, pass = true, signal = false;
    int  pri = agiObjPri(o);

    if (!(o->flags & AO_FIXPRI))
        o->pri = (uint8_t)pri;
    if (pri != 15)
    {
        int y = o->y < 0 ? 0 : o->y > 167 ? 167 : o->y;
        for (int i = 0; i < o->xs; i++)
        {
            int x = o->x + i;
            if (x < 0 || x >= AGI_W)
                continue;
            int p = agiPic[y][x] >> 4;
            if (p == 0) { pass = false; break; }
            if (p == 3) continue;
            water = false;
            if (p == 1)
            {
                if (o->flags & AO_IGNBLOCKS)
                    continue;
                pass = false;
                break;
            }
            if (p == 2)
                signal = true;
        }
        if (pass)
        {
            if (!water && (o->flags & AO_ONWATER))
                pass = false;
            else if (water && (o->flags & AO_ONLAND))
                pass = false;
        }
    }
    if (o == &agiObj[0])
    {
        agiSetFlag(3, signal);
        agiSetFlag(0, water);
    }
    return pass;
}

static AGI_HOT void agiFixPos(t_AgiObj *o)
{
    int dir = 0, count = 1, size = 1, tries = 0;

    if (!(o->flags & AO_IGNHORIZON) && o->y <= agiHorizon)
        o->y = (int16_t)(agiHorizon + 1);
    while ((!agiCheckPos(o) || agiCollide(o) || !agiControl(o)) && tries++ < 4000)
    {
        switch (dir)
        {
        case 0: o->x--; if (--count) continue; dir = 1; break;
        case 1: o->y++; if (--count) continue; dir = 2; size++; break;
        case 2: o->x++; if (--count) continue; dir = 3; break;
        case 3: o->y--; if (--count) continue; dir = 0; size++; break;
        }
        count = size;
    }
}

static AGI_HOT bool agiInBlock(int x, int y)
{
    if (!agiBlockOn)
        return true;
    return !(x <= agiBx1 || x >= agiBx2 || y <= agiBy1 || y >= agiBy2);
}

static int8_t agiDx[9] = { 0, 0, 1, 1, 1, 0, -1, -1, -1 };
static int8_t agiDy[9] = { 0, -1, -1, 0, 1, 1, 1, 0, -1 };

static AGI_HOT int agiStep(int d, int s) { return -s >= d ? 0 : s <= d ? 2 : 1; }
static AGI_HOT int agiDirTo(int x0, int y0, int x, int y, int s)
{
    static uint8_t dirs[9] = { 8, 1, 2, 7, 0, 3, 6, 5, 4 };
    return dirs[agiStep(x - x0, s) + 3 * agiStep(y - y0, s)];
}

static AGI_HOT void agiArrived(t_AgiObj *o)
{
    if (o->motion == AM_MOVETO)
    {
        o->stepSize = o->p3;
        agiSetFlag(o->p4, true);
    }
    o->motion = AM_NORMAL;
    if (o == &agiObj[0])
        agiPlayer = true;
}

static AGI_HOT void agiMoveTo(t_AgiObj *o)
{
    o->dir = (uint8_t)agiDirTo(o->x, o->y, o->p1, o->p2, o->stepSize);
    if (o == &agiObj[0])
        agiVar[6] = o->dir;
    if (o->dir == 0)
        agiArrived(o);
}

static AGI_HOT void agiMotion(t_AgiObj *o)
{
    if (o->motion == AM_WANDER)
    {
        if (o->p1-- == 0 || (o->flags & AO_DIDNTMOVE))
        {
            o->dir = (uint8_t)agiRandom(9);
            if (o == &agiObj[0])
                agiVar[6] = o->dir;
            o->p1 = (uint8_t)(6 + agiRandom(45));
        }
    }
    else if (o->motion == AM_FOLLOW)
    {
        t_AgiObj *e = &agiObj[0];
        int ex = e->x + e->xs / 2, ey = e->y, ox = o->x + o->xs / 2, oy = o->y;
        int dir = agiDirTo(ox, oy, ex, ey, o->p1);
        if (dir == 0)
        {
            o->dir    = 0;
            o->motion = AM_NORMAL;
            agiSetFlag(o->p2, true);
        }
        else if (o->p3 == 0xFF)
            o->p3 = 0;
        else if (o->flags & AO_DIDNTMOVE)
        {
            while ((o->dir = (uint8_t)agiRandom(9)) == 0)
                ;
            int d = ((ey > oy ? ey - oy : oy - ey) + (ex > ox ? ex - ox : ox - ex)) / 2;
            if (d < o->stepSize)
                o->p3 = o->stepSize;
            else
            {
                int c, tries = 0;
                do c = agiRandom(d + 1); while (c < o->stepSize && tries++ < 50);
                o->p3 = (uint8_t)(c < o->stepSize ? o->stepSize : c);
            }
        }
        else if (o->p3 != 0)
        {
            int k = o->p3 - o->stepSize;
            o->p3 = (uint8_t)(k < 0 ? 0 : k);
        }
        else
            o->dir = (uint8_t)dir;
    }
    else if (o->motion == AM_MOVETO)
        agiMoveTo(o);
    if (agiBlockOn && !(o->flags & AO_IGNBLOCKS) && o->dir)
    {
        bool in = agiInBlock(o->x, o->y);
        int  x  = o->x + o->stepSize * agiDx[o->dir], y = o->y + o->stepSize * agiDy[o->dir];
        if (agiInBlock(x, y) == in)
        {
            o->x = (int16_t)x;
            o->y = (int16_t)y;
        }
        else
        {
            o->dir = 0;
            if (o == &agiObj[0])
                agiVar[6] = 0;
        }
        o->flags |= AO_UPDATEPOS;
    }
}

static AGI_HOT void agiNextCel(t_AgiObj *o)
{
    int c = o->cel, last = o->cels ? o->cels - 1 : 0;

    if (o->flags & AO_DONTUPDATE)
    {
        o->flags &= (uint16_t)~AO_DONTUPDATE;
        return;
    }
    switch (o->cycle)
    {
    case AC_NORMAL:
        if (++c > last)
            c = 0;
        break;
    case AC_ENDLOOP:
        if (c < last && ++c != last)
            break;
        agiSetFlag(o->loopFlag, true);
        o->flags &= (uint16_t)~AO_CYCLING;
        o->dir   = 0;
        o->cycle = AC_NORMAL;
        break;
    case AC_REVLOOP:
        if (c > 0 && --c != 0)
            break;
        agiSetFlag(o->loopFlag, true);
        o->flags &= (uint16_t)~AO_CYCLING;
        o->dir   = 0;
        o->cycle = AC_NORMAL;
        break;
    case AC_REVERSE:
        c = c == 0 ? last : c - 1;
        break;
    }
    agiSetCel(o, c);
}

// After the logics: cels, then where they go.
static AGI_HOT void agiUpdate(void)
{
    static uint8_t loop2[9] = { 4, 4, 0, 0, 0, 4, 1, 1, 1 }, loop4[9] = { 4, 3, 0, 0, 0, 2, 1, 1, 1 };

    for (int i = 0; i < AGI_OBJS; i++)
    {
        t_AgiObj *o = &agiObj[i];
        if ((o->flags & AO_LIVE) != AO_LIVE)
            continue;
        int l = 4;
        if (!(o->flags & AO_FIXLOOP))
        {
            if (o->loops == 2 || o->loops == 3)
                l = loop2[o->dir];
            else if (o->loops == 4)
                l = loop4[o->dir];
        }
        if (l != 4 && l != o->loop && o->stepCount <= 1)
            agiSetLoop(o, l);
        if ((o->flags & AO_CYCLING) && o->cycleCount)
        {
            if (--o->cycleCount == 0)
            {
                agiNextCel(o);
                o->cycleCount = o->cycleTime;
            }
        }
    }
    for (int i = 0; i < AGI_OBJS; i++)
    {
        t_AgiObj *o = &agiObj[i];
        if ((o->flags & AO_LIVE) != AO_LIVE)
            continue;
        if (o->stepCount > 1)
        {
            o->stepCount--;
            continue;
        }
        o->stepCount = o->stepTime ? o->stepTime : 1;
        int x = o->x, y = o->y, ox = x, oy = y, border = 0;
        if (!(o->flags & AO_UPDATEPOS))
        {
            x += o->stepSize * agiDx[o->dir];
            y += o->stepSize * agiDy[o->dir];
        }
        if (x < 0) { x = 0; border = 4; }
        else if (x + o->xs > AGI_W) { x = AGI_W - o->xs; border = 2; }
        if (y - o->ys < -1) { y = o->ys - 1; border = 1; }
        else if (y > AGI_H - 1) { y = AGI_H - 1; border = 3; }
        else if (!(o->flags & AO_IGNHORIZON) && y <= agiHorizon) { y = agiHorizon + 1; border = 1; }
        o->px = (int16_t)ox;
        o->py = (int16_t)oy;
        o->x  = (int16_t)x;
        o->y  = (int16_t)y;
        if (agiCollide(o) || !agiControl(o))
        {
            o->x = (int16_t)ox;
            o->y = (int16_t)oy;
            border = 0;
            agiFixPos(o);
        }
        if (border)
        {
            if (i == 0)
                agiVar[2] = (uint8_t)border;
            else
            {
                agiVar[4] = (uint8_t)i;
                agiVar[5] = (uint8_t)border;
            }
            if (o->motion == AM_MOVETO)
                agiArrived(o);
        }
        if (o->x == ox && o->y == oy)
            o->flags |= AO_DIDNTMOVE;
        else
            o->flags &= (uint16_t)~AO_DIDNTMOVE;
        o->flags &= (uint16_t)~AO_UPDATEPOS;
    }
    agiDirty = true;
}

static AGI_HOT void agiAddToPic(int view, int loop, int cel, int x, int y, int pri, int margin)
{
    t_AgiObj o;

    memset(&o, 0, sizeof(o));
    o.x = (int16_t)x;
    o.y = (int16_t)y;
    agiSetView(&o, view);
    if (o.vp == NULL)
        return;
    agiSetLoop(&o, loop);
    agiSetCel(&o, cel);
    if (pri == 0)
        pri = agiPriY[o.y];
    agiCel(agiPic, o.cp, o.loop, o.x, o.y, pri);
    if (margin < 4)
    {
        int y3 = (o.y / 12) * 12;
        if (y3 > o.y) y3 = o.y;
        if (y3 < o.y - o.ys + 1) y3 = o.y - o.ys + 1;
        for (int yy = y3; yy <= o.y; yy++)
        {
            for (int xx = o.x; xx < o.x + o.xs && xx < AGI_W; xx++)
            {
                if ((yy == y3 || yy == o.y || xx == o.x || xx == o.x + o.xs - 1) && (agiPic[yy][xx] >> 4) >= 4)
                    agiPic[yy][xx] = (uint8_t)((agiPic[yy][xx] & 15) | (margin << 4));
            }
        }
    }
    agiDirty = true;
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
static AGI_HOT void agiPsg(int reg, int v)
{
    if (agiPsgNow[reg] != v)
    {
        agiPsgNow[reg] = (uint8_t)v;
        agiHostPsg(reg, v);
    }
}

static AGI_HOT void agiSoundStop(void)
{
    if (agiPlaying)
        agiSetFlag(agiSoundFlag, true);
    agiPlaying = false;
    for (int r = 8; r < 11; r++)
        agiPsg(r, 0);
}

static AGI_HOT void agiSound(int n, int flag)
{
    uint16_t len;
    uint8_t *p = agiRes(AF_SNDDIR, n, &len);

    agiSoundStop();
    agiSoundFlag = (uint8_t)flag;
    agiSetFlag(flag, false);
    if (p == NULL || len < 8)
    {
        agiSetFlag(flag, true);
        return;
    }
    for (int v = 0; v < 4; v++)
    {
        uint16_t off = (uint16_t)(p[2 * v] | (p[2 * v + 1] << 8));
        agiVoice[v].p    = p + off;
        agiVoice[v].left = 0;
        agiVoice[v].att  = 15;
        agiVoice[v].done = off >= len;
    }
    agiPlaying = true;
}

static AGI_HOT void agiSoundTick(void)
{
    static uint8_t vol[16] = { 15, 14, 14, 13, 12, 12, 11, 10, 10, 9, 8, 8, 7, 6, 6, 0 };
    bool all = true;

    if (!agiPlaying)
        return;
    for (int v = 0; v < 4; v++)
    {
        t_AgiVoice *s = &agiVoice[v];
        while (!s->done && s->left == 0)
        {
            uint16_t dur = (uint16_t)(s->p[0] | (s->p[1] << 8));
            if (dur == 0xFFFF)
            {
                s->done = true;
                s->att  = 15;
                break;
            }
            s->div   = (uint16_t)(((s->p[2] & 0x3F) << 4) | (s->p[3] & 0x0F));
            s->noise = s->p[3] & 7;
            s->att   = s->p[4] & 15;
            s->left  = dur;
            s->p    += 5;
        }
        if (s->left)
            s->left--;
        if (!s->done)
            all = false;
    }
    if (all)
    {
        agiSoundStop();
        return;
    }
    bool    on = agiGetFlag(9);
    uint8_t mixer = 0x3F, loud[3];
    for (int v = 0; v < 3; v++)
    {
        t_AgiVoice *s = &agiVoice[v];
        loud[v] = on && !s->done && s->div ? vol[s->att] : 0;
        if (loud[v])
        {
            mixer &= (uint8_t)~(1 << v);
            agiPsg(v * 2, s->div & 0xFF);
            agiPsg(v * 2 + 1, s->div >> 8);
        }
    }
    t_AgiVoice *n = &agiVoice[3];
    int nl = on && !n->done ? vol[n->att] : 0;
    if (nl)
    {
        int rate = n->noise & 3, period = rate == 0 ? 16 : rate == 1 ? 24 : rate == 2 ? 31 : agiVoice[2].div * 2;
        agiPsg(6, period > 31 ? 31 : period < 1 ? 1 : period);
        mixer &= (uint8_t)~0x20;
        if (nl > loud[2])
            loud[2] = (uint8_t)nl;
    }
    agiPsg(7, mixer | 0x40 | 0x80);         // The ports as outputs, as the NABU has them.
    for (int v = 0; v < 3; v++)
        agiPsg(8 + v, loud[v]);
}

// ---------------------------------------------------------------------------
// The game
// ---------------------------------------------------------------------------
static AGI_HOT void agiObjInit(t_AgiObj *o)
{
    memset(o, 0, sizeof(*o));
    o->stepTime = o->stepCount = o->cycleTime = o->cycleCount = o->stepSize = 1;
}

static AGI_HOT void agiNewRoom(int n)
{
    for (int i = 0; i < AGI_OBJS; i++)
    {
        t_AgiObj *o = &agiObj[i];
        o->flags &= (uint16_t)~(AO_ANIMATED | AO_DRAWN);
        o->flags |= AO_UPDATE;
        o->stepTime = o->stepCount = o->cycleTime = o->cycleCount = o->stepSize = 1;
    }
    agiSoundStop();
    agiPlayer   = true;
    agiBlockOn  = false;
    agiHorizon  = 36;
    agiVar[1]   = agiVar[0];
    agiVar[0]   = (uint8_t)n;
    agiVar[4]   = agiVar[5] = 0;
    agiVar[16]  = agiObj[0].view;
    agiPicShown = false;
    switch (agiVar[2])
    {
    case 1: agiObj[0].y = AGI_H - 1; break;
    case 2: agiObj[0].x = 0; break;
    case 3: agiObj[0].y = 37; break;
    case 4: agiObj[0].x = (int16_t)(AGI_W - agiObj[0].xs); break;
    }
    agiVar[2] = 0;
    agiSetFlag(5, true);
    agiLineLen = 0;
    agiLine[0] = 0;
    for (int r = 0; r < 25; r++)
    {
        if (r != agiStatusRow && r != agiInputRow)
            memset(agiAtr[r], 0xFF, 40);
    }
    agiDirty = true;
}

// The priority of each line: 4 above base, then bands to 15 (set.pri.base; 48 is the usual one).
static AGI_HOT void agiPriTable(int base)
{
    int x = (AGI_H - base) * AGI_H / 10;
    agiPriBase = base;
    for (int y = 0; y < AGI_H; y++)
    {
        int p = y < base || x <= 0 ? 4 : (y - base) * AGI_H / x + 5;
        agiPriY[y] = (uint8_t)(p > 15 ? 15 : p);
    }
}

static AGI_HOT void agiReset(void)
{
    memset(agiVar, 0, sizeof(agiVar));
    memset(agiFlag, 0, sizeof(agiFlag));
    memset(agiStr, 0, sizeof(agiStr));
    memset(agiCtl, 0, sizeof(agiCtl));
    memset(agiChr, ' ', sizeof(agiChr));
    memset(agiAtr, 0xFF, sizeof(agiAtr));
    memset(agiPic, 0x4F, sizeof(agiPic));
    for (int i = 0; i < AGI_OBJS; i++)
        agiObjInit(&agiObj[i]);
    for (int i = 0; i < 256; i++)
        agiLog[i].scan = 0;
    uint8_t *o = agiF[AF_OBJECT];
    agiItems = 0;
    if (o != NULL && agiFLen[AF_OBJECT] >= 6)
    {
        agiItems = (o[0] | (o[1] << 8)) / 3;
        for (int i = 0; i < agiItems && i < 256; i++)
            agiObjRoom[i] = o[5 + 3 * i];
    }
    agiKeyN      = 0;
    agiSp        = 0;
    agiRunning   = false;
    agiWait      = AW_NONE;
    agiPlayer    = true;
    agiInput     = false;
    agiStatus    = false;
    agiTextMode  = false;
    agiPicShown  = false;
    agiBlockOn   = false;
    agiHorizon   = 36;
    agiPlayTop   = 1;
    agiInputRow  = 22;
    agiStatusRow = 0;
    agiFg        = 15;
    agiBg        = 0;
    agiCursor    = '_';
    agiLineLen   = 0;
    agiLine[0]   = 0;
    agiWords     = 0;
    agiWin.on    = false;
    agiJoyDir    = 0;
    agiVar[20]   = 0;                       // A PC,
    agiVar[22]   = 3;                       // with the PCjr's sound, as the AY can play its voices,
    agiVar[26]   = 3;                       // and EGA.
    agiVar[24]   = AGI_LINE;
    agiVar[8]    = 255;
    agiSetFlag(9, true);
    agiSetFlag(11, true);
    agiSetFlag(5, true);
    agiPlayer = false;
    agiSoundStop();
    agiDirty = true;
}

static AGI_HOT bool agiSaid(const uint8_t *args, int n)
{
    if (!agiGetFlag(2) || agiGetFlag(4))
        return false;
    int i;
    for (i = 0; i < n; i++)
    {
        int w = args[i * 2] | (args[i * 2 + 1] << 8);
        if (w == 9999)
        {
            agiSetFlag(4, true);
            return true;
        }
        if (i >= agiWords)
            return false;
        if (w != 1 && w != agiWord[i])
            return false;
    }
    if (i != agiWords)
        return false;
    agiSetFlag(4, true);
    return true;
}

static uint8_t agiTestArgs[19] = { 0, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 5, 1, 0, 0, 2, 5, 5, 5 };

static AGI_HOT bool agiTest(int c, const uint8_t *a)
{
    t_AgiObj *o;
    switch (c)
    {
    case 1:  return agiVar[a[0]] == a[1];
    case 2:  return agiVar[a[0]] == agiVar[a[1]];
    case 3:  return agiVar[a[0]] < a[1];
    case 4:  return agiVar[a[0]] < agiVar[a[1]];
    case 5:  return agiVar[a[0]] > a[1];
    case 6:  return agiVar[a[0]] > agiVar[a[1]];
    case 7:  return agiGetFlag(a[0]);
    case 8:  return agiGetFlag(agiVar[a[0]]);
    case 9:  return agiObjRoom[a[0]] == 255;
    case 10: return agiObjRoom[a[0]] == agiVar[a[1]];
    case 11:
    case 16:
    case 17:
    case 18:
    {
        if (a[0] >= AGI_OBJS)
            return false;
        o = &agiObj[a[0]];
        int x = c == 17 ? o->x + o->xs / 2 : c == 18 ? o->x + o->xs - 1 : o->x;
        if (c == 16)
            return o->x >= a[1] && o->y >= a[2] && o->x + o->xs - 1 <= a[3] && o->y <= a[4];
        return x >= a[1] && o->y >= a[2] && x <= a[3] && o->y <= a[4];
    }
    case 12: return agiCtl[a[0]] != 0;
    case 13:
    {
        if (agiVar[19])
            return true;
        int k = agiHostKey();
        if (k >= 0 && k < 0x80)
        {
            agiVar[19] = (uint8_t)k;
            return true;
        }
        agiKeyMiss = true;
        return false;
    }
    case 15:
    {
        char s1[AGI_LINE + 1], s2[AGI_LINE + 1];
        int  n1 = 0, n2 = 0;
        for (const char *p = agiStr[a[0] % 24]; *p; p++)
            if (!strchr(" \t.,;:'!-", *p)) s1[n1++] = (char)tolower((unsigned char)*p);
        for (const char *p = agiStr[a[1] % 24]; *p; p++)
            if (!strchr(" \t.,;:'!-", *p)) s2[n2++] = (char)tolower((unsigned char)*p);
        s1[n1] = s2[n2] = 0;
        return strcmp(s1, s2) == 0;
    }
    }
    return false;
}

// The tests of an if, up to its closing FF.
static AGI_HOT bool agiTests(const uint8_t *code, uint16_t *ipp)
{
    uint16_t ip = *ipp;
    bool     all = true, inOr = false, orRes = false, not = false;

    for (;;)
    {
        uint8_t c = code[ip++];
        if (c == 0xFF)
            break;
        if (c == 0xFD)
        {
            not = !not;
            continue;
        }
        if (c == 0xFC)
        {
            if (inOr)
            {
                all  = all && orRes;
                inOr = false;
            }
            else
            {
                inOr  = true;
                orRes = false;
            }
            continue;
        }
        int n = c == 14 ? code[ip] * 2 + 1 : c < 19 ? agiTestArgs[c] : 0;
        bool skip = !all || (inOr && orRes);
        if (!skip)
        {
            bool r = (c == 14 ? agiSaid(code + ip + 1, code[ip]) : agiTest(c, code + ip)) != not;
            if (inOr)
                orRes = orRes || r;
            else
                all = r;
        }
        not = false;
        ip += (uint16_t)n;
    }
    *ipp = ip;
    return all;
}

static uint8_t agiArgs[183] =
{
    0, 1, 1, 2, 2, 2, 2, 2, 2, 2,  2, 2, 1, 1, 1, 1, 1, 1, 1, 1,  1, 1, 1, 1, 1, 1, 0, 1, 1, 0,
    1, 1, 1, 1, 0, 1, 1, 3, 3, 3,  3, 2, 2, 2, 2, 1, 1, 2, 2, 2,  2, 2, 2, 2, 2, 2, 1, 2, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 3,  1, 1, 1, 2, 1, 2, 2, 1, 1, 2,  2, 5, 5, 3, 1, 1, 2, 2, 1, 1,
    4, 0, 1, 1, 1, 2, 2, 2, 1, 2,  0, 1, 1, 3, 3, 3, 0, 0, 1, 2,  1, 3, 0, 0, 2, 5, 2, 1, 2, 0,
    0, 3, 7, 7, 0, 0, 0, 0, 0, 1,  3, 0, 0, 1, 1, 0, 0, 0, 0, 0,  0, 0, 1, 1, 1, 0, 0, 3, 3, 0,
    3, 4, 4, 1, 5, 2, 1, 2, 0, 1,  1, 0, 1, 0, 0, 2, 2, 2, 2, 0,  1, 0, 0, 0, 1, 1, 0, 1, 0, 4,
    2, 0, 0
};

enum { AR_DONE, AR_WAIT, AR_ROOM };

static AGI_HOT t_AgiObj *agiO(int n) { return &agiObj[n < AGI_OBJS ? n : AGI_OBJS - 1]; }

static AGI_HOT void agiPrint(int log, const char *m, int row, int col, int width)
{
    char text[512];
    agiFormat(log, m, text, sizeof(text));
    agiWindow(text, row, col, width);
    if (agiGetFlag(15))
    {
        agiSetFlag(15, false);              // Not waited for, this once.
        agiWait = AW_NONE;
        return;
    }
    agiWait      = AW_PRINT;
    agiWaitUntil = agiVar[21] * 30;
    agiVar[21]   = 0;
}

static AGI_HOT void agiMessageBox(const char *text, int wait)
{
    agiWindow(text, -1, -1, 0);
    agiWait      = wait;
    agiWaitUntil = 0;
}

// ---------------------------------------------------------------------------
// The menus: set.menu and set.menu.item build them, submit.menu ends that (later set.menu are not
// heeded, as on a restart), menu.input opens them once the cycle is over, when flag 14 lets it.
// The bar is row 0, a menu's items a box below its name. The arrows move, ENTER picks (an item
// that is enabled sets its controller), ESC closes.
// ---------------------------------------------------------------------------
#define AGI_MENUS       12
#define AGI_MITEMS      64
#define AGI_MPOOL       1600
typedef struct { uint16_t text; uint8_t col, first, n, sel; } t_AgiMenu;
typedef struct { uint16_t text; uint8_t ctl, len; bool on; } t_AgiMItem;
static t_AgiMenu   agiMenu[AGI_MENUS];
static t_AgiMItem  agiMItem[AGI_MITEMS];
static char        agiMPool[AGI_MPOOL];
static int         agiMenus, agiMItems, agiMPoolN, agiMenuCol = 1, agiMenuAt, agiMenuPicks;
static bool        agiMenuDone, agiMenuAsk;

static AGI_HOT int agiMenuText(const char *t)
{
    int n = (int)strlen(t);
    if (n > 39)
        n = 39;
    if (agiMPoolN + n + 1 > AGI_MPOOL)
        return -1;
    int at = agiMPoolN;
    memcpy(agiMPool + at, t, (size_t)n);
    agiMPool[at + n] = 0;
    agiMPoolN += n + 1;
    return at;
}

static AGI_HOT void agiMenuAdd(const char *t)
{
    if (agiMenuDone || agiMenus >= AGI_MENUS)
        return;
    int at = agiMenuText(t);
    if (at < 0)
        return;
    t_AgiMenu *m = &agiMenu[agiMenus++];
    m->text  = (uint16_t)at;
    m->col   = (uint8_t)(agiMenuCol > 39 ? 39 : agiMenuCol);
    m->first = (uint8_t)agiMItems;
    m->n     = 0;
    m->sel   = 0;
    agiMenuCol += (int)strlen(agiMPool + at) + 1;
}

static AGI_HOT void agiMenuItem(const char *t, int ctl)
{
    if (agiMenuDone || agiMenus == 0 || agiMItems >= AGI_MITEMS)
        return;
    int at = agiMenuText(t);
    if (at < 0)
        return;
    t_AgiMItem *it = &agiMItem[agiMItems++];
    it->text = (uint16_t)at;
    it->ctl  = (uint8_t)ctl;
    it->len  = (uint8_t)strlen(agiMPool + at);
    it->on   = true;
    agiMenu[agiMenus - 1].n++;
}

static AGI_HOT void agiMenuEnable(int ctl, bool on)
{
    for (int i = 0; i < agiMItems; i++)
        if (agiMItem[i].ctl == ctl)
            agiMItem[i].on = on;
}

static AGI_HOT void agiMenuShow(void)
{
    memcpy(agiChr, agiSavChr, sizeof(agiChr));
    memcpy(agiAtr, agiSavAtr, sizeof(agiAtr));
    memset(agiChr[0], ' ', 40);
    memset(agiAtr[0], 0xF0, 40);
    for (int i = 0; i < agiMenus; i++)
        agiPut(0, agiMenu[i].col, agiMPool + agiMenu[i].text, i == agiMenuAt ? 0x0F : 0xF0);
    t_AgiMenu *m = &agiMenu[agiMenuAt];
    int w = 1;
    for (int i = 0; i < m->n; i++)
        if (agiMItem[m->first + i].len > w)
            w = agiMItem[m->first + i].len;
    int col = m->col;
    if (col + w > 39)
        col = 39 - w;
    if (col < 1)
        col = 1;
    for (int r = 1; r <= m->n + 2 && r < 25; r++)
        for (int c = col - 1; c <= col + w && c < 40; c++)
        {
            agiChr[r][c] = ' ';
            agiAtr[r][c] = 0xF0;
        }
    for (int i = 0; i < m->n && i + 2 < 24; i++)
    {
        t_AgiMItem *it = &agiMItem[m->first + i];
        uint8_t atr = i == m->sel ? (it->on ? 0x0F : 0x08) : (it->on ? 0xF0 : 0xF8);
        for (int c = 0; c < w; c++)
        {
            agiChr[i + 2][col + c] = ' ';
            agiAtr[i + 2][col + c] = atr;
        }
        agiPut(i + 2, col, agiMPool + it->text, atr);
    }
    agiDirty = true;
}

static AGI_HOT void agiMenuOpen(void)
{
    agiMenuAsk = false;
    if (agiMenus == 0 || agiTextMode)
        return;
    if (agiMenuAt >= agiMenus)
        agiMenuAt = 0;
    memcpy(agiSavChr, agiChr, sizeof(agiChr));
    memcpy(agiSavAtr, agiAtr, sizeof(agiAtr));
    agiWait = AW_MENU;
    agiMenuShow();
}

// A key while the menus are open: true when they close.
static AGI_HOT bool agiMenuKey(int k)
{
    static const uint8_t joy[16] = { 0, 7, 5, 6, 3, 0, 4, 5, 1, 8, 0, 7, 2, 1, 3, 0 };
    t_AgiMenu *m = &agiMenu[agiMenuAt];
    if (k >= 0 && (k & 0x100))
    {
        if (k & 0x10)
            k = '\r';
        else
        {
            static const int dirKey[9] = { -1, 0xE2, -1, 0xE0, -1, 0xE3, -1, 0xE1, -1 };
            k = dirKey[joy[k & 15]];
        }
    }
    switch (k)
    {
    case 0xE0:                                      // right
    case 0xE1:                                      // left
        agiMenuAt = (agiMenuAt + (k == 0xE0 ? 1 : agiMenus - 1)) % agiMenus;
        break;
    case 0xE2:                                      // up
        if (m->n)
            m->sel = (uint8_t)((m->sel + m->n - 1) % m->n);
        break;
    case 0xE3:                                      // down
        if (m->n)
            m->sel = (uint8_t)((m->sel + 1) % m->n);
        break;
    case '\r':
        if (m->n == 0 || !agiMItem[m->first + m->sel].on)
            return false;
        agiCtl[agiMItem[m->first + m->sel].ctl] = 1;
        agiMenuPicks++;
        // fall through
    case 0x1B:
        memcpy(agiChr, agiSavChr, sizeof(agiChr));
        memcpy(agiAtr, agiSavAtr, sizeof(agiAtr));
        agiDirty = true;
        return true;
    default:
        return false;
    }
    agiMenuShow();
    return false;
}

static AGI_HOT void agiStatusScreen(void)
{
    int row = 2, n = 0;
    memcpy(agiSavChr, agiChr, sizeof(agiChr));
    memcpy(agiSavAtr, agiAtr, sizeof(agiAtr));
    memset(agiChr, ' ', sizeof(agiChr));
    memset(agiAtr, 0xF0, sizeof(agiAtr));
    agiPut(0, 11, "You are carrying:", 0xF0);
    for (int i = 1; i < agiItems && row < 23; i++)
    {
        if (agiObjRoom[i] != 255)
            continue;
        agiPut(row, (n & 1) ? 21 : 1, agiItemName(i), 0xF0);
        if (n++ & 1)
            row++;
    }
    if (n == 0)
        agiPut(row, 16, "nothing", 0xF0);
    agiPut(24, 4, "Press a key to return to the game", 0xF0);
    agiTextMode = true;
    agiWait     = AW_STATUS;
    agiVar[25]  = 255;
    agiDirty    = true;
}

// ---------------------------------------------------------------------------
// Saved games: a head, then the state (no pointers: the objects' views are found again).
// ---------------------------------------------------------------------------
#define AGI_SAVE_MAGIC  0x53474E41          // "ANGS"
#define AGI_SAVE_DESC   31
typedef struct { uint32_t magic, size; uint16_t objs, obj; char desc[AGI_SAVE_DESC + 1]; } t_AgiSaveHead;

static char agiSlotDesc[10][AGI_SAVE_DESC + 1];
static bool agiSlotUsed[10], agiSlotSave;
static int  agiSlot;
static char agiDesc[AGI_SAVE_DESC + 1];

#define AGI_ST(x)   do { if (load) memcpy(&(x), p, sizeof(x)); else memcpy(p, &(x), sizeof(x)); p += sizeof(x); } while (0)
static AGI_HOT uint8_t *agiState(uint8_t *p, bool load)
{
    uint16_t scan[256];
    int16_t  w[10] = { (int16_t)agiKeyN, (int16_t)agiHorizon, (int16_t)agiPlayTop, (int16_t)agiInputRow, (int16_t)agiStatusRow,
                       (int16_t)agiBx1, (int16_t)agiBy1, (int16_t)agiBx2, (int16_t)agiBy2, (int16_t)(agiPriBase + 1) };
    uint8_t  b[8]  = { agiPlayer, agiInput, agiStatus, agiPicShown, agiBlockOn, agiFg, agiBg, agiCursor };
    uint8_t  views[AGI_OBJS];
    for (int i = 0; i < 256; i++)
        scan[i] = agiLog[i].ok ? agiLog[i].scan : 0;
    for (int i = 0; i < AGI_OBJS; i++)
        views[i] = agiObj[i].vp != NULL;
    AGI_ST(agiVar); AGI_ST(agiFlag); AGI_ST(agiStr); AGI_ST(agiObjRoom);
    AGI_ST(agiKeyLo); AGI_ST(agiKeyHi); AGI_ST(agiKeyCtl);
    AGI_ST(agiPic); AGI_ST(agiChr); AGI_ST(agiAtr);
    AGI_ST(w); AGI_ST(b); AGI_ST(scan); AGI_ST(views); AGI_ST(agiRnd);
    for (int i = 0; i < AGI_OBJS; i++)
    {
        size_t n = offsetof(t_AgiObj, vp);
        if (load) memcpy(&agiObj[i], p, n); else memcpy(p, &agiObj[i], n);
        p += n;
    }
    if (!load)
        return p;
    agiKeyN = w[0]; agiHorizon = w[1]; agiPlayTop = w[2]; agiInputRow = w[3]; agiStatusRow = w[4];
    agiBx1 = w[5]; agiBy1 = w[6]; agiBx2 = w[7]; agiBy2 = w[8];
    agiPriTable(w[9] > 0 && w[9] <= AGI_H ? w[9] - 1 : 48);
    agiPlayer = b[0]; agiInput = b[1]; agiStatus = b[2]; agiPicShown = b[3]; agiBlockOn = b[4];
    agiFg = b[5]; agiBg = b[6]; agiCursor = b[7];
    for (int i = 0; i < 256; i++)
    {
        t_AgiLog *l = scan[i] ? agiLogic(i) : agiLog[i].ok ? &agiLog[i] : NULL;
        if (l != NULL)
            l->scan = scan[i];
    }
    for (int i = 0; i < AGI_OBJS; i++)
    {
        t_AgiObj *o = &agiObj[i];
        uint8_t   loop = o->loop, cel = o->cel;
        o->vp = o->lp = o->cp = NULL;
        if (!views[i])
            continue;
        agiSetView(o, o->view);
        agiSetLoop(o, loop);
        agiSetCel(o, cel);
    }
    return p;
}
#undef AGI_ST

static AGI_HOT uint32_t agiStateSize(void)
{
    return (uint32_t)(sizeof(agiVar) + sizeof(agiFlag) + sizeof(agiStr) + sizeof(agiObjRoom) + 3 * AGI_KEYS + sizeof(agiPic) +
                      sizeof(agiChr) + sizeof(agiAtr) + 20 + 8 + 512 + AGI_OBJS + sizeof(agiRnd) + AGI_OBJS * offsetof(t_AgiObj, vp));
}

// The slots and what each one is.
static AGI_HOT void agiSlots(bool save)
{
    char text[480];
    int  n = snprintf(text, sizeof(text), "%s\n\n", save ? "Save the game in which slot?" : "Restore which game?");
    for (int i = 0; i < 10; i++)
    {
        t_AgiSaveHead h;
        agiSlotUsed[i] = agiHostLoad(i, (uint8_t *)&h, sizeof(h)) == (int)sizeof(h) && h.magic == AGI_SAVE_MAGIC;
        h.desc[AGI_SAVE_DESC] = 0;
        snprintf(agiSlotDesc[i], sizeof(agiSlotDesc[i]), "%s", agiSlotUsed[i] ? h.desc : "");
        n += snprintf(text + n, sizeof(text) - (size_t)n, "%d %s\n", i, !agiSlotUsed[i] ? "-" : agiSlotDesc[i][0] ? agiSlotDesc[i] : "(saved game)");
    }
    snprintf(text + n, sizeof(text) - (size_t)n, "\nPress 0-9, or ESC.");
    agiSlotSave = save;
    agiMessageBox(text, AW_SLOT);
}

static AGI_HOT void agiDescWindow(void)
{
    char text[120];
    snprintf(text, sizeof(text), "Slot %d. Describe the game:\n\n%s%c\n\nENTER saves it, ESC does not.", agiSlot, agiDesc, agiCursor ? agiCursor : '_');
    agiMessageBox(text, AW_DESC);
    agiDirty = true;
}

static AGI_HOT bool agiSaveTo(int slot)
{
    uint32_t max;
    uint8_t *buf = agiHostSaveBuf(&max);
    if (buf == NULL || max < 40000)
        return false;
    t_AgiSaveHead *h = (t_AgiSaveHead *)buf;
    memset(h, 0, sizeof(*h));
    uint8_t *end = agiState(buf + sizeof(*h), false);
    h->magic = AGI_SAVE_MAGIC;
    h->size  = (uint32_t)(end - buf);
    h->objs  = AGI_OBJS;
    h->obj   = (uint16_t)offsetof(t_AgiObj, vp);
    snprintf(h->desc, sizeof(h->desc), "%s", agiDesc);
    return agiHostSave(slot, buf, h->size);
}

static AGI_HOT bool agiRestoreFrom(int slot)
{
    uint32_t max;
    uint8_t *buf = agiHostSaveBuf(&max);
    if (buf == NULL || max < 40000)
        return false;
    int got = agiHostLoad(slot, buf, max);
    t_AgiSaveHead *h = (t_AgiSaveHead *)buf;
    if (got < (int)sizeof(*h) || h->magic != AGI_SAVE_MAGIC || h->size != (uint32_t)got || h->objs != AGI_OBJS ||
        h->obj != offsetof(t_AgiObj, vp) || (uint32_t)got != sizeof(*h) + agiStateSize())
        return false;
    agiSoundStop();
    agiState(buf + sizeof(*h), true);
    agiTextMode = false;
    agiWin.on   = false;
    agiLineLen  = 0;
    agiLine[0]  = 0;
    agiStatusLine();
    agiInputLine();
    memset(agiCtl, 0, sizeof(agiCtl));      // What asked for it is done with.
    agiVar[19] = 0;
    agiSetFlag(12, true);                   // Restored: the next cycle from the start, knowing it.
    agiRunning  = false;
    agiSp       = 0;
    agiDirty    = true;
    return true;
}

// Runs logic until logic 0 returns, or something is waited for.
static AGI_HOT int agiRun(void)
{
    uint32_t budget = 400000;

    while (budget-- > 0)
    {
        if (agiSp == 0)
            return AR_DONE;
        t_AgiFrame *f = &agiStack[agiSp - 1];
        t_AgiLog   *l = agiLogic(f->log);
        if (l == NULL || f->ip >= l->size)
        {
            agiSp--;
            continue;
        }
        const uint8_t *code = l->code;
        uint8_t        c    = code[f->ip];
        if (c == 0xFF)
        {
            uint16_t at = f->ip;
            f->ip++;
            agiKeyMiss = false;
            bool ok = agiTests(code, &f->ip);
            if (agiKeyMiss)
            {
                if (agiLoopLog == f->log && agiLoopIp == at)
                {
                    f->ip   = at;                       // Round again without a key: wait for one here.
                    agiWait = AW_KEY;
                    return AR_WAIT;
                }
                agiLoopLog = f->log;
                agiLoopIp  = at;
            }
            uint16_t skip = (uint16_t)(code[f->ip] | (code[f->ip + 1] << 8));
            f->ip += 2;
            if (!ok)
                f->ip += skip;
            continue;
        }
        if (c == 0xFE)
        {
            int16_t off = (int16_t)(code[f->ip + 1] | (code[f->ip + 2] << 8));
            f->ip = (uint16_t)(f->ip + 3 + off);
            continue;
        }
        if (c > 182)
        {
            f->ip++;
            continue;
        }
        uint8_t a[8];
        int     n = agiArgs[c];
        memcpy(a, code + f->ip + 1, (size_t)n);
        f->ip = (uint16_t)(f->ip + 1 + n);
        int log = f->log;
        t_AgiObj *o = agiO(a[0]);
        uint8_t *v = agiVar;
        switch (c)
        {
        case 0: agiSp--; break;
        case 1: if (v[a[0]] < 255) v[a[0]]++; break;
        case 2: if (v[a[0]] > 0) v[a[0]]--; break;
        case 3: v[a[0]] = a[1]; break;
        case 4: v[a[0]] = v[a[1]]; break;
        case 5: v[a[0]] = (uint8_t)(v[a[0]] + a[1]); break;
        case 6: v[a[0]] = (uint8_t)(v[a[0]] + v[a[1]]); break;
        case 7: v[a[0]] = (uint8_t)(v[a[0]] - a[1]); break;
        case 8: v[a[0]] = (uint8_t)(v[a[0]] - v[a[1]]); break;
        case 9: v[v[a[0]]] = v[a[1]]; break;
        case 10: v[a[0]] = v[v[a[1]]]; break;
        case 11: v[v[a[0]]] = a[1]; break;
        case 12: agiSetFlag(a[0], true); break;
        case 13: agiSetFlag(a[0], false); break;
        case 14: agiSetFlag(a[0], !agiGetFlag(a[0])); break;
        case 15: agiSetFlag(v[a[0]], true); break;
        case 16: agiSetFlag(v[a[0]], false); break;
        case 17: agiSetFlag(v[a[0]], !agiGetFlag(v[a[0]])); break;
        case 18:
        case 19:
            agiNewRoom(c == 18 ? a[0] : v[a[0]]);
            return AR_ROOM;
        case 20: case 21: break;
        case 22:
        case 23:
        {
            int to = c == 22 ? a[0] : v[a[0]];
            t_AgiLog *t = agiLogic(to);
            if (t != NULL && agiSp < (int)(sizeof(agiStack) / sizeof(agiStack[0])))
            {
                agiStack[agiSp].log = (uint8_t)to;
                agiStack[agiSp].ip  = t->scan;
                agiSp++;
            }
            break;
        }
        case 24: break;
        case 25: agiDrawPic(v[a[0]], true); break;
        case 26:
            agiPicShown = true;
            agiWin.on   = false;
            for (int r = agiPlayTop; r < agiPlayTop + 21 && r < 25; r++)
                memset(agiAtr[r], 0xFF, 40);
            agiDirty = true;
            break;
        case 27: break;
        case 28: agiDrawPic(v[a[0]], false); break;
        case 29: agiWait = AW_PRI; agiDirty = true; return AR_WAIT;
        case 30: case 31: case 32: break;
        case 33:
            if (!(o->flags & AO_ANIMATED))
            {
                o->flags  = AO_ANIMATED | AO_UPDATE | AO_CYCLING;
                o->motion = AM_NORMAL;
                o->cycle  = AC_NORMAL;
                o->dir    = 0;
            }
            break;
        case 34:
            for (int i = 0; i < AGI_OBJS; i++)
                agiObj[i].flags &= (uint16_t)~(AO_ANIMATED | AO_DRAWN);
            break;
        case 35:
            if (!(o->flags & AO_DRAWN) && o->vp != NULL)
            {
                o->flags |= AO_UPDATE;
                agiSetLoop(o, o->loop);
                agiSetCel(o, o->cel);
                agiFixPos(o);
                o->px = o->x;
                o->py = o->y;
                o->flags |= AO_DRAWN;
                agiDirty = true;
            }
            break;
        case 36: o->flags &= (uint16_t)~AO_DRAWN; agiDirty = true; break;
        case 37: o->x = o->px = a[1]; o->y = o->py = a[2]; break;
        case 38: o->x = o->px = v[a[1]]; o->y = o->py = v[a[2]]; break;
        case 39: v[a[1]] = (uint8_t)o->x; v[a[2]] = (uint8_t)o->y; break;
        case 40:
            o->flags |= AO_UPDATEPOS;
            o->x = (int16_t)(o->x + (int8_t)v[a[1]]);
            o->y = (int16_t)(o->y + (int8_t)v[a[2]]);
            if (o->x < 0) o->x = 0;
            if (o->y < 0) o->y = 0;
            agiFixPos(o);
            break;
        case 41: agiSetView(o, a[1]); break;
        case 42: agiSetView(o, v[a[1]]); break;
        case 43: agiSetLoop(o, a[1]); break;
        case 44: agiSetLoop(o, v[a[1]]); break;
        case 45: o->flags |= AO_FIXLOOP; break;
        case 46: o->flags &= (uint16_t)~AO_FIXLOOP; break;
        case 47: agiSetCel(o, a[1]); o->flags &= (uint16_t)~AO_DONTUPDATE; o->flags |= AO_DONTUPDATE; break;
        case 48: agiSetCel(o, v[a[1]]); o->flags |= AO_DONTUPDATE; break;
        case 49: v[a[1]] = (uint8_t)(o->cels ? o->cels - 1 : 0); break;
        case 50: v[a[1]] = o->cel; break;
        case 51: v[a[1]] = o->loop; break;
        case 52: v[a[1]] = o->view; break;
        case 53: v[a[1]] = o->loops; break;
        case 54: o->flags |= AO_FIXPRI; o->pri = a[1]; break;
        case 55: o->flags |= AO_FIXPRI; o->pri = v[a[1]]; break;
        case 56: o->flags &= (uint16_t)~AO_FIXPRI; break;
        case 57: v[a[1]] = (uint8_t)agiObjPri(o); break;
        case 58: o->flags &= (uint16_t)~AO_UPDATE; break;
        case 59: o->flags |= AO_UPDATE; break;
        case 60: agiDirty = true; break;
        case 61: o->flags |= AO_IGNHORIZON; break;
        case 62: o->flags &= (uint16_t)~AO_IGNHORIZON; break;
        case 63: agiHorizon = a[0]; break;
        case 64: o->flags = (uint16_t)((o->flags & ~AO_ONLAND) | AO_ONWATER); break;
        case 65: o->flags = (uint16_t)((o->flags & ~AO_ONWATER) | AO_ONLAND); break;
        case 66: o->flags &= (uint16_t)~(AO_ONWATER | AO_ONLAND); break;
        case 67: o->flags |= AO_IGNOBJS; break;
        case 68: o->flags &= (uint16_t)~AO_IGNOBJS; break;
        case 69:
        {
            t_AgiObj *u = agiO(a[1]);
            int d = 255;
            if ((o->flags & AO_DRAWN) && (u->flags & AO_DRAWN))
            {
                int dx = (o->x + o->xs / 2) - (u->x + u->xs / 2), dy = o->y - u->y;
                d = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                if (d > 254)
                    d = 254;
            }
            v[a[2]] = (uint8_t)d;
            break;
        }
        case 70: o->flags &= (uint16_t)~AO_CYCLING; break;
        case 71: o->flags |= AO_CYCLING; break;
        case 72: o->cycle = AC_NORMAL; o->flags |= AO_CYCLING; break;
        case 73: o->cycle = AC_ENDLOOP; o->loopFlag = a[1]; agiSetFlag(a[1], false); o->flags |= AO_UPDATE | AO_CYCLING; break;
        case 74: o->cycle = AC_REVERSE; o->flags |= AO_CYCLING; break;
        case 75: o->cycle = AC_REVLOOP; o->loopFlag = a[1]; agiSetFlag(a[1], false); o->flags |= AO_UPDATE | AO_CYCLING; break;
        case 76: o->cycleTime = o->cycleCount = v[a[1]]; break;
        case 77:
            o->dir = 0;
            o->motion = AM_NORMAL;
            if (a[0] == 0)
            {
                v[6] = 0;
                agiPlayer = false;
            }
            break;
        case 78:
            o->motion = AM_NORMAL;
            if (a[0] == 0)
            {
                v[6] = 0;
                agiPlayer = true;
            }
            break;
        case 79: o->stepSize = v[a[1]]; break;
        case 80: o->stepTime = o->stepCount = v[a[1]]; break;
        case 81:
        case 82:
            o->motion = AM_MOVETO;
            o->p1 = c == 81 ? a[1] : v[a[1]];
            o->p2 = c == 81 ? a[2] : v[a[2]];
            o->p3 = o->stepSize;
            if (c == 81 ? a[3] : v[a[3]])
                o->stepSize = c == 81 ? a[3] : v[a[3]];
            o->p4 = a[4];
            agiSetFlag(a[4], false);
            o->flags |= AO_UPDATE;
            if (a[0] == 0)
                agiPlayer = false;
            agiMoveTo(o);
            break;
        case 83:
            o->motion = AM_FOLLOW;
            o->p1 = a[1] > o->stepSize ? a[1] : o->stepSize;
            o->p2 = a[2];
            o->p3 = 0xFF;
            agiSetFlag(a[2], false);
            o->flags |= AO_UPDATE;
            break;
        case 84:
            o->motion = AM_WANDER;
            o->flags |= AO_UPDATE;
            if (a[0] == 0)
                agiPlayer = false;
            break;
        case 85: o->motion = AM_NORMAL; break;
        case 86: o->dir = v[a[1]]; break;
        case 87: v[a[1]] = o->dir; break;
        case 88: o->flags |= AO_IGNBLOCKS; break;
        case 89: o->flags &= (uint16_t)~AO_IGNBLOCKS; break;
        case 90: agiBlockOn = true; agiBx1 = a[0]; agiBy1 = a[1]; agiBx2 = a[2]; agiBy2 = a[3]; break;
        case 91: agiBlockOn = false; break;
        case 92: agiObjRoom[a[0]] = 255; break;
        case 93: agiObjRoom[v[a[0]]] = 255; break;
        case 94: agiObjRoom[a[0]] = 0; break;
        case 95: agiObjRoom[a[0]] = v[a[1]]; break;
        case 96: agiObjRoom[v[a[0]]] = v[a[1]]; break;
        case 97: v[a[1]] = agiObjRoom[v[a[0]]]; break;
        case 98: break;
        case 99: agiSound(a[0], a[1]); break;
        case 100: agiSoundStop(); break;
        case 101: agiPrint(log, agiMsg(log, a[0]), -1, -1, 0); if (agiWait) return AR_WAIT; break;
        case 102: agiPrint(log, agiMsg(log, v[a[0]]), -1, -1, 0); if (agiWait) return AR_WAIT; break;
        case 103:
        case 104:
        {
            char text[512];
            int  row = c == 103 ? a[0] : v[a[0]], col = c == 103 ? a[1] : v[a[1]], m = c == 103 ? a[2] : v[a[2]];
            agiFormat(log, agiMsg(log, m), text, sizeof(text));
            agiPut(row, col, text, agiAttr());
            break;
        }
        case 105: agiClearRows(a[0], a[1], a[2]); break;
        case 106:
            agiTextMode = true;
            memset(agiChr, ' ', sizeof(agiChr));
            memset(agiAtr, (uint8_t)((agiBg & 15) << 4), sizeof(agiAtr));
            agiDirty = true;
            break;
        case 107:
            agiTextMode = false;
            memset(agiAtr, 0xFF, sizeof(agiAtr));
            agiStatusLine();
            agiInputLine();
            break;
        case 108: { const char *m = agiMsg(log, a[0]); agiCursor = (uint8_t)(m[0] ? m[0] : '_'); break; }
        case 109: agiFg = a[0]; agiBg = a[1]; break;
        case 110: break;
        case 111:
            agiPlayTop = a[0]; agiInputRow = a[1]; agiStatusRow = a[2];
            break;
        case 112: agiStatus = true; agiStatusLine(); break;
        case 113: agiStatus = false; agiStatusLine(); break;
        case 114: snprintf(agiStr[a[0] % 24], AGI_LINE + 1, "%s", agiMsg(log, a[1])); break;
        case 115:
        {
            char text[256];
            agiFormat(log, agiMsg(log, a[1]), text, sizeof(text));
            agiWaitArg = a[0] % 24;
            agiWaitRow = a[2] < 25 ? a[2] : agiInputRow;
            agiWaitCol = a[3];
            agiWaitMax = a[4] > AGI_LINE ? AGI_LINE : a[4];
            agiPut(agiWaitRow, agiWaitCol, text, 0x0F);
            agiWaitCol += (int)strlen(text);
            agiStr[agiWaitArg][0] = 0;
            agiWait = AW_STRING;
            agiDirty = true;
            return AR_WAIT;
        }
        case 116: agiStr[a[0] % 24][0] = 0; break;
        case 117: agiParse(agiStr[a[0] % 24]); break;
        case 118:
        {
            char text[256];
            agiFormat(log, agiMsg(log, a[0]), text, sizeof(text));
            agiWindow(text, -1, -1, 0);
            agiWaitArg = a[1];
            agiLineLen = 0;
            agiLine[0] = 0;
            agiWait = AW_NUM;
            return AR_WAIT;
        }
        case 119: agiInput = false; agiInputLine(); break;
        case 120: agiInput = true; agiInputLine(); break;
        case 121:
            if (agiKeyN < AGI_KEYS)
            {
                agiKeyLo[agiKeyN] = a[0];
                agiKeyHi[agiKeyN] = a[1];
                agiKeyCtl[agiKeyN++] = a[2];
            }
            break;
        case 122: agiAddToPic(a[0], a[1], a[2], a[3], a[4], a[5], a[6]); break;
        case 123: agiAddToPic(v[a[0]], v[a[1]], v[a[2]], v[a[3]], v[a[4]], v[a[5]], v[a[6]]); break;
        case 124: agiStatusScreen(); return AR_WAIT;
        case 125: agiSlots(true); return AR_WAIT;
        case 126: agiSlots(false); return AR_WAIT;
        case 127: break;
        case 128:
            agiMessageBox("Press ENTER to restart\nthe game.\n\nPress ESC to continue\nthis game.", AW_RESTART);
            return AR_WAIT;
        case 129:
        case 162:
        {
            uint16_t len;
            uint8_t *p = agiRes(AF_VIEWDIR, c == 129 ? a[0] : v[a[0]], &len);
            if (p != NULL && (p[3] | p[4]))
            {
                agiMessageBox((const char *)p + (p[3] | (p[4] << 8)), AW_PRINT);
                return AR_WAIT;
            }
            break;
        }
        case 130:
        {
            int lo = a[0], hi = a[1];
            v[a[2]] = (uint8_t)(hi >= lo ? lo + agiRandom(hi - lo + 1) : lo);
            break;
        }
        case 131: agiPlayer = false; break;
        case 132: agiPlayer = true; break;
        case 133: break;
        case 134:
            if (a[0] == 1)                                  // At once.
            {
                agiQuit();
                return AR_WAIT;
            }
            agiMessageBox("Press ENTER to quit.\nPress ESC to keep playing.", AW_QUIT);
            return AR_WAIT;
        case 135: break;
        case 136: agiMessageBox("      Game paused.\nPress Enter to continue.", AW_PAUSE); return AR_WAIT;
        case 137:
        case 138:
            if (c == 138)
            {
                agiLineLen = 0;
                agiLine[0] = 0;
            }
            agiInputLine();
            break;
        case 139: case 140: case 141: case 142: case 143: case 144: break;
        case 145: l->scan = f->ip; break;
        case 146: l->scan = 0; break;
        case 147: o->x = a[1]; o->y = a[2]; o->flags |= AO_UPDATEPOS; agiFixPos(o); break;
        case 148: o->x = v[a[1]]; o->y = v[a[2]]; o->flags |= AO_UPDATEPOS; agiFixPos(o); break;
        case 149: case 150: break;
        case 151: agiPrint(log, agiMsg(log, a[0]), a[1], a[2], a[3]); if (agiWait) return AR_WAIT; break;
        case 152: agiPrint(log, agiMsg(log, v[a[0]]), a[1], a[2], a[3]); if (agiWait) return AR_WAIT; break;
        case 153: break;
        case 154:
        {
            uint8_t atr = agiTextMode ? (uint8_t)((a[4] & 15) << 4) : a[4] ? 0xF0 : 0x00;
            for (int r = a[0]; r <= a[2] && r < 25; r++)
                for (int k = a[1]; k <= a[3] && k < 40; k++)
                {
                    agiChr[r][k] = ' ';
                    agiAtr[r][k] = atr;
                }
            agiDirty = true;
            break;
        }
        case 155: break;
        case 156: agiMenuAdd(agiMsg(log, a[0])); break;
        case 157: agiMenuItem(agiMsg(log, a[0]), a[1]); break;
        case 158: agiMenuDone = true; break;
        case 159: agiMenuEnable(a[0], true); break;
        case 160: agiMenuEnable(a[0], false); break;
        case 161: if (agiGetFlag(14)) agiMenuAsk = true; break;
        case 163: case 164: break;
        case 165: v[a[0]] = (uint8_t)(v[a[0]] * a[1]); break;
        case 166: v[a[0]] = (uint8_t)(v[a[0]] * v[a[1]]); break;
        case 167: if (a[1]) v[a[0]] = (uint8_t)(v[a[0]] / a[1]); break;
        case 168: if (v[a[1]]) v[a[0]] = (uint8_t)(v[a[0]] / v[a[1]]); break;
        case 169: agiWin.on = false; agiDirty = true; break;
        case 174: agiPriTable(a[0]); break;
        default: break;
        }
    }
    return AR_DONE;
}

// ---------------------------------------------------------------------------
// The cycle
// ---------------------------------------------------------------------------
static AGI_HOT void agiEgoKey(int d)
{
    if (!agiPlayer)
        return;
    agiObj[0].dir = (uint8_t)(agiObj[0].dir == d ? 0 : d);
}

static AGI_HOT void agiKeys(void)
{
    static uint8_t joy[16] = { 0, 7, 5, 6, 3, 0, 4, 5, 1, 8, 0, 7, 2, 1, 3, 0 };
    int k;

    while ((k = agiHostKey()) >= 0)
    {
        if (k & 0x100)
        {
            int d = joy[k & 15];
            if (k & 0x10)
                k = '\r';
            else
            {
                if (agiPlayer && (d != 0 || agiJoyDir != 0))
                    agiObj[0].dir = (uint8_t)d;
                agiJoyDir = d;
                continue;
            }
        }
        if (k & 0x200)
        {
            for (int i = 0; i < agiKeyN; i++)
            {
                if (agiKeyLo[i] == 0 && agiKeyHi[i] == (k & 0xFF))
                    agiCtl[agiKeyCtl[i]] = 1;
            }
            continue;
        }
        if (k == 0xE4 || k == 0xE5)                 // >>> faster, <<< slower: the cycle's delay, var 10.
        {
            static const uint8_t speed[4] = { 4, 2, 1, 0 };     // Slow, Normal, Fast, Fastest
            int s = 0;
            while (s < 3 && speed[s] > agiVar[10])
                s++;
            s += k == 0xE4 ? 1 : -1;
            agiVar[10] = speed[s < 0 ? 0 : s > 3 ? 3 : s];
            continue;
        }
        if (k >= 0xE0 && k <= 0xE3)
        {
            static uint8_t arrow[4] = { 3, 7, 1, 5 };
            agiEgoKey(arrow[k - 0xE0]);
            continue;
        }
        if (k >= 0x80)
            continue;
        if (k == 0x7F)
            k = 8;
        bool mapped = false;
        for (int i = 0; i < agiKeyN; i++)
        {
            if (agiKeyLo[i] == k && agiKeyLo[i] != 0)
            {
                agiCtl[agiKeyCtl[i]] = 1;
                mapped = true;
            }
        }
        if (mapped)
            continue;
        agiVar[19] = (uint8_t)k;
        if (!agiInput)
            continue;
        if (k == '\r')
        {
            if (agiLineLen > 0)
            {
                agiParse(agiLine);
                agiLineLen = 0;
                agiLine[0] = 0;
            }
        }
        else if (k == 8)
        {
            if (agiLineLen > 0)
                agiLine[--agiLineLen] = 0;
        }
        else if (k >= 32 && agiLineLen < agiVar[24] && agiLineLen < AGI_LINE - 1 - (int)strlen(agiPrompt()))
        {
            agiLine[agiLineLen++] = (char)k;
            agiLine[agiLineLen]   = 0;
        }
        agiInputLine();
    }
}

static AGI_HOT void agiCycleEnd(void)
{
    agiObj[0].dir = agiVar[6];
    if (agiStatus && (agiVar[3] != agiLastScore || agiGetFlag(9) != agiLastSound))
        agiStatusLine();
    agiVar[4] = agiVar[5] = 0;
    agiSetFlag(5, false);
    agiSetFlag(6, false);
    agiSetFlag(12, false);
    agiSetFlag(11, false);
    if (!agiTextMode)
        agiUpdate();
    agiSetFlag(2, false);
    agiSetFlag(4, false);
    agiVar[9]  = 0;
    agiVar[19] = 0;
    memset(agiCtl, 0, sizeof(agiCtl));
    if (agiMenuAsk)
        agiMenuOpen();
}

// v3: the arena's resources let go (at a new room, when it is nearly full). Logic is read again as it is
// called (from its number and offset, so nothing points into it); the views the objects have are set again.
static AGI_HOT void agiArenaFlush(void)
{
    for (int i = 0; i < 256; i++)
        if (agiLog[i].ok && agiInArena(agiLog[i].code))
            agiLog[i].ok = false;
    memset(agiLzc, 0, sizeof(agiLzc));
    agiArAt[0] = agiArAt[1] = 0;
    for (int i = 0; i < AGI_OBJS; i++)
    {
        t_AgiObj *o = &agiObj[i];
        if (o->vp == NULL || !agiInArena(o->vp))
            continue;
        uint8_t loop = o->loop, cel = o->cel;
        o->vp = o->lp = o->cp = NULL;
        agiSetView(o, o->view);
        agiSetLoop(o, loop);
        agiSetCel(o, cel);
    }
    agiFlushes++;
}

// Logic, from where it is.
static AGI_HOT void agiResume(void)
{
    for (int rooms = 0; rooms < 8; rooms++)
    {
        int r = agiRun();
        if (r == AR_WAIT)
            return;
        if (r == AR_ROOM)
        {
            if (agiV3 && agiArenaFree() < 196608u)
                agiArenaFlush();
            agiSp = 1;
            agiStack[0].log = 0;
            agiStack[0].ip  = agiLogic(0) ? agiLogic(0)->scan : 0;
            continue;
        }
        break;
    }
    agiRunning = false;
    agiCycleEnd();
}

static AGI_HOT void agiCycle(void)
{
    agiKeys();
    if (agiPlayer)
        agiVar[6] = agiObj[0].dir;
    else
        agiObj[0].dir = agiVar[6];
    for (int i = 0; i < AGI_OBJS; i++)
    {
        t_AgiObj *o = &agiObj[i];
        if ((o->flags & AO_LIVE) == AO_LIVE && o->stepCount <= 1)
            agiMotion(o);
    }
    agiRunning = true;
    agiLoopLog = -1;
    agiSp = 1;
    agiStack[0].log = 0;
    agiStack[0].ip  = agiLogic(0) ? agiLogic(0)->scan : 0;
    agiResume();
}

// The game quits: back to the SD card's browser.
static void agiQuit(void)
{
    agiGone = true;
    agiWin.on = false;
    debugf("NabuAgi: quit\r\n");
    NabuMenu_Return(agiCpu);
}

// While something is waited for: its keys.
static AGI_HOT void agiWaiting(void)
{
    int k = agiHostKey();

    if (agiWait == AW_MENU)
    {
        if (k < 0 || !agiMenuKey(k))
            return;
        agiWait  = AW_NONE;
        agiDirty = true;
        return;
    }

    if (k >= 0 && (k & 0x100))
        k = (k & 0x10) ? '\r' : -1;
    if (k == 0x7F)
        k = 8;
    switch (agiWait)
    {
    case AW_PRINT:
        if (agiWaitUntil > 0 && --agiWaitUntil == 0)
            k = '\r';
        if (k != '\r' && k != 0x1B)
            return;
        agiWin.on = false;
        break;
    case AW_PAUSE:
    case AW_PRI:
        if (k < 0 || k >= 0x80)
            return;
        agiWin.on = false;
        break;
    case AW_SLOT:
        if (k == 0x1B)
        {
            agiWin.on = false;
            break;
        }
        if (k < '0' || k > '9' || (!agiSlotSave && !agiSlotUsed[k - '0']))
            return;
        agiSlot   = k - '0';
        agiWin.on = false;
        if (agiSlotSave)
        {
            snprintf(agiDesc, sizeof(agiDesc), "%s", agiSlotDesc[agiSlot]);
            agiDescWindow();
            return;
        }
        if (!agiRestoreFrom(agiSlot))
        {
            agiMessageBox("That game cannot be restored.", AW_PRINT);
            agiDirty = true;
            return;
        }
        break;
    case AW_DESC:
    {
        int n = (int)strlen(agiDesc);
        if (k < 0 || k >= 0x80)
            return;
        if (k == 0x1B)
        {
            agiWin.on = false;
            break;
        }
        if (k == '\r')
        {
            agiWin.on = false;
            if (!agiSaveTo(agiSlot))
            {
                agiMessageBox("The game could not be saved.", AW_PRINT);
                agiDirty = true;
                return;
            }
            break;
        }
        if (k == 8 && n > 0)
            agiDesc[n - 1] = 0;
        else if (k >= 32 && n < AGI_SAVE_DESC)
        {
            agiDesc[n]     = (char)k;
            agiDesc[n + 1] = 0;
        }
        agiDescWindow();
        return;
    }
    case AW_KEY:                                    // have.key() again, with this one.
        if (k < 0 || k >= 0x80)
            return;
        agiVar[19]  = (uint8_t)k;
        agiLoopLog  = -1;
        break;
    case AW_STATUS:
        if (k < 0 || k >= 0x80)
            return;
        memcpy(agiChr, agiSavChr, sizeof(agiChr));
        memcpy(agiAtr, agiSavAtr, sizeof(agiAtr));
        agiTextMode = false;
        break;
    case AW_QUIT:
    case AW_RESTART:
        if (k != '\r' && k != 0x1B)
            return;
        agiWin.on = false;
        if (k == '\r' && agiWait == AW_QUIT)
        {
            agiQuit();
            return;
        }
        if (k == '\r')
        {
            agiReset();
            agiSetFlag(6, true);
            agiWait = AW_NONE;
            agiRunning = false;
            agiDirty = true;
            return;
        }
        break;
    case AW_STRING:
    case AW_NUM:
    {
        char *s = agiWait == AW_STRING ? agiStr[agiWaitArg] : agiLine;
        int   n = (int)strlen(s), max = agiWait == AW_STRING ? agiWaitMax : 3;
        if (k < 0 || k >= 0x80)
            return;
        if (k == '\r' || k == 0x1B)
        {
            if (k == 0x1B)
                s[0] = 0;
            if (agiWait == AW_NUM)
            {
                agiVar[agiWaitArg] = (uint8_t)atoi(agiLine);
                agiLine[0] = 0;
                agiLineLen = 0;
                agiWin.on = false;
            }
            else
                agiChr[agiWaitRow][agiWaitCol + n < 40 ? agiWaitCol + n : 39] = ' ';
            break;
        }
        if (k == 8 && n > 0)
            s[--n] = 0;
        else if (k >= 32 && n < max && (agiWait == AW_STRING || (k >= '0' && k <= '9')))
        {
            s[n++] = (char)k;
            s[n]   = 0;
        }
        if (agiWait == AW_STRING)
        {
            char t[AGI_LINE + 2];
            snprintf(t, sizeof(t), "%s%c ", s, agiCursor ? agiCursor : '_');
            agiPut(agiWaitRow, agiWaitCol, t, 0x0F);
        }
        else
        {
            int r = agiWin.r + agiWin.h - 1;
            snprintf(agiWin.text[agiWin.h < 20 ? agiWin.h : 19], 41, "%s%c", s, agiCursor ? agiCursor : '_');
            if (agiWin.h < 20 && r < 23)
                agiWin.h++;
            agiWin.h--;
            snprintf(agiWin.text[agiWin.h], 41, "%s%c", s, agiCursor ? agiCursor : '_');
            agiWin.h++;
        }
        agiDirty = true;
        return;
    }
    default:
        break;
    }
    agiWait  = AW_NONE;
    agiDirty = true;
    if (agiRunning)
        agiResume();
}

// 60 times a second.
static AGI_HOT void agiFrame(void)
{
    if (agiGone)
        return;
    agiSoundTick();
    if (++agiClock >= 60)
    {
        agiClock = 0;
        if (++agiVar[11] >= 60)
        {
            agiVar[11] = 0;
            if (++agiVar[12] >= 60)
            {
                agiVar[12] = 0;
                if (++agiVar[13] >= 24)
                {
                    agiVar[13] = 0;
                    agiVar[14]++;
                }
            }
        }
    }
    if (agiWait != AW_NONE)
    {
        agiWaiting();
        return;
    }
    if (++agiFrames >= (agiVar[10] ? agiVar[10] * 3 : 1))
    {
        agiFrames = 0;
        agiCycle();
    }
}

static AGI_HOT void agiStart(void)
{
    for (int d = 0; d < 240; d++)
        agiDotPx[d] = (uint8_t)(d * 2 / 3);
    agiPriTable(48);
    uint8_t *o = agiF[AF_OBJECT];
    if (o != NULL && !agiItemsOk(o, agiFLen[AF_OBJECT]))
    {
        agiDecrypt(o, agiFLen[AF_OBJECT]);
        if (!agiItemsOk(o, agiFLen[AF_OBJECT]))
            agiDecrypt(o, agiFLen[AF_OBJECT]);
    }
    memset(agiLog, 0, sizeof(agiLog));
    memset(agiPsgNow, 0xFF, sizeof(agiPsgNow));
    agiMenus = agiMItems = agiMPoolN = agiMenuAt = agiMenuPicks = 0;
    agiMenuCol  = 1;
    agiMenuDone = agiMenuAsk = false;
    agiPlaying = false;
    agiReset();
    agiFrames = agiClock = 0;
}

// ---------------------------------------------------------------------------
// The picture: 256 by 240, the 16 colours.
// ---------------------------------------------------------------------------
static AGI_HOT void agiGlyph(uint8_t (*dst)[256], int x, int y, uint8_t ch, int fg, int bg)
{
    const uint8_t *g = agiFont[ch >= 32 && ch < 128 ? ch - 32 : 0];
    for (int r = 0; r < 8; r++)
    {
        uint8_t  b = g[r], *p = &dst[y + r][x];
        for (int k = 0; k < 6; k++)
            p[k] = (uint8_t)((b & (0x80 >> k)) ? fg : bg);
    }
}

static AGI_HOT void agiDraw(uint8_t (*dst)[256])
{
    memset(dst, 0, 256 * 240);
    agiDirty = false;
    if (!agiTextMode && agiPicShown)
    {
        memcpy(agiComp, agiWait == AW_PRI ? agiPic : agiPic, sizeof(agiComp));
        if (agiWait == AW_PRI)
        {
            for (int y = 0; y < AGI_H; y++)
                for (int x = 0; x < AGI_W; x++)
                    agiComp[y][x] = (uint8_t)(agiPic[y][x] >> 4);
        }
        else
        {
            // Those that stand still first, each lot from the back.
            uint8_t order[AGI_OBJS];
            int     n = 0;
            for (int pass = 0; pass < 2; pass++)
            {
                int from = n;
                for (int i = 0; i < AGI_OBJS; i++)
                {
                    t_AgiObj *o = &agiObj[i];
                    if (!(o->flags & AO_DRAWN) || o->cp == NULL || ((o->flags & AO_UPDATE) != 0) != (pass == 1))
                        continue;
                    int key = o->y;
                    if (o->flags & AO_FIXPRI)
                    {
                        key = 0;
                        while (key < AGI_H - 1 && agiPriY[key] < o->pri)
                            key++;
                    }
                    int j = n++;
                    while (j > from)
                    {
                        t_AgiObj *u = &agiObj[order[j - 1]];
                        int k2 = u->y;
                        if (u->flags & AO_FIXPRI)
                        {
                            k2 = 0;
                            while (k2 < AGI_H - 1 && agiPriY[k2] < u->pri)
                                k2++;
                        }
                        if (k2 <= key)
                            break;
                        order[j] = order[j - 1];
                        j--;
                    }
                    order[j] = (uint8_t)i;
                }
            }
            for (int i = 0; i < n; i++)
            {
                t_AgiObj *o = &agiObj[order[i]];
                agiCel(agiComp, o->cp, o->loop, o->x, o->y, agiObjPri(o));
            }
        }
        for (int y = 0; y < AGI_H; y++)
        {
            int sy = AGI_Y0 + agiPlayTop * 8 + y;
            if (sy >= 240)
                break;
            uint8_t *d = &dst[sy][AGI_X0];
            const uint8_t *s = agiComp[y];
            for (int x = 0; x < 240; x++)
                d[x] = s[agiDotPx[x]] & 15;
        }
    }
    for (int r = 0; r < 25; r++)
    {
        for (int k = 0; k < 40; k++)
        {
            uint8_t atr = agiAtr[r][k];
            if (atr != 0xFF)
                agiGlyph(dst, AGI_X0 + k * 6, AGI_Y0 + r * 8, agiChr[r][k], atr & 15, atr >> 4);
        }
    }
    if (agiWin.on && !agiTextMode)
    {
        int x1 = AGI_X0 + agiWin.c * 6 - 4, x2 = AGI_X0 + (agiWin.c + agiWin.w) * 6 + 3;
        int y1 = AGI_Y0 + agiWin.r * 8 - 5, y2 = AGI_Y0 + (agiWin.r + agiWin.h) * 8 + 4;
        if (x1 < 0) x1 = 0;
        if (x2 > 255) x2 = 255;
        for (int y = y1; y <= y2; y++)
        {
            for (int x = x1; x <= x2; x++)
            {
                bool edge = (y == y1 + 1 || y == y2 - 1) ? x > x1 && x < x2 : (x == x1 + 1 || x == x2 - 1) && y > y1 && y < y2;
                dst[y][x] = edge ? 4 : 15;
            }
        }
        for (int i = 0; i < agiWin.h; i++)
            for (int k = 0; agiWin.text[i][k] && k < 40; k++)
                agiGlyph(dst, AGI_X0 + (agiWin.c + k) * 6, AGI_Y0 + (agiWin.r + i) * 8, (uint8_t)agiWin.text[i][k], 0, 15);
    }
    for (int y = 239; y > 0; y--)
    {
        int from = y * 5 / 6;
        if (from != y)
            memcpy(dst[y], dst[from], 256);
    }
}

#endif  // NABUAGI_INL
