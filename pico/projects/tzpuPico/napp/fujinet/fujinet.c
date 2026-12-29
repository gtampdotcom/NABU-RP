// fujinet.c - FujiNet's online games for an MSX, a ColecoVision and a Sega Master System on the NABU picoZ80, as a native
// program (.nap). The firmware runs their cartridges itself, but has no room for a network: here are the three machines with a
// FujiNet each (FcMsx.inl; the two consoles' cartridge mailbox, napp_fujimb.inl), and the lobby. Started by itself it asks for
// the system and shows its games; in the menu's plugins/ folder it opens .col, .sms and .rom in a folder named fujinet.
//   The Z80 is FcZ80.inl. An MSX's and a ColecoVision's VDP is the NABU's (FcTms.inl), a Master System's the firmware's
//   emulated one (NabuSega.c, napp_fw.h as the firmware). MSX: C-BIOS, 64K. ColecoVision: the user's coleco.rom.
//   Not here: what a FujiNet program does not have: MSX disks, SCC sound; the Super Game Module; Korean mappers.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#if defined(__arm__)
#define FC_HOT          __attribute__((section(".time_critical.fc")))
#else
#define FC_HOT
#endif

enum { FC_MSX, FC_COLECO, FC_SMS, FC_KINDS };
static int fcKind;
static const char *const fcNames[FC_KINDS] = { "MSX", "ColecoVision", "Sega Master System" };
static const char *const fcLobby[FC_KINDS] = { "msx", "coleco", "sms" };
static const char *const fcEnds[FC_KINDS]  = { ".rom", ".col", ".sms" };

static const char *fcCheck(const uint8_t *d, uint32_t n);
static bool fcWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, fcEnds[fcKind]) == 0;
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "FujiNet games"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          fcWant(n)
#define LB_KINDS
#define LB_PLATFORM         fcLobby[fcKind]
#define LB_MAX              0x80200
#define LB_CHECK(name, d, n) fcCheck(d, n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"

static uint8_t fcRam[0x10000];                          // What the Z80 sees, but for ROM in banks: that is the cartridge's.
#define MB_MEM              fcMail                      // A ColecoVision's window, 8000h; a Master System's B000h.
static uint8_t *fcMail = fcRam;
#define MB_DATA             (fcKind == FC_COLECO ? 0x7800 : 0x000)
#define MB_STATUS           (fcKind == FC_COLECO ? 0x7C00 : 0x400)
#define MB_STATUS_END       (MB_STATUS + 0xFC)
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_PROTO            1
#include "../napp_fujimb.inl"

// ---------------------------------------------------------------------------
// The Master System's VDP. Its own names: the firmware's is in the DLL too.
// ---------------------------------------------------------------------------
#define NabuSega_VDP        fcSegaVdp
#define NabuSega_Counter    fcSegaCounter
#define NabuSega_Line       fcSegaLine
#define NabuSega_Start      fcSegaStart
#define NabuSega_Stop       fcSegaStop
#define NabuHost_SegaFrame  fcSegaFrame
#ifdef NABU_HOST
void fcSegaFrame(void) { }
#endif
#include "../../src/drivers/NABU/NabuSega.c"

// ---------------------------------------------------------------------------
// The machines
// ---------------------------------------------------------------------------
static uint8_t *fcGet[64], *fcPut[64];                  // By 1K; NULL: fcSlowGet(), fcSlowPut().
static uint8_t  fcNone[0x400];                          // FFs.
static uint8_t *fcCart;
static uint32_t fcSize;
static bool     fcOn, fcPal;
static uint32_t fcFrames;
static int      fcY;
static uint8_t  fcBank[4], fcMapper;                    // The slots' banks. SMS: 3 the RAM's register; fcMapper 1: Codemasters. MSX: MS_x.
static uint8_t  fcPages;                                // ColecoVision: 0 32K, else its banks of 16K (a MegaCart) or 8K (FujiNet's own).
static uint8_t *fcMoreRam;                              // A Master System cartridge's, 32K.
static uint8_t  mxSlots, mxPortC, mxPsg, mxPsgReg[16];
static uint8_t  fcIo;                                   // ColecoVision: the keypad is read. SMS: port 3F.
#ifndef NABU_HOST
static uint64_t fcBase, fcLineAt;
static uint32_t fcBaseLine;
#endif

static uint8_t fcSlowGet(uint16_t a);
static void    fcSlowPut(uint16_t a, uint8_t v);
static uint8_t fcIn(uint16_t port);
static void    fcOut(uint16_t port, uint8_t v);
static void    fcTrap(uint8_t op);
static inline uint8_t fcRd(uint16_t a)
{
    const uint8_t *p = fcGet[a >> 10];
    return p != NULL ? p[a & 0x3FF] : fcSlowGet(a);
}
static inline void fcWr(uint16_t a, uint8_t v)
{
    uint8_t *p = fcPut[a >> 10];
    if (p != NULL)
        p[a & 0x3FF] = v;
    else
        fcSlowPut(a, v);
}
#define Z_HOT               FC_HOT
#define ZGET(a)             fcRd(a)
#define ZPUT(a, v)          fcWr(a, v)
#define ZIN(p)              (z.t += 4, fcIn(p))
#define ZOUT(p, v)          (z.t += 4, fcOut(p, v))
#define ZACK()              0xFF
#define ZTRAP(op)           fcTrap(op)
#define ZM1                 fcM1
static int fcM1;                                        // An MSX's opcodes take one more.
#include "FcZ80.inl"
#include "FcTms.inl"
#include "FcMsx.inl"
#include "drivers/NABU/NabuMsxBios.h"

enum { MS_PLAIN, MS_ASCII8, MS_ASCII16, MS_KONAMI, MS_SCC };

