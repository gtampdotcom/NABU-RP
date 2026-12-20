// pc.c - the IBM PC/XT for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuXt.c, built
// with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes to be
// a PC's disk (manifest.txt: kind=pc): .ima .vfd, or an .img in a pc folder; HDD.IMG beside it is C:, and the
// "share" folder beside it a drive. The keyboard is the PC's.
// Its settings (TV/NABU, kept in plugins/pc.cfg): the CPU, a 186 or a 386 (real mode: NabuXt386.inl), and the
// video, a CGA or a VGA (mode 13h and the DAC), and the clock, 4.77 to 33 MHz, each CPU its own (the 186 an XT's
// 4.77 MHz, the 386 16 MHz, about a 386SX-16, at first). They change at once; a program finds
// out when it next asks (Ctrl+Alt+Del starts the PC again). The sound: the speaker, or with an AdLib and a Sound
// Blaster 2.0 (220h, IRQ 7, DMA 1) too, on the AY (NabuXtSb.inl). A faster clock is more of the Pico's time: past what it
// has the PC runs slow (its own clock keeping to its own time).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define XT_386
#define XT_VGA
#define XT_SB
#include "napp_fw.h"
#include "NabuXt.c"

static const char *pcPlug(t_Z80CPU *cpu, const char *file)
{
    if ((size_t)(MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE < NXT_VGA_RAM + NXT_VGA_SIZE)
        return "Not enough memory for";             // Its memory, its disk, its hard disk's buffer, share's, the VGA's.
    c386  = napp_cfg_get("cpu386", 0) != 0;
    pcVga = napp_cfg_get("vga", 0) != 0;
    sbOn  = napp_cfg_get("sb", 1) != 0;
    pcClockOf[0] = napp_cfg_get("clock", 0);
    pcClockOf[1] = napp_cfg_get("clock386", 4);
    NabuXt_SetClock(pcClock);
    NabuXt_Start(cpu, file);
    return NULL;
}

static void pcpRedraw(t_Z80CPU *cpu) { (void)cpu; pvKind = PV_NONE; sbAgain(); }     // Set up again at its next frame.
static const char *pcpHelp[] = {
    " Keys as a PC's, US layout",
    " <<< >>>: PgUp PgDn",
    " YES NO: Insert Delete",
    " DEL: backspace",
    " SYM then a digit: F1-F10",
    " SYM then a letter: Alt and it",
    " SYM then / ? -: \\ | ~",
    " SYM then left, right: Home, End",
    " Joystick 1: the game port",
    " Clock: past the Pico's speed, slow",
    " CPU, Video: a program sees them when",
    "  it next looks (Ctrl+Alt+Del: again)",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const char *pcpCpu(void) { return c386 ? "386" : "186"; }
static void pcpCpuSet(int dir) { (void)dir; NabuXt_Set386(!c386); napp_cfg_set("cpu386", c386); }
static const char *pcpVid(void) { return pcVga ? "VGA" : "CGA"; }
static void pcpVidSet(int dir) { (void)dir; NabuXt_SetVga(!pcVga); napp_cfg_set("vga", pcVga); }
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
static const t_NappSetting pcpSet[] = { { "CPU", pcpCpu, pcpCpuSet }, { "Video", pcpVid, pcpVidSet }, { "Clock", pcpClk, pcpClkSet },
                                        { "Sound", pcpSnd, pcpSndSet } };
#define NAPD_HELP           ((const char *const *)pcpHelp)
#define NAPD_SET            pcpSet
#define NAPD_NSET           4
#define NAPD_REDRAW         pcpRedraw
#define NAPD_TITLE          "PC"
#define NAPD_HINT           ".ima .vfd .img"
#define NAPD_KEEP           0x8000
#define NAPD_F18A
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_RAW)
#define NAPD_START(c, f)    pcPlug(c, f)
#define NAPD_LINE           NabuXt_Line
#define NAPD_RUN            NabuXt_Run
// The PC's own picture, not the 256 dots across the screen has of it: 320 x 200, or text. 640 dots across, or 80
// columns: each line twice.
static int pcpShotW;
static void pcpLine(int y, uint16_t *rgb)
{
    if (pcpShotW > 320)
        y >>= 1;
    if (pvKind == PV_TEXT)
    {
        for (int x = 0; x < pcpShotW; x++)
        {
            int at = (y >> 3) * pvCols + x / 6;
            rgb[x] = pcRgb[(xtFont[pvName[at] * 8 + (y & 7)] >> (7 - x % 6)) & 1 ? pvAttr[at] >> 4 : pvAttr[at] & 15];
        }
        return;
    }
    memset(rgb, 0, (size_t)pcpShotW * sizeof(rgb[0]));
    if (vgaOn13)                                        // As pvVgaFrame().
    {
        uint32_t lines = (vgaCrtc[0x12] | ((vgaCrtc[0x07] & 2) << 7) | ((vgaCrtc[0x07] & 0x40) << 3)) + 1u;
        int      rows  = (int)(lines / (((vgaCrtc[0x09] & 0x1F) + 1u) << (vgaCrtc[0x09] >> 7)));
        uint32_t at = (((((uint32_t)vgaCrtc[0x0C] << 8) | vgaCrtc[0x0D]) + (uint32_t)y * vgaCrtc[0x13] * 2) << 2);
        if (rows >= 1 && rows < 200 && y >= rows)
            return;
        for (uint32_t x = 0; x < 320; x++)
            rgb[x] = picRgb[vgaRam[(at + x) & (NXT_VGA_SIZE - 1)]];
        return;
    }
    if (!(cgaMode & 8))
        return;
    const uint8_t *s = &pcVram[(y & 1) * 0x2000 + (y >> 1) * 80];   // As pvGraphicsFrame().
    uint8_t        c = cgaColour;
    for (int x = 0; x < pcpShotW; x++)
    {
        if (pcpShotW == 640)
            rgb[x] = (s[x >> 3] >> (7 - (x & 7))) & 1 ? pcRgb[c & 15] : 0;
        else
        {
            int v = (s[x >> 2] >> ((3 - (x & 3)) * 2)) & 3;
            int p = (cgaMode & 4) ? (v == 1 ? 3 : v == 2 ? 4 : 7) : v * 2 + ((c & 0x20) ? 1 : 0);
            rgb[x] = pcRgb[v == 0 ? c & 15 : p | ((c & 0x10) ? 8 : 0)];
        }
    }
}
static bool pcpShot(t_NappShot *s)
{
    if (pvKind == PV_NONE)
        return false;
    pcpShotW = pvKind == PV_TEXT ? pvCols * 6 : !vgaOn13 && (cgaMode & 0x10) ? 640 : 320;
    s->w    = pcpShotW;
    s->h    = pcpShotW > 320 ? 400 : 200;
    s->line = pcpLine;
    return true;
}
#define NAPP_SHOT           pcpShot
#include "../napp_drv.inl"
