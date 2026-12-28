// NabuCrv.c - the VTech CreatiVision (Wizzard, FunVision, Rameses, VZ 2000) for the NABU picoZ80 (creativision.c: its plugin).
//   A 6502 at 2 MHz (m6502.inl), 1K of RAM, the 6821 (its two controllers, which are its keyboard too, and the way to the
//   sound chip), an SN76489 as the NABU's AY has it, and cartridges of 4K to 18K.
//   Its video chip is the NABU's own, a TMS9918. Its VRAM is kept here too, so that reading it costs nothing; what is
//   written goes to the VDP as the CreatiVision would write it, at its pace (as NabuTi.c does it).
//   What the hardware does is from MAME's vtech/crvision.cpp, bus/crvision/rom.cpp and machine/6821pia.cpp
//   (BSD-3-Clause: Wilbert Pol, Curt Coder, Fabio Priuli, Aaron Giles; LICENSE.mame), but the sound chip: it only takes what
//   is written with the 6821's strobe (CB2), so there is no noise from the keyboard's scan.
//   Not here: cassettes, the printer.
//   Defined CV_BARE it is the machine alone (a test's).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#ifndef CV_BARE
#include "napp_fw.h"
#endif
#include "NabuZip.inl"

#if defined(__arm__)
#define CV_HOT          __attribute__((section(".time_critical.crv")))
#else
#define CV_HOT
#endif
#ifndef CV_LOG
#define CV_LOG(...)     ((void)0)
#endif

#define CV_LINES        262
#define CV_FRAME_US     16688u                          // The NABU's VDP: 59.92 Hz.

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static uint8_t        cvRam[0x400];
static uint8_t        cvBios[0x800], cvCart[0x4800];
static uint8_t        cvNone[0x800];                    // FF: no ROM there.
static const uint8_t *cvPage[32];                       // By 2K; NULL: a device's, or nothing.
static uint32_t       cvCartSize, cvCrc;
static bool           cvOn, cvBasic;
static uint32_t       cvFrames;
static int            cvY;
static uint32_t       cvPart;                           // Of a cycle, that a line has more than 127.

static uint8_t        cvVram[0x4000], cvVReg[8];
static uint16_t       cvVA;                             // Where the program is.
static uint8_t        cvVBuf, cvVSt;
static bool           cvVHalf;
static uint32_t       cvVWrites;

static uint8_t        pOut[2], pDdr[2], pCtl[2];        // The 6821: A the keyboard's rows, B its columns and the sound chip.
static bool           pReady, pFlag;                    // The sound chip's READY (CB1), and that it came.
static int32_t        pReadyAt;
static uint32_t       cvScans;                          // Times that the keyboard was read.

static uint8_t        inRow[4] = { 0xFF, 0xFF, 0xFF, 0xFF };    // What each row pulls low: controller 1's stick, its keys, controller 2's.

static uint32_t       cvChoose;                         // The picture in which the BIOS last showed the game's number to choose (FE9C, or FFA1), + 1.

static uint8_t cvRd(uint16_t a);
static void    cvWr(uint16_t a, uint8_t v);
#define S6_HOT          CV_HOT
#define S6_RD(a)        cvRd(a)
#define S6_WR(a, v)     cvWr(a, v)
#define S6_MORE
#define S6_STEP()       do { if (s6PC >= 0xFE9C && (s6PC == 0xFE9C || s6PC == 0xFFA1)) cvChoose = cvFrames + 1; } while (0)
#define s6Ram           cvRam
#include "m6502.inl"

// What the driver (or a test) does with the video and the sound chip.
static void cvVData(uint16_t a, uint8_t b);
static void cvVSet(uint8_t reg, uint8_t b);
static void cvSn(uint8_t b);
static uint32_t cvSounds;                               // Bytes to the sound chip.

static inline void cvIrq(void)
{
    s6Irq = (cvVSt & 0x80) && (cvVReg[1] & 0x20);
}

// "GAME OVER" at a - 8, in letters of any place in the character set.
static uint32_t cvOverAt;                               // The picture it was written in, + 1; 0: it was not.
static uint16_t cvOver;
static bool cvOverThere(uint16_t a)
{
    static const char is[] = "GAMEOVER";
    uint8_t g = cvVram[(a - 8) & 0x3FFF];
    for (int i = 0; i < 8; i++)
        if ((uint8_t)(cvVram[(a - 8 + i + (i > 3)) & 0x3FFF] - g) != (uint8_t)(is[i] - 'G'))
            return false;
    return true;
}
static void cvIsOver(uint16_t a)
{
    if (cvOverThere(a))
    {
        cvOver   = a;
        cvOverAt = cvFrames + 1;
    }
}

