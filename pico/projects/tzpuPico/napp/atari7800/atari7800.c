// atari7800.c - the Atari 7800 for the NABU picoZ80 as a native program (.nap): its driver, NabuA78.c, built with napp_fw.h as
// the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens .a78 cartridges anywhere, and .bin and .zip in a
// folder named atari7800 (manifest.txt).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#ifndef A78_LOG
#define A78_LOG(...)    debugf(__VA_ARGS__)
#endif

// FujiNet: its cartridge's mailbox at 0800h, the online games' list, TNFS servers' files.
static const char *appCheck(uint32_t n)     { return n < 0x1000 ? "Not an Atari 7800 cartridge" : NULL; }
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".a78") == 0 || strcasecmp(dot, ".bin") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Atari 7800: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "atari7800"
#define LB_MAX              0x80080
#define LB_CHECK(name, d, n) appCheck(n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define MB_SIZE             0x800
#define MB_DATA             0
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_STATUS           0x400
#define MB_STATUS_END       0x428
#define MB_PROTO            1
#include "../napp_fujimb.inl"
#define A78_FUJI
#include "NabuA78.c"

#define APP_ROOM(cpu)   ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

static uint8_t appTv, appTvOf;                          // 0 as the cartridge says (appTvOf: PAL), 1 NTSC, 2 PAL.

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *to = NMSX_CART(cpu);
    uint32_t size = 0, room = APP_ROOM(cpu);
    bool     dir = false;
    aCartRam = napp_alloc(0x20000);
    if (aCartRam == NULL)
        return "Not enough memory for";
    if (!napp->sdSize(file, &size, &dir) || dir)
        return "Cannot find it:";
    if (size > 0x100080 || size + 0x20000 > room)
        return "Too big:";
    if (size == 0 || napp->sdRead(file, 0, to, size) != (int)size)
        return "Cannot read it:";
    const char *why = aOpen(to, size, room);
    if (why != NULL)
        return why;
    int by  = napp_cfg_get("button", 0);                // What is kept, in the plugin's .cfg.
    aButton = (uint8_t)(by > 0 && by < 3 ? by : 0);
    mMiddle = napp_cfg_get("middle", 0) != 0;
    appTvOf = aPal;
    NabuA78_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (!lbGo)
        return false;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    if (aOpen(NMSX_CART(cpu), lbSize, APP_ROOM(cpu)) != NULL)
        return false;
    appTv   = 0;
    appTvOf = aPal;
    nfwClearVram();
    NabuA78_Start(cpu);
    return true;
}

static int appStep(int at, int by, int to)              // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static void appResetDo(int d)       { (void)d; aPushed(1); napp_help_close(); }
static void appSelectDo(int d)      { (void)d; aPushed(2); napp_help_close(); }
static void appPauseDo(int d)       { (void)d; aPushed(8); napp_help_close(); }
static const char *appLeft(void)    { return inSwitch & 0x40 ? "A (right)" : "B (left)"; }
static void appLeftDo(int d)        { (void)d; aLever(0x40); }
static const char *appRight(void)   { return inSwitch & 0x80 ? "A (right)" : "B (left)"; }
static void appRightDo(int d)       { (void)d; aLever(0x80); }
static const char *appButton(void)  { static const char *const is[] = { "The left one", "The right one", "Both" }; return is[aButton]; }
static void appButtonDo(int d)      { aButton = (uint8_t)appStep(aButton, d, 2); napp_cfg_set("button", aButton); }
static const char *appWide(void)    { return mMiddle ? "The middle, sharp" : "All of it"; }
static void appWideDo(int d)        { (void)d; mMiddle = !mMiddle; napp_cfg_set("middle", mMiddle); }
static void appStart(void)          { aPower(); aColours(); }
static const char *appTvIs(void)    { return appTv == 0 ? (appTvOf ? "Its own: PAL" : "Its own: NTSC") : appTv == 1 ? "NTSC" : "PAL"; }
static void appTvDo(int d)          { appTv = (uint8_t)appStep(appTv, d, 2); aPal = appTv == 0 ? appTvOf : appTv == 2; appStart(); }
static void appAgainDo(int d)       { (void)d; appStart(); napp_help_close(); }

static const char *appHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Fire, the space bar, >>>: left button",
    " <<<, B, a button 2: right button",
    " RETURN: RESET, ESC: SELECT, P: PAUSE",
    " 4 and 5: difficulties  9: the middle",
    NULL
};
static const t_NappSetting appSet[] = {
    { "Press RESET now", NULL, appResetDo },
    { "Press SELECT now", NULL, appSelectDo },
    { "Press PAUSE now", NULL, appPauseDo },
    { "Left difficulty", appLeft, appLeftDo },
    { "Right difficulty", appRight, appRightDo },
    { "Fire button is", appButton, appButtonDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Picture", appWide, appWideDo },
    { "TV (restarts)", appTvIs, appTvDo },
    { "Start it again", NULL, appAgainDo },
    LB_SETTING,
};
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           11
#define NAPD_REDRAW         aRedraw
#define NAPD_PAUSE(c, on)   aQuiet(on)
#define NAPD_TITLE          "Atari 7800"
#define NAPD_HINT           "a cartridge, .a78"
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x40000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuA78_Line
#define NAPD_RUN            NabuA78_Run
#include "../napp_drv.inl"
