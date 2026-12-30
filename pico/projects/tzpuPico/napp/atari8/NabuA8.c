/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuA8.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart). How the chips work
//                  is as Atari's own "De Re Atari", the Atari 400/800 and XL Hardware Manuals and the OS Users
//                  Manual tell it: no emulator's code is used.
// Description:     NABU PC - Atari 800XL
//
//                  A 6502 at 1.79 MHz (m6502.inl), 64K of RAM, the OS and BASIC ROMs from the card (the user's
//                  own). NTSC: 262 lines of 114 cycles, as the NABU's 60 pictures a second.
//                  ANTIC a line at a time: its display list (all 14 modes, the scrolls, the interrupts, the wait
//                  for the vertical blank), the cycles its DMA takes from the CPU, WSYNC. GTIA: the colours, the
//                  players and missiles (sizes, priorities, the fifth player, multicolour, collisions) and the
//                  GTIA's own modes 9, 10 and 11. POKEY: the keyboard, its timers' interrupts, the four voices as
//                  the AY's three (the loudest). The PIA: the joysticks, and the OS, BASIC and self test ROMs.
//                  The picture's 320 columns are shown as 256, or (SYM 9) the middle 256 of them.
//                  Disks (.atr, .xfd) are drive 1, its SIO done here: the OS's own SIO routine is a trap, so a
//                  game's own loader that talks to the drive itself does not work. A program (.xex, .com) is
//                  booted as a disk whose boot sector hands over to the loader here, which runs its INIT parts as
//                  DOS does. Cartridges: 8K, 16K, and XEGS's of 32K to 1M (.car, .rom, .bin).
//                  Keys: the NABU's are the Atari's. The arrows are CTRL and - = + *, YES is RETURN, NO is BREAK,
//                  >>> is START, <<< is SELECT, PAUSE is OPTION, the second button START.
//                  With A8_5200 it is the Atari 5200 (napp/atari5200): the same chips elsewhere, NabuA52.inl.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "napp_fw.h"

#define PIC_COLOURS     128                             // GTIA's, a colour register's value / 2.
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuZip.inl"

#if defined(__arm__)
#define A8_HOT          __attribute__((section(".time_critical.a8")))
#else
#define A8_HOT
#endif
#ifndef A8_LOG
#define A8_LOG(...)     ((void)0)                       // The PC's test harness: what is loaded.
#endif

#define A8_LINES        262
#define A8_LINE_CYC     114
#define A8_FIRST        8                               // The display list's first line: the picture's line 0.
#define A8_VBI          248
#define A8_RENDER       104                             // The cycle a line is drawn at: WSYNC lets go at 105.
#define A8_OS_AT        0                               // The ROMs' buffer: the OS, then BASIC.
#define A8_BASIC_AT     0x4000
#define A8_ROMS         0x6004                          // OS, BASIC, then if BASIC was found.
#define A8_SCRATCH(cpu) (NMSX_CART(cpu) + 0x100000)     // A zip of the ROMs.

enum { A8_NONE = 0, A8_ATR, A8_XFD, A8_XEX, A8_CART };

// ---------------------------------------------------------------------------
// The files (no variables: NabuA8_Kind runs before the plugin's start)
// ---------------------------------------------------------------------------
static bool a8Ext(const char *name, const char *ext)
{
    const char *dot = name != NULL ? strrchr(name, '.') : NULL;
    return dot != NULL && strcasecmp(dot, ext) == 0;
}

// What the file is: by what is in it first, then by its name.
static int NabuA8_Kind(const char *name, const uint8_t *p, uint32_t size)
{
    if (size >= 16 && p[0] == 0x96 && p[1] == 0x02)
        return A8_ATR;
    if (size >= 16 && memcmp(p, "CART", 4) == 0)
        return A8_CART;
    if ((a8Ext(name, ".rom") || a8Ext(name, ".bin") || a8Ext(name, ".car")) && size >= 8192 && size <= 0x100000 &&
        ((size & (size - 1)) == 0 || size == 0xA000))
        return A8_CART;                                 // (Before FFFF: many ROMs start with free space.)
    if (size >= 6 && p[0] == 0xFF && p[1] == 0xFF)
        return A8_XEX;
    if (a8Ext(name, ".xfd") && size >= 128 && size % 128 == 0)
        return A8_XFD;
    return A8_NONE;
}

static int a8ReadFile(const char *path, uint8_t *to, int max)
{
    uint8_t *p = to;
    return ESP_readFile(path, NULL, NULL, NULL, &p, max, false, 0);
}

// In startDir's plugins/atari8, the folder of path, the ones above it, startDir and its atari8.
static int a8ReadUp(const char *path, const char *startDir, const char *name, uint8_t *to, int max)
{
    char        file[MAX_IC_FILENAME_LEN + 40];
    const char *slash = path != NULL ? strrchr(path, '/') : NULL;
    int         len = slash != NULL ? (int)(slash - path) : 0, n;

    if (startDir != NULL)
    {
        snprintf(file, sizeof(file), "%s%splugins/atari8/%s", startDir, startDir[0] != '\0' ? "/" : "", name);
        if ((n = a8ReadFile(file, to, max)) > 0)
            return n;
    }
    for (; path != NULL;)
    {
        snprintf(file, sizeof(file), "%.*s%s%s", len, path, len > 0 ? "/" : "", name);
        if ((n = a8ReadFile(file, to, max)) > 0)
            return n;
        if (len == 0)
            break;
        while (len > 0 && path[len - 1] != '/')
            len--;
        if (len > 0)
            len--;
    }
    if (startDir != NULL && startDir[0] != '\0')
    {
        snprintf(file, sizeof(file), "%s/%s", startDir, name);
        if ((n = a8ReadFile(file, to, max)) > 0)
            return n;
        snprintf(file, sizeof(file), "%s/atari8/%s", startDir, name);
        if ((n = a8ReadFile(file, to, max)) > 0)
            return n;
    }
    return 0;
}

#ifndef A8_5200
static bool a8ReadOne(const char *path, const char *startDir, const char *const *names, uint8_t *to, int size)
{
    for (int i = 0; names[i] != NULL; i++)
        if (a8ReadUp(path, startDir, names[i], to, size) == size)
            return true;
    return false;
}

// The 800XL's OS (16K) and BASIC (8K) to roms, from the user's files or MAME's a800xl.zip. NULL, or what is missing.
static const char *NabuA8_Roms(t_Z80CPU *cpu, uint8_t *roms, const char *path, const char *startDir)
{
    static const char *const os[]  = { "atarixl.rom", "xlos.rom", "co61598b.rom", "atarios.rom", "os.rom", NULL };
    static const char *const bas[] = { "ataribas.rom", "basic.rom", "co60302a.rom", "basicc.rom", NULL };
    bool hasOs  = a8ReadOne(path, startDir, os, roms + A8_OS_AT, 0x4000);
    bool hasBas = a8ReadOne(path, startDir, bas, roms + A8_BASIC_AT, 0x2000);
    if (!hasOs || !hasBas)
    {
        uint8_t *zip = A8_SCRATCH(cpu);
        int      n = a8ReadUp(path, startDir, "a800xl.zip", zip, 0x100000);
        if (n > 0 && n < 0x100000)
        {
            if (!hasOs)
                hasOs = zipRead(zip, (uint32_t)n, "co61598b.rom", 0x1F9CD270u, roms + A8_OS_AT, 0x4000);
            if (!hasBas)
                hasBas = zipRead(zip, (uint32_t)n, "co60302a.rom", 0x7D684184u, roms + A8_BASIC_AT, 0x2000);
        }
    }
    if (!hasOs)
        return "Needs the 800XL's OS ROM, atarixl.rom";
    if (!hasBas)
        memset(roms + A8_BASIC_AT, 0xFF, 0x2000);       // No BASIC: as an 800XL with OPTION held.
    roms[A8_ROMS - 1] = hasBas;
    return NULL;
}
#endif

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static bool            a8On, a8Narrow, a8Swap, a8HasBasic, a8WantBasic;
static uint8_t         s6Ram[0x10000];
static uint8_t         a8Os[0x4000], a8Bas[0x2000];
static const uint8_t  *a8Map[256];                      // What is read: NULL, the I/O.
static uint8_t        *a8WMap[256];                     // Where a write goes: NULL, nowhere (a ROM) or the I/O.
static uint8_t         a8IoPg[256];
static uint8_t        *a8File;                          // The disk (written to), the program or the cartridge.
static uint32_t        a8FileSize;
static int             a8Kind;
static int             a8CartBanks;                     // 8K banks; 1 an 8K, 2 a 16K, more an XEGS.
static uint8_t         a8CartBank;
static int             a8Line;                          // 0-261.
static uint32_t        a8Frames;
static uint16_t        a8Sq[256];                       // A column of the picture: which of the 320.
static bool            a8WsyncNext;                     // WSYNC came late: the next line's.
static int             a8OptionHold;                    // OPTION held as it starts (BASIC off): frames left.
static bool            a8SioSeen;

// The disk
static uint16_t        dskSecSize, dskHead;
static uint32_t        dskSectors;
static bool            dskFull;                         // Double density with 256 bytes for the first three as well.

// A program
static uint32_t        xexAt;
static uint16_t        xexFirst;
static bool            xexLoading;
#define A8_XEX_BACK     0xE47A                          // RBLOKV (the tape's): a trap, as INIT goes back.
#ifdef A8_FUJI                                         // A FujiNet (the plugin's, napp_fuji.inl).
static uint8_t        *a8NetIn(uint32_t *max);          // Where what a command brings goes.
static int             a8NetStart(uint8_t dev, uint8_t cmd, uint8_t a1, uint8_t a2, uint32_t n);
static int             a8NetPoll(void);                 // As the start: how it ended, 0 not yet.
static const uint8_t  *a8NetAns(uint32_t *n);
static bool            a8NetProceed(void);
static int             a8NetSerIn(void);                // The stream over the serial port: a byte, -1 none.
static void            a8NetSerOut(uint8_t c);
static int32_t         a8NetSerT(void);                 // Its byte in cycles, 0: there is no stream.
static bool            a8NetBoot(void);                 // Another disk was mounted: it is started now (soon).
static void            a8NetReset(void);
static bool            a8NetWait;                       // The CPU waits in the SIO routine, its interrupts go on.
static uint8_t         a8NetSp;
static int             a8NetCount;
#endif
static uint16_t        a8SioAt;                         // The OS's SIO routine: a trap.

// ANTIC
static uint8_t         antDmactl, antChactl, antHscrol, antVscrol, antPmbase, antChbase, antNmien, antNmist;
static uint16_t        antDl, antScan;
static uint8_t         antIr, antMode, antRow, antEnd;
static bool            antFirst, antLast, antWaitVb, antPrevVs, antInMode;
static uint8_t         antData[64];                     // A mode line's bytes.
static int             antBytes;

