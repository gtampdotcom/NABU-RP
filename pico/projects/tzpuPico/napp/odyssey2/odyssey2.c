// odyssey2.c - the Magnavox Odyssey 2 (Philips Videopac) for the NABU picoZ80 as a native program (.nap): its driver, NabuOdyssey2.c,
// built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges (zipped or not) in a
// folder named odyssey2, o2, videopac or g7000 (manifest.txt); started on its own: its menu, for the online games. The console's ROM
// is the user's: o2rom.bin (or o2bios.rom, or MAME's odyssey2.zip) in plugins/odyssey2; The Voice's recordings in its voice/.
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
#define APP_CART        0x40000u                        // Of it: the cartridge's, then The Voice's.

static bool appRoms(uint8_t *work)
{
    static const char *const names[] = { "o2rom.bin", "o2bios.rom", "o2.rom", "g7000.bin", NULL };
    return boxRom("odyssey2", names, "o2bios.rom", 0x8016A315u, o2Bios, 0x400, work);
}

// Which cartridges speak: the banks of phrases to read at the start (bit 0: E4, bit 1: E8...; the others, once they are asked for),
// and the number of a speech ROM of their own.
static const struct { uint32_t crc; uint16_t banks; uint8_t rom; } appTalks[] = {
    { 0xB936BD78u, 0x01, 0 },                           // Type & Tell
    { 0xCF2F8E7Au, 0x0F, 0 },                           // Nimble Numbers Ned
    { 0x1B9F2F16u, 0xFF, 4 },                           // Sid the Spellbinder
    { 0xFC5A7F08u, 0x01, 0 },                           // Attack of the Timelord
    { 0xA6909A8Bu, 0x0F, 0 },                           // K.C.'s Krazy Chase
    { 0xB096654Eu, 0x05, 0 },                           // Killer Bees
    { 0x874F36A4u, 0x07, 0 },                           // P.T. Barnum's Acrobats
    { 0x40AE062Du, 0x01, 0 },                           // Power Lords
    { 0x3351FEDAu, 0x01, 0 },
    { 0x67069924u, 0x0B, 0 },                           // Smithereens
    { 0x1C750349u, 0x09, 0 },                           // Turtles
    { 0x9E42E766u, 0x09, 0 },
};
// Cartridges that need Europe's machine: at 60 pictures a second theirs are wrong. The setting: 0 by this list, 1 never, 2 always.
static const uint32_t appEurope[] = {
    0xFD179F6Du, 0x2DCB77F0u, 0xD0BC4EE6u,              // Clay Pigeon, Depth Charge + Marksman, Frogger (EU)
    0x6CEBAB74u, 0xE7B26A56u, 0x1EEB88F5u, 0x5C4F35D3u, // Jumping Acrobats, Red Baron
    0x7810BAD5u, 0xDF36683Fu, 0x0B2DEB61u,              // Samurai, Shark Hunter, Tutankham (EU)
};
static uint8_t appTv;
static bool    appListed;
static void appTvSet(void)          { o2Tv(appTv == 2 || (appTv == 0 && appListed)); }
static void appCart(const uint8_t *d, uint32_t n)
{
    uint32_t crc = boxCrc(d, n);
    appListed = false;
    for (int i = 0; i < (int)(sizeof(appEurope) / sizeof(appEurope[0])); i++)
        appListed |= appEurope[i] == crc;
    appTv = (uint8_t)napp_cfg_get("tv", 0) % 3;
    appTvSet();
    if (o2Eu)
        debugf("Odyssey2: 50 pictures a second");
}
static void appVoice(t_Z80CPU *cpu, const uint8_t *d, uint32_t n)
{
    uint32_t crc = boxCrc(d, n), room = APP_ROOM(cpu);
    int      i = (int)(sizeof(appTalks) / sizeof(appTalks[0]));
    while (--i >= 0 && appTalks[i].crc != crc)
        ;
    if (!napp_cfg_get("voice", 1))
        room = 0;
    voOpen(NMSX_CART(cpu) + APP_CART, room > APP_CART ? room - APP_CART : 0, i >= 0 ? appTalks[i].rom : 0);
    if (i < 0)                                          // Another: once it says something.
        return;
    for (int b = 0; b < VO_BANKS; b++)
        if (appTalks[i].banks >> b & 1)
            voRead(b);
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *to = NMSX_CART(cpu);
    uint32_t size = 0;
    bool     dir = false;
    uint32_t room = APP_ROOM(cpu) < APP_CART ? APP_ROOM(cpu) : APP_CART;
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
        if (size > room - 0x1000)
            return "Not an Odyssey 2 cartridge:";
        if (napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        uint8_t *d = boxCart(to, size, room - 0x1000, 0x400, 0x10000, &size);
        if (d == NULL || appCheck(d, size) != NULL)
            return "Not an Odyssey 2 cartridge:";
        o2Cart(d, size);
        appCart(d, size);
        appVoice(cpu, d, size);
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
    appCart(NMSX_CART(cpu), lbSize);
    appVoice(cpu, NMSX_CART(cpu), lbSize);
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
static const char *appTvIs(void)
{
    static const char *const is[] = { "Auto: 60 a second", "60 a second", "50, Europe's" };
    return appTv == 0 && o2Eu ? "Auto: 50, Europe's" : is[appTv];
}
static void appTvDo(int d)          { appTv = (uint8_t)appStep(appTv, d, 2); napp_cfg_set("tv", appTv); appTvSet(); }
static const char *appVoiceIs(void) { return !napp_cfg_get("voice", 1) ? "Off" : voHow != 0 ? "On" : "On (no files)"; }
static void appVoiceDo(int d)       { (void)d; napp_cfg_set("voice", !napp_cfg_get("voice", 1)); voReset(); if (!napp_cfg_get("voice", 1)) voHow = 0; }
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
    { "The Voice", appVoiceIs, appVoiceDo },
    { "Pictures", appTvIs, appTvDo },
    { "Reset and start it", NULL, appResetDo },
};
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           8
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
