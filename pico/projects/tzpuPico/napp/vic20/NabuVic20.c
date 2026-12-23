/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuVic20.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart). How the chips work
//                  is as MAME's mos6560.cpp (Peter Trauner) and 6522via.cpp have it, and the VIC-20 Programmer's
//                  Reference Guide: no code of them is used.
// Description:     NABU PC - Commodore VIC-20
//
//                  A 6502 at 1.02 or 1.11 MHz (m6502.inl), the memory with the expansions a program needs, the ROMs
//                  from the card (BASIC, KERNAL, characters: the user's own), the VIC (a line at a time, but colours
//                  that change within one too), the two VIAs (timers, keyboard, joystick, tape), the VIC's three
//                  tones and noise as the AY's. NTSC (261 lines of 65 cycles) or PAL (312 of 71).
//                  The picture is dot for dot, in the middle, or (SYM 9) made as wide as the screen.
//                  Cartridges (.crt .a0 .60 ..., raw or with a load address, in one file or some), programs (.prg),
//                  tapes (.tap .t64), disks (.d64), and zips of them. The KERNAL's LOAD is done here, from them; what
//                  else reads the tape has its pulses, as fast as they go. A disk's files can be read too.
//                  The memory: as the program's address says (0401: 3K more, 1201: 8K and more), or its name ([8k]).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef V20_BARE                                        // (The PC's harness has its own.)
#include "napp_fw.h"

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#endif
#include "NabuZip.inl"

#if defined(__arm__)
#define V20_HOT         __attribute__((section(".time_critical.v20")))
#else
#define V20_HOT
#endif
#ifndef V20_LOG
#define V20_LOG(...)    ((void)0)                       // The PC's test harness: what is loaded.
#endif

#ifndef V20_REAL
#define V20_REAL        0                               // The harness: the KERNAL reads tapes itself.
#endif

// The ROMs' buffer.
#define V20_BASIC_AT    0x0000
#define V20_KERNAL_AT   0x2000                          // The NTSC one, then the PAL one.
#define V20_CHARS_AT    0x6000
#define V20_FLAGS_AT    0x7000                          // Bit 0: there is an NTSC KERNAL, 1: a PAL one.
#define V20_ROMS        0x7004
#define V20_SPARE       0x10000

// What the memory has more: bits.
#define MEM_3K          0x01                            // 0400-0FFF
#define MEM_1           0x02                            // 2000-3FFF
#define MEM_2           0x04                            // 4000-5FFF
#define MEM_3           0x08                            // 6000-7FFF
#define MEM_5           0x10                            // A000-BFFF
#define MEM_ALL         0x0F                            // As BASIC can use it.

enum { V20_NONE = 0, V20_CART, V20_PRG, V20_D64, V20_T64, V20_TAP };
#define V20_PARTS       24

typedef struct { const uint8_t *d; uint32_t n; const char *name; uint8_t len, kind; } t_V20Part;

// ---------------------------------------------------------------------------
// The files
// ---------------------------------------------------------------------------
static int d64Sectors(int t)
{
    return t <= 17 ? 21 : t <= 24 ? 19 : t <= 30 ? 18 : 17;
}

// Where a sector is, -1: not there.
static int32_t d64At(uint32_t size, int t, int s)
{
    int32_t at = 0;
    if (t < 1 || t > 40 || s < 0 || s >= d64Sectors(t))
        return -1;
    for (int i = 1; i < t; i++)
        at += d64Sectors(i);
    at = (at + s) * 256;
    return at + 256 <= (int32_t)size ? at : -1;
}

static inline char v20Low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

// Where what is in the len characters at s, any case: after it, or -1.
static int v20Find(const char *s, int len, const char *what)
{
    int n = (int)strlen(what);
    for (int i = 0; i + n <= len; i++)
    {
        int k = 0;
        while (k < n && v20Low(s[i + k]) == v20Low(what[k]))
            k++;
        if (k == n)
            return i + n;
    }
    return -1;
}

static bool v20Ends(const t_V20Part *p, const char *ext)
{
    int n = (int)strlen(ext);
    return p->len >= n && v20Find(p->name + p->len - n, n, ext) == n;
}

static bool v20Sig(const uint8_t *d, uint32_t n, uint32_t at)       // "A0CBM": a cartridge that starts itself.
{
    static const uint8_t sig[5] = { 0x41, 0x30, 0xC3, 0xC2, 0xCD };
    return at + 9 <= n && memcmp(d + at + 4, sig, 5) == 0;
}

static int v20KindOf(const t_V20Part *p)
{
    const uint8_t *d = p->d;
    uint32_t       n = p->n;
    uint16_t       a = n >= 2 ? (uint16_t)(d[0] | (d[1] << 8)) : 0;
    static const char *const cart[] = { ".crt", ".a0", ".b0", ".20", ".40", ".60", ".70", ".rom", ".bin", NULL };

    if (n > 20 && memcmp(d, "C64-TAPE-RAW", 12) == 0)
        return V20_TAP;
    if (n == 174848 || n == 175531 || n == 196608 || n == 197376)
        return V20_D64;
    if (n >= 96 && memcmp(d, "C64", 3) == 0)
        return V20_T64;
    if (n < 3 || n > 0x8003)
        return V20_NONE;
    if (v20Sig(d, n, 0) || v20Sig(d, n, 2) || ((a & 0x1FFF) == 0 && a >= 0xA000 && a < 0xC000))
        return V20_CART;
    for (int i = 0; cart[i] != NULL; i++)
        if (v20Ends(p, cart[i]) && n >= 512)
            return V20_CART;
    return V20_PRG;
}

// ---------------------------------------------------------------------------
// The ROMs
// ---------------------------------------------------------------------------
#ifndef V20_BARE
static int v20ReadFile(const char *path, uint8_t *to, int max)
{
    uint8_t *p = to;
    return ESP_readFile(path, NULL, NULL, NULL, &p, max, false, 0);
}

// In startDir's plugins/vic20, or (own names only) the folder of path and the ones above it.
static int v20ReadUp(const char *path, const char *startDir, const char *name, uint8_t *to, int max)
{
    char        file[MAX_IC_FILENAME_LEN + 48];
    const char *slash = path != NULL ? strrchr(path, '/') : NULL;
    int         len = slash != NULL ? (int)(slash - path) : 0, n;

    snprintf(file, sizeof(file), "%s%splugins/vic20/%s", startDir != NULL ? startDir : "", startDir != NULL && startDir[0] != '\0' ? "/" : "", name);
    if ((n = v20ReadFile(file, to, max)) > 0)
        return n;
    if (path == NULL || (strstr(name, "9014") == NULL && strstr(name, "vic") == NULL))      // "basic.bin" may be another machine's.
        return 0;
    for (;;)
    {
        snprintf(file, sizeof(file), "%.*s%s%s", len, path, len > 0 ? "/" : "", name);
        if ((n = v20ReadFile(file, to, max)) > 0)
            return n;
        if (len == 0)
            return 0;
        while (len > 0 && path[len - 1] != '/')
            len--;
        if (len > 0)
            len--;
    }
}

static bool v20ReadOne(const char *path, const char *startDir, const char *const *names, uint8_t *to, int size)
{
    for (int i = 0; names[i] != NULL; i++)
        if (v20ReadUp(path, startDir, names[i], to, size) == size)
            return true;
    return false;
}

// NULL, or what is missing. scratch: 1M for MAME's zips.
static const char *NabuV20_Roms(uint8_t *roms, uint8_t *scratch, const char *path, const char *startDir)
{
    static const char *const basic[] = { "basic.901486-01.bin", "basic-901486-01.bin", "901486-01.ue11", "901486-01.bin", "basic.bin", "basic.rom", "basic", NULL };
    static const char *const ntsc[]  = { "kernal.901486-06.bin", "901486-06.ue12", "901486-06.bin", NULL };
    static const char *const pal[]   = { "kernal.901486-07.bin", "901486-07.ue12", "901486-07.bin", "kernal.bin", "kernal.rom", "kernal", NULL };
    static const char *const chars[] = { "characters.901460-03.bin", "chargen-901460-03.bin", "901460-03.ud7", "901460-03.bin", "chargen.bin", "chargen",
                                         "characters.bin", "char.rom", NULL };
    static const char *const zips[]  = { "vic20.zip", "vic20p.zip", "vic1001.zip", NULL };
    bool hasB = v20ReadOne(path, startDir, basic, roms + V20_BASIC_AT, 0x2000);
    bool hasN = v20ReadOne(path, startDir, ntsc, roms + V20_KERNAL_AT, 0x2000);
    bool hasP = v20ReadOne(path, startDir, pal, roms + V20_KERNAL_AT + 0x2000, 0x2000);
    bool hasC = v20ReadOne(path, startDir, chars, roms + V20_CHARS_AT, 0x1000);

    for (int i = 0; zips[i] != NULL && (!hasB || !hasC || !(hasN && hasP)) && (i == 0 || !hasB || !hasC || !(hasN || hasP) || i == 1); i++)
    {
        int n = v20ReadUp(path, startDir, zips[i], scratch, 0x100000);
        if (n <= 0 || n >= 0x100000)
            continue;
        if (!hasB)
            hasB = zipRead(scratch, (uint32_t)n, "901486-01.ue11", 0xDB4C43C1u, roms + V20_BASIC_AT, 0x2000);
        if (!hasN)
            hasN = zipRead(scratch, (uint32_t)n, "901486-06.ue12", 0xE5E7C174u, roms + V20_KERNAL_AT, 0x2000);
        if (!hasP)
            hasP = zipRead(scratch, (uint32_t)n, "901486-07.ue12", 0x4BE07CB4u, roms + V20_KERNAL_AT + 0x2000, 0x2000);
        if (!hasC)
            hasC = zipRead(scratch, (uint32_t)n, "901460-03.ud7", 0x83E032A6u, roms + V20_CHARS_AT, 0x1000);
    }
    roms[V20_FLAGS_AT] = (uint8_t)((hasN ? 1 : 0) | (hasP ? 2 : 0));
    return !hasN && !hasP ? "Needs the VIC-20's kernal ROM" : !hasB ? "Needs the VIC-20's basic ROM" : !hasC ? "Needs the VIC-20's characters ROM" : NULL;
}
#endif

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static bool            v20On, v20Pal, v20Wide, v20Ready, v20Booted, v20Paddles;
static int8_t          v20TvSet = -1, v20MemSet = -1;   // The menu's: -1 as the game's name says.
static uint8_t         v20Mem;                          // MEM_ bits: what it has.
static bool            v20MemLate;                      // All of it, but only once BASIC has started.
static uint8_t         s6Ram[0x10000];                  // All that is read, but 9000-93FF: the RAM, the ROMs, cartridges.
static uint8_t         v20Wr[256];                      // Pages that can be written.
static const uint8_t  *v20Rom;                          // The ROMs' buffer.
static t_V20Part       v20Part[V20_PARTS];
static int             v20Parts, v20Kind, v20Side;      // v20Side: which of the tapes or disks is in.
static uint16_t        v20LoadAt, v20WaitAt, v20TapeAt;            // The traps.
static uint16_t        v20Sys;                          // Its name says SYS so much.
static int             v20Lines, v20LineCyc;
static uint32_t        v20Frames;
static uint8_t         v20Pic[PIC_LINES][256];          // The frame, as it is drawn.
static uint8_t         v20Restore;
static const uint8_t  *v20File;                         // The disk, tape or program that is in.
static uint32_t        v20FileSize;
static int             v20Next;                         // The next file that LOAD"" gets.

// The VIC
static uint8_t         vic[16];
static int             vicLine;
static uint16_t        vicMem;                          // The row's first character.
static uint8_t         vicRow, vicY;                    // The rows drawn, the line of this one.
static uint8_t         vicArea;                         // 0 above, 1 in it, 2 below.
static int             vicCyc;                          // Drawn up to that cycle of the line.
static uint8_t         vicCh, vicAt;                    // The character that is being drawn.
static uint8_t         vicLb[72 * 4];
static int             winX, winY;                      // What of it is shown.
static int             winWas[4], winStill;
static uint8_t         winSq[256];
static int             winW, v20Shift;                 // v20Shift: the menu moves it by so many lines.

