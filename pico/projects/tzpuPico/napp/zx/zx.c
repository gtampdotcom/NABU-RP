// zx.c - the ZX Spectrum 128K +2 for the NABU picoZ80 as a native program (.nap): its driver, NabuZx.c, built with napp_fw.h
// as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens tapes, snapshots and TR-DOS disks (zipped or not) in
// a folder named zx or spectrum (manifest.txt); started on its own it is the +2 with its menu. Its ROMs are the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#ifndef ZX_LOG
#define ZX_LOG(...)     debugf(__VA_ARGS__)
#endif

// FujiNet: its card's mailbox and memory, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n >= 20 && d[0] == 19 && d[1] == 0 ? NULL : "Not a Spectrum tape";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".tap") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "ZX Spectrum: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "spectrum"
#define LB_MAX              0x40000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0D
#include "../napp_lobby.inl"
#define MB_SIZE             0x1000
#define MB_DATA             0
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_STATUS           0x400
#define MB_STATUS_END       0x4FC
#define MB_PROTO            1
#include "../napp_fujimb.inl"
#define ZX_FUJI
#include "NabuZx.c"

static char zpFile[MAX_IC_FILENAME_LEN + 1];

// The file whole, by pieces that are asked for again if the card does not give them. NULL, or what is wrong with it.
static const char *zpRead(const char *file, uint8_t *to, uint32_t room, int *got)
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
            ZX_LOG("ZX: %s: %d of %u bytes read at %u", file, r, (unsigned)n, (unsigned)at);
        }
    }
    *got = (int)size;
    if (at == size)
        return NULL;
    snprintf(say, sizeof(say), "Card error at %uK of %uK:", (unsigned)(at >> 10), (unsigned)(size >> 10));
    return say;
}

#define ZP_ROOM(cpu)    ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

static const char *zpInsert(t_Z80CPU *cpu, const char *file)
{
    int         size = 0;
    const char *why;
    tpImg = NULL;
    bdImg = NULL;
    if (file[0] != 0 && (why = zpRead(file, NMSX_CART(cpu), ZP_ROOM(cpu), &size)) != NULL)
        return why;
    return zxOpen(NMSX_CART(cpu), (uint32_t)size, ZP_ROOM(cpu), file);
}

static const char *zpPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *rom = napp_alloc(0x8000), *dos = napp_alloc(0x4000), *old = napp_alloc(0x4000);
    zxFar     = napp_alloc(0x10000);
    zxScratch = napp_alloc(0xC000);
    zfMem     = napp_alloc(0x20000);
    if (rom == NULL || dos == NULL || old == NULL || zxFar == NULL || zxScratch == NULL || ZP_ROOM(cpu) < 0x200000)
        return "Not enough memory for";
    snprintf(zpFile, sizeof(zpFile), "%s", file);
    int as = napp_cfg_get("joystick", 0);               // What is kept, in the plugin's .cfg.
    zxJoyAs = (uint8_t)(as > 0 && as < 4 ? as : 0);
    zxWide  = napp_cfg_get("borders", 0) != 0;
    tpQuick = napp_cfg_get("quick", 1) != 0;
    const char *why = NabuZx_Roms(rom, dos, old, NMSX_CART(cpu), NabuMenu_StartDir());
    if (why != NULL)
        return why;
    zxRoms = rom;
    if ((why = zpInsert(cpu, zpFile)) != NULL)
        return why;
    return NabuZx_Start(cpu);
}

// ---------------------------------------------------------------------------
// Another tape or disk of the same: the file beside it with another number after "(Disk ", "(Tape ", "(Part " or "(Side "
// ---------------------------------------------------------------------------
static const char *zpSwapWhy;

static const char *zpName(const char *path)             // Without its folders.
{
    const char *p = strrchr(path, '/');
    return p != NULL ? p + 1 : path;
}
static char *zpNumber(char *name)                       // Where its number (or side's letter) is, NULL without one.
{
    static const char *const at[] = { "(Disk ", "(Tape ", "(Part ", "(Side ", "Side " };
    for (int i = 0; i < 5; i++)
    {
        char *p = strstr(name, at[i]);
        if (p != NULL && p[strlen(at[i])] != 0)
            return p + strlen(at[i]);
    }
    return NULL;
}

