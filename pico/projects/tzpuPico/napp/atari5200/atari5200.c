// atari5200.c - the Atari 5200 for the NABU picoZ80 as a native program (.nap): the Atari 800XL's driver (atari8/NabuA8.c with
// A8_5200, NabuA52.inl) built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens .a52
// cartridges anywhere, and .bin, .rom, .car and .zip in a folder named atari5200 (manifest.txt). Started by itself: its menu, for the
// online games. Its BIOS is the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#ifndef A8_LOG
#define A8_LOG(...)     debugf(__VA_ARGS__)
#endif

// FujiNet: its cartridge's mailbox at B000h, the online games' list, TNFS servers' files.
static const char *appCheck(uint32_t n)     { return n < 0x1000 || n > 0x80010 ? "Not an Atari 5200 cartridge" : NULL; }
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".a52") == 0 || strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".car") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Atari 5200: network"
#define TN_SERVERS          "apps.irata.online/ATARI-5200", "fujinet.online", "ec.tnfs.io/atari5200", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "atari5200"
#define LB_MAX              0x80010
#define LB_CHECK(name, d, n) appCheck(n)
#define FN_EOL              0x9B
#include "../napp_lobby.inl"
#define MB_SIZE             0x500
#define MB_DATA             0
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_STATUS           0x400
#define MB_STATUS_END       0x4FC
#define MB_PROTO            1
#include "../napp_fujimb.inl"
// Its edge has no R/W: a read of B500 + n chooses a register, of B600 + v gives it v, of B700 + b sends b.
static uint8_t appReg;
static uint8_t appMail(uint16_t a)
{
    uint8_t v = (uint8_t)a;
    switch (a >> 8)
    {
        case 0xB5:
            if (v < 0x80)
                appReg = v;
            else if (v >= 0xF0 && v < 0xF3)             // JMP (FFFC), to start what was had.
                return (uint8_t)(v == 0xF0 ? 0x6C : v == 0xF1 ? 0xFC : 0xFF);
            break;
        case 0xB6:
            mbReg(appReg, v);
            if (appReg == 0x11 && lbGo)
                mbMem[0x41C] = 1;                       // Armed.
            break;
        default: mbTx(v); break;
    }
    return 0xFF;
}
#define A52_MAIL            mbOn
#define A52_MAILMEM         mbMem
#define A52_MAILRD(a)       appMail(a)
#define A8_5200
#include "../atari8/NabuA8.c"

#define APP_ROOM(cpu)   ((nfwBanks - NABU_MSX_CART_BANK) * 65536u)
static uint8_t  appBios[0x800];
static uint8_t  appKey;                                 // The menu's: the key that it presses.

static bool appHaveBios(t_Z80CPU *cpu, const char *file)
{
    static const char *const names[] = { "5200.rom", "atari5200.rom", "ROM_5200_A", "5200a.rom", "bios.rom", NULL };
    static const char *const dirs[]  = { "%splugins/atari5200/%s", "%satari5200/%s", "%splugins/atari8/%s", "%s%s", NULL };
    const char *root = NabuMenu_StartDir();
    char        base[80], path[200];
    snprintf(base, sizeof(base), "%s%s", root, root[0] != 0 ? "/" : "");
    for (int d = 0; dirs[d] != NULL; d++)
        for (int i = 0; names[i] != NULL; i++)
        {
            snprintf(path, sizeof(path), dirs[d], base, names[i]);
            if (nfwRead(path, appBios, sizeof(appBios)) == (int)sizeof(appBios))
                return true;
        }
    const char *slash = strrchr(file, '/');             // Beside the cartridge.
    for (int i = 0; slash != NULL && names[i] != NULL; i++)
    {
        snprintf(path, sizeof(path), "%.*s%s", (int)(slash + 1 - file), file, names[i]);
        if (nfwRead(path, appBios, sizeof(appBios)) == (int)sizeof(appBios))
            return true;
    }
    for (int d = 0; dirs[d] != NULL; d++)               // MAME's set.
    {
        snprintf(path, sizeof(path), dirs[d], base, "a5200.zip");
        int n = nfwRead(path, NMSX_CART(cpu), 0x10000);
        if (n > 0 && (zipRead(NMSX_CART(cpu), (uint32_t)n, "5200.rom", 0x4248D3E3u, appBios, 0x800) ||
                      zipRead(NMSX_CART(cpu), (uint32_t)n, "5200a.rom", 0xC2BA2613u, appBios, 0x800)))
            return true;
    }
    return false;
}

static void appRun(t_Z80CPU *cpu)
{
    mbOn   = a52Fuji(NMSX_CART(cpu));
    appReg = 0;
    mbStart();
    mbMem[0x412] = 3;                                   // What it serves: a program that has the mailbox.
    mbMem[0x415] = 1;
    NabuA8_Start(cpu, appBios, NMSX_CART(cpu));
}

