// channelf.c - the Fairchild Channel F for the NABU picoZ80 as a native program (.nap): its driver, NabuChf.c, built with napp_fw.h
// as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens Videocarts (zipped or not) in a folder named channelf,
// chanf or fairchild (manifest.txt); started on its own: the games in the console, and its menu, for the online games. The console's
// ROMs are the user's: sl31253.bin (or sl90025.bin) and sl31254.bin, or MAME's channelf.zip, in plugins/channelf.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

// FujiNet: its cartridge's mailbox at F800h, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n < 0x200 || n > 0x40000 || d[0] != 0x55 ? "Not a Channel F cartridge" : NULL;
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".chf") == 0 || strcasecmp(dot, ".rom") == 0);
}
static uint8_t chRam[0x8000];                           // A FujiNet cartridge's RAM, and its mailbox.
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Channel F: network"
#define TN_SERVERS          "apps.irata.online", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "channelf"
#define LB_MAX              0x10000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define MB_MEM              chRam
#define MB_DATA             0x7800
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_STATUS           0x7C00
#define MB_STATUS_END       0x7CFC
#define MB_PROTO            2
#include "../napp_fujimb.inl"
#include "NabuChf.c"

#define APP_ROOM(cpu)   ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

static bool appRoms(uint8_t *work)
{
    static const char *const first[] = { "sl31253.bin", "sl31253.rom", NULL }, *const second[] = { "sl90025.bin", "sl90025.rom", NULL };
    static const char *const games[] = { "sl31254.bin", "sl31254.rom", NULL };
    return (boxRom("channelf", first, "sl31253.rom", 0x04694ED9u, chBios, 0x400, work) || boxRom("channelf", second, "sl90025.rom", 0x015C1E38u, chBios, 0x400, work)) &&
           boxRom("channelf", games, "sl31254.rom", 0x9C047BA3u, chBios + 0x400, 0x400, work);
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *to = NMSX_CART(cpu);
    uint32_t size = 0;
    bool     dir = false;
    if (!appRoms(to))
        return "Needs sl31253.bin and sl31254.bin";
    chWidth = (uint8_t)napp_cfg_get("width", 0) % 3;
    inFire  = (uint8_t)napp_cfg_get("button", 0) & 3;
    inTurn  = napp_cfg_get("turn", 0) != 0;
    if (file[0] == 0)                                   // Nothing in it: the console's own games.
    {
        chCart(to, 0);
        lbAsked = true;
    }
    else
    {
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > APP_ROOM(cpu) - 0x1000)
            return "Not a Channel F cartridge:";
        if (napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        uint8_t *d = boxCart(to, size, APP_ROOM(cpu) - 0x1000, 0x200, 0x40000, &size);
        if (d == NULL || appCheck(d, size) != NULL)
            return "Not a Channel F cartridge:";
        chCart(d, size);
    }
    NabuChf_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (!lbGo)
        return false;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    chCart(NMSX_CART(cpu), lbSize);
    nfwClearVram();
    NabuChf_Start(cpu);
    return true;
}

static const char *const appKeys[CP_ALL] = { "1 TIME", "2 HOLD", "3 MODE", "4 START", "Push down", "Pull up", "Turn left", "Turn right" };
static int appKey = CP_START;
static int appStep(int at, int by, int to)              // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *appKeyIs(void)   { return appKeys[appKey]; }
static void appKeyDo(int d)         { appKey = appStep(appKey, d, CP_ALL - 1); }
static void appPressDo(int d)       { (void)d; chTap(appKey); debugf("Channel F menu: pressed %s", appKeys[appKey]); napp_help_close(); }
static const char *appFire(void)    { return appKeys[CP_PUSH + inFire]; }
static void appFireDo(int d)        { inFire = (uint8_t)appStep(inFire, d, 3); napp_cfg_set("button", inFire); }
static const char *appTurn(void)    { return inTurn ? "Turn it" : "Move it"; }
static void appTurnDo(int d)        { (void)d; inTurn = !inTurn; napp_cfg_set("turn", inTurn); }
static const char *appHand(void)    { return inOther ? "The left one" : "The right one"; }
static void appHandDo(int d)        { (void)d; inOther = !inOther; }
static const char *appWide(void)
{
    static const char *const is[] = { "By itself", "Even dots", "As on a TV" };
    return is[chWidth];
}
static void appWideDo(int d)        { chWidth = (uint8_t)appStep(chWidth, d, 2); napp_cfg_set("width", chWidth); }
static void appResetDo(int d)       { (void)d; chPower(); debugf("Channel F menu: reset"); napp_help_close(); }

static const char *appHelp[] = {
    " Joystick 1, or the arrows, moves it",
    " Fire, the space bar, YES: push down",
    " Button 2, NO: pull up",
    " <<< and >>>: turn it left, right",
    " 1 TIME  2 HOLD  3 MODE  4 START",
    " No cartridge: 1 Tennis  2 Hockey, then",
    " 4 START (the console's own games)",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "The button is", appFire, appFireDo },
    { "Left and right", appTurn, appTurnDo },
    { "Player 1 has", appHand, appHandDo },
    { "The picture's width", appWide, appWideDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Reset and start it", NULL, appResetDo },
};
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           9
#define NAPD_REDRAW         chRedraw
#define NAPD_PAUSE(c, on)   boxQuiet(on)
#define NAPD_TITLE          "Channel F"
#define NAPD_HINT           "a cartridge in a folder named channelf"
#define NAPD_NOFILE
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x40000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuChf_Line
#define NAPD_RUN            NabuChf_Run
#include "../napp_drv.inl"