static uint8_t CV_HOT cvVRead(bool status)
{
    cvVHalf = false;
    if (status)
    {
        uint8_t s = cvVSt;
        cvVSt &= 0x1F;
        cvIrq();
        return s;
    }
    uint8_t r = cvVBuf;
    cvVBuf = cvVram[cvVA];
    cvVA   = (cvVA + 1) & 0x3FFF;
    return r;
}

static void CV_HOT cvVWrite(bool ctl, uint8_t b)
{
    if (!ctl)
    {
        cvVHalf      = false;
        cvVram[cvVA] = cvVBuf = b;
        cvVData(cvVA, b);
        if ((uint8_t)(b - cvVram[(cvVA - 1) & 0x3FFF]) == 'R' - 'E')
            cvIsOver(cvVA);
        cvVA = (cvVA + 1) & 0x3FFF;
        return;
    }
    if (!cvVHalf)
    {
        cvVHalf = true;
        cvVA    = (cvVA & 0x3F00) | b;
        return;
    }
    cvVHalf = false;
    uint8_t low = (uint8_t)cvVA;
    cvVA = (uint16_t)(((b & 0x3F) << 8) | low);
    if (b & 0x80)                                       // Eight registers, whatever the number.
    {
        cvVReg[b & 7] = low;
        cvVSet(b & 7, low);
        cvIrq();
    }
    else if (!(b & 0x40))                               // To read: the VDP reads ahead.
    {
        cvVBuf = cvVram[cvVA];
        cvVA   = (cvVA + 1) & 0x3FFF;
    }
}

// The 6821
static inline void cvReady(void)                        // The sound chip has taken its byte: 32 clocks after.
{
    if (!pReady && s6Cyc - pReadyAt >= 0)
    {
        pReady = true;
        if (pCtl[1] & 2)
            pFlag = true;
    }
}

static uint8_t CV_HOT cvKeys(void)
{
    uint8_t rows = (uint8_t)(pOut[0] | ~pDdr[0]), v = 0xFF;
    for (int i = 0; i < 4; i++)
        if (!((rows >> i) & 1))
            v &= inRow[i];
    cvScans++;
    return v;
}

static uint8_t CV_HOT cvPiaRd(int reg)
{
    int n = reg >> 1;
    if (reg & 1)
    {
        cvReady();
        return (uint8_t)(pCtl[n] | (n == 1 && pFlag ? 0x80 : 0));
    }
    if (!(pCtl[n] & 4))
        return pDdr[n];
    if (n == 0)
        return (uint8_t)((pOut[0] & pDdr[0]) | ~pDdr[0]);
    cvReady();
    pFlag = false;
    return pDdr[1] == 0xFF ? pOut[1] : (uint8_t)((pOut[1] & pDdr[1]) | (cvKeys() & ~pDdr[1]));
}

static void CV_HOT cvPiaWr(int reg, uint8_t v)
{
    int n = reg >> 1;
    if (reg & 1)
    {
        if (n == 1)
        {
            cvReady();
            if ((v & 0x38) == 0x30 && (pCtl[1] & 0x38) != 0x30)     // CB2 set low by hand: a strobe too.
            {
                cvSounds++, cvSn((uint8_t)(pOut[1] | ~pDdr[1]));
                pReady   = false;
                pReadyAt = s6Cyc + 32;
            }
        }
        pCtl[n] = v & 0x3F;
        return;
    }
    if (!(pCtl[n] & 4))
    {
        pDdr[n] = v;
        return;
    }
    pOut[n] = v;
    if (n == 1 && (pCtl[1] & 0x30) == 0x20)             // CB2 is its strobe.
    {
        cvReady();
        cvSounds++, cvSn((uint8_t)(v | ~pDdr[1]));
        if (pReady && !(pCtl[1] & 2))
            pFlag = true;
        pReady   = false;
        pReadyAt = s6Cyc + 32;
    }
}

static uint8_t CV_HOT cvRd(uint16_t a)
{
    const uint8_t *p = cvPage[a >> 11];
    if (p != NULL)
        return p[a & 0x7FF];
    switch (a >> 12)
    {
        case 0:  return cvRam[a & 0x3FF];
        case 1:  return cvPiaRd(a & 3);
        case 2:  return cvVRead(a & 1);
        default: return 0;
    }
}

static void CV_HOT cvWr(uint16_t a, uint8_t v)
{
    switch (a >> 12)
    {
        case 0:  cvRam[a & 0x3FF] = v; break;
        case 1:  cvPiaWr(a & 3, v); break;
        case 3:  cvVWrite(a & 1, v); break;
        default: break;
    }
}