// The VIAs
typedef struct
{
    uint8_t ora, orb, ddra, ddrb, acr, pcr, ifr, ier, sr;
    int32_t t1, t2;                                     // Cycles till they run out, less one.
    uint16_t l1, l2;
    bool    on1, on2;                                   // A flag is to come.
    int32_t at;                                         // s6Cyc that it is up to.
} t_Via;
static t_Via           via[2];

// The tape
static uint32_t        tapAt;                           // The next pulse.
static bool            tapPlay;                         // Its button is down.
static int32_t         tapDue;                          // s6Cyc of the next edge.
static uint16_t        tapHalf;                         // The pulse's second half, to come.
static bool            tapRuns;

// Keys
static uint8_t         v20Keys[8];                      // A column's (port B's) rows down.
static uint8_t         v20Joy;                          // Up 1, down 2, left 4, right 8, fire 16: on.
static uint8_t         v20Pot[2];
static uint8_t         kTap[2], kTapPhase, kTapAge;
static uint8_t         kHeld[8][2], kHeldOn;
static bool            kSym;

static uint8_t V20_HOT v20IoRd(uint16_t a);
static void V20_HOT v20WrSlow(uint16_t a, uint8_t v);
static void V20_HOT v20Jam(uint8_t op);

static inline uint8_t v20Rd(uint16_t a)
{
    if (__builtin_expect((a & 0xFC00) == 0x9000, 0))
        return v20IoRd(a);
    return s6Ram[a];
}

static inline void v20WrB(uint16_t a, uint8_t v)
{
    if (__builtin_expect(v20Wr[a >> 8], 1))
        s6Ram[a] = v;
    else
        v20WrSlow(a, v);
}

#define S6_HOT              V20_HOT
#define S6_RD(a)            v20Rd(a)
#define S6_WR(a, v)         v20WrB(a, v)
#define S6_DUMMY(a, v)      do { if (((a) & 0xFC00) == 0x9000) v20WrSlow(a, v); } while (0)
#define S6_JAM(op)          v20Jam(op)
#define S6_MORE
#ifdef V20_STEP
#define S6_STEP()           V20_STEP()
#endif
#include "m6502.inl"

// ---------------------------------------------------------------------------
// The VIC
// ---------------------------------------------------------------------------
static inline uint8_t vicRd(uint16_t a)                 // Its addresses: 0000 is 8000, 2000 is 0000.
{
    return s6Ram[(a & 0x2000) ? (a & 0x1FFF) : (0x8000 | (a & 0x1FFF))];
}

// The line up to cycle until, with the registers as they are.
static void V20_HOT vicDraw(int until)
{
    if (until > v20LineCyc)
        until = v20LineCyc;
    int      x0 = vic[0] & 0x7F, cols = vic[2] & 0x7F, tall = vic[3] & 1;
    uint8_t  back = vic[15] >> 4, frame = vic[15] & 7, aux = vic[14] >> 4;
    bool     rev = !(vic[15] & 8);
    uint16_t gen = (uint16_t)((vic[5] & 15) << 10);
    uint8_t *p = &vicLb[vicCyc * 4];

    for (int c = vicCyc; c < until; c++, p += 4)
    {
        int at = c - x0;
        if (vicArea != 1 || at < 0 || (at >> 1) >= cols)
        {
            memset(p, frame, 4);
            continue;
        }
        if (!(at & 1) || c == vicCyc)
        {
            uint16_t m = (uint16_t)(vicMem + (at >> 1));
            uint8_t  ch = vicRd(m & 0x3FFF);
            vicAt = s6Ram[0x9400 | (m & 0x3FF)] & 15;
            vicCh = vicRd((uint16_t)((gen + (tall ? ch * 16 : ch * 8) + vicY) & 0x3FFF));
        }
        uint8_t g = (at & 1) ? (uint8_t)(vicCh & 15) : (uint8_t)(vicCh >> 4), one = vicAt & 7;
        if (vicAt & 8)
        {
            int a = g >> 2, b = g & 3;
            p[0] = p[1] = a == 0 ? back : a == 1 ? frame : a == 2 ? one : aux;
            p[2] = p[3] = b == 0 ? back : b == 1 ? frame : b == 2 ? one : aux;
        }
        else
        {
            if (rev)
                g ^= 15;
            p[0] = (g & 8) ? one : back;
            p[1] = (g & 4) ? one : back;
            p[2] = (g & 2) ? one : back;
            p[3] = (g & 1) ? one : back;
        }
    }
    vicCyc = until > vicCyc ? until : vicCyc;
}

static uint8_t V20_HOT vicRead(int r)
{
    switch (r)
    {
        case 3:  return (uint8_t)((vic[3] & 0x7F) | ((vicLine & 1) << 7));
        case 4:  return (uint8_t)(vicLine >> 1);
        case 6:
        case 7:  return 0;                              // No light pen.
        case 8:
        case 9:  return v20Paddles ? v20Pot[r - 8] : 0xFF;
        default: return vic[r];
    }
}

static inline void V20_HOT vicWrite(int r, uint8_t v)
{
    if (vic[r] == v)
        return;
    if (r < 6 || r >= 14)
        vicDraw((int)s6Cyc);
    vic[r] = v;
}

// A line begins: is it in the picture?
static void V20_HOT vicStart(void)
{
    vicCyc = 0;
    if (vicLine == 0)
        vicArea = 0;
    if (vicArea == 0 && vicLine == vic[1] * 2)
    {
        vicArea = 1;
        vicRow  = vicY = 0;
        vicMem  = (uint16_t)(((vic[5] & 0xF0) << 6) | ((vic[2] & 0x80) << 2));
    }
}

static void V20_HOT vicEnd(void)
{
    vicDraw(v20LineCyc);
    int row = vicLine - winY;
    if (row >= 0 && row < PIC_LINES)
    {
        uint8_t *out = v20Pic[row];
        int      total = v20LineCyc * 4, x = winX;
        if (v20Wide && winW > 0)
        {
            for (int i = 0; i < 256; i++)
                out[i] = vicLb[x + winSq[i]];
        }
        else if (x >= 0 && x + 256 <= total)
            memcpy(out, vicLb + x, 256);
        else
            for (int i = 0; i < 256; i++)
                out[i] = (x + i >= 0 && x + i < total) ? vicLb[x + i] : (uint8_t)(vic[15] & 7);
    }
    if (vicArea == 1)
    {
        if (++vicY >= ((vic[3] & 1) ? 16 : 8))
        {
            vicY   = 0;
            vicMem = (uint16_t)(vicMem + (vic[2] & 0x7F));
            vicRow++;
        }
        if (vicRow >= ((vic[3] >> 1) & 0x3F))
            vicArea = 2;
    }
}

// Which part of its frame is shown: the picture in the middle, and there it stays while a game shakes or scrolls it.
static void vicWindow(bool now)
{
    int total = v20LineCyc * 4, x = (vic[0] & 0x7F) * 4, w = (vic[2] & 0x7F) * 8, y = vic[1] * 2;
    int h = ((vic[3] >> 1) & 0x3F) * ((vic[3] & 1) ? 16 : 8), is[4] = { x, w, y, h };

    if (memcmp(is, winWas, sizeof(is)) != 0)
    {
        memcpy(winWas, is, sizeof(is));
        winStill = 0;
        if (!now)
            return;
    }
    if (++winStill != 12 && !now)
        return;
    if (w == 0 || h == 0 || x >= total || y >= v20Lines)
        return;
    if (x + w > total)
        w = total - x;
    if (y + h > v20Lines)
        h = v20Lines - y;
    winY = h < PIC_LINES ? y - (((PIC_LINES - h) / 2) & ~7) : y + (h - PIC_LINES) / 2;
    winY += v20Shift;
    winX = w < 256 ? x - (((256 - w) / 2) & ~7) : x + (w - 256) / 2;
    winW = w < 256 ? w : 0;
    if (v20Wide && winW > 0)
    {
        winX = x;
        for (int i = 0; i < 256; i++)
            winSq[i] = (uint8_t)(i * w / 256);
    }
}

// The voices as the AY's tones; the noise with the first that is silent, or the last.
static void V20_HOT v20Sound(t_Z80CPU *cpu)
{
    static const uint8_t level[16] = { 0, 8, 9, 10, 11, 11, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15 };
    uint32_t clk = v20Pal ? 1108405 : 1022727;
    uint8_t  mixer = 0x3F, lv = level[vic[14] & 15];
    int      free = -1;
    if (tapRuns)                                        // It runs faster than it sounds.
        lv = 0;

    for (int n = 0; n < 3; n++)
    {
        uint8_t  r = vic[10 + n];
        uint32_t d = (uint32_t)(~r & 0x7F);
        uint32_t hz = clk / ((d ? d : 128) * (256u >> n));
        if (!(r & 0x80) || hz > 18000)
        {
            if (free < 0)
                free = n;
            continue;
        }
        uint32_t p = 111861 / hz;
        NabuConsole_Psg(cpu, (uint8_t)(n * 2), (uint8_t)(p < 1 ? 1 : p > 4095 ? 4095 : p));
        NabuConsole_Psg(cpu, (uint8_t)(n * 2 + 1), (uint8_t)(p > 4095 ? 15 : p >> 8));
        mixer &= (uint8_t)~(1 << n);
    }
    if (vic[13] & 0x80)
    {
        uint32_t d = (uint32_t)(~vic[13] & 0x7F), p = (d ? d : 128) * 7 / 2;
        if (free < 0)
            free = 2;
        NabuConsole_Psg(cpu, 6, (uint8_t)(p < 1 ? 1 : p > 31 ? 31 : p));
        mixer &= (uint8_t)~(8 << free);
    }
    for (int n = 0; n < 3; n++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + n), (mixer & (9 << n)) != (9 << n) ? lv : 0);
    NabuConsole_Psg(cpu, 7, (uint8_t)(0x40 | mixer));   // The NABU's directions: A out, B in.
}

// ---------------------------------------------------------------------------
// The VIAs (0: 9110, its interrupt the NMI; 1: 9120, the IRQ) and what is on them
// ---------------------------------------------------------------------------
static void V20_HOT v20Irqs(void)
{
    s6SetNmi((via[0].ifr & via[0].ier & 0x7F) != 0);
    s6Irq = (via[1].ifr & via[1].ier & 0x7F) != 0;
}

static inline void V20_HOT viaCount(t_Via *v, int32_t n)
{
    v->t1 -= n;
    if (v->t1 < 0)
    {
        if (v->acr & 0x40)                              // Again and again.
        {
            int32_t p = v->l1 + 2;
            v->t1 += ((-v->t1 + p - 1) / p) * p;
            v->ifr |= 0x40;
        }
        else
        {
            if (v->on1)
                v->ifr |= 0x40;
            v->on1 = false;
            v->t1 += 0x10000;
        }
    }
    if (!(v->acr & 0x20))
    {
        v->t2 -= n;
        if (v->t2 < 0)
        {
            if (v->on2)
                v->ifr |= 0x20;
            v->on2 = false;
            v->t2 += 0x10000;
        }
    }
}

static void V20_HOT viaSync(void)
{
    for (int i = 0; i < 2; i++)
    {
        int32_t n = s6Cyc - via[i].at;
        if (n > 0)
        {
            viaCount(&via[i], n);
            via[i].at = s6Cyc;
        }
    }
    v20Irqs();
}

static inline int32_t viaDue(const t_Via *v)            // Cycles from v->at to a timer's interrupt, -1: none.
{
    int32_t best = -1;
    if ((v->ier & 0x40) && !(v->ifr & 0x40) && (v->on1 || (v->acr & 0x40)))
        best = v->t1 + 1;
    if ((v->ier & 0x20) && v->on2 && !(v->acr & 0x20) && (best < 0 || v->t2 + 1 < best))
        best = v->t2 + 1;
    return best;
}

static inline void viaEdge(t_Via *v, bool rise)         // CA1's.
{
    if (rise == ((v->pcr & 1) != 0))
        v->ifr |= 2;
}

static inline bool v20Motor(void)                       // Low: it runs.
{
    return (via[0].pcr & 0x0E) == 0x0C;
}

