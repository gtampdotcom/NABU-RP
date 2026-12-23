// doom.c - Doom (doomgeneric, GPL) for the NABU picoZ80 as a native program (.nap): the firmware's own driver,
// NabuDoom.c, built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the
// menu takes to be Doom (manifest.txt: kind=doom): a .wad (the user's), the game in it.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuDoom.c"

static const char *doomPlug(t_Z80CPU *cpu, const char *file)
{
    if (NDOOM_BANKS < 32)                               // 2M: the shareware's levels use well under it.
        return "Not enough memory for";
    NabuDoom_Start(cpu, file);
    return NULL;
}

static const char *doompWhy(void)                      // Not a game's .wad, for one. (Quit Game goes back by itself.)
{
    return doomHalt && !doomQuit ? doomErr : NULL;
}

static const char *doompHelp[] = {
    " Arrows or the joystick: move",
    " Fire: the button or NO",
    " Open: YES or the space bar",
    " >>> <<<: step aside",
    " SYM: run, or stop running",
    " 1-7: weapons   TAB: the map",
    " GO (RETURN): choose",
    " ESC: back to the NABU's menu",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting doompSet[] = { { NULL, NULL, NULL } };
#define NAPD_HELP           ((const char *const *)doompHelp)
#define NAPD_SET            doompSet
#define NAPD_NSET           0
#define NAPD_WHY            doompWhy
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "Doom"
#define NAPD_HINT           "a .wad"
#define NAPD_START(c, f)    doomPlug(c, f)
#define NAPD_LINE           NabuDoom_Line
#define NAPD_RUN            NabuDoom_Run
#include "../napp_drv.inl"