// GTIA
static uint8_t         gtHposp[4], gtHposm[4], gtSizep[4], gtSizem, gtGrafp[4], gtGrafm;
static uint8_t         gtColpm[4], gtColpf[4], gtColbk, gtPrior, gtVdelay, gtGractl;
static uint8_t         gtM2pf[4], gtP2pf[4], gtM2pl[4], gtP2pl[4];
static uint8_t         gtTrig[4], gtConsol;             // The console keys held (bit set: held).
static int             gtConsolTime[3];                 // START SELECT OPTION: frames held.

// POKEY
static uint8_t         pkAudf[4], pkAudc[4], pkAudctl, pkIrqen, pkIrq, pkKbcode, pkSkctl;
static int32_t         pkTimer[4];
static uint32_t        pkRand = 0x1ABCD;
static int             pkKeyTime;                       // Frames that the key is held.
static bool            pkShift, pkBreak;

// The serial port and the disk drive on it, for the loaders that do not use the OS's routine (sioLine).
#define SIO_BYTE        940                             // The drive's bytes: 10 bits at 19200 baud, in cycles.
static uint8_t         sioShift, sioHold, pkSerin;      // The byte going out, the one after it; the last one in.
static bool            sioHoldFull, sioNeed;
static int32_t         sioTxT, sioRxT;                  // Cycles left of the byte going out, and till the next one in.
static uint8_t         sioCmd[5], sioBuf[260];          // The command; what the drive answers, or is given to write.
static int             sioCmdLen, sioOutLen, sioOutPos, sioWant, sioGot;

// The 130XE's other 64K (NULL: none), and what ANTIC sees at 4000-7FFF when it is not the CPU's.
static uint8_t        *a8Xe;
static const uint8_t  *a8AntX;
static bool            a8Bob;                           // Bounty Bob's 40K cartridge: two 4K banks, a fixed 8K.
static uint8_t         a8BobBank[2];
static bool            a8Will, a8WillOff;               // Williams': an 8K bank at A000, by the address used at D5xx.
static bool            kSym;
#define A8_KEY_FRAMES   5                               // A key typed: held 3 frames, then up 2.
#define A8_KEY_HELD     (pkKeyTime > 2)

// The PIA
static uint8_t         piaPactl, piaPbctl, piaOrb, piaDdrb, piaDdra, piaOra;
static uint8_t         a8Joy[2];                        // Up down left right, low when held.

static uint8_t A8_HOT a8IoRd(uint16_t a);
static void A8_HOT a8IoWr(uint16_t a, uint8_t v);
static void A8_HOT a8Jam(uint8_t op);

static inline uint8_t a8Rd(uint16_t a)
{
    const uint8_t *p = a8Map[a >> 8];
    return p != NULL ? p[a & 0xFF] : a8IoRd(a);
}

static inline void a8Wr(uint16_t a, uint8_t v)
{
    uint8_t *p = a8WMap[a >> 8];
    if (__builtin_expect(p != NULL, 1))
        p[a & 0xFF] = v;
    else if (a8IoPg[a >> 8])
        a8IoWr(a, v);
}

#define S6_HOT              A8_HOT
#define S6_RD(a)            a8Rd(a)
#define S6_WR(a, v)         a8Wr(a, v)
#define S6_DUMMY(a, v)      do { if (a8IoPg[(a) >> 8]) a8IoWr(a, v); } while (0)
#define S6_JAM(op)          a8Jam(op)
#define S6_MORE
#ifdef A8_STEP
#define S6_STEP()           A8_STEP()                   // The PC's test harness.
#endif
#include "m6502.inl"

#ifdef A8_5200
#include "../atari5200/NabuA52.inl"
#else
// What PORTB and the cartridge say is where.
static void A8_HOT a8Banks(void)
{
    uint8_t pb = (uint8_t)((piaOrb & piaDdrb) | ~piaDdrb);
    for (int p = 0; p < 256; p++)
    {
        a8Map[p]  = &s6Ram[p << 8];
        a8WMap[p] = &s6Ram[p << 8];
        a8IoPg[p] = 0;
    }
    a8AntX = NULL;
    if (a8Xe != NULL && (pb & 0x30) != 0x30)            // Bit 4: the CPU's 4000-7FFF, bit 5: ANTIC's.
    {
        uint8_t *bank = a8Xe + ((uint32_t)((pb >> 2) & 3) << 14);
        if (!(pb & 0x10))
            for (int p = 0; p < 0x40; p++)
                a8Map[0x40 + p] = a8WMap[0x40 + p] = bank + (p << 8);
        a8AntX = (pb & 0x20) ? &s6Ram[0x4000] : bank;
    }
    if (a8Bob)
    {
        for (int p = 0x80; p < 0xC0; p++)
        {
            a8Map[p]  = p >= 0xA0 ? a8File + 0x8000 + ((p - 0xA0) << 8) :
                        a8File + (p < 0x90 ? 0 : 0x4000) + (a8BobBank[(p >> 4) & 1] << 12) + ((p & 15) << 8);
            a8WMap[p] = NULL;
        }
        a8Map[0x8F] = a8Map[0x9F] = NULL;               // Their banks' switches: a8IoRd.
        a8IoPg[0x8F] = a8IoPg[0x9F] = 1;
    }
    else if (a8Will)
    {
        for (int p = 0xA0; p < 0xC0 && !a8WillOff; p++)
        {
            a8Map[p]  = a8File + ((uint32_t)a8CartBank << 13) + ((p - 0xA0) << 8);
            a8WMap[p] = NULL;
        }
    }
    else if (a8CartBanks > 0)
    {
        int first = a8CartBanks == 1 ? 0xA0 : 0x80;
        for (int p = first; p < 0xC0; p++)
        {
            uint32_t at;
            if (a8CartBanks <= 2)
                at = (uint32_t)(p - first) << 8;
            else if (p < 0xA0)
                at = ((uint32_t)a8CartBank << 13) | ((uint32_t)(p - 0x80) << 8);
            else
                at = ((uint32_t)(a8CartBanks - 1) << 13) | ((uint32_t)(p - 0xA0) << 8);
            a8Map[p]  = a8File + at;
            a8WMap[p] = NULL;
        }
    }
    else if (!(pb & 2) && a8WantBasic && a8HasBasic)
    {
        for (int p = 0xA0; p < 0xC0; p++)
        {
            a8Map[p]  = &a8Bas[(p - 0xA0) << 8];
            a8WMap[p] = NULL;
        }
    }
    if (pb & 1)
    {
        for (int p = 0xC0; p < 0x100; p++)
        {
            a8Map[p]  = &a8Os[(p - 0xC0) << 8];
            a8WMap[p] = NULL;
        }
        if (!(pb & 0x80) && (a8Xe == NULL || (pb & 0x10)))      // The self test, 5000-57FF.
            for (int p = 0x50; p < 0x58; p++)
            {
                a8Map[p]  = &a8Os[(p - 0x50 + 0x10) << 8];
                a8WMap[p] = NULL;
            }
    }
    for (int p = 0xD0; p < 0xD8; p++)
    {
        a8Map[p]  = NULL;
        a8WMap[p] = NULL;
        a8IoPg[p] = 1;
    }
}
#endif

// What ANTIC reads (it sees no I/O).
static inline uint8_t antRd(uint16_t a)
{
    if (__builtin_expect(a8AntX != NULL, 0) && (a >> 14) == 1)
        return a8AntX[a & 0x3FFF];
    const uint8_t *p = a8Map[a >> 8];
#ifdef A8_5200
    if (__builtin_expect(p == NULL, 0) && a >= 0x4000 && a < 0xC000)
        return a52Rom(a);
#endif
    return p != NULL ? p[a & 0xFF] : 0xFF;
}

// ---------------------------------------------------------------------------
// POKEY
// ---------------------------------------------------------------------------
static void A8_HOT a8Irq(void)
{
    s6Irq = pkIrq != 0 || (piaPactl & 0x81) == 0x81;    // POKEY's, or the PIA's PROCEED line.
}

static void A8_HOT pkFire(uint8_t bit)
{
    if (pkIrqen & bit)
    {
        pkIrq |= bit;
        a8Irq();
    }
}

// A voice's period in CPU cycles (half its wave's).
static int32_t A8_HOT pkPeriod(int ch)
{
    int32_t base = (pkAudctl & 1) ? 114 : 28;
    switch (ch)
    {
        case 0: return (pkAudctl & 0x40) ? pkAudf[0] + 4 : (pkAudf[0] + 1) * base;
        case 1:
            if (pkAudctl & 0x10)
            {
                int32_t f = pkAudf[0] | (pkAudf[1] << 8);
                return (pkAudctl & 0x40) ? f + 7 : (f + 1) * base;
            }
            return (pkAudf[1] + 1) * base;
        case 2: return (pkAudctl & 0x20) ? pkAudf[2] + 4 : (pkAudf[2] + 1) * base;
        default:
            if (pkAudctl & 0x08)
            {
                int32_t f = pkAudf[2] | (pkAudf[3] << 8);
                return (pkAudctl & 0x20) ? f + 7 : (f + 1) * base;
            }
            return (pkAudf[3] + 1) * base;
    }
}

static void pkTimers(void)
{
    for (int ch = 0; ch < 4; ch++)
        pkTimer[ch] = pkPeriod(ch);
}

static int32_t dskAt(uint32_t s, uint16_t *len);

static uint8_t sioSum(const uint8_t *p, int n)          // SIO's checksum: the carry goes back in.
{
    uint32_t c = 0;
    for (int i = 0; i < n; i++)
    {
        c += p[i];
        c = (c & 0xFF) + (c >> 8);
    }
    return (uint8_t)c;
}

static void sioAnswer(int n)                            // n bytes of sioBuf, the first a little later.
{
    sioOutLen = n;
    sioOutPos = 0;
    sioRxT    = 1200;
}

