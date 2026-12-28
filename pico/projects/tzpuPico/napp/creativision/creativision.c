// creativision.c - the VTech CreatiVision for the NABU picoZ80 as a native program (.nap): its driver, NabuCrv.c, built with
// napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens cartridges (zipped or not) in a folder
// named creativision (manifest.txt). Its ROM is the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#ifndef CV_LOG
#define CV_LOG(...)     debugf(__VA_ARGS__)
#endif
#include "NabuCrv.c"

#define APP_ROOM(cpu)   ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

// The console's ROM, in plugins/creativision: bioscv.rom, or MAME's crvision.zip.
static bool appBios(uint8_t *scratch)
{
    char        file[MAX_IC_FILENAME_LEN + 48];
    const char *dir = NabuMenu_StartDir();
    for (int i = 0; i < 2; i++)
    {
        uint8_t *p = scratch;
        snprintf(file, sizeof(file), "%s%splugins/creativision/%s", dir != NULL ? dir : "", dir != NULL && dir[0] != 0 ? "/" : "", i ? "crvision.zip" : "bioscv.rom");
        int n = ESP_readFile(file, NULL, NULL, NULL, &p, 0x40000, false, 0);
        if (i == 0 && n == 0x800)
        {
            memcpy(cvBios, p, 0x800);
            return true;
        }
        if (i == 1 && n > 0 && n < 0x40000 && zipRead(scratch, (uint32_t)n, "crvision.u20", 0xC3C590C6u, cvBios, 0x800))
            return true;
    }
    return false;
}

static const char *appRead(t_Z80CPU *cpu, const char *file, uint32_t *size)
{
    bool dir = false;
    *size = 0;
    if (!napp->sdSize(file, size, &dir) || dir)
        return "Cannot find it:";
    if (*size == 0 || *size > 0x80000 || *size > APP_ROOM(cpu))
        return "Not a CreatiVision cartridge:";
    if (napp->sdRead(file, 0, NMSX_CART(cpu), *size) != (int)*size)
        return "Cannot read it:";
    return NULL;
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    static char beside[300];
    const char *why, *more = NULL;
    uint32_t    size;
    int         part = 0;
    if (!appBios(NMSX_CART(cpu)))
        return "Needs plugins/creativision/bioscv.rom";
    if ((why = appRead(cpu, file, &size)) != NULL)
        return why;
    if ((why = cvOpen(NMSX_CART(cpu), size, &more, &part)) != NULL)
        return why;
    if (more != NULL)                                   // MAME's sets have a game's other half in its parent's zip.
    {
        const char *name = strrchr(file, '/');
        snprintf(beside, sizeof(beside), "%.*s%s", name != NULL ? (int)(name + 1 - file) : 0, file, more);
        CV_LOG("CreatiVision: the other half is in %s", beside);
        if (appRead(cpu, beside, &size) != NULL || cvOpenMore(NMSX_CART(cpu), size, part) != NULL)
        {
            snprintf(beside, sizeof(beside), "Needs %s beside it:", more);
            return beside;
        }
    }
    if ((why = cvReadyCart()) != NULL)
        return why;
    int by = napp_cfg_get("fire", 0);                   // What is kept, in the plugin's .cfg.
    cvFire = by > 0 && by < 3 ? by : 0;
    cvEasy = napp_cfg_get("easy", 1) != 0;
    NabuCrv_Start(cpu);
    return NULL;
}

static const char *appFire(void)    { static const char *const is[] = { "Button 1", "Button 2", "Both buttons" }; return is[cvFire]; }
static void appFireDo(int d)        { cvFire = (cvFire + (d < 0 ? 2 : 1)) % 3; napp_cfg_set("fire", cvFire); }
static const char *appEasy(void)    { return cvEasy ? "Yes" : "No"; }
static void appEasyDo(int d)        { (void)d; cvEasy = !cvEasy; napp_cfg_set("easy", cvEasy); }
static void appResetDo(int d)       { (void)d; cvResetKey(); CV_LOG("CreatiVision menu: RESET"); napp_help_close(); }
static void appPowerDo(int d)       { (void)d; cvPower(); cvStage = CV_TITLE; CV_LOG("CreatiVision menu: off and on"); napp_help_close(); }