static void fcMap(uint32_t from, uint32_t to, const uint8_t *get, uint8_t *put)    // get, put: of from; NULL: slow.
{
    for (uint32_t a = from; a < to; a += 0x400)
    {
        fcGet[a >> 10] = get == NULL ? NULL : get == fcNone ? fcNone : (uint8_t *)get + (a - from);
        fcPut[a >> 10] = put == NULL ? NULL : put + (a - from);
    }
}

// MSX: slot 0 C-BIOS, 1 the cartridge, 2 the FujiNet's, 3 RAM. A cartridge's windows are 8K, from 4000h.
static void mxPage(int page)
{
    uint32_t at = (uint32_t)page * 0x4000;
    int      slot = (mxSlots >> (page * 2)) & 3;
    if (slot == 3)
        fcMap(at, at + 0x4000, fcRam + at, fcRam + at);
    else
        fcMap(at, at + 0x4000, fcNone, NULL);
    if (slot == 0 && page < 2)
        fcMap(at, at + 0x4000, msxBiosMain + at, NULL);
    if (slot == 0 && page == 2)
        fcMap(at, at + sizeof(msxBiosLogo) / 0x400 * 0x400, msxBiosLogo, NULL);
    if (slot == MU_SLOT && page == 1)
        fcMap(0x4000, 0x4400, muRom, NULL);
    if (slot != 1)
        return;
    uint32_t pages = (fcSize + 0x1FFF) / 0x2000;
    if (fcMapper == MS_PLAIN)
    {
        uint32_t base = fcCart[0] == 'A' && fcCart[1] == 'B' ? 0x4000 : 0;
        if (base != 0 && fcSize <= 0x4000 && fcCart[3] >= 0x80 && fcCart[3] < 0xC0)
            base = 0x8000;
        for (uint32_t a = at; a < at + 0x4000; a += 0x2000)
            if (a >= base && (a - base) / 0x2000 < pages)
                fcMap(a, a + 0x2000, fcCart + (a - base), NULL);
        return;
    }
    if (page == 1 || page == 2)
        for (int i = 0; i < 2; i++)
            fcMap(at + i * 0x2000u, at + (i + 1) * 0x2000u, fcCart + (fcBank[(page - 1) * 2 + i] % pages) * 0x2000u, NULL);
    if (mwOn && page == 2)
        fcMap(0xBC00, 0xC000, NULL, NULL);              // Its last four bytes are the FujiNet's.
}

static void mxMap(void)
{
    for (int i = 0; i < 4; i++)
        mxPage(i);
}

static void mxBank(uint16_t a, uint8_t v)               // A write to the cartridge: its mapper.
{
    int w = -1;
    switch (fcMapper)
    {
    case MS_ASCII8:
        if (a >= 0x6000 && a < 0x8000)
            w = (a >> 11) & 3;
        break;
    case MS_ASCII16:
        if ((a >= 0x6000 && a < 0x6800) || (a >= 0x7000 && a < 0x7800))
        {
            w = a < 0x7000 ? 0 : 2;
            fcBank[w + 1] = (uint8_t)(v * 2 + 1);
            v = (uint8_t)(v * 2);
        }
        break;
    case MS_KONAMI:
        if (a >= 0x6000 && a < 0xC000)
            w = (a >> 13) - 2;
        break;
    case MS_SCC:
        if (a >= 0x5000 && a < 0xC000 && (a & 0x1800) == 0x1000)
            w = (a >> 13) - 2;
        break;
    }
    if (w < 0)
        return;
    fcBank[w] = v;
    mxPage(1);
    mxPage(2);
}

static uint8_t mxGuess(const uint8_t *d, uint32_t n)    // By the addresses that it writes to (NabuMSX.c's).
{
    int a8 = 0, a16 = 0, kon = 0, scc = 0;
    if (n <= 0x8000 || (n <= 0x10000 && !(d[0] == 'A' && d[1] == 'B')))
        return MS_PLAIN;
    const char *p = strrchr(lbName, '[');               // The lobby's say it.
    if (p != NULL && strncasecmp(p, "[ascii8]", 8) == 0)
        return MS_ASCII8;
    if (p != NULL && strncasecmp(p, "[ascii16]", 9) == 0)
        return MS_ASCII16;
    for (uint32_t i = 0; i + 2 < n; i++)
    {
        if (d[i] != 0x32)
            continue;
        switch (d[i + 1] | (d[i + 2] << 8))
        {
        case 0x5000: case 0x9000: case 0xB000: scc++; break;
        case 0x4000: case 0x8000: case 0xA000: kon++; break;
        case 0x6800: case 0x7800: a8++; break;
        case 0x6000: a8++, a16++, kon++; break;
        case 0x7000: a8++, a16++, scc++; break;
        case 0x77FF: a16++; break;
        }
    }
    if (scc > kon && scc > a8 && scc > a16)
        return MS_SCC;
    if (kon > a8 && kon > a16)
        return MS_KONAMI;
    return a16 > a8 ? MS_ASCII16 : a8 > 0 ? MS_ASCII8 : n <= 0xC000 ? MS_PLAIN : MS_ASCII8;
}

// ColecoVision: the BIOS, 1K of RAM eight times, the cartridge. FujiNet's own banks: 8K at C000h.
static void cvMap(void)
{
    fcMap(0, 0x2000, fcRam, NULL);
    fcMap(0x2000, 0x6000, fcNone, NULL);
    for (uint32_t a = 0x6000; a < 0x8000; a += 0x400)
        fcMap(a, a + 0x400, fcRam + 0x6000, fcRam + 0x6000);
    fcMap(0x8000, 0x10000, fcRam + 0x8000, NULL);
    if (mbOn && fcPages != 0 && fcBank[0] != 0)
        fcMap(0xC000, 0xE000, fcCart + 0x6000 + fcBank[0] * 0x2000u, NULL);
    if (!mbOn && fcPages != 0)
    {
        fcMap(0x8000, 0xC000, fcCart + (fcPages - 1) * 0x4000u, NULL);
        fcMap(0xC000, 0x10000, fcCart + fcBank[0] * 0x4000u, NULL);
    }
    if (mbOn || fcPages != 0)
        fcMap(0xFC00, 0x10000, NULL, NULL);             // Reading there does something.
}

