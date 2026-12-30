// adam.c - the Coleco Adam for the NABU picoZ80 as a native program (.nap): its Z80 (fujinet/FcZ80.inl), its VDP, which is the
// NABU's own (fujinet/FcTms.inl), its sound chip, 64K of memory and a 64K expansion, and AdamNet (NabuAdamNet.inl) with a FujiNet.
// In the menu's plugins/ folder it opens .ddp tapes anywhere, and .dsk disks and .zip in a folder named adam (manifest.txt). Started by
// itself: its menu, for the online games. Its ROMs are the user's: MAME's adam.zip, or wp.rom, eos.rom and os7.rom.
//   Not here: cartridges (the menu runs those itself), what is printed, the modem, a hard disk.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#if defined(__arm__)
#define FC_HOT          __attribute__((section(".time_critical.fc")))
#else
#define FC_HOT
#endif

static const char *appCheck(uint32_t n)     { return n < 2048 || n > 0x60000 ? "Not an Adam tape or disk" : NULL; }
static bool appIs(const char *name, const char *end)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, end) == 0;
}
static bool appWant(const char *name)       { return appIs(name, ".ddp") || appIs(name, ".dsk"); }
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Coleco Adam: network"
#define TN_SERVERS          "apps.irata.online/ADAM", "fujinet.online/ADAM", "ec.tnfs.io/adam", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "adam"
#define LB_MAX              0x60000
#define LB_CHECK(name, d, n) appCheck(n)
#define FN_EOL              0x0D
#define FN_RAWKEY           1
#include "../napp_lobby.inl"

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
enum { FC_COLECO = 1 };
#define fcKind              FC_COLECO                   // FcTms.inl's: the VDP's interrupt is an NMI.
static uint8_t  adRam[0x10000];
static uint8_t *adWp, *adEos, *adOs7, *adMore;          // The ROMs, the expansion's 64K.
static uint8_t  adNone[0x400];                          // FFs.
static uint8_t *adGet[64], *adPut[64];                  // By 1K; NULL: nothing is written there.
static uint8_t  adMap, adNet, adPad;                    // The ports 60h, 20h; adPad: the keypad is read.
static bool     adOn, adAgain;                          // adAgain: a program has started the machine again.
static uint32_t adFrames;
#ifndef NABU_HOST
static uint64_t fcBase, fcLineAt;
static uint32_t fcBaseLine;
#endif

static inline uint8_t adRd(uint16_t a)          { return adGet[a >> 10][a & 0x3FF]; }
static inline void    adWr(uint16_t a, uint8_t v)
{
    uint8_t *p = adPut[a >> 10];
    if (p != NULL)
        p[a & 0x3FF] = v;
}
static uint8_t adIn(uint16_t port);
static void    adOut(uint16_t port, uint8_t v);
#define Z_HOT               FC_HOT
#define ZGET(a)             adRd(a)
#define ZPUT(a, v)          adWr(a, v)
#define ZIN(p)              (z.t += 4, adIn(p))
#define ZOUT(p, v)          (z.t += 4, adOut(p, v))
#define ZACK()              0xFF
#define ZTRAP(op)           ((void)(op))
#define ZM1                 1                           // An opcode takes one more.
#include "../fujinet/FcZ80.inl"
#include "../fujinet/FcTms.inl"
#include "NabuAdamNet.inl"
#include "NabuZip.inl"

static void adPart(uint32_t from, uint32_t to, uint8_t *get, uint8_t *put)      // get, put: of from.
{
    for (uint32_t a = from; a < to; a += 0x400)
    {
        adGet[a >> 10] = get == NULL ? adNone : get + (a - from);
        adPut[a >> 10] = put == NULL ? NULL : put + (a - from);
    }
}

