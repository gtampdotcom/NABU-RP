// coco3.c - the Tandy Color Computer 3 for the NABU picoZ80 as a native program (.nap): its driver, NabuCoco3.c, built
// with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges and disks in a folder named
// coco3 (manifest.txt), zipped or not; started on its own it is the CoCo 3 with BASIC. Its ROM is the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#ifndef C3_LOG
#define C3_LOG(...)     debugf(__VA_ARGS__)
#endif

// FujiNet: DriveWire, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    (void)d;
    return n >= 0x8000 ? NULL : "Not a CoCo disk";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".dsk") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "CoCo 3: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "coco"
#define LB_MAX              0x60000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0D
#include "../napp_lobby.inl"
#include "../napp_fujidw.inl"
#define C3_FUJI
#include "NabuCoco3.c"

static uint8_t *cpDisk;                                 // Disk BASIC's ROM, once it is there.
static char cpFile[MAX_IC_FILENAME_LEN + 1];

// The file whole, by pieces that are asked for again if the card does not give them. NULL, or what is wrong with it.
static const char *cpRead(const char *file, uint8_t *to, uint32_t room, int *got)
{
    static char say[40];
    uint32_t    size = 0, at = 0;
    bool        dir = false, is = false;
    for (int i = 0; i < 4 && !is; i++)
        is = napp->sdSize(file, &size, &dir);
    if (!is || dir)
        return "Not found on the card:";
    if (size == 0)
        return "It is empty on the card (0 bytes):";
    if (size > room)
        return "Too big:";
    for (int bad = 0; at < size && bad < 4;)
    {
        uint32_t n = size - at < 0x8000 ? size - at : 0x8000;
        int      r = napp->sdRead(file, at, to + at, n);
        if (r > 0)
            at += (uint32_t)r;
        if (r != (int)n)
        {
            bad++;
            C3_LOG("CoCo 3: %s: %d of %u bytes read at %u", file, r, (unsigned)n, (unsigned)at);
        }
    }
    *got = (int)size;
    if (at == size)
        return NULL;
    snprintf(say, sizeof(say), "Card error at %uK of %uK:", (unsigned)(at >> 10), (unsigned)(size >> 10));
    return say;
}

static const char *cpPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *rom = napp_alloc(C3_ROM), *spare = napp_alloc(C3_SPARE), *disk = napp_alloc(0x2000);
    uint32_t room = (MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE;
    int      size = 0;
    if (rom == NULL || spare == NULL || disk == NULL || room < 0x110000)
        return "Not enough memory for";
    cpDisk = disk;
    snprintf(cpFile, sizeof(cpFile), "%s", file);
    const char *why = NabuC3_Roms(rom, NMSX_CART(cpu), NabuMenu_StartDir());
    if (why != NULL)
        return why;
    bool hard = false;
    c3Open(NMSX_CART(cpu), 0, room, "");
    if (cpFile[0] != 0 && (why = NabuC3_HardDisk(cpFile, NMSX_CART(cpu), room, &hard)) != NULL)
        return why;
    if (cpFile[0] != 0 && !hard)
    {
        if ((why = cpRead(cpFile, NMSX_CART(cpu), room, &size)) != NULL)
            return why;
    }
    if (!hard && (why = c3Open(NMSX_CART(cpu), (uint32_t)size, room, cpFile)) != NULL)
        return why;
    if (fdImg != NULL)                                  // (The scratch is after the disk, unpacked or not.)
    {
        uint32_t at = ((uint32_t)(fdImg - NMSX_CART(cpu)) + fdSize + 0xFFF) & ~0xFFFu;
        if (at + 0x100000 > room)
            return "Not enough memory for";
        if ((why = NabuC3_DiskRom(disk, NMSX_CART(cpu) + at, NabuMenu_StartDir())) != NULL)
            return why;
        if (!hard)
            NabuC3_DiskFile(cpFile, (uint32_t)size);
    }
    c3Rom   = rom;
    c3Low   = spare;
    c3Dummy = spare + C3_SLOW;
    NabuC3_Start(cpu);
    return NULL;
}