// The command line is let go: the drive does the command.
static void sioCommand(void)
{
    uint8_t  cmd = sioCmd[1];
    uint16_t n   = 128;
    int32_t  at;

    if (sioCmdLen != 5 || sioCmd[0] != 0x31 || sioSum(sioCmd, 4) != sioCmd[4] || (a8Kind != A8_ATR && a8Kind != A8_XFD))
        return;                                         // Not for drive 1: nobody answers.
    a8SioSeen = true;
#ifdef A8_SIOLOG
    A8_SIOLOG("SIO serial %c %02X%02X", cmd, sioCmd[3], sioCmd[2]);
#endif
    at = dskAt((uint32_t)(sioCmd[2] | (sioCmd[3] << 8)), &n);
    bool ok = at >= 0 && (uint32_t)at + n <= a8FileSize;
    sioBuf[0] = 'A';
    sioBuf[1] = 'C';
    if (cmd == 0x52 && ok)                              // Read.
    {
        memcpy(sioBuf + 2, a8File + at, n);
        sioBuf[2 + n] = sioSum(sioBuf + 2, n);
        sioAnswer(3 + n);
    }
    else if ((cmd == 0x50 || cmd == 0x57) && ok)        // Write: the data comes after the ACK.
    {
        sioWant = n + 1;
        sioGot  = 0;
        sioAnswer(1);
    }
    else if (cmd == 0x53)                               // Status.
    {
        sioBuf[2] = (uint8_t)(0x10 | (dskSecSize == 256 ? 0x20 : 0));
        sioBuf[3] = 0xFF;
        sioBuf[4] = 0xE0;
        sioBuf[5] = 0;
        sioBuf[6] = sioSum(sioBuf + 2, 4);
        sioAnswer(7);
    }
    else
    {
        sioBuf[0] = 'N';
        sioAnswer(1);
    }
}

static void sioByte(uint8_t v)                          // The drive has a byte.
{
    if ((piaPbctl & 0x38) == 0x30)                      // The command line is held.
    {
        if (sioCmdLen < 5)
            sioCmd[sioCmdLen++] = v;
        return;
    }
    if (sioWant == 0)
        return;
    sioBuf[sioGot++] = v;
    if (sioGot < sioWant)
        return;
    uint16_t n;
    int32_t  at = dskAt((uint32_t)(sioCmd[2] | (sioCmd[3] << 8)), &n);
    bool     ok = at >= 0 && sioSum(sioBuf, sioWant - 1) == sioBuf[sioWant - 1];
    if (ok)
        memcpy(a8File + at, sioBuf, (size_t)(sioWant - 1));
    sioWant   = 0;
    sioBuf[0] = ok ? 'A' : 'N';
    sioBuf[1] = 'C';
    sioAnswer(ok ? 2 : 1);
}

#ifdef A8_FUJI
#define A8_NETSER       (a8NetSerT() != 0 && (piaPactl & 0x38) == 0x30)         // The motor line is on: the stream has the port.
#define SIO_TXT         ((pkSkctl & 0x70) == 0x10 && A8_NETSER ? a8NetSerT() : pkPeriod(3) * 20)    // Clocked from outside.
#else
#define SIO_TXT         (pkPeriod(3) * 20)
#endif

// A line of the serial port.
static void A8_HOT sioLine(void)
{
#ifdef A8_FUJI
    if (sioOutPos >= sioOutLen && A8_NETSER && (sioRxT <= 0 || (sioRxT -= A8_LINE_CYC) <= 0))
    {
        int c = a8NetSerIn();
        if (c >= 0)
        {
            pkSerin = (uint8_t)c;
            sioRxT += a8NetSerT();
            pkFire(0x20);
        }
        else
            sioRxT = 0;
    }
#endif
    if (sioNeed)
    {
        sioNeed = false;
        pkFire(0x10);                                   // Room for the next byte.
    }
    if (sioTxT > 0 && (sioTxT -= A8_LINE_CYC) <= 0)
    {
#ifdef A8_FUJI
        if (A8_NETSER)
            a8NetSerOut(sioShift);
        else
#endif
        sioByte(sioShift);
        if (sioHoldFull)
        {
            sioShift    = sioHold;
            sioHoldFull = false;
            sioTxT     += SIO_TXT;
            if (sioTxT < 1)
                sioTxT = 1;
            pkFire(0x10);
        }
        else
        {
            sioTxT = 0;
            pkFire(0x08);                               // All sent.
        }
    }
    if (sioOutPos < sioOutLen && (sioRxT -= A8_LINE_CYC) <= 0)
    {
        pkSerin = sioBuf[sioOutPos++];
        sioRxT += sioOutPos == 1 ? 6000 : SIO_BYTE;     // The drive finds the sector before its 'C'.
        pkFire(0x20);
    }
}

// A line of the timers: channels 1, 2 and 4 interrupt.
static void A8_HOT pkLine(void)
{
    static const uint8_t bit[4] = { 1, 2, 0, 4 };
    sioLine();
    for (int ch = 0; ch < 4; ch++)
    {
        if (bit[ch] == 0)
            continue;
        pkTimer[ch] -= A8_LINE_CYC;
        if (pkTimer[ch] <= 0)
        {
            int32_t p = pkPeriod(ch);
            pkTimer[ch] += p * (1 + (-pkTimer[ch]) / p);
            pkFire(bit[ch]);
        }
    }
}

#ifdef A8_5200
#define A8_SHIFTED      a52Lower()                      // The lower button of the controller that is looked at.
#else
#define A8_SHIFTED      (pkShift && A8_KEY_HELD)
#endif
static uint8_t A8_HOT pkRead(int r)
{
    switch (r)
    {
        case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:
#ifdef A8_5200
            return a52Pot(r);
#else
            return 228;                                 // No paddles.
#endif
        case 8:  return 0;                              // ALLPOT: done.
        case 9:  return pkKbcode;
        case 10:
            pkRand ^= pkRand << 13;
            pkRand ^= pkRand >> 17;
            pkRand ^= pkRand << 5;
            return (uint8_t)(pkRand ^ (uint32_t)s6Cyc);
        case 13: return pkSerin;
        case 14: return (uint8_t)~(pkIrq | (sioTxT == 0 ? 0x08 : 0));       // Bit 3 is not a latch: nothing going out.
        case 15: return (uint8_t)((sioOutPos > 1 && sioOutPos < sioOutLen ? 0xF1 : 0xF3) | (A8_KEY_HELD ? 0 : 4) | (A8_SHIFTED ? 0 : 8));
        default: return 0xFF;
    }
}

static void A8_HOT pkWrite(int r, uint8_t v)
{
    switch (r)
    {
        case 0: case 2: case 4: case 6: pkAudf[r >> 1] = v; break;
        case 1: case 3: case 5: case 7: pkAudc[r >> 1] = v; break;
        case 8:  pkAudctl = v; break;
        case 9:  pkTimers(); break;                     // STIMER
        case 14:
            pkIrqen = v;
            pkIrq &= v;
            if ((v & 0x08) && sioTxT == 0)
                pkIrq |= 0x08;
            a8Irq();
            break;
        case 13:                                        // SEROUT
            if (sioTxT > 0)
            {
                sioHold     = v;
                sioHoldFull = true;
            }
            else
            {
                sioShift = v;
                sioTxT   = SIO_TXT;
                sioNeed  = true;
            }
            pkIrq &= (uint8_t)~0x08;
            a8Irq();
            break;
        case 15: pkSkctl = v; break;
        default: break;
    }
}

// The voices as the AY's: the three loudest, a tone (a pure one, or one with the 5-bit poly) or its noise.
static void A8_HOT a8Sound(t_Z80CPU *cpu)
{
    static const uint8_t level[16] = { 0, 9, 10, 11, 11, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15 };
    int     ord[4] = { 0, 1, 2, 3 }, vol[4];
    uint8_t mixer = 0x3F;
    bool    noiseSet = false;

    for (int ch = 0; ch < 4; ch++)
    {
        uint8_t c = pkAudc[ch];
        vol[ch] = c & 15;
        if ((c & 0x10) || (ch == 0 && (pkAudctl & 0x10)) || (ch == 2 && (pkAudctl & 0x08)))
            vol[ch] = 0;                                // Volume only (samples), or the low half of a pair.
    }
    for (int i = 1; i < 4; i++)                         // Loudest first.
        for (int j = i; j > 0 && vol[ord[j]] > vol[ord[j - 1]]; j--)
        {
            int t = ord[j];
            ord[j] = ord[j - 1];
            ord[j - 1] = t;
        }
    for (int n = 0; n < 3; n++)
    {
        int      ch = ord[n];
        uint8_t  lv = vol[ch] > 0 ? level[vol[ch]] : 0;
        uint32_t hz = 1789773u / (2u * (uint32_t)pkPeriod(ch));
        if (lv > 0 && hz > 0 && !(pkAudc[ch] & 0x20))
        {
            if (!noiseSet)
            {
                uint32_t p = 111861 / (16 * hz + 1);
                NabuConsole_Psg(cpu, 6, (uint8_t)(p < 1 ? 1 : p > 31 ? 31 : p));
                noiseSet = true;
            }
            mixer &= (uint8_t)~(8 << n);
        }
        else if (lv > 0 && hz >= 20 && hz < 20000)
        {
            uint32_t p = 111861 / hz;
            if (p < 1)
                p = 1;
            if (p > 4095)
                p = 4095;
            NabuConsole_Psg(cpu, (uint8_t)(n * 2), (uint8_t)p);
            NabuConsole_Psg(cpu, (uint8_t)(n * 2 + 1), (uint8_t)(p >> 8));
            mixer &= (uint8_t)~(1 << n);
        }
        else
            lv = 0;
        NabuConsole_Psg(cpu, (uint8_t)(8 + n), lv);
    }
    NabuConsole_Psg(cpu, 7, (uint8_t)(0x40 | mixer));    // The NABU's directions: A out, B in.
}

// ---------------------------------------------------------------------------
// GTIA and the PIA
// ---------------------------------------------------------------------------
static uint8_t A8_HOT gtRead(int r)
{
    switch (r)
    {
        case 0: case 1: case 2: case 3:     return gtM2pf[r];
        case 4: case 5: case 6: case 7:     return gtP2pf[r - 4];
        case 8: case 9: case 10: case 11:   return gtM2pl[r - 8];
        case 12: case 13: case 14: case 15: return gtP2pl[r - 12];
        case 16: case 17: case 18: return gtTrig[r - 16];
#ifdef A8_5200
        case 19: return gtTrig[3];
        case 31: return (uint8_t)(~a52Consol & 15);     // No keys: what it was given.
#else
        case 19: return a8Will ? !a8WillOff : a8CartBanks > 0 || a8Bob;              // TRIG3: a cartridge in its slot (RD5); not BASIC.
        case 31: return (uint8_t)(~gtConsol & 7);
#endif
        case 20: return 0x0F;                           // PAL: NTSC.
        default: return 0x0F;
    }
}