static uint8_t V20_HOT viaIn(int n, bool b)             // What is on the pins.
{
    t_Via *v = &via[n];
    if (n == 0)
    {
        if (b)
            return (uint8_t)(v->orb | ~v->ddrb);
        uint8_t in = 0xFF;
        if (v20Joy & 1)  in &= (uint8_t)~0x04;
        if (v20Joy & 2)  in &= (uint8_t)~0x08;
        if (v20Joy & 4)  in &= (uint8_t)~0x10;
        if (v20Joy & 16) in &= (uint8_t)~0x20;
        if (tapPlay)     in &= (uint8_t)~0x40;
        if ((via[1].pcr & 0x0E) != 0x0C) in &= (uint8_t)~0x01;     // The serial bus: only what it sends itself.
        if ((via[1].pcr & 0xE0) != 0xC0) in &= (uint8_t)~0x02;
        return (uint8_t)(in & (v->ora | ~v->ddra));
    }
    uint8_t pa = (uint8_t)(v->ora | ~v->ddra), pb = (uint8_t)(v->orb | ~v->ddrb);
    if (!b)
    {
        for (int c = 0; c < 8; c++)
            if (!(pb & (1 << c)))
                pa &= (uint8_t)~v20Keys[c];
        return pa;
    }
    for (int c = 0; c < 8; c++)
        if (v20Keys[c] & ~pa)
            pb &= (uint8_t)~(1 << c);
    if (v20Joy & 8)
        pb &= 0x7F;
    return pb;
}

static uint8_t V20_HOT viaRead(int n, int r)
{
    t_Via  *v = &via[n];
    uint8_t x;
    viaSync();
    switch (r)
    {
        case 0:
            v->ifr &= (uint8_t)~0x18;
            v20Irqs();
            x = viaIn(n, true);
            return (uint8_t)((x & ~v->ddrb) | (v->orb & v->ddrb));
        case 1:
            v->ifr &= (uint8_t)~0x03;
            v20Irqs();
            return viaIn(n, false);
        case 2:  return v->ddrb;
        case 3:  return v->ddra;
        case 4:
            v->ifr &= (uint8_t)~0x40;
            v20Irqs();
            return (uint8_t)v->t1;
        case 5:  return (uint8_t)(v->t1 >> 8);
        case 6:  return (uint8_t)v->l1;
        case 7:  return (uint8_t)(v->l1 >> 8);
        case 8:
            v->ifr &= (uint8_t)~0x20;
            v20Irqs();
            return (uint8_t)v->t2;
        case 9:  return (uint8_t)(v->t2 >> 8);
        case 10: return v->sr;
        case 11: return v->acr;
        case 12: return v->pcr;
        case 13: return (uint8_t)((v->ifr & 0x7F) | ((v->ifr & v->ier & 0x7F) ? 0x80 : 0));
        case 14: return (uint8_t)(v->ier | 0x80);
        default: return viaIn(n, false);
    }
}

static void V20_HOT viaWrite(int n, int r, uint8_t d)
{
    t_Via *v = &via[n];
    viaSync();
    switch (r)
    {
        case 0:  v->orb = d; v->ifr &= (uint8_t)~0x18; break;
        case 1:  v->ora = d; v->ifr &= (uint8_t)~0x03; break;
        case 2:  v->ddrb = d; break;
        case 3:  v->ddra = d; break;
        case 4:
        case 6:  v->l1 = (uint16_t)((v->l1 & 0xFF00) | d); break;
        case 5:
            v->l1 = (uint16_t)((v->l1 & 0xFF) | (d << 8));
            v->t1 = v->l1 + 1;
            v->on1 = true;
            v->ifr &= (uint8_t)~0x40;
            break;
        case 7:
            v->l1 = (uint16_t)((v->l1 & 0xFF) | (d << 8));
            v->ifr &= (uint8_t)~0x40;
            break;
        case 8:  v->l2 = d; break;
        case 9:
            v->t2 = (d << 8) + v->l2 + 1;
            v->on2 = true;
            v->ifr &= (uint8_t)~0x20;
            break;
        case 10: v->sr = d; break;
        case 11: v->acr = d; break;
        case 12: v->pcr = d; break;
        case 13: v->ifr &= (uint8_t)~d; break;
        case 14:
            if (d & 0x80)
                v->ier |= (uint8_t)(d & 0x7F);
            else
                v->ier &= (uint8_t)~d;
            break;
        default: v->ora = d; break;
    }
    v20Irqs();
}

static uint8_t V20_HOT v20IoRd(uint16_t a)
{
    uint8_t v = 0xFF;
    if (a < 0x9100 && !(a & 0x30))
        return vicRead(a & 15);
    if (a & 0x10)
        v &= viaRead(0, a & 15);
    if (a & 0x20)
        v &= viaRead(1, a & 15);
    return v;
}

static void V20_HOT v20WrSlow(uint16_t a, uint8_t v)
{
    if ((a & 0xFC00) == 0x9000)
    {
        if (a < 0x9100 && !(a & 0x30))
            vicWrite(a & 15, v);
        if (a & 0x10)
            viaWrite(0, a & 15, v);
        if (a & 0x20)
            viaWrite(1, a & 15, v);
    }
    else if ((a & 0xFC00) == 0x9400)                    // The colours: four bits.
        s6Ram[a] = v | 0xF0;
}

// ---------------------------------------------------------------------------
// The tape's pulses (.tap): for LOAD all of a file at once (tapFile), for what reads them itself one after another
// ---------------------------------------------------------------------------
static uint32_t V20_HOT tapPulse(uint32_t *at)          // The next one's cycles, 0: the end.
{
    uint32_t p = *at, n = v20FileSize;
    if (p >= n)
        return 0;
    uint8_t b = v20File[p++];
    if (b != 0)
    {
        *at = p;
        return b * 8u;
    }
    if (v20File[12] == 0)
    {
        *at = p;
        return 256 * 8;
    }
    if (p + 3 > n)
    {
        *at = n;
        return 0;
    }
    uint32_t c = v20File[p] | (v20File[p + 1] << 8) | ((uint32_t)v20File[p + 2] << 16);
    *at = p + 3;
    return c ? c : 1;
}

// The next block as the KERNAL writes it: a long tone of short pulses, then bytes: a long and a medium pulse, eight bits
// (short and medium: 0), their parity. out: without its countdown (*first: how that began, 89 or 09), with its checksum.
// Its length, -1: none left. A tape has each twice: what is not right in the first (bad: which) is taken from the second.
#define TAP_BAD         64
typedef struct { uint8_t first; int bads; uint16_t bad[TAP_BAD]; } t_TapErr;

static int tapBlock(uint32_t *at, uint8_t *out, int max, t_TapErr *err, const t_TapErr *fix)
{
    uint32_t sum = 0, run = 0, p, s, med, lng, back;
    for (;;)
    {
        // The tone: 40 pulses of about the same length.
        while (run < 40)
        {
            if ((p = tapPulse(at)) == 0)
                return -1;
            if (p >= 250 && p <= 620 && (run == 0 || (p * run * 5 > sum * 4 && p * run * 4 < sum * 5)))
            {
                sum += p;
                run++;
            }
            else
                sum = run = 0;
        }
        s = sum / run;
        do
        {
            if ((p = tapPulse(at)) == 0)
                return -1;
            if (p * 8 < s * 10 && p * 2 > s)            // Still it: its length goes along.
                s = (s * 15 + p + 8) / 16;
        } while (p * 8 < s * 10);
        sum = run = 0;
        lng = s * 165 / 100;
        if (p < lng)
            continue;
        int  n = 0, got = 0, lost = 0;
        bool end = false;
        err->bads = 0;
        while (!end && lost < 24)                       // p: a long one, a byte's mark or the end's.
        {
            med = s * 122 / 100;
            lng = s * 165 / 100;
            back = *at;
            uint32_t q = tapPulse(at);
            if (q < med)                                // The end's (a zero: the tape's).
                break;
            uint8_t v = 0, par = 1;
            bool    bad = q >= lng;
            for (int b = 0; b < 9 && !bad; b++)
            {
                back = *at;
                uint32_t h1 = tapPulse(at);
                if (h1 >= lng || h1 == 0)
                {
                    *at = back;
                    bad = true;
                    break;
                }
                back = *at;
                uint32_t h2 = tapPulse(at);
                if (h2 >= lng || h2 == 0)
                {
                    *at = back;
                    bad = true;
                    break;
                }
                bool one = h1 > h2;                     // Which of them is the longer.
                if (h1 * 100 < h2 * 108 && h2 * 100 < h1 * 108)
                    bad = true;
                s = (s * 31 + (one ? h2 : h1) + 16) / 32;
                if (b < 8)
                {
                    v = (uint8_t)(v | (one ? 1 << b : 0));
                    par ^= one ? 1 : 0;
                }
                else if (par != (one ? 1 : 0))
                    bad = true;
            }
            if (got < 9)
            {
                if (got == 0)
                    err->first = v;
                if (bad || (v & 0x7F) != 9 - got || (v ^ err->first) & 0x80)
                {
                    if (!bad && (v & 0x7F) < 9 && (v & 0x7F) > 0)   // Its beginning is lost.
                    {
                        err->first = (uint8_t)((v & 0x80) | 9);
                        got = 9 - (v & 0x7F);
                    }
                    else
                        break;
                }
            }
            else
            {
                if (n < max)
                {
                    bool was = false;
                    for (int i = 0; fix != NULL && i < fix->bads; i++)
                        was |= fix->bad[i] == n;
                    if (fix == NULL || (was && !bad))
                        out[n] = v;
                    if (bad && (fix == NULL || was) && err->bads < TAP_BAD)
                        err->bad[err->bads++] = (uint16_t)n;
                }
                n++;
                lost = bad ? lost + 1 : 0;
            }
            got++;
            // The next byte's mark: at once, or where the next one is.
            for (int i = 0; i < 40; i++)
            {
                p = tapPulse(at);
                if (p >= lng || p == 0)
                    break;
                if (!bad && n > 0 && n <= max && (fix == NULL) && i == 0)
                    err->bad[err->bads < TAP_BAD ? err->bads++ : TAP_BAD - 1] = (uint16_t)(n - 1);
                bad = true;
            }
            if (p < lng)
                break;
        }
        if (got < 10)
            continue;
        if (lost > 0)                                   // What came after the end was none of it.
        {
            n -= lost;
            while (err->bads > 0 && err->bad[err->bads - 1] >= n)
                err->bads--;
        }
        return n;
    }
}

static bool tapSum(const uint8_t *d, int n)
{
    uint8_t x = 0;
    for (int i = 0; i < n; i++)
        x ^= d[i];
    return x == 0;
}

// A block, right as far as its two copies are. want: its length if it is known, else 0.
static int tapBoth(uint32_t *at, uint8_t *out, int max, int want, bool *ok)
{
    static t_TapErr e1, e2;
    int             n;
    do
    {
        n = tapBlock(at, out, max, &e1, NULL);
        if (n < 0)
            return -1;
    } while (n < 2);
    if (want > 0 && n < want)                           // What is missing at its end: the second has it.
    {
        for (int i = n; i < want && i < max && e1.bads < TAP_BAD; i++)
            e1.bad[e1.bads++] = (uint16_t)i;
        if (want - n > TAP_BAD)
            e1.bads = 0, n = 0;
    }
    if (e1.first == 0x89)
    {
        uint32_t then = *at;
        bool     whole = n > 0 && e1.bads == 0 && n <= max && (tapSum(out, n) || (want > 0 && n > want && tapSum(out, want)));
        int      n2 = tapBlock(&then, out, max, &e2, n == 0 ? NULL : &e1);
        if (n2 > 0 && e2.first == 0x09)
        {
            *at = then;
            if (!whole && (n == 0 || n2 > n))
                n = n2;
            if (!whole)
                e1.bads = e2.bads;
        }
    }
    while (want > 0 && e1.bads > 0 && e1.bad[e1.bads - 1] >= want)
        e1.bads--;
    *ok = n <= max && e1.bads == 0 && (tapSum(out, n) || (want > 0 && n > want && tapSum(out, want)));
    return n;
}

// ---------------------------------------------------------------------------
// The KERNAL's LOAD, from the disk, the tape or the programs
// ---------------------------------------------------------------------------
static uint8_t         v20CartAt;                       // Blocks that are a cartridge's: MEM_ bits.
static const uint8_t  *v20Spare;                        // 64K and more in PSRAM: a tape's file, a disk's channels.
static void v20Expand(uint8_t mem);
typedef struct
{
    const uint8_t *name;                                // Padded with 0xA0 (a disk) or spaces (a tape).
    int            type, blocks;                        // 0x82: a closed PRG.
    int            t, s;                                // A disk's first sector.
    const uint8_t *data;                                // Not a disk's: it, its address.
    uint32_t       size;
    uint16_t       addr;
} t_V20Entry;

