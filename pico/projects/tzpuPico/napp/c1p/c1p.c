// c1p.c - the Ohio Scientific Challenger 1P for the NABU picoZ80 as a native program (.nap): its driver, NabuOsi.c, built with napp_fw.h
// as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens disks (.65d) anywhere, and BASIC's listings (.bas, .txt),
// the monitor's tapes (.lod) and .zip in a folder named c1p (manifest.txt); started on its own: BASIC, and its menu, for the online games.
// Its ROMs are the user's: MAME's c1p.zip in plugins/c1p. What is there starts by itself; what BASIC saves goes to nabu/c1p/saved.bas.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

#define DISK_MOST           (80u * 2304u)
#define TEXT_MOST           0x20000u
static bool appDisk(const uint8_t *d, uint32_t n)       // Whole tracks; the first has where it goes, and its pages.
{
    return n >= 2304 && n <= DISK_MOST && n % 2304 == 0 && d[2] >= 1 && d[2] <= 8 && d[0] < 0xA0;
}
static bool appText(const uint8_t *d, uint32_t n)
{
    if (n < 4 || n > TEXT_MOST)
        return false;
    for (uint32_t i = 0; i < n; i++)
        if (d[i] >= 127 || (d[i] < 32 && d[i] != 0 && d[i] != 9 && d[i] != 10 && d[i] != 13 && d[i] != 26))
            return false;
    return true;
}
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return appDisk(d, n) || appText(d, n) ? NULL : "Not a C1P disk or listing";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".65d") == 0;
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "C1P: network"
#define TN_SERVERS          "apps.irata.online", "ec.tnfs.io", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "osic1p"
#define LB_MAX              0x30000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0D
#include "../napp_lobby.inl"
#include "../napp_fujibs.inl"
#include "NabuOsi.c"