static void A8_HOT gtWrite(int r, uint8_t v)
{
    switch (r)
    {
        case 0: case 1: case 2: case 3:     gtHposp[r] = v; break;
        case 4: case 5: case 6: case 7:     gtHposm[r - 4] = v; break;
        case 8: case 9: case 10: case 11:   gtSizep[r - 8] = v & 3; break;
        case 12: gtSizem = v; break;
        case 13: case 14: case 15: case 16: gtGrafp[r - 13] = v; break;
        case 17: gtGrafm = v; break;
        case 18: case 19: case 20: case 21: gtColpm[r - 18] = v & 0xFE; break;
        case 22: case 23: case 24: case 25: gtColpf[r - 22] = v & 0xFE; break;
        case 26: gtColbk = v & 0xFE; break;
        case 27: gtPrior = v; break;
        case 28: gtVdelay = v; break;
        case 29: gtGractl = v; break;
        case 30:                                        // HITCLR
            memset(gtM2pf, 0, 4);
            memset(gtP2pf, 0, 4);
            memset(gtM2pl, 0, 4);
            memset(gtP2pl, 0, 4);
            break;
#ifdef A8_5200
        case 31: a52Consol = v; break;                  // Which controller's keypad, the pots on.
#endif
        default: break;
    }
}

static uint8_t A8_HOT piaRead(int r)
{
    switch (r)
    {
        case 0:
            if (!(piaPactl & 4))
                return piaDdra;
            if (piaPactl & 0x80)                        // Reading the port takes PROCEED back.
            {
                piaPactl &= 0x7F;
                a8Irq();
            }
            return (uint8_t)((a8Joy[0] & 15) | ((a8Joy[1] & 15) << 4));
        case 1:
            if (!(piaPbctl & 4))
                return piaDdrb;
            return (uint8_t)((piaOrb & piaDdrb) | ~piaDdrb);
        case 2:  return (uint8_t)(piaPactl & 0xBF);
        default: return (uint8_t)(piaPbctl & 0x3F);
    }
}

