// napp_cart.inl - the main program of a cartridge console's plugin (napp/<x>/<x>.c): the firmware's own driver,
// included before this with napp_fw.h, does the rest. The file the menu opened it for is read into PSRAM, checked,
// started; then the driver's Run (its own pacing) until TV/NABU, which idle() takes back to the menu. On the PC a
// scan line (Line) for each idle(). A zipped one the firmware unpacks (api->fileData), used where it is.
//
// Before including it:
//   NAPC_TITLE       "NES": its name on the screens here.
//   NAPC_HINT        what to choose, when started without a file.
//   NAPC_ROM_MAX     the largest file.
//   NAPC_AFTER       bytes after the cartridge the driver uses at NMSX_CART (0 if none).
//   NAPC_WORK        the driver's work (its Start's work).
//   NAPC_WHY(r, n)   NULL if it can run r (n bytes), else why not.
//   NAPC_START(c, r, n, w), NAPC_LINE(c), NAPC_RUN(c): the driver's.
//   NAPC_SAVE        optional: the save's ending (".sav"), its name at NMSX_BIOS as the menu puts it.
//   NAPC_BEFORE      optional: a statement before Start (the driver's own setup).
//   NAPC_RAM_BANKS   optional: 64K banks at the CPU's RAM (default 1: NabuPic.inl's work at bank 0).
//   NAPC_F18A        optional: it needs an F18A or PICO9918.
//   NAPC_ZIP(f, c, n) optional: a .zip it opens itself: *c and *n the cartridge it chose; NULL, or why not ("": ESC).
//   NAPC_REDRAW(c)   optional: its menu on TV/NABU (napp_help: NAPC_HELP, the controls' lines; NAPC_SET, NAPC_NSET,
//                    its settings), then this puts its screen back (the VRAM cleared first, any VDP). Quit there
//                    ends it.
//   LB_PLATFORM      optional: napp_lobby.inl is in it (and napp_fujimb.inl, if MB_SLICE): what it gives is started.
//   NAPC_WHY and NAPC_START may use work (NAPC_WORK bytes).
// The cartridge gets what it needs, not NAPC_ROM_MAX: the PSRAM a program has is about 5.5M (a 4M SNES game and
// the plugin's 290K fit, the program itself in SRAM).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#ifdef PIC_POOL
_Static_assert(PIC_MEMBERS * 8 + PIC_POOL * 4 + 960 * 4 * 3 <= 0xBA00, "NabuPic.inl's work reaches the save's name");
#endif

#ifdef NAPC_ZIP
static bool napcIsZip(const char *file)
{
    const char *dot = strrchr(file, '.');
    return dot != NULL && strcasecmp(dot, ".zip") == 0;
}
#endif

static int napcSay(const char *line1, const char *line2)
{
    char line[160];
    snprintf(line, sizeof(line), "NabuConsole: %s plugin: %s %s", NAPC_TITLE, line1, line2);
    napp->log(line);
    napp_say(NAPC_TITLE, line1, line2);
    return 0;
}

#ifdef NAPC_REDRAW
#include "napp_shot.inl"
#endif

#ifdef LB_PLATFORM
static void napcNet(uint8_t *work)                      // The network's: a command's next step, a cartridge to start.
{
#ifdef MB_SLICE
    mbPoll();
#endif
    if (!lbGo)
        return;
    lbTake(false);
    if (NAPC_WHY(lbData, lbSize) != NULL)
        return;
    nfwClearVram();
    NAPC_START(&nfwCpu, lbData, lbSize, work);
}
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
    if (file[0] == 0)
        return napcSay("Choose a cartridge in the menu:", NAPC_HINT);
#ifdef NAPC_F18A
    if (napp->vdp == NAPP_VDP_TMS)
        return napcSay("Needs an F18A or PICO9918", "");
#endif

#ifndef NAPC_RAM_BANKS
#define NAPC_RAM_BANKS 1
#endif
    uint32_t size  = 0;
    bool     isDir = false;
    if (!napp->sdSize(file, &size, &isDir) || isDir)
        return napcSay("Cannot find it", file);
