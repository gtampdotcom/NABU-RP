// pc.c - the IBM PC/XT for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuXt.c, built
// with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes to be
// a PC's disk (manifest.txt: kind=pc): .ima .vfd, or an .img in a pc folder; HDD.IMG beside it is C:, and the
// "share" folder beside it a drive. The keyboard is the PC's.
// Its settings (TV/NABU, kept in plugins/pc.cfg): the CPU, a 186 or a 386 (real mode: NabuXt386.inl), the video card, a
// CGA, a VGA, a Tandy 1000's, a Hercules or a Plantronics ColorPlus (NabuXtVid.inl), and the clock, 4.77 to 33 MHz, each CPU its own (the 186 an XT's
// 4.77 MHz, the 386 16 MHz, about a 386SX-16, at first). They change at once; a program finds
// out when it next asks (Ctrl+Alt+Del starts the PC again). The sound: the speaker, or with an AdLib and a Sound
// Blaster 2.0 (220h, IRQ 7, DMA 1) too, on the AY (NabuXtSb.inl). A faster clock is more of the Pico's time: past what it
// has the PC runs slow (its own clock keeping to its own time).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define XT_386
#define XT_SB
#include "napp_fw.h"
#include <stdio.h>

// FujiNet: PC, the online games' list, TNFS servers' files.
static const char *f5Check(const uint8_t *d, uint32_t n);
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".img") == 0 || strcasecmp(dot, ".ima") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "PC: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "msdos"
#define LB_MAX              (1760u * 1024u)
#define LB_CHECK(name, d, n) f5Check(d, n)
static uint8_t *emAway(uint32_t size);
static uint8_t *f5Disk(void);
#define LB_ALLOC(n)         emAway(n)
#define LB_FILE()           f5Disk()
#define FN_JCRLF
#define FN_EOL              0x0A
#include "../napp_lobby.inl"
#define XT_FUJI
#include "NabuXt.c"

static void pcpNet(int dir)
{
    (void)dir;
    if (lbMenu())
        napp_help_close();
    else
        f5Back();
}
static bool pcNet(t_Z80CPU *cpu)
{
    (void)cpu;
    if (lbGo)
        f5Start();
    return false;
}

static uint8_t pcpCard;                                 // The card chosen: the PC's as its menu closes.