// A line: 127.39 cycles of 2 MHz.
static void CV_HOT cvLine(void)
{
    static int32_t until;
    if (cvY == 0 && s6Cyc > 0x20000000)                 // Before it is too much.
    {
        cvReady();
        pReady    = pReady || pReadyAt < s6Cyc;
        until    -= s6Cyc;
        pReadyAt -= s6Cyc;
        s6Cyc     = 0;
    }
    if (until - s6Cyc > 10000 || until - s6Cyc < -10000)    // Just started.
        until = s6Cyc;
    cvPart += CV_FRAME_US * 2;
    until  += (int32_t)(cvPart / CV_LINES);
    cvPart %= CV_LINES;
    s6Run(until);
    if (++cvY == CV_LINES)
    {
        cvY = 0;
        cvFrames++;
    }
}

// The RESET key: the 6502's NMI. The BIOS goes on with the cartridge's game if it had started it before.
static void cvReset(void)
{
    s6Nmi    = true;
    cvOverAt = cvChoose = 0;
}

static void cvPower(void)
{
    memset(cvRam, 0, sizeof(cvRam));
    memset(cvVram, 0, sizeof(cvVram));
    memset(cvVReg, 0, sizeof(cvVReg));
    memset(pOut, 0, sizeof(pOut));
    memset(pDdr, 0, sizeof(pDdr));
    memset(pCtl, 0, sizeof(pCtl));
    cvVA = 0;
    cvVBuf = cvVSt = 0;
    cvVHalf = pFlag = false;
    pReady  = true;
    cvY = 0;
    cvFrames = cvVWrites = cvPart = cvChoose = cvOverAt = 0;
    s6Irq = s6NmiLine = s6Reset = false;
    s6Cyc = 0;
    s6ResetCpu();
}

