// vectrex.c - the Vectrex for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuVec.c, built
// with napp_fw.h as the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens what the menu takes to be
// a Vectrex cartridge (manifest.txt). The BIOS is the user's vectrex.rom: in plugins/vectrex/,
// in the menu's folder, or at the root.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#include "NabuVec.c"

// The cartridge, and the BIOS into bios: NULL if it can run.
static const char *vecWhy(const uint8_t *rom, uint32_t size, uint8_t *bios)
{
    if (!NabuVec_Supported(rom, size))
        return "Not a Vectrex cartridge:";
    if (!NabuVec_IsSystem(rom, size) && !nfwBios("plugins/vectrex/vectrex.rom", bios, NVEC_BIOS_SIZE) &&
        !nfwBios("vectrex.rom", bios, NVEC_BIOS_SIZE))
        return "Needs vectrex.rom in plugins/vectrex/ for";
    return NULL;
}

#define NAPC_TITLE          "Vectrex"
#define NAPC_HINT           ".vec .gam"
#define NAPC_ROM_MAX        0x100000
#define NAPC_AFTER          0
#define NAPC_WORK           NVEC_BIOS_SIZE
#define NAPC_WHY(r, n)      vecWhy(r, n, work)
#define NAPC_START(c, r, n, w) NabuVec_Start(c, w, r, n)
#define NAPC_LINE           NabuVec_Line
#define NAPC_RUN            NabuVec_Run
static const char *vecpHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Joystick 2: player 2",
    " Button 4: fire, space bar, >>> or NO",
    " Button 3: <<< or YES",
    " Button 1: RETURN or PAUSE",
    " Button 2: TAB or ESC",
    " 1-4: buttons 1-4",
    " 0: the overlay's colour",
    " SYM: swap the joysticks",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static void vecpButtonsHelp(void)
{
    vecpHelp[2] = nfwFire ? " Button 3: fire, space bar, >>> or NO" : " Button 4: fire, space bar, >>> or NO";
    vecpHelp[3] = nfwFire ? " Button 4: <<< or YES" : " Button 3: <<< or YES";
}
static const char *vecpFire(void)  { return nfwFire ? "Fire is 3" : "Fire is 4"; }
static void vecpFireDo(int d)
{
    (void)d;
    nfwFire = !nfwFire;
    vecpButtonsHelp();
    napp_cfg_set("swapbuttons", nfwFire);
}
static const char *vecpTint(void)
{
    static const char *const n[VXCV_TINTS] = { "White", "Blue", "Green", "Yellow", "Red", "Magenta" };
    return n[vecTint % VXCV_TINTS];
}
static void vecpTintDo(int d)       { vecTint = (uint8_t)((vecTint + (d < 0 ? VXCV_TINTS - 1 : 1)) % VXCV_TINTS); }
static const t_NappSetting vecpSet[] = {
    { "Buttons (saved)", vecpFire, vecpFireDo },
    { "Colour", vecpTint, vecpTintDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPC_HELP           ((const char *const *)vecpHelp)
#define NAPC_SET            vecpSet
#define NAPC_NSET           3
#define NAPC_REDRAW         vecRedraw
#define NAPC_BEFORE         (nfwFire = napp_cfg_get("swapbuttons", 0) != 0, vecpButtonsHelp())
static bool nfwG2Shot(t_NappShot *s, const uint8_t *pat, const uint8_t *col);
static bool vecpShot(t_NappShot *s)     { return nfwG2Shot(s, wantPat, wantCol); }
#define NAPP_SHOT           vecpShot                        // The picture is only made whole (vecFrame).
#include "../napp_cart.inl"
