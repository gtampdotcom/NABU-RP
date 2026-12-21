// video.c - the video player for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuVideo.c,
// built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes
// to be a video (manifest.txt: kind=video: .mpg, .nvid). The sound is played by Timer 1's alarm 3, as the firmware's
// (irq(): firmware 0.239 on). The joysticks are the arrows, the button a pause.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuVideo.c"

static const char *vidPlug(t_Z80CPU *cpu, const char *file)
{
    if (NVID_BANKS < 8)
        return "Not enough memory for";
    NabuVideo_Start(cpu, file);
    return NULL;
}

static bool vidpWas;                                    // Paused before the menu.
static void vidpPause(t_Z80CPU *cpu, bool on)
{
    (void)cpu;
    if (on)
        vidpWas = vidPaused;
    vidPause(on || vidpWas);
}
static const char *vidpHelp[] = {
    " YES, space bar or button: pause",
    " Right, left: 10 seconds on, back",
    " GO (RETURN): the time",
    " ESC: back to the NABU's menu",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting vidpSet[] = { { NULL, NULL, NULL } };
#define NAPD_HELP           ((const char *const *)vidpHelp)
#define NAPD_SET            vidpSet
#define NAPD_NSET           0
#define NAPD_REDRAW         picRedraw
#define NAPD_PAUSE          vidpPause
#define NAPD_TITLE          "Video"
#define NAPD_HINT           ".mpg .nvid"
#define NAPD_F18A
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_ARROWS, nfwJoyButton = 0xE7)
#define NAPD_START(c, f)    vidPlug(c, f)
#define NAPD_LINE           NabuVideo_Line
#define NAPD_RUN            NabuVideo_Run
#include "../napp_drv.inl"