#ifdef NAPC_ZIP
    if (size > NAPC_ROM_MAX && !napcIsZip(file))
#else
    if (size > NAPC_ROM_MAX)
#endif
        return napcSay("File too big", file);
    // Bank 0: NabuPic.inl's work (picStart: to B9A0), then the save's name at BA00 and the VRAM's copy at C000.
    nfwPsram.RAM = napp_alloc(NAPC_RAM_BANKS * 65536u);
    uint8_t *work = napp_alloc(NAPC_WORK);
    if (nfwPsram.RAM == NULL || work == NULL || !nfwInit(nfwPsram.RAM + 0xC000))
        return napcSay("Not enough memory", "");
    napcBios = nfwPsram.RAM + 0xBA00;
#ifdef NAPC_ZIP
    if (napcIsZip(file))                                // The driver's own unpacking: "" = nothing chosen.
    {
        const char *zw = NAPC_ZIP(file, &napcCart, &size);
        if (zw != NULL)
            return zw[0] != 0 ? napcSay(zw, file) : 0;
    }
    else
#endif
    if (NAPC_AFTER == 0 && NAPP_HAS(napp, fileData) && napp->fileSize == size)
        napcCart = napp->fileData;                      // A zip's, unpacked by the firmware: used where it is.
    else
    {
        napcCart = napp_alloc(size + NAPC_AFTER);
        if (napcCart == NULL)
            return napcSay("Too big for the plugin's memory", "");
        if (napp->sdRead(file, 0, napcCart, size) != (int)size)
            return napcSay("Cannot read it", file);
    }
    const char *why = NAPC_WHY(napcCart, size);
    if (why != NULL)
        return napcSay(why, file);
#ifdef NAPC_SAVE
    {                                                   // As the menu: the file's name, the save's ending.
        const char *slash = strrchr(file, '/'), *dot = strrchr(file, '.');
        int         len   = dot != NULL && (slash == NULL || dot > slash) ? (int)(dot - file) : (int)strlen(file);
        snprintf((char *)napcBios, 256, "%.*s%s", len, file, NAPC_SAVE);
    }
#endif
    {                                                   // The firmware's line, as its driver started.
        char line[80];
        snprintf(line, sizeof(line), "NabuConsole: %s, cartridge %luK (plugin)", NAPC_TITLE, (unsigned long)(size / 1024));
        napp->log(line);
    }
    if (napp->vdp != NAPP_VDP_TMS)                      // NabuPic.inl takes the VRAM to be clear.
        nfwClearVram();
#ifdef NAPC_BEFORE
    NAPC_BEFORE;
#endif
    NAPC_START(&nfwCpu, napcCart, size, work);
#ifdef NAPC_REDRAW
    napp_shot(nfwShot);
#endif
    for (;;)                                            // TV/NABU: its menu (NAPC_REDRAW), else it ends, in idle().
    {
#ifdef NABU_HOST
        NAPC_LINE(&nfwCpu);
#else
        for (int i = 0; i < 16 && !nfwLeaving; i++)
            NAPC_RUN(&nfwCpu);
#endif
        if (nfwLeaving)
            break;
        napp->idle();
#ifdef LB_PLATFORM
        napcNet(work);
#endif
#ifdef NAPC_REDRAW
#ifdef LB_PLATFORM
        if (napp_help_asked() || lbExit())
#else
        if (napp_help_asked())
#endif
        {
#ifdef NABU_HOST
            nfwShotWait(NAPC_LINE);
#else
            nfwShotWait(NAPC_RUN);
#endif
            if (nfwLeaving)
                break;
            if (napp_help(NAPC_TITLE, NAPC_HELP, NAPC_SET, NAPC_NSET) == NAPP_HELP_QUIT)
                break;
#ifdef LB_PLATFORM
            if (lbGo)
            {
                napcNet(work);
                continue;
            }
#endif
            nfwClearVram();
            NAPC_REDRAW(&nfwCpu);
        }
#endif
    }
    return 0;
}