// The i-th file, false: there is none.
static bool v20Entry(int i, t_V20Entry *e)
{
    memset(e, 0, sizeof(*e));
    if (v20Kind == V20_D64)
    {
        int t = 18, s = 1;
        for (int k = 0; k < 40 && t != 0; k++)
        {
            int32_t at = d64At(v20FileSize, t, s);
            if (at < 0)
                return false;
            const uint8_t *sec = v20File + at;
            for (int j = 0; j < 8; j++)
            {
                const uint8_t *d = sec + j * 32;
                if (d[2] == 0)
                    continue;
                if (i-- == 0)
                {
                    e->name   = d + 5;
                    e->type   = d[2];
                    e->t      = d[3];
                    e->s      = d[4];
                    e->blocks = d[30] | (d[31] << 8);
                    return true;
                }
            }
            t = sec[0];
            s = sec[1];
        }
        return false;
    }
    if (v20Kind == V20_T64)
    {
        int max = v20File[0x22] | (v20File[0x23] << 8);
        for (int k = 0; k < max && 0x40 + (uint32_t)k * 32 + 32 <= v20FileSize; k++)
        {
            const uint8_t *d = v20File + 0x40 + k * 32;
            uint32_t       at = d[8] | (d[9] << 8) | ((uint32_t)d[10] << 16) | ((uint32_t)d[11] << 24);
            uint16_t       start = (uint16_t)(d[2] | (d[3] << 8)), end = (uint16_t)(d[4] | (d[5] << 8));
            if (d[0] == 0 || at >= v20FileSize)
                continue;
            if (i-- == 0)
            {
                uint32_t size = (uint32_t)(uint16_t)(end - start);
                if (size == 0 || at + size > v20FileSize)
                    size = v20FileSize - at;
                for (int m = 0; m < max && 0x40 + (uint32_t)m * 32 + 32 <= v20FileSize; m++)
                {
                    const uint8_t *o = v20File + 0x40 + m * 32;
                    uint32_t       oat = o[8] | (o[9] << 8) | ((uint32_t)o[10] << 16) | ((uint32_t)o[11] << 24);
                    if (o[0] != 0 && oat > at && oat - at < size)   // The next one starts there.
                        size = oat - at;
                }
                e->name   = d + 16;
                e->type   = 0x82;
                e->data   = v20File + at;
                e->size   = size;
                e->addr   = start;
                e->blocks = (int)((size + 253) / 254);
                return true;
            }
        }
        return false;
    }
    if (v20Kind == V20_PRG && i < v20Parts)
    {
        static uint8_t   name[16];
        const t_V20Part *p = &v20Part[i];
        int              n = 0;
        memset(name, 0xA0, sizeof(name));
        for (; n < 16 && n < p->len && !(p->name[n] == '.' && p->len - n <= 4); n++)
            name[n] = (uint8_t)(p->name[n] >= 'a' && p->name[n] <= 'z' ? p->name[n] - 32 : p->name[n]);
        e->name   = name;
        e->type   = 0x82;
        e->data   = p->d + 2;
        e->size   = p->n - 2;
        e->addr   = (uint16_t)(p->d[0] | (p->d[1] << 8));
        e->blocks = (int)((p->n + 253) / 254);
        return true;
    }
    return false;
}

static int v20NameLen(const uint8_t *name)
{
    int n = 16;
    while (n > 0 && (name[n - 1] == 0xA0 || (v20Kind != V20_D64 && name[n - 1] == ' ')))
        n--;
    return n;
}

static bool v20Match(const uint8_t *pat, int plen, const t_V20Entry *e)
{
    int nlen = v20NameLen(e->name);
    if (v20Kind == V20_PRG && v20Parts == 1)
        return true;
    for (int i = 0; i < plen; i++)
    {
        if (pat[i] == '*')
            return true;
        if (i >= nlen || (pat[i] != '?' && v20Low((char)pat[i]) != v20Low((char)e->name[i])))
            return false;
    }
    return plen == nlen;
}

// The file into memory, at addr (or its own if own). The end, -1: it is not there.
static int32_t v20LoadEntry(const t_V20Entry *e, bool own, uint16_t addr)
{
    uint32_t a;
    if (v20Kind != V20_D64)
    {
        uint32_t n = e->size;
        a = own ? e->addr : addr;
        for (uint32_t i = 0; i < n && a < 0x10000; i++)
            v20WrB((uint16_t)a++, e->data[i]);
        return (int32_t)a;
    }
    int  t = e->t, s = e->s, got = 0;
    bool first = true;
    a = addr;
    for (int k = 0; k < 800 && t != 0; k++)
    {
        int32_t at = d64At(v20FileSize, t, s);
        if (at < 0)
            return -1;
        const uint8_t *sec = v20File + at;
        int            last = sec[0] == 0 ? sec[1] : 255;
        for (int i = 2; i <= last; i++)
        {
            if (first)
            {
                got = got | (sec[i] << (i == 2 ? 0 : 8));
                if (i == 3)
                {
                    first = false;
                    if (own)
                        a = (uint16_t)got;
                }
                continue;
            }
            if (a < 0x10000)
                v20WrB((uint16_t)a++, sec[i]);
        }
        t = sec[0];
        s = sec[1];
    }
    return (int32_t)a;
}

// A BASIC line of the directory at o (as if at addr): its number, its text.
static int v20DirLine(uint8_t *o, int at, uint16_t addr, int num, const uint8_t *text, int len)
{
    uint16_t next = (uint16_t)(addr + at + 4 + len + 1);
    o[at]     = (uint8_t)next;
    o[at + 1] = (uint8_t)(next >> 8);
    o[at + 2] = (uint8_t)num;
    o[at + 3] = (uint8_t)(num >> 8);
    memcpy(o + at + 4, text, (size_t)len);
    o[at + 4 + len] = 0;
    return at + 4 + len + 1;
}

// "$": the directory as BASIC has it, to o, for memory at addr. The end there.
static int32_t v20DirTo(uint8_t *o, uint16_t addr, uint32_t room)
{
    static const char *types[8] = { "DEL", "SEQ", "PRG", "USR", "REL", "???", "???", "???" };
    uint8_t     text[40];
    int         at = 0, free = 0, n;
    t_V20Entry  e;
    int32_t     bam = v20Kind == V20_D64 ? d64At(v20FileSize, 18, 0) : -1;

    text[0] = 0x12;
    text[1] = '"';
    if (bam >= 0)
    {
        memcpy(text + 2, v20File + bam + 0x90, 16);
        for (int i = 2; i < 18; i++)
            if (text[i] == 0xA0)
                text[i] = ' ';
        text[18] = '"';
        text[19] = ' ';
        memcpy(text + 20, v20File + bam + 0xA2, 2);
        text[22] = ' ';
        memcpy(text + 23, v20File + bam + 0xA5, 2);
        n = 25;
        for (int t = 1; t <= 35; t++)
            if (t != 18)
                free += v20File[bam + 4 * t];
    }
    else
    {
        memcpy(text + 2, v20Kind == V20_T64 ? "TAPE            \" T6 4A" : "PROGRAM         \" PR 2A", 23);
        n = 25;
    }
    at = v20DirLine(o, at, addr, 0, text, n);
    for (int i = 0; v20Entry(i, &e) && (uint32_t)at + 48 < room; i++)
    {
        int len = v20NameLen(e.name), k = 0;
        int pad = e.blocks < 10 ? 3 : e.blocks < 100 ? 2 : 1;
        for (; k < pad; k++)
            text[k] = ' ';
        text[k++] = '"';
        memcpy(text + k, e.name, (size_t)len);
        k += len;
        text[k++] = '"';
        for (int j = len; j < 16; j++)
            text[k++] = ' ';
        text[k++] = (e.type & 0x80) ? ' ' : '*';
        memcpy(text + k, types[e.type & 7], 3);
        k += 3;
        if (e.type & 0x40)
            text[k++] = '<';
        at = v20DirLine(o, at, addr, e.blocks, text, k);
    }
    memcpy(text, "BLOCKS FREE.             ", 25);
    at = v20DirLine(o, at, addr, free, text, 25);
    o[at++] = 0;
    o[at++] = 0;
    return addr + at;
}

static int32_t v20Directory(uint16_t addr)
{
    return v20DirTo(&s6Ram[addr], addr, 0x10000u - addr - 64);
}

// Done: as the KERNAL leaves it.
static void v20Loaded(int32_t end)
{
    s6X        = (uint8_t)end;
    s6Y        = (uint8_t)(end >> 8);
    s6Ram[0xAE] = (uint8_t)end;
    s6Ram[0xAF] = (uint8_t)(end >> 8);
    s6Ram[0x90] = 0x40;
    s6C = 0;
}

static void v20Rts(void)
{
    uint8_t lo = S6POP();
    s6PC = (uint16_t)((lo | (S6POP() << 8)) + 1);
}

static uint8_t         v20Boots;                        // LOADs that v20Boot typed.
static const char     *v20Pend;                         // More to type: a line at a time.
static char            v20Line2[32];

// The KERNAL reads a block of the tape, to where C1 says until AE (its header too): from its JSR "PRESS PLAY", at. What
// is around it, its messages and all that it leaves, is the KERNAL's own. A block that is not clean it reads itself.
static void v20Rts(void);
static void v20Tape(uint16_t at)
{
    uint8_t *data = (uint8_t *)v20Spare;
    uint32_t to = tapAt < 20 ? 20 : tapAt;
    uint16_t a = (uint16_t)(s6Ram[0xC1] | (s6Ram[0xC2] << 8)), end = (uint16_t)(s6Ram[0xAE] | (s6Ram[0xAF] << 8));
    bool     ok = false;
    int      size = (uint16_t)(end - a), n;

    tapPlay = true;
    if (!V20_REAL && v20Kind == V20_TAP)
    {
        n = tapBoth(&to, data, V20_SPARE, size + 1, &ok);
        V20_LOG("tape: %04X-%04X: %d bytes at %u%s", a, end, n, (unsigned)tapAt, ok && n > size ? "" : ", not clean");
        if (ok && n > size)
        {
            uint8_t was0 = s6Ram[0x314], was1 = s6Ram[0x315];
            tapAt = to;
            s6Ram[0x29F] = was0;                        // The interrupt's vector is there meanwhile: a tape may change it.
            s6Ram[0x2A0] = was1;
            if (s6Ram[0x93] == 0)
                for (int i = 0; i < size; i++)
                    v20WrB((uint16_t)(a + i), data[i]);
            if (s6Ram[0x2A0] != 0)
            {
                s6Ram[0x315] = s6Ram[0x2A0];
                s6Ram[0x314] = s6Ram[0x29F];
            }
            s6Ram[0x2A0] = 0;
            s6Ram[0xAC]  = (uint8_t)end;
            s6Ram[0xAD]  = (uint8_t)(end >> 8);
            s6Ram[0xC0]  = 1;
            s6Ram[0xBE]  = 0;
            via[0].pcr |= 0x0E;                         // The motor is off.
            s6C = 0;
            s6I = 0;
            v20Rts();
            return;
        }
    }
    S6PUSH((uint8_t)((at + 2) >> 8));                   // The JSR.
    S6PUSH((uint8_t)(at + 2));
    s6PC = (uint16_t)(s6Ram[at + 1] | (s6Ram[at + 2] << 8));
}

