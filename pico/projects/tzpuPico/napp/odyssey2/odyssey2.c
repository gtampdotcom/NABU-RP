// odyssey2.c - the Magnavox Odyssey 2 (Philips Videopac) for the NABU picoZ80 as a native program (.nap): its driver, NabuOdyssey2.c,
// built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges (zipped or not) in a
// folder named odyssey2, o2, videopac or g7000 (manifest.txt); started on its own: its menu, for the online games. The console's ROM
// is the user's: o2rom.bin (or o2bios.rom, or MAME's odyssey2.zip) in plugins/odyssey2.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

// FujiNet: its cartridge's mailbox at F20h, the online games' list, TNFS servers' files.
static bool o2IsCart(const uint8_t *d, uint32_t n);
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n < 0x400 || n > 0x10000 || !o2IsCart(d, n) ? "Not an Odyssey 2 cartridge" : NULL;
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".o2") == 0 || strcasecmp(dot, ".rom") == 0);
}
static uint8_t o2Mail[0x410];                           // Its mailbox.
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Odyssey 2: network"
#define TN_SERVERS          "apps.irata.online", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "o2"
#define LB_MAX              0x10000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define MB_MEM              o2Mail
#define MB_DATA             0
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_STATUS           0x400
#define MB_STATUS_END       0x40D
#define MB_PROTO            2
#include "../napp_fujimb.inl"
#include "NabuOdyssey2.c"

#define APP_ROOM(cpu)   ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

static bool appRoms(uint8_t *work)
{
    static const char *const names[] = { "o2rom.bin", "o2bios.rom", "o2.rom", "g7000.bin", NULL };
    return boxRom("odyssey2", names, "o2bios.rom", 0x8016A315u, o2Bios, 0x400, work);
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *to = NMSX_CART(cpu);
    uint32_t size = 0;
    bool     dir = false;
    if (!appRoms(to))
        return "Needs the console's ROM, o2rom.bin";
    inHand = (uint8_t)napp_cfg_get("hand", 0) % 3;
    inTwo  = false;
    if (file[0] == 0)                                   // Nothing in it: it waits, and the menu is there.
    {
        memset(to, 0, 0x800);
        to[0] = 0x84;                                   // JMP 400h.
        o2Cart(to, 0x800);
        lbAsked = true;
    }
    else
    {
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > APP_ROOM(cpu) - 0x1000)
            return "Not an Odyssey 2 cartridge:";
        if (napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        uint8_t *d = boxCart(to, size, APP_ROOM(cpu) - 0x1000, 0x400, 0x10000, &size);
        if (d == NULL || appCheck(d, size) != NULL)
            return "Not an Odyssey 2 cartridge:";
        o2Cart(d, size);
    }
    NabuO2_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (mb.boot)                                        // A cartridge was mounted: the console's RESET would start it.
        lbGo = true;
    if (!lbGo)
        return false;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    o2Cart(NMSX_CART(cpu), lbSize);
    nfwClearVram();
    NabuO2_Start(cpu);
    return true;
}

static int appKey = 1;                                  // Of inNames: the 1.
static int appStep(int at, int by, int to)              // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *appKeyIs(void)
{
    static char text[2];
    switch (text[0] = inNames[appKey])
    {
    case 8:    return "CLEAR";
    case 13:   return "ENTER";
    case ' ':  return "SPACE";
    case 'Y':  return "Y / YES";
    case 'N':  return "N / NO";
    }
    return text;
}
static void appKeyDo(int d)
{
    do
        appKey = appStep(appKey, d, 47);
    while (inNames[appKey] == 1);
}
static void appPressDo(int d)       { (void)d; kLeft[appKey] = 7; debugf("Odyssey2 menu: pressed %s", appKeyIs()); napp_help_close(); }
static const char *appHand(void)
{
    static const char *const is[] = { "Both", "The left one", "The right one" };
    return is[inHand];
}
static void appHandDo(int d)        { inHand = (uint8_t)appStep(inHand, d, 2); inTwo = false; napp_cfg_set("hand", inHand); }
static void appResetDo(int d)       { (void)d; o2Power(); debugf("Odyssey2 menu: reset"); napp_help_close(); }

static const char *appHelp[] = {
    " Joystick 1, or the arrows and YES",
    " Its letters and numbers are the NABU's",
    " SELECT GAME: press a number, mostly 1",
    " Go is ENTER, DEL is CLEAR",
    " One player: which joystick a game",
    "  reads differs, so it moves both",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "Player 1 has", appHand, appHandDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Reset and start it", NULL, appResetDo },
};
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           6
#define NAPD_REDRAW         o2Redraw
#define NAPD_PAUSE(c, on)   boxQuiet(on)
#define NAPD_TITLE          "Odyssey 2"
#define NAPD_HINT           "a cartridge in a folder named odyssey2"
#define NAPD_NOFILE
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x10000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuO2_Line
#define NAPD_RUN            NabuO2_Run
#include "../napp_drv.inl"
