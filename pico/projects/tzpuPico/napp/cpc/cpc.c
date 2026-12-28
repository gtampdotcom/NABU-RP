// cpc.c - the Amstrad CPC 6128 for the NABU picoZ80 as a native program (.nap): its driver, NabuCpc.c, built with napp_fw.h
// as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens the disks (.dsk, zipped or not) in a folder named cpc
// (manifest.txt); started on its own it is the CPC with BASIC. Its ROMs are the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#ifndef CPC_LOG
#define CPC_LOG(...)    debugf(__VA_ARGS__)
#endif
#include "NabuCpc.c"

static char cpFile[MAX_IC_FILENAME_LEN + 1];

// The file whole, by pieces that are asked for again if the card does not give them. NULL, or what is wrong with it.
static const char *cpRead(const char *file, uint8_t *to, uint32_t room, int *got)
{
    static char say[40];
    uint32_t    size = 0, at = 0;
    bool        dir = false, is = false;
    for (int i = 0; i < 4 && !is; i++)
        is = napp->sdSize(file, &size, &dir);
    if (!is || dir)
        return "Not found on the card:";
    if (size == 0)
        return "It is empty on the card (0 bytes):";
    if (size > room)
        return "Too big:";
    for (int bad = 0; at < size && bad < 4;)
    {
        uint32_t n = size - at < 0x8000 ? size - at : 0x8000;
        int      r = napp->sdRead(file, at, to + at, n);
        if (r > 0)
            at += (uint32_t)r;
        if (r != (int)n)
        {
            bad++;
            CPC_LOG("CPC: %s: %d of %u bytes read at %u", file, r, (unsigned)n, (unsigned)at);
        }
    }
    *got = (int)size;
    if (at == size)
        return NULL;
    snprintf(say, sizeof(say), "Card error at %uK of %uK:", (unsigned)(at >> 10), (unsigned)(size >> 10));
    return say;
}

#define CP_ROOM(cpu)    ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * (uint32_t)MEMORY_PAGE_SIZE)

static const char *cpInsert(t_Z80CPU *cpu, const char *file)
{
    int         size = 0;
    const char *why;
    fdImg = NULL;
    if (file[0] != 0 && (why = cpRead(file, NMSX_CART(cpu), CP_ROOM(cpu), &size)) != NULL)
        return why;
    if ((why = cOpen(NMSX_CART(cpu), (uint32_t)size, CP_ROOM(cpu), file)) != NULL)
        return why;
    NabuCpc_DiskFile(file);
    return NULL;
}

// CP/M's own disk, for one that has its programs only: plugins/cpc/cpm.dsk (or .zip). The disk that was opened goes in after it.
static bool cpBoot(t_Z80CPU *cpu)
{
    static const char *const name[] = { "cpm.dsk", "cpm.zip" };
    char file[MAX_IC_FILENAME_LEN + 48];
    const char *dir = NabuMenu_StartDir();
    if (!cBooting)
        snprintf(cBootTo, sizeof(cBootTo), "%s", fdComs && cProg >= 0 && cProg < fdFiles ? fdFile[cProg].name : "");
    for (int i = 0; i < 2; i++)
    {
        uint32_t size = 0;
        int      got = 0;
        bool     isDir = false;
        snprintf(file, sizeof(file), "%s%splugins/cpc/%s", dir != NULL ? dir : "", dir != NULL && dir[0] != 0 ? "/" : "", name[i]);
        if (!napp->sdSize(file, &size, &isDir) || isDir)
            continue;
        fdImg = NULL;
        if (cpRead(file, NMSX_CART(cpu), CP_ROOM(cpu), &got) == NULL && cOpen(NMSX_CART(cpu), (uint32_t)got, CP_ROOM(cpu), file) == NULL && fdImg != NULL && fdCpm)
        {
            fdLock = cBooting = true;                   // Nothing is written to it.
            return true;
        }
    }
    return false;
}

static void cBootSwap(t_Z80CPU *cpu)
{
    fdLock = false;
    CPC_LOG("CPC: CP/M is there after %u frames; now %s", (unsigned)cFrames, cpFile);
    if (cpInsert(cpu, cpFile) == NULL)
        for (int i = 0; i < fdFiles; i++)
            if (strcmp(fdFile[i].name, cBootTo) == 0)
                cProg = i;
    cBootType();
}