// Master System: Sega's mapper or Codemasters', and the FujiNet's 4K at B000h over them.
static void smMap(void)
{
    uint32_t banks = (fcSize + 0x3FFF) / 0x4000;
    for (uint32_t s = 0; s < 3; s++)
        fcMap(s * 0x4000, (s + 1) * 0x4000, fcCart + (fcBank[s] % banks) * 0x4000u, NULL);
    if (fcMapper == 0)
    {
        fcMap(0, 0x400, fcCart, NULL);
        if (fcBank[3] & 0x08)
        {
            uint8_t *r = fcMoreRam + ((fcBank[3] & 0x04) ? 0x4000 : 0);
            fcMap(0x8000, 0xC000, r, r);
        }
    }
    if (mbOn)
        fcMap(0xB000, 0xC000, fcRam + 0xB000, NULL);
    fcMap(0xC000, 0xE000, fcRam + 0xC000, fcRam + 0xC000);
    fcMap(0xE000, 0x10000, fcRam + 0xC000, fcRam + 0xC000);
    fcMap(0xFC00, 0x10000, fcRam + 0xDC00, NULL);
}

static uint8_t FC_HOT fcSlowGet(uint16_t a)
{
    if (fcKind == FC_MSX)
        return a == 0xBFFC || a == 0xBFFD ? mwGet(a) : fcCart[(fcBank[3] % ((fcSize + 0x1FFF) / 0x2000)) * 0x2000u + (a & 0x1FFF)];
    if (!mbOn)                                          // A MegaCart: the bank that is read from is switched first.
    {
        if (a >= 0xFFC0)
        {
            fcBank[0] = a & (fcPages - 1);
            cvMap();
        }
        return fcCart[fcBank[0] * 0x4000u + (a & 0x3FFF)];
    }
    static int armed = -1;                              // The register that the next read gives a value.
    int was = armed;
    armed = -1;
    if (a >= 0xFF00)
        mbTx((uint8_t)a);
    else if (a >= 0xFE00)
    {
        if (was >= 0)
            mbReg((uint8_t)was, (uint8_t)a);
    }
    else if (a >= 0xFD80)
    {
        if (fcPages != 0 && a - 0xFD80 < fcPages)
        {
            fcBank[0] = (uint8_t)(a - 0xFD80);
            cvMap();
        }
    }
    else if (a >= 0xFD00)
        armed = a & 0x7F;
    else
        armed = was;
    return fcRam[a];
}

static void FC_HOT fcSlowPut(uint16_t a, uint8_t v)
{
    if (fcKind == FC_MSX)
    {
        if (((mxSlots >> ((a >> 14) * 2)) & 3) != 1)
            return;
        if (mwOn && a == 0xBFFE)
            mwSend(v);
        else if (mwOn && a == 0xBFFF && v == 6)         // Back to its own list of games: this one's is in the menu.
            lbAsked = true;
        else
            mxBank(a, v);
        return;
    }
    if (fcKind != FC_SMS)
        return;
    if (a >= 0xFC00)
    {
        fcRam[a - 0x2000] = v;
        if (a >= 0xFFFC && fcMapper == 0)
        {
            fcBank[a == 0xFFFC ? 3 : a - 0xFFFD] = v;
            smMap();
        }
    }
    else if (mbOn && a >= 0xB000)
    {
        if (a >= 0xB700 && a < 0xB800)
            mbTx(v);
        else if (a >= 0xB500 && a < 0xB580)
            mbReg((uint8_t)a, v);
        else if (a == 0xB5FC)                           // Back to its own list of games: this one's is in the menu.
            lbAsked = true;
    }
    else if (fcMapper == 1 && (a & 0x3FFF) == 0 && a < 0xC000)
    {
        fcBank[a >> 14] = v;
        smMap();
    }
}

static void fcTrap(uint8_t op)
{
    if (fcKind != FC_MSX || z.pc < 0x4000 || z.pc >= 0x4400)
        return;
    if (op == 0xFC)
        muInit();
    else if (op == 0xFD)
        muExtbio();
    else if (op == 0xFE)
        muCall();
}

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
#define PD_UP       0x01
#define PD_DOWN     0x02
#define PD_LEFT     0x04
#define PD_RIGHT    0x08
#define PD_1        0x10
#define PD_2        0x20
static uint8_t  inPad[2], inHeld, inFire, inSecond;     // inHeld: the keyboard's E0-E7 that are down; pictures of a fire, a button 2.
static uint8_t  inRow[11];                              // The MSX's keys.
static uint8_t  inPadKey = 0xFF;                        // The ColecoVision's keypad.
static uint8_t  inKey = 0xFF, inShift, inTime;          // The key that is typed: a place in inRow, or the keypad's; its pictures: down to 3, up to 0.
static uint8_t  inQ[16], inQIn, inQOut;
static bool     inCursor;                               // An MSX: the joystick is the cursor keys and the space bar too.

