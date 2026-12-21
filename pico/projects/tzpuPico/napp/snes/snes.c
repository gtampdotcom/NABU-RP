// snes.c - the SNES for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuSnes.c, built with
// napp_fw.h as the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens what manifest.txt names.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
// Its own names: the firmware's driver is in the DLL too.
#define NabuSnes_Line          snespLine
#define NabuSnes_Start         snespStart
#define NabuSnes_Stop          snespStop
#define NabuSnes_Supported     snespSupported
#define NabuSnes_Why           snespWhy
#define NabuSnes_Run           snespRun
#define NabuHost_SnesFrame     snespHostFrame
static uint8_t *napcCart, *napcBios;
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios
#define NSNES_CART_MAX      0x400200
#define NSNES_SAVE_LEN      256
#define NSNES_WRAM_BANK     1                               // Banks 1-2 of nfwPsram.RAM (NAPC_RAM_BANKS 4),
#define NSNES_ARAM_BANK     3                               // 3 the sound CPU's.
#define NAPC_RAM_BANKS      4
#include "NabuSnes.c"

#define NAPC_TITLE          "SNES"
#define NAPC_HINT           ".sfc .smc"
#define NAPC_ROM_MAX        0x400200
#define NAPC_AFTER          0
#define NAPC_WORK           0x8000
#define NAPC_WHY(r, n)      (NabuSnes_Why(r, n))
#define NAPC_START          NabuSnes_Start
#define NAPC_LINE           NabuSnes_Line
#define NAPC_RUN            NabuSnes_Run
#define NAPC_SAVE           ".srm"
static void snespRedraw(t_Z80CPU *cpu) { picRedraw(cpu); f18Restore = true; }
static const char *snespHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Joystick 2: player 2",
    " B: fire or space bar",
    " A: >>> or NO      Y: <<< or YES",
    " A B X Y L R: those letter keys too",
    " START: RETURN or PAUSE",
    " SELECT: TAB or ESC",
    " SYM: swap the joysticks",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static void snespButtonsHelp(void)
{
    static const char *const fire[3] = { " B: fire or space bar", " Y: fire or space bar", " A: fire or space bar" };
    static const char *const keys[3] = { " A: >>> or NO      Y: <<< or YES", " A: >>> or NO      B: <<< or YES",
                                         " B: >>> or NO      Y: <<< or YES" };
    snespHelp[2] = fire[nfwFire];
    snespHelp[3] = keys[nfwFire];
}
// Buttons (kept in snes.cfg as swapbuttons=0, 1 or 2): which the joystick's button is.
static const char *snespSwap(void)  { static const char *const n[3] = { "Fire is B", "Fire is Y", "Fire is A" }; return n[nfwFire]; }
static void snespSwapDo(int d)
{
    nfwFire = (nfwFire + (d < 0 ? 2 : 1)) % 3;
    snespButtonsHelp();
    napp_cfg_set("swapbuttons", nfwFire);
}
static const t_NappSetting snespSet[] = {
    { "Buttons (saved)", snespSwap, snespSwapDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPC_HELP           ((const char *const *)snespHelp)
#define NAPC_SET            snespSet
#define NAPC_NSET           2
#define NAPC_BEFORE         (nfwFire = (unsigned)napp_cfg_get("swapbuttons", 0) % 3, snespButtonsHelp())
#define NAPC_REDRAW         snespRedraw
#include "../napp_cart.inl"
