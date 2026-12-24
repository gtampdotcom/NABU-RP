// asteroid.c - Asteroids for the NABU picoZ80 as a native program (.nap): NabuAst.c, built with napp_fw.h as the firmware, and
// napp_cart.inl. In the menu's plugins/ folder it opens asteroid.zip and its versions (manifest.txt).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#include "NabuAst.c"

// The set from the zip, into work: NULL if it is all there.
static const char *astWhy(const uint8_t *zip, uint32_t size, uint8_t *set)
{
    static char text[48];
    const char *no = NabuAst_Load(zip, size, set);
    if (no == NULL)
        return NULL;
    if (no[0] == '\0')
        return "Not a zip of Asteroids:";
    snprintf(text, sizeof(text), "%s is not in it:", no);
    return text;
}

// The board's switches, kept in the plugin's .cfg.
static int astpShips, astpLang;
static void astpDsw(void) { astDsw = (uint8_t)(0x80 | (astpShips ? 0 : 4) | astpLang); }
static void astpBefore(void)
{
    astpShips = napp_cfg_get("ships", 0) & 1;
    astpLang  = napp_cfg_get("language", 0) & 3;
    astTint   = (uint8_t)((unsigned)napp_cfg_get("colour", 0) % AST_TINTS);
    astDown   = napp_cfg_get("down", 1) != 0;
    nfwFire   = napp_cfg_get("swapbuttons", 0) != 0;
    astpDsw();
}

#define NAPC_TITLE          "Asteroids"
#define NAPC_HINT           "asteroid.zip"
#define NAPC_ROM_MAX        0x100000
#define NAPC_AFTER          0
#define NAPC_WORK           AST_SET
#define NAPC_WHY(r, n)      astWhy(r, n, work)
#define NAPC_BEFORE         astpBefore()
#define NAPC_START(c, r, n, w) NabuAst_Start(c, w)
#define NAPC_LINE           NabuAst_Line
#define NAPC_RUN            NabuAst_Run
static const char *astpHelp[] = {
    " Joystick or the arrows: left, right,",
    "   up: thrust, down: hyperspace",
    " Fire, >>> or the space bar: shoot,",
    "   and a coin and start; with up: for two",
    " Button 2 or <<<: hyperspace",
    " RETURN or 1, 2: start 1, 2 players",
    " Coin: TAB or 5",
    " Your initials: left, right, then fire",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const char *astpDown(void)   { return astDown ? "Hyperspace" : "Nothing"; }
static void astpDownDo(int d)       { (void)d; astDown = !astDown; napp_cfg_set("down", astDown); }
static const char *astpFire(void)   { return nfwFire ? "Hyperspace" : "Shoots"; }
static void astpFireDo(int d)       { (void)d; nfwFire = !nfwFire; napp_cfg_set("swapbuttons", nfwFire); }
static const char *astpTint(void)
{
    static const char *const t[AST_TINTS] = { "White and grey", "White", "White and blue", "Green", "Amber" };
    return t[astTint];
}
static void astpTintDo(int d)       { astTint = (uint8_t)((astTint + (d < 0 ? AST_TINTS - 1 : 1)) % AST_TINTS); napp_cfg_set("colour", astTint); }
static const char *astpShipsIs(void) { return astpShips ? "4" : "3"; }
static void astpShipsDo(int d)      { (void)d; astpShips = !astpShips; astpDsw(); napp_cfg_set("ships", astpShips); }
static const char *astpLangIs(void) { static const char *const t[4] = { "English", "German", "French", "Spanish" }; return t[astpLang]; }
static void astpLangDo(int d)       { astpLang = (astpLang + (d < 0 ? 3 : 1)) & 3; astpDsw(); napp_cfg_set("language", astpLang); }
static const t_NappSetting astpSet[] = {
    { "Down", astpDown, astpDownDo }, { "Fire", astpFire, astpFireDo }, { "Colour", astpTint, astpTintDo },
    { "Ships (next game)", astpShipsIs, astpShipsDo }, { "Language", astpLangIs, astpLangDo } };
#define NAPC_HELP           ((const char *const *)astpHelp)
#define NAPC_SET            astpSet
#define NAPC_NSET           5
#define NAPC_REDRAW         astRedraw
static bool nfwG2Shot(t_NappShot *s, const uint8_t *pat, const uint8_t *col);
static bool astpShot(t_NappShot *s) { return nfwG2Shot(s, wantPat, wantCol); }
#define NAPP_SHOT           astpShot
#include "../napp_cart.inl"