static void adMaps(void)
{
    switch (adMap & 3)
    {
    case 0:                                             // SmartWriter; its last 8K may be EOS.
        adPart(0, 0x8000, adWp, NULL);
        if (adNet & 2)
            adPart(0x6000, 0x8000, adEos, NULL);
        break;
    case 1: adPart(0, 0x8000, adRam, adRam); break;
    case 2: adPart(0, 0x8000, adMore, adMore); break;
    case 3:
        adPart(0, 0x2000, adOs7, NULL);
        adPart(0x2000, 0x8000, adRam + 0x2000, adRam + 0x2000);
        break;
    }
    switch ((adMap >> 2) & 3)
    {
    case 0:  adPart(0x8000, 0x10000, adRam + 0x8000, adRam + 0x8000); break;
    case 2:  adPart(0x8000, 0x10000, adMore + 0x8000, adMore + 0x8000); break;
    default: adPart(0x8000, 0x10000, NULL, NULL); break;                        // A ROM, a cartridge: none.
    }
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
static uint8_t inPad[2], inHeld, inSecond, inPadKey = 0xFF, inPadTime, inSym, inWas, inWait;
static uint8_t inKeys;                                  // The joystick is the arrow keys, and its button 1 the space bar, 2 RETURN.
static bool    inDigits, inFire;                        // The number keys are the keypad's too. inFire: the button is down.
static const uint8_t inKeypad[12] = { 0x0A, 0x0D, 0x07, 0x0C, 0x02, 0x03, 0x0E, 0x05, 0x01, 0x0B, 0x09, 0x06 };     // 0-9 * #
static const uint8_t inArrow[4]   = { 0xA1, 0xA3, 0xA0, 0xA2 };                 // Right left up down.

static void inPadPress(int n)                           // 0 to 9, 10 *, 11 #.
{
    inPadKey  = inKeypad[n];
    inPadTime = 9;
}

static uint8_t inSpecial(uint8_t c)                     // After SYM: the keys that a NABU has not.
{
    static const char    keys[] = "123456hwumsipcd";
    static const uint8_t code[] = { 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x80, 0x90, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97 };
    const char *p = c != 0 ? strchr(keys, c >= 'A' && c <= 'Z' ? c + 32 : c) : NULL;
    return p != NULL ? code[p - keys] : 0;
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
        else if (b == 0xE8)
            inSym = 180;
        else if (b == 0xE9)                             // PAUSE: the Adam's CLEAR.
            anKey(0x96);
        else if (b < 0x80)
        {
            uint8_t s = inSym > 0 ? inSpecial((uint8_t)b) : 0;
            inSym = 0;
            anKey(s != 0 ? s : b == 127 ? 8 : (uint8_t)b);
            if (s == 0 && inDigits && ((b >= '0' && b <= '9') || b == '*' || b == '#'))
                inPadPress(b == '*' ? 10 : b == '#' ? 11 : b - '0');
        }
    }
    if (inSym > 0)
        inSym--;
    if (inSecond > 0)
        inSecond--;
    if (inPadTime > 0)
        inPadTime--;
    uint8_t arrows = inHeld & 15;                       // Right left up down.
    for (int n = 0; n < 2; n++)
    {
        uint8_t s = nfwStick(n ^ nfwSwap);
        uint8_t v = (uint8_t)((s & NFW_UP ? PD_UP : 0) | (s & NFW_DOWN ? PD_DOWN : 0) | (s & NFW_LEFT ? PD_LEFT : 0) | (s & NFW_RIGHT ? PD_RIGHT : 0) | (s & NFW_BTN_L ? PD_1 : 0));
        if (n == 0)
        {
            if (inKeys != 0)
            {
                arrows |= (uint8_t)((v & PD_RIGHT ? 1 : 0) | (v & PD_LEFT ? 2 : 0) | (v & PD_UP ? 4 : 0) | (v & PD_DOWN ? 8 : 0));
                if ((v & PD_1) && !inFire)
                    anKey(inKeys == 1 ? ' ' : 13);
            }
            inFire = (v & PD_1) != 0;
            if (inKeys != 0)
                v = 0;                                  // Not both: a game that reads the two would take it twice.
            v |= (uint8_t)((inHeld & 0xA0 ? PD_1 : 0) | (inHeld & 0x50 ? PD_2 : 0) | (inSecond ? PD_2 : 0));
        }
        inPad[n] = v;
    }
    for (int i = 0; i < 4; i++)                         // An arrow, and again while it is held.
        if ((arrows >> i) & 1)
        {
            if (!((inWas >> i) & 1))
                inWait = 30;
            else if (inWait > 0)
                continue;
            anKey(inArrow[i]);
        }
    if (arrows != 0 && arrows == inWas)
        inWait = inWait > 0 ? (uint8_t)(inWait - 1) : 4;
    inWas = arrows;
}

static void inNone(void)
{
    inHeld = inSecond = inPadTime = inSym = 0;
    inWas  = 15;                                        // What is held now is not new.
    inFire = true;
    inWait = 30;
    inPad[0] = inPad[1] = 0;
}