// The next one of them (d < 0: the one before), round: zpFile becomes it.
static bool zpBeside(int d)
{
    static t_NappDirEnt ent[12];
    char     dir[MAX_IC_FILENAME_LEN + 1], first[NAPP_ENT_NAME] = "", best[NAPP_ENT_NAME] = "";
    char    *base = (char *)zpName(zpFile), *num = zpNumber(base);
    uint32_t size = 0, t0 = napp->millis();
    bool     isDir = false;
    if (num == NULL)
        return false;
    char was = *num, low = was >= 'a' ? 'a' : was >= 'A' ? 'A' : '1';
    int  far = 99, n, same = (int)(num - base);
#define ZP_FAR(c)   ((((c) - was) * (d < 0 ? -1 : 1) + 10) % 10)
    for (int i = 1; i < 8; i++)                         // The very same name, but for it.
    {
        char c = (char)(low + ((was - low) + (d < 0 ? 8 - i : i)) % 8);
        *num = c;
        if (napp->sdSize(zpFile, &size, &isDir) && !isDir)
            return true;
    }
    *num = was;
    snprintf(dir, sizeof(dir), "%.*s", (int)(base - zpFile) - (base > zpFile), zpFile);
    for (uint32_t at = 0; (n = napp->sdList(dir, at, ent, 12)) > 0 && napp->millis() - t0 < 30000; at += (uint32_t)n)
    {
        if (at == 0)
            strcpy(first, ent[0].name);
        else if (strcmp(first, ent[0].name) == 0)       // A card without paging: the first ones again.
            break;
        for (int i = 0; i < n; i++)
        {
            const char *e = ent[i].name;
            if (!ent[i].isDir && strlen(e) > 4 && strncmp(e, base, (size_t)same) == 0 && e[same] != was && e[same] >= low && e[same] < low + 8
                && (zxKind(e, (int)strlen(e)) != NULL || strcmp(e + strlen(e) - 4, ".zip") == 0)
                && (int)(base - zpFile) + (int)strlen(e) < (int)sizeof(zpFile) && ZP_FAR(e[same]) < far)
            {
                far = ZP_FAR(e[same]);
                strcpy(best, e);
            }
        }
    }
    if (far == 99)
        return false;
    strcpy(base, best);
    return true;
}

static const char *zpPart(void)
{
    static char is[24];
    char *num = zpNumber((char *)zpName(zpFile));
    if (zpSwapWhy != NULL)
        return zpSwapWhy;
    if (zpFile[0] == 0)
        return "No file";
    if (num == NULL || zxWhat == ZF_SNAP)
        return "Its only one";
    snprintf(is, sizeof(is), "%.4s %c", num - 5, *num);
    return is;
}
static void zpPartDo(int d)
{
    if (zpNumber((char *)zpName(zpFile)) == NULL || zxWhat == ZF_SNAP)
        return;
    zpSwapWhy = !zpBeside(d) ? "No other found" : zpInsert(&nfwCpu, zpFile) != NULL ? "Can't be read" : NULL;
    zMap();
}

