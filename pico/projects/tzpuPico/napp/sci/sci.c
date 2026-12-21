// sci.c - SCI games (Sierra's later adventures) for the NABU picoZ80 as a native program (.nap): the firmware's own
// driver, NabuSci.c, built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens
// what the menu takes to be an SCI game (manifest.txt: kind=sci): its RESOURCE.MAP, the game in that folder. The
// samples are played by Timer 1's alarm 1, as the firmware's (irq(): firmware 0.239 on).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuSci.c"

static const char *sciPlug(t_Z80CPU *cpu, const char *file)
{
    static char folder[NAPP_PATH_LEN];
    const char *slash = strrchr(file, '/');
    snprintf(folder, sizeof(folder), "%.*s", slash != NULL ? (int)(slash - file) : 0, file);
    if (NSCI_POOL_SIZE < 0x100000)
        return "Not enough memory for";
    NabuSci_Start(cpu, folder);
    return NULL;
}

static const char *scipHelp[] = {
    " Arrows: walk",
    " YES: ENTER   NO: ESC",
    " SYM then 1-9, 0: F1-F10",
    " Joystick: the pointer,",
    "   its button clicks",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting scipSet[] = { { NULL, NULL, NULL } };
#define NAPD_HELP           ((const char *const *)scipHelp)
#define NAPD_SET            scipSet
#define NAPD_NSET           0
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "SCI"
#define NAPD_HINT           "a game's RESOURCE.MAP"
#define NAPD_F18A
#define NAPD_START(c, f)    sciPlug(c, f)
#define NAPD_LINE           NabuSci_Line
#define NAPD_RUN            NabuSci_Run
#define NAPP_SHOT_FOLDER
#include "../napp_drv.inl"
