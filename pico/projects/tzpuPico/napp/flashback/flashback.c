// flashback.c - Flashback for the NABU picoZ80 as a native program (.nap): REminiscence by Gregory Montoir (rs/), the
// NABU's side of it (NabuFlash.c, with napp_fw.h as the firmware), and napp_drv.inl. In the menu's plugins/ folder it
// opens LEVEL1.MAP (manifest.txt): the game is the files in its folder, the user's own.
// Copyright (c) 2027 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuFlash.c"

static const char *flashPlug(t_Z80CPU *cpu, const char *file)
{
    if (nfwBanks < FB_HEAP_BANK + 32)                   // 2M.
        return "Not enough memory for";
    NabuFlash_Start(cpu, file);
    return NULL;
}

static const char *flashWhy(void)
{
    return fbHalt && !fbQuit ? fbErr : NULL;
}

#ifdef NAPP_PARROT                                      // The ColecoVision's Parrot Cart (napp/parrot).
static uint8_t flashKeypad(int k)                       // 0: use the item, 1 or *: choose one, #: the options, right button: the gun.
{
    return k == 0 ? '\r' : k == 1 || k == 10 ? 'i' : k == 11 ? 0x1B : k == 12 ? ' ' : 0;
}

static const char *flashPlugParrot(t_Z80CPU *cpu, const char *file)
{
    uint32_t size;
    bool     dir;
    if (file[0] == 0)
        file = "/Flashback/LEVEL1.MAP";
    if (!napp->sdSize(file, &size, &dir) || dir)
        return "No LEVEL1.MAP of Flashback's DOS version";
    return flashPlug(cpu, file);
}
static const char *flashWhyParrot(void) { return fbHalt ? fbErr : NULL; }
static const char *flashHint(void)      { return fbQuit ? "" : "Its files go in /Flashback"; }
#define NAPD_TITLE          "Flashback"
#define NAPD_HINT           flashHint()
#define NAPD_START(c, f)    flashPlugParrot(c, f)
#define NAPD_LINE           NabuFlash_Line
#define NAPD_WHY            flashWhyParrot
#define NAPD_KEYPAD(k)      flashKeypad(k)
#define NAPD_PCM_ON         (fbPcm && fbSndOn)
#define NAPD_PCM_NEXT       fbSndNext
#include "parrot_drv.inl"
#else
// The keys a joystick has not, for one: chosen here, the game gets it and goes on.
static const char *flashNow(void) { return "choose"; }
static void flashGun(int dir)  { (void)dir; fbTap(FK_GUN); napp_help_close(); }
static void flashUse(int dir)  { (void)dir; fbTap(FK_USE); napp_help_close(); }
static void flashInv(int dir)  { (void)dir; fbTap(FK_INV); napp_help_close(); }
static void flashOpt(int dir)  { (void)dir; fbTap(FK_ESC); napp_help_close(); }

static const char *flashHelp[] = {
    " Arrows or the joystick: move",
    " Button or YES: run, jump, use, shoot",
    " Space bar, or hold the button with",
    "   no direction: take out the gun",
    " GO: use the item you chose",
    " DEL or I: choose an item",
    " ESC: save, load or leave the game",
    " The button skips a scene",
    " TV/NABU: this menu",
    NULL
};
static const t_NappSetting flashSet[] = {
    { "Take out or put away the gun", flashNow, flashGun },
    { "Use the item you chose", flashNow, flashUse },
    { "Choose an item", flashNow, flashInv },
    { "Save, load or leave the game", flashNow, flashOpt },
};
#define NAPD_HELP           ((const char *const *)flashHelp)
#define NAPD_SET            flashSet
#define NAPD_NSET           4
#define NAPD_WHY            flashWhy
#define NAPD_REDRAW         picRedraw
#define NAPD_PAUSE          NabuFlash_Pause
#define NAPD_TITLE          "Flashback"
#define NAPD_HINT           "its LEVEL1.MAP"
#define NAPD_START(c, f)    flashPlug(c, f)
#define NAPD_LINE           NabuFlash_Line
#define NAPD_RUN            NabuFlash_Run
#define NAPP_SHOT_FOLDER
#include "../napp_drv.inl"
#endif