// LOAD (A: 0 load, else verify), from its STA $93.
static void v20Load(uint16_t at)
{
    uint8_t    dev = s6Ram[0xBA], sa = s6Ram[0xB9], len = s6Ram[0xB7];
    uint16_t   np = (uint16_t)(s6Ram[0xBB] | (s6Ram[0xBC] << 8));
    uint16_t   addr = (uint16_t)(s6Ram[0xC3] | (s6Ram[0xC4] << 8));
    uint8_t    name[20];
    int        plen = 0;
    bool       disk = v20Kind == V20_D64;
    t_V20Entry e;

    s6Ram[0x93] = s6A;
    if (v20Kind == V20_NONE || v20Kind == V20_CART || !(dev >= 8 || dev == 1) || (disk && dev == 1 && v20Boots == 0) || v20Kind == V20_TAP)
    {
        if (v20Kind == V20_TAP && dev == 1)
        {
            tapPlay = true;                             // Its button.
            v20Boots = 0;
        }
        s6PC = (uint16_t)(at + 2);                      // As it was.
        return;
    }
    s6Ram[0x90] = 0;
    for (int i = 0; i < len && plen < 18; i++)
        name[plen++] = v20Rd((uint16_t)(np + i));
    if (disk && v20Boots > 0 && dev == 1)               // v20Boot's LOAD: the disk's first.
    {
        dev = s6Ram[0xBA] = 8;
        name[0] = '*';
        plen    = 1;
    }
    if (v20Boots > 0)
        v20Boots--;
    if (dev >= 8)
    {
        if (plen >= 2 && name[1] == ':')                // 0:NAME
        {
            memmove(name, name + 2, (size_t)(plen - 2));
            plen -= 2;
        }
        else if (plen >= 1 && name[0] == ':')
        {
            memmove(name, name + 1, (size_t)(plen - 1));
            plen--;
        }
    }
    v20Rts();
    if (plen == 0 && dev != 1)
    {
        s6A = 8;                                        // MISSING FILE NAME
        s6C = 1;
        return;
    }
    if (s6Ram[0x93] != 0)                               // VERIFY: it is.
    {
        v20Loaded(addr);
        return;
    }
    if (plen == 1 && name[0] == '$' && dev != 1)
    {
        v20Loaded(v20Directory(addr));
        return;
    }
    for (int round = 0; round < 2; round++)             // By its name; if none is, a tape's or a zip's next.
    {
        if (round == 1 && (disk || v20Next == 0))
            break;
        for (int i = (dev == 1 && plen == 0) || round == 1 ? v20Next : 0; v20Entry(i, &e); i++)
        {
            if ((e.type & 7) != 2 || (round == 0 && plen > 0 && !v20Match(name, plen, &e)))
                continue;
            int32_t end = v20LoadEntry(&e, sa != 0, addr);
            if (end < 0)
                break;
            v20Next = i + 1;
            v20Loaded(end);
            V20_LOG("LOAD \"%.*s\",%d,%d: to %04X", plen, name, dev, sa, (unsigned)end);
            return;
        }
    }
    V20_LOG("LOAD \"%.*s\",%d,%d: not found", plen, name, dev, sa);
    s6A = 4;                                            // FILE NOT FOUND
    s6C = 1;
}

static void v20Type(const char *s)                      // Into the KERNAL's keyboard buffer: 10 at most.
{
    int n = (int)strlen(s);
    if (n > 10)
        n = 10;
    memcpy(&s6Ram[0x277], s, (size_t)n);
    s6Ram[0xC6] = (uint8_t)n;
}

// Where the first program is from; -1: none. *end: where it goes to. *sys: what a BASIC one's first line SYSs, else 0.
static int32_t v20First(t_V20Entry *e, uint32_t *end, uint16_t *sys)
{
    const uint8_t *d = NULL;
    int32_t        from = -1;
    int            n = 0;

    *sys = 0;
    if (v20Kind == V20_TAP)
    {
        uint32_t at = 20;
        uint8_t  h[200];
        uint8_t *data = (uint8_t *)v20Spare;
        bool     ok;
        for (int k = 0; k < 6 && from < 0; k++)
        {
            n = tapBoth(&at, h, sizeof(h), 193, &ok);
            if (n < 0)
                return -1;
            if (n >= 193 && (h[0] == 1 || h[0] == 3))
            {
                *end = h[3] | (h[4] << 8);
                from = h[1] | (h[2] << 8);
            }
        }
        if (from < 0)
            return -1;
        n = tapBoth(&at, data, V20_SPARE, (uint16_t)(*end - (uint32_t)from) + 1, &ok);
        d = data;
    }
    for (int i = 0; from < 0 && v20Entry(i, e); i++)
    {
        if ((e->type & 7) != 2)
            continue;
        if (v20Kind == V20_D64)
        {
            int32_t at = d64At(v20FileSize, e->t, e->s);
            if (at < 0)
                return -1;
            e->addr = (uint16_t)(v20File[at + 2] | (v20File[at + 3] << 8));
            *end    = e->addr + (uint32_t)e->blocks * 254;
            d       = v20File + at + 4;
            n       = 252;
        }
        else
        {
            *end = e->addr + e->size;
            d    = e->data;
            n    = (int)e->size;
        }
        from = e->addr;
    }
    if (from >= 0 && n >= 12 && d[4] == 0x9E)           // SYS n
    {
        int i = 5;
        while (i < 8 && (d[i] == ' ' || d[i] == '('))
            i++;
        for (; i < 12 && d[i] >= '0' && d[i] <= '9'; i++)
            *sys = (uint16_t)(*sys * 10 + d[i] - '0');
    }
    return from;
}

// BASIC is ready: LOAD and RUN, as one would type it; or for what is no BASIC program, there, and SYS.
static void v20Boot(void)
{
    char       line[16];
    t_V20Entry e;
    uint32_t   end = 0;
    int32_t    from;
    uint16_t   sys;

    if (v20MemLate)
        v20Expand(v20Mem | MEM_ALL);
    if (v20Kind == V20_CART)
    {
        if (v20Sys != 0)
        {
            snprintf(line, sizeof(line), "SYS%u\r", v20Sys);
            v20Type(line);
        }
        return;
    }
    if (v20Kind == V20_NONE)
        return;
    v20Boots = 1;
    if (v20Kind == V20_TAP)
    {
        if (v20Sys != 0)
        {
            snprintf(v20Line2, sizeof(v20Line2), "LOAD\"\",1,1\rSYS%u\r", v20Sys);
            v20Pend = v20Line2;
        }
        else
            v20Type("LOAD\rRUN\r");
        return;
    }
    if ((from = v20First(&e, &end, &sys)) < 0)
        return;
    if (v20Sys == 0 && (from == 0x0401 || from == 0x1001 || from == 0x1201))
    {
        v20Type("LOAD\rRUN\r");
        return;
    }
    v20Boots = 0;
    int32_t to = v20LoadEntry(&e, true, 0);
    if (to < 0)
        return;
    v20Next = 1;
    end     = (uint32_t)to;
    s6Ram[0x90] = 0x40;
    s6Ram[0xBA] = v20Kind == V20_D64 ? 8 : 1;
    V20_LOG("at %04X-%04X, SYS %u", (unsigned)from, (unsigned)end, v20Sys);
    bool basic = (from & 0xFF) == 1 || ((from & 0xFF) == 0 && s6Ram[from] == 0 && s6Ram[from + 2] >= (from >> 8) && s6Ram[from + 2] <= (end >> 8));
    if (basic)                                          // A BASIC program from elsewhere: it is there.
    {
        uint16_t b = (uint16_t)(from | 1);
        s6Ram[b - 1] = 0;
        s6Ram[0x2B]  = (uint8_t)b;
        s6Ram[0x2C]  = (uint8_t)(b >> 8);
        for (int k = 0x2D; k <= 0x31; k += 2)
        {
            s6Ram[k]     = (uint8_t)end;
            s6Ram[k + 1] = (uint8_t)(end >> 8);
        }
    }
    if (v20Sys != 0 || !basic)
        snprintf(line, sizeof(line), "SYS%u\r", v20Sys != 0 ? v20Sys : (unsigned)from);
    else
        snprintf(line, sizeof(line), "RUN\r");
    v20Type(line);
}

// ---------------------------------------------------------------------------
// The disk drive, as the KERNAL's serial bus routines see it (OPEN, GET#, INPUT#, and games that call them): files
// and the directory to read, sectors (U1, with a "#" channel), the status. The disk is write protected. Programs for
// the drive's own processor (M-W, M-E: fast loaders) are not run.
// ---------------------------------------------------------------------------
enum { DRV_NONE = 0, DRV_FILE, DRV_MEM };
typedef struct
{
    uint8_t  kind, t, s, at, last;                      // DRV_FILE: the sector, the byte that is next, its last one.
    uint16_t pos, end;                                  // DRV_MEM: in v20DrvMem.
} t_DrvChan;
static t_DrvChan       drvCh[16];
static uint8_t         drvTalk, drvListen, drvSec, drvCmd[48], drvCmdLen;      // Device 8 talks, listens; to what.
static bool            drvOpening;
static char            drvSt[40];                       // Channel 15: what it says.
static uint8_t         drvStAt;

#define DRV_ROOM        0x2000                          // v20DrvMem: the directory, then the channels' 256 bytes.
static inline uint8_t *v20DrvMem(void) { return (uint8_t *)v20Spare; }

static void drvSay(int code, const char *text, int t, int s)
{
    snprintf(drvSt, sizeof(drvSt), "%02d,%s,%02d,%02d\r", code, text, t, s);
    drvStAt = 0;
}

static void drvReset(void)
{
    memset(drvCh, 0, sizeof(drvCh));
    drvTalk = drvListen = drvSec = drvCmdLen = 0;
    drvOpening = false;
    drvSay(73, "CBM DOS V2.6 1541", 0, 0);
}

static bool drvSector(t_DrvChan *c, int t, int s)
{
    int32_t at = d64At(v20FileSize, t, s);
    c->kind = DRV_NONE;
    if (at < 0)
        return false;
    c->kind = DRV_FILE;
    c->t    = (uint8_t)t;
    c->s    = (uint8_t)s;
    c->at   = 2;
    c->last = v20File[at] == 0 ? v20File[at + 1] : 255;
    return true;
}

// A byte of channel ch; *eoi: its last one. False: there is none.
static bool drvRead(int ch, uint8_t *v, bool *eoi)
{
    t_DrvChan *c = &drvCh[ch];
    *eoi = false;
    if (ch == 15)
    {
        *v = (uint8_t)drvSt[drvStAt++];
        if (drvSt[drvStAt] == 0)
        {
            *eoi = true;
            drvSay(0, " OK", 0, 0);
        }
        return true;
    }
    if (c->kind == DRV_MEM)
    {
        *v   = v20DrvMem()[c->pos++];
        *eoi = c->pos >= c->end;
        if (*eoi && c->end > DRV_ROOM)                  // A sector's: round again.
            c->pos = (uint16_t)(c->end - 256);
        else if (*eoi)
            c->kind = DRV_NONE;
        return true;
    }
    if (c->kind != DRV_FILE)
        return false;
    const uint8_t *sec = v20File + d64At(v20FileSize, c->t, c->s);
    *v = sec[c->at];
    if (c->at++ >= c->last)
    {
        if (sec[0] == 0 || !drvSector(c, sec[0], sec[1]))
        {
            c->kind = DRV_NONE;
            *eoi    = true;
        }
    }
    return true;
}

// The next number of a command, -1: none.
static int drvNum(int *i)
{
    int n = -1;
    while (*i < drvCmdLen && (drvCmd[*i] < '0' || drvCmd[*i] > '9'))
        (*i)++;
    while (*i < drvCmdLen && drvCmd[*i] >= '0' && drvCmd[*i] <= '9')
        n = (n < 0 ? 0 : n * 10) + drvCmd[(*i)++] - '0';
    return n;
}

// What was sent to channel 15.
static void drvCommand(void)
{
    uint8_t a, b;
    int     i = 2;

    if (drvCmdLen > 0 && drvCmd[drvCmdLen - 1] == '\r' && memcmp(drvCmd, "M-", 2) != 0)
        drvCmdLen--;
    if (drvCmdLen == 0)
        return;
    a = drvCmd[0];
    b = drvCmdLen > 1 ? drvCmd[1] : 0;
    bool read = (a == 'U' && (b == '1' || b == 'A')) || (drvCmdLen > 2 && memcmp(drvCmd, "B-R", 3) == 0);
    if (read)
    {
        int ch = drvNum(&i), drive = drvNum(&i), t = drvNum(&i), s = drvNum(&i);
        (void)drive;
        int32_t at = t < 0 || s < 0 ? -1 : d64At(v20FileSize, t, s);
        if (ch < 0 || ch > 14 || drvCh[ch].kind != DRV_MEM || drvCh[ch].end <= DRV_ROOM)
            drvSay(70, "NO CHANNEL", 0, 0);
        else if (at < 0)
            drvSay(66, "ILLEGAL TRACK OR SECTOR", t < 0 ? 0 : t, s < 0 ? 0 : s);
        else
        {
            drvCh[ch].pos = (uint16_t)(drvCh[ch].end - 256);
            memcpy(v20DrvMem() + drvCh[ch].pos, v20File + at, 256);
            drvSay(0, " OK", 0, 0);
        }
    }
    else if (drvCmdLen > 2 && memcmp(drvCmd, "B-P", 3) == 0)
    {
        i = 3;
        int ch = drvNum(&i), to = drvNum(&i);
        if (ch >= 0 && ch < 15 && to >= 0 && drvCh[ch].kind == DRV_MEM && drvCh[ch].end > DRV_ROOM)
            drvCh[ch].pos = (uint16_t)(drvCh[ch].end - 256 + (to & 255));
        drvSay(0, " OK", 0, 0);
    }
    else if (a == 'U' && (b == 'I' || b == 'J' || b == '9' || b == ':'))
        drvSay(73, "CBM DOS V2.6 1541", 0, 0);
    else if (a == 'I' || a == 'V' || (a == 'M' && b == '-'))
        drvSay(0, " OK", 0, 0);
    else if (a == 'U' || a == 'B' || a == 'S' || a == 'R' || a == 'N' || a == 'C')
        drvSay(26, "WRITE PROTECT ON", 18, 0);
    else
        drvSay(31, "SYNTAX ERROR", 0, 0);
}