static const uint8_t mxAscii[128] =                     // NabuMSX.c's: row and bit.
{
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 0x75,0x73,0xFF,0xFF,0xFF,0x77,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0x72,0xFF,0xFF,0xFF,0xFF,
    0x80,0x01,0x20,0x03,0x04,0x05,0x07,0x20, 0x11,0x00,0x10,0x13,0x22,0x12,0x23,0x24,
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07, 0x10,0x11,0x17,0x17,0x22,0x13,0x23,0x24,
    0x02,0x26,0x27,0x30,0x31,0x32,0x33,0x34, 0x35,0x36,0x37,0x40,0x41,0x42,0x43,0x44,
    0x45,0x46,0x47,0x50,0x51,0x52,0x53,0x54, 0x55,0x56,0x57,0x15,0x14,0x16,0x06,0x12,
    0x21,0x26,0x27,0x30,0x31,0x32,0x33,0x34, 0x35,0x36,0x37,0x40,0x41,0x42,0x43,0x44,
    0x45,0x46,0x47,0x50,0x51,0x52,0x53,0x54, 0x55,0x56,0x57,0x15,0x14,0x16,0x21,0x75,
};
static const char mxShifted[] = "!@#$%^&*()_+{}|:\"<>?~";
static const uint8_t mxSpecial[16] = { 0x87,0x84,0x85,0x86, 0x66,0x74,0xFF,0xFF, 0x67,0x65,0x76,0xFF, 0xFF,0xFF,0xFF,0xFF };
static const uint8_t cvKeypad[12]  = { 0x0A, 0x0D, 0x07, 0x0C, 0x02, 0x03, 0x0E, 0x05, 0x01, 0x0B, 0x09, 0x06 };   // 0-9 * #

static void inType(uint8_t b)                           // To be typed: ASCII, or F1-F5 as 1 to 5.
{
    if ((uint8_t)(inQIn - inQOut) < sizeof(inQ))
        inQ[inQIn++ % sizeof(inQ)] = b;
}

static bool inPress(uint8_t b)                          // One is pressed now: is it a key there?
{
    inShift = 0;
    inKey   = 0xFF;
    if (fcKind == FC_MSX)
    {
        inKey = b >= 1 && b <= 3 ? (uint8_t)(0x64 + b) : b == 4 || b == 5 ? (uint8_t)(0x6C + b) : mxAscii[b & 127];
        inShift = (b >= 'A' && b <= 'Z') || (b > ' ' && strchr(mxShifted, b) != NULL);
    }
    else if (fcKind == FC_COLECO)
        inKey = b >= '0' && b <= '9' ? cvKeypad[b - '0'] : b == '*' || b == '-' ? cvKeypad[10] : b == '#' || b == '=' ? cvKeypad[11] : 0xFF;
    inTime = inKey != 0xFF ? 9 : 0;
    return inKey != 0xFF;
}

static void inFrame(void)                               // Once in a picture.
{
    for (int b; (b = NabuConsole_Key()) >= 0;)
    {
        if (b >= 0xE0 && b < 0xE8)
            inHeld |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            inHeld &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0x84)                             // A joystick's button 2, let go.
            inSecond = 8;
        else if (b == 0xE8 && fcKind != FC_MSX)         // SYM.
            nfwSwap ^= 1;
        else if (b == 0xE9 && fcKind == FC_SMS)         // PAUSE.
            z.nmi = true;
        else if (b == 0xE9 && fcKind == FC_MSX)
            inType(1);
        else if (b == 0xE8)
            inType(3);
        else if (b < 0x80)
        {
            if (fcKind != FC_MSX && (b == ' ' || b == '\r'))
                inFire = 8;
            else
                inType((uint8_t)b);
        }
    }
    if (inTime > 0)
        inTime--;
    while (inTime == 0 && inQOut != inQIn && !inPress(inQ[inQOut++ % sizeof(inQ)]))
        ;
    if (inFire > 0)
        inFire--;
    if (inSecond > 0)
        inSecond--;
    uint8_t stick = 0;
    for (int n = 0; n < 2; n++)
    {
        uint8_t s = nfwStick(n ^ nfwSwap), v = 0;
        v |= (uint8_t)((s & NFW_UP ? PD_UP : 0) | (s & NFW_DOWN ? PD_DOWN : 0) | (s & NFW_LEFT ? PD_LEFT : 0) | (s & NFW_RIGHT ? PD_RIGHT : 0) | (s & NFW_BTN_L ? PD_1 : 0));
        if (n == 0)
        {
            stick = v;
            if (fcKind != FC_MSX)                       // Right left up down >>> <<< NO YES.
                v |= (uint8_t)((inHeld & 4 ? PD_UP : 0) | (inHeld & 8 ? PD_DOWN : 0) | (inHeld & 2 ? PD_LEFT : 0) | (inHeld & 1 ? PD_RIGHT : 0) |
                               (inHeld & 0xA0 ? PD_1 : 0) | (inHeld & 0x50 ? PD_2 : 0) | (inFire ? PD_1 : 0));
            else
                v |= (uint8_t)((inHeld & 0x80 ? PD_1 : 0) | (inHeld & 0x40 ? PD_2 : 0));
            if (inSecond)
                v |= PD_2;
        }
        inPad[n] = v;
    }
    memset(inRow, 0xFF, sizeof(inRow));
    inPadKey = 0xFF;
    bool down = inTime >= 3 && inKey != 0xFF;
    if (fcKind == FC_COLECO && down)
        inPadKey = inKey;
    if (fcKind != FC_MSX)
        return;
#define DOWN(k)     inRow[(k) >> 4] &= (uint8_t)~(1 << ((k) & 7))
    if (down)
        DOWN(inKey);
    if (down && inShift)
        DOWN(0x60);
    for (int i = 0; i < 8; i++)
        if (((inHeld >> i) & 1) && mxSpecial[i] != 0xFF)
            DOWN(mxSpecial[i]);
    if (inCursor)
    {
        if (stick & PD_UP)    DOWN(0x85);
        if (stick & PD_DOWN)  DOWN(0x86);
        if (stick & PD_LEFT)  DOWN(0x84);
        if (stick & PD_RIGHT) DOWN(0x87);
        if (stick & PD_1)     DOWN(0x80);
    }
}