// ---------------------------------------------------------------------------
// The cartridge
// ---------------------------------------------------------------------------
static uint32_t cvCrc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n-- > 0)
    {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

// Where its ROMs are, by its size (MAME's bus/crvision/rom.cpp).
static void cvMap(void)
{
    const uint8_t *c = cvCart;
    memset(cvNone, 0xFF, sizeof(cvNone));
    memset(cvPage, 0, sizeof(cvPage));
    cvPage[31] = cvBios;
    for (int i = 0; i < 8; i++)                         // 4000-7FFF
    {
        const uint8_t *p = cvNone;
        if (cvCartSize == 0x2800)       p = c + 0x2000;
        else if (cvCartSize == 0x3000)  p = c + 0x2000 + (i & 1) * 0x800;
        else if (cvCartSize == 0x4800)  p = c + 0x4000;
        cvPage[8 + i] = p;
    }
    for (int i = 0; i < 8; i++)                         // 8000-BFFF
    {
        const uint8_t *p = cvNone;
        uint32_t       at = (uint32_t)i * 0x800;
        if (cvCartSize >= 0x4000)       p = c + (at ^ 0x2000);
        else if (cvCartSize >= 0x2000)  p = c + (at & 0x1FFF);
        else if (at & 0x1000)           p = c + (at & 0xFFF);
        else if (cvCartSize == 0x1800)  p = c + 0x1000;
        cvPage[16 + i] = p;
    }
}

// What is the rest of two sets of MAME's that only have what another has not: that one's file, and where its part goes.
static const struct { uint32_t crc, want, size; const char *zip; bool first; } cvParts[] = {
    { 0x62C6B8E0u, 0x5D2E1C6Eu, 0x2000, "locomot.zip", true },
    { 0xBFA874CDu, 0x42D5BE57u, 0x1000, "tennis.zip", false }
};

static int cvNameCmp(const uint8_t *a, const uint8_t *b)
{
    int la = a[28] | (a[29] << 8), lb = b[28] | (b[29] << 8), c = memcmp(a + 46, b + 46, (size_t)(la < lb ? la : lb));
    return c != 0 ? c : la - lb;
}

// The cartridge from a file of size bytes: it, or a zip of its ROMs, the larger ones first, then by their names.
// more: the name of another zip that is needed as well, and part which of cvParts it is.
static const char *cvOpen(uint8_t *file, uint32_t size, const char **more, int *part)
{
    uint32_t have = 0;
    *more = NULL;
    memset(cvCart, 0xFF, sizeof(cvCart));
    cvCartSize = 0;
    if (size > 30 && zip32(file) == 0x04034B50)
    {
        int            files = 0;
        const uint8_t *dir = zipDir(file, size, &files), *was = NULL;
        for (;;)
        {
            const uint8_t *d = dir, *best = NULL;
            for (int i = 0; d != NULL && i < files && d + 46 <= file + size && zip32(d) == 0x02014B50; i++)
            {
                uint32_t n = zip32(d + 24);
                int      len = d[28] | (d[29] << 8);
                #define CV_AFTER(a, b)  (zip32((a) + 24) != zip32((b) + 24) ? zip32((a) + 24) < zip32((b) + 24) : cvNameCmp(a, b) > 0)
                if ((n == 0x800 || n == 0x1000 || (n >= 0x1800 && n <= 0x4800)) && d + 46 + len <= file + size && (was == NULL || CV_AFTER(d, was)) && (best == NULL || CV_AFTER(best, d)))
                    best = d;
                d += 46 + len + (d[30] | (d[31] << 8)) + (d[32] | (d[33] << 8));
            }
            if (best == NULL)
                break;
            uint32_t n = zip32(best + 24);
            char     name[64];
            int      len = best[28] | (best[29] << 8);
            if (have + n > sizeof(cvCart))
                return "Too much for a cartridge:";
            snprintf(name, sizeof(name), "%.*s", len, (const char *)best + 46);
            if (!zipRead(file, size, name, zip32(best + 16), cvCart + have, n))
                return "Cannot unpack it:";
            for (int i = 0; have == 0 && i < 2; i++)
                if (zip32(best + 16) == cvParts[i].crc)
                {
                    *more = cvParts[i].zip;
                    *part = i;
                }
            have += n;
            was   = best;
        }
        if (have == 0)
            return "No CreatiVision cartridge in it:";
        if (have > 0x1000)
            *more = NULL;
    }
    else
    {
        if (size < 0x800 || size > sizeof(cvCart))
            return "Not a CreatiVision cartridge:";
        memcpy(cvCart, file, size);
        have = size;
    }
    cvCartSize = have;
    return NULL;
}

static const char *cvOpenMore(const uint8_t *zip, uint32_t size, int part)
{
    uint32_t n = cvParts[part].size;
    if (cvParts[part].first)
        memmove(cvCart + n, cvCart, 0x1000);
    if (!zipRead(zip, size, "", cvParts[part].want, cvCart + (cvParts[part].first ? 0 : 0x1000), n))
        return "Its other half is not in";
    cvCartSize = n + 0x1000;
    return NULL;
}

static const char *cvReadyCart(void)                    // Sizes that are not one of theirs: the next one.
{
    static const uint16_t sizes[] = { 0x1000, 0x1800, 0x2000, 0x2800, 0x3000, 0x4000, 0x4800 };
    if (cvCartSize == 0x800)
        memcpy(cvCart + 0x800, cvCart, 0x800);
    for (int i = 0; i < 7; i++)
        if (cvCartSize <= sizes[i])
        {
            cvCartSize = sizes[i];
            break;
        }
    cvMap();
    if (cvRd(0xBFFD) < 0x40 || cvRd(0xBFFD) == 0xFF)    // Its start: its own, or the BIOS (F808).
        return "Not a CreatiVision cartridge:";
    cvCrc   = cvCrc32(cvCart, cvCartSize);
    cvBasic = cvRd(0xBFE2) == 0x98 && cvCartSize == 0x3000 && cvRd(0xBFE8) == 0x00 && cvRd(0xBFE9) == 0x72;
    CV_LOG("CreatiVision: cartridge %u bytes, crc %08x%s", (unsigned)cvCartSize, (unsigned)cvCrc, cvBasic ? ", BASIC" : "");
    return NULL;
}

// ---------------------------------------------------------------------------
// The controllers and the keyboard
// ---------------------------------------------------------------------------
#define CV_UP           1
#define CV_DOWN         2
#define CV_LEFT         4
#define CV_RIGHT        8
#define CV_B1           16
#define CV_B2           32
// The stick's pads as the BIOS knows them (FBB2): up is bit 3, right 2, down 1, left 5; between them three.
static const uint8_t cvPads[16] = { 0, 0x08, 0x02, 0, 0x20, 0x38, 0x62, 0x20, 0x04, 0x4C, 0x07, 0x04, 0, 0x08, 0x02, 0 };

// The keys: the row (0-3) and the two columns it pulls low, and what SHIFT makes of it.
static const struct { char is, shifted; uint8_t row, columns; } cvKey[] = {
    { '1', '!', 0, 0x0C }, { ' ', 0, 2, 0x0C },
    { 'F', 0, 1, 0x03 }, { 'G', 0, 1, 0x05 }, { 8, 0, 1, 0x09 }, { 'A', 0, 1, 0x11 }, { 'S', 0, 1, 0x21 }, { 'D', 0, 1, 0x41 },
    { 'B', 0, 1, 0x06 }, { 'Z', 0, 1, 0x0A }, { 'X', 0, 1, 0x12 }, { 'C', 0, 1, 0x22 }, { 'V', 0, 1, 0x42 },
    { 'W', 0, 1, 0x0C }, { 'E', 0, 1, 0x14 }, { 'R', 0, 1, 0x24 }, { 'T', 0, 1, 0x44 },
    { 'Q', 0, 1, 0x18 }, { '4', '$', 1, 0x28 }, { '5', '%', 1, 0x48 }, { '2', '"', 1, 0x30 }, { '6', '&', 1, 0x50 }, { '3', '#', 1, 0x60 },
    { 'U', 0, 3, 0x03 }, { 'Y', 0, 3, 0x05 }, { '\r', 0, 3, 0x09 }, { 'P', 0, 3, 0x11 }, { 'O', 0, 3, 0x21 }, { 'I', 0, 3, 0x41 },
    { '7', '\'', 3, 0x06 }, { ':', '*', 3, 0x0A }, { '0', '@', 3, 0x12 }, { '9', ')', 3, 0x22 }, { '8', '(', 3, 0x42 },
    { 'L', 0, 3, 0x0C }, { 'K', 0, 3, 0x14 }, { 'J', 0, 3, 0x24 }, { 'H', 0, 3, 0x44 },
    { ';', '+', 3, 0x18 }, { ',', '<', 3, 0x28 }, { 'M', 0, 3, 0x48 }, { '/', '?', 3, 0x30 }, { 'N', 0, 3, 0x50 }, { '.', '>', 3, 0x60 },
    { '-', '=', 3, 0x80 }, { '\t', 0, 2, 0x80 }
};
static uint8_t  kLow[4];                                // What the key that is typed pulls low.
static uint8_t  kPhase, kFor, kSeen;                    // 1 down, 2 up; its pictures, and those in which it was looked for.
static uint32_t kScans;

static bool cvType(uint8_t b)                           // A key is typed: true if there is one.
{
    uint8_t low[4] = { 0, 0, 0, 0 };
    bool    ctrl = b < 0x20 && b != 8 && b != 9 && b != 13 && b != 0;
    if (b == 0x7F)
        b = 8;
    if (ctrl)
        b = (uint8_t)(b + 0x40);
    if (b >= 'a' && b <= 'z')
        b = (uint8_t)(b - 32);
    for (unsigned i = 0; i < sizeof(cvKey) / sizeof(cvKey[0]); i++)
        if (b == (uint8_t)cvKey[i].is || (cvKey[i].shifted != 0 && b == (uint8_t)cvKey[i].shifted))
        {
            low[cvKey[i].row] = cvKey[i].columns;
            if (b != (uint8_t)cvKey[i].is)
                low[1] |= 0x80;
            if (ctrl)
                low[0] |= 0x80;
            memcpy(kLow, low, sizeof(kLow));
            kPhase = 1;
            kFor = kSeen = 0;
            return true;
        }
    return false;
}

static void cvKeyFrame(void)                            // Once in a picture: until it was seen, then up until that was.
{
    if (kPhase != 0)
    {
        kFor++;
        kSeen += cvScans != kScans;
        if (kPhase == 1 && ((kFor >= 4 && kSeen >= 4) || kFor > 60))
        {
            memset(kLow, 0, sizeof(kLow));
            kPhase = 2;
            kFor = kSeen = 0;
        }
        else if (kPhase == 2 && ((kFor >= 3 && kSeen >= 3) || kFor > 30))
            kPhase = 0;
    }
    kScans = cvScans;
}

static void cvInput(uint8_t one, uint8_t two)           // The sticks, and the key: to the rows.
{
    inRow[0] = (uint8_t)~(cvPads[one & 15] | (one & CV_B2 ? 0x80 : 0) | kLow[0]);
    inRow[1] = (uint8_t)~((one & CV_B1 ? 0x80 : 0) | kLow[1]);
    inRow[2] = (uint8_t)~(cvPads[two & 15] | (two & CV_B2 ? 0x80 : 0) | kLow[2]);
    inRow[3] = (uint8_t)~((two & CV_B1 ? 0x80 : 0) | kLow[3]);
}

// A game needs the console's RESET, then a letter key to start (its buttons choose which game), and RESET again when it is
// over. So that a joystick will do, controller 1's button is those keys while it is not played.
enum { CV_TITLE = 0, CV_CHOOSE, CV_PLAY };
static uint8_t  cvStage;
static bool     cvEasy = true, cvPlain;                 // cvPlain: a cartridge that does it in another way.
static bool     cvStraight;                             // RESET starts it.
static bool     cvPinball;
static uint8_t  cvWas, cvMask, cvNext;                  // The stick before; what is not to be seen until it is let go; the button's pictures.
static uint32_t cvWaits;                                // Pictures in a row in which the game wants its number, though it is played: it is over.
static uint32_t cvStill, cvStillV, cvChord;             // Pictures without anything new to see or hear; of fire and down.

static void cvKind(void)                                // After the cartridge is there.
{
    cvPlain    = cvBasic || cvCrc == 0x15D07B96u || cvCrc == 0x1E4E0B4Bu || cvCrc == 0xF8383D33u;   // Hapmon, Manhole, Music Maker.
    cvStraight = cvCrc == 0xAFB482AEu || cvCrc == 0x48E7E8B8u || cvCrc == 0x14179570u;              // Chopper Rescue.
    cvPinball  = cvCrc == 0xD03C0603u || cvCrc == 0xCF7BDFC2u;
    cvStage    = CV_TITLE;
}

static void cvResetKey(void)
{
    cvReset();
    cvStage = cvStraight ? CV_PLAY : CV_CHOOSE;
    cvStill = cvChord = cvWaits = 0;
    memset(kLow, 0, sizeof(kLow));
    kPhase = 0;
}

static uint8_t cvPlayer(uint8_t now)                    // Controller 1 as it is, to what the game gets.
{
    uint8_t new = (uint8_t)(now & ~cvWas);
    cvWas   = now;
    cvMask &= now;
    if (cvVWrites + cvSounds != cvStillV)
        cvStill = 0;
    else
        cvStill++;
    cvStillV = cvVWrites + cvSounds;
    if (cvNext != 0)
        cvNext--;
    cvWaits = cvStage == CV_PLAY && cvChoose != 0 && cvFrames + 1 - cvChoose < 8 ? cvWaits + 1 : 0;
    if (cvWaits > 120)
        cvStage = CV_CHOOSE;
    if (cvEasy && !cvPlain)
    {
        bool over = cvStage == CV_PLAY && (cvStill > 240 || (cvOverAt != 0 && cvFrames - cvOverAt > 180 && cvOverThere(cvOver)));
        cvChord = (now & (CV_B1 | CV_B2)) && (now & 15) == CV_DOWN ? cvChord + 1 : 0;
        if (((new & (CV_B1 | CV_B2)) && (cvStage == CV_TITLE || over)) || cvChord == 180)
        {
            cvResetKey();
            cvMask = now;
        }
        else if (cvStage == CV_CHOOSE)
        {
            if ((new & (CV_B1 | CV_B2)) && kPhase == 0)
            {
                cvType('R');
                cvStage = CV_PLAY;
                cvMask  = now;
            }
            else if (new & 15)
                cvNext = 8;                             // The next game's number: its button.
            return cvNext > 2 ? CV_B1 : 0;
        }
    }
    now &= (uint8_t)~cvMask;
    if (cvPinball)                                      // Its flippers are the buttons, its plunger a key.
    {
        if (now & CV_DOWN)
            kLow[1] |= 0x24;
        else if (kPhase == 0)
            kLow[1] = 0;
        now = (uint8_t)((now & (CV_B1 | CV_B2)) | (now & CV_LEFT ? CV_B1 : 0) | (now & CV_RIGHT ? CV_B2 : 0));
    }
    return now;
}

#ifndef CV_BARE
// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_CrvFrame(void);

static t_Z80CPU  *cvCpu;
static uint16_t   vReal;                                // Where the VDP is (0xFFFF: not known).
static int        vSince;                               // Lines since its picture's end.
static int        cvFire;                               // The joystick's button: 0 button 1, 1 button 2, 2 both.
static uint8_t    cvHeld, cvSpace, cvSecond;            // E0-E7 held; pictures that the space bar's, a second button's are down.
static bool       cvQuiet;
#ifndef NABU_HOST
static bool       cvFast;                               // An F18A: no need to wait.
static uint64_t   cvBase, cvLineAt, vLast, vBlankAt;
static uint32_t   cvBaseLine;
static int32_t    cvLineCyc;
#endif

static inline void CV_HOT vWait(uint32_t gap)
{
#ifndef NABU_HOST
    if (cvFast)
        return;
    uint64_t due = cvLineAt + (uint32_t)((s6Cyc - cvLineCyc) / 2), now = time_us_64();
    if (gap > 3 && (!(cvVReg[1] & 0x40) || now - vBlankAt < 4000))      // Blank: it takes them quicker.
        gap = 3;
    if (due < vLast + gap)
        due = vLast + gap;
    while ((now = time_us_64()) < due)
        tight_loop_contents();
    vLast = now;
#else
    (void)gap;
#endif
}

static void CV_HOT vCtl(uint8_t b)
{
    vWait(2);
    (void)NabuPC_VDP(cvCpu, false, NABU_IO_VDP_CTRL, b);
}

static void CV_HOT cvVData(uint16_t a, uint8_t b)
{
    if (vReal != a)
    {
        vCtl((uint8_t)a);
        vCtl((uint8_t)((a >> 8) | 0x40));
    }
    vWait(8);
    (void)NabuPC_VDP(cvCpu, false, NABU_IO_VDP_DATA, b);
    vReal = (a + 1) & 0x3FFF;
    cvVWrites++;
}

static void CV_HOT cvVSet(uint8_t reg, uint8_t b)       // The VDP is told, but not to interrupt, nor to show another's picture.
{
    vCtl(reg == 1 ? (uint8_t)(b & ~0x20) : reg == 0 ? (uint8_t)(b & 2) : b);
    vCtl((uint8_t)(0x80 | reg));
    vReal = 0xFFFF;
}

static void CV_HOT vPoll(void)                          // Its status: the picture's end, the sprites.
{
    uint8_t s = NabuPC_VDP(cvCpu, true, NABU_IO_VDP_CTRL, 0);
    if (!(cvVSt & 0x40))
        cvVSt = (cvVSt & 0xE0) | (s & 0x1F);
    cvVSt |= s & 0x60;
    vSince++;
    if (((s & 0x80) && vSince > 40) || vSince > 272)    // (It can get lost, if it is read just as it comes.)
    {
        cvVSt |= 0x80;
        vSince = 0;
#ifndef NABU_HOST
        vBlankAt = time_us_64();
#endif
    }
    cvIrq();
}

// The SN76489 at 2 MHz, as the AY's: a period is 1.79 times as many of its clocks.
static uint16_t cvTone[3];
static void cvSound(void)
{
    uint8_t  mixer = 0x3F, level[3], noise = 0;
    uint16_t period[3];
    for (int i = 0; i < 3; i++)
    {
        level[i]  = snLevel[snVol[i]];
        period[i] = (uint16_t)(((cvTone[i] == 0 ? 1024u : cvTone[i]) * 1833u + 512) >> 10);
        if (cvTone[i] == 1)                             // Not to be heard.
            level[i] = 0;
        if (level[i] != 0)
            mixer &= (uint8_t)~(1 << i);
    }
    uint8_t vol = snLevel[snVol[3]];
    if (vol != 0)
    {
        unsigned rate = (snNoise & 3) == 3 ? period[2] : 29u << (snNoise & 3);
        int      ch   = -1;
        for (int i = 2; i >= 0 && ch < 0; i--)
            if (level[i] == 0)
                ch = i;
        if (ch >= 0)
        {
            level[ch] = vol;
            if (snNoise & 4)
                mixer &= (uint8_t)~(8 << ch);
            else                                        // Not noise but a low tone.
            {
                period[ch] = rate > 255 ? 4095 : (uint16_t)(rate * 16);
                mixer &= (uint8_t)~(1 << ch);
            }
        }
        else if (snNoise & 4)                           // With the quietest.
        {
            ch = level[1] < level[0] ? 1 : 0;
            if (level[2] < level[ch])
                ch = 2;
            if (vol > level[ch])
                level[ch] = vol;
            mixer &= (uint8_t)~(8 << ch);
        }
        noise = rate > 31 ? 31 : (uint8_t)rate;
    }
    for (int i = 0; i < 3; i++)
        if (level[i] != 0 && !cvQuiet)
        {
            NabuConsole_Psg(cvCpu, (uint8_t)(i * 2), (uint8_t)period[i]);
            NabuConsole_Psg(cvCpu, (uint8_t)(i * 2 + 1), (uint8_t)(period[i] >> 8));
        }
    if (vol != 0)
        NabuConsole_Psg(cvCpu, 6, noise);
    NabuConsole_Psg(cvCpu, 7, (uint8_t)(0x40 | mixer)); // The NABU's directions: A out, B in.
    for (int i = 0; i < 3; i++)
        NabuConsole_Psg(cvCpu, (uint8_t)(8 + i), cvQuiet ? 0 : level[i]);
}

static void cvSn(uint8_t b)
{
    if (b & 0x80)
        snLatch = (b >> 4) & 7;
    int ch = snLatch >> 1;
    if (snLatch & 1)
        snVol[ch] = b & 15;
    else if (ch == 3)
        snNoise = b & 7;
    else if (b & 0x80)
        cvTone[ch] = (uint16_t)((cvTone[ch] & 0x3F0) | (b & 15));
    else
        cvTone[ch] = (uint16_t)((cvTone[ch] & 15) | ((b & 0x3F) << 4));
    cvSound();
}

static uint8_t cvStick(int n)
{
    uint8_t s = nfwStick(n), fire = cvFire == 0 ? CV_B1 : cvFire == 1 ? CV_B2 : CV_B1 | CV_B2;
    return (uint8_t)((s & NFW_UP ? CV_UP : 0) | (s & NFW_DOWN ? CV_DOWN : 0) | (s & NFW_LEFT ? CV_LEFT : 0) | (s & NFW_RIGHT ? CV_RIGHT : 0) | (s & NFW_BTN_L ? fire : 0));
}

static void cvControls(t_Z80CPU *cpu)                   // Once in a picture.
{
    cvKeyFrame();
    while (kPhase == 0)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE8)
            cvHeld |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            cvHeld &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0x84)                             // A joystick's button 2, let go.
            cvSecond = 8;
        else if (b == 0xE9)                             // PAUSE: RESET.
            cvResetKey();
        else if (b == 0xEA)                             // TV/NABU: the menu.
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80)
        {
            if (cvEasy && !cvPlain && cvStage == CV_TITLE)
                cvResetKey();
            else if (!cvPlain && cvStage == CV_CHOOSE)
            {
                cvType(b == ' ' || b == '\r' || b == '1' ? 'R' : (uint8_t)b);
                cvStage = CV_PLAY;
            }
            else if (b == ' ' && !cvPlain)
                cvSpace = 8;
            else
                cvType((uint8_t)b);
        }
    }
    uint8_t k = cvHeld, one = cvStick(nfwSwap);         // Right left up down >>> <<< NO YES.
    one |= (uint8_t)((k & 4 ? CV_UP : 0) | (k & 8 ? CV_DOWN : 0) | (k & 2 ? CV_LEFT : 0) | (k & 1 ? CV_RIGHT : 0) | (k & 0x50 ? CV_B1 : 0) | (k & 0xA0 ? CV_B2 : 0));
    if (cvSpace != 0)
        cvSpace--, one |= CV_B1;
    if (cvSecond != 0)
        cvSecond--, one |= cvFire == 1 ? CV_B1 : CV_B2;
    one = cvPlayer(one);
    cvInput(one, cvStick(nfwSwap ^ 1));