// OPEN: the name that was sent, to the channel it was sent to.
static void drvOpen(void)
{
    uint8_t    ch = drvSec & 15, *name = drvCmd;
    int        n = drvCmdLen, len;
    t_DrvChan *c = &drvCh[ch];
    t_V20Entry e;

    if (ch == 15)
    {
        drvCommand();
        return;
    }
    c->kind = DRV_NONE;
    if (n == 0)
        return;
    if (name[0] == '#')
    {
        c->kind = DRV_MEM;
        c->pos  = (uint16_t)(DRV_ROOM + ch * 256);
        c->end  = (uint16_t)(c->pos + 256);
        memset(v20DrvMem() + c->pos, 0, 256);
        drvSay(0, " OK", 0, 0);
        return;
    }
    if (name[0] == '$' && ch == 0)
    {
        uint8_t *o = v20DrvMem();
        o[0]    = 0x01;
        o[1]    = 0x10;
        c->kind = DRV_MEM;
        c->pos  = 0;
        c->end  = (uint16_t)(v20DirTo(o + 2, 0x1001, DRV_ROOM - 64) - 0x1001 + 2);
        drvSay(0, " OK", 0, 0);
        return;
    }
    bool writes = ch == 1 || name[0] == '@';
    for (int i = 0; i < n && i < 3; i++)                // 0:NAME
    {
        if (name[i] == ':')
        {
            name += i + 1;
            n    -= i + 1;
            break;
        }
    }
    for (len = 0; len < n && name[len] != ','; len++)
        ;
    for (int i = len; i + 1 < n; i++)                   // ,S,W
        if (name[i] == ',' && (name[i + 1] == 'W' || name[i + 1] == 'A'))
            writes = true;
    if (writes)
    {
        drvSay(26, "WRITE PROTECT ON", 18, 0);
        return;
    }
    for (int i = 0; len > 0 && v20Entry(i, &e); i++)
    {
        if ((e.type & 7) == 0 || !v20Match(name, len, &e))
            continue;
        if (drvSector(c, e.t, e.s))
        {
            V20_LOG("OPEN \"%.*s\",%d: %d blocks\n", len, name, ch, e.blocks);
            drvSay(0, " OK", 0, 0);
            return;
        }
        break;
    }
    V20_LOG("OPEN \"%.*s\",%d: not found\n", len, name, ch);
    drvSay(62, "FILE NOT FOUND", 0, 0);
}

// The KERNAL's serial bus routines: where its jump table says they are (v20Traps).
enum { BUS_TALK = 0, BUS_LISTEN, BUS_SECOND, BUS_TKSA, BUS_CIOUT, BUS_UNTLK, BUS_UNLSN, BUS_ACPTR, BUS_N };
static const uint16_t v20BusVec[BUS_N] = { 0xFFB4, 0xFFB1, 0xFF93, 0xFF96, 0xFFA8, 0xFFAB, 0xFFAE, 0xFFA5 };
static uint16_t       v20BusAt[BUS_N];
static bool           v20Bus;

// The routine at at, done. False: it is none of them.
static bool v20Serial(uint16_t at)
{
    uint8_t v = 0;
    bool    eoi;
    int     what = 0;

    while (what < BUS_N && v20BusAt[what] != at)
        what++;
    switch (what)
    {
        case BUS_TALK:
        case BUS_LISTEN:
            drvTalk = drvListen = 0;
            if ((s6A & 31) != 8)
                s6Ram[0x90] |= 0x80;                    // DEVICE NOT PRESENT
            else if (what == BUS_TALK)
                drvTalk = 1;
            else
                drvListen = 1;
            drvSec     = 0x60;
            drvOpening = false;
            drvCmdLen  = 0;
            break;
        case BUS_SECOND:
            drvSec     = s6A;
            drvOpening = (s6A & 0xF0) == 0xF0;
            drvCmdLen  = 0;
            if (drvListen && (s6A & 0xF0) == 0xE0)      // CLOSE
            {
                if ((s6A & 15) == 15)
                    memset(drvCh, 0, sizeof(drvCh));
                else
                    drvCh[s6A & 15].kind = DRV_NONE;
            }
            break;
        case BUS_TKSA:
            drvSec = s6A;
            break;
        case BUS_CIOUT:
            if (!drvListen)
                s6Ram[0x90] |= 0x80;
            else if ((drvOpening || (drvSec & 15) == 15) && drvCmdLen < sizeof(drvCmd))
                drvCmd[drvCmdLen++] = s6A;
            break;
        case BUS_UNLSN:
            if (drvListen && drvOpening)
                drvOpen();
            else if (drvListen && (drvSec & 0xFF) == 0x6F)
                drvCommand();
            drvListen  = 0;
            drvOpening = false;
            drvCmdLen  = 0;
            break;
        case BUS_UNTLK:
            drvTalk = 0;
            break;
        case BUS_ACPTR:
            if (!drvTalk || !drvRead(drvSec & 15, &v, &eoi))
                s6Ram[0x90] |= 0x42;                    // Nothing came.
            else if (eoi)
                s6Ram[0x90] |= 0x40;
            s6A = v;
            S6NZ(v);
            break;
        default:
            return false;
    }
    s6C = 0;
    s6I = 0;
    v20Rts();
    return true;
}


static void V20_HOT v20Jam(uint8_t op)
{
    uint16_t at = (uint16_t)(s6PC - 1);
    if (op == 0x02 && at == v20LoadAt && at != 0)
    {
        v20Load(at);
        return;
    }
    if (op == 0x02 && at == v20TapeAt && at != 0)
    {
        v20Tape(at);
        return;
    }
    if (op == 0x02 && at == v20WaitAt && at != 0)       // LDA $C6: the keyboard's buffer is looked at.
    {
        if (!v20Booted)
        {
            v20Booted = true;
            v20Boot();
        }
        if (v20Pend != NULL && s6Ram[0xC6] == 0)        // A line, 10 characters at most at once.
        {
            int n = 0;
            while (n < 10 && *v20Pend != '\0')
            {
                s6Ram[0x277 + n++] = (uint8_t)*v20Pend;
                if (*v20Pend++ == '\r')
                    break;
            }
            s6Ram[0xC6] = (uint8_t)n;
            if (*v20Pend == '\0')
                v20Pend = NULL;
        }
        s6A = s6Ram[0xC6];
        S6NZ(s6A);
        s6PC = (uint16_t)(at + 2);
        return;
    }
    if (op == 0x02 && v20Bus && at >= 0xE000 && v20Serial(at))
        return;
    s6PC = at;                                          // A real JAM: it stops.
}

// Where in the KERNAL its LOAD starts (STA $93: what $0330 is set to), and the screen editor waits for a key.
static void v20Traps(void)
{
    static const uint8_t wait[7] = { 0xA5, 0xC6, 0x85, 0xCC, 0x8D, 0x92, 0x02 };
    static const uint8_t load[6] = { 0x85, 0x93, 0xA9, 0x00, 0x85, 0x90 };

    static const uint8_t tape[7] = { 0xB0, 0x1F, 0x78, 0xA9, 0x00, 0x85, 0xAA };    // After its JSR.

    v20LoadAt = v20WaitAt = v20TapeAt = 0;
    for (int a = 0xE000; a <= 0xFF00; a++)
    {
        if (v20LoadAt == 0 && memcmp(&s6Ram[a], load, 6) == 0)
            v20LoadAt = (uint16_t)a;
        if (v20WaitAt == 0 && memcmp(&s6Ram[a], wait, 7) == 0)
            v20WaitAt = (uint16_t)a;
        if (v20TapeAt == 0 && a >= 0xE003 && memcmp(&s6Ram[a], tape, 7) == 0 && s6Ram[a - 3] == 0x20)
            v20TapeAt = (uint16_t)(a - 3);
    }
    if (v20LoadAt != 0)
        s6Ram[v20LoadAt] = 0x02;
    if (v20WaitAt != 0)
        s6Ram[v20WaitAt] = 0x02;
    if (v20TapeAt != 0)
        s6Ram[v20TapeAt] = 0x02;
    drvReset();
    v20Bus = v20Kind == V20_D64;
    for (int i = 0; i < BUS_N && v20Bus; i++)
    {
        const uint8_t *v = &s6Ram[v20BusVec[i]];
        v20BusAt[i] = (uint16_t)(v[1] | (v[2] << 8));
        if (v[0] != 0x4C || v20BusAt[i] < 0xE000)
            v20Bus = false;
    }
    for (int i = 0; i < BUS_N && v20Bus; i++)
        s6Ram[v20BusAt[i]] = 0x02;
}

// ---------------------------------------------------------------------------
// The keyboard: what the NABU sends, as keys of the VIC-20's
// ---------------------------------------------------------------------------
#define KC_DEL          0x80
#define KC_CRT          0x81
#define KC_F7           0x82
#define KC_F1           0x83
#define KC_F3           0x84
#define KC_F5           0x85
#define KC_CDN          0x86
#define KC_LSH          0x87
#define KC_HOME         0x88
#define KC_RSH          0x89
#define KC_CTRL         0x8A
#define KC_CBM          0x8B
#define KC_STOP         0x8C
#define KC_POUND        0x8D
#define KC_UPAR         0x8E
#define KC_LFAR         0x8F
#define K_NONE          0xFF

static const uint8_t v20Matrix[64] = {                  // Column (port B) by row (port A).
    '1', '3', '5', '7', '9', '+', KC_POUND, KC_DEL,
    KC_LFAR, 'W', 'R', 'Y', 'I', 'P', '*', '\r',
    KC_CTRL, 'A', 'D', 'G', 'J', 'L', ';', KC_CRT,
    KC_STOP, KC_LSH, 'X', 'V', 'N', ',', '/', KC_CDN,
    ' ', 'Z', 'C', 'B', 'M', '.', KC_RSH, KC_F1,
    KC_CBM, 'S', 'F', 'H', 'K', ':', '=', KC_F3,
    'Q', 'E', 'T', 'U', 'O', '@', KC_UPAR, KC_F5,
    '2', '4', '6', '8', '0', '-', KC_HOME, KC_F7
};

static uint8_t v20KeyOf(uint8_t c)
{
    for (int i = 0; i < 64; i++)
        if (v20Matrix[i] == c)
            return (uint8_t)i;
    return K_NONE;
}

static bool v20KeyFor(uint8_t b, uint8_t *key, uint8_t *mod)
{
    static const char shifted[] = "!\"#$%&'()<>?[]";
    static const char shiftOf[] = "123456789,./:;";
    const char       *p;

    *mod = K_NONE;
    if (b >= 'a' && b <= 'z')
        b = (uint8_t)(b - 32);
    if (b == '\r' || b == '\n')             *key = v20KeyOf('\r');
    else if (b == 0x08 || b == 0x7F)        *key = v20KeyOf(KC_DEL);
    else if (b == 0x1B)                     *key = v20KeyOf(KC_STOP);
    else if (b == '\\')                     *key = v20KeyOf(KC_POUND);
    else if (b == '^')                      *key = v20KeyOf(KC_UPAR);
    else if (b == '_')                      *key = v20KeyOf(KC_LFAR);
    else if (b >= 1 && b <= 26 && b != 9)   { *key = v20KeyOf((uint8_t)('A' + b - 1)); *mod = v20KeyOf(KC_CTRL); }
    else if (b < 0x20 || b >= 0x7F)         return false;
    else if ((p = strchr(shifted, b)) != NULL) { *key = v20KeyOf((uint8_t)shiftOf[p - shifted]); *mod = v20KeyOf(KC_LSH); }
    else                                    *key = v20KeyOf(b);
    return *key != K_NONE;
}

