// pmd85.c - the Tesla PMD 85-1 for the NABU picoZ80 as a native program (.nap): its driver, NabuPmd.c, built with napp_fw.h as the
// firmware, and napp_drv.inl. In the menu's plugins/ folder it opens ROM modules (.rmm, .mrm), tapes (.ptp, .pmd) and .zip in a folder
// named pmd85 (manifest.txt); started on its own: BASIC, and its menu, for the online games. Its ROMs are the user's: MAME's pmd851.zip in
// plugins/pmd85. A module starts by itself, a tape's first program too; what is saved goes to nabu/pmd85/saved.ptp.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

#define MOD_MOST            0x8000u
static bool appTape(const uint8_t *d, uint32_t n)
{
    if (n > 65 && d[0] == 63 && d[1] == 0)
        d += 2;
    return n > 65 && d[0] == 0xFF && d[15] == 0xFF && d[16] == 0 && d[31] == 0 && d[32] == 0x55 && d[47] == 0x55;
}
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return appTape(d, n) || (n >= 16 && n <= MOD_MOST) ? NULL : "Not a PMD 85 module or tape";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".rmm") == 0 || strcasecmp(dot, ".mrm") == 0 || strcasecmp(dot, ".ptp") == 0 || strcasecmp(dot, ".pmd") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "PMD 85: network"
#define TN_SERVERS          "ec.tnfs.io", "apps.irata.online", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "pmd85"
#define LB_MAX              0x20000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0D
#include "../napp_lobby.inl"
#include "../napp_fujidw.inl"
#include "NabuPmd.c"