static void inNone(void)
{
    inHeld = inFire = inSecond = inTime = 0;
    inQIn  = inQOut = 0;
    inKey  = inPadKey = 0xFF;
    inPad[0] = inPad[1] = 0;
    memset(inRow, 0xFF, sizeof(inRow));
}

// ---------------------------------------------------------------------------
// The ports
// ---------------------------------------------------------------------------
static uint8_t FC_HOT mxIn(uint8_t p)
{
    switch (p)
    {
    case 0x98: case 0x99:
        return tvRead(p & 1);
    case 0xA2:
        if (mxPsg == 14)
        {
            uint8_t v = inPad[(mxPsgReg[15] >> 6) & 1];
            return (uint8_t)(0x40 | (0x3F & ~v));       // Up, down, left, right, the two buttons.
        }
        return mxPsgReg[mxPsg];
    case 0xA8:
        return mxSlots;
    case 0xA9:
        return (mxPortC & 15) < 11 ? inRow[mxPortC & 15] : 0xFF;
    case 0xAA:
        return mxPortC;
    }
    return 0xFF;
}

static void mxPsgPut(uint8_t r, uint8_t v)
{
    if (r == 13)                                        // The envelope again, though it is the same.
        NabuConsole_PsgForget(13);
    if (r < 14)
        NabuConsole_Psg(&nfwCpu, r, r == 7 ? (uint8_t)((v & 0x3F) | 0x40) : v);     // The NABU's directions: A out, B in.
}

static void FC_HOT mxOut(uint8_t p, uint8_t v)
{
    switch (p)
    {
    case 0x98: case 0x99:
        tvWrite(p & 1, v);
        break;
    case 0xA0:
        mxPsg = v & 15;
        break;
    case 0xA1:
        mxPsgReg[mxPsg] = v;
        mxPsgPut(mxPsg, v);
        break;
    case 0xA8:
        if (v != mxSlots)
        {
            uint8_t was = mxSlots;
            mxSlots = v;
            for (int i = 0; i < 4; i++)
                if (((was ^ v) >> (i * 2)) & 3)
                    mxPage(i);
        }
        break;
    case 0xAA:
        mxPortC = v;
        break;
    case 0xAB:
        if (!(v & 0x80))
        {
            uint8_t bit = (uint8_t)(1 << ((v >> 1) & 7));
            mxPortC = (v & 1) ? (uint8_t)(mxPortC | bit) : (uint8_t)(mxPortC & ~bit);
        }
        break;
    }
}

static uint8_t cvPad(int n)
{
    uint8_t p = inPad[n], v = 0x7F;
    if (fcIo)
    {
        if (n == 0 && inPadKey != 0xFF)
            v = 0x70 | inPadKey;
        return (p & PD_2) ? (v & 0xBF) : v;
    }
    if (p & PD_UP)    v &= (uint8_t)~0x01;
    if (p & PD_RIGHT) v &= (uint8_t)~0x02;
    if (p & PD_DOWN)  v &= (uint8_t)~0x04;
    if (p & PD_LEFT)  v &= (uint8_t)~0x08;
    if (p & PD_1)     v &= (uint8_t)~0x40;
    return v;
}

static uint8_t smPad(bool second)
{
    uint8_t a = (uint8_t)~inPad[0], b = (uint8_t)~inPad[1];
    if (!second)
        return (uint8_t)((a & 0x3F) | (b << 6));
    uint8_t v = (uint8_t)(((b >> 2) & 0x0F) | 0xF0);
    if (!(fcIo & 0x02) && !(fcIo & 0x20))
        v &= 0xBF;
    if (!(fcIo & 0x08) && !(fcIo & 0x80))
        v &= 0x7F;
    return v;
}

static uint8_t FC_HOT smIn(uint8_t p)
{
    uint8_t v = 0xFF;
    switch (p >> 6)
    {
    case 1:
        cycAcc = z.t < 0 ? 0 : z.t > 227 ? 227 : z.t;
        return fcSegaCounter(p & 1);
    case 2:
        v = fcSegaVdp(&nfwCpu, true, p & 1, 0);
        z.irq = nfwCpu.swIntAssert;
        break;
    case 3:
        return smPad(p & 1);
    }
    return v;
}

static void FC_HOT smOut(uint8_t p, uint8_t v)
{
    if (p >> 6 == 0 && (p & 1))
        fcIo = v;
    else if (p >> 6 == 1)
        conSnWrite(&nfwCpu, v);
    else if (p >> 6 == 2)
    {
        (void)fcSegaVdp(&nfwCpu, false, p & 1, v);
        z.irq = nfwCpu.swIntAssert;
    }
}

static uint8_t FC_HOT fcIn(uint16_t port)
{
    uint8_t p = (uint8_t)port;
    if (fcKind == FC_MSX)
        return mxIn(p);
    if (fcKind == FC_SMS)
        return smIn(p);
    return p >> 5 == 5 ? tvRead(p & 1) : p >> 5 == 7 ? cvPad((p >> 1) & 1) : 0xFF;
}

static void FC_HOT fcOut(uint16_t port, uint8_t v)
{
    uint8_t p = (uint8_t)port;
    if (fcKind == FC_MSX)
        mxOut(p, v);
    else if (fcKind == FC_SMS)
        smOut(p, v);
    else if (p >> 5 == 5)
        tvWrite(p & 1, v);
    else if (p >> 5 == 4 || p >> 5 == 6)
        fcIo = p >> 5 == 4;
    else if (p >> 5 == 7)
        conSnWrite(&nfwCpu, v);
}

