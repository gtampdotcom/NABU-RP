// h89.c - the Heathkit H89 for the NABU picoZ80 as a native program (.nap): its driver, NabuH89.c, built with napp_fw.h as the
// firmware, and napp_drv.inl. In the menu's plugins/ folder it opens .h8d disks anywhere, and .zip in a folder named h89, heathkit
// or heath (manifest.txt); started on its own: the monitor, and its menu, for the online games. Its ROMs are the user's: MAME's h89.zip in
// plugins/h89. A disk with no system on it goes in the second drive, and plugins/h89/cpm.h8d, if it is there, in the first;
// without that it is M.U.L.E.'s from FujiNet's server, which has CP/M on it, kept there. A game's name is typed by itself.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"

static const char *appCheck(uint32_t n) { return n >= 2560 && n <= 409600 + 2560 && n % 256 == 0 ? NULL : "Not an H89 disk"; }
static const char *appGot(const uint8_t *d, uint32_t n);
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".h8d") == 0;
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Heathkit H89: network"
#define TN_SERVERS          "apps.irata.online", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "h89"
#define LB_MAX              0x64A00
#define LB_CHECK(name, d, n) appGot(d, n)
#define FN_EOL              0x0D
#define FN_RAWKEY           2
#include "../napp_lobby.inl"
#include "../napp_fujibs.inl"
#include "NabuH89.c"