static void A8_HOT piaWrite(int r, uint8_t v)
{
    switch (r)
    {
        case 0:
            if (piaPactl & 4)
                piaOra = v;
            else
                piaDdra = v;
            break;
        case 1:
            if (piaPbctl & 4)
                piaOrb = v;
            else
                piaDdrb = v;
            a8Banks();
            break;
        case 2:
            piaPactl = (uint8_t)((v & 0x3F) | (piaPactl & 0x80));
            a8Irq();
            break;
        default:                                        // CB2 is the serial port's command line.
        {
            bool was = (piaPbctl & 0x38) == 0x30, now = (v & 0x38) == 0x30;
            piaPbctl = v;
            if (now && !was)
                sioCmdLen = sioOutLen = sioOutPos = sioWant = 0;
            else if (was && !now)
                sioCommand();
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// ANTIC
// ---------------------------------------------------------------------------
static uint8_t A8_HOT antRead(int r)
{
    switch (r)
    {
        case 11: return (uint8_t)(a8Line >> 1);         // VCOUNT
        case 12: case 13: return 0;                     // No light pen.
        case 15: return (uint8_t)(antNmist | 0x1F);
        default: return 0xFF;
    }
}

#ifndef A8_IOLOG
#define A8_IOLOG(chip, r, v)
#endif
static void A8_HOT antWrite(int r, uint8_t v)
{
    A8_IOLOG('A', r, v);
    switch (r)
    {
        case 0:  antDmactl = v; break;
        case 1:  antChactl = v; break;
        case 2:  antDl = (uint16_t)((antDl & 0xFF00) | v); break;
        case 3:  antDl = (uint16_t)((antDl & 0x00FF) | (v << 8)); break;
        case 4:  antHscrol = v & 15; break;
        case 5:  antVscrol = v & 15; break;
        case 7:  antPmbase = v; break;
        case 9:  antChbase = v; break;
        case 10:                                        // WSYNC: till cycle 105, of the next line if that is past.
            if (s6Cyc < A8_RENDER)
                s6Cyc = A8_RENDER + 1;
            else
            {
                s6Cyc = A8_LINE_CYC;
                a8WsyncNext = true;
            }
            break;
        case 14: antNmien = v; break;
        case 15: antNmist = 0; break;                   // NMIRES
        default: break;
    }
}

// Bounty Bob's switches: 8FF6-8FF9 and 9FF6-9FF9, read or written.
static void a8BobAt(uint16_t a)
{
    int n = (a & 0xFF) - 0xF6;
    if (n >= 0 && n < 4)
    {
        a8BobBank[(a >> 12) & 1] = (uint8_t)n;
        a8Banks();
    }
}

static void a8WillAt(uint16_t a)                        // D500 on: a bank, and past them no cartridge.
{
    int off = a8CartBanks < 8 ? 8 : a8CartBanks;
    a8WillOff  = (a & off) != 0;
    a8CartBank = (uint8_t)(a & (a8CartBanks - 1));
    a8Banks();
}

#ifdef A8_5200
static uint8_t A8_HOT a8IoRd(uint16_t a)
{
    switch (a >> 12)
    {
        case 0xC: return gtRead(a & 31);
        case 0xD: return antRead(a & 15);
        case 0xE: return a >= 0xE800 ? pkRead(a & 15) : 0xFF;
        default:  return a52CartRd(a);
    }
}

static void A8_HOT a8IoWr(uint16_t a, uint8_t v)
{
    switch (a >> 12)
    {
        case 0xC: gtWrite(a & 31, v); break;
        case 0xD: antWrite(a & 15, v); break;
        case 0xE:
            if (a >= 0xE800)
                pkWrite(a & 15, v);
            break;
        default:  a52CartAt(a); break;                  // A bank's switch does not see which it is.
    }
}
#else
static uint8_t A8_HOT a8IoRd(uint16_t a)
{
    if (a8Will && (a >> 8) == 0xD5)
        a8WillAt(a);
    if (a < 0xD000)
    {
        a8BobAt(a);
        return a8File[((a & 0x1000) ? 0x4000 : 0) + (a8BobBank[(a >> 12) & 1] << 12) + (a & 0xFFF)];
    }
    switch ((a >> 8) & 7)
    {
        case 0:  return gtRead(a & 31);
        case 2:  return pkRead(a & 15);
        case 3:  return piaRead(a & 3);
        case 4:  return antRead(a & 15);
        default: return 0xFF;
    }
}

static void A8_HOT a8IoWr(uint16_t a, uint8_t v)
{
    if (a < 0xD000)
    {
        a8BobAt(a);
        return;
    }
    switch ((a >> 8) & 7)
    {
        case 0: gtWrite(a & 31, v); break;
        case 2: pkWrite(a & 15, v); break;
        case 3: piaWrite(a & 3, v); break;
        case 4: antWrite(a & 15, v); break;
        case 5:                                         // An XEGS cartridge's bank.
            if (a8Will)
                a8WillAt(a);
            else if (a8CartBanks > 2)
            {
                a8CartBank = (uint8_t)(v & (a8CartBanks - 1));
                a8Banks();
            }
            break;
        default: break;
    }
}
#endif

// A mode's lines, bytes (at the normal width) and colour clocks a byte.
static const uint8_t antRows[16]  = { 1, 1, 8, 10, 8, 16, 8, 16, 8, 4, 4, 2, 1, 2, 1, 1 };
static const uint8_t antCcByte[16] = { 0, 0, 4, 4, 4, 4, 8, 8, 16, 16, 8, 8, 8, 4, 4, 4 };

// The line's playfield, as colour clocks 0-255: pt[] what each is (0 the background, 1-4 PF0-PF3), hb[] a hi-res
// mode's two pixels (bit 1 the left one).
static uint8_t a8Pt[256], a8Hb[256], a8Pm[256];
static bool    a8Hires;

// Fetch a mode line's bytes, and the DMA's cycles of this line.
static int A8_HOT antFetch(int width)
{
    int cc = width == 1 ? 128 : width == 2 ? 160 : 192;
    antBytes = cc / antCcByte[antMode];
    for (int i = 0; i < antBytes; i++)
        antData[i] = antRd((uint16_t)((antScan & 0xF000) | ((antScan + i) & 0x0FFF)));
    return antBytes;
}

// This line of the mode line: its playfield into a8Pt/a8Hb. Its DMA's cycles.
static int A8_HOT antDraw(void)
{
    int width = antDmactl & 3, cyc = 0;
    memset(a8Pt, 0, sizeof(a8Pt));
    memset(a8Hb, 0, sizeof(a8Hb));
    a8Hires = false;
    if (!antInMode || antMode < 2 || width == 0)
        return 0;
    int fw = width;
    if ((antIr & 0x10) && fw < 3)
        fw++;
    if (antFirst)
        cyc += antFetch(fw);
    int start = (fw == 1 ? 64 : fw == 2 ? 48 : 32) + ((antIr & 0x10) ? antHscrol : 0);
    int lo = width == 1 ? 64 : width == 2 ? 48 : 32, hi = width == 1 ? 192 : width == 2 ? 208 : 224;
    int row = antRow;
    int cpb = antCcByte[antMode];
    uint8_t *pt = a8Pt, *hb = a8Hb;

    if (antMode <= 7)
    {
        cyc += antBytes;                                // The characters' shapes, each line.
        uint16_t base = (uint16_t)((antMode <= 5 ? (antChbase & 0xFC) : (antChbase & 0xFE)) << 8);
        int      fr = row;                              // The shape's row.
        if (antMode == 5 || antMode == 7)
            fr = row >> 1;
        for (int i = 0; i < antBytes; i++)
        {
            uint8_t c = antData[i], g;
            int     r = fr, x = start + i * cpb;
            if (antMode == 3)
            {
                bool low = (c & 0x60) == 0x60;
                if (low)
                    r = row < 2 ? -1 : row >= 8 ? row - 8 : row;
                else
                    r = row >= 8 ? -1 : row;
            }
            if ((antChactl & 4) && antMode != 3 && r >= 0)
                r = 7 - r;                              // Upside down.
            if (r < 0 || r > 7)
                g = 0;
            else
                g = antRd((uint16_t)(base + (((antMode <= 5 ? (c & 0x7F) : (c & 0x3F))) << 3) + (r & 7)));
            if (antMode <= 3)
            {
                if (c & 0x80)
                {
                    if (antChactl & 1)
                        g = 0;
                    if (antChactl & 2)
                        g = (uint8_t)~g;
                }
                for (int k = 0; k < 4; k++)
                {
                    pt[x + k] = 3;
                    hb[x + k] = (uint8_t)((g >> (6 - 2 * k)) & 3);
                }
            }
            else if (antMode <= 5)
            {
                for (int k = 0; k < 4; k++)
                {
                    int v = (g >> (6 - 2 * k)) & 3;
                    pt[x + k] = (uint8_t)(v == 3 && (c & 0x80) ? 4 : v);
                }
            }
            else
            {
                uint8_t col = (uint8_t)((c >> 6) + 1);
                for (int k = 0; k < 8; k++)
                    pt[x + k] = (g & (0x80 >> k)) ? col : 0;
            }
        }
        if (antMode <= 3)
            a8Hires = true;
    }
    else
    {
        for (int i = 0; i < antBytes; i++)
        {
            uint8_t g = antData[i];
            int     x = start + i * cpb;
            switch (antMode)
            {
                case 8:                                 // 4 pixels of 4 clocks, 4 colours.
                    for (int k = 0; k < 4; k++)
                        memset(pt + x + k * 4, (g >> (6 - 2 * k)) & 3, 4);
                    break;
                case 9:                                 // 8 of 2, 2 colours.
                    for (int k = 0; k < 8; k++)
                        memset(pt + x + k * 2, (g & (0x80 >> k)) ? 1 : 0, 2);
                    break;
                case 10:                                // 4 of 2, 4 colours.
                    for (int k = 0; k < 4; k++)
                        memset(pt + x + k * 2, (g >> (6 - 2 * k)) & 3, 2);
                    break;
                case 11: case 12:                       // 8 of 1, 2 colours.
                    for (int k = 0; k < 8; k++)
                        pt[x + k] = (g & (0x80 >> k)) ? 1 : 0;
                    break;
                case 13: case 14:                       // 4 of 1, 4 colours.
                    for (int k = 0; k < 4; k++)
                        pt[x + k] = (uint8_t)((g >> (6 - 2 * k)) & 3);
                    break;
                default:                                // 15: hi-res.
                    for (int k = 0; k < 4; k++)
                    {
                        pt[x + k] = 3;
                        hb[x + k] = (uint8_t)((g >> (6 - 2 * k)) & 3);
                    }
                    break;
            }
        }
        if (antMode == 15)
            a8Hires = true;
    }
    for (int x = 0; x < lo; x++)                        // Outside the playfield's width: the background.
        pt[x] = hb[x] = 0;
    for (int x = hi; x < 256; x++)
        pt[x] = hb[x] = 0;
    return cyc;
}

// The players and missiles of the line (their DMA first), into a8Pm (bits 0-3 the players, 4-7 the missiles).
// False: none on it.
static bool A8_HOT gtPlayers(int line)
{
    if (line >= A8_FIRST && line < A8_VBI && (antDmactl & 0x0C))
    {
        bool     single = (antDmactl & 0x10) != 0;
        uint16_t base = (uint16_t)((single ? (antPmbase & 0xF8) : (antPmbase & 0xFC)) << 8);
        int      l = single ? line : line >> 1;
        if (gtGractl & 1)
            gtGrafm = antRd((uint16_t)(base + (single ? 0x300 : 0x180) + l));
        if ((gtGractl & 2) && (antDmactl & 0x08))
            for (int n = 0; n < 4; n++)
                if (single || !(gtVdelay & (0x10 << n)) || (line & 1))
                    gtGrafp[n] = antRd((uint16_t)(base + (single ? 0x400 + n * 0x100 : 0x200 + n * 0x80) + l));
    }
    if ((gtGrafp[0] | gtGrafp[1] | gtGrafp[2] | gtGrafp[3] | gtGrafm) == 0)
        return false;
    static const uint8_t wide[4] = { 1, 2, 1, 4 };
    memset(a8Pm, 0, sizeof(a8Pm));
    for (int n = 0; n < 4; n++)
    {
        uint8_t g = gtGrafp[n];
        int     w = wide[gtSizep[n]], x = gtHposp[n];
        for (int b = 0; g != 0 && b < 8; b++, x += w)
            if (g & (0x80 >> b))
                for (int k = 0; k < w; k++)
                    if (x + k < 256)
                        a8Pm[x + k] |= (uint8_t)(1 << n);
        uint8_t m = (uint8_t)((gtGrafm >> (2 * n)) & 3);
        int     mw = wide[(gtSizem >> (2 * n)) & 3];
        x = gtHposm[n];
        for (int b = 0; m != 0 && b < 2; b++, x += mw)
            if (m & (2 >> b))
                for (int k = 0; k < mw; k++)
                    if (x + k < 256)
                        a8Pm[x + k] |= (uint8_t)(0x10 << n);
    }
    return true;
}

// A colour clock's colour: the playfield's t (0-4), the players' and missiles' p.
static inline uint8_t A8_HOT gtResolve(int t, uint8_t p)
{
    uint8_t pl = p & 15, mi = p >> 4;
    bool    fifth = (gtPrior & 0x10) != 0;
    if (fifth && mi)
        t = 4;                                          // The missiles are PF3.
    else
        pl |= mi;
    if (pl == 0)
        return t ? gtColpf[t - 1] : gtColbk;
    uint8_t pc;
    if (pl & 3)
        pc = (gtPrior & 0x20) && (pl & 3) == 3 ? (uint8_t)(gtColpm[0] | gtColpm[1]) : (pl & 1) ? gtColpm[0] : gtColpm[1];
    else
        pc = (gtPrior & 0x20) && (pl & 12) == 12 ? (uint8_t)(gtColpm[2] | gtColpm[3]) : (pl & 4) ? gtColpm[2] : gtColpm[3];
    if (t == 0)
        return pc;
    uint8_t pr = gtPrior & 15;
    bool    pfWins = (pr & 4) || ((pr & 2) && !(pl & 3)) || ((pr & 8) && t <= 2);
    return pfWins ? gtColpf[t - 1] : pc;
}

// The line into the picture: colour clocks 48-207 as 320 pixels, then the 256 that are shown.
static void A8_HOT a8Compose(uint8_t *out, bool players)
{
    uint8_t hc[320];
    int     gtia = (gtPrior >> 6) & 3;
    if (players)                                        // The collisions.
        for (int x = 0; x < 256; x++)
        {
            uint8_t p = a8Pm[x];
            if (p == 0)
                continue;
            int     t = a8Pt[x];
            uint8_t pf = t == 0 || (a8Hires && t == 3 && a8Hb[x] == 0) ? 0 : (uint8_t)(1 << (t - 1));
            uint8_t pl = p & 15;
            for (int n = 0; n < 4; n++)
            {
                if (pl & (1 << n))
                {
                    gtP2pf[n] |= pf;
                    gtP2pl[n] |= (uint8_t)(pl & ~(1 << n));
                }
                if (p & (0x10 << n))
                {
                    gtM2pf[n] |= pf;
                    gtM2pl[n] |= pl;
                }
            }
        }
    if (a8Hires && gtia != 0)                           // GTIA modes 9 10 11: 4 bits a pixel, of 2 clocks.
    {
        for (int cc = 48; cc < 208; cc += 2)
        {
            int     nib = (a8Hb[cc] << 2) | a8Hb[cc + 1];
            uint8_t c;
            if (a8Pt[cc] == 0)
                c = gtColbk;
            else if (gtia == 1)
                c = (uint8_t)((gtColbk & 0xF0) | (nib & 0x0E));
            else if (gtia == 3)
                c = (uint8_t)((nib << 4) | (gtColbk & 0x0E));
            else
                c = nib < 4 ? gtColpm[nib] : nib < 8 ? gtColpf[nib - 4] : nib >= 12 ? gtColpf[nib - 12] : gtColbk;
            if (players && (a8Pm[cc] | a8Pm[cc + 1]))
                c = gtResolve(0, a8Pm[cc] ? a8Pm[cc] : a8Pm[cc + 1]);
            int h = (cc - 48) * 2;
            hc[h] = hc[h + 1] = hc[h + 2] = hc[h + 3] = c;
        }
    }
    else
    {
        for (int cc = 48; cc < 208; cc++)
        {
            int     t = a8Pt[cc];
            uint8_t c = players && a8Pm[cc] ? gtResolve(t, a8Pm[cc]) : t ? gtColpf[t - 1] : gtColbk;
            int     h = (cc - 48) * 2;
            if (a8Hires && t == 3)
            {
                uint8_t fg = (uint8_t)((c & 0xF0) | (gtColpf[1] & 0x0E)), b = a8Hb[cc];
                hc[h]     = (b & 2) ? fg : c;
                hc[h + 1] = (b & 1) ? fg : c;
            }
            else
                hc[h] = hc[h + 1] = c;
        }
    }
    for (int x = 0; x < 256; x++)
        out[x] = (uint8_t)(hc[a8Narrow ? 32 + x : a8Sq[x]] >> 1);
}

// The display list at a line's start: the next instruction if the last is done. True: this line is a mode line's last
// and its instruction asks for an interrupt.
static bool A8_HOT antNext(int *cyc)
{
    if (antInMode && !antLast)
    {
        antRow = (uint8_t)((antRow + 1) & 15);
        antFirst = false;
        antLast = antRow == antEnd;
        return antLast && (antIr & 0x80);
    }
    if (antInMode && antMode >= 2)                      // The mode line is done: on to its next bytes.
        antScan = (uint16_t)((antScan & 0xF000) | ((antScan + antBytes) & 0x0FFF));
    antInMode = false;
    if (antWaitVb || !(antDmactl & 0x20))
        return false;
    antIr = antRd(antDl);
    antDl = (uint16_t)((antDl & 0xFC00) | ((antDl + 1) & 0x03FF));
    (*cyc)++;
    antMode = antIr & 15;
    antInMode = true;
    antFirst = true;
    if (antMode == 0)
    {
        antRow = 0;
        antEnd = (uint8_t)((antIr >> 4) & 7);
        antPrevVs = false;
    }
    else if (antMode == 1)
    {
        uint8_t lo = antRd(antDl), hi = antRd((uint16_t)((antDl & 0xFC00) | ((antDl + 1) & 0x03FF)));
        antDl = (uint16_t)(lo | (hi << 8));
        *cyc += 2;
        if (antIr & 0x40)
            antWaitVb = true;                           // JVB: no more till the vertical blank.
        antRow = antEnd = 0;
        antPrevVs = false;
    }
    else
    {
        if (antIr & 0x40)
        {
            uint8_t lo = antRd(antDl);
            antDl = (uint16_t)((antDl & 0xFC00) | ((antDl + 1) & 0x03FF));
            uint8_t hi = antRd(antDl);
            antDl = (uint16_t)((antDl & 0xFC00) | ((antDl + 1) & 0x03FF));
            antScan = (uint16_t)(lo | (hi << 8));
            *cyc += 2;
        }
        bool vs = (antIr & 0x20) != 0;
        antRow = 0;
        antEnd = (uint8_t)(antRows[antMode] - 1);
        if (vs && !antPrevVs)
            antRow = antVscrol;
        else if (!vs && antPrevVs)
            antEnd = antVscrol;
        antPrevVs = vs;
    }
    antLast = antRow == antEnd;
    return antLast && (antIr & 0x80);
}

// ---------------------------------------------------------------------------
// The disk, as the OS's SIO routine
// ---------------------------------------------------------------------------
static int32_t dskAt(uint32_t s, uint16_t *len)
{
    if (s == 0 || s > dskSectors)
        return -1;
    if (dskSecSize == 256 && s <= 3)
    {
        *len = 128;
        return dskHead + (int32_t)(s - 1) * (dskFull ? 256 : 128);
    }
    *len = dskSecSize;
    if (dskSecSize == 256 && !dskFull)
        return dskHead + 384 + (int32_t)(s - 4) * 256;
    return dskHead + (int32_t)(s - 1) * dskSecSize;
}

// The boot sector of a program's disk: load 1 sector at 0700, its INIT an RTS, its code the trap at 0706.
static const uint8_t xexBoot[16] = { 0x00, 0x01, 0x00, 0x07, 0x08, 0x07, 0x02, 0xEA, 0x60 };

static void a8Rts(void)
{
    uint8_t lo = S6POP();
    s6PC = (uint16_t)((lo | (S6POP() << 8)) + 1);
}

#ifdef A8_FUJI
static void a8NetEnd(int st)
{
    uint16_t buf = (uint16_t)(s6Ram[0x304] | (s6Ram[0x305] << 8));
    uint16_t len = (uint16_t)(s6Ram[0x308] | (s6Ram[0x309] << 8));
    a8NetWait = false;
    s6Ram[0x42] = 0;                                    // CRITIC
    if ((s6Ram[0x303] & 0x40) && st != 138 && st != 139)
    {
        uint32_t       n = 0;
        const uint8_t *p = a8NetAns(&n);
        for (uint32_t i = 0; i < len; i++)              // A frame is as long as was asked for: the rest is 0.
            a8Wr((uint16_t)(buf + i), i < n ? p[i] : 0);
    }
    s6Ram[0x303] = (uint8_t)st;
    s6Y = (uint8_t)st;
    S6NZ(s6Y);
    a8Rts();
}

static void a8NetHold(void)                             // Here again in a moment.
{
    s6PC   = a8SioAt;
    s6Cyc += 40;
}

static void a8NetSio(uint8_t dev)
{
    uint16_t buf = (uint16_t)(s6Ram[0x304] | (s6Ram[0x305] << 8));
    uint16_t len = (uint16_t)(s6Ram[0x308] | (s6Ram[0x309] << 8));
    uint32_t max = 0, n = 0;
    uint8_t *in = a8NetIn(&max);
    if (s6Ram[0x303] & 0x80)
        for (; n < len && n < max; n++)
            in[n] = a8Rd((uint16_t)(buf + n));
#ifdef A8_SIOLOG
    A8_SIOLOG("SIO %02X %02X %02X%02X len %u buf %04X", dev, s6Ram[0x302], s6Ram[0x30B], s6Ram[0x30A], (unsigned)len, buf);
#endif
    int st = n < len && (s6Ram[0x303] & 0x80) ? 144 : a8NetStart(dev, s6Ram[0x302], s6Ram[0x30A], s6Ram[0x30B], n);
    if (st != 0)
    {
        a8NetEnd(st);
        return;
    }
    a8NetWait  = true;
    a8NetSp    = s6S;
    a8NetCount = 0;
    s6Ram[0x42] = 1;                                    // As SIO has it: the OS's vertical blank does less.
    a8NetHold();
}
#endif

static void a8Sio(void)
{
#ifdef A8_FUJI
    if (a8NetWait && s6S == a8NetSp)
    {
        int st = 0;
        if (++a8NetCount >= 20)                         // Some seven lines.
        {
            a8NetCount = 0;
            st = a8NetPoll();
        }
        if (st != 0)
            a8NetEnd(st);
        else
            a8NetHold();
        return;
    }
#endif
    uint8_t  dev = s6Ram[0x300], unit = s6Ram[0x301], cmd = s6Ram[0x302];
    uint16_t buf = (uint16_t)(s6Ram[0x304] | (s6Ram[0x305] << 8));
    uint16_t len = (uint16_t)(s6Ram[0x308] | (s6Ram[0x309] << 8));
    uint32_t aux = (uint32_t)(s6Ram[0x30A] | (s6Ram[0x30B] << 8));
    uint8_t  st = 138;                                  // Timeout: no such device.
    bool     disk = a8Kind == A8_ATR || a8Kind == A8_XFD, xex = a8Kind == A8_XEX;

    a8SioSeen = true;
#ifdef A8_SIOLOG
    A8_SIOLOG("SIO %02X%02X %c %04X len %u buf %04X", dev, unit, cmd, (unsigned)aux, (unsigned)len, buf);
#endif
#ifdef A8_FUJI
    {
        uint8_t id = (uint8_t)(dev + unit - (unit > 0));
        if (!a8NetWait && ((id >= 0x70 && id <= 0x78) || id == 0x45))
        {
            a8NetSio(id);
            return;
        }
        if (id == 0x31 && cmd == 0x52 && aux == 1 && a8NetBoot())       // The machine starts from the disk that was mounted.
        {
            a8NetHold();
            return;
        }
    }
#endif
    if (dev == 0x31 && unit == 1 && (disk || xex))
    {
        switch (cmd)
        {
            case 0x52:                                  // Read a sector.
            {
                uint16_t n = 128;
                st = 144;
                if (xex)
                {
                    for (uint16_t i = 0; i < len; i++)
                        a8Wr((uint16_t)(buf + i), aux == 1 && i < sizeof(xexBoot) ? xexBoot[i] : 0);
                    st = 1;
                }
                else
                {
                    int32_t at = dskAt(aux, &n);
                    if (at >= 0 && (uint32_t)at + n <= a8FileSize)
                    {
                        for (uint16_t i = 0; i < len; i++)
                            a8Wr((uint16_t)(buf + i), i < n ? a8File[at + i] : 0);
                        st = 1;
                    }
                }
                break;
            }
            case 0x50: case 0x57:                       // Write one (kept till it stops: not on the card).
            {
                uint16_t n = 128;
                int32_t  at = disk ? dskAt(aux, &n) : -1;
                st = 144;
                if (at >= 0 && (uint32_t)at + n <= a8FileSize)
                {
                    for (uint16_t i = 0; i < n && i < len; i++)
                        a8File[at + i] = a8Rd((uint16_t)(buf + i));
                    st = 1;
                }
                break;
            }
            case 0x53:                                  // Status.
            {
                uint8_t s[4] = { (uint8_t)(0x10 | (dskSecSize == 256 ? 0x20 : 0)), 0xFF, 0xE0, 0x00 };
                for (uint16_t i = 0; i < len && i < 4; i++)
                    a8Wr((uint16_t)(buf + i), s[i]);
                st = 1;
                break;
            }
            case 0x21: case 0x22:                       // Format.
                if (disk && a8FileSize > dskHead)
                    memset(a8File + dskHead, 0, a8FileSize - dskHead);
                for (uint16_t i = 0; i < len; i++)
                    a8Wr((uint16_t)(buf + i), 0xFF);
                st = 1;
                break;
            default:
                st = 139;                               // NAK
                break;
        }
    }
    s6Ram[0x303] = st;
    s6Y = st;
    S6NZ(st);
    a8Rts();
}

// The program's next segments, till one has an INIT (run, and back here) or there are none (its RUN).
static void a8XexNext(void)
{
    const uint8_t *f = a8File;
    while (xexAt + 4 <= a8FileSize)
    {
        if (f[xexAt] == 0xFF && f[xexAt + 1] == 0xFF)
        {
            xexAt += 2;
            continue;
        }
        uint16_t from = (uint16_t)(f[xexAt] | (f[xexAt + 1] << 8)), to = (uint16_t)(f[xexAt + 2] | (f[xexAt + 3] << 8));
        xexAt += 4;
        if (to < from)
            break;
        if (xexFirst == 0)
            xexFirst = from;
        s6Ram[0x2E2] = s6Ram[0x2E3] = 0;
        for (uint32_t a = from; a <= to && xexAt < a8FileSize; a++)
            a8Wr((uint16_t)a, f[xexAt++]);
        uint16_t init = (uint16_t)(s6Ram[0x2E2] | (s6Ram[0x2E3] << 8));
        if (init != 0)
        {
            A8_LOG("NabuA8: INIT %04X", init);
            S6PUSH((A8_XEX_BACK - 1) >> 8);
            S6PUSH((A8_XEX_BACK - 1) & 0xFF);
            s6PC = init;
            return;
        }
    }
    uint16_t run = (uint16_t)(s6Ram[0x2E0] | (s6Ram[0x2E1] << 8));
    if (run == 0)
        run = xexFirst;
    xexLoading = false;
    A8_LOG("NabuA8: RUN %04X", run);
    s6Ram[0x09] = 1;                                    // BOOT?: a disk was booted.
    s6Ram[0x244] = 0;                                   // COLDST
    s6Ram[0x0A] = (uint8_t)run;                         // DOSVEC: RESET runs it again.
    s6Ram[0x0B] = (uint8_t)(run >> 8);
    s6S = 0xFF;
    S6PUSH((0xE474 - 1) >> 8);                          // If it ends: WARMSV.
    S6PUSH((0xE474 - 1) & 0xFF);
    s6PC = run;
}

static void A8_HOT a8Jam(uint8_t op)
{
    uint16_t at = (uint16_t)(s6PC - 1);
    bool     os = (a8Map[0xE4] == &a8Os[0x2400]);
    if (op == 0x02 && os && at == a8SioAt)
    {
        a8Sio();
        return;
    }
    if (op == 0x02 && a8Kind == A8_XEX && at == 0x0706 && !xexLoading)
    {
        xexLoading = true;
        xexAt = 0;
        xexFirst = 0;
        s6Ram[0x2E0] = s6Ram[0x2E1] = 0;
        A8_LOG("NabuA8: the program is loaded");
        a8XexNext();
        return;
    }
    if (op == 0x02 && os && at == A8_XEX_BACK && xexLoading)
    {
        a8XexNext();
        return;
    }
    s6PC = at;                                          // A real JAM: it stops.
}

// ---------------------------------------------------------------------------
// The keyboard: what the NABU sends, as the Atari's key codes
// ---------------------------------------------------------------------------
#ifndef A8_5200
#define AK_SHIFT        0x40
#define AK_CTRL         0x80
#define AK_NONE         0xFF

static uint8_t a8KeyFor(uint8_t b)
{
    static const uint8_t letter[26] = { 0x3F, 0x15, 0x12, 0x3A, 0x2A, 0x38, 0x3D, 0x39, 0x0D, 0x01, 0x05, 0x00, 0x25,
                                        0x23, 0x08, 0x0A, 0x2F, 0x28, 0x3E, 0x2D, 0x0B, 0x10, 0x2E, 0x16, 0x2B, 0x17 };
    static const uint8_t digit[10] = { 0x32, 0x1F, 0x1E, 0x1A, 0x18, 0x1D, 0x1B, 0x33, 0x35, 0x30 };
    static const struct { char c; uint8_t k; } sym[] = {
        { ' ', 0x21 }, { ',', 0x20 }, { '.', 0x22 }, { '/', 0x26 }, { ';', 0x02 }, { '+', 0x06 }, { '*', 0x07 },
        { '-', 0x0E }, { '=', 0x0F }, { '<', 0x36 }, { '>', 0x37 },
        { '!', 0x1F | AK_SHIFT }, { '"', 0x1E | AK_SHIFT }, { '#', 0x1A | AK_SHIFT }, { '$', 0x18 | AK_SHIFT },
        { '%', 0x1D | AK_SHIFT }, { '&', 0x1B | AK_SHIFT }, { '\'', 0x33 | AK_SHIFT }, { '@', 0x35 | AK_SHIFT },
        { '(', 0x30 | AK_SHIFT }, { ')', 0x32 | AK_SHIFT }, { '_', 0x0E | AK_SHIFT }, { '|', 0x0F | AK_SHIFT },
        { '?', 0x26 | AK_SHIFT }, { ':', 0x02 | AK_SHIFT }, { '\\', 0x06 | AK_SHIFT }, { '^', 0x07 | AK_SHIFT },
        { '[', 0x20 | AK_SHIFT }, { ']', 0x22 | AK_SHIFT },
    };
    if (b >= 'a' && b <= 'z')
        return letter[b - 'a'];
    if (b >= 'A' && b <= 'Z')
        return letter[b - 'A'] | AK_SHIFT;
    if (b >= '0' && b <= '9')
        return digit[b - '0'];
    switch (b)
    {
        case '\r': case '\n': return 0x0C;
        case 0x1B: return 0x1C;                         // ESC
        case '\t': return 0x2C;
        case 0x08: case 0x7F: return 0x34;              // DELETE BACK S
        default: break;
    }
    if (b >= 1 && b <= 26)
        return letter[b - 1] | AK_CTRL;
    for (unsigned i = 0; i < sizeof(sym) / sizeof(sym[0]); i++)
        if ((uint8_t)sym[i].c == b)
            return sym[i].k;
    return AK_NONE;
}

// A key typed: its code, and the keyboard's interrupt.
static void a8Press(uint8_t k)
{
    if (k == AK_NONE)
        return;
    pkKbcode  = k;
    pkShift   = (k & AK_SHIFT) != 0;
    pkKeyTime = A8_KEY_FRAMES;
    pkFire(0x40);
}

static void a8Frame(t_Z80CPU *cpu)
{
    if (pkKeyTime > 0)
        pkKeyTime--;
    for (int i = 0; i < 3; i++)
        if (gtConsolTime[i] > 0)
            gtConsolTime[i]--;
    while (pkKeyTime == 0)                              // The NABU's keyboard keeps the rest.
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE4)                      // The arrows: CTRL and * + - =.
        {
            static const uint8_t arrow[4] = { 0x07 | AK_CTRL, 0x06 | AK_CTRL, 0x0E | AK_CTRL, 0x0F | AK_CTRL };
            a8Press(arrow[b - 0xE0]);
        }
        else if (b == 0xE4)                             // >>> START, <<< SELECT, held.
            gtConsolTime[0] = 1 << 30;
        else if (b == 0xF4)
            gtConsolTime[0] = 0;
        else if (b == 0xE5)
            gtConsolTime[1] = 1 << 30;
        else if (b == 0xF5)
            gtConsolTime[1] = 0;
        else if (b == 0xE6)                             // NO: BREAK
            pkFire(0x80);
        else if (b == 0xE7)                             // YES: RETURN
            a8Press(0x0C);
        else if (b == 0xE9)                             // PAUSE: OPTION
            gtConsolTime[2] = 8;
        else if (b == 0xE8)
            kSym = true;
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && kSym)
        {
            kSym = false;
            if (b == '9')
                a8Narrow = !a8Narrow;
            else if (b == '0')
                a8Swap = !a8Swap;
        }
        else if (b < 0x80)
            a8Press(a8KeyFor((uint8_t)b));
    }
    bool start2 = false;
    for (int p = 0; p < 2; p++)
    {
        uint8_t pad = NabuConsole_NesPad(p), j = 0x0F;
        if (pad & 0x10) j &= (uint8_t)~0x01;
        if (pad & 0x20) j &= (uint8_t)~0x02;
        if (pad & 0x40) j &= (uint8_t)~0x04;
        if (pad & 0x80) j &= (uint8_t)~0x08;
        int at = (p == 0) != a8Swap ? 0 : 1;
        a8Joy[at]  = j;
        gtTrig[at] = (pad & 0x01) ? 0 : 1;
        start2 = start2 || (pad & 0x02);                // The second button: START.
    }
    gtTrig[2] = 1;
    if (a8OptionHold > 0 && (a8SioSeen || --a8OptionHold == 0))
        a8OptionHold = 0;
    gtConsol = (uint8_t)((gtConsolTime[0] > 0 || start2 ? 1 : 0) | (gtConsolTime[1] > 0 ? 2 : 0) |
                         (gtConsolTime[2] > 0 || a8OptionHold > 0 ? 4 : 0));
}