// A zip's first file that is as big as a cartridge, to out: its size, 0 there is none.
static uint32_t __attribute__((optimize("Os"))) appUnzip(const uint8_t *z, uint32_t size, uint8_t *out, uint32_t max)
{
    int            files = 0;
    const uint8_t *dir = zipDir(z, size, &files);
    for (int i = 0; dir != NULL && i < files && dir + 46 <= z + size && zip32(dir) == 0x02014B50; i++)
    {
        uint32_t n = zip32(dir + 24), len = (uint32_t)(dir[28] | (dir[29] << 8));
        char     name[128];
        if (n >= 0x1000 && n <= max && len < sizeof(name) && dir + 46 + len <= z + size)
        {
            memcpy(name, dir + 46, len);
            name[len] = 0;
            if (zipRead(z, size, name, zip32(dir + 16), out, n))
                return n;
        }
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    return 0;
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t    *to = NMSX_CART(cpu);
    uint32_t    size = 0, room = APP_ROOM(cpu);
    bool        dir = false;
    const char *why = NULL;
    if (!appHaveBios(cpu, file))
        return "Needs plugins/atari5200/5200.rom";
    if (file[0] == 0)                                   // Nothing: a cartridge that waits, the menu over it.
    {
        static const uint8_t wait[3] = { 0x4C, 0x00, 0x40 };
        memset(to, 0xFF, 0x8000);
        memcpy(to, wait, 3);
        to[0x7FFE] = 0x00;
        to[0x7FFF] = 0x40;
        lbAsked = true;
        why = a52Open(to, 0x8000, room);
    }
    else
    {
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > room || size > 0x100000)
            return "Too big:";
        if (size == 0 || napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        if (size > 4 && memcmp(to, "PK\3\4", 4) == 0)   // A zip's first cartridge.
        {
            uint8_t *in = to + ((size + 0xFFFFu) & ~0xFFFFu);
            uint32_t n = in + 0x90000 <= to + room ? appUnzip(to, size, in, 0x90000) : 0;
            if (n == 0)
                return "No .a52 or .bin cartridge in it:";
            memmove(to, in, size = n);
        }
        why = a52Open(to, size, room);
    }
    if (why != NULL)
        return why;
    a52Paddle = napp_cfg_get("paddle", 0) != 0;         // What is kept, in the plugin's .cfg.
    a52Same   = napp_cfg_get("both", 0) != 0;
    int narrow = napp_cfg_get("middle", 0);
    appRun(cpu);
    a8Narrow = narrow != 0;
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (!lbGo)
        return false;
    bool narrow = a8Narrow;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    if (a52Open(NMSX_CART(cpu), lbSize, APP_ROOM(cpu)) != NULL)
        return false;
    nfwClearVram();
    appRun(cpu);
    a8Narrow = narrow;
    return true;
}
static const struct { const char *name; uint8_t code; } appKeys[] = {
    { "START", K5_START }, { "PAUSE", K5_PAUSE }, { "RESET", K5_RESET }, { "1", K5_1 }, { "2", K5_2 }, { "3", K5_3 }, { "4", K5_4 },
    { "5", K5_5 }, { "6", K5_6 }, { "7", K5_7 }, { "8", K5_8 }, { "9", K5_9 }, { "0", K5_0 }, { "*", K5_STAR }, { "#", K5_HASH },
};
#define APP_KEYS            (int)(sizeof(appKeys) / sizeof(appKeys[0]))
static const char *appKeyIs(void)   { return appKeys[appKey].name; }
static void appKeyDo(int d)         { appKey = (uint8_t)((appKey + (d < 0 ? APP_KEYS - 1 : 1)) % APP_KEYS); }
static void appPressDo(int d)       { (void)d; a52Press(appKeys[appKey].code); pkKeyTime = 14; napp_help_close(); }
static void appStartDo(int d)       { (void)d; a52Press(K5_START); pkKeyTime = 14; napp_help_close(); }
static const char *appStick(void)   { return a52Paddle ? "Stays (paddles)" : "Springs back"; }
static void appStickDo(int d)       { (void)d; a52Paddle = !a52Paddle; a52Centre(); napp_cfg_set("paddle", a52Paddle); }
static const char *appBoth(void)    { return a52Same ? "Both buttons" : "The upper one"; }
static void appBothDo(int d)        { (void)d; a52Same = !a52Same; napp_cfg_set("both", a52Same); }
static const char *appWide(void)    { return a8Narrow ? "The middle, sharp" : "All of it"; }
static void appWideDo(int d)        { (void)d; a8Narrow = !a8Narrow; napp_cfg_set("middle", a8Narrow); }
static void appAgainDo(int d)       { (void)d; a8Power(true); mbStart(); napp_help_close(); }

static const char *appHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Fire, the space bar, >>>: upper button",
    " <<<, B, a button 2: lower button",
    " RETURN: START, P: PAUSE, R: RESET",
    " 0 to 9, * (or -) and # (or =): keypad",
    NULL
};
static const t_NappSetting appSet[] = {
    { "Press START now", NULL, appStartDo },
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "Stick", appStick, appStickDo },
    { "Fire button is", appBoth, appBothDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    { "Picture", appWide, appWideDo },
    { "Start it again", NULL, appAgainDo },
};
#define NAPD_NOFILE
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           9
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "Atari 5200"
#define NAPD_HINT           "a cartridge, .a52"
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x20000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuA8_Line
#define NAPD_RUN            NabuA8_Run
#include "../napp_drv.inl"
