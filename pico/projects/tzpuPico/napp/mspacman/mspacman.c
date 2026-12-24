// mspacman.c - Ms. Pac-Man (and Pac-Man) for the NABU picoZ80 as a native program (.nap): NabuPac.c, built with napp_fw.h as
// the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens mspacman.zip, pacman.zip and puckman.zip
// (manifest.txt).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
static uint8_t *napcCart, *napcBios;
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios
#include "NabuPac.c"

// The set from the zip, into work: NULL if it is all there.
static const char *pacWhy(const uint8_t *zip, uint32_t size, uint8_t *set)
{
    static char text[48];
    const char *no = NabuPac_Load(zip, size, set);
    if (no == NULL)
        return NULL;
    if (no[0] == '\0')
        return "Not a zip of Ms. Pac-Man or Pac-Man:";
    snprintf(text, sizeof(text), "%s is not in it:", no);
    return text;
}

// The board's switches: a coin a game, as many lives, the bonus. Kept in the plugin's .cfg, as the picture is.
static int pacpLives, pacpBonus, pacpHard;
static uint8_t pacpDsw(void)
{
    return (uint8_t)(0x81 | pacpLives << 2 | pacpBonus << 4 | (pacpHard ? 0 : 0x40));
}
static void pacpBefore(void)
{
    pacpLives = napp_cfg_get("lives", 2) & 3;
    pacpBonus = napp_cfg_get("bonus", 0) & 3;
    pacpHard  = napp_cfg_get("hard", 0) & 1;
    pacFollow = napp_cfg_get("follow", 0) != 0;
    pacNarrow = napp_cfg_get("narrow", 0) != 0;
}

#define NAPC_TITLE          "Ms. Pac-Man"
#define NAPC_HINT           "mspacman.zip"
#define NAPC_ROM_MAX        0x200000
#define NAPC_AFTER          0
#define NAPC_WORK           0x10000
#define NAPC_WHY(r, n)      pacWhy(r, n, work)
#define NAPC_BEFORE         pacpBefore()
#define NAPC_START(c, r, n, w) NabuPac_Start(c, w, pacpDsw())
#define NAPC_LINE           NabuPac_Line
#define NAPC_RUN            NabuPac_Run
static const char *pacpHelp[] = {
    " Joystick or the arrows: move",
    " Fire, the space bar: a coin, and",
    "   start; with up: for two players",
    " RETURN or 1, 2: start 1, 2 players",
    " Coin: TAB or 5",
    " 3: as wide as it is, or narrow",
    " 4: all of the maze, or following",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const char *pacpView(void)   { return pacFollow ? "Follows the player" : "All of the maze"; }
static void pacpViewDo(int d)       { (void)d; pacFollow = !pacFollow; napp_cfg_set("follow", pacFollow); }
static const char *pacpWide(void)   { return pacNarrow ? "Narrow, as the monitor" : "Wide"; }
static void pacpWideDo(int d)       { (void)d; pacNarrow = !pacNarrow; pacWidth(); napp_cfg_set("narrow", pacNarrow); }
static const char *pacpLivesIs(void) { static const char *const t[4] = { "1", "2", "3", "5" }; return t[pacpLives]; }
static void pacpLivesDo(int d)      { pacpLives = (pacpLives + (d < 0 ? 3 : 1)) & 3; pac.dsw = pacpDsw(); napp_cfg_set("lives", pacpLives); }
static const char *pacpBonusIs(void) { static const char *const t[4] = { "At 10,000", "At 15,000", "At 20,000", "None" }; return t[pacpBonus]; }
static void pacpBonusDo(int d)      { pacpBonus = (pacpBonus + (d < 0 ? 3 : 1)) & 3; pac.dsw = pacpDsw(); napp_cfg_set("bonus", pacpBonus); }
static const char *pacpHardIs(void) { return pacpHard ? "Hard" : "Normal"; }
static void pacpHardDo(int d)       { (void)d; pacpHard = !pacpHard; pac.dsw = pacpDsw(); napp_cfg_set("hard", pacpHard); }
static void pacpRedraw(t_Z80CPU *cpu) { picRedraw(cpu); }
static const t_NappSetting pacpSet[] = {
    { "Picture", pacpView, pacpViewDo }, { "Width", pacpWide, pacpWideDo }, { "Lives (next game)", pacpLivesIs, pacpLivesDo },
    { "Extra life", pacpBonusIs, pacpBonusDo }, { "Difficulty", pacpHardIs, pacpHardDo } };
#define NAPC_HELP           ((const char *const *)pacpHelp)
#define NAPC_SET            pacpSet
#define NAPC_NSET           5
#define NAPC_REDRAW         pacpRedraw
#include "../napp_cart.inl"