// Menu actions: a console key pressed for a moment; the machine started again.
static __attribute__((unused)) void a8Console(int key)
{
    if (key >= 0 && key < 3)
        gtConsolTime[key] = 10;
}
#endif

// ---------------------------------------------------------------------------
// The line
// ---------------------------------------------------------------------------
static void A8_HOT a8DoLine(void)
{
    if (++a8Line >= A8_LINES)
        a8Line = 0;
    int  line = a8Line, cyc = 9;                        // The memory's refresh.
    bool dli = false, shown = line >= A8_FIRST && line < A8_VBI;

    if (line == A8_FIRST)
        antWaitVb = false;
    if (shown)
        dli = antNext(&cyc);
    else
        antInMode = false;
    if (antDmactl & 0x0C)
        cyc += (antDmactl & 0x08) ? 5 : 1;

    if (a8WsyncNext)                                    // Held from the last line's WSYNC, past this one's DMA.
    {
        a8WsyncNext = false;
        if (s6Cyc < A8_RENDER + 1)
            s6Cyc = A8_RENDER + 1;
    }
    else
        s6Run(8);
    if (dli && (antNmien & 0x80))                       // The interrupts at cycle 8. NMIST has the last one's
    {                                                   // bit only (the OS's handler tests bit 7 first).
        antNmist = (uint8_t)((antNmist & 0x20) | 0x80);
        s6Nmi = true;
    }
    if (line == A8_VBI)
    {
        antNmist = (uint8_t)((antNmist & 0x20) | 0x40);
        if (antNmien & 0x40)
            s6Nmi = true;
    }
    if (shown)
    {
        if (antInMode && antMode >= 2 && antMode < 8)   // Characters: ANTIC comes to them some 30 cycles into the line. An
            s6Run(30);                                  // interrupt's new CHBASE after its WSYNC is this line's already.
        cyc += antDraw();
    }
    if (s6Cyc <= A8_RENDER)                             // Not when WSYNC has it stopped already.
        s6Cyc += cyc;
    s6Run(A8_RENDER);
    if (shown)
    {
        bool players = gtPlayers(line);
        a8Compose(picBuf[line - A8_FIRST], players);    // Its picture line: NabuA8_Line keeps them together.
    }
    s6Run(A8_LINE_CYC);
    pkLine();
    s6Cyc -= A8_LINE_CYC;
}