// The ROMs in the sockets: plugins/cpc/rom1.rom to rom6.rom, if there are any.
static void cpSockets(t_Z80CPU *cpu)
{
    char file[MAX_IC_FILENAME_LEN + 48];
    const char *dir = NabuMenu_StartDir();
    for (int i = 1; i < 7; i++)
    {
        uint32_t size = 0;
        int      got = 0;
        bool     isDir = false;
        uint8_t *to, *from = NMSX_CART(cpu);
        cRomX[i] = NULL;
        snprintf(file, sizeof(file), "%s%splugins/cpc/rom%d.rom", dir != NULL ? dir : "", dir != NULL && dir[0] != 0 ? "/" : "", i);
        if (!napp->sdSize(file, &size, &isDir) || isDir || size < 0x400 || size > 0x4080 || cpRead(file, from, 0x8000, &got) != NULL)
            continue;
        if ((got & 0x7FF) == 128)
        {
            from += 128;
            got  -= 128;
        }
        if (got > 0x4000 || (to = napp_alloc(0x4000)) == NULL)
            continue;
        memset(to, 0xFF, 0x4000);
        memcpy(to, from, (size_t)got);
        cRomX[i] = to;
        CPC_LOG("CPC ROM %d: %s", i, file);
    }
}

static const char *cpPlug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *rom = napp_alloc(CPC_ROMS);
    cRam2  = napp_alloc(0x10000);
    fdFile = napp_alloc(FD_FILES * sizeof(t_FdFile));
    asPage = napp_alloc(AS_PAGE);
    ciOf   = napp_alloc(0x1000);
    cRomOwn = napp_alloc(0x4000);
    if (rom == NULL || asPage == NULL || ciOf == NULL || cRam2 == NULL || fdFile == NULL || CP_ROOM(cpu) < 0x200000)
        return "Not enough memory for";
    snprintf(cpFile, sizeof(cpFile), "%s", file);
    fdQuick = napp_cfg_get("quick", 1) != 0;            // The one setting that is kept, in the plugin's .cfg.
    memset(ciOf, 0, 0x1000);
    const char *noRom = NabuCpc_Roms(rom, NMSX_CART(cpu), NabuMenu_StartDir()), *why;
    cRoms = rom;
    cBooting = fdLock = false;
    cpSockets(cpu);
    if ((why = cpInsert(cpu, cpFile)) != NULL)
        return why;
    if (noRom != NULL && asCart == NULL)                // (A cartridge has all of its own.)
        return noRom;
    cPlus = fdImg != NULL && asWanted(fdImg, fdSize);   // (The menu has the other one.)
    if (cPlus)
        CPC_LOG("CPC disk: for a 6128 Plus");
    if (fdComs && !cpBoot(cpu))
        return "CP/M programs need plugins/cpc/cpm.dsk:";
    NabuCpc_Start(cpu);
    return NULL;
}

// ---------------------------------------------------------------------------
// Another disk of the same game: the file beside it with another number after "(Disk "
// ---------------------------------------------------------------------------
static const char *cpSwapWhy;

static char *cpNumber(char *name)                       // Where its number (or side's letter) is, NULL without one.
{
    static const char *const at[] = { "(Disk ", "(Disc ", "(disk ", "(Side ", "Disk ", "Side " };
    for (int i = 0; i < 6; i++)
    {
        char *p = strstr(name, at[i]);
        if (p != NULL && p[strlen(at[i])] != 0)
            return p + strlen(at[i]);
    }
    return NULL;
}

// The next one of them (d < 0: the one before), round: cpFile becomes it.
static bool cpBeside(int d)
{
    static t_NappDirEnt ent[12];
    char     dir[MAX_IC_FILENAME_LEN + 1], first[NAPP_ENT_NAME] = "", best[NAPP_ENT_NAME] = "";
    char    *base = (char *)cName(cpFile), *num = cpNumber(base);
    uint32_t size = 0, t0 = napp->millis();
    bool     isDir = false;
    if (num == NULL)
        return false;
    char was = *num, low = was >= 'a' ? 'a' : was >= 'A' ? 'A' : '1';
    int  far = 99, n, same = (int)(num - base);
#define CP_FAR(c)   ((((c) - was) * (d < 0 ? -1 : 1) + 10) % 10)
    for (int i = 1; i < 8; i++)                         // The very same name, but for it.
    {
        char c = (char)(low + ((was - low) + (d < 0 ? 8 - i : i)) % 8);
        *num = c;
        if (napp->sdSize(cpFile, &size, &isDir) && !isDir)
            return true;
    }
    *num = was;
    snprintf(dir, sizeof(dir), "%.*s", (int)(base - cpFile) - (base > cpFile), cpFile);
    for (uint32_t at = 0; (n = napp->sdList(dir, at, ent, 12)) > 0 && napp->millis() - t0 < 30000; at += (uint32_t)n)
    {
        if (at == 0)
            strcpy(first, ent[0].name);
        else if (strcmp(first, ent[0].name) == 0)       // A card without paging: the first ones again.
            break;
        for (int i = 0; i < n; i++)
        {
            const char *e = ent[i].name;
            if (!ent[i].isDir && strncmp(e, base, (size_t)same) == 0 && e[same] != was && e[same] >= low && e[same] < low + 8
                && (cEnds(e, (int)strlen(e), ".zip") || cEnds(e, (int)strlen(e), ".dsk"))
                && (int)(base - cpFile) + (int)strlen(e) < (int)sizeof(cpFile) && CP_FAR(e[same]) < far)
            {
                far = CP_FAR(e[same]);
                strcpy(best, e);
            }
        }
    }
    if (far == 99)
        return false;
    strcpy(base, best);
    return true;
}

