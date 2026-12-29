// astrocade.c - the Bally Astrocade for the NABU picoZ80 as a native program (.nap): its driver, NabuAstro.c, built with
// napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges (zipped or not) in a folder
// named astrocade or bally (manifest.txt); started on its own it is the console with its built-in games. Its ROM is the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#ifndef AS_LOG
#define AS_LOG(...)     debugf(__VA_ARGS__)
#endif

// FujiNet: its cartridge's mailbox at 3B00h, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n < 0x400 || (n > 0x2000 && ((n & 0xFFF) != 0 || memcmp(d + 0x1CFC, "FUJI", 4) != 0)) ? "Not an Astrocade cartridge" : NULL;
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".rom") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Astrocade: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "astrocade"
#define LB_MAX              0x72000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define MB_SIZE             0x2000                      // All of the cartridge's window.
#define MB_DATA             0x1B00
#define MB_SLICE            256
#define MB_SLICES           4
#define MB_STATUS           0x1C00
#define MB_STATUS_END       0x1CFC
#define MB_PROTO            2
#include "../napp_fujimb.inl"
#define AS_FUJI
#include "NabuAstro.c"

#define APP_ROOM(cpu)   ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

// The console's ROM, in plugins/astrocade: astro.bin, or MAME's astrocde.zip; or one of the two older ones.
static bool appBios(uint8_t *rom, uint8_t *scratch)
{
    static const char *const name[] = { "astro.bin", "ballyhlc.bin", "bioswhit.bin" };
    static const char *const zip[] = { "astrocde.zip", "astrocdl.zip", "astrocdw.zip" };
    static const uint32_t    crc[] = { 0xEBC77F3Au, 0xD7C517BAu, 0x6EB53E79u };
    char        file[MAX_IC_FILENAME_LEN + 48];
    const char *dir = NabuMenu_StartDir();
    for (int i = 0; i < 6; i++)
    {
        uint8_t *p = scratch;
        int      k = i >> 1;
        snprintf(file, sizeof(file), "%s%splugins/astrocade/%s", dir != NULL ? dir : "", dir != NULL && dir[0] != 0 ? "/" : "", i & 1 ? zip[k] : name[k]);
        int n = ESP_readFile(file, NULL, NULL, NULL, &p, 0x40000, false, 0);
        if (!(i & 1) && n == 0x2000)
        {
            memcpy(rom, p, 0x2000);
            return true;
        }
        if ((i & 1) && n > 0 && n < 0x40000 && zipRead(scratch, (uint32_t)n, name[k], crc[k], rom, 0x2000))
            return true;
    }
    return false;
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *rom = napp_alloc(0x2000), *more = napp_alloc(0xB000), *to = NMSX_CART(cpu);
    uint32_t size = 0;
    bool     dir = false;
    if (rom == NULL || more == NULL)
        return "Not enough memory for";
    if (!appBios(rom, to))
        return "Needs astro.bin in plugins/astrocade/";
    asBios = rom;
    asCart = mbMem;
    asMore = more - 0x5000;
    if (file[0] != 0)
    {
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > 0x80000 || size > APP_ROOM(cpu))
            return "Not an Astrocade cartridge:";
        if (size == 0 || napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
    }
    const char *why = asOpen(to, size, APP_ROOM(cpu));
    if (why != NULL)
        return why;
    int by = napp_cfg_get("knob", 0);                   // What is kept, in the plugin's .cfg.
    asKnobBy = (uint8_t)(by > 0 && by < 3 ? by : 0);
    asExtra  = napp_cfg_get("ram", 0) != 0;
    NabuAstro_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (!lbGo)
        return false;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    if (asOpen(NMSX_CART(cpu), lbSize, APP_ROOM(cpu)) != NULL)
        return false;
    nfwClearVram();
    NabuAstro_Start(cpu);
    return true;
}

