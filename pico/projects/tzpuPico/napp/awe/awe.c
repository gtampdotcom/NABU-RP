// awe.c - Another World for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuAwe.c, built
// with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes to be
// the game (manifest.txt: kind=anotherworld): its BANK01 or MEMLIST.BIN, the game in that folder. The samples are
// played by Timer 1's alarm 1, as the firmware's (irq(): firmware 0.239 on).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // NabuAwe.c has PIC_OUT.
#include "napp_fw.h"
#include "NabuAwe.c"

static const char *awePlug(t_Z80CPU *cpu, const char *file)
{
    static char folder[NAPP_PATH_LEN];
    const char *slash = strrchr(file, '/');
    snprintf(folder, sizeof(folder), "%.*s", slash != NULL ? (int)(slash - file) : 0, file);
    if (nfwBanks < NABU_MSX_CART_BANK + NABU_CON_CART_BANKS + NAWE_BLOCK + 16)
        return "Not enough memory for";
    NabuAwe_Start(cpu, folder);
    return NULL;
}

static const char *awepWhy(void)                       // Not the game's files, or an error in it.
{
    return aweHalt || (!aweOk && !aweBegin) ? aweErr : NULL;
}

static const char *awepHelp[] = {
    " Arrows or the joystick: move,",
    "   up jumps",
    " Button, YES or space bar: action",
    "   (hold it to run, or charge the gun)",
    " In the introduction, the button or",
    "   ESC: skip it",
    " C: the password screen",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting awepSet[] = { { NULL, NULL, NULL } };
#define NAPD_HELP           ((const char *const *)awepHelp)
#define NAPD_SET            awepSet
#define NAPD_NSET           0
#define NAPD_WHY            awepWhy
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "Another World"
#define NAPD_HINT           "its BANK01 or MEMLIST.BIN"
#define NAPD_START(c, f)    awePlug(c, f)
#define NAPD_LINE           NabuAwe_Line
#define NAPD_RUN            NabuAwe_Run
#define NAPP_SHOT_FOLDER
#include "../napp_drv.inl"
