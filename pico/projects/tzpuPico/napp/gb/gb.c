// gb.c - the Game Boy for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuGb.c, built with
// napp_fw.h as the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens what manifest.txt names.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
// Its own names: the firmware's driver is in the DLL too.
#define NabuGb_Line            gbpLine
#define NabuGb_Start           gbpStart
#define NabuGb_Stop            gbpStop
#define NabuGb_Supported       gbpSupported
#define NabuGb_Why             gbpWhy
#define NabuGb_Run             gbpRun
#define NabuHost_GbFrame       gbpHostFrame
static uint8_t *napcCart, *napcBios;
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios
#define NGB_CART_MAX        0x400000
#define NGB_SAVE_LEN        256
#include "NabuGb.c"

#define NAPC_TITLE          "Game Boy"
#define NAPC_HINT           ".gb .gbc"
#define NAPC_ROM_MAX        0x400000
#define NAPC_AFTER          0
#define NAPC_WORK           0x8000
#define NAPC_WHY(r, n)      (NabuGb_Why(r, n))
#define NAPC_START          NabuGb_Start
#define NAPC_LINE           NabuGb_Line
#define NAPC_RUN            NabuGb_Run
#define NAPC_SAVE           ".sav"
static const char *gbpGrey(void)    { return grey ? "Grey" : "Green"; }
static void gbpGreyDo(int d)        { (void)d; grey = !grey; }
static void gbpRedraw(t_Z80CPU *cpu) { picRedraw(cpu); f18Restore = true; }
static const char *gbpHelp[] = {
    " Joystick 1, or the arrows: the pad",
    "   (a Super Game Boy's 2nd: joystick 2)",
    " A: fire, space bar, >>> or NO",
    " B: <<< or YES",
    " START: RETURN or PAUSE",
    " SELECT: TAB or ESC",
    " SYM: swap the joysticks",
    " TV/NABU: this menu (Quit: the NABU's)",
    " 1: grey or green",
    NULL
};
static void gbpButtonsHelp(void)
{
    gbpHelp[2] = nfwFire ? " B: fire, space bar, >>> or NO" : " A: fire, space bar, >>> or NO";
    gbpHelp[3] = nfwFire ? " A: <<< or YES" : " B: <<< or YES";
}
// Buttons (kept in gb.cfg as swapbuttons=1).
static const char *gbpSwap(void)    { return nfwFire ? "Fire is B" : "Fire is A"; }
static void gbpSwapDo(int d)
{
    (void)d;
    nfwFire = !nfwFire;
    gbpButtonsHelp();
    napp_cfg_set("swapbuttons", nfwFire);
}
static const t_NappSetting gbpSet[] = {
    { "Buttons (saved)", gbpSwap, gbpSwapDo },
    { "Colours", gbpGrey, gbpGreyDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPC_HELP           ((const char *const *)gbpHelp)
#define NAPC_SET            gbpSet
#define NAPC_NSET           3
#define NAPC_BEFORE         (nfwFire = napp_cfg_get("swapbuttons", 0) != 0, gbpButtonsHelp())
#define NAPC_REDRAW         gbpRedraw
#include "../napp_cart.inl"