static const struct { const char *name; uint8_t key; } zpKeys[] = {
    { "SPACE", KZ_SPACE }, { "ENTER", KZ_ENTER }, { "0", KZ(4, 0) }, { "1", KZ(3, 0) }, { "2", KZ(3, 1) }, { "3", KZ(3, 2) }, { "4", KZ(3, 3) }, { "5", KZ(3, 4) },
    { "6", KZ(4, 4) }, { "7", KZ(4, 3) }, { "8", KZ(4, 2) }, { "9", KZ(4, 1) }, { "S", KZ(1, 1) }, { "K", KZ(6, 2) }, { "J", KZ(6, 3) }, { "Y", KZ(5, 4) },
    { "N", KZ(7, 3) }, { "Q", KZ(2, 0) }, { "A", KZ(1, 0) }, { "O", KZ(5, 1) }, { "P", KZ(5, 0) }, { "M", KZ(7, 2) }
};
#define ZP_KEYS     (int)(sizeof(zpKeys) / sizeof(zpKeys[0]))
static int zpKey;
static int zpStep(int at, int by, int to)               // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *zpKeyIs(void)    { return zpKeys[zpKey].name; }
static char zpPressSays[20] = "Press SPACE now";        // The menu's line itself: it does it, there is nothing to change.
static void zpKeyDo(int d)
{
    zpKey = zpStep(zpKey, d, ZP_KEYS - 1);
    snprintf(zpPressSays, sizeof(zpPressSays), "Press %s now", zpKeys[zpKey].name);
}
static void zpPressDo(int d)        { (void)d; zxTap(zpKeys[zpKey].key, K_NONE); ZX_LOG("ZX menu: %s", zpPressSays); napp_help_close(); }
static const char *zpJoy(void)      { static const char *const is[] = { "Kempston", "Sinclair", "Cursor keys, 0", "Q A O P, SPACE" }; return is[zxJoyAs]; }
static void zpJoyDo(int d)          { zxJoyAs = (uint8_t)zpStep(zxJoyAs, d, 3); napp_cfg_set("joystick", zxJoyAs); }
static const char *zpWide(void)     { return zxWide ? "Shown, squeezed" : "Not shown"; }
static void zpWideDo(int d)         { (void)d; zxWide ^= 1; napp_cfg_set("borders", zxWide); }
static const char *zpFast(void)     { return tpQuick ? "Quick" : "As it was"; }
static void zpFastDo(int d)         { (void)d; tpQuick = !tpQuick; napp_cfg_set("quick", tpQuick); zMap(); }
static void zpReset(const char *say)
{
    const char *why = zxPower();
    ZX_LOG("ZX menu: %s, a %s%s%s", say, zxModel == ZX_128 ? "+2" : zxModel == ZX_48 ? "48K" : "Pentagon", why != NULL ? ": " : "", why != NULL ? why : "");
}
static void zpResetDo(int d)        { (void)d; zpReset("reset"); napp_help_close(); }
static const char *zpMach(void)
{
    static const char *const is[] = { "Spectrum +2", "Spectrum 48K", "Pentagon 128K" }, *const by[] = { "By itself: +2", "By itself: 48K", "By itself: Pentagon" };
    return zxMach != 0 ? is[zxMach - 1] : by[zxModel];
}
static void zpMachDo(int d)         { zxMach = (uint8_t)zpStep(zxMach, d, 3); zpReset("another machine"); }
static const char *zpIn(void)       { static const char *const is[] = { "What suits it", "The +2's loader", "48 BASIC" }; return zxWhat != ZF_TAPE ? "No tape" : zxModel == ZX_48 ? "48 BASIC" : is[zxStart]; }
static void zpInDo(int d)
{
    if (zxWhat != ZF_TAPE || zxModel == ZX_48)
        return;
    zxStart = (uint8_t)zpStep(zxStart, d, 2);
    zpReset("a tape starts in another BASIC");
}
static const char *zpTape(void)
{
    static char is[24];
    if (zxWhat != ZF_TAPE || tpImg == NULL)
        return "No tape";
    snprintf(is, sizeof(is), tpAt >= tpSize ? "At its end" : tpAt < 300 ? "At its start" : "%u%% of it played", (unsigned)((uint64_t)tpAt * 100 / tpSize));
    return is;
}
static void zpTapeDo(int d)
{
    (void)d;
    if (zxWhat == ZF_TAPE && tpImg != NULL)
        tpInsert(tpImg, tpSize);
}
static const char *zpProg(void)     { return zxWhat != ZF_DISK ? "No disk" : zxProg >= 0 && zxProg < bdFiles ? bdFile[zxProg].name : "None, TR-DOS"; }
static void zpProgDo(int d)
{
    if (zxWhat == ZF_DISK)
        zxProg = zpStep(zxProg + 1, d, bdFiles) - 1;
}

static const char *zpHelp[] = {
    " Hold >>> SYMBOL SHIFT, <<< CAPS SHIFT",
    " SYM, then a key: with SYMBOL SHIFT",
    " NO: EDIT  YES: ENTER  PAUSE: BREAK",
    " TAB: extended mode   DEL: DELETE",
    NULL
};
static const t_NappSetting zpSet[] = {
    { "Tape or disk in it", zpPart, zpPartDo },
    { "The disk's program", zpProg, zpProgDo },
    { "Reset and start it", NULL, zpResetDo },
    { "Machine (restarts)", zpMach, zpMachDo },
    { "A tape starts in", zpIn, zpInDo },
    { "Tape speed", zpFast, zpFastDo },
    { "Rewind the tape", zpTape, zpTapeDo },
    { "Joystick 1 is", zpJoy, zpJoyDo },
    { "Side borders", zpWide, zpWideDo },
    { "Key to press", zpKeyIs, zpKeyDo },
    LB_SETTING,
    { zpPressSays, NULL, zpPressDo },
};
static bool zpNet(t_Z80CPU *cpu)                        // The network's: a command's next step, a tape to start.
{
    mbPoll();
    if (!lbGo)
        return false;
    tpImg = NULL;
    bdImg = NULL;
    zpFile[0] = 0;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    lbTake(true);
    if (zxOpen(NMSX_CART(cpu), lbSize, ZP_ROOM(cpu), lbName) != NULL)
        return false;
    zpReset("a program of the network's");
    return false;
}

static void zpPause(bool on)
{
    zxQuiet(on);
    zpSwapWhy = NULL;
}
#define NAPD_HELP           ((const char *const *)zpHelp)
#define NAPD_SET            zpSet
#define NAPD_NSET           12
#define NAPD_REDRAW         zxRedraw
#define NAPD_PAUSE(c, on)   zpPause(on)
#define NAPD_TITLE          "ZX Spectrum"
#define NAPD_HINT           "a tape or disk in a folder named zx"
#define NAPD_NOFILE                                     // On its own: the +2's menu.
#define NAPD_NET(c)         zpNet(c)
#define NAPD_KEEP           (0x60000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    zpPlug(c, f)
#define NAPD_LINE           NabuZx_Line
#define NAPD_RUN            NabuZx_Run
#include "../napp_drv.inl"