// ---------------------------------------------------------------------------
// A cartridge
// ---------------------------------------------------------------------------
static bool fcAA(const uint8_t *d)          { return (d[0] == 0xAA && d[1] == 0x55) || (d[0] == 0x55 && d[1] == 0xAA); }

static const char *fcCheck(const uint8_t *d, uint32_t n)
{
    if (fcKind == FC_MSX)
        return n >= 0x1000 && ((d[0] == 'A' && d[1] == 'B') || (n > 0x4001 && d[0x4000] == 'A' && d[0x4001] == 'B')) ? NULL : "Not an MSX cartridge";
    if (fcKind == FC_COLECO)
        return n >= 0x400 && (fcAA(d) || (n > 0x8000 && fcAA(d + n - 0x4000))) ? NULL : "Not a ColecoVision cartridge";
    return n >= 0x1000 ? NULL : "Not a Master System cartridge";
}

static void fcQuiet(void)
{
    memset(snTone, 0, sizeof(snTone));
    memset(snVol, 15, sizeof(snVol));
    memset(ayReg, 0, sizeof(ayReg));
    ayReg[7] = 0x3F;
    snNoise  = snLatch = 0;
    for (uint8_t r = 0; r < 14; r++)
        nfwPsgKnown[r] = false;
    conSound(&nfwCpu);
}

static void fcSegaShow(void)                            // The F18A's side of it again (NabuSega_Start's).
{
    memset(physRegKnown, 0, sizeof(physRegKnown));
    memset(physPal, 0xFF, sizeof(physPal));
    segaG2 = false;
    if (segaTms)
    {
        segaOldAt = 0;
        for (int i = 0; i < 0x4000; i++)
            phys[i] = (uint8_t)~vram[i];
        return;
    }
    memset(phys, 0, 0x4000);
    f18Unlock(&nfwCpu);
    f18RegNow(&nfwCpu, 15, 0);
    f18RegNow(&nfwCpu, 48, 1);
    layoutSega(&nfwCpu);
}

static void fcPower(void)                               // The cartridge at fcCart, fcSize bytes, starts. The VRAM is clear.
{
    fcOn = false;
    memset(fcRam, 0, sizeof(fcRam));
    memset(fcNone, 0xFF, sizeof(fcNone));
    memset(fcBank, 0, sizeof(fcBank));
    memset(mxPsgReg, 0, sizeof(mxPsgReg));
    memset(fcCart + fcSize, 0xFF, 0x4000);              // A last bank that is not whole.
    mbOn    = false;
    fcPages = fcMapper = 0;
    fcM1    = fcKind == FC_MSX;
    fcY     = 0;
    fcFrames = 0;
    z80Tables();
    z80Reset();
    inNone();
    fcQuiet();
    if (fcKind == FC_MSX)
    {
        muMake();
        mxSlots  = mxPortC = mxPsg = 0;
        fcMapper = mxGuess(fcCart, fcSize);
        mwOn     = fcMapper != MS_PLAIN && mwUsed(fcCart, fcSize);
        mwStart();
        if (fcMapper == MS_ASCII16)
            fcBank[1] = fcBank[3] = 1;
        if (fcMapper == MS_KONAMI || fcMapper == MS_SCC)
            for (uint8_t i = 0; i < 4; i++)
                fcBank[i] = i;
        mxPsgReg[7] = 0x3F;
        mxMap();
    }
    else if (fcKind == FC_COLECO)
    {
        char path[80];
        snprintf(path, sizeof(path), "plugins/coleco/coleco.rom");
        if (!nfwBios(path, fcRam, 0x2000))
            (void)nfwBios("coleco.rom", fcRam, 0x2000);
        fcIo   = 0;
        fcMail = fcRam + 0x8000;
        memset(fcRam + 0x8000, 0xFF, 0x8000);
        memcpy(fcRam + 0x8000, fcCart, fcSize < 0x8000 ? fcSize : 0x8000);
        mbOn   = fcSize >= 0x8000 && memcmp(fcCart + 0x7CFC, "FUJI", 4) == 0;
        if (fcSize > 0x8000)
            fcPages = (uint8_t)(mbOn ? (fcSize - 0x6000 + 0x1FFF) / 0x2000 : fcSize / 0x4000);
        if (mbOn)
            mbStart();
        cvMap();
    }
    else
    {
        uint16_t sum = (uint16_t)(fcCart[0x7FE6] | (fcCart[0x7FE7] << 8)), not = (uint16_t)(fcCart[0x7FE8] | (fcCart[0x7FE9] << 8));
        if (fcSize >= 0x8000 && sum != 0 && (uint16_t)(sum + not) == 0)
            fcMapper = 1;
        fcBank[1] = 1;
        fcBank[2] = fcMapper ? 0 : 2;
        fcIo   = 0xFF;
        fcMail = fcRam + 0xB000;
        mbOn   = fcSize >= 0x8000 && memcmp(fcCart + 0x7FDC, "FUJI", 4) == 0;
        if (mbOn)
        {
            mbStart();
            memcpy(fcRam + 0xB800, "\x18\xFE\x00\x18\xFE", 5);  // The loader's two entries: they wait, fcLine() sees it.
        }
        memset(fcMoreRam, 0, 0x8000);
        smMap();
        fcRam[0xC000] = 0xAB;                           // As the Sega's own ROM leaves it.
        fcRam[0xDFFE] = 1;
        fcRam[0xDFFF] = 2;
        z.sp  = 0xDFF0;
        z.im  = 1;
    }
#ifdef NABU_HOST
    debugf("FujiNet games: %s, %uK, mapper %d, banks %d, mailbox %d", fcNames[fcKind], (unsigned)(fcSize / 1024), fcMapper, fcPages, fcKind == FC_MSX ? mwOn : mbOn);
#endif
    if (fcKind == FC_SMS)
        fcSegaStart(&nfwCpu, false);
    else
        tvStart();
#ifndef NABU_HOST
    fcBase     = time_us_64();
    fcBaseLine = 0;
#endif
    fcOn = true;
}

