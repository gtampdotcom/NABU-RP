// studio2.c - the RCA Studio II for the NABU picoZ80 as a native program (.nap): its driver, NabuStudio2.c, built with napp_fw.h as the
// firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges (zipped or not) in a folder named studio2, studioii or
// rca (manifest.txt); started on its own: the games in the console, and its menu, for the online games. The console's ROMs are the
// user's: studio2.rom (2K; boot0.rom is a name for it too), or MAME's studio2.zip, in plugins/studio2.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

// FujiNet: its cartridge's mailbox at E400h, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return (n >= 0x200 && n <= 0xC100 && memcmp(d, "RCA2", 4) == 0) || (n >= 0x100 && n <= 0x400) ? NULL : "Not a Studio II cartridge";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".st2") == 0 || strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".rom") == 0);
}
static uint8_t s2Mail[0x800];                           // Its mailbox.
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Studio II: network"
#define TN_SERVERS          "apps.irata.online", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "studio2"
#define LB_MAX              0x10000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define MB_MEM              s2Mail
#define MB_DATA             0
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_STATUS           0x400
#define MB_STATUS_END       0x4FC
#define MB_PROTO            2
#include "../napp_fujimb.inl"
#include "NabuStudio2.c"

#define APP_ROOM(cpu)   ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

static bool appRoms(uint8_t *work)
{
    static const char *const names[] = { "studio2.rom", "studio2.bin", "boot0.rom", "openstudio2.bin", NULL };
    static const char *const one[4][2] = { { "84932.ic11", NULL }, { "84933.ic12", NULL }, { "85456.ic13", NULL }, { "85457.ic14", NULL } };
    static const uint32_t crc[4] = { 0x283B7E65u, 0xA396B77Cu, 0xD25CF97Fu, 0x74AA724Fu };
    if (boxRom("studio2", names, NULL, 0, s2Bios, 0x800, work))
        return true;
    for (int i = 0; i < 4; i++)
        if (!boxRom("studio2", one[i], one[i][0], crc[i], s2Bios + i * 0x200, 0x200, work))
            return false;
    return true;
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *to = NMSX_CART(cpu);
    uint32_t size = 0;
    bool     dir = false;
    if (!appRoms(to))
        return "Needs the console's ROM, studio2.rom";
    inHand = (uint8_t)napp_cfg_get("hand", 0) % 3;
    inFire = (uint8_t)napp_cfg_get("button", 5) % 10;
    vLarge = napp_cfg_get("large", 0) != 0;
    inTwo  = false;
    if (file[0] == 0)                                   // Nothing in it: the console's own games.
    {
        s2Cart(to, 0);
        lbAsked = true;
    }
    else
    {
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > APP_ROOM(cpu) - 0x20000)
            return "Not a Studio II cartridge:";
        if (napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        uint8_t *d = boxCart(to, size, APP_ROOM(cpu) - 0x10000, 0x100, S2MAP_IMAGE_MAX, &size);
        if (d == NULL || appCheck(d, size) != NULL || s2Cart(d, size) != NULL)
            return "Not a Studio II cartridge:";
    }
    NabuS2_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (!lbGo)
        return false;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    if (s2Cart(NMSX_CART(cpu), lbSize) != NULL)
        s2Cart(NMSX_CART(cpu), 0);
    nfwClearVram();
    NabuS2_Start(cpu);
    return true;
}

static int  appKey = 1;
static bool appPad;
static int appStep(int at, int by, int to)              // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *appDigit(int n)  { static char text[2]; text[0] = (char)('0' + n); return text; }
static const char *appKeyIs(void)   { return appDigit(appKey); }
static void appKeyDo(int d)         { appKey = appStep(appKey, d, 9); }
static const char *appPadIs(void)   { return appPad ? "The right one" : "The left one"; }
static void appPadDo(int d)         { (void)d; appPad = !appPad; }
static void appPressDo(int d)       { (void)d; s2Tap(appPad, appKey); debugf("Studio2 menu: pressed %d", appKey); napp_help_close(); }
static const char *appFire(void)    { return appDigit(inFire); }
static void appFireDo(int d)        { inFire = (uint8_t)appStep(inFire, d, 9); napp_cfg_set("button", inFire); }
static const char *appHand(void)
{
    static const char *const is[] = { "Both", "The left one", "The right one" };
    return is[inHand];
}
static void appHandDo(int d)        { inHand = (uint8_t)appStep(inHand, d, 2); inTwo = false; napp_cfg_set("hand", inHand); }
static const char *appLarge(void)   { return vLarge ? "Large" : "As on a TV"; }
static void appLargeDo(int d)       { (void)d; vLarge = !vLarge; napp_cfg_set("large", vLarge); }
static void appResetDo(int d)       { (void)d; s2Clear = true; debugf("Studio2 menu: clear"); napp_help_close(); }

static const char *appHelp[] = {
    " The left keypad: 1 to 9, 0",
    " The right keypad: Q to O, P",
    " Joystick 1, or the arrows: 2 4 6 8",
    " Fire, the space bar, YES: 5",
    " DEL is CLEAR. No cartridge: CLEAR, then",
    "  1 Doodle 2 Patterns 3 Bowling",
    "  4 Freeway 5 Addition",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "On the keypad", appPadIs, appPadDo },
    { "Press it now", NULL, appPressDo },
    { "Press CLEAR now", NULL, appResetDo },
    { "The button is", appFire, appFireDo },
    { "Player 1 has the keypad", appHand, appHandDo },
    { "The picture", appLarge, appLargeDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           9
#define NAPD_REDRAW         s2Redraw
#define NAPD_PAUSE(c, on)   boxQuiet(on)
#define NAPD_TITLE          "Studio II"
#define NAPD_HINT           "a cartridge in a folder named studio2"
#define NAPD_NOFILE
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x20000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuS2_Line
#define NAPD_RUN            NabuS2_Run
#include "../napp_drv.inl"
