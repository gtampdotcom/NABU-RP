// atari8.c - the Atari 800XL for the NABU picoZ80 as a native program (.nap): its driver, NabuA8.c, built with
// napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens Atari disks, programs and
// cartridges (manifest.txt); started on its own it is the 800XL with BASIC. Its ROMs are the user's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#define NAPD_TITLE          "Atari 800XL"
#define A8_FUJI                                         // A FujiNet's devices: napp_fuji.inl, below.
#include "NabuA8.c"
#define NN_TLS
#define NN_ROOTS            "fujiroots.h"
#define NN_ESC              a8pEsc
#include "../napp_net.inl"
static bool a8pEsc(void)                                // The network's calls: the keys are the game's.
{
    napp->idle();
    return false;
}

// Disks from FujiNet's servers.
static bool a8Net(const char *name)
{
    return a8Ext(name, ".atr") || a8Ext(name, ".xex") || a8Ext(name, ".com") || a8Ext(name, ".xfd") || a8Ext(name, ".car");
}
#define TN_TITLE        "Atari 800XL: network disks"
#define TN_SERVERS      "fujinet.online/ATARI", "apps.irata.online/Atari_8-bit", "fujinet.diller.org", "fujinet.pl", "ec.tnfs.io/atari", NULL
#define TN_WANT(n)      a8Net(n)
#define TN_LOBBY        "Online games (FujiNet's lobby)"
#define TN_LOBBY_HOST   "fujinet.online"
#define TN_LOBBY_PATH   "/ATARI/_lobby.xex"
#include "../napp_tnfs.inl"
#define A8_TNFILE(cpu)  (NMSX_CART(cpu) + 0x100000)     // What is had, till the machine is given it.
#define A8_TNWORK(cpu)  (NMSX_CART(cpu) + 0x200000)
static uint8_t *a8pRoms;
static char     a8pName[TN_PATH];
static uint32_t a8pNew;                                 // Its size: to be started as the menu is left.

// The FujiNet: online games find their servers, and the lobby has a game's disk mounted and starts the machine again.
#define FN_EOL              0x9B
#define FN_MOUNT(s, p)      a8pMount(s, p)
#define FN_LOBBY_HOST       TN_LOBBY_HOST
#define FN_LOBBY_PATH       TN_LOBBY_PATH
static bool a8pMount(const char *server, const char *path);
#include "../napp_fuji.inl"
#define A8_FNWORK(cpu)      (NMSX_CART(cpu) + 0x240000)
static bool a8pMounted, a8pGo;                          // Mounted (a8pNew bytes, 0: no disk); the machine starts from it.

static void a8pQuiet(uint32_t had, uint32_t size) { (void)had; (void)size; }
static bool a8pMount(const char *server, const char *path)
{
    uint32_t size = 0xFFFFFFFFu;
    char     whole[TN_PATH];
    a8pMounted = false;
    a8pNew     = 0;
    if (server != NULL)
    {
        snprintf(whole, sizeof(whole), "%s%s", path[0] == '/' ? "" : "/", path);
        const char *why = tnConnect(server);
        if (why == NULL)
            why = tnHave(whole, A8_TNFILE(&nfwCpu), 0x100000, &size, a8pQuiet);
        tnClose();
        const char *name = strrchr(whole, '/') + 1;
        if (why == NULL)
            why = a8Check(name, A8_TNFILE(&nfwCpu), size);
        if (why != NULL)
        {
            fnLog(why, path);
            return false;
        }
        napp_strlcpy(a8pName, name, sizeof(a8pName));
        a8pNew = size;
    }
    a8pMounted = true;
    return true;
}
static uint8_t *a8NetIn(uint32_t *max)
{
    *max = FN_IN;
    return fnInBuf;
}
static int a8NetStart(uint8_t dev, uint8_t cmd, uint8_t a1, uint8_t a2, uint32_t n)
{
    return fnInBuf != NULL ? fnStart(dev, cmd, a1, a2, n) : 138;
}
static int            a8NetPoll(void)           { return fnPoll(); }
static const uint8_t *a8NetAns(uint32_t *n)     { *n = fnAnsN; return fnAns; }
static bool           a8NetProceed(void)        { return fnInBuf != NULL && fnProceed(); }
static int            a8NetSerIn(void)          { return fnStreamIn(); }
static void           a8NetSerOut(uint8_t c)    { fnStreamOut(c); }
static int32_t        a8NetSerT(void)           { return fnStreamOn ? (fnStreamRate + 7) * 20 : 0; }
static void           a8NetReset(void)          { fnReset(); }
static bool           a8NetBoot(void)           { a8pGo = a8pMounted; return a8pGo; }

