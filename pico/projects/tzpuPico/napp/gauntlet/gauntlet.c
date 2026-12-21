// gauntlet.c - Gauntlet, the arcade game, for the NABU picoZ80 as a native program (.nap): the firmware's own driver,
// NabuGaunt.c, built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens the
// zips the menu finds to be Gauntlet (manifest.txt: kind=gauntlet): the user's own MAME set. As the firmware, the zip
// in the cartridge's banks, the image made of it after it (NGAUNT_IMG).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuGaunt.c"

static const char *gtPlug(t_Z80CPU *cpu, const char *file)
{
    static char text[48];
    int size = nfwRead(file, NMSX_CART(cpu), NGAUNT_ZIP_MAX);
    if (size < 0)
        return "Cannot read it, or over 1M:";
    if ((uint32_t)(NGAUNT_IMG(cpu) - nfwPsram.RAM) + 0x120000u > nfwBanks * MEMORY_PAGE_SIZE)
        return "Not enough memory for";
    const char *no = NabuGaunt_Load(NMSX_CART(cpu), (uint32_t)size, NGAUNT_IMG(cpu));
    if (no != NULL)
    {
        snprintf(text, sizeof(text), "%s is not in it:", no[0] != '\0' ? no : "Gauntlet");
        return text;
    }
    NabuGaunt_Start(cpu, NGAUNT_IMG(cpu));
    return NULL;
}

static void gtpButtonsHelp(void);
static const char *gtpFire(void)  { return nfwFire ? "Button is magic" : "Button is fire"; }
static void gtpFireDo(int d)
{
    (void)d;
    nfwFire = !nfwFire;
    gtpButtonsHelp();
    napp_cfg_set("swapbuttons", nfwFire);
}
static const char *gtpWide(void)    { return gtNarrow ? "The playfield as it is" : "Squeezed"; }
static void gtpWideDo(int d)        { (void)d; gtNarrow = !gtNarrow; gtWidth(); }
static const char *gtpHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Joystick 2: player 2",
    " Fire: button, space bar, >>> or NO",
    " Magic: <<< or YES",
    " Coin: RETURN or TAB (5, 6)",
    " 3: picture squeezed or not",
    " SYM: swap the joysticks",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting gtpSet[] = {
    { "Buttons (saved)", gtpFire, gtpFireDo },
    { "Picture", gtpWide, gtpWideDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPD_HELP           ((const char *const *)gtpHelp)
#define NAPD_SET            gtpSet
#define NAPD_NSET           3
#define NAPD_REDRAW         picRedraw
static void gtpButtonsHelp(void)
{
    gtpHelp[2] = nfwFire ? " Magic: button, space bar, >>> or NO" : " Fire: button, space bar, >>> or NO";
    gtpHelp[3] = nfwFire ? " Fire: <<< or YES" : " Magic: <<< or YES";
}
#define NAPD_TITLE          "Gauntlet"
#define NAPD_HINT           "gauntlet.zip"
#define NAPD_F18A
#define NAPD_BEFORE         (nfwFire = napp_cfg_get("swapbuttons", 0) != 0, gtpButtonsHelp())
#define NAPD_START(c, f)    gtPlug(c, f)
#define NAPD_LINE           NabuGaunt_Line
#define NAPD_RUN            NabuGaunt_Run
#include "../napp_drv.inl"