static void v20Tap(uint8_t key, uint8_t mod)
{
    kTap[0]   = key;
    kTap[1]   = mod;
    kTapPhase = 1;
    kTapAge   = 0;
}

static void v20FKey(int n)                              // 1-8
{
    static const uint8_t fkey[4] = { KC_F1, KC_F3, KC_F5, KC_F7 };
    v20Tap(v20KeyOf(fkey[(n - 1) / 2]), (n & 1) ? K_NONE : v20KeyOf(KC_LSH));
}

// Right left up down >>> <<< NO YES.
static const uint8_t v20Special[8][2] = {
    { KC_CRT, 0 }, { KC_CRT, KC_LSH }, { KC_CDN, KC_LSH }, { KC_CDN, 0 }, { KC_F1, 0 }, { KC_F7, 0 }, { KC_STOP, 0 }, { '\r', 0 }
};

static void v20Frame(t_Z80CPU *cpu)
{
    if (kTapPhase != 0)
    {
        kTapAge++;
        if (kTapPhase == 1 && kTapAge >= 4)
        {
            kTapPhase = 2;                              // Up, so that the same key can come again.
            kTapAge   = 0;
        }
        else if (kTapPhase == 2 && kTapAge >= 2)
            kTapPhase = 0;
    }
    if (v20Restore > 0 && --v20Restore == 0)
        viaEdge(&via[0], true);
    while (kTapPhase == 0)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
        {
            kHeld[b - 0xE0][0] = v20KeyOf(v20Special[b - 0xE0][0]);
            kHeld[b - 0xE0][1] = v20Special[b - 0xE0][1] ? v20KeyOf(v20Special[b - 0xE0][1]) : K_NONE;
            kHeldOn |= (uint8_t)(1 << (b - 0xE0));
        }
        else if (b >= 0xF0 && b < 0xF8)
            kHeldOn &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xE8)
            kSym = true;
        else if (b == 0xE9)                             // PAUSE: RESTORE
        {
            if (v20Restore == 0)
                viaEdge(&via[0], false);
            v20Restore = 3;
        }
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && kSym)
        {
            kSym = false;
            if (b >= '1' && b <= '8')
                v20FKey(b - '0');
            else if (b == '9')
            {
                v20Wide = !v20Wide;
                vicWindow(true);
            }
            else if (b == '0')
                v20Paddles = !v20Paddles;
        }
        else if (b < 0x80)
        {
            uint8_t key, mod;
            if (v20KeyFor((uint8_t)b, &key, &mod))
                v20Tap(key, mod);
        }
    }
    memset(v20Keys, 0, sizeof(v20Keys));
    for (int i = 0; i < 8; i++)
    {
        if (!(kHeldOn & (1 << i)))
            continue;
        for (int k = 0; k < 2; k++)
            if (kHeld[i][k] != K_NONE)
                v20Keys[kHeld[i][k] >> 3] |= (uint8_t)(1 << (kHeld[i][k] & 7));
    }
    if (kTapPhase == 1)
        for (int k = 0; k < 2; k++)
            if (kTap[k] != K_NONE)
                v20Keys[kTap[k] >> 3] |= (uint8_t)(1 << (kTap[k] & 7));
    uint8_t p0 = NabuConsole_NesPad(0), p1 = NabuConsole_NesPad(1), pad = p0 | p1;
    v20Joy = (uint8_t)(((pad & 0x10) ? 1 : 0) | ((pad & 0x20) ? 2 : 0) | ((pad & 0x40) ? 4 : 0) | ((pad & 0x80) ? 8 : 0) | ((pad & 3) ? 16 : 0));
    if (v20Paddles)                                     // Two of them: each a joystick, its button what a joystick's left or right is.
    {
        v20Joy = (uint8_t)(((p0 & 3) ? 4 : 0) | ((p1 & 3) ? 8 : 0));
        for (int i = 0; i < 2; i++)
        {
            uint8_t p = i ? p1 : p0;
            int     v = v20Pot[i] + ((p & 0x40) ? 4 : 0) - ((p & 0x80) ? 4 : 0);
            v20Pot[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    }
    v20Irqs();
}

// ---------------------------------------------------------------------------
// The line
// ---------------------------------------------------------------------------
// The CPU, till the line's cycle until; the VIAs' timers and the tape interrupt in time.
static void V20_HOT v20Run(int32_t until)
{
    while (s6Cyc < until)
    {
        int32_t stop = until;
        bool    runs = tapPlay && v20Kind == V20_TAP && v20Motor() && tapAt < v20FileSize;
        if (runs && !tapRuns)
        {
            tapDue  = s6Cyc + 2000;
            tapHalf = 0;
        }
        tapRuns = runs;
        if (runs && tapDue < stop)
            stop = tapDue;
        for (int i = 0; i < 2; i++)
        {
            int32_t n = viaDue(&via[i]);
            if (n >= 0 && via[i].at + n < stop)
                stop = via[i].at + n;
        }
        if (stop <= s6Cyc)
            stop = s6Cyc + 1;
        s6Run(stop);
        while (tapRuns && s6Cyc >= tapDue)
        {
            if (tapHalf != 0)                           // Its middle: up.
            {
                viaEdge(&via[1], true);
                tapDue += tapHalf;
                tapHalf = 0;
            }
            else
            {
                uint32_t p = tapPulse(&tapAt);
                viaEdge(&via[1], false);
                if (p == 0)
                    break;
                if (p > 100000)
                    p = 100000;
                tapHalf = (uint16_t)(p - p / 2 > 0xFFFF ? 0xFFFF : p - p / 2);
                tapDue += (int32_t)(p / 2);
            }
        }
        viaSync();
    }
}

static void V20_HOT v20Line(void)
{
    if (++vicLine >= v20Lines)
    {
        for (int y = vicLine - winY; y < PIC_LINES; y++)    // The frame is shorter than the picture: its border.
            if (y >= 0)
                memset(v20Pic[y], vic[15] & 7, 256);
        vicLine = 0;
        for (int y = 0; y < -winY && y < PIC_LINES; y++)
            memset(v20Pic[y], vic[15] & 7, 256);
        v20Ready = true;
        vicWindow(false);
    }
    vicStart();
    v20Run(v20LineCyc);
    vicEnd();
    viaSync();
    s6Cyc    -= v20LineCyc;
    via[0].at -= v20LineCyc;
    via[1].at -= v20LineCyc;
    tapDue    -= v20LineCyc;
}

#ifndef V20_BARE
void V20_HOT NabuV20_Line(t_Z80CPU *cpu)
{
    if (!v20On || !picStep(cpu))
        return;
    PIC_LINE(cpu);
#ifndef NABU_HOST
    uint64_t t0 = time_us_64();
#endif
    v20Line();
    if (v20Ready)                                       // A frame is whole: it is what is shown next (at line 240).
    {
        memcpy(picBuf, v20Pic, sizeof(picBuf));
        picBorder = vic[15] & 7;
        v20Ready  = false;
    }
    for (int k = 0; k < 11 && tapRuns; k++)             // A tape's pulses: as fast as it can.
    {
#ifndef NABU_HOST
        if (time_us_64() - t0 > 50)
            break;
#endif
        v20Line();
    }
    if (picY == 232)
        v20Sound(cpu);
    if (picY == 240)
    {
        bool due = PIC_DUE();
        v20Frames++;
        if (due)
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_V20Frame();
#endif
    }
    if (picY == 0)
        v20Frame(cpu);
}

#ifndef NABU_HOST
void V20_HOT NabuV20_Run(t_Z80CPU *cpu)
{
    NabuV20_Line(cpu);
    picPace();
}
#endif
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
static void v20Ram(int from, int to)
{
    for (int p = from; p < to; p++)
        v20Wr[p] = 1;
}

static void v20Expand(uint8_t mem)                      // RAM where there is none yet, nor a cartridge.
{
    static const struct { uint8_t bit, from, to; } b[5] = {
        { MEM_3K, 0x04, 0x10 }, { MEM_1, 0x20, 0x40 }, { MEM_2, 0x40, 0x60 }, { MEM_3, 0x60, 0x80 }, { MEM_5, 0xA0, 0xC0 } };
    for (int i = 0; i < 5; i++)
        if ((mem & b[i].bit) && !(v20CartAt & b[i].bit) && !v20Wr[b[i].from])
        {
            v20Ram(b[i].from, b[i].to);
            memset(&s6Ram[b[i].from << 8], 0, (size_t)(b[i].to - b[i].from) << 8);
        }
    v20Mem = mem;
}

static void v20RomAt(uint32_t at, const uint8_t *d, uint32_t n)
{
    if (n > 0x2000)
        n = 0x2000;
    if (at < 0x2000 || at + n > 0xC000 || (at >= 0x8000 && at < 0xA000))
        return;
    memcpy(&s6Ram[at], d, n);
    if (n == 0x1000 && (at & 0x1FFF) == 0)              // 4K: seen twice.
        memcpy(&s6Ram[at + 0x1000], d, n);
    v20CartAt |= at >= 0xA000 ? MEM_5 : at >= 0x6000 ? MEM_3 : at >= 0x4000 ? MEM_2 : MEM_1;
}

// The address in a name: "[A000]"; 0: none.
static uint16_t v20TagAt(const t_V20Part *p)
{
    static const struct { const char *tag; uint16_t at; } t[] = {
        { "[6000]", 0x6000 }, { "[2000]", 0x2000 }, { "[4000]", 0x4000 }, { "[A000]", 0xA000 }, { "[B000]", 0xB000 }, { "[7000]", 0x7000 }, { "[3000]", 0x3000 } };
    static const struct { const char *ext; uint16_t at; } x[] = {
        { ".60", 0x6000 }, { ".20", 0x2000 }, { ".40", 0x4000 }, { ".A0", 0xA000 }, { ".B0", 0xB000 }, { ".70", 0x7000 } };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (v20Find(p->name, p->len, t[i].tag) >= 0)
            return t[i].at;
    for (unsigned i = 0; i < sizeof(x) / sizeof(x[0]); i++)
        if (v20Ends(p, x[i].ext))
            return x[i].at;
    return 0;
}

// A cartridge's part where it belongs: by its own load address, by its autostart ("A0CBM": A000), by its name.
static void v20Cart(const t_V20Part *p)
{
    const uint8_t *d = p->d;
    uint32_t       n = p->n;
    uint16_t       head = (uint16_t)(d[0] | (d[1] << 8)), tag = v20TagAt(p), at;

    if (v20Sig(d, n, 0))                                // 8K at A000; what follows: 6000, 2000, 4000.
    {
        static const uint16_t rest[4] = { 0xA000, 0x6000, 0x2000, 0x4000 };
        for (int i = 0; i < 4 && n > (uint32_t)i * 0x2000; i++)
            v20RomAt(rest[i], d + i * 0x2000, n - (uint32_t)i * 0x2000);
        at = 0xA000;
    }
    else if (v20Sig(d, n, 2))
    {
        v20RomAt(0xA000, d + 2, n - 2);
        at = 0xA000;
    }
    else
    {
        bool two = (n & 0xFF) == 2 || (n & 0xFF) == 3 || ((head & 0xFF) == 0 && head >= 0x2000 && head < 0xC000 && (n & 0xFF) != 0);
        if (two)
        {
            d += 2;
            n -= 2;
        }
        at = tag != 0 ? tag : two ? head : 0xA000;
        if (two && head > at && head < at + 0x2000 && (head & 0xFFF) == 0)
            at = head;                                  // The upper half of the block that the name says.
        if (n > 0x2000 && at < 0x8000 && (v20Sig(d, n, 0x2000) || at == 0x6000))
        {
            v20RomAt(at, d, 0x2000);
            v20RomAt(0xA000, d + 0x2000, n - 0x2000);
        }
        else
            for (uint32_t i = 0; i < n && at + i < 0x8000 + (at >= 0xA000 ? 0x4000 : 0); i += 0x2000)
                v20RomAt(at + i, d + i, n - i);
    }
    V20_LOG("cartridge: %.*s, %u bytes at %04X", p->len, p->name, (unsigned)p->n, at);
}

// What its name and its first program say: the memory, NTSC or PAL, paddles, SYS.
static void v20Config(void)
{
    const t_V20Part *p = &v20Part[v20Side];
    const char      *n = p->name;
    int              len = v20Parts > 0 ? p->len : 0, at;
    uint8_t          mem = 0;
    bool             said = true, us = v20Kind == V20_CART || v20Kind == V20_NONE;

    v20Sys = 0;
    v20MemLate = false;
    if ((at = v20Find(n, len, "[sys")) >= 0)
    {
        while (at < len && n[at] == ' ')
            at++;
        for (; at < len && n[at] >= '0' && n[at] <= '9'; at++)
            v20Sys = (uint16_t)(v20Sys * 10 + n[at] - '0');
    }
    if (v20Find(n, len, "ntsc") >= 0)
        us = true;
    else if (v20Find(n, len, "(pal)") >= 0)
        us = false;
    v20Pal = v20TvSet >= 0 ? v20TvSet != 0 : !us;
    if (v20Find(n, len, "[3k") >= 0)        mem = MEM_3K;
    else if (v20Find(n, len, "[8k") >= 0 && v20Kind == V20_CART) mem = MEM_1;
    else if (v20Find(n, len, "[8k") >= 0)   mem = MEM_1;
    else if (v20Find(n, len, "[16k") >= 0)  mem = MEM_1 | MEM_2;    // (Some want no more.)
    else if (v20Find(n, len, "[24k") >= 0 || v20Find(n, len, "[32k") >= 0) mem = MEM_ALL;
    else if ((at = v20Find(n, len, "block ")) >= 0)
    {
        for (; at < len && ((n[at] >= '1' && n[at] <= '5') || n[at] == ','); at++)
            mem |= n[at] == '1' ? MEM_1 : n[at] == '2' ? MEM_2 : n[at] == '3' ? MEM_3 : n[at] == '5' ? MEM_5 : 0;
    }
    else
        said = false;
    if (v20Kind > V20_CART)
    {
        t_V20Entry e;
        uint32_t   end = 0;
        uint16_t   sys = 0;
        int32_t    from = v20First(&e, &end, &sys);
        if (from >= 0)
        {
            if (!said || (from == 0x1201 && !(mem & MEM_1)))
                mem = from == 0x0401 ? MEM_3K : from == 0x1201 || (from >= 0x2000 && from < 0x8000) ? MEM_ALL : from >= 0xA000 && from < 0xC000 ? MEM_5 : 0;
            if (from == 0x0401 && said && !(mem & MEM_1))
                mem |= MEM_3K;
            if (sys > 0x1000 && sys < 0x1080 && (from & 0xFF) == 1)     // What it calls is right after it: BASIC is at 1001.
                mem = 0;
            else if (sys > 0x1200 && sys < 0x1280 && !(mem & MEM_1) && (from & 0xFF) == 1)
                mem = MEM_ALL;
            if ((mem & MEM_1) && from == 0x1201 && end > 0x4000)        // More than that is in it.
                mem = end > 0x6000 ? MEM_ALL : mem | MEM_2;
            if ((from == 0x1001 || from == 0x1000) && end > 0x2000 && !(mem & MEM_1))
                v20MemLate = true;                      // The screen stays where it is: more RAM once BASIC has begun.
        }
        V20_LOG("first program %04X-%04X", from < 0 ? 0 : (unsigned)from, (unsigned)end);
    }
    v20Mem = mem;
    if (v20MemSet >= 0)
    {
        static const uint8_t is[6] = { 0, MEM_3K, MEM_1, MEM_1 | MEM_2, MEM_1 | MEM_2 | MEM_3, MEM_ALL | MEM_5 };
        v20Mem     = is[v20MemSet];
        v20MemLate = false;
    }
    v20Paddles = v20Find(n, len, "[paddles]") >= 0;
}

// The machine as it is turned on.
static void v20Power(void)
{
    uint8_t mem;
    int     has = v20Rom[V20_FLAGS_AT];

    if (v20Parts > 0 && v20Kind > V20_CART)
    {
        v20File     = v20Part[v20Side].d;
        v20FileSize = v20Part[v20Side].n;
    }
    v20Config();
    mem = v20Mem;
    v20Lines   = v20Pal ? 312 : 261;
    v20LineCyc = v20Pal ? 71 : 65;
    memset(v20Wr, 0, sizeof(v20Wr));
    memset(s6Ram, 0, 0x8000);
    memset(s6Ram + 0x9000, 0xFF, 0x3000);
    for (int a = 0x0400; a < 0x8000; a += 0x100)        // Where there is nothing.
        if (a < 0x1000 || a >= 0x2000)
            memset(&s6Ram[a], 0xFF, 0x100);
    memcpy(s6Ram + 0x8000, v20Rom + V20_CHARS_AT, 0x1000);
    memcpy(s6Ram + 0xC000, v20Rom + V20_BASIC_AT, 0x2000);
    memcpy(s6Ram + 0xE000, v20Rom + V20_KERNAL_AT + (((v20Pal && (has & 2)) || !(has & 1)) ? 0x2000 : 0), 0x2000);
    memset(s6Ram + 0x9400, 0xF0, 0x400);                // (Romik's games look at the first.)
    memcpy(s6Ram + 0x0314, s6Ram + 0xFD6D, 32);         // The KERNAL's vectors: some cartridges use them as they are.
    v20Ram(0x00, 0x04);
    v20Ram(0x10, 0x20);
    v20CartAt = 0;
    if (v20Kind == V20_CART)
        for (int i = 0; i < v20Parts; i++)
            if (v20Part[i].kind == V20_CART)
                v20Cart(&v20Part[i]);
    v20Expand(mem);
    v20Booted = false;
    v20Boots  = 0;
    v20Pend   = NULL;
    v20Next   = 0;
    v20Traps();

    memset(vic, 0, sizeof(vic));
    vicLine = 0;
    vicMem  = 0;
    vicArea = vicRow = vicY = 0;
    vicCyc  = 0;
    winX = v20Pal ? 8 : -20;
    winY = v20Pal ? 52 : 26;
    winW = 0;
    winStill = 0;
    memset(winWas, 0, sizeof(winWas));
    memset(via, 0, sizeof(via));
    for (int i = 0; i < 2; i++)
    {
        via[i].t1 = via[i].t2 = 0xFFFF;
        via[i].l1 = 0xFFFF;
    }
    tapAt   = 20;
    tapPlay = tapRuns = false;
    tapDue  = 0;
    tapHalf = 0;
    memset(v20Keys, 0, sizeof(v20Keys));
    v20Joy = 0;
    v20Pot[0] = v20Pot[1] = 128;
    kTapPhase = kHeldOn = 0;
    kSym = false;
    v20Restore = 0;
    s6Cyc = 0;
    s6Irq = s6Nmi = s6NmiLine = s6Reset = false;
    s6ResetCpu();
    V20_LOG("%s, memory %02X%s, cartridge at %02X, SYS %u%s", v20Pal ? "PAL" : "NTSC", v20Mem, v20MemLate ? " (more later)" : "", v20CartAt, v20Sys,
            v20Paddles ? ", paddles" : "");
}

static __attribute__((unused)) void v20Insert(int side)  // Another tape (from its beginning) or disk.
{
    v20Side     = side;
    v20File     = v20Part[side].d;
    v20FileSize = v20Part[side].n;
    v20Next     = 0;
    tapAt       = 20;
    tapHalf     = 0;
    drvReset();
}

static void v20Add(const uint8_t *d, uint32_t n, const char *name, int len)
{
    for (int i = len - 1; i >= 0; i--)                  // Without its folders.
        if (name[i] == '/' || name[i] == '\\')
        {
            name += i + 1;
            len  -= i + 1;
            break;
        }
    if (v20Parts >= V20_PARTS || n < 3)
        return;
    t_V20Part *p = &v20Part[v20Parts];
    if (len > 255)
        len = 255;
    p->d    = d;
    p->n    = n;
    p->name = name;
    p->len  = (uint8_t)len;
    p->kind = (uint8_t)v20KindOf(p);
    if (p->kind != V20_NONE)
        v20Parts++;
}

// The file, or what is in it if it is a zip (unpacked after it, in room bytes from file on). NULL, or why not.
static const char *v20Open(uint8_t *file, uint32_t size, uint32_t room, const char *name)
{
    v20Parts = v20Side = 0;
    v20Kind  = V20_NONE;
    if (size == 0)
        return NULL;
    if (size > 30 && zip32(file) == 0x04034B50)
    {
        int            files = 0;
        uint32_t       at = (size + 0x1000) & ~3u;
        const uint8_t *dir = zipDir(file, size, &files);
        for (int i = 0; dir != NULL && i < files && dir + 46 <= file + size && zip32(dir) == 0x02014B50; i++)
        {
            uint32_t n = zip32(dir + 24), pk = zip32(dir + 20), from = zip32(dir + 42);
            int      len = dir[28] | (dir[29] << 8), how = dir[10] | (dir[11] << 8);
            if (n >= 3 && dir + 46 + len <= file + size && from + 30 <= size)
            {
                from += 30u + (file[from + 26] | (file[from + 27] << 8)) + (file[from + 28] | (file[from + 29] << 8));
                if (n > room || at > room - n)
                {
                    if (v20Parts == 0)
                        return "Too big for the memory:";
                    break;                              // Eight tapes in one: the first ones.
                }
                if (from <= size && pk <= size - from)
                {
                    if (how == 0 && pk == n)
                        v20Add(file + from, n, (const char *)dir + 46, len);
                    else if (how == 8 && zipInflate(file + from, pk, file + at, n))
                    {
                        v20Add(file + at, n, (const char *)dir + 46, len);
                        at += (n + 0x43) & ~3u;
                    }
                }
            }
            dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
        }
    }
    else
        v20Add(file, size, name, (int)strlen(name));
    if (v20Parts == 0)
        return "Not a VIC-20 cartridge, program, tape or disk:";
    // What it is: a cartridge if one is; else its first tape or disk; else programs. The others are left out.
    for (int k = 0; k < 5 && v20Kind == V20_NONE; k++)
    {
        static const uint8_t by[5] = { V20_CART, V20_TAP, V20_D64, V20_T64, V20_PRG };
        for (int i = 0; i < v20Parts; i++)
            if (v20Part[i].kind == by[k])
                v20Kind = by[k];
    }
    int to = 0;
    for (int i = 0; i < v20Parts; i++)
        if (v20Part[i].kind == v20Kind)
            v20Part[to++] = v20Part[i];
    v20Parts = to;
    if (v20Kind == V20_PRG)                             // The one the zip is named after first: the longest name.
    {
        int best = 0;
        for (int i = 1; i < v20Parts; i++)
            if (v20Part[i].len > v20Part[best].len)
                best = i;
        t_V20Part t = v20Part[best];
        for (int i = best; i > 0; i--)
            v20Part[i] = v20Part[i - 1];
        v20Part[0] = t;
    }
    return NULL;
}

#ifndef V20_BARE
static void NabuV20_Start(t_Z80CPU *cpu, const uint8_t *roms)
{
    // Black, white, red, cyan, purple, green, blue, yellow; orange, light orange, pink, light cyan, light purple,
    // light green, light blue, light yellow.
    static const uint16_t rgb[16] = { 0x000, 0xFFF, 0x822, 0x7DD, 0x93A, 0x4A3, 0x33B, 0xDD6,
                                      0xB62, 0xEB8, 0xDA9, 0xAFF, 0xE9E, 0x9E8, 0x98E, 0xFFA };
    v20Rom  = roms;
    v20Wide = false;
    v20Frames = 0;
    v20Ready  = false;
    v20Power();
    memset(v20Pic, 0, sizeof(v20Pic));
    memset(picBuf, 0, sizeof(picBuf));
    memset(picRgb, 0, sizeof(picRgb));
    for (int i = 0; i < 16; i++)
        picRgb[i] = rgb[i];
    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = 24;                                     // A TMS9918A's 192 lines: vicWindow has the picture in them.
    picTmsH   = 192;
#endif
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    picBorder  = 0;
    v20On      = true;
    f18Restore = true;
}
#endif