static const char *a8Plug(t_Z80CPU *cpu, const char *file)
{
    uint8_t *roms = a8pRoms = napp_alloc(A8_ROMS);
    if (roms == NULL)
        return "Not enough memory for";
    int size = 0;
    if (file[0] != 0)
    {
        size = nfwRead(file, NMSX_CART(cpu), 0x100000);
        if (size < 0)
            return "Cannot read it, or over 1M:";
    }
    const char *why = NabuA8_Roms(cpu, roms, file[0] != 0 ? file : NULL, NabuMenu_StartDir());
    if (why != NULL)
        return why;
    a8Xe = napp_alloc(0x10000);                         // The 130XE's other 64K, if there is room.
    if (!NabuA8_Start(cpu, roms, NMSX_CART(cpu), (uint32_t)size, file, &why))
        return why;
    if (nfwBanks * 65536u >= NABU_MSX_CART_BANK * MEMORY_PAGE_SIZE + 0x240000 + FN_WORK)
        fnInit(A8_FNWORK(cpu));
    return NULL;
}

static const char *a8pWide(void)    { return a8Narrow ? "The middle 256" : "Squeezed"; }
static void a8pWideDo(int d)        { (void)d; a8Narrow = !a8Narrow; }
static const char *a8pSwap(void)    { return a8Swap ? "Swapped" : "As plugged in"; }
static void a8pSwapDo(int d)        { (void)d; a8Swap = !a8Swap; }
static const char *a8pPress(void)   { return "Press"; }
static void a8pStartDo(int d)       { (void)d; a8Console(0); }
static void a8pSelectDo(int d)      { (void)d; a8Console(1); }
static void a8pOptionDo(int d)      { (void)d; a8Console(2); }
static void a8pResetDo(int d)       { (void)d; a8Power(false); }
static const char *a8pBasic(void)   { return !a8HasBasic ? "No BASIC ROM" : a8WantBasic ? "On" : "Off"; }
static void a8pBasicDo(int d)
{
    (void)d;
    if (!a8HasBasic)
        return;
    a8WantBasic = !a8WantBasic;
    a8Power(true);
}
static const char *a8pTnfs(void)    { return "Browse"; }
static void a8pTnfsDo(int d)
{
    uint32_t size = 0;
    (void)d;
    if (nfwBanks * 65536u < NABU_MSX_CART_BANK * MEMORY_PAGE_SIZE + 0x200000 + TN_WORK)
    {
        napp_say(NAPD_TITLE, "Not enough memory", "");
        return;
    }
    if (!tnBrowse(A8_TNWORK(&nfwCpu), A8_TNFILE(&nfwCpu), 0x100000, &size, a8pName, sizeof(a8pName)))
        return;
    const char *why = a8Check(a8pName, A8_TNFILE(&nfwCpu), size);
    if (why != NULL)
    {
        napp_say(NAPD_TITLE, why, a8pName);             // What runs goes on.
        return;
    }
    a8pNew = size;
    a8pMounted = false;
    napp_help_close();
}
static void a8pRedraw(t_Z80CPU *cpu)
{
    if ((a8pNew != 0 && !a8pMounted) || a8pGo)
    {
        const char *why = NULL;
        uint32_t    size = a8pNew;
        a8pNew = 0;
        a8pMounted = a8pGo = false;
        memcpy(NMSX_CART(cpu), A8_TNFILE(cpu), size);
        if (!NabuA8_Start(cpu, a8pRoms, NMSX_CART(cpu), size, a8pName, &why))
            NabuA8_Start(cpu, a8pRoms, NMSX_CART(cpu), 0, "", &why);
    }
    picRedraw(cpu);
}
static void a8pLine(t_Z80CPU *cpu)                      // A line of the machine, or its start from what was mounted.
{
    if ((picY & 63) == 0)
        fnStreamPump();
    if (a8pGo)
    {
        nfwClearVram();
        a8pRedraw(cpu);
    }
#ifdef NABU_HOST
    NabuA8_Line(cpu);
#else
    NabuA8_Run(cpu);
#endif
}
static const char *a8pHelp[] = {
    " The NABU's keys are the Atari's",
    " Arrows: CTRL - = + *   YES: RETURN",
    " NO: BREAK   >>> START   <<< SELECT",
    " PAUSE: OPTION",
    " Joystick: fire, the second button",
    "   START. SYM 0: swap the joysticks",
    " SYM 9: picture squeezed or cut",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting a8pSet[] = {
    { "START", a8pPress, a8pStartDo },
    { "SELECT", a8pPress, a8pSelectDo },
    { "OPTION", a8pPress, a8pOptionDo },
    { "RESET", a8pPress, a8pResetDo },
    { "Picture", a8pWide, a8pWideDo },
    { "Joysticks", a8pSwap, a8pSwapDo },
    { "BASIC (restarts)", a8pBasic, a8pBasicDo },
    { "Network", a8pTnfs, a8pTnfsDo },
};
#define NAPD_HELP           ((const char *const *)a8pHelp)
#define NAPD_SET            a8pSet
#define NAPD_NSET           8
#define NAPD_REDRAW         a8pRedraw
#define NAPD_HINT           ".atr .xex .car"
#define NAPD_NOFILE                                     // On its own: BASIC.
#define NAPD_KEEP           0x20000
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    a8Plug(c, f)
#define NAPD_LINE           a8pLine
#define NAPD_RUN            a8pLine
#include "../napp_drv.inl"