static const char *pcPlug(t_Z80CPU *cpu, const char *file)
{
    if ((size_t)(MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE < NXT_END)
        return "Not enough memory for";             // Its memory, its disk, its hard disk's buffer, share's, the VGA's.
    c386  = napp_cfg_get("cpu386", 0) != 0;
    pcCard = (uint8_t)napp_cfg_get("vga", 0);           // 0 the CGA, 1 the VGA, 2 the Tandy, 3 the Hercules, 4 the Plantronics.
    if (pcCard >= PC_CARDS)
        pcCard = PC_CGA;
    pcpCard = pcCard;
    sbOn  = napp_cfg_get("sb", 1) != 0;
    msStick = (uint8_t)napp_cfg_get("stick", MS_AUTO);
    if (msStick >= MS_STICKS)
        msStick = MS_AUTO;
    msFire = (uint8_t)napp_cfg_get("fire", 0);
    if (msFire >= MS_FIRES)
        msFire = 0;
    pcClockOf[0] = napp_cfg_get("clock", 0);
    pcClockOf[1] = napp_cfg_get("clock386", 4);
    NabuXt_SetClock(pcClock);
    NabuXt_Start(cpu, file);
    return NULL;
}

static void pcpRedraw(t_Z80CPU *cpu)                    // Set up again at its next frame.
{
    (void)cpu;
    msKeys(0);                                          // What the stick held as the menu came.
    NabuXt_SetCard(pcpCard);
    pvKind = PV_NONE;
    sbAgain();
}
static const char *pcpHelp[] = {
    " <<< >>>: PgUp PgDn   YES NO: Ins Del",
    " DEL: backspace   SYM, digit: F1-F10",
    " SYM then a letter: Alt and it",
    " SYM then / ? -: \\ | ~",
    " SYM then left, right: Home, End",
    " SYM then up, down: 43, 50 line text",
    " Joystick 1: as set   2: the mouse",
    " Mouse: fire left; SYM then fire right",
    " CPU, Video: then Ctrl+Alt+Del",
    NULL
};
static const char *pcpCpu(void) { return c386 ? "386" : "186"; }
static void pcpCpuSet(int dir) { (void)dir; NabuXt_Set386(!c386); napp_cfg_set("cpu386", c386); }
static const char *pcpVid(void)
{
    static const char *const name[PC_CARDS] = { "CGA", "VGA", "Tandy", "Hercules", "Plantronics" };
    return name[pcpCard];
}
static void pcpVidSet(int dir)
{
    pcpCard = (uint8_t)((pcpCard + (dir < 0 ? PC_CARDS - 1 : 1)) % PC_CARDS);
    napp_cfg_set("vga", pcpCard);
}
static const char *pcpClk(void)
{
    static const char *const name[PC_NCLOCKS] = { "4.77 MHz", "8 MHz", "10 MHz", "12 MHz", "16 MHz", "20 MHz", "25 MHz", "33 MHz" };
    return name[pcClock];
}
static void pcpClkSet(int dir)
{
    NabuXt_SetClock(dir < 0 ? (pcClock + PC_NCLOCKS - 1) % PC_NCLOCKS : (pcClock + 1) % PC_NCLOCKS);
    napp_cfg_set(c386 ? "clock386" : "clock", pcClock);
}
static const char *pcpSnd(void) { return sbOn ? "SB + AdLib" : "Speaker"; }
static void pcpSndSet(int dir) { (void)dir; sbSet(!sbOn); napp_cfg_set("sb", sbOn); }
static const char *pcpStick(void)
{
    static const char *const name[MS_STICKS] = { "Auto", "Mouse", "Game port", "Arrow keys" };
    return name[msStick];
}
static void pcpStickSet(int dir)
{
    msKeys(0);
    msStick = (uint8_t)((msStick + (dir < 0 ? MS_STICKS - 1 : 1)) % MS_STICKS);
    napp_cfg_set("stick", msStick);
}
static const char *pcpFire(void)
{
    static const char *const name[MS_FIRES] = { "Space", "Enter", "Ctrl", "Alt", "Shift", "Esc" };
    return msStick == MS_KEYS ? name[msFire] : "(for Arrow keys)";
}
static void pcpFireSet(int dir)
{
    if (msStick != MS_KEYS)
        return;
    msKeys(0);
    msFire = (uint8_t)((msFire + (dir < 0 ? MS_FIRES - 1 : 1)) % MS_FIRES);
    napp_cfg_set("fire", msFire);
}
static const t_NappSetting pcpSet[] = { { "CPU", pcpCpu, pcpCpuSet }, { "Video", pcpVid, pcpVidSet }, { "Clock", pcpClk, pcpClkSet },
                                        { "Sound", pcpSnd, pcpSndSet }, { "Joystick 1", pcpStick, pcpStickSet },
                                        { "Fire button", pcpFire, pcpFireSet },
                                        { "Online games", lbBrowse, pcpNet } };
#define NAPD_HELP           ((const char *const *)pcpHelp)
#define NAPD_SET            pcpSet
#define NAPD_NSET           7
#define NAPD_REDRAW         pcpRedraw
#define NAPD_TITLE          "PC"
#define NAPD_HINT           ".ima .vfd .img"
#define NAPD_NET(c)         pcNet(c)
#define NAPD_KEEP           0x8000
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_RAW)
#define NAPD_START(c, f)    pcPlug(c, f)
#define NAPD_LINE           NabuXt_Line
#define NAPD_RUN            NabuXt_Run
// The PC's own picture, not the 256 dots across the screen has of it: every dot of its rows, or text. 640 dots across or
// more, or 80 columns: 200 lines each twice.
static int pcpShotW, pcpShotH;
static void pcpLine(int y, uint16_t *rgb)
{
    if (pvKind == PV_TEXT)
    {
        if (pcpShotW > 320)
            y >>= 1;
        for (int x = 0; x < pcpShotW; x++)
        {
            int at = (y >> 3) * pvCols + x / 6;
            rgb[x] = pvRgb[(pvFont[pvName[at] * 8 + (y & 7)] >> (7 - x % 6)) & 1 ? pvAttr[at] >> 4 : pvAttr[at] & 15];
        }
        return;
    }
    pvDecode((uint32_t)y * vp.lines / (uint32_t)pcpShotH, vpLine[0], true);
    pvMouse((uint32_t)y * vp.lines / (uint32_t)pcpShotH, vpLine[0]);
    for (int x = 0; x < pcpShotW; x++)
        rgb[x] = picRgb[vpLine[0][x]];
}
static bool pcpShot(t_NappShot *s)
{
    if (pvKind == PV_NONE)
        return false;
    pcpShotW = pvKind == PV_TEXT ? pvCols * 6 : vp.w;
    if (pvKind == PV_TEXT)
        pcpShotH = (pvRows > PV_ROWS ? PV_ROWS : pvRows) * (pcpShotW > 320 ? 16 : 8);
    else if (pcpShotW > 320)
        pcpShotH = vp.lines < 300 ? vp.lines * 2 : vp.lines;
    else
        pcpShotH = vp.lines / vp.per < 200 ? 200 : vp.lines / vp.per;
    s->w    = pcpShotW;
    s->h    = pcpShotH;
    s->line = pcpLine;
    return true;
}
#define NAPP_SHOT           pcpShot
#include "../napp_drv.inl"
