// pce.c - the PC Engine for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuPce.c, built with
// napp_fw.h as the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens what manifest.txt names.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
// Its own names: the firmware's driver is in the DLL too.
#define NabuPce_Line           pcepLine
#define NabuPce_Start          pcepStart
#define NabuPce_Stop           pcepStop
#define NabuPce_Supported      pcepSupported
#define NabuPce_Run            pcepRun
#define NabuHost_PicFrame      pcepHostFrame
static uint8_t *napcCart, *napcBios;
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios
#define NPCE_CARD_MAX       0x280000
#include "NabuPce.c"

#define NAPC_TITLE          "PC Engine"
#define NAPC_HINT           ".pce"
#define NAPC_ROM_MAX        0x280000
#define NAPC_AFTER          0
#define NAPC_WORK           0xC000
#define NAPC_WHY(r, n)      (NabuPce_Supported(r, n) ? NULL : "Not a PC Engine HuCard it can run")
#define NAPC_START          NabuPce_Start
#define NAPC_LINE           NabuPce_Line
#define NAPC_RUN            NabuPce_Run
static const char *pcepWide(void)   { return wideCut ? "Cut at the sides" : "Squeezed"; }
static void pcepWideDo(int d)       { (void)d; wideCut = !wideCut; }
static void pcepRedraw(t_Z80CPU *cpu) { picRedraw(cpu); f18Restore = true; }
static const char *pcepHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Joystick 2: player 2",
    " I: fire, space bar, >>> or NO",
    " II: <<< or YES",
    " RUN: RETURN or PAUSE",
    " SELECT: TAB or ESC",
    " SYM: swap the joysticks",
    " 1: wide pictures squeezed or cut",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static void pcepButtonsHelp(void)
{
    pcepHelp[2] = nfwFire ? " II: fire, space bar, >>> or NO" : " I: fire, space bar, >>> or NO";
    pcepHelp[3] = nfwFire ? " I: <<< or YES" : " II: <<< or YES";
}
// Buttons (kept in pce.cfg as swapbuttons=1): many games fire with II.
static const char *pcepSwap(void)   { return nfwFire ? "Fire is II" : "Fire is I"; }
static void pcepSwapDo(int d)
{
    (void)d;
    nfwFire = !nfwFire;
    pcepButtonsHelp();
    napp_cfg_set("swapbuttons", nfwFire);
}
static const t_NappSetting pcepSet[] = {
    { "Buttons (saved)", pcepSwap, pcepSwapDo },
    { "Wide pictures", pcepWide, pcepWideDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPC_HELP           ((const char *const *)pcepHelp)
#define NAPC_SET            pcepSet
#define NAPC_NSET           3
#define NAPC_BEFORE         (nfwFire = napp_cfg_get("swapbuttons", 0) != 0, pcepButtonsHelp())
#define NAPC_REDRAW         pcepRedraw
#include "../napp_cart.inl"
