// arcadia.c - the Emerson Arcadia 2001 for the NABU picoZ80 as a native program (.nap): its driver, NabuArcadia.c, built with
// napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges (zipped or not) in a folder named
// arcadia, arcadia2001 or emerson (manifest.txt); started on its own it opens its menu, for the online games. The console has no ROM.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

// FujiNet: its cartridge's mailbox at 2B00h, the online games' list, TNFS servers' files.
static bool arIsNet(const uint8_t *d, uint32_t n);
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n < 0x400 || (n > 0x7000 && !arIsNet(d, n)) ? "Not an Arcadia cartridge" : NULL;
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".rom") == 0);
}
static uint8_t arWin[0x7000];                           // The cartridge; the mailbox is in its first 8K.
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Arcadia 2001: network"
#define TN_SERVERS          "apps.irata.online", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "arcadia"
#define LB_MAX              0x12000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define MB_MEM              arWin
#define MB_DATA             0x1B00
#define MB_SLICE            256
#define MB_SLICES           4
#define MB_STATUS           0x1C00
#define MB_STATUS_END       0x1CFC
#define MB_PROTO            2
#include "../napp_fujimb.inl"
#include "NabuArcadia.c"

#define APP_ROOM(cpu)   ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

static bool appAsked;                                   // Started without a cartridge: its menu, for the online games.

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *to = NMSX_CART(cpu);
    uint32_t size = 0;
    bool     dir = false;
    if (file[0] == 0)                                   // Nothing in it: a black picture, and the menu over it.
    {
        size = 0x400;
        memset(to, 0, size);
        to[0] = 0x04, to[1] = 0x07;                     // LODI,R0 7; STRA,R0 19F9: the screen black; HALT.
        to[2] = 0xCC, to[3] = 0x19, to[4] = 0xF9, to[5] = 0x40;
        appAsked = true;
    }
    else
    {
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size < 0x80 || size > 0x80000 || size > APP_ROOM(cpu))
            return "Not an Arcadia cartridge:";
        if (napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
    }
    const char *why = arOpen(to, size, APP_ROOM(cpu));
    if (why != NULL)
        return why;
    int w = napp_cfg_get("width", 0);                   // What is kept, in the plugin's .cfg.
    arWidth = (uint8_t)(w > 0 && w < 3 ? w : 0);
    arStays = napp_cfg_get("disc", 0) != 0;
    NabuArcadia_Start(cpu);
    if (appAsked)
        lbAsked = true;
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (!lbGo)
        return false;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    if (arOpen(NMSX_CART(cpu), lbSize, APP_ROOM(cpu)) != NULL)
        return false;
    nfwClearVram();
    NabuArcadia_Start(cpu);
    return true;
}

static const char *const appKeys[KE_NONE] = { "0", "1", "2 (fire)", "3", "4", "5", "6", "7", "8", "9", "CLEAR", "ENTER", "START", "OPTION", "SELECT" };
static int appKey = KE_START;
static int appStep(int at, int by, int to)              // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *appKeyIs(void)   { return appKeys[appKey]; }
static char appPressSays[24] = "Press START now";       // The menu's line itself: it does it, there is nothing to change.
static void appKeyDo(int d)
{
    appKey = appStep(appKey, d, KE_NONE - 1);
    snprintf(appPressSays, sizeof(appPressSays), "Press %s now", appKeys[appKey]);
}
static void appPressDo(int d)       { (void)d; arTap((uint8_t)appKey); debugf("Arcadia menu: %s", appPressSays); napp_help_close(); }
static const char *appPadIs(void)   { return kTwo ? "Player 2's" : "Player 1's"; }
static void appPadDo(int d)         { (void)d; kTwo = !kTwo; }
static const char *appDisc(void)    { return arStays ? "It stays there" : "It springs back"; }
static void appDiscDo(int d)
{
    (void)d;
    arStays = !arStays;
    for (int i = 0; i < 4; i++)
        inPot[i >> 1][i & 1] = 0x6F;
    napp_cfg_set("disc", arStays);
}
static const char *appWide(void)
{
    static const char *const is[] = { "By itself", "As on a TV", "All of it" };
    return is[arWidth];
}
static void appWideDo(int d)        { arWidth = (uint8_t)appStep(arWidth, d, 2); napp_cfg_set("width", arWidth); }
static void appResetDo(int d)       { (void)d; arPower(); debugf("Arcadia menu: reset"); napp_help_close(); }

static const char *appHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Fire, the space bar, YES: the 2 key",
    " Joystick 2: player 2",
    " 0-9: the keypad   RETURN, a button 2:",
    " its ENTER   DEL, C: its CLEAR",
    " S: START   O: OPTION   L: SELECT",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { appPressSays, NULL, appPressDo },
    { "The keypad is", appPadIs, appPadDo },
    { "The disc, let go", appDisc, appDiscDo },
    { "The picture's width", appWide, appWideDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Reset and start it", NULL, appResetDo },
};
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           8
#define NAPD_REDRAW         arRedraw
#define NAPD_PAUSE(c, on)   arQuiet(on)
#define NAPD_TITLE          "Arcadia 2001"
#define NAPD_HINT           "a cartridge in a folder named arcadia"
#define NAPD_NOFILE                                     // On its own: the online games.
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x40000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuArcadia_Line
#define NAPD_RUN            NabuArcadia_Run
#include "../napp_drv.inl"