static const char *cpDisk(void)
{
    static char is[24];
    char *num = cpNumber((char *)cName(cpFile));
    if (cpSwapWhy != NULL)
        return cpSwapWhy;
    if (cpFile[0] == 0)
        return "No disk";
    if (cRomRuns)
        return "A ROM";
    if (asCart != NULL)
        return "A cartridge";
    if (num == NULL)
        return "Its only one";
    snprintf(is, sizeof(is), "%s %c", num[-2] == 'e' ? "Side" : "Disk", *num);
    return is;
}
static void cpDiskDo(int d)
{
    if (cpNumber((char *)cName(cpFile)) == NULL || asCart != NULL || cRomRuns)
        return;
    fdSave(true);
    cBooting = fdLock = false;
    cpSwapWhy = !cpBeside(d) ? "No other found" : cpInsert(&nfwCpu, cpFile) != NULL ? "Can't be read" : NULL;
}

static const struct { const char *name; uint8_t key; } cpKeys[] = {
    { "RETURN", KC_RETURN }, { "SPACE", KC(5, 7) }, { "1", KC(8, 0) }, { "2", KC(8, 1) }, { "3", KC(7, 1) }, { "4", KC(7, 0) }, { "5", KC(6, 1) }, { "0", KC(4, 0) },
    { "S", KC(7, 4) }, { "J", KC(5, 5) }, { "K", KC(4, 5) }, { "Y", KC(5, 3) }, { "O", KC(4, 2) }, { "N", KC(5, 6) }, { "R", KC(6, 2) }, { "P", KC(3, 3) },
    { "ESC", KC_ESC }, { "COPY", KC_COPY }, { "F1", KC(1, 5) }, { "F2", KC(1, 6) }, { "Up", KC_UP }, { "Down", KC_DOWN }, { "Left", KC_LEFT }, { "Right", KC_RIGHT }
};
#define CP_KEYS     (int)(sizeof(cpKeys) / sizeof(cpKeys[0]))
static int cpKey;
static int cpStep(int at, int by, int to)               // 0 to to, round.
{
    at += by < 0 ? -1 : 1;
    return at < 0 ? to : at > to ? 0 : at;
}
static const char *cpKeyIs(void)    { return cpKeys[cpKey].name; }
static char cpPressSays[20] = "Press RETURN now";      // The menu's line itself: it does it, there is nothing to change.
static void cpKeyDo(int d)
{
    cpKey = cpStep(cpKey, d, CP_KEYS - 1);
    snprintf(cpPressSays, sizeof(cpPressSays), "Press %s now", cpKeys[cpKey].name);
}
static void cpPressDo(int d)        { (void)d; cTap(cpKeys[cpKey].key, K_NONE); CPC_LOG("CPC menu: %s", cpPressSays); napp_help_close(); }
static const char *cpWide(void)     { static const char *const is[] = { "All of it", "Sharp, middle", "Sharp, left", "Sharp, right" }; return is[cView]; }
static void cpWideDo(int d)         { cView = (uint8_t)cpStep(cView, d, 3); }
static const char *cpCols(void)     { static const char *const is[] = { "Where it writes", "Left", "Middle", "Right", "All, small", "All of it" }; return is[cCols]; }
static void cpColsDo(int d)         { cColsBy(d); }
static const char *cpMon(void)      { return cGreen ? "Green" : "Colour"; }
static void cpMonDo(int d)          { (void)d; cGreen = !cGreen; cPaint(); }
static const char *cpJoy(void)      { static const char *const is[] = { "The joystick", "Cursor keys, SPACE", "Q A O P, SPACE" }; return is[cJoyAs]; }
static void cpJoyDo(int d)          { cJoyAs = (uint8_t)cpStep(cJoyAs, d, 2); }
static const char *cpFast(void)     { return !fdQuick ? "As it was" : fdOdd && fdImg != NULL ? "Quick, not this" : "Quick"; }
static void cpFastDo(int d)         { (void)d; fdQuick = !fdQuick; napp_cfg_set("quick", fdQuick); }
static const char *cpSide(void)     { return fdImg == NULL ? "No disk" : fdSides < 2 ? "It has one" : fdFlip ? "B" : "A"; }
static void cpSideDo(int d)
{
    (void)d;
    if (fdImg != NULL && fdSides == 2 && !cBooting)
    {
        fdFlip    ^= 1;
        fdTr.track = -1;
        fdCatalogue(cName(cpFile));
        cProg = fdFiles > 0 ? 0 : fdCpm ? -2 : -1;
    }
}
static void cpResetDo(int d)
{
    (void)d;
    fdSave(true);
    if (cBooting || fdComs)
        cpBoot(&nfwCpu);
    cpcPower();
    CPC_LOG("CPC menu: reset");
    napp_help_close();
}
static const char *cpMach(void)     { return asCart != NULL ? "A cartridge's" : cPlus ? "CPC 6128 Plus" : "CPC 6128"; }
static void cpMachDo(int d)                             // It starts again, as that one; the menu stays.
{
    if (asCart != NULL)
        return;
    (void)d;
    cPlus = !cPlus;
    fdSave(true);
    if (cBooting || fdComs)
        cpBoot(&nfwCpu);
    cpcPower();
    CPC_LOG("CPC menu: the machine is a %s", cpMach());
}
static const char *cpProg(void)     { return cBooting ? "CP/M starts" : cRomRuns ? (cProg >= 0 && cProg < fdFiles ? fdFile[cProg].name : "None, BASIC") : fdImg == NULL ? "No disk" : fdComs && cProg < 0 ? "CP/M, DIR" : cProg >= 0 && cProg < fdFiles ? fdFile[cProg].name : cProg == -2 ? "|CPM" : "None, BASIC"; }
static void cpProgDo(int d)
{
    if (cBooting)
        ;
    else if (fdComs || cRomRuns)                        // (No |CPM.)
        cProg = cpStep(cProg + 1, d, fdFiles) - 1;
    else if (fdImg != NULL)
        cProg = cpStep(cProg + 2, d, fdFiles + 1) - 2;
}

