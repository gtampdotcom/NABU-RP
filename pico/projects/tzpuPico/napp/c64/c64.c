// c64.c - the Commodore 64 for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuC64.c,
// built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes
// to be a C64 disk, tape or program (manifest.txt: kind=c64; zipped ones are the firmware's). Its ROMs are the user's,
// found as the firmware finds them. Started on its own it is the C64 with BASIC, no disk in its drive.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

#include "drivers/NABU/NabuC64.h"

// FujiNet: C64, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return NabuC64_IsFile(d, n) ? NULL : "Not a C64 disk, tape or program";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".prg") == 0 || strcasecmp(dot, ".d64") == 0 || strcasecmp(dot, ".t64") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "C64: network"
#define TN_SERVERS          "ec.tnfs.io/c64", "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "c64"
#define LB_MAX              0x80000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_RAWKEY           1
#define FN_PETSCII
#define FN_EOL              0x0D
#include "../napp_lobby.inl"
#include "../napp_fujiec.inl"
#define C64_FUJI
#include "NabuC64.c"

static uint8_t *c64pRoms;
static const char *c64Plug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *roms = c64pRoms = napp_alloc(0x10000);
    if (roms == NULL)
        return "Not enough memory for";
    int size = 0;
    if (file[0] != 0)
    {
        size = nfwRead(file, NMSX_CART(cpu), NABU_CON_CART_BANKS * MEMORY_PAGE_SIZE);
        if (size < 0)
            return "Cannot read it, or over 1M:";
        if (!NabuC64_IsFile(NMSX_CART(cpu), (uint32_t)size))
            return "Not a C64 disk, tape or program:";
    }
    const char *why = NabuC64_Roms(cpu, roms, file, file, NabuMenu_StartDir());
    if (why != NULL)
        return why;
    NabuC64_Start(cpu, roms, NMSX_CART(cpu), (uint32_t)size);
    return NULL;
}

// An online game, or a TNFS server's file: in the place of what was opened, and the C64 starts again.
static bool c64Net(t_Z80CPU *cpu)
{
    if (!lbGo)
        return false;
    memcpy(NMSX_CART(cpu), lbData, lbSize);
    uint32_t n = lbSize;
    lbTake(true);
    NabuC64_Start(cpu, c64pRoms, NMSX_CART(cpu), n);
    return true;
}

static const char *c64pWide(void)   { return c64Narrow ? "The middle 256" : "Squeezed"; }
static void c64pWideDo(int d)       { (void)d; c64Narrow = !c64Narrow; }
static const char *c64pSwap(void)   { return c64Swap ? "Swapped" : "As plugged in"; }
static void c64pSwapDo(int d)       { (void)d; c64Swap = !c64Swap; }
static const char *c64pHelp[] = {
    " The NABU's keys are the C64's",
    " Arrows: cursor keys   YES: RETURN",
    " NO: RUN/STOP   PAUSE: RESTORE",
    " >>> F1   <<< F7   SYM 1-8: F1-F8",
    " Joystick 1: port 2, 2: port 1",
    " SYM 0: swap the joysticks",
    " SYM 9: picture squeezed or cut",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting c64pSet[] = {
    { "Picture", c64pWide, c64pWideDo },
    { "Joysticks", c64pSwap, c64pSwapDo },
    LB_SETTING,
};
#define NAPD_HELP           ((const char *const *)c64pHelp)
#define NAPD_SET            c64pSet
#define NAPD_NSET           3
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "C64"
#define NAPD_HINT           ".d64 .t64 .prg"
#define NAPD_NOFILE                                     // On its own: BASIC.
#define NAPD_KEEP           (0x20000 + 2 * LB_MAX + LB_WORK + FN_WORK)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    c64Plug(c, f)
#define NAPD_NET(c)         c64Net(c)
#define NAPD_LINE           NabuC64_Line
#define NAPD_RUN            NabuC64_Run
#include "../napp_drv.inl"
