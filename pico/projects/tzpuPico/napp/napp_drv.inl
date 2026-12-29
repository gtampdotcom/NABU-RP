// napp_drv.inl - the main program of a firmware driver's plugin that reads its own files (napp/<x>/<x>.c): the
// driver, included before this with napp_fw.h, does the rest. The CPU's RAM (nfwPsram.RAM) is as many 64K banks as
// there are: bank 0 NabuPic.inl's work, the save's name at BA00 (napcBios) and the VRAM's copy at C000; from bank 1
// the banks the firmware's driver has from NABU_MSX_CART_BANK on (napp_fw.h: MEMORY_PAGE_BANKS is how many there
// are). Then the driver's Run (its own pacing) until TV/NABU, which idle() takes back to the menu, or the driver's
// NabuMenu_Return. On the PC a scan line (Line) for each idle().
//
// Before including it:
//   NAPD_TITLE       "AGI": its name on the screens here and in the log ("NabuConsole: AGI, ... (plugin)").
//   NAPD_HINT        what to choose, when started without a file.
//   NAPD_START(c, f) start it for the file f: NULL, or why it cannot.
//   NAPD_LINE(c), NAPD_RUN(c): the driver's.
//   NAPD_KEEP        optional: bytes of PSRAM left for napp_alloc() after the banks (default 64K).
//   NAPD_NOFILE      optional: it starts without a file too (NAPD_START gets "").
//   NAPD_F18A        optional: it needs an F18A or PICO9918.
//   NAPD_BEFORE      optional: a statement before NAPD_START (the keys' mode: napp_fw.h nfwKeyMode).
//   NAPD_WHY()       optional: why the driver has stopped by itself, or NULL: it is said, then back to the menu.
//   NAPD_REDRAW(c)   optional: its menu on TV/NABU (napp_help: NAPD_HELP, the controls' lines; NAPD_SET, NAPD_NSET,
//                    its settings), then this puts its screen back (the VRAM cleared first). Quit there ends it.
//   NAPD_NET(c)      optional: the network's work, now and then (napp_lobby.inl); true: it has started another program.
//   NAPD_PAUSE(c, on) optional: before the menu (true) and after it (false), as a video's pause.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

static int napdSay(const char *line1, const char *line2)
{
    char line[200];
    snprintf(line, sizeof(line), "NabuConsole: %s plugin: %s %s", NAPD_TITLE, line1, line2);
    napp->log(line);
    napp_say(NAPD_TITLE, line1, line2);
    return 0;
}

#ifdef NAPD_REDRAW
#include "napp_shot.inl"
#endif

#ifdef LB_PLATFORM                                      // The entry is in SRAM: what it does need not be.
static int __attribute__((noinline)) napMain(const t_NappApi *api);
NAPP_MAIN
{
    return napMain(api);
}
static int napMain(const t_NappApi *api)
#else
NAPP_MAIN
#endif
{
    napp_init(api);
    const char *file = napp->size >= offsetof(t_NappApi, file) + sizeof(napp->file) && napp->file != NULL ? napp->file : "";
#ifndef NAPD_NOFILE
    if (file[0] == 0)
        return napdSay("Choose one in the menu:", NAPD_HINT);
#endif
#ifdef NAPD_F18A
    if (napp->vdp == NAPP_VDP_TMS)
        return napdSay("Needs an F18A or PICO9918", "");
#endif
#ifndef NAPD_KEEP
#define NAPD_KEEP 65536
#endif
    size_t left = napp_left();
    nfwBanks = left > NAPD_KEEP + 2 * 65536u ? (uint32_t)((left - NAPD_KEEP) / 65536u) : 0;
    if (nfwBanks > 93)
        nfwBanks = 93;
    nfwPsram.RAM = nfwBanks >= 2 ? napp_alloc(nfwBanks * 65536u) : NULL;
    if (nfwPsram.RAM == NULL || !nfwInit(nfwPsram.RAM + 0xC000))
        return napdSay("Not enough memory", "");
    napcBios = nfwPsram.RAM + 0xBA00;
    napcCart = nfwPsram.RAM + NABU_MSX_CART_BANK * MEMORY_PAGE_SIZE;
    if (napp->vdp != NAPP_VDP_TMS)                      // NabuPic.inl takes the VRAM to be clear.
        nfwClearVram();
#ifdef NAPD_BEFORE
    NAPD_BEFORE;
#endif
    const char *why = NAPD_START(&nfwCpu, file);
    if (why != NULL)
        return napdSay(why, file);
    {                                                   // The firmware's line, as its driver started.
        uint32_t size = 0;
        bool     isDir = false;
        char     line[120];
        if (file[0] != 0)
            napp->sdSize(file, &size, &isDir);
        snprintf(line, sizeof(line), "NabuConsole: %s, cartridge %luK (plugin)", NAPD_TITLE, (unsigned long)(size / 1024));
        napp->log(line);
    }
#ifdef NAPD_REDRAW
    napp_shot(nfwShot);
#endif
    for (;;)                                            // TV/NABU: its menu (NAPD_REDRAW), else it ends in idle(); or the driver.
    {
#ifdef NABU_HOST
        NAPD_LINE(&nfwCpu);
#else
        for (int i = 0; i < 16 && !nfwLeaving; i++)
            NAPD_RUN(&nfwCpu);
#endif
        if (nfwLeaving)
            break;
        napp->idle();
#ifdef NAPD_NET
        NAPD_NET(&nfwCpu);
#endif
#ifdef NAPD_WHY
        why = NAPD_WHY();
        if (why != NULL)
        {                                               // Over two lines, between words.
            char one[40];
            int  n = (int)strlen(why);
            if (n > 38)
                for (n = 38; n > 1 && why[n] != ' '; n--)
                    ;
            snprintf(one, sizeof(one), "%.*s", n, why);
            return napdSay(one, why[n] == ' ' ? why + n + 1 : why + n);
        }
#endif
#ifdef NAPD_REDRAW
#ifdef LB_PLATFORM
        if (napp_help_asked() || lbExit())
#else
        if (napp_help_asked())
#endif
        {
#ifdef NABU_HOST
            nfwShotWait(NAPD_LINE);
#else
            nfwShotWait(NAPD_RUN);
#endif
            if (nfwLeaving)
                break;
#ifdef NAPD_PAUSE
            NAPD_PAUSE(&nfwCpu, true);
#endif
            if (napp_help(NAPD_TITLE, NAPD_HELP, NAPD_SET, NAPD_NSET) == NAPP_HELP_QUIT)
                break;
#ifdef NAPD_NET
            if (!NAPD_NET(&nfwCpu))
#endif
            {
                nfwClearVram();
                NAPD_REDRAW(&nfwCpu);
            }
#ifdef NAPD_PAUSE
            NAPD_PAUSE(&nfwCpu, false);
#endif
        }
#endif
    }
    return 0;
}
