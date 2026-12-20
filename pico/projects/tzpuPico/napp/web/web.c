// web.c - the web browser for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuWeb.c, built
// with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes to be
// a page (manifest.txt: kind=web: .htm .html .url); started itself, it has a page of its own. Pages from the internet come
// by the WiFi (NabuWebNet.inl) or over the HCCA (RetroNET), which it drives itself. On the F18A in colour, else on the TMS9918A in text.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // NabuWeb.c has PIC_DEFER.
#include "napp_fw.h"
#define WEB_WIFI
#define NN_TLS
#define NN_ESC              webNetEsc
#define NN_ROOTS            "web/webroots.h"
#include "../napp_net.inl"
#include "NabuWeb.c"

static const char *webPlug(t_Z80CPU *cpu, const char *file)
{
    if (NWEB_BANKS < 16)
        return "Not enough memory for";
    webNetMode = napp_cfg_get("net", WN_BOTH);          // plugins/web.cfg
    if (webNetMode < WN_BOTH || webNetMode > WN_HCCA)
        webNetMode = WN_BOTH;
    NabuWeb_Start(cpu, file);
    return NULL;
}

static const char *webpHelp[] = {
    " Up, down: scroll   YES, NO: a screen",
    " >>> <<< or TAB: choose a link",
    " GO: follow it   Left: back",
    " G: type an address   R: again",
    " H: home   D: save the link, or page",
    " Up at the top: the address bar",
    " Joystick: right chooses a link, the",
    "  button follows it, left goes back",
    " ESC or left: stop loading",
    " ESC: back to the NABU's menu",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const char *webpNet(void)
{
    static const char *const name[] = { "WiFi, else adapter", "WiFi only", "Adapter only" };
    return name[webNetMode];
}
static void webpNetDo(int dir)
{
    webNetMode = (webNetMode + (dir < 0 ? 2 : 1)) % 3;
    napp_cfg_set("net", webNetMode);
}
static const t_NappSetting webpSet[] = { { "Internet", webpNet, webpNetDo } };
#define NAPD_HELP           ((const char *const *)webpHelp)
#define NAPD_SET            webpSet
#define NAPD_NSET           1
#define NAPD_NOFILE
#define NAPD_REDRAW         webRedraw
#define NAPD_TITLE          "Web"
#define NAPD_HINT           ".htm .html .url"
#define NAPD_BEFORE         webpKeys()
static void webpKeys(void)                              // The joysticks with codes of their own: right chooses a link there.
{
    static const uint8_t arrow[4] = { WEB_JOY_LEFT, WEB_JOY_DOWN, WEB_JOY_RIGHT, WEB_JOY_UP };
    nfwKeyMode   = NFW_KEYS_ARROWS;
    nfwJoyButton = WEB_JOY_FIRE;
    memcpy(nfwJoyArrow, arrow, sizeof(arrow));
}
#define NAPD_START(c, f)    webPlug(c, f)
#define NAPD_LINE           NabuWeb_Line
#define NAPD_RUN            NabuWeb_Run
static void webpLine(int y, uint16_t *rgb)
{
    for (int x = 0; x < 256; x++)
        rgb[x] = picRgb[picBuf[y][x]];
}
static bool webpShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = wt.on ? 192 : PIC_LINES;                  // A TMS9918A has the first 192.
    s->line = webpLine;
    return true;
}
#define NAPP_SHOT           webpShot
#include "../napp_drv.inl"
