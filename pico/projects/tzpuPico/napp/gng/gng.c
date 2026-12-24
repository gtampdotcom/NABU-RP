// gng.c - Ghosts'n Goblins for the NABU picoZ80 as a native program (.nap): NabuGng.c, built with napp_fw.h as the firmware, and
// napp_cart.inl. In the menu's plugins/ folder it opens gng.zip and its versions (manifest.txt).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
static uint8_t *napcCart, *napcBios;
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios
#include "NabuGng.c"

// The set from the zip, into work: NULL if it is all there.
static const char *gngWhy(const uint8_t *zip, uint32_t size, uint8_t *set)
{
    static char text[48];
    const char *no = NabuGng_Load(zip, size, set);
    if (no == NULL)
        return NULL;
    if (no[0] == '\0')
        return "Not a zip of Ghosts'n Goblins:";
    snprintf(text, sizeof(text), "%s is not in it:", no);
    return text;
}

// The board's switches, kept in the plugin's .cfg.
static int gngpLives, gngpBonus, gngpHard;
static uint8_t gngpDsw(void)
{
    static const uint8_t hard[4] = { 0x40, 0x60, 0x20, 0x00 };
    return (uint8_t)(0x80 | (3 - gngpLives) | (3 - gngpBonus) << 3 | hard[gngpHard]);
}
static void gngpBefore(void)
{
    gngpLives  = napp_cfg_get("lives", 0) & 3;
    gngpBonus  = napp_cfg_get("bonus", 0) & 3;
    gngpHard   = napp_cfg_get("hard", 1) & 3;
    gngUpJumps = napp_cfg_get("upjumps", 1) != 0;
    nfwFire    = napp_cfg_get("swapbuttons", 0) != 0;
}

#define NAPC_TITLE          "Ghosts'n Goblins"
#define NAPC_HINT           "gng.zip"
#define NAPC_ROM_MAX        0x200000
#define NAPC_AFTER          0
#define NAPC_WORK           (GNG_SET + GNG_GFX)
#define NAPC_WHY(r, n)      gngWhy(r, n, work)
#define NAPC_BEFORE         gngpBefore()
#define NAPC_START(c, r, n, w) NabuGng_Start(c, w, gngpDsw())
#define NAPC_LINE           NabuGng_Line
#define NAPC_RUN            NabuGng_Run
static const char *gngpHelp[] = {
    " Joystick or the arrows: move, climb",
    " Fire, >>> or the space bar: throw,",
    "   and a coin and start; with up: for two",
    " Up, button 2 or <<<: jump",
    " RETURN or 1, 2: start 1, 2 players",
    " Coin: TAB or 5",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const char *gngpUp(void)     { return gngUpJumps ? "Jumps (no ladder there)" : "Climbs only"; }
static void gngpUpDo(int d)         { (void)d; gngUpJumps = !gngUpJumps; napp_cfg_set("upjumps", gngUpJumps); }
static const char *gngpFire(void)   { return nfwFire ? "Jumps" : "Throws"; }
static void gngpFireDo(int d)       { (void)d; nfwFire = !nfwFire; napp_cfg_set("swapbuttons", nfwFire); }
static const char *gngpLivesIs(void) { static const char *const t[4] = { "3", "4", "5", "7" }; return t[gngpLives]; }
static void gngpLivesDo(int d)      { gngpLives = (gngpLives + (d < 0 ? 3 : 1)) & 3; gng.in[4] = gngpDsw(); napp_cfg_set("lives", gngpLives); }
static const char *gngpBonusIs(void) { static const char *const t[4] = { "20K, each 70K", "30K, each 80K", "20K and 80K", "30K and 80K" }; return t[gngpBonus]; }
static void gngpBonusDo(int d)      { gngpBonus = (gngpBonus + (d < 0 ? 3 : 1)) & 3; gng.in[4] = gngpDsw(); napp_cfg_set("bonus", gngpBonus); }
static const char *gngpHardIs(void) { static const char *const t[4] = { "Easy", "Normal", "Difficult", "Very difficult" }; return t[gngpHard]; }
static void gngpHardDo(int d)       { gngpHard = (gngpHard + (d < 0 ? 3 : 1)) & 3; gng.in[4] = gngpDsw(); napp_cfg_set("hard", gngpHard); }
static void gngpRedraw(t_Z80CPU *cpu) { picRedraw(cpu); }
static const t_NappSetting gngpSet[] = {
    { "Up", gngpUp, gngpUpDo }, { "Fire", gngpFire, gngpFireDo }, { "Lives (next game)", gngpLivesIs, gngpLivesDo },
    { "Extra life", gngpBonusIs, gngpBonusDo }, { "Difficulty", gngpHardIs, gngpHardDo } };
#define NAPC_HELP           ((const char *const *)gngpHelp)
#define NAPC_SET            gngpSet
#define NAPC_NSET           5
#define NAPC_REDRAW         gngpRedraw
#include "../napp_cart.inl"
