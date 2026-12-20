// text.c - the text viewer for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuText.c, built
// with napp_fw.h as the firmware, and napp_cart.inl. In the menu's plugins/ folder it opens what the menu takes to be
// text (manifest.txt: kind=text). The joysticks are the arrows, the button a screen on, an arrow held comes again.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#include "../../src/drivers/NABU/NabuText.c"

#define NAPC_TITLE          "Text"
#define NAPC_HINT           ".txt and the like"
#define NAPC_ROM_MAX        0x100000
#define NAPC_AFTER          0
#define NAPC_WORK           64
#define NAPC_WHY(r, n)      ((void)(r), (void)(n), (const char *)NULL)
#define NAPC_BEFORE         (nfwKeyMode = NFW_KEYS_ARROWS, nfwJoyButton = 0xE7, nfwRepeat = true)
#define NAPC_START(c, r, n, w) NabuText_Start(c, r, n, file)
#define NAPC_LINE           NabuText_Line
#define NAPC_RUN            NabuText_Run
static const char *txtpHelp[] = {
    " Up, down, or GO: a line",
    " Right, YES, space bar: a screen on",
    " Left, NO, DEL: a screen back",
    " >>>: the end   <<<: the start",
    " Joystick: arrows, button a screen",
    " ESC: back to the NABU's menu",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
#define NAPC_HELP           ((const char *const *)txtpHelp)
#define NAPC_SET            NULL
#define NAPC_NSET           0
#define NAPC_REDRAW         txtRedraw
static void txtpLine(int y, uint16_t *rgb)                 // 80 columns: each line twice, or it is twice as wide.
{
    if (txtW == 80)
        y >>= 1;
    const uint8_t *row = txtWant + (y >> 3) * txtW;
    for (int x = 0; x < txtW * 6; x++)
        rgb[x] = (napp->font[row[x / 6] * 8 + (y & 7)] >> (7 - x % 6)) & 1 ? 0xFFF : 0x000;
}
static bool txtpShot(t_NappShot *s)
{
    s->w    = txtW * 6;
    s->h    = txtW == 80 ? TXT_ROWS * 16 : TXT_ROWS * 8;
    s->line = txtpLine;
    return true;
}
#define NAPP_SHOT           txtpShot
#include "../napp_cart.inl"
