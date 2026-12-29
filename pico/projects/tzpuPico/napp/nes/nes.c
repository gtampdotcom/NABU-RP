// nes.c - the NES for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuNes.c, built with
// napp_fw.h as the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens what manifest.txt names.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
// Its own names: the firmware's driver is in the DLL too.
#define NabuNes_Line           nespLine
#define NabuNes_Mapper         nespMapper
#define NabuNes_Start          nespStart
#define NabuNes_Stop           nespStop
#define NabuNes_Supported      nespSupported
#define NabuNes_Run            nespRun
#define NabuHost_NesFrame      nespHostFrame
static uint8_t *napcCart, *napcBios;
#define NMSX_CART(cpu)      napcCart
#define NMSX_BIOS(cpu)      napcBios

// FujiNet: its cartridge's mailbox at 5000h, the online games' list, TNFS servers' files.
bool NabuNes_Supported(const uint8_t *rom, uint32_t size);
static const char *nespCheck(const char *name, const uint8_t *d, uint32_t n)
{
    (void)name;
    return NabuNes_Supported(d, n) ? NULL : "Not a NES cartridge it can run";
}
static bool nespWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".nes") == 0;
}
#define TN_TITLE            "NES: network"
#define TN_SERVERS          "ec.tnfs.io/nes", "fujinet.online", NULL
#define TN_WANT(n)          nespWant(n)
#define LB_PLATFORM         "nes"
#define LB_MAX              0x80010
#define LB_CHECK(name, d, n) nespCheck(name, d, n)
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define MB_SIZE             0x800
#define MB_DATA             0
#define MB_SLICE            1024
#define MB_SLICES           1
#define MB_STATUS           0x400
#define MB_STATUS_END       0x420
#define MB_PROTO            1
#include "../napp_fujimb.inl"
#define NES_FUJI
#include "NabuNes.c"

#define NAPC_TITLE          "NES"
#define NAPC_HINT           ".nes"
#define NAPC_ROM_MAX        0x100010
#define NAPC_AFTER          0
#define NAPC_WORK           (0x10000 + G2_WORK)   // NabuNes_Start's work, and a TMS9918A's picture after it.
#define NAPC_WHY(r, n)      (NabuNes_Supported(r, n) ? NULL : "Not a NES cartridge it can run")
#define NAPC_START          NabuNes_Start
#define NAPC_LINE           NabuNes_Line
#define NAPC_RUN            NabuNes_Run
static const char *nespHelp[] = {
    " Joystick 1, or the arrows: player 1",
    " Joystick 2: player 2",
    " A: fire, space bar, >>> or NO",
    " B: <<< or YES",
    " START: RETURN or PAUSE",
    " SELECT: TAB or ESC",
    " SYM: swap the joysticks",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static void nespButtonsHelp(void)
{
    nespHelp[2] = nfwFire ? " B: fire, space bar, >>> or NO" : " A: fire, space bar, >>> or NO";
    nespHelp[3] = nfwFire ? " A: <<< or YES" : " B: <<< or YES";
}
// Buttons (kept in nes.cfg as swapbuttons=1).
static const char *nespSwap(void)   { return nfwFire ? "Fire is B" : "Fire is A"; }
static void nespSwapDo(int d)
{
    (void)d;
    nfwFire = !nfwFire;
    nespButtonsHelp();
    napp_cfg_set("swapbuttons", nfwFire);
}
static const t_NappSetting nespSet[] = {
    { "Buttons (saved)", nespSwap, nespSwapDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    LB_SETTING,
};
#define NAPC_HELP           ((const char *const *)nespHelp)
#define NAPC_SET            nespSet
#define NAPC_NSET           3
#define NAPC_BEFORE         (nfwFire = napp_cfg_get("swapbuttons", 0) != 0, nespButtonsHelp())
#define NAPC_REDRAW         nesRedraw
static void nespShotLine(int y, uint16_t *rgb)
{
    uint8_t ref[256], grey = (pMask & 1) ? 0x30 : 0x3F;
    nesRefLine(y, ref);
    for (int x = 0; x < 256; x++)
        rgb[x] = nesRgb[pal[(ref[x] & 3) ? ref[x] : 0] & grey];
}
static bool nespShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = 240;
    s->line = nespShotLine;
    return true;
}
#define NAPP_SHOT           nespShot
#define NAPP_SHOT_READY     (nLine == 240)
#include "../napp_cart.inl"