void A8_HOT NabuA8_Line(t_Z80CPU *cpu)
{
    if (!a8On || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    int want = (picY + A8_FIRST) % A8_LINES;            // The Atari's line is the picture's: a short frame of the
    do                                                  // NABU's (picStep's sync) runs the lines it misses at once.
        a8DoLine();
    while (a8Line != want);
    if (picY == 232)
        a8Sound(cpu);
    if (picY == 240)
    {
        bool due = PIC_DUE();
        picBorder = gtColbk >> 1;
        a8Frames++;
        if (due)
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_A8Frame();
#endif
    }
    if (picY == 0)
        a8Frame(cpu);
#ifdef A8_5200
    else if ((picY & 63) == 0)
        a52Repeat();
#endif
#ifdef A8_FUJI
    if ((picY & 63) == 32 && (piaPactl & 0x81) == 0x01 && !a8NetWait && a8NetProceed())
    {
        piaPactl |= 0x80;
        a8Irq();
    }
#endif
}

#ifndef NABU_HOST
void A8_HOT NabuA8_Run(t_Z80CPU *cpu)
{
    NabuA8_Line(cpu);
    picPace();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
static const uint16_t a8Rgb[128] = {
    0x000, 0x333, 0x555, 0x777, 0x888, 0xAAA, 0xCCC, 0xEEE, 0x220, 0x430, 0x650, 0x870, 0x992, 0xBB4, 0xDD6, 0xFF8,
    0x310, 0x520, 0x740, 0x962, 0xB83, 0xDA5, 0xFC7, 0xFE9, 0x400, 0x610, 0x832, 0xA54, 0xC76, 0xE98, 0xFBA, 0xFDC,
    0x502, 0x713, 0x835, 0xA47, 0xC69, 0xE8B, 0xFAD, 0xFCF, 0x404, 0x606, 0x828, 0xA4A, 0xC6C, 0xD8E, 0xFAF, 0xFCF,
    0x307, 0x518, 0x73A, 0x84C, 0xA6E, 0xC8F, 0xEAF, 0xFCF, 0x108, 0x319, 0x53B, 0x75D, 0x97F, 0xB9F, 0xCBF, 0xEDF,
    0x007, 0x129, 0x34B, 0x56D, 0x78F, 0x9AF, 0xBCF, 0xDEF, 0x015, 0x037, 0x259, 0x47B, 0x69D, 0x7BF, 0x9DF, 0xBFF,
    0x023, 0x045, 0x166, 0x388, 0x5AA, 0x7CC, 0x9EE, 0xAFF, 0x030, 0x051, 0x173, 0x395, 0x5B7, 0x7C9, 0x8EB, 0xAFD,
    0x030, 0x050, 0x271, 0x492, 0x5B4, 0x7D6, 0x9E8, 0xBFA, 0x030, 0x150, 0x370, 0x591, 0x7A2, 0x9C4, 0xBE6, 0xCF8,
    0x120, 0x340, 0x560, 0x780, 0x8A2, 0xAC4, 0xCD5, 0xEF7, 0x310, 0x430, 0x650, 0x871, 0xA92, 0xCB4, 0xEC6, 0xFE8,
};

// A trap (0x02) in the OS. The XL OS sums its ROM as it starts (C000: C002-CFFF and 5000-57FF; FFF8: D800-FFF7 and
// FFFA-FFFF, 16-bit sums of bytes) and goes to self-test if a sum is wrong: so the sum changes with the byte.
static void a8Patch(uint16_t at)
{
    uint8_t *b  = &a8Os[at - 0xC000];
    int      d  = 0x02 - *b;
    uint16_t sa = at < 0xD000 ? 0xC000 : 0xFFF8;
    uint8_t *s  = &a8Os[sa - 0xC000];
    uint16_t v  = (uint16_t)(s[0] | (s[1] << 8));
    if (*b == 0x02)
        return;
    *b = 0x02;
    v  = (uint16_t)(v + d);
    s[0] = (uint8_t)v;
    s[1] = (uint8_t)(v >> 8);
}

// The machine as it is turned on (RAM kept: false, as RESET does).
static void a8Power(bool cold)
{
    if (cold)
        memset(s6Ram, 0, sizeof(s6Ram));
#ifdef A8_FUJI
    a8NetWait = false;
    if (cold)
        a8NetReset();
#endif
#ifdef A8_5200
    a52Power(cold);
#endif
    piaPactl = piaPbctl = 0x3C;
    piaOrb = piaDdrb = 0xFF;                            // PORTB: the OS on, BASIC off till the OS says.
    piaDdrb = 0;
    piaDdra = piaOra = 0;
    a8CartBank = a8BobBank[0] = a8BobBank[1] = 0;
    a8WillOff  = false;
    a8Banks();
    sioTxT = sioRxT = 0;
    sioHoldFull = sioNeed = false;
    sioCmdLen = sioOutLen = sioOutPos = sioWant = 0;
    pkSerin = 0xFF;
    antDmactl = antChactl = antHscrol = antVscrol = antPmbase = antChbase = antNmien = antNmist = 0;
    antDl = antScan = 0;
    antInMode = antWaitVb = antPrevVs = false;
    memset(gtHposp, 0, 4); memset(gtHposm, 0, 4); memset(gtSizep, 0, 4); memset(gtGrafp, 0, 4);
    memset(gtColpm, 0, 4); memset(gtColpf, 0, 4);
    gtSizem = gtGrafm = gtColbk = gtPrior = gtVdelay = gtGractl = 0;
    gtWrite(30, 0);
    memset(gtConsolTime, 0, sizeof(gtConsolTime));
    memset(pkAudf, 0, 4); memset(pkAudc, 0, 4);
    pkAudctl = pkIrqen = pkIrq = pkSkctl = 0;
    pkKbcode = 0xFF;
    pkKeyTime = 0;
    pkTimers();
    a8OptionHold = a8WantBasic ? 0 : 180;
    a8SioSeen = false;
    xexLoading = false;
    a8WsyncNext = false;
    s6Cyc = 0;
    s6Irq = s6Nmi = s6NmiLine = s6Reset = false;
    s6ResetCpu();
}

#ifndef A8_5200
// A cartridge without a header: Williams' starts from its first bank (its vectors are there), an XEGS one from its last.
// Both can have them: then by how it switches (an indexed D5xx).
static bool a8IsWill(const uint8_t *f, uint32_t n)
{
    const uint8_t *l = f + n - 0x2000;
    if (f[0x1FFC] != 0 || f[0x1FFF] < 0x80 || f[0x1FFF] >= 0xC0)
        return false;
    if (l[0x1FFC] != 0 || l[0x1FFF] < 0x80 || l[0x1FFF] >= 0xC0)
        return true;
    for (uint32_t i = 0; i + 2 < n; i++)
        if (f[i + 2] == 0xD5 && f[i + 1] < 0x20 && (f[i] == 0x9D || f[i] == 0x99 || f[i] == 0xBD || f[i] == 0xB9))
            return true;
    return false;
}

// A .car's type: its 8K banks, 0 one it does not have.
static int a8CartKind(uint32_t type)
{
    static const struct { uint8_t type; uint8_t banks; } known[] = {
        { 1, 1 }, { 2, 2 }, { 12, 4 }, { 13, 8 }, { 14, 16 }, { 23, 32 }, { 24, 64 }, { 25, 128 },
        { 8, 8 }, { 22, 4 }, { 41, 16 }, { 42, 128 },                   // Williams', and AtariMax's.
    };
    for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if (known[i].type == type)
            return known[i].banks;
    return 0;
}

// Whether NabuA8_Start would take it, before what runs is given up: NULL, or why not.
static __attribute__((unused)) const char *a8Check(const char *name, const uint8_t *file, uint32_t size)
{
    int kind = NabuA8_Kind(name, file, size);
    if (kind == A8_NONE)
        return "Not an Atari disk or program";
    if (kind == A8_ATR && (file[5] << 8 | file[4]) != 128 && (file[5] << 8 | file[4]) != 256)
        return "Its sectors are not 128 or 256 bytes";
    if (kind == A8_CART && memcmp(file, "CART", 4) == 0)
    {
        uint32_t type = (uint32_t)((file[4] << 24) | (file[5] << 16) | (file[6] << 8) | file[7]);
        int      banks = a8CartKind(type);
        if (type == 18 ? size < 0xA010 : banks == 0 || size - 16 < (uint32_t)banks * 8192)
            return "A cartridge it does not have";
    }
    return NULL;
}

// The file is the cartridge's, or the disk's, or the program's. False: not one it can run (why says why).
static bool NabuA8_Start(t_Z80CPU *cpu, const uint8_t *roms, uint8_t *file, uint32_t size, const char *name, const char **why)
{
    memcpy(a8Os, roms + A8_OS_AT, sizeof(a8Os));
    memcpy(a8Bas, roms + A8_BASIC_AT, sizeof(a8Bas));
    a8HasBasic  = roms[A8_ROMS - 1] != 0;
    a8File      = file;
    a8FileSize  = size;
    a8Kind      = size > 0 ? NabuA8_Kind(name, file, size) : A8_NONE;
    a8CartBanks = 0;
    dskSecSize  = 128;
    dskHead     = 0;
    dskSectors  = 0;
    dskFull     = a8Bob = a8Will = false;
    *why = NULL;
    if (size > 0 && a8Kind == A8_NONE)
    {
        *why = "Not an Atari disk, program or cartridge:";
        return false;
    }
    if (a8Kind == A8_ATR)
    {
        dskSecSize = (uint16_t)(file[4] | (file[5] << 8));
        if (dskSecSize != 128 && dskSecSize != 256)
        {
            *why = "Its sectors are not 128 or 256 bytes:";
            return false;
        }
        dskHead = 16;
        uint32_t body = size - 16;
        dskFull    = dskSecSize == 256 && body % 256 == 0;
        dskSectors = dskSecSize == 128 || dskFull ? body / dskSecSize : body <= 384 ? body / 128 : 3 + (body - 384) / 256;
    }
    else if (a8Kind == A8_XFD)
        dskSectors = size / 128;
    else if (a8Kind == A8_CART)
    {
        uint32_t type = 0, at = 0, n = size;
        if (size >= 16 && memcmp(file, "CART", 4) == 0)
        {
            type = (uint32_t)((file[4] << 24) | (file[5] << 16) | (file[6] << 8) | file[7]);
            at = 16;
            n = size - 16;
            int banks = a8CartKind(type);
            if (type == 18 && n >= 0xA000)
                a8Bob = true;
            else if (banks == 0 || n < (uint32_t)banks * 8192)
            {
                *why = "A kind of cartridge it does not have:";
                return false;
            }
            a8CartBanks = banks;
            a8Will = type == 8 || type == 22 || type == 41 || type == 42;
        }
        else if (n == 0xA000)
            a8Bob = true;
        else
        {
            a8CartBanks = (int)(n / 8192);
            a8Will = a8CartBanks > 2 && a8IsWill(file, n);
        }
        memmove(file, file + at, n);
        a8FileSize = n;
        A8_LOG("NabuA8: cartridge type %u, %d banks", (unsigned)type, a8CartBanks);
    }
    a8WantBasic = a8Kind == A8_NONE && a8HasBasic;      // On its own: BASIC. A game: OPTION held, as it boots.

    // The traps: the OS's SIO routine (the JMP at SIOV goes to it), and RBLOKV (INIT goes back to the loader).
    a8SioAt = 0;
    if (a8Os[0xE459 - 0xC000] == 0x4C)
    {
        a8SioAt = (uint16_t)(a8Os[0xE45A - 0xC000] | (a8Os[0xE45B - 0xC000] << 8));
        if (a8SioAt >= 0xC000 && (a8SioAt < 0xD000 || a8SioAt >= 0xD800))
            a8Patch(a8SioAt);
        else
            a8SioAt = 0;
    }
    a8Patch(A8_XEX_BACK);
#else
// The BIOS is roms (2K); the cartridge is laid out as it is seen (a52Open), at file.
static bool NabuA8_Start(t_Z80CPU *cpu, const uint8_t *roms, uint8_t *file)
{
    memcpy(a8Os + 0x3000, roms, 0x800);
    memcpy(a8Os + 0x3800, roms, 0x800);
    a8File      = file;
    a8Kind      = A8_CART;
    a8SioAt     = 0;
#endif

    for (int i = 0; i < 256; i++)
        a8Sq[i] = (uint16_t)(i * 5 / 4);
    a8Line = A8_FIRST - 1;                              // The first line run is picY 0's.
    a8Frames = 0;
    a8Narrow = a8Swap = false;
    kSym = false;
    a8Joy[0] = a8Joy[1] = 0x0F;
#ifdef A8_5200
    a52Centre();
#endif
    gtTrig[0] = gtTrig[1] = gtTrig[2] = gtTrig[3] = 1;
    a8Power(true);

    memset(picBuf, 0, sizeof(picBuf));
    memset(picRgb, 0, sizeof(picRgb));
    for (int i = 0; i < 128; i++)
        picRgb[i] = a8Rgb[i];
    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = 24;                                     // A TMS9918A's 192 lines: the Atari's own 192.
    picTmsH   = 192;
#endif
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    picBorder  = 0;
    a8On       = true;
    f18Restore = true;
#ifndef A8_5200
    A8_LOG("NabuA8: %s, %u bytes, BASIC %s, SIO at %04X", a8Kind == A8_ATR ? "disk" : a8Kind == A8_XFD ? "disk (xfd)" :
           a8Kind == A8_XEX ? "program" : a8Kind == A8_CART ? "cartridge" : "nothing", (unsigned)size,
           a8WantBasic ? "on" : "off", a8SioAt);
#endif
    return true;
}

static __attribute__((unused)) void NabuA8_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    a8On = false;
}