#ifdef NABU_HOST
    NabuHost_CrvFrame();
#endif
}

void CV_HOT NabuCrv_Line(t_Z80CPU *cpu)
{
    if (!cvOn)
        return;
#ifndef NABU_HOST
    cvLineCyc = s6Cyc;
#endif
    cvLine();
    vPoll();
    if (cvY == 0)
        cvControls(cpu);
}

#ifndef NABU_HOST
void CV_HOT NabuCrv_Run(t_Z80CPU *cpu)
{
    cvLineAt = cvBase + (uint64_t)cvBaseLine * CV_FRAME_US / CV_LINES;
    NabuCrv_Line(cpu);
    cvBaseLine++;
    uint64_t now = time_us_64(), due = cvBase + (uint64_t)cvBaseLine * CV_FRAME_US / CV_LINES;
    if (now > due + 50000)                              // Too late to catch up.
    {
        cvBase     = now;
        cvBaseLine = 0;
    }
    while (time_us_64() < due)
        tight_loop_contents();
}
#endif

// The VDP again after something else had it (the menu).
static void cvRedraw(t_Z80CPU *cpu)
{
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x80);   // Blank meanwhile.
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x81);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x00);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x40);
    for (int i = 0; i < 0x4000; i++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, cvVram[i]);
    for (uint8_t r = 0; r < 8; r++)
        cvVSet(r, cvVReg[r]);
}

static void cvPause(bool on)
{
    cvQuiet = on;
    cvSound();
}

static void NabuCrv_Start(t_Z80CPU *cpu)
{
    cvCpu = cpu;
    cvPower();
    cvKind();
    memset(cvTone, 0, sizeof(cvTone));
    cvSound();
#ifndef NABU_HOST
    cvFast     = NabuF18A_Present(cpu);
    cvBase     = time_us_64();
    cvBaseLine = 0;
#endif
    cvRedraw(cpu);
    cvOn = true;
}
#endif