#define APP_FILE            0x90000u                    // The file as it is, or unpacked; then what is saved, and the file that it goes to.
static uint8_t  *appAt(uint32_t n)  { return NMSX_CART(&nfwCpu) + n; }
static uint32_t  appRoom(void)  { return (uint32_t)(MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE; }
static uint8_t   appBasic[0x2400];                      // The BASIC's module.
static uint8_t   appWith;                               // What it starts: 0 nothing but the monitor, 1 BASIC or a module, 2 a tape.
static bool      appRun;                                // RUN, as the tape has stopped.
static uint32_t  appGot;

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static uint8_t inFire1, inFire2, inSym;
static const struct { const char *name; uint8_t key; } inKeys[] = {
    { "Space", 5 }, { "EOL", IN_EOL + 1 }, { "STOP", K_STOP }, { "K0", 1 }, { "K1", 6 }, { "K2", 11 }, { "K3", 16 }, { "K4", 21 }, { "K5", 26 },
    { "K6", 31 }, { "K7", 36 }, { "K8", 41 }, { "K9", 46 }, { "K10", 51 }, { "K11", 56 }, { "WRK", IN_WRK + 1 }, { "INS", IN_INS + 1 },
    { "DEL", IN_DEL + 1 }, { "C-D", IN_CD + 1 }, { "CLR", IN_CLR + 1 }, { "RCL", IN_RCL + 1 }, { "Left", IN_LEFT + 1 }, { "Right", IN_RIGHT + 1 },
    { "To the left", IN_TOLEFT + 1 }, { "To the right", IN_TORIGHT + 1 }, { "HOME", IN_HOME + 1 }, { "END", IN_END + 1 }
};
#define IN_KEYS             (int)(sizeof(inKeys) / sizeof(inKeys[0]))
#define IN_WAIT             0xFE                        // In what is typed: a second and a half.

static void inOne(int b)
{
    if (b == 0xE8)
        inSym = 180;
    else if (b == 0xE9)                                 // PAUSE.
        inPut(K_STOP);
    else if (b == 0x84)                                 // A joystick's button 2.
        inPut(inKeys[inFire2].key);
    else if (b < 0x80)
    {
        bool sym = inSym > 0;
        inSym = 0;
        if (sym && ((b >= '0' && b <= '9') || b == '-' || b == '='))
            inPut((uint8_t)((b == '-' ? 10 : b == '=' ? 11 : b - '0') * 5 + 1));
        else if (sym)
        {
            static const char by[] = "widclrhe";
            static const uint8_t key[] = { IN_WRK, IN_INS, IN_DEL, IN_CD, IN_CLR, IN_RCL, IN_HOME, IN_END };
            const char *at = b != 0 ? strchr(by, b | 32) : NULL;
            if (at != NULL)
                inPut((uint8_t)(key[at - by] + 1));
        }
        else
            inPut(inFor(b));
    }
}

// The keys that start what is there.
static void appKeys(void)
{
    char text[24];
    inOut  = inEnd = 0;
    appRun = false;
    appGot = kGot;
    if (appWith == 0)
        return;
    inPut(IN_WAIT);
    if (appWith == 1)
    {
        inType("basic 0\r");
        return;
    }
    const uint8_t *h = kTape + (kRaw ? 48 : 50);        // Its number, and what it is.
    if (h[1] == '>')
    {
        inType("basic 0\r");
        inPut(IN_WAIT);
        inPut(IN_WAIT);
        snprintf(text, sizeof(text), "load %02x\r", h[0]);
        appRun = true;
    }
    else
        snprintf(text, sizeof(text), "mgld %02x\r", h[0]);
    inType(text);
}

static void appSave(void)                               // What was written, to the end of saved.ptp; of saved2.ptp when that is full.
{
    char        path[120];
    const char *root = NabuMenu_StartDir();
    uint32_t    size = 0;
    bool        dir = false;
    uint8_t    *to = appAt(APP_FILE + K_KEEP);
    kSaves = false;
    for (int n = 1; ; n++)
    {
        if (n > 9)                                      // (Never over what is there.)
        {
            debugf("PMD 85: no room for what is saved");
            kNewN = 0;
            return;
        }
        snprintf(path, sizeof(path), n == 1 ? "%s%spmd85/saved.ptp" : "%s%spmd85/saved%d.ptp", root, root[0] != 0 ? "/" : "", n);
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
    debugf("PMD 85: %s, %u bytes and %u before", ok ? "saved" : "cannot be saved", (unsigned)kNewN, (unsigned)size);
    if (kSize == 0 && kNewN > 65)                       // There is no tape: it is that one now.
    {
        memcpy(appAt(0), kNew, kNewN);
        kPut(appAt(0), kNewN);
    }
    kNewN = 0;
}

static bool appAgain;
static void pControls(t_Z80CPU *cpu)
{
    if (kSaves && i80.t - kWrote > 2 * P_HZ)
        appSave();
    if (appRun && kGot - appGot > 70 && i80.t - kPoll > P_HZ)
    {
        appRun = false;
        inType("run\r");
    }
    if (!boxControls(cpu, inOne))
        return;
    if (inSym > 0)
        inSym--;
    uint8_t p = boxPad[0];
    inStick[0] = p & NFW_LEFT ? IN_LEFT + 1 : 0;
    inStick[1] = p & NFW_RIGHT ? IN_RIGHT + 1 : 0;
    inStick[2] = p & NFW_UP ? IN_HOME + 1 : 0;
    inStick[3] = p & NFW_DOWN ? IN_END + 1 : 0;
    inFire     = (p & NFW_BTN_L) || (boxHeld & 0x80) ? inKeys[inFire1].key : 0;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static bool __attribute__((optimize("Os"))) appRoms(uint8_t *work)
{
    static const char *const mon[] = { "pmd85-1.bin", "monit1.rom", NULL }, *const bas[] = { "pmd85-1.bas", "basic1.rom", NULL };
    boxZip = "pmd851";
    memset(pRam + 0x8000, 0xFF, 0x4000);
    if (!boxRom("pmd85", mon, mon[0], 0xEF50B416u, pRam + 0x8000, 0x1000, work))
        return false;
    memcpy(pRam + 0xA000, pRam + 0x8000, 0x1000);
    return boxRom("pmd85", bas, bas[0], 0x4FC37D45u, appBasic, 0x2400, work);
}

static const char *appPut(uint8_t *d, uint32_t n)       // d: the file's place, or the network's.
{
    cMod   = appBasic;
    cModN  = sizeof(appBasic);
    kSize  = kAt = 0;
    if (appTape(d, n))
    {
        if (n > K_ROOM)
            return "Too long a tape:";
        if (d != appAt(0))
            memmove(appAt(0), d, n);
        if (!kPut(appAt(0), n))
            return "Not a PMD 85 tape:";
        appWith = 2;
        debugf("PMD 85: a tape of %u bytes, %.8s", (unsigned)n, (const char *)kTape + (kRaw ? 54 : 56));
        return NULL;
    }
    if (n < 16 || n > MOD_MOST)
        return "Not a PMD 85 module or tape:";
    if (d != appAt(0))
        memmove(appAt(0), d, n);
    cMod    = appAt(0);
    cModN   = n;
    appWith = 1;
    debugf("PMD 85: a module of %u bytes, crc %08x", (unsigned)n, (unsigned)boxCrc(cMod, n));
    return NULL;
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    if (appRoom() < APP_FILE + 2 * K_KEEP)
        return "Not enough memory";
    if (!appRoms(appAt(0)))
        return "Needs plugins/pmd85/pmd851.zip";
    kNew     = appAt(APP_FILE);
    inFire1  = (uint8_t)(napp_cfg_get("button", 0) % IN_KEYS);
    inFire2  = (uint8_t)(napp_cfg_get("button2", 1) % IN_KEYS);
    vHow     = (uint8_t)(napp_cfg_get("colour", 0) % 3);
    vView    = (uint8_t)(napp_cfg_get("view", 0) % 2);
    vTmsView = (uint8_t)(napp_cfg_get("tms", 0) % 5);
    kSlow    = napp_cfg_get("slow", 0) != 0;
    if (file[0] == 0)
    {
        cMod    = appBasic;
        cModN   = sizeof(appBasic);
        appWith = 1;
        lbAsked = true;
    }
    else
    {
        uint32_t size = 0;
        bool     dir = false;
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > K_ROOM)
            return "Not a PMD 85 module or tape:";
        if (napp->sdRead(file, 0, appAt(0), size) != (int)size)
            return "Cannot read it:";
        uint8_t    *d = boxCart(appAt(0), size, APP_FILE, 16, K_ROOM, &size);
        const char *why = d == NULL ? "Not a PMD 85 module or tape:" : appPut(d, size);
        if (why != NULL)
            return why;
    }
    pReset(true);
    appKeys();
    NabuPmd_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a module to start.
{
    dwPoll();
    if (!lbGo)
        return false;
    if (kSaves)
        appSave();
    if (appPut(lbData, lbSize) != NULL)
    {
        lbTake(false);
        return false;
    }
    lbTake(true);
    nfwClearVram();
    pReset(true);
    appKeys();
    NabuPmd_Start(cpu);
    return true;
}

// ---------------------------------------------------------------------------
// The menu
// ---------------------------------------------------------------------------
static uint8_t     appKey;
static uint8_t     appStep(uint8_t at, int d, int n)    { return (uint8_t)((at + (d < 0 ? n - 1 : 1)) % n); }
static const char *appKeyIs(void)   { return inKeys[appKey].name; }
static void appKeyDo(int d)         { appKey = appStep(appKey, d, IN_KEYS); }
static void appPressDo(int d)       { (void)d; inPut(inKeys[appKey].key); napp_help_close(); }
static const char *appFire(void)    { return inKeys[inFire1].name; }
static void appFireDo(int d)        { inFire1 = appStep(inFire1, d, IN_KEYS); napp_cfg_set("button", inFire1); }
static const char *appFire2(void)   { return inKeys[inFire2].name; }
static void appFire2Do(int d)       { inFire2 = appStep(inFire2, d, IN_KEYS); napp_cfg_set("button2", inFire2); }
static const char *appHow(void)     { static const char *const is[] = { "ColorACE", "Green", "White" }; return is[vHow]; }
static void appHowDo(int d)         { vHow = appStep(vHow, d, 3); napp_cfg_set("colour", vHow); }
static const char *appView(void)
{
    static const char *const hi[] = { "All of it", "Its top" }, *const tms[] = { "All of it, small", "Its left, top", "Its right, top", "Its left, foot", "Its right, foot" };
    return picTms ? tms[vTmsView] : vView == 3 ? "Its foot" : hi[vView];
}
static void appViewDo(int d)
{
    if (picTms)
        vTmsView = appStep(vTmsView, d, 5);
    else
        vView = vView == 0 ? (d < 0 ? 3 : 1) : vView == 1 ? (d < 0 ? 0 : 3) : (d < 0 ? 1 : 0);
    napp_cfg_set(picTms ? "tms" : "view", picTms ? vTmsView : vView == 1);
}
static const char *appTapeIs(void)
{
    static char text[16];
    if (kSize == 0)
        return "None";
    snprintf(text, sizeof(text), "At %u%%", (unsigned)(kAt >= kSize ? 100 : kAt / (kSize / 100 + 1)));
    return text;
}
static void appTapeDo(int d)
{
    (void)d;
    kAt  = 0;
    kHas = false;
    kBlockNext();
}
static const char *appSlow(void)    { return kSlow ? "As the real one" : "Quick"; }
static void appSlowDo(int d)        { (void)d; kSlow = !kSlow; napp_cfg_set("slow", kSlow); }
static void appStartDo(int d)       { (void)d; appAgain = true; napp_help_close(); }
static void appPause(bool on)
{
    if (on && kSaves)                                   // It may be left now.
        appSave();
    boxQuiet(on);
    if (!on && appAgain)
    {
        if (appWith == 2)
            appTapeDo(1);
        pReset(true);
        appKeys();
    }
    appAgain = false;
}

static const char *appHelp[] = {
    " Arrows, joystick 1: its arrows, HOME, END",
    " PAUSE: STOP   SYM, then 0-9 - =: K0-K11",
    " SYM W: WRK  I: INS  D: DEL  C: C-D",
    "  L: CLR  R: RCL  H: HOME  E: END",
    " In the monitor: BASIC 0 starts BASIC",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "The button is", appFire, appFireDo },
    { "Button 2 is", appFire2, appFire2Do },
    { "The colours", appHow, appHowDo },
    { "The picture", appView, appViewDo },
    { "The tape, to its start", appTapeIs, appTapeDo },
    { "Its speed", appSlow, appSlowDo },
    { "Start it again", NULL, appStartDo },
};

// The menu's screenshot: 480 dots.
static bool nfwPicShot(t_NappShot *s);
static void appShotLine(int y, uint16_t *rgb)
{
    for (int x = 0; x < 480; x++)
        rgb[x] = vPal[picBuf[y][x >> 1] >> (x & 1 ? 0 : 4) & 15];
}
static bool appShot(t_NappShot *s)
{
    if (picTms)
        return nfwPicShot(s);
    s->w    = 480;
    s->h    = PIC_LINES;
    s->line = appShotLine;
    return true;
}
#define NAPP_SHOT           appShot
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           10
#define NAPD_REDRAW         pRedraw
#define NAPD_PAUSE(c, on)   appPause(on)
#define NAPD_TITLE          "PMD 85"
#define NAPD_HINT           "a module or a tape in a folder named pmd85"
#define NAPD_NOFILE
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x20000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuPmd_Line
#define NAPD_RUN            NabuPmd_Run
#include "../napp_drv.inl"