static const char *appHelp[] = {
    " Fire: starts it, and again when over",
    " The stick, before: the game's number",
    " Fire and down for 3 seconds: RESET",
    " Joysticks 1 and 2, or for player 1:",
    " arrows, space or >>>: 1, YES or <<<: 2",
    " PAUSE: RESET, then a letter starts it",
    NULL
};
static const char *appHelpBasic[] = {
    " Type: the keys are the CreatiVision's",
    " DEL: back   CTRL and a key: CNT'L",
    " PAUSE: RESET",
    NULL
};
static const char *appHelpPlain[] = {
    " Joysticks 1 and 2, or for player 1:",
    " arrows, >>>: button 1, <<<: button 2",
    " The other keys are the CreatiVision's",
    " PAUSE: RESET",
    NULL
};
static const t_NappSetting appSet[] = {
    { "RESET", NULL, appResetDo },
    { "Turn it off and on", NULL, appPowerDo },
    { "Fire starts the game", appEasy, appEasyDo },
    { "Joystick's fire", appFire, appFireDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPD_HELP           ((const char *const *)(cvBasic ? appHelpBasic : cvPlain ? appHelpPlain : appHelp))
#define NAPD_SET            appSet
#define NAPD_NSET           5
#define NAPD_REDRAW         cvRedraw
#define NAPD_PAUSE(c, on)   cvPause(on)
#define NAPD_TITLE          "CreatiVision"
#define NAPD_HINT           "a cartridge in a folder named creativision"
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuCrv_Line
#define NAPD_RUN            NabuCrv_Run
// The TMS9918A's line as its VRAM and registers are now: its four modes, its sprites (four a line).
static void __attribute__((optimize("Os"))) appLine(int y, uint16_t *rgb)
{
    const uint8_t *r = cvVReg, *v = cvVram;
    uint8_t  dot[256], back = r[7] & 15;
    unsigned names = (r[2] & 15) * 0x400u, pats = (r[4] & 7) * 0x800u, cols = r[3] * 0x40u;
    bool     text = (r[1] & 0x10) != 0, multi = (r[1] & 0x08) != 0, two = (r[0] & 0x02) != 0;

    memset(dot, back, sizeof(dot));
    if ((r[1] & 0x40) && text)
    {
        for (int x = 0; x < 240; x++)
        {
            uint8_t b = v[(pats + v[(names + (unsigned)((y >> 3) * 40 + x / 6)) & 0x3FFF] * 8u + (y & 7)) & 0x3FFF];
            dot[8 + x] = (b >> (7 - x % 6)) & 1 ? r[7] >> 4 : 0;
        }
    }
    else if (r[1] & 0x40)
    {
        for (int cx = 0; cx < 32; cx++)
        {
            unsigned n = v[(names + (unsigned)((y >> 3) * 32 + cx)) & 0x3FFF], b, c;
            if (multi)
            {
                c = v[(pats + n * 8 + ((y >> 2) & 7)) & 0x3FFF];
                b = 0xF0;
            }
            else if (two)
            {
                unsigned i = ((unsigned)(y >> 6) * 256 + n) * 8 + (y & 7);
                b = v[((r[4] & 4) * 0x800u + (i & (((r[4] & 3u) << 11) | 0x7FF))) & 0x3FFF];
                c = v[((r[3] & 0x80) * 0x40u + (i & (((r[3] & 0x7Fu) << 6) | 0x3F))) & 0x3FFF];
            }
            else
            {
                b = v[(pats + n * 8 + (y & 7)) & 0x3FFF];
                c = v[(cols + (n >> 3)) & 0x3FFF];
            }
            for (int k = 0; k < 8; k++)
                dot[cx * 8 + k] = (b >> (7 - k)) & 1 ? c >> 4 : c & 15;
        }
    }
    for (int x = 0; x < 256; x++)
        if (dot[x] == 0)                                // See through.
            dot[x] = back;
    if ((r[1] & 0x40) && !text)
    {
        const uint8_t *sat = &v[(r[5] & 0x7F) * 0x80u];
        uint8_t        done[256] = { 0 };
        int            size = r[1] & 2 ? 16 : 8, big = r[1] & 1, shown = 0;
        for (int i = 0; i < 32 && sat[i * 4] != 0xD0; i++)
        {
            const uint8_t *s = &sat[i * 4];
            int at = y - ((s[0] > 0xE0 ? s[0] - 256 : s[0]) + 1);
            if (at < 0 || at >= size << big)
                continue;
            if (++shown > 4)
                break;
            at >>= big;
            unsigned p = (r[6] & 7) * 0x800u + (size == 16 ? s[2] & 0xFC : s[2]) * 8u + (unsigned)at;
            unsigned b = (unsigned)(v[p & 0x3FFF] << 8) | (size == 16 ? v[(p + 16) & 0x3FFF] : 0);
            for (int k = 0; k < size << big; k++)
            {
                int x = s[1] - ((s[3] & 0x80) ? 32 : 0) + k;
                if (x < 0 || x > 255 || done[x] || !((b >> (15 - (k >> big))) & 1) || (s[3] & 15) == 0)
                    continue;
                done[x] = 1;
                dot[x]  = s[3] & 15;
            }
        }
    }
    for (int x = 0; x < 256; x++)
        rgb[x] = tmsColours[dot[x]];
}
static bool appShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = 192;
    s->line = appLine;
    return true;
}
#define NAPP_SHOT           appShot
#include "../napp_drv.inl"
