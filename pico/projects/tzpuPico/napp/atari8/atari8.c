// atari8.c - the Atari 800XL for the NABU picoZ80 as a native program (.nap): its driver, NabuA8.c, built with
// napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens Atari disks, programs and
// cartridges (manifest.txt); started on its own it is the 800XL with BASIC. Its ROMs are the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuA8.c"

static const char *a8Plug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *roms = napp_alloc(A8_ROMS);
    if (roms == NULL)
        return "Not enough memory for";
    int size = 0;
    if (file[0] != 0)
    {
        size = nfwRead(file, NMSX_CART(cpu), 0x100000);
        if (size < 0)
            return "Cannot read it, or over 1M:";
    }
    const char *why = NabuA8_Roms(cpu, roms, file[0] != 0 ? file : NULL, NabuMenu_StartDir());
    if (why != NULL)
        return why;
    a8Xe = napp_alloc(0x10000);                         // The 130XE's other 64K, if there is room.
    if (!NabuA8_Start(cpu, roms, NMSX_CART(cpu), (uint32_t)size, file, &why))
        return why;
    return NULL;
}

static const char *a8pWide(void)    { return a8Narrow ? "The middle 256" : "Squeezed"; }
static void a8pWideDo(int d)        { (void)d; a8Narrow = !a8Narrow; }
static const char *a8pSwap(void)    { return a8Swap ? "Swapped" : "As plugged in"; }
static void a8pSwapDo(int d)        { (void)d; a8Swap = !a8Swap; }
static const char *a8pPress(void)   { return "Press"; }
static void a8pStartDo(int d)       { (void)d; a8Console(0); }
static void a8pSelectDo(int d)      { (void)d; a8Console(1); }
static void a8pOptionDo(int d)      { (void)d; a8Console(2); }
static void a8pResetDo(int d)       { (void)d; a8Power(false); }
static const char *a8pBasic(void)   { return !a8HasBasic ? "No BASIC ROM" : a8WantBasic ? "On" : "Off"; }
static void a8pBasicDo(int d)
{
    (void)d;
    if (!a8HasBasic)
        return;
    a8WantBasic = !a8WantBasic;
    a8Power(true);
}
static const char *a8pHelp[] = {
    " The NABU's keys are the Atari's",
    " Arrows: CTRL - = + *   YES: RETURN",
    " NO: BREAK   >>> START   <<< SELECT",
    " PAUSE: OPTION",
    " Joystick: fire, the second button",
    "   START. SYM 0: swap the joysticks",
    " SYM 9: picture squeezed or cut",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting a8pSet[] = {
    { "START", a8pPress, a8pStartDo },
    { "SELECT", a8pPress, a8pSelectDo },
    { "OPTION", a8pPress, a8pOptionDo },
    { "RESET", a8pPress, a8pResetDo },
    { "Picture", a8pWide, a8pWideDo },
    { "Joysticks", a8pSwap, a8pSwapDo },
    { "BASIC (restarts)", a8pBasic, a8pBasicDo },
};
#define NAPD_HELP           ((const char *const *)a8pHelp)
#define NAPD_SET            a8pSet
#define NAPD_NSET           7
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "Atari 800XL"
#define NAPD_HINT           ".atr .xex .car"
#define NAPD_NOFILE                                     // On its own: BASIC.
#define NAPD_KEEP           0x20000
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    a8Plug(c, f)
#define NAPD_LINE           NabuA8_Line
#define NAPD_RUN            NabuA8_Run
#include "../napp_drv.inl"
