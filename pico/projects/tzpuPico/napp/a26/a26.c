// a26.c - the Atari 2600 for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuA26.c,
// built with napp_fw.h as the firmware. In the menu's plugins/ folder it opens the cartridges manifest.txt names
// (.a26 anywhere; .bin .rom .a26 in a folder atari2600, 2600, vcs and the like). Zipped cartridges are still the
// firmware's. Everything else (the controls, the screens, the bank switching) is as NabuA26.c says.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

// The cartridge (A26_CART_MAX), its two frames (A26_FRAMES), the TMS9918A's patterns and colours: NabuA26.c keeps
// them after the cartridge, at NMSX_CART in the firmware.
#define A26P_CART_BYTES     (0x80000 + 2 * 320 * 160 + 4 * 6144 + 4096)
static uint8_t *a26pCart;
#undef  NMSX_CART                               // napp_fw.h's default.
#define NMSX_CART(cpu)      a26pCart


// FujiNet: its cartridge's mailbox, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n);
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".a26") == 0 || strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".rom") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Atari 2600: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "atari2600"
#define LB_MAX              0x80000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0A
#define FN_JCRLF
#include "../napp_lobby.inl"
#define A26_FUJI                                        // a26fuji.inl, in the driver.

// Names of its own: the PC build has the firmware's too.
#define NabuA26_Why         a26pWhy
#define NabuA26_Supported   a26pSupported
#define NabuA26_Start       a26pStart
#define NabuA26_Stop        a26pStop
#define NabuA26_Line        a26pLine
#define NabuA26_Run         a26pRun
#define NabuHost_A26Frame   a26pHostFrame
#ifdef NABU_HOST
static void a26pHostFrame(void);                        // mame/picoz80nap_a26.c, after this.
#endif
#include "NabuA26.c"
static const char *appCheck(const uint8_t *d, uint32_t n)   { return a26pWhy(d, n); }

// TV/NABU: the console's switches, the joysticks, and the controls; Quit there ends it.
static const char *a26pLeft(void)   { return (swchb & 0x40) ? "A (hard)" : "B (easy)"; }
static const char *a26pRight(void)  { return (swchb & 0x80) ? "A (hard)" : "B (easy)"; }
static const char *a26pTv(void)     { return (swchb & 0x08) ? "Colour" : "Black and white"; }
static const char *a26pSwap(void)   { return nfwSwap ? "Swapped" : "As plugged in"; }
static void a26pLeftDo(int d)       { (void)d; swchb ^= 0x40; }
static void a26pRightDo(int d)      { (void)d; swchb ^= 0x80; }
static void a26pTvDo(int d)         { (void)d; swchb ^= 0x08; }
static void a26pSwapDo(int d)       { (void)d; nfwSwap ^= 1; }
static const char *a26pMon(void)    { return a26Green ? "Green screen" : "Colour"; }
static void a26pMonDo(int d)        { (void)d; a26Green = !a26Green; napp_cfg_set("green", a26Green); }   // Kept.
static const t_NappSetting a26pSet[] = {
    { "Left difficulty", a26pLeft, a26pLeftDo },
    { "Right difficulty", a26pRight, a26pRightDo },
    { "TV type", a26pTv, a26pTvDo },
    { "Joysticks", a26pSwap, a26pSwapDo },
    { "Monitor (saved)", a26pMon, a26pMonDo },
    LB_SETTING,
};
static const char *const a26pHelp[] = {
    " Joystick 1: the left player, or the",
    "   arrow keys. Fire: either button, or",
    "   the space bar.",
    " Joystick 2: the right player.",
    " RETURN or PAUSE: Game Reset",
    " TAB or ESC: Game Select",
    " 1, 2: difficulty   3: colour or grey",
    " SYM: swap the joysticks",
    " Paddle games: left and right turn the",
    "   knob, fire is its button.",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};

static uint8_t *a26pWork;
static void a26pNet(void)                               // The network's: a command's next step, a cartridge to start.
{
    mbPoll();
    if (!lbGo)
        return;
    memcpy(a26pCart, lbData, lbSize);
    uint32_t n = lbSize;
    lbTake(true);
    if (!tms)
        nfwClearVram();
    a26pStart(&nfwCpu, a26pCart, n, a26pWork);
}

static bool nfwPicShot(t_NappShot *s);
static bool nfwG2Shot(t_NappShot *s, const uint8_t *pat, const uint8_t *col);
static bool a26pShot(t_NappShot *s)
{
    if (!tms)
        return nfwPicShot(s);
    return nfwG2Shot(s, tmsWant, tmsWant + TMS_BYTES);      // A TMS9918A's is not in picBuf.
}
#define NAPP_SHOT           a26pShot
#include "../napp_shot.inl"

static int a26pSay(const char *line1, const char *line2)
{
    napp_say("Atari 2600", line1, line2);
    return 0;
}

NAPP_MAIN
{
    napp_init(api);
    const char *file = napp->size >= offsetof(t_NappApi, file) + sizeof(napp->file) && napp->file != NULL ? napp->file : "";
    if (file[0] == 0)
        return a26pSay("Choose a cartridge in the menu:", ".a26, or .bin in atari2600/.");

    uint32_t size = 0;
    bool     isDir = false;
    a26pCart     = napp_alloc(A26P_CART_BYTES);
    nfwPsram.RAM = napp_alloc(64 * 1024);               // NabuPic.inl's work.
    uint8_t *work = napp_alloc(64 * 1024);              // The cartridge's RAM.
    if (a26pCart == NULL || nfwPsram.RAM == NULL || work == NULL || !nfwInit(NULL))
        return a26pSay("Not enough memory", "");
    if (!napp->sdSize(file, &size, &isDir) || isDir)
        return a26pSay("Cannot find it", file);
    if (size > 0x80000)
        return a26pSay("File too big (512K limit)", file);
    if (napp->sdRead(file, 0, a26pCart, size) != (int)size)
        return a26pSay("Cannot read it", file);
    const char *why = a26pWhy(a26pCart, size);
    if (why != NULL)
        return a26pSay(why, file);

    if (napp->vdp != NAPP_VDP_TMS)                      // NabuPic.inl takes the VRAM to be clear (NabuA26.c's TMS9918A
        nfwClearVram();                                 // start clears it itself).
    a26pWork = work;
    a26Green = napp_cfg_get("green", 0) != 0;           // plugins/a26.cfg
    a26pStart(&nfwCpu, a26pCart, size, work);
    napp_shot(nfwShot);
    for (;;)                                            // TV/NABU is its menu (napp_help_asked).
    {
#ifdef NABU_HOST
        a26pLine(&nfwCpu);                              // On the PC idle() is a line.
#else
        for (int i = 0; i < 16; i++)
            a26pRun(&nfwCpu);
#endif
        napp->idle();
        a26pNet();
        if (napp_help_asked() || lbExit())
        {
#ifdef NABU_HOST
            nfwShotWait(a26pLine);
#else
            nfwShotWait(a26pRun);
#endif
            if (napp_help("Atari 2600", a26pHelp, a26pSet, 6) == NAPP_HELP_QUIT)
                return 0;
            a26pNet();
            a26Redraw(&nfwCpu);
        }
    }
    return 0;
}