#define APP_DISK            0x70000u                    // Each drive's place: after the first, what is unpacked.
static uint8_t  *appAt(int n)   { return NMSX_CART(&nfwCpu) + (uint32_t)n * APP_DISK; }
static uint32_t  appRoom(void)  { return (uint32_t)(MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE; }

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static void asTick(void);
static uint8_t inFire, inSym, inWas, inWait, inSecond;
static bool    inDown;
static const uint8_t inArrow[4] = { 6, 4, 8, 2 };       // Right left up down: the keypad's.
static const struct { const char *name; uint8_t code; } inKeys[] = {
    { "RETURN", 13 }, { "Space", ' ' }, { "ESC", 27 }, { "BACK SPACE", 8 }, { "TAB", 9 }, { "DELETE", 127 }, { "LINE FEED", 10 },
    { "f1", 0x80 }, { "f2", 0x81 }, { "f3", 0x82 }, { "f4", 0x83 }, { "f5", 0x84 }, { "ERASE", 0x85 }, { "BLUE", 0x86 }, { "RED", 0x87 }, { "GRAY", 0x8E },
    { "Keypad 7", 0x97 }, { "Keypad 9", 0x99 }, { "Keypad 1", 0x91 }, { "Keypad 3", 0x93 }, { "Keypad 5", 0x95 }, { "Keypad 0", 0x90 },
    { "CTRL C", 3 }, { "Y", 'Y' }, { "N", 'N' }, { "B", 'B' }, { "1", '1' }, { "2", '2' }, { "3", '3' }, { "4", '4' }
};
#define IN_KEYS             (int)(sizeof(inKeys) / sizeof(inKeys[0]))

static void inPress(uint8_t c)                          // 80h: the terminal's keys, 90h: its keypad.
{
    if (c >= 0x90)
        kPad(c & 15);
    else if (c >= 0x80)
        kPut(c & 15, 0);
    else
        kAscii(c);
}

static uint8_t inSpecial(uint8_t c)                     // After SYM.
{
    static const char    keys[] = "12345ebrgtuvwxl";
    static const uint8_t code[] = { 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x8E, 0x97, 0x99, 0x91, 0x93, 0x95, 0x8A };
    const char *p = c != 0 ? strchr(keys, c >= 'A' && c <= 'Z' ? c + 32 : c) : NULL;
    return p != NULL ? code[p - keys] : 0;
}

static void inKey(int b)
{
    if (b == 0xE8)
        inSym = 180;
    else if (b == 0xE9)                                 // PAUSE: BREAK is the terminal's; here ESC.
        kAscii(27);
    else if (b == 0x84)                                 // A joystick's button 2.
        inPress(inKeys[inSecond].code);
    else if (b < 0x80)
    {
        uint8_t s = inSym > 0 ? inSpecial((uint8_t)b) : 0;
        inSym = 0;
        if (s == 0x8A)
            kAscii(10);
        else if (s != 0)
            inPress(s);
        else
            kAscii((uint8_t)b == 127 ? 8 : (uint8_t)b);
    }
}

static void hControls(t_Z80CPU *cpu)
{
    asTick();
    if (!boxControls(cpu, inKey))
        return;
    if (inSym > 0)
        inSym--;
    uint8_t p = boxPad[0], arrows = (uint8_t)((p & NFW_RIGHT ? 1 : 0) | (p & NFW_LEFT ? 2 : 0) | (p & NFW_UP ? 4 : 0) | (p & NFW_DOWN ? 8 : 0));
    bool    fire = (p & NFW_BTN_L) || (boxHeld & 0x80);
    if (fire && !inDown)
        inPress(inKeys[inFire].code);
    inDown = fire;
    if (arrows != 0 && (arrows != inWas || inWait == 0))
    {
        // Of two ways at once the keypad's corner.
        static const uint8_t corner[16] = { 0, 6, 4, 0, 8, 9, 7, 8, 2, 3, 1, 2, 0, 6, 4, 0 };
        if (corner[arrows] != 0)
            kPad(corner[arrows]);
        inWait = arrows != inWas ? 24 : 5;
    }
    else if (inWait > 0)
        inWait--;
    inWas = arrows;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static bool __attribute__((optimize("Os"))) appRoms(uint8_t *work)
{
    static const char *const mon[] = { "mtr90.rom", "2732_444-142_mtr90.u518", "2732_444-142_mtr90.rom", "2732_444-84_mtr90.u518", NULL };
    static const char *const h17[] = { "h17.rom", "2716_444-19_h17.u520", "2716_444-19_h17.rom", NULL };
    static const char *const code[] = { "h19.rom", "2732_444-46_h19code.u437", "2732_444-46_h19code.bin", NULL };
    static const char *const font[] = { "h19font.rom", "2716_444-29_h19font.u420", "2716_444-29_h19font.bin", NULL };
    return (boxRom("h89", mon, mon[1], 0xC4FF47C5u, hMonitor, 0x1000, work) || boxRom("h89", mon, mon[3], 0xF10FCA03u, hMonitor, 0x1000, work)) &&
           boxRom("h89", h17, h17[1], 0x26E80AE3u, hDiskRom, 0x800, work) &&
           boxRom("h89", code, code[1], 0xF4447DA0u, tRom, 0x1000, work) &&
           boxRom("h89", font, font[1], 0xD595AC1Du, tFont, 0x800, work);
}

static bool __attribute__((optimize("Os"))) appSystem(bool put)     // The user's CP/M or HDOS, into the first drive. put false: is there one?
{
    static const char *const names[] = { "plugins/h89/cpm.h8d", "plugins/h89/hdos.h8d", "plugins/h89/system.h8d", "h89/cpm.h8d", "h89/hdos.h8d" };
    const char *root = NabuMenu_StartDir();
    char        path[128];
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
    {
        uint32_t size = 0;
        bool     dir = false;
        snprintf(path, sizeof(path), "%s%s%s", root, root[0] != 0 ? "/" : "", names[i]);
        if (!napp->sdSize(path, &size, &dir) || dir || size > APP_DISK || appCheck(size) != NULL)
            continue;
        if (!put)
            return true;
        if (napp->sdRead(path, 0, appAt(0), size) == (int)size)
        {
            dInsert(0, appAt(0), size, path);
            return true;
        }
    }
    return false;
}

// The games' disks have only the game on them, but M.U.L.E.'s: it has CP/M as well, and is their system if the user has none. Once: it
// stays on the card. NULL: there is one now. The screen is the network's.
static const char * __attribute__((optimize("Os"))) appFetch(void)
{
    uint32_t    size = 0xFFFFFFFFu;
    char        path[128];
    const char *root = NabuMenu_StartDir();
    uint8_t    *to = appAt(3);
    if (appSystem(false))
        return NULL;
    lbWait("Getting CP/M for it, once ...");
    const char *why = tnConnect("apps.irata.online");
    if (why == NULL)
        why = tnHave("/mule/h89-cpm/mule-boot.h8d", to, LB_MAX, &size, tnShow);
    tnClose();
    if (why != NULL || appCheck(size) != NULL || !dBoots(to, size))
        return "It needs plugins/h89/cpm.h8d";
    snprintf(path, sizeof(path), "%s%splugins/h89/cpm.h8d", root, root[0] != 0 ? "/" : "");
    return napp->sdWrite(path, to, size) ? NULL : "Cannot write plugins/h89/cpm.h8d";
}

static const char *appGot(const uint8_t *d, uint32_t n)     // What the network has brought.
{
    const char *why = appCheck(n);
    if (why != NULL || dBoots(d, n) || bs.busy)
        return why;
    return appFetch();
}

// ---------------------------------------------------------------------------
// The game is started by itself: its name is typed when CP/M waits for it.
// ---------------------------------------------------------------------------
static char    asName[10];
static bool    asGame;
static uint8_t asStep, asDrive;                         // asStep: 0 nothing, 1 "A>" is waited for, 2 the drive's prompt.

// The program that the file's name has in it, or the only one of the disk (CP/M's folder is in the fourth track, 64 names).
static bool __attribute__((optimize("Os"))) asFind(const uint8_t *d, uint32_t size, const char *file)
{
    static const uint8_t order[8] = { 0, 4, 8, 2, 6, 1, 5, 9 };
    char    one[10] = "", low[80];
    int     n = 0;
    const char *slash = strrchr(file, '/');
    napp_strlcpy(low, slash != NULL ? slash + 1 : file, sizeof(low));
    for (char *p = low; *p != 0; p++)
        *p |= *p >= 'A' && *p <= 'Z' ? 32 : 0;
    asName[0] = 0;
    if (size != 102400)
        return false;
    for (int i = 0; i < 64; i++)
    {
        const uint8_t *e = d + (30 + order[i >> 3]) * 256 + (i & 7) * 32;
        int            k = 0;
        if (e[0] != 0 || e[12] != 0 || (e[9] & 0x7F) != 'C' || (e[10] & 0x7F) != 'O' || (e[11] & 0x7F) != 'M')
            continue;
        for (; k < 8 && (e[1 + k] & 0x7F) > ' '; k++)
            one[k] = (char)((e[1 + k] & 0x7F) | ((e[1 + k] & 0x7F) >= 'A' ? 32 : 0));
        one[k] = 0;
        n++;
        if (k > 0 && strncmp(low, one, (size_t)k) == 0)
        {
            strcpy(asName, one);
            return true;
        }
    }
    if (n == 1)
        strcpy(asName, one);
    return n == 1;
}

static void asType(const char *t)
{
    while (*t != 0)
        kAscii((uint8_t)*t++);
    kAscii(13);
}

static void asTick(void)
{
    if (asStep == 0)
        return;
    uint32_t at = (uint32_t)((tCrt[14] & 0x3F) << 8 | tCrt[15]);
    if (tVram[(at - 1) & 0x7FF] != '>' || tVram[(at - 2) & 0x7FF] != (asStep == 1 ? 'A' : 'A' + asDrive) || kIn != kOut)
        return;
    if (asStep == 1 && asDrive != 0)
    {
        char t[3] = { (char)('a' + asDrive), ':', 0 };
        asType(t);
        asStep = 2;
        return;
    }
    asStep = 0;
    asType(asName);
}

// The disk at d (in the third drive's place or later) goes where it belongs. path: "" its changes are not kept; name: the file's.
static void appPut(const uint8_t *d, uint32_t size, const char *path, const char *name, bool game)
{
    bool boots = dBoots(d, size), found = asFind(d, size, name);
    for (int i = 0; i < D_DRIVES; i++)
        dInsert(i, NULL, 0, "");
    if (!boots)
    {
        game  = true;
        boots = !appSystem(true);                       // None there: it is tried by itself.
        if (boots)
            found = false;
    }
    int n = boots ? 0 : 1;
    memmove(appAt(n), d, size);
    dInsert(n, appAt(n), size, path);
    for (int i = 0; i < D_DRIVES; i++)
        dDrive[i].track = 0;
    asDrive = (uint8_t)n;
    asGame  = found && game;
    asStep  = asGame ? 1 : 0;
    debugf("H89: %uK in drive %d, %d tracks, %d sides, volume %d, starts %s", (unsigned)(size / 1024), n + 1, dDrive[n].tracks, dDrive[n].sides, dDrive[n].volume, asStep ? asName : "nothing");
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    if (appRoom() < 4 * APP_DISK)
        return "Not enough memory";
    if (!appRoms(appAt(2)))
        return "Needs plugins/h89/h89.zip";
    inFire   = (uint8_t)(napp_cfg_get("button", 1) % IN_KEYS);
    inSecond = (uint8_t)(napp_cfg_get("button2", 0) % IN_KEYS);
    vColour  = (uint8_t)(napp_cfg_get("colour", 0) % 3);
    t8View   = (uint8_t)(napp_cfg_get("view", 0) % 5);
    if (file[0] == 0)
    {
        appSystem(true);
        lbAsked = true;
    }
    else
    {
        uint32_t size = 0;
        bool     dir = false;
        uint8_t *to = appAt(2);
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > APP_DISK)
            return "Not an H89 disk:";
        if (napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        uint8_t *d = boxCart(to, size, 2 * APP_DISK, 2560, 0x64A00, &size);
        if (d == NULL || appCheck(size) != NULL)
            return "Not an H89 disk:";
        if (!dBoots(d, size) && !appSystem(false) && lbReady())
        {
            con_init(0);
            const char *why = appFetch();
            nfwClearVram();
            if (why != NULL)
                return why;
        }
        appPut(d, size, d == to ? file : "", file, false);
    }
    hReset(true);
    NabuH89_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a disk to start.
{
    bsPoll();
    if (lbHave)
        lbGo = true;
    if (!lbGo)
        return false;
    appPut(lbData, lbSize, "", lbName, true);
    lbTake(true);
    nfwClearVram();
    hReset(true);
    NabuH89_Start(cpu);
    return true;
}

// ---------------------------------------------------------------------------
// The menu
// ---------------------------------------------------------------------------
static uint8_t     appKey;
static bool        appAgain;
static uint8_t     appStep(uint8_t at, int d, int n)    { return (uint8_t)((at + (d < 0 ? n - 1 : 1)) % n); }
static const char *appKeyIs(void)   { return inKeys[appKey].name; }
static void appKeyDo(int d)         { appKey = appStep(appKey, d, IN_KEYS); }
static void appPressDo(int d)       { (void)d; inPress(inKeys[appKey].code); napp_help_close(); }
static const char *appFire(void)    { return inKeys[inFire].name; }
static void appFireDo(int d)        { inFire = appStep(inFire, d, IN_KEYS); napp_cfg_set("button", inFire); }
static const char *appFire2(void)   { return inKeys[inSecond].name; }
static void appFire2Do(int d)       { inSecond = appStep(inSecond, d, IN_KEYS); napp_cfg_set("button2", inSecond); }
static void appColourDo(int d)      { vColour = appStep(vColour, d, 3); napp_cfg_set("colour", vColour); }
static void appResetDo(int d)       { (void)d; appAgain = true; napp_help_close(); }
static void appPause(bool on)
{
    boxQuiet(on);
    if (!on && appAgain)
    {
        hReset(true);
        asStep = asName[0] != 0 && asGame ? 1 : 0;
    }
    appAgain = false;
    inDown = true;
    inWas  = 0;
}

static const char *appHelp[] = {
    " The keys: the H89's  PAUSE: ESC",
    " Arrows, joystick 1: its keypad's",
    " SYM, then 1 to 5: f1 to f5",
    "  E ERASE  B BLUE  R RED  G GRAY",
    "  T 7  U 9  V 1  W 3  X 5: the keypad",
    " H: is its monitor. B starts a disk",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "The button is", appFire, appFireDo },
    { "Button 2 is", appFire2, appFire2Do },
    { "The screen", vColourIs, appColourDo },
    { "Start it again", NULL, appResetDo },
    { "On a TMS9918A", t8ViewIs, t8ViewDo },
};
static bool appShot(t_NappShot *s)
{
    s->w    = 480;
    s->h    = 400;
    s->line = t8Line;
    return true;
}
#define NAPP_SHOT           appShot
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           (t8Wide() ? 7 : 8)
#define NAPD_REDRAW         hRedraw
#define NAPD_PAUSE(c, on)   appPause(on)
#define NAPD_TITLE          "Heathkit H89"
#define NAPD_HINT           "a disk, .h8d"
#define NAPD_NOFILE
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x20000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuH89_Line
#define NAPD_RUN            NabuH89_Run
#include "../napp_drv.inl"
