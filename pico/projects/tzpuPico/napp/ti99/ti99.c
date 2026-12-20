// ti99.c - the TI-99/4A for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuTi.c, built
// with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes to be
// a TI cartridge (manifest.txt: kind=ti99). The console's ROMs are the user's, found as the firmware finds them.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#include "NabuTi.c"

static const char *tiPlug(t_Z80CPU *cpu, const char *file)
{
    if (nfwBanks * MEMORY_PAGE_SIZE < (uint32_t)(TI_LZW(cpu) - nfwPsram.RAM) + 0x40000u)
        return "Not enough memory for";
    const char *why = NabuTi_Load(cpu, file, NabuMenu_StartDir());
    if (why != NULL)
        return why;
    NabuTi_Start(cpu);
    return NULL;
}

static const char *tipHelp[] = {
    " The NABU's keys are the TI's",
    " Arrows: FCTN E S D X",
    " >>> <<<: FCTN 8 9 (REDO BACK)",
    " NO YES: FCTN 4 6 (CLEAR PROC'D)",
    " ESC: BACK   TAB: AID",
    " PAUSE: QUIT (FCTN =)",
    " Joysticks 1 and 2: the TI's",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting tipSet[] = {
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPD_HELP           ((const char *const *)tipHelp)
#define NAPD_SET            tipSet
#define NAPD_NSET           1
#define NAPD_REDRAW         tiRedraw
#define NAPD_TITLE          "TI-99/4A"
#define NAPD_HINT           ".ctg; in ti-99, .zip .bin .c .d .g"
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    tiPlug(c, f)
#define NAPD_LINE           NabuTi_Line
#define NAPD_RUN            NabuTi_Run
// The TMS9918A's line as its VRAM and registers are now: its four modes, its sprites (four a line).
static void __attribute__((optimize("Os"))) tipLine(int y, uint16_t *rgb)
{
    const uint8_t *r = tiVReg, *v = tiVram;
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
static bool tipShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = 192;
    s->line = tipLine;
    return true;
}
#define NAPP_SHOT           tipShot
#include "../napp_drv.inl"