#define APP_FILE            0x60000u                    // The file as it is, or unpacked; then what is saved, and the file that it goes to.
static uint8_t  *appAt(uint32_t n)  { return NMSX_CART(&nfwCpu) + n; }
static uint32_t  appRoom(void)  { return (uint32_t)(MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE; }
static char      appPath[200];                          // The disk's file; "": its changes are not kept.
static uint32_t  appSize;                               // As it is there.
static bool      appRun, appRuns;                       // RUN is to be typed as the listing ends; it says so itself.

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static uint8_t inFire1, inFire2;
static const struct { const char *name; uint16_t key; } inKeys[] = {
    { "Joystick's fire", IN_FIRE }, { "Space", IN_SPACE }, { "Return", IN_RETURN }, { "ESC", IN_ESC }, { "RUB OUT", IN_RUB }, { "LINE FEED", IN_FEED },
    { "REPEAT", IN_REPEAT }, { "CTRL C", IN_AT(2, 6) | K_CTRL }, { "SHIFT O", IN_AT(5, 5) | K_SHIFT }, { "D", IN_AT(3, 6) }, { "C", IN_AT(2, 6) }, { "W", IN_AT(4, 7) },
    { "M", IN_AT(2, 2) }, { "1", IN_AT(7, 7) }, { "2", IN_AT(7, 6) }, { "3", IN_AT(7, 5) }, { "4", IN_AT(7, 4) }, { "5", IN_AT(7, 3) }, { "6", IN_AT(7, 2) },
    { "7", IN_AT(7, 1) }, { "8", IN_AT(6, 7) }, { "9", IN_AT(6, 6) }, { "0", IN_AT(6, 5) }, { "Y", IN_AT(4, 3) }, { "N", IN_AT(2, 3) }
};
#define IN_KEYS             (int)(sizeof(inKeys) / sizeof(inKeys[0]))

static void inOne(int b)
{
    if (b == 0xE9)                                      // PAUSE.
        inPut(IN_AT(2, 6) | K_CTRL);
    else if (b == 0x84)                                 // A joystick's button 2.
        inPut(inKeys[inFire2].key);
    else if (b < 0x80)
        inPut(inFor(b));
}

// The keys that start what is there.
static void appKeys(void)
{
    inOut  = inIn = 0;
    appRun = false;
    kAt    = 0;
    inPut(K_WAIT);
    if (dDisk != NULL)
    {
        inType("d");
        return;
    }
    if (kSize > 0 && kTape[0] == '.')                   // The monitor's: addresses and bytes.
    {
        inType("m");
        inPut(K_WAIT);
        inType("l");
        return;
    }
    inType("c");
    inPut(K_WAIT);
    inType("\r");
    inPut(K_WAIT);
    inType("\r");
    if (kSize > 0)
    {
        inPut(K_WAIT);
        inType("load\r");
        appRun = true;
    }
}

static void appSaveText(void)                           // What BASIC said, to the end of saved.bas; of saved2.bas when that is full.
{
    char        path[120];
    const char *root = NabuMenu_StartDir();
    uint32_t    size = 0;
    bool        dir = false;
    uint8_t    *to = appAt(APP_FILE + K_KEEP);
    for (int n = 1; ; n++)
    {
        if (n > 9)                                      // (Never over what is there.)
        {
            debugf("C1P: no room for what is saved");
            kNewN = 0;
            return;
        }
        snprintf(path, sizeof(path), n == 1 ? "%s%sc1p/saved.bas" : "%s%sc1p/saved%d.bas", root, root[0] != 0 ? "/" : "", n);
        if (!napp->sdSize(path, &size, &dir))
        {
            size = 0;
            break;
        }
        if (!dir && size + kNewN <= K_KEEP && napp->sdRead(path, 0, to, size) == (int)size)
            break;
    }
    memcpy(to + size, kNew, kNewN);
    bool ok = napp->sdWrite(path, to, size + kNewN);
    debugf("C1P: %s, %u bytes and %u before", ok ? "saved" : "cannot be saved", (unsigned)kNewN, (unsigned)size);
    kNewN = 0;
}

static void appSaveDisk(void)
{
    if (dLow <= dHigh && appPath[0] != 0 && dDisk != NULL)
    {
        bool ok;
        if (dSize == appSize && NAPP_HAS(napp, sdWriteAt))
            ok = napp->sdWriteAt(appPath, dLow * D_TRACK, dDisk + dLow * D_TRACK, (dHigh - dLow + 1u) * D_TRACK);
        else
            ok = napp->sdWrite(appPath, dDisk, dSize);
        if (ok)
            appSize = dSize;
        debugf("C1P: tracks %u to %u %s", dLow, dHigh, ok ? "written" : "cannot be written");
    }
    dLow  = 255;
    dHigh = 0;
}
static void appSave(void)
{
    if (kNewN > 0)
        appSaveText();
    if (dLow <= dHigh)
        appSaveDisk();
}

static bool appAgain;
static void oControls(t_Z80CPU *cpu)
{
    uint32_t now = oNow();
    bsPoll();
    if (kNewN > 0 && now - kWrote > 2 * O_HZ)
        appSaveText();
    if (dLow <= dHigh && !dPuts && now - dTouched > O_HZ)
        appSaveDisk();
    if (appRun && kAt >= kSize && kPolls > 200)         // BASIC asks the tape for more: SPACE ends LOAD.
    {
        appRun = false;
        inPut(IN_SPACE);
        inPut(K_WAIT);
        if (!appRuns)
            inType("run\r");
    }
    if (kAt < kSize)
        kPolls = 0;
    if (!boxControls(cpu, inOne))
        return;
    uint8_t p = boxPad[0];
    inStick = (uint8_t)((p & NFW_LEFT ? 2 : 0) | (p & NFW_RIGHT ? 4 : 0) | (p & NFW_DOWN ? 8 : 0) | (p & NFW_UP ? 16 : 0));
    inFire  = (p & NFW_BTN_L) || (boxHeld & 0x80) ? inKeys[inFire1].key : 0;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static bool __attribute__((optimize("Os"))) appRoms(uint8_t *work)
{
    static const struct { const char *name; uint32_t crc; uint8_t *to; } is[] = {
        { "basus01.u9", 0xF4F5DEC0u, oBasic }, { "basus02.u10", 0x0039EF6Au, oBasic + 0x800 }, { "basus03.u11", 0xCA25F8C1u, oBasic + 0x1000 },
        { "basus04.u12", 0x8EE6030Eu, oBasic + 0x1800 }, { "monde01.u13", 0x95A44D2Eu, oMon }, { "chgsup2.u41", 0x735F5E0Au, oFont }
    };
    for (int i = 0; i < 6; i++)
    {
        const char *names[] = { is[i].name, NULL };
        if (!boxRom("c1p", names, names[0], is[i].crc, is[i].to, 0x800, work))
            return false;
    }
    static const char *const fixed[] = { "basic3.rom", NULL };      // BASIC without its fault with strings, if it is there.
    (void)boxRom("c1p", fixed, fixed[0], 0xAC37D575u, oBasic + 0x1000, 0x800, work);
    return true;
}

static const char *appPut(uint8_t *d, uint32_t n)       // d: the file's place, or the network's.
{
    const char *why = appCheck(d, n);
    if (why != NULL)
        return "Not a C1P disk or listing:";
    dDisk = NULL;
    kSize = kAt = 0;
    dTrk  = 0;
    dLow  = 255;
    dHigh = 0;
    if (d != appAt(0))
        memmove(appAt(0), d, n);
    if (appDisk(appAt(0), n))
    {
        dDisk   = appAt(0);
        dSize   = n;
        debugf("C1P: a disk of %u tracks", (unsigned)(n / 2304));
        return NULL;
    }
    kTape = appAt(0);                                   // A line ends with a carriage return.
    for (uint32_t i = 0; i < n && kTape[i] != 26; i++)
        if (kTape[i] == 10 ? i == 0 || kTape[i - 1] != 13 : kTape[i] != 0)
        {
            uint8_t v = kTape[i];
            kTape[kSize++] = v == 10 ? 13 : v == 9 ? ' ' : v;
            if (v == 13 && i + 1 < n && kTape[i + 1] == 10)
                i++;
        }
    if (kSize > 0 && kTape[kSize - 1] != 13)
        kTape[kSize++] = 13;
    uint32_t at = kSize;
    while (at > 0 && kTape[at - 1] <= ' ')
        at--;
    while (at > 0 && kTape[at - 1] != 13)
        at--;
    appRuns = kSize - at >= 3 && (kTape[at] | 32) == 'r' && (kTape[at + 1] | 32) == 'u' && (kTape[at + 2] | 32) == 'n';
    debugf("C1P: a listing of %u bytes", (unsigned)kSize);
    return NULL;
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    if (appRoom() < APP_FILE + 2 * K_KEEP)
        return "Not enough memory";
    if (!appRoms(appAt(0)))
        return "Needs plugins/c1p/c1p.zip";
    kNew     = appAt(APP_FILE);
    inFire1  = (uint8_t)(napp_cfg_get("button", 0) % IN_KEYS);
    inFire2  = (uint8_t)(napp_cfg_get("button2", 1) % IN_KEYS);
    vGreen   = (uint8_t)(napp_cfg_get("green", 0) & 1);
    vTmsView = (uint8_t)(napp_cfg_get("tms", 0) % 3);
    fWide    = napp_cfg_get("wide", 0) != 0;
    appPath[0] = 0;
    dDisk    = NULL;
    if (file[0] == 0)
        lbAsked = true;                                 // BASIC, and the menu.
    else
    {
        uint32_t size = 0;
        bool     dir = false;
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > DISK_MOST)
            return "Not a C1P disk or listing:";
        if (napp->sdRead(file, 0, appAt(0), size) != (int)size)
            return "Cannot read it:";
        uint32_t    had = size;
        uint8_t    *d = boxCart(appAt(0), size, APP_FILE, 4, DISK_MOST, &size);
        const char *why = d == NULL ? "Not a C1P disk or listing:" : appPut(d, size);
        if (why != NULL)
            return why;
        if (had == size && dDisk != NULL)
            napp_strlcpy(appPath, file, sizeof(appPath));
        appSize = size;
    }
    oReset(true);
    appKeys();
    NabuOsi_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a disk to start.
{
    if (!lbGo)
        return false;
    appSave();
    if (appCheck(lbData, lbSize) != NULL)
    {
        lbTake(false);
        return false;
    }
    appPath[0] = 0;
    (void)appPut(lbData, lbSize);
    lbTake(true);
    nfwClearVram();
    oReset(true);
    appKeys();
    NabuOsi_Start(cpu);
    return true;
}

// ---------------------------------------------------------------------------
// The menu
// ---------------------------------------------------------------------------
static uint8_t     appKey = 1;
static uint8_t     appStep(uint8_t at, int d, int n)    { return (uint8_t)((at + (d < 0 ? n - 1 : 1)) % n); }
static const char *appKeyIs(void)   { return inKeys[appKey].name; }
static void appKeyDo(int d)         { appKey = appStep(appKey, d, IN_KEYS); }
static void appPressDo(int d)       { (void)d; inPut(inKeys[appKey].key); napp_help_close(); }
static const char *appFire(void)    { return inKeys[inFire1].name; }
static void appFireDo(int d)        { inFire1 = appStep(inFire1, d, IN_KEYS); napp_cfg_set("button", inFire1); }
static const char *appFire2(void)   { return inKeys[inFire2].name; }
static void appFire2Do(int d)       { inFire2 = appStep(inFire2, d, IN_KEYS); napp_cfg_set("button2", inFire2); }
static const char *appGreen(void)   { return vGreen ? "Green" : "White"; }
static void appGreenDo(int d)       { (void)d; vGreen ^= 1; napp_cfg_set("green", vGreen); }
static const char *appWide(void)    { return fWide ? "64 across" : "32 across"; }
static void appWideDo(int d)        { (void)d; fWide = !fWide; napp_cfg_set("wide", fWide); }
static const char *appView(void)    { static const char *const is[] = { "All, small", "Its left 32", "Its right 32" }; return is[vTmsView]; }
static void appViewDo(int d)        { vTmsView = appStep(vTmsView, d, 3); napp_cfg_set("tms", vTmsView); }
static void appStartDo(int d)       { (void)d; appAgain = true; napp_help_close(); }
static void appPause(bool on)
{
    if (on)                                             // It may be left now.
        appSave();
    boxQuiet(on);
    if (!on && appAgain)
    {
        oReset(true);
        appKeys();
    }
    appAgain = false;
}

static const char *appHelp[] = {
    " Arrows, joystick 1: its joystick 1",
    " PAUSE: CTRL C, stops a BASIC program",
    " The key letters are capitals, always",
    " BASIC: SAVE, LIST: nabu/c1p/saved.bas",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "The button is", appFire, appFireDo },
    { "Button 2 is", appFire2, appFire2Do },
    { "Online games in", appWide, appWideDo },
    { "Without colour", appGreen, appGreenDo },
    { "Start it again", NULL, appStartDo },
    { "64 across: see", appView, appViewDo },           // (A TMS9918A's: the last.)
};

// The menu's screenshot: 480 dots if it is 64 across.
static bool nfwPicShot(t_NappShot *s);
static void appShotLine(int y, uint16_t *rgb)
{
    for (int x = 0; x < 480; x++)
        rgb[x] = vPal[picBuf[y][x >> 1] >> (x & 1 ? 0 : 4) & 15];
}
static bool appShot(t_NappShot *s)
{
    if (!vWas)
        return nfwPicShot(s);
    s->w    = 480;
    s->h    = PIC_LINES;
    s->line = appShotLine;
    return true;
}
#define NAPP_SHOT           appShot
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           (picTms ? 9 : 8)
#define NAPD_REDRAW         oRedraw
#define NAPD_PAUSE(c, on)   appPause(on)
#define NAPD_TITLE          "Challenger 1P"
#define NAPD_HINT           "a disk, .65d"
#define NAPD_NOFILE
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x20000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuOsi_Line
#define NAPD_RUN            NabuOsi_Run
#include "../napp_drv.inl"