static const struct { const char *name; uint8_t key; } appKeys[] = {
    { "1", KP_1 }, { "2", KP_2 }, { "3", KP_3 }, { "4", KP_4 }, { "5", KP_5 }, { "6", KP_6 }, { "7", KP_7 }, { "8", KP_8 }, { "9", KP_9 }, { "0", KP_0 },
    { "=", KP_EQUALS }, { ".", KP_POINT }, { "+", KP_PLUS }, { "-", KP_MINUS }, { "x", KP_MUL }, { "/", KP_DIV }, { "%", KP_PERCENT },
    { "C", KP_C }, { "CE", KP_CE }, { "MR", KP_MR }, { "MS", KP_MS }, { "CH", KP_CH }, { "UP", KP_UP }, { "DOWN", KP_DOWN }
};
#define APP_KEYS    (int)(sizeof(appKeys) / sizeof(appKeys[0]))
static int appKey;
static int appStep(int at, int by, int to)              // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *appKeyIs(void)   { return appKeys[appKey].name; }
static char appPressSays[20] = "Press 1 now";           // The menu's line itself: it does it, there is nothing to change.
static void appKeyDo(int d)
{
    appKey = appStep(appKey, d, APP_KEYS - 1);
    snprintf(appPressSays, sizeof(appPressSays), "Press %s now", appKeys[appKey].name);
}
static void appPressDo(int d)       { (void)d; asTap(appKeys[appKey].key, KP_NONE); AS_LOG("Astrocade menu: %s", appPressSays); napp_help_close(); }
static const char *appKnob(void)    { static const char *const is[] = { "The stick too", "Joystick 2", "<<< and >>>" }; return is[asKnobBy]; }
static void appKnobDo(int d)        { asKnobBy = (uint8_t)appStep(asKnobBy, d, 2); napp_cfg_set("knob", asKnobBy); }
static const char *appLetters(void) { return asBasic ? "BASIC's" : "The keypad's"; }
static void appLettersDo(int d)     { (void)d; asBasic = !asBasic; }
static void appResetDo(int d)       { (void)d; asPower(); AS_LOG("Astrocade menu: reset%s", asExtra ? ", 44K more" : ""); napp_help_close(); }
static const char *appRam(void)     { return asExtra ? "48K" : "4K, as it was"; }
static void appRamDo(int d)         { (void)d; asExtra = !asExtra; napp_cfg_set("ram", asExtra); asPower(); }

static const char *appHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Fire, the space bar, YES: the trigger",
    " <<< and >>>: turn the knob",
    " 0-9 . + - x / % =: the keypad's keys",
    " RETURN: =  DEL: CE  C: C  H: CH",
    " S: MS  R: MR  U and D: its arrows",
    NULL
};
static const char *appHelpBasic[] = {
    " Type, words too: the keypad's shifts",
    " and its word keys are pressed for you",
    " RETURN: GO  DEL: ERASE  ESC: HALT",
    " TAB: WORDS, the next key is a word",
    " / is its division sign",
    NULL
};
static const t_NappSetting appSet[] = {
    { "Reset and start it", NULL, appResetDo },
    { "The knob is turned by", appKnob, appKnobDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Key to press", appKeyIs, appKeyDo },
    { appPressSays, NULL, appPressDo },
    { "The keys are", appLetters, appLettersDo },
    { "Memory (restarts)", appRam, appRamDo },
    LB_SETTING,
};
#define NAPD_HELP           ((const char *const *)(asBasic ? appHelpBasic : appHelp))
#define NAPD_SET            appSet
#define NAPD_NSET           8
#define NAPD_REDRAW         asRedraw
#define NAPD_PAUSE(c, on)   asQuiet(on)
#define NAPD_TITLE          "Astrocade"
#define NAPD_HINT           "a cartridge in a folder named astrocade"
#define NAPD_NOFILE                                     // On its own: the console's own games.
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x40000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuAstro_Line
#define NAPD_RUN            NabuAstro_Run
#include "../napp_drv.inl"
