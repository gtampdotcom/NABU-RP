// galaga.c - Galaga for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuGal.c, built with
// napp_fw.h as the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens the zips the menu finds to be
// Galaga (manifest.txt: kind=galaga).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
static uint8_t *napcCart, *napcBios;
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios
#include "NabuGal.c"

// The set from the zip, into work: NULL if it is all there.
static const char *galWhy(const uint8_t *zip, uint32_t size, uint8_t *set)
{
    static char text[48];
    const char *no = NabuGal_Load(zip, size, set);
    if (no == NULL)
        return NULL;
    if (no[0] == '\0')
        return "Not a zip of Galaga:";
    snprintf(text, sizeof(text), "%s is not in it:", no);
    return text;
}

#define NAPC_TITLE          "Galaga"
#define NAPC_HINT           "galaga.zip"
#define NAPC_ROM_MAX        0x440000
#define NAPC_AFTER          0
#define NAPC_WORK           0x10000
#define NAPC_F18A
#define NAPC_WHY(r, n)      galWhy(r, n, work)
#define NAPC_START(c, r, n, w) NabuGal_Start(c, w)
#define NAPC_LINE           NabuGal_Line
#define NAPC_RUN            NabuGal_Run
static const char *galpHelp[] = {
    " Joystick or the arrows: move",
    " Fire: the button, space bar,",
    "   >>> <<< NO or YES",
    " Start 1 player: RETURN or 1",
    " Start 2 players: 2",
    " Coin: TAB or 5",
    " 3: as wide as it is, or narrow",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const char *galpWide(void)   { return galNarrow ? "Narrow, as the monitor" : "Wide"; }
static void galpWideDo(int d)       { (void)d; galNarrow = !galNarrow; galWidth(); }
static void galpRedraw(t_Z80CPU *cpu) { picRedraw(cpu); }
static const t_NappSetting galpSet[] = { { "Picture", galpWide, galpWideDo } };
#define NAPC_HELP           ((const char *const *)galpHelp)
#define NAPC_SET            galpSet
#define NAPC_NSET           1
#define NAPC_REDRAW         galpRedraw
#include "../napp_cart.inl"