// ---------------------------------------------------------------------------
// The ports
// ---------------------------------------------------------------------------
static uint8_t adStick(int n)
{
    uint8_t p = inPad[n], v = 0x7F;
    if (adPad)
    {
        if (n == 0 && inPadTime >= 3)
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

static uint8_t FC_HOT adIn(uint16_t port)
{
    switch ((port >> 5) & 7)
    {
    case 1: return adNet & 15;
    case 3: return adMap & 15;
    case 5: return tvRead(port & 1);
    case 7: return adStick((port >> 1) & 1);
    }
    return 0xFF;
}

static void FC_HOT adOut(uint16_t port, uint8_t v)
{
    switch ((port >> 5) & 7)
    {
    case 1:
        if ((adNet & 1) && !(v & 1))                    // AdamNet's reset.
            adAgain = true;
        adNet = v;
        adMaps();
        break;
    case 3:
        adMap = v;
        adMaps();
        break;
    case 4: adPad = 1; break;
    case 5: tvWrite(port & 1, v); break;
    case 6: adPad = 0; break;
    case 7: conSnWrite(&nfwCpu, v); break;
    }
}

#ifdef NABU_HOST
void NabuHost_AdFrame(void);
#endif

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
#define AD_LINE     228
#define AD_LINES    262
#define AD_FRAME_US 16688u                              // The NABU's VDP: 59.92 Hz.

static void adQuiet(void)
{
    memset(snTone, 0, sizeof(snTone));
    memset(snVol, 15, sizeof(snVol));
    snNoise = snLatch = 0;
    for (uint8_t r = 0; r < 14; r++)
        nfwPsgKnown[r] = false;
    conSound(&nfwCpu);
}

static void adPower(bool clear)                         // Its reset switch; clear: it is turned on.
{
    adOn = false;
    if (clear)
    {
        memset(adRam, 0, sizeof(adRam));
        memset(adMore, 0, 0x10000);
        tvStart();
    }
    memset(adNone, 0xFF, sizeof(adNone));
    z80Tables();
    z80Reset();
    adMap = adNet = adPad = 0;
    adAgain = false;
    adMaps();
    inNone();
    adQuiet();
    anReset();
#ifndef NABU_HOST
    fcBase     = time_us_64();
    fcBaseLine = 0;
#endif
    adOn = true;
}

static void FC_HOT adLine(t_Z80CPU *cpu)
{
    (void)cpu;
    if (!adOn)
        return;
    z80Run(AD_LINE);
    z.t -= AD_LINE;
    if (tvLine())
    {
        adFrames++;
        inFrame();
#ifdef NABU_HOST
        NabuHost_AdFrame();
#endif
    }
}

#ifndef NABU_HOST
static void FC_HOT adRun(t_Z80CPU *cpu)
{
    if (!adOn)
        return;
    fcLineAt = fcBase + (uint64_t)fcBaseLine * AD_FRAME_US / AD_LINES;
    adLine(cpu);
    fcBaseLine++;
    uint64_t now = time_us_64(), due = fcBase + (uint64_t)fcBaseLine * AD_FRAME_US / AD_LINES;
    if (now > due + 50000)                              // Too late to catch up.
    {
        fcBase     = now;
        fcBaseLine = 0;
    }
    while (time_us_64() < due)
        tight_loop_contents();
}
#endif

static void adRedraw(t_Z80CPU *cpu)
{
    (void)cpu;
    tvShow();
    inNone();
#ifndef NABU_HOST
    fcBase     = time_us_64();
    fcBaseLine = 0;
#endif
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static bool __attribute__((optimize("Os"))) appRom(const char *const *names, uint8_t *to, uint32_t size)
{
    static const char *const dirs[] = { "%splugins/adam/%s", "%sadam/%s", "%splugins/coleco/%s", "%s%s", NULL };
    const char *root = NabuMenu_StartDir();
    char        base[80], path[200];
    snprintf(base, sizeof(base), "%s%s", root, root[0] != 0 ? "/" : "");
    for (int d = 0; dirs[d] != NULL; d++)
        for (int i = 0; names[i] != NULL; i++)
        {
            snprintf(path, sizeof(path), dirs[d], base, names[i]);
            if (nfwRead(path, to, (int)size) == (int)size)
                return true;
        }
    return false;
}

static bool __attribute__((optimize("Os"))) appRoms(uint8_t *room)      // room: 128K.
{
    static const char *const wp[] = { "wp.rom", "wp_r80.rom", "writer.rom", NULL }, *const eos[] = { "eos.rom", NULL };
    static const char *const os7[] = { "os7.rom", "os7.u2", "coleco.rom", NULL };
    static const char *const dirs[] = { "%splugins/adam/adam.zip", "%sadam/adam.zip", "%sadam.zip", NULL };
    if (appRom(wp, adWp, 0x8000) && appRom(eos, adEos, 0x2000) && appRom(os7, adOs7, 0x2000))
        return true;
    const char *root = NabuMenu_StartDir();
    char        base[80], path[200];
    snprintf(base, sizeof(base), "%s%s", root, root[0] != 0 ? "/" : "");
    for (int d = 0; dirs[d] != NULL; d++)               // MAME's set.
    {
        snprintf(path, sizeof(path), dirs[d], base);
        int n = nfwRead(path, room, 0x1C000);
        if (n > 0 && zipRead(room, (uint32_t)n, "wp_r80.rom", 0x58D86A2Au, adWp, 0x8000) &&
            zipRead(room, (uint32_t)n, "os7.u2", 0x3AA93EF3u, adOs7, 0x2000) &&
            zipRead(room, (uint32_t)n, "eos 6 rev 57 08dd.u22", 0xEF6403C5u, room + 0x1C000, 0x4000))
        {
            memcpy(adEos, room + 0x1C000, 0x2000);
            return true;
        }
    }
    return false;
}

// A zip's first tape or disk, to out: its size, 0 there is none. name: what it is called.
static uint32_t __attribute__((optimize("Os"))) appUnzip(const uint8_t *z1, uint32_t size, uint8_t *out, uint32_t max, char *name, size_t room)
{
    int            files = 0;
    const uint8_t *dir = zipDir(z1, size, &files);
    for (int i = 0; dir != NULL && i < files && dir + 46 <= z1 + size && zip32(dir) == 0x02014B50; i++)
    {
        uint32_t n = zip32(dir + 24), len = (uint32_t)(dir[28] | (dir[29] << 8));
        if (n >= 2048 && n <= max && len < room && dir + 46 + len <= z1 + size)
        {
            memcpy(name, dir + 46, len);
            name[len] = 0;
            if (appWant(name) && zipRead(z1, size, name, zip32(dir + 16), out, n))
                return n;
        }
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    return 0;
}

#define AD_BANKS            2                           // Of 64K: the ROMs, the expansion; then the image that was opened.
static uint32_t appRoom(void)       { return (nfwBanks - NABU_MSX_CART_BANK - AD_BANKS) * 65536u; }

static void appPut(int drive, uint32_t size, const char *name, const char *path)
{
    for (int i = 0; i < AN_DRIVES; i++)
        anDrive[i].size = 0;
    anDrive[drive].d    = napcCart + AD_BANKS * 0x10000u;
    anDrive[drive].size = size;
    anDrive[drive].dsk  = appIs(name, ".dsk");
    napp_strlcpy(anDrive[drive].path, path, sizeof(anDrive[0].path));
#ifdef NABU_HOST
    debugf("Adam: %s, %uK, drive %d", name, (unsigned)(size / 1024), drive);
#endif
}

static const char *appOpen(t_Z80CPU *cpu, const char *file)
{
    uint8_t *base = NMSX_CART(cpu), *to = base + AD_BANKS * 0x10000u;
    if (nfwBanks < NABU_MSX_CART_BANK + AD_BANKS + 6)
        return "Not enough memory";
    adWp   = base;
    adEos  = base + 0x8000;
    adOs7  = base + 0xA000;
    adMore = base + 0x10000;
    if (!appRoms(to))
        return "Needs plugins/adam/adam.zip";
    inKeys   = (uint8_t)napp_cfg_get("keys", 0) % 3;
    inDigits = napp_cfg_get("digits", 0) != 0;
    if (file[0] == 0)
        lbAsked = true;                                 // Nothing: SmartWriter, the menu over it.
    else
    {
        uint32_t size = 0;
        bool     dir = false;
        char     name[128];
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > appRoom())
            return "Too big:";
        if (size == 0 || napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        bool zip = size > 4 && memcmp(to, "PK\3\4", 4) == 0;
        napp_strlcpy(name, file, sizeof(name));
        if (strlen(file) >= sizeof(name))
            napp_strlcpy(name, file + strlen(file) - 20, sizeof(name));
        if (zip)
        {
            uint32_t at = (size + 0xFFFFu) & ~0xFFFFu, n = at < appRoom() ? appUnzip(to, size, to + at, appRoom() - at, name, sizeof(name)) : 0;
            if (n == 0)
                return "No .ddp or .dsk in it:";
            memmove(to, to + at, size = n);
        }
        if (size < 2048)
            return "Not an Adam tape or disk:";
        appPut(appIs(name, ".dsk") ? 0 : 2, size, name, zip ? "" : file);
    }
    adPower(true);
    return NULL;
}

static uint8_t appCount;
static bool appNet(t_Z80CPU *cpu)                       // AdamNet, and a tape to start.
{
#ifdef NABU_HOST
    if (++appCount % 16 == 0)
#endif
        anPoll();
    if (adAgain)
    {
        bool lobby = an.lobby;
        adAgain = false;
        if (lbHave)
            lbGo = true;
        else
        {
            uint8_t in = anKeyIn, out = anKeyOut;
            anReset();
            anKeyIn  = in;
            anKeyOut = out;
            if (lobby)
                lbAsked = true;
        }
    }
    if (!lbGo)
        return false;
    memcpy(napcCart + AD_BANKS * 0x10000u, lbData, lbSize);
    appPut(0, lbSize, lbName, "");
    lbTake(true);
    nfwClearVram();
    adPower(true);
    return true;
}

// ---------------------------------------------------------------------------
// The menu
// ---------------------------------------------------------------------------
static const struct { const char *name; uint8_t code; } appKeys[] = {
    { "RETURN", 13 }, { "Space", ' ' }, { "ESC", 27 }, { "BS", 8 }, { "TAB", 9 },
    { "SmartKey I", 0x81 }, { "SmartKey II", 0x82 }, { "SmartKey III", 0x83 }, { "SmartKey IV", 0x84 }, { "SmartKey V", 0x85 }, { "SmartKey VI", 0x86 },
    { "HOME", 0x80 }, { "WILD CARD", 0x90 }, { "UNDO", 0x91 }, { "MOVE/COPY", 0x92 }, { "STORE/GET", 0x93 }, { "INSERT", 0x94 }, { "PRINT", 0x95 }, { "CLEAR", 0x96 }, { "DELETE", 0x97 },
    { "Pad 1", 1 }, { "Pad 2", 2 }, { "Pad 3", 3 }, { "Pad 4", 4 }, { "Pad 5", 5 }, { "Pad 6", 6 }, { "Pad 7", 7 }, { "Pad *", 10 }, { "Pad 0", 0 }, { "Pad #", 11 }, { "Right button", 12 },
};
#define APP_KEYS            (int)(sizeof(appKeys) / sizeof(appKeys[0]))
#define APP_PAD             20                          // The controller's, from here.
static uint8_t     appKey;
static bool        appToPress, appRestart;
static const char *appKeyIs(void)   { return appKeys[appKey].name; }
static void appKeyDo(int d)         { appKey = (uint8_t)((appKey + (d < 0 ? APP_KEYS - 1 : 1)) % APP_KEYS); }
static void appPressDo(int d)       { (void)d; appToPress = true; napp_help_close(); }
static const char *const appKeysAre[] = { "A controller", "Arrows and Space", "Arrows and RETURN" };
static const char *appJoy(void)     { return appKeysAre[inKeys]; }
static void appJoyDo(int d)         { inKeys = (uint8_t)((inKeys + (d < 0 ? 2 : 1)) % 3); napp_cfg_set("keys", inKeys); }
static const char *appDigits(void)  { return inDigits ? "The keypad too" : "The keyboard"; }
static void appDigitsDo(int d)      { (void)d; inDigits = !inDigits; napp_cfg_set("digits", inDigits); }
static void appAgainDo(int d)       { (void)d; appRestart = true; napp_help_close(); }

static void appPause(bool on)
{
    if (on)
        return;
    if (appRestart)
    {
        nfwClearVram();
        adPower(true);
    }
    else if (appToPress && appKey < APP_PAD)
        anKey(appKeys[appKey].code);
    else if (appToPress && appKeys[appKey].code < 12)
        inPadPress(appKeys[appKey].code);
    else if (appToPress)
        inSecond = 8;
    appRestart = appToPress = false;
}

static const char *appHelp[] = {
    " Joystick 1, YES: left button",
    " NO, a button 2: right button",
    " The keys: the Adam's  PAUSE: CLEAR",
    " SYM, then 1 to 6: SmartKey I to VI",
    "  H HOME  W WILD CARD  U UNDO  M MOVE",
    "  S STORE  I INSERT  P PRINT  D DELETE",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "Joystick is", appJoy, appJoyDo },
    { "Number keys", appDigits, appDigitsDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Start it again", NULL, appAgainDo },
};
static bool appShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = 192;
    s->line = tvPicture;
    return adOn;
}
#define NAPP_SHOT           appShot
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           7
#define NAPD_REDRAW         adRedraw
#define NAPD_PAUSE(c, on)   appPause(on)
#define NAPD_NOFILE
#define NAPD_TITLE          "Coleco Adam"
#define NAPD_HINT           "a tape, .ddp"
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x20000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appOpen(c, f)
#define NAPD_LINE           adLine
#define NAPD_RUN            adRun
#include "../napp_drv.inl"
