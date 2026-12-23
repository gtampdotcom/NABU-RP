// vic20.c - the Commodore VIC-20 for the NABU picoZ80 as a native program (.nap): its driver, NabuVic20.c, built with
// napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges, programs, tapes and
// disks in a folder named vic20 (manifest.txt), zipped or not; started on its own it is the VIC-20 with BASIC. Its ROMs
// are the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuVic20.c"

static char vpFile[MAX_IC_FILENAME_LEN + 1];

static const char *vpPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *roms = napp_alloc(V20_ROMS), *spare = napp_alloc(V20_SPARE + 0x1100);
    uint32_t room = (MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE;
    int      size = 0;
    if (roms == NULL || spare == NULL || room < 0x110000)
        return "Not enough memory for";
    snprintf(vpFile, sizeof(vpFile), "%s", file);
    const char *why = NabuV20_Roms(roms, NMSX_CART(cpu), vpFile[0] != 0 ? vpFile : NULL, NabuMenu_StartDir());
    if (why != NULL)
        return why;
    if (vpFile[0] != 0)
    {
        size = nfwRead(vpFile, NMSX_CART(cpu), room);
        if (size <= 0)
            return "Cannot read it, or too big:";
    }
    v20Spare = spare;
    if ((why = v20Open(NMSX_CART(cpu), (uint32_t)size, room, vpFile)) != NULL)
        return why;
    NabuV20_Start(cpu, roms);
    return NULL;
}

static const struct { const char *name; uint8_t key; } vpKeys[] = {
    { "F1", KC_F1 }, { "F3", KC_F3 }, { "F5", KC_F5 }, { "F7", KC_F7 }, { "RETURN", '\r' }, { "SPACE", ' ' }, { "Y", 'Y' }, { "N", 'N' },
    { "1", '1' }, { "2", '2' }, { "J", 'J' }, { "S", 'S' }, { "P", 'P' }, { "RUN/STOP", KC_STOP }
};
#define VP_KEYS     (int)(sizeof(vpKeys) / sizeof(vpKeys[0]))
static int vpKey;
static int vpStep(int at, int by, int from, int to)
{
    at += by < 0 ? -1 : 1;
    return at < from ? to : at > to ? from : at;
}
static const char *vpKeyIs(void)    { return vpKeys[vpKey].name; }
static void vpKeyDo(int d)          { vpKey = vpStep(vpKey, d, 0, VP_KEYS - 1); }
static const char *vpPress(void)    { return "Press"; }
static void vpPressDo(int d)        { (void)d; v20Tap(v20KeyOf(vpKeys[vpKey].key), K_NONE); }
static const char *vpWide(void)     { return v20Wide ? "Wide" : "Sharp"; }
static void vpWideDo(int d)         { (void)d; v20Wide = !v20Wide; vicWindow(true); }
static const char *vpMove(void)
{
    static char t[16];
    if (v20Shift == 0)
        return "Centred";
    snprintf(t, sizeof(t), "%d %s", v20Shift < 0 ? -v20Shift : v20Shift, v20Shift < 0 ? "down" : "up");
    return t;
}
static void vpMoveDo(int d)         { v20Shift = vpStep(v20Shift / 8, d, -6, 6) * 8; vicWindow(true); }
static const char *vpPad(void)      { return v20Paddles ? "Paddles" : "Joystick"; }
static void vpPadDo(int d)          { (void)d; v20Paddles = !v20Paddles; }
static const char *vpTv(void)       { return v20TvSet < 0 ? (v20Pal ? "Auto (PAL)" : "Auto (NTSC)") : v20TvSet ? "PAL" : "NTSC"; }
static void vpTvDo(int d)           { v20TvSet = (int8_t)vpStep(v20TvSet, d, -1, 1); v20Power(); }
static const char *vpMem(void)
{
    static const char *const is[] = { "Auto", "None", "3K", "8K", "16K", "24K", "All" };
    return is[v20MemSet + 1];
}
static void vpMemDo(int d)          { v20MemSet = (int8_t)vpStep(v20MemSet, d, -1, 5); v20Power(); }
static const char *vpSide(void)
{
    static char t[12];
    if (v20Parts < 2 || v20Kind == V20_CART || v20Kind == V20_PRG)
        return "Only one";
    snprintf(t, sizeof(t), "%d of %d", v20Side + 1, v20Parts);
    return t;
}
static void vpSideDo(int d)
{
    if (v20Parts > 1 && v20Kind != V20_CART && v20Kind != V20_PRG)
        v20Insert(vpStep(v20Side, d, 0, v20Parts - 1));
}
static void vpResetDo(int d)        { (void)d; v20Power(); }

static const char *vpHelp[] = {
    " The NABU's keys are the VIC-20's",
    " Arrows: cursor keys   YES: RETURN",
    " NO: RUN/STOP   PAUSE: RESTORE",
    " >>> F1   <<< F7   SYM 1-8: F1-F8",
    " SYM 9: picture sharp or wide",
    " SYM 0: paddles or joystick",
    " No keyboard? \"Key\" and \"Press\" here",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting vpSet[] = {
    { "Press the key", vpPress, vpPressDo },
    { "Key", vpKeyIs, vpKeyDo },
    { "Picture", vpWide, vpWideDo },
    { "Move picture", vpMove, vpMoveDo },
    { "Played with", vpPad, vpPadDo },
    { "Tape or disk", vpSide, vpSideDo },
    { "TV (restarts)", vpTv, vpTvDo },
    { "More RAM (restarts)", vpMem, vpMemDo },
    { "RESET", vpPress, vpResetDo },
};
#define NAPD_HELP           ((const char *const *)vpHelp)
#define NAPD_SET            vpSet
#define NAPD_NSET           9
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "VIC-20"
#define NAPD_HINT           "a file in a folder named vic20"
#define NAPD_NOFILE                                     // On its own: BASIC.
#define NAPD_KEEP           0x20000
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    vpPlug(c, f)
#define NAPD_LINE           NabuV20_Line
#define NAPD_RUN            NabuV20_Run
#include "../napp_drv.inl"