// The menu's screenshot: 80 columns are 480 dots.
static bool nfwPicShot(t_NappShot *s);
static void cpWideLine(int y, uint16_t *rgb)
{
    for (int x = 0; x < 480; x++)
    {
        int c = picBuf[y][x >> 1] >> (x & 1 ? 0 : 4) & 15;
        rgb[x] = c < mSlots ? picRgb[mSlotInk[c]] : 0;
    }
}
static bool cpShot(t_NappShot *s)
{
    if (!cBufWide)
        return nfwPicShot(s);
    s->w    = 480;
    s->h    = PIC_LINES;
    s->line = cpWideLine;
    return true;
}
#define NAPP_SHOT           cpShot

static const char *cpHelp[] = {
    " YES: RETURN   NO: ESC   PAUSE: COPY",
    " >>> F1  <<< F2   SYM 0-9: F0 to F9",
    " SYM E ENTER   SYM C CLR   SYM T TAB",
    " SYM L: CAPS LOCK   SYM P: |",
    NULL
};
static const t_NappSetting cpSet[] = {
    { "Disk in the drive", cpDisk, cpDiskDo },
    { "Its side", cpSide, cpSideDo },
    { "Its program", cpProg, cpProgDo },
    { "Reset and start it", NULL, cpResetDo },
    { "Machine (restarts)", cpMach, cpMachDo },
    { "Joystick 1 is", cpJoy, cpJoyDo },
    { "Wide pictures", cpWide, cpWideDo },
    { "80 columns", cpCols, cpColsDo },
    { "Monitor", cpMon, cpMonDo },
    { "Disk speed", cpFast, cpFastDo },
    { "Key to press", cpKeyIs, cpKeyDo },
    { cpPressSays, NULL, cpPressDo },
};
static void cpPause(bool on)
{
    cQuiet(on);
    cpSwapWhy = NULL;
}
#define NAPD_HELP           ((const char *const *)cpHelp)
#define NAPD_SET            cpSet
#define NAPD_NSET           12
#define NAPD_REDRAW         cRedraw
#define NAPD_PAUSE(c, on)   cpPause(on)
#define NAPD_TITLE          "Amstrad CPC"
#define NAPD_HINT           "a disk in a folder named cpc"
#define NAPD_NOFILE                                     // On its own: BASIC.
#define NAPD_KEEP           0x40000
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    cpPlug(c, f)
#define NAPD_LINE           NabuCpc_Line
#define NAPD_RUN            NabuCpc_Run
#include "../napp_drv.inl"