static bool fcBiosThere(void)
{
    static uint8_t b[0x2000] NN_BIG;
    return nfwBios("plugins/coleco/coleco.rom", b, sizeof(b)) || nfwBios("coleco.rom", b, sizeof(b));
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
#define FC_LINE     228
#define FC_LINES    262
#define FC_FRAME_US 16688u                              // The NABU's VDP: 59.92 Hz.

static void FC_HOT fcLine(t_Z80CPU *cpu)
{
    if (!fcOn)
        return;
    z80Run(FC_LINE);
    z.t -= FC_LINE;
    if (fcKind == FC_SMS)
    {
        fcSegaLine(cpu);
        z.irq = cpu->swIntAssert;
        if (mbOn && z.pc >= 0xB803 && z.pc < 0xB806)    // To FujiNet's own program: the menu has the list.
        {
            z.pc    = 0;
            lbAsked = true;
        }
        if (vLine == 0)
        {
            fcFrames++;
            inFrame();
        }
        return;
    }
    if (tvLine())
    {
        fcFrames++;
        inFrame();
    }
}

#ifndef NABU_HOST
static void FC_HOT fcRun(t_Z80CPU *cpu)
{
    if (!fcOn)
        return;
    fcLineAt = fcBase + (uint64_t)fcBaseLine * FC_FRAME_US / FC_LINES;
    fcLine(cpu);
    if (fcKind == FC_SMS)                               // NabuSega_Run()'s: not before its time.
    {
        int      from  = vLine - (visibleLines() == 224 ? 208 : 192);
        uint64_t due   = frameBase + (uint32_t)((from < 0 ? from + SEGA_LINES : from) * SEGA_FRAME_US / SEGA_LINES);
        uint64_t limit = time_us_64() + 200, at;
        while ((at = time_us_64()) < due && at < limit)
            if (segaTms && at >= segaOldByteAt && segaTmsSend(cpu))
                segaOldByteAt = at + G2_BYTE_US;
        return;
    }
    fcBaseLine++;
    uint64_t now = time_us_64(), due = fcBase + (uint64_t)fcBaseLine * FC_FRAME_US / FC_LINES;
    if (now > due + 50000)                              // Too late to catch up.
    {
        fcBase     = now;
        fcBaseLine = 0;
    }
    while (time_us_64() < due)
        tight_loop_contents();
}
#endif

static void fcRedraw(t_Z80CPU *cpu)
{
    if (!fcOn)
        return;
    if (fcKind == FC_SMS)
        fcSegaShow();
    else
        tvShow();
    inNone();
#ifndef NABU_HOST
    fcBase     = time_us_64();
    fcBaseLine = 0;
#endif
}

static bool fcNet(t_Z80CPU *cpu)                        // The network's: a command's next step, a cartridge to start.
{
    if (fcOn && fcKind == FC_MSX)
        muPoll();
    else
        mbPoll();
    if (!lbGo)
        return false;
    fcSize = lbSize;
    memcpy(fcCart, lbData, lbSize);
    lbTake(true);
    nfwClearVram();
    fcPower();
    return true;
}

// ---------------------------------------------------------------------------
// Which system
// ---------------------------------------------------------------------------
static void fcRow(int i, char *left, char *right)
{
    snprintf(left, 84, "%s", fcNames[i]);
}

static bool fcChoose(void)                              // The system, then its game. In a menu: con_*, key_menu().
{
    int was = fcKind, sel = fcKind;
    for (;;)
    {
        fcKind = sel;
        if (lbList("Online games for which system?", " Enter, button: its games   Left: back", FC_KINDS, &sel, fcRow) < 0)
            break;
        fcKind = sel;
        if (sel == FC_COLECO && !fcBiosThere())
        {
            napp_say(TN_TITLE, "The ColecoVision needs its ROM:", "plugins/coleco/coleco.rom");
            continue;
        }
        if (lbMenu())
        {
            napp_cfg_set("system", fcKind);
            fcOn = false;                               // What ran was perhaps another system's.
            return true;
        }
        if (sel == was && fcOn)                         // Left there: the game that runs goes on.
            break;
    }
    fcKind = was;
    return false;
}

static const char *fcOpen(t_Z80CPU *cpu, const char *file)
{
    fcCart    = NMSX_CART(cpu);
    fcMoreRam = napp_alloc(0x8000);
    if (fcMoreRam == NULL || MEMORY_PAGE_BANKS < NABU_MSX_CART_BANK + 9)
        return "Not enough memory";
    int k = napp_cfg_get("system", FC_MSX);
    fcKind   = k >= 0 && k < FC_KINDS ? k : FC_MSX;
    inCursor = napp_cfg_get("cursor", 1) != 0;
    if (file[0] == 0)
    {
        con_init_menu(0);
        key_menu(true);
        bool go = fcChoose();
        key_menu(false);
        if (!go)
            nfwLeaving = true;
        else
            (void)fcNet(cpu);
        return NULL;
    }
    const char *dot = strrchr(file, '.');
    fcKind = dot != NULL && strcasecmp(dot, ".col") == 0 ? FC_COLECO : dot != NULL && strcasecmp(dot, ".sms") == 0 ? FC_SMS : FC_MSX;
    if (fcKind == FC_COLECO && !fcBiosThere())
        return "Needs plugins/coleco/coleco.rom";
    int n = nfwRead(file, fcCart, LB_MAX);
    if (n <= 0)
        return "Cannot read it:";
    const char *why = fcCheck(fcCart, (uint32_t)n);
    if (why != NULL)
        return why;
    const char *slash = strrchr(file, '/');
    napp_strlcpy(lbName, slash != NULL ? slash + 1 : file, sizeof(lbName));
    fcSize = (uint32_t)n;
    fcPower();
    return NULL;
}

static void appSystemDo(int d)      { (void)d; if (fcChoose()) napp_help_close(); }
static const char *appSystem(void)  { return fcNames[fcKind]; }

// Keys that a joystick has not: chosen, then pressed.
static const struct { const char *name; uint8_t key; } appMsx[] = {
    { "Space", ' ' }, { "RETURN", '\r' }, { "ESC", 27 }, { "BS", 8 }, { "F1", 1 }, { "F2", 2 }, { "F3", 3 }, { "F4", 4 }, { "F5", 5 }, { "Y", 'y' }, { "N", 'n' },
    { "0", '0' }, { "1", '1' }, { "2", '2' }, { "3", '3' }, { "4", '4' }, { "5", '5' }, { "6", '6' }, { "7", '7' }, { "8", '8' }, { "9", '9' },
}, appCv[] = {
    { "1", '1' }, { "2", '2' }, { "3", '3' }, { "4", '4' }, { "5", '5' }, { "6", '6' }, { "7", '7' }, { "8", '8' }, { "9", '9' }, { "*", '*' }, { "0", '0' }, { "#", '#' }, { "Right button", 0 },
}, appSm[] = { { "PAUSE", 1 }, { "Button 2", 0 } };
static int appKey;
static int  appKeys(void)           { return fcKind == FC_MSX ? 21 : fcKind == FC_COLECO ? 13 : 2; }
static const char *appKeyIs(void)
{
    if (appKey >= appKeys())
        appKey = 0;
    return fcKind == FC_MSX ? appMsx[appKey].name : fcKind == FC_COLECO ? appCv[appKey].name : appSm[appKey].name;
}
static char appPressSays[32] = "Press it now";
static void appKeyDo(int d)
{
    int n = appKeys();
    appKey = (appKey + (d < 0 ? n - 1 : 1)) % n;
    snprintf(appPressSays, sizeof(appPressSays), "Press %s now", appKeyIs());
}
static uint8_t appToPress = 0xFF;                       // After the menu: its end lets all keys go.
static void appPressDo(int d)
{
    (void)d;
    (void)appKeyIs();
    appToPress = fcKind == FC_MSX ? appMsx[appKey].key : fcKind == FC_COLECO ? appCv[appKey].key : appSm[appKey].key;
    napp_help_close();
}
static const char *appCursor(void)  { return fcKind != FC_MSX ? "(MSX only)" : inCursor ? "Cursor keys too" : "A joystick"; }
static void appCursorDo(int d)      { (void)d; inCursor = !inCursor; napp_cfg_set("cursor", inCursor); }
static bool appAgain;
static void appAgainDo(int d)       { (void)d; appAgain = true; napp_help_close(); }

static void appPause(bool on)
{
    if (on || !fcOn)
        return;
    if (appAgain)
    {
        appAgain = false;
        fnReset();
        nfwClearVram();
        fcPower();
    }
    if (appToPress == 0xFF)
        return;
    if (appToPress == 0)
        inSecond = 8;
    else if (fcKind == FC_SMS)
        z.nmi = true;
    else
        inType(appToPress);
    appToPress = 0xFF;
}

static const char *appHelpMsx[] = {
    " Joysticks 1 and 2; YES, NO: buttons",
    " The keys, arrows: the MSX's",
    " PAUSE: F1, >>>: F2, SYM: F3",
    " <<<: STOP",
    NULL
};
static const char *appHelpCv[] = {
    " Joystick 1, arrows: player 1",
    " Fire, space, <<<: left button",
    " >>>: right button  SYM: other joystick",
    " 0 to 9, - and =: the keypad",
    NULL
};
static const char *appHelpSm[] = {
    " Joystick 1, arrows: player 1",
    " Fire, space, <<<: button 1",
    " >>>: button 2  SYM: other joystick",
    " PAUSE: PAUSE",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "System", appSystem, appSystemDo },
    { "Key to press", appKeyIs, appKeyDo },
    { appPressSays, NULL, appPressDo },
    { "Joystick is", appCursor, appCursorDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Start it again", NULL, appAgainDo },
};
static void appLine(int y, uint16_t *rgb)               // A screenshot's.
{
    if (fcKind != FC_SMS)
    {
        tvPicture(y, rgb);
        return;
    }
    uint8_t tc[32], line[256];
    for (int i = 0; i < 32; i++)
        tc[i] = (uint8_t)i;
    segaTmsLine(y, line, tc, (uint8_t)(16 + (reg[7] & 15)));
    for (int x = 0; x < 256; x++)
        rgb[x] = colour(line[x]);
}
static bool appShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = 192;
    s->line = appLine;
    return fcOn;
}
#define NAPP_SHOT           appShot
#define NAPD_HELP           ((const char *const *)(fcKind == FC_MSX ? appHelpMsx : fcKind == FC_COLECO ? appHelpCv : appHelpSm))
#define NAPD_SET            appSet
#define NAPD_NSET           7
#define NAPD_REDRAW         fcRedraw
#define NAPD_PAUSE(c, on)   appPause(on)
#define NAPD_NOFILE
#define NAPD_TITLE          "FujiNet games"
#define NAPD_HINT           "a cartridge in a folder named fujinet"
#define NAPD_NET(c)         fcNet(c)
#define NAPD_KEEP           (0x40000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    fcOpen(c, f)
#define NAPD_LINE           fcLine
#define NAPD_RUN            fcRun
#include "../napp_drv.inl"