static bool cpNet(t_Z80CPU *cpu)                        // The network's: a command's next step, a disk to start.
{
    dwPoll();
    if (!lbGo)
        return false;
    uint32_t room = (MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE, n = lbSize;
    fdSave(true);                                       // What the one before it wrote.
    memcpy(NMSX_CART(cpu), lbData, n);
    lbTake(true);
    cpFile[0] = 0;
    if (c3Open(NMSX_CART(cpu), n, room, lbName) != NULL
        || NabuC3_DiskRom(cpDisk, NMSX_CART(cpu) + ((n + 0xFFF) & ~0xFFFu), NabuMenu_StartDir()) != NULL)
        return false;
    NabuC3_NoFile();
    c3Power();
    return false;
}

static const struct { const char *name; uint8_t key; } cpKeys[] = {
    { "ENTER", '\r' }, { "SPACE", ' ' }, { "Y", 'Y' }, { "N", 'N' }, { "R", 'R' }, { "C", 'C' }, { "J", 'J' }, { "K", 'K' }, { "1", '1' }, { "2", '2' },
    { "3", '3' }, { "F1", KC_F1 }, { "F2", KC_F2 }, { "BREAK", KC_BREAK }, { "CLEAR", KC_CLEAR }
};
#define CP_KEYS     (int)(sizeof(cpKeys) / sizeof(cpKeys[0]))
static int cpKey;
static int cpStep(int at, int by, int to)               // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *cpKeyIs(void)    { return cpKeys[cpKey].name; }
static void cpKeyDo(int d)          { cpKey = cpStep(cpKey, d, CP_KEYS - 1); }
static const char *cpPress(void)    { return "Press"; }
static void cpPressDo(int d)        { (void)d; c3Tap(c3KeyOf(cpKeys[cpKey].key), K_NONE); }
static const char *cpCrop(void)     { return c3Crop ? "Sharp, cut" : "All of it"; }
static void cpCropDo(int d)         { (void)d; c3Crop = !c3Crop; }
static const char *cpPan(void)      { static const char *const is[] = { "Middle, cursor", "Left", "Right" }; return is[c3Pan]; }
static void cpPanDo(int d)          { c3Pan = (uint8_t)cpStep(c3Pan, d, 2); }
static const char *cpMon(void)      { return c3Rgb ? "RGB" : "TV, composite"; }
static void cpMonDo(int d)          { (void)d; c3Rgb = !c3Rgb; c3Paint(); }
static const char *cpArt(void)      { static const char *const is[] = { "None", "As usual", "Swapped" }; return c3Rgb ? "TV only" : is[c3Art]; }
static void cpArtDo(int d)          { c3Art = (uint8_t)cpStep(c3Art, d, 2); c3Paint(); }
static const char *cpJoy(void)      { static const char *const is[] = { "Both sticks", "Right stick", "Left stick" }; return is[c3JoyAs]; }
static void cpJoyDo(int d)          { c3JoyAs = (uint8_t)cpStep(c3JoyAs, d, 2); c3JoyTwo = false; }
static const char *cpSlow(void)     { return c3JoySlow ? "It stays there" : "It springs back"; }
static void cpSlowDo(int d)         { (void)d; c3JoySlow = !c3JoySlow; }
static const char *cpMem(void)      { return c3Small ? "128K" : "512K"; }
static void cpMemDo(int d)          { (void)d; c3Small = !c3Small; c3Power(); }
static void cpResetDo(int d)        { (void)d; c3Power(); }
static const char *cpCpu(void)      { static const char *const is[] = { "6309 for OS-9", "6809", "6309" }; return is[c3Cpu]; }
static void cpCpuDo(int d)          { c3Cpu = (uint8_t)cpStep(c3Cpu, d, 2); }
static const char *cpPart(void)
{
    static char is[24];
    char        name[16] = "", cmd[32];
    if (!fdHd)
        return fdImg == NULL ? "No disk" : "It has one";
    if (hdVol == HD_OS9)
        return "OS-9";
    if (c3Prog < 0 || !fdProgram(c3Prog, name, cmd))
        name[0] = 0;
    snprintf(is, sizeof(is), "%d %s", hdVol, name);
    return is;
}
static void cpPartDo(int d)
{
    if (fdHd)
        hdNext(d);
}
static const char *cpProg(void)
{
    static char name[16];
    char        cmd[32];
    return fdImg == NULL ? "No disk" : c3Prog >= 0 && fdProgram(c3Prog, name, cmd) ? name : "None, BASIC";
}
static void cpProgDo(int d)
{
    char name[16], cmd[32];
    int  n = 0;
    while (fdImg != NULL && n < 73 && fdProgram(n, name, cmd))
        n++;
    c3Prog = cpStep(c3Prog + 1, d, n) - 1;
}

static const char *cpHelp[] = {
    " The NABU's keys are the CoCo's",
    " YES: ENTER   NO: BREAK   DEL: left",
    " PAUSE: SHIFT @    >>> F1    <<< F2",
    " SYM 1 F1  2 F2  3 ALT  4 CTRL",
    " SYM 5 CLEAR   SYM 6: small letters",
    " SYM 9: picture whole or sharp",
    " SYM 0: which part (sharp, 80 columns)",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting cpSet[] = {
    { "Press the key", cpPress, cpPressDo },
    { "Key", cpKeyIs, cpKeyDo },
    { "Wide pictures", cpCrop, cpCropDo },
    { "Part shown", cpPan, cpPanDo },
    { "Monitor", cpMon, cpMonDo },
    { "TV's extra colours", cpArt, cpArtDo },
    { "Joystick 1 is", cpJoy, cpJoyDo },
    { "Let go of it", cpSlow, cpSlowDo },
    { "Memory (restarts)", cpMem, cpMemDo },
    { "Processor (RESET)", cpCpu, cpCpuDo },
    { "Hard disk: the part", cpPart, cpPartDo },
    { "Disk: the program", cpProg, cpProgDo },
    LB_SETTING,
    { "RESET, start it", cpPress, cpResetDo },
};
#define NAPD_HELP           ((const char *const *)cpHelp)
#define NAPD_SET            cpSet
#define NAPD_NSET           14
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "CoCo 3"
#define NAPD_HINT           "a cartridge or disk in a folder named coco3"
#define NAPD_NOFILE                                     // On its own: BASIC.
#define NAPD_NET(c)         cpNet(c)
#define NAPD_KEEP           (0x80000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    cpPlug(c, f)
#define NAPD_LINE           NabuC3_Line
#define NAPD_RUN            NabuC3_Run
#include "../napp_drv.inl"
