// trs80m2.c - the TRS-80 Model II for the NABU picoZ80 as a native program (.nap): its driver, NabuM2.c, built with napp_fw.h as the
// firmware, and napp_drv.inl. In the menu's plugins/ folder it opens .imd disks, .dsk and .img (256256 bytes) and .zip in a folder
// named trs80m2 or model2 (manifest.txt); started on its own: its menu, for the online games. Its ROMs are the user's: MAME's trs80m2.zip in
// plugins/trs80m2. A disk with a system starts as in the machine; one with only programs on it, as FujiNet's, by a small CP/M of
// our own (NabuM2Cpm.inl), and the game by itself.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"

#define M2_RAW              256256u                     // 77 tracks of 26 x 128.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n == M2_RAW || (n > 512 && memcmp(d, "IMD ", 4) == 0) ? NULL : "Not a Model II disk";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".imd") == 0;
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "TRS-80 Model II: network"
#define TN_SERVERS          "ec.tnfs.io", "apps.irata.online", "fujinet.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "model2"
#define LB_MAX              0x60000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0D
#define FN_RAWKEY           2
#include "../napp_lobby.inl"
#include "../napp_fujibs.inl"
#include "NabuM2.c"

static uint8_t  *appAt(int n)   { return NMSX_CART(&nfwCpu) + (uint32_t)n * D_ROOM; }
static uint32_t  appRoom(void)  { return (uint32_t)(MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE; }

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static uint8_t inFire, inSym, inWas, inWait, inSecond;
static bool    inDown;
static const struct { const char *name; uint8_t code; } inKeys[] = {
    { "ENTER", 13 }, { "Space", ' ' }, { "ESC", 27 }, { "BACK SPACE", 8 }, { "TAB", 9 }, { "BREAK", 3 }, { "HOLD", 0 }, { "F1", 1 }, { "F2", 2 },
    { "Y", 'Y' }, { "N", 'N' }, { "S", 'S' }, { "R", 'R' }, { "1", '1' }, { "2", '2' }, { "3", '3' }, { "4", '4' }, { "5", '5' }
};
#define IN_KEYS             (int)(sizeof(inKeys) / sizeof(inKeys[0]))

static void inKey(int b)
{
    if (b == 0xE8)
        inSym = 180;
    else if (b == 0xE9)                                 // PAUSE.
        kPut(27);
    else if (b == 0x84)                                 // A joystick's button 2.
        kPut(inKeys[inSecond].code);
    else if (b < 0x80)
    {
        bool sym = inSym > 0;
        inSym = 0;
        if (sym && b >= '1' && b <= '4')                // F1, F2, BREAK, HOLD.
            kPut((uint8_t)((b - '0') & 3));
        else
            kPut((uint8_t)b == 127 ? 8 : (uint8_t)b);
    }
}

static void appSave(void);
static void mControls(t_Z80CPU *cpu)
{
    if (dD.dirty > 0 && f.how == F_IDLE && --dD.dirty == 0)
        appSave();
    if (!boxControls(cpu, inKey))
        return;
    if (inSym > 0)
        inSym--;
    uint8_t p = boxPad[0], arrows = (uint8_t)((p & NFW_RIGHT ? 1 : 0) | (p & NFW_LEFT ? 2 : 0) | (p & NFW_UP ? 4 : 0) | (p & NFW_DOWN ? 8 : 0));
    bool    fire = (p & NFW_BTN_L) || (boxHeld & 0x80);
    if (fire && !inDown)
        kPut(inKeys[inFire].code);
    inDown = fire;
    if (arrows != 0 && (arrows != inWas || inWait == 0))
    {
        if (arrows & 12)                                // Its codes: 1Ch left, 1Dh right, 1Eh up, 1Fh down.
            kPut(arrows & 4 ? 0x1E : 0x1F);
        else
            kPut(arrows & 2 ? 0x1C : 0x1D);
        inWait = arrows != inWas ? 24 : 5;
    }
    else if (inWait > 0)
        inWait--;
    inWas = arrows;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static bool __attribute__((optimize("Os"))) appRoms(uint8_t *work)
{
    static const char *const boot[] = { "boot.rom", "u54.u11", NULL };
    static const char *const font[] = { "font.rom", "8043316.u9", NULL };
    return boxRom("trs80m2", boot, boot[1], 0x823924B1u, mRom, 0x800, work) && boxRom("trs80m2", font, font[1], 0x04425B03u, mFont, 0x800, work);
}

// A disk into its place: of an .imd each track's sectors one after the other, and where they are. False: it is no disk.
static bool __attribute__((optimize("Os"))) appLoad(const uint8_t *from, uint32_t size, const char *path)
{
    memset(dTrack, 0, sizeof(dTrack));
    memset(&dD, 0, sizeof(dD));
    dD.d = appAt(0);
    if (size == M2_RAW && memcmp(from, "IMD ", 4) != 0)
    {
        for (int t = 0; t < 77; t++)
        {
            t_Track *k = &dTrack[t * 2];
            k->n  = 26;
            k->at = (uint32_t)t * 26 * 128;
            for (int i = 0; i < 26; i++)
                k->s[i].c = (uint8_t)t, k->s[i].r = (uint8_t)(i + 1);
        }
        memcpy(dD.d, from, size);
        dD.used = size;
        dD.raw  = true;
    }
    else
    {
        uint32_t at = 0;
        while (at < size && from[at] != 0x1A)
            at++;
        at++;
        while (at + 5 < size)
        {
            const uint8_t *h = from + at, *r = h + 5;
            int            n = h[3], side = h[2] & 1, t = h[1] * 2 + side, bytes = 128 << (h[4] & 7);
            const uint8_t *c = h[2] & 0x80 ? r + n : NULL, *s = h[2] & 0x40 ? r + n * (c != NULL ? 2 : 1) : NULL;
            if (n > D_SECS || h[4] > 3 || t >= D_TRACKS || h[0] > 5 || dD.used + (uint32_t)(n * bytes) > D_ROOM)
                return false;
            t_Track *k = &dTrack[t];
            at     += 5u + (uint32_t)n * (1 + (c != NULL) + (s != NULL));
            k->at   = dD.used;
            k->n    = (uint8_t)n;
            k->mode = h[0];
            k->size = h[4];
            for (int i = 0; i < n; i++, dD.used += (uint32_t)bytes)
            {
                uint8_t *to = dD.d + dD.used, is = at < size ? from[at++] : 0;
                k->s[i].c = c != NULL ? c[i] : h[1];
                k->s[i].h = s != NULL ? s[i] : (uint8_t)side;
                k->s[i].r = r[i];
                k->s[i].f = is == 0 ? 4 : (uint8_t)(((is - 1) & 2 ? 1 : 0) | ((is - 1) & 4 ? 2 : 0));
                memset(to, is != 0 && !(is & 1) && at < size ? from[at] : 0xE5, (size_t)bytes);
                if (is & 1)
                {
                    if (at + (uint32_t)bytes > size)
                        return false;
                    memcpy(to, from + at, (size_t)bytes);
                    at += (uint32_t)bytes;
                }
                else if (is != 0)
                    at++;
            }
            if (side != 0 && n > 0)
                dD.two = true;
        }
    }
    if (dTrack[0].n == 0)
        return false;
    dD.in = true;
    napp_strlcpy(dD.path, path, sizeof(dD.path));
    return true;
}

static void __attribute__((optimize("Os"))) appSave(void)               // What was written, into its file: all of it.
{
    static const char head[] = "IMD 1.18: 01/01/2026 00:00:00\r\nNABU picoZ80\x1A";
    uint8_t *to = appAt(1);
    uint32_t at = 0;
    if (dD.path[0] == 0)
        return;
    if (dD.raw)
    {
        napp->sdWrite(dD.path, dD.d, M2_RAW);
        return;
    }
    memcpy(to, head, sizeof(head) - 1);
    at = sizeof(head) - 1;
    for (int t = 0; t < D_TRACKS; t++)
    {
        const t_Track *k = &dTrack[t];
        int            bytes = 128 << k->size;
        bool           c = false, h = false;
        if (k->n == 0)
            continue;
        for (int i = 0; i < k->n; i++)
            c = c || k->s[i].c != t / 2, h = h || k->s[i].h != (t & 1);
        to[at++] = k->mode, to[at++] = (uint8_t)(t / 2), to[at++] = (uint8_t)((t & 1) | (c ? 0x80 : 0) | (h ? 0x40 : 0));
        to[at++] = k->n, to[at++] = k->size;
        for (int i = 0; i < k->n; i++)
            to[at++] = k->s[i].r;
        for (int i = 0; c && i < k->n; i++)
            to[at++] = k->s[i].c;
        for (int i = 0; h && i < k->n; i++)
            to[at++] = k->s[i].h;
        for (int i = 0; i < k->n; i++)
        {
            const uint8_t *d = dD.d + k->at + (uint32_t)(i * bytes);
            uint8_t        fl = k->s[i].f, is = (uint8_t)(1 + (fl & 1 ? 2 : 0) + (fl & 2 ? 4 : 0));
            if (fl & 4)
            {
                to[at++] = 0;
                continue;
            }
            int same = 1;
            while (same < bytes && d[same] == d[0])
                same++;
            if (same == bytes)
                to[at++] = (uint8_t)(is + 1), to[at++] = d[0];
            else
            {
                to[at++] = is;
                memcpy(to + at, d, (size_t)bytes);
                at += (uint32_t)bytes;
            }
        }
    }
    bool ok = napp->sdWrite(dD.path, to, at);
    debugf("M2: the disk %s, %u bytes", ok ? "is kept" : "cannot be written", (unsigned)at);
}

static bool appBoots(void)                              // Is there a system in the first track, for the ROM?
{
    const uint8_t *d = dD.d + dTrack[0].at;
    int            same = 0;
    if (dTrack[0].mode >= 3 || dTrack[0].size != 0 || dTrack[0].n < 26)
        return false;
    for (int i = 0; i < 26 * 128; i++)
        same += d[i] == d[0];
    return same < 26 * 128 - 16;
}

static const char *appPut(const uint8_t *d, uint32_t size, const char *path, const char *name)
{
    if (!appLoad(d, size, path))
        return "Not a Model II disk:";
    mOwn = !appBoots();
    oFirst[0] = 0;
    if (mOwn && oPlace(2, 1) == NULL)
        return "No system on it, and no CP/M disk:";
    if (mOwn)
        ownFind(name);
    debugf("M2: %uK, %s, starts %s", (unsigned)(dD.used / 1024), mOwn ? "our own system" : "its own system", oFirst[0] != 0 ? oFirst : "nothing");
    return NULL;
}

static const char *appPlug(t_Z80CPU *cpu, const char *file)
{
    if (appRoom() < 3 * D_ROOM)
        return "Not enough memory";
    if (!appRoms(appAt(1)))
        return "Needs plugins/trs80m2/trs80m2.zip";
    inFire   = (uint8_t)(napp_cfg_get("button", 1) % IN_KEYS);
    inSecond = (uint8_t)(napp_cfg_get("button2", 0) % IN_KEYS);
    vColour  = (uint8_t)(napp_cfg_get("colour", 0) % 3);
    t8View   = (uint8_t)(napp_cfg_get("view", 0) % 5);
    if (file[0] == 0)
    {
        mOwn = true;                                    // No disk: our own prompt, and the menu.
        lbAsked = true;
    }
    else
    {
        uint32_t size = 0;
        bool     dir = false;
        uint8_t *to = appAt(1);
        if (!napp->sdSize(file, &size, &dir) || dir)
            return "Cannot find it:";
        if (size > D_ROOM)
            return "Not a Model II disk:";
        if (napp->sdRead(file, 0, to, size) != (int)size)
            return "Cannot read it:";
        uint8_t *d = boxCart(to, size, 2 * D_ROOM, 512, D_ROOM, &size);
        if (d == NULL || appCheck(d, size) != NULL)
            return "Not a Model II disk:";
        const char *why = appPut(d, size, d == to ? file : "", file);
        if (why != NULL)
            return why;
    }
    mReset(true);
    NabuM2_Start(cpu);
    return NULL;
}

static bool appNet(t_Z80CPU *cpu)                       // The network's: a command's next step, a disk to start.
{
    bsPoll();
    if (lbHave)
        lbGo = true;
    if (!lbGo)
        return false;
    if (dD.dirty > 0)
        appSave();
    if (appPut(lbData, lbSize, "", lbName) != NULL)
    {
        lbTake(false);
        return false;
    }
    lbTake(true);
    nfwClearVram();
    mReset(true);
    NabuM2_Start(cpu);
    return true;
}

// ---------------------------------------------------------------------------
// The menu
// ---------------------------------------------------------------------------
static uint8_t     appKey;
static bool        appAgain;
static uint8_t     appStep(uint8_t at, int d, int n)    { return (uint8_t)((at + (d < 0 ? n - 1 : 1)) % n); }
static const char *appKeyIs(void)   { return inKeys[appKey].name; }
static void appKeyDo(int d)         { appKey = appStep(appKey, d, IN_KEYS); }
static void appPressDo(int d)       { (void)d; kPut(inKeys[appKey].code); napp_help_close(); }
static const char *appFire(void)    { return inKeys[inFire].name; }
static void appFireDo(int d)        { inFire = appStep(inFire, d, IN_KEYS); napp_cfg_set("button", inFire); }
static const char *appFire2(void)   { return inKeys[inSecond].name; }
static void appFire2Do(int d)       { inSecond = appStep(inSecond, d, IN_KEYS); napp_cfg_set("button2", inSecond); }
static void appColourDo(int d)      { vColour = appStep(vColour, d, 3); napp_cfg_set("colour", vColour); }
static void appResetDo(int d)       { (void)d; appAgain = true; napp_help_close(); }
static void appPause(bool on)
{
    if (on && dD.dirty > 0)                             // It may be left now.
    {
        dD.dirty = 0;
        appSave();
    }
    boxQuiet(on);
    if (!on && appAgain)
    {
        mReset(true);
    }
    appAgain = false;
    inDown = true;
    inWas  = 0;
}

static const char *appHelp[] = {
    " The keys: the Model II's  PAUSE: ESC",
    " Arrows, joystick 1: its arrows",
    " SYM, then 1: F1  2: F2  3: BREAK",
    "  4: HOLD",
    " A disk of programs has our own CP/M:",
    "  DIR, and a program's name",
    NULL
};
static const t_NappSetting appSet[] = {
    LB_SETTING,
    { "Key to press", appKeyIs, appKeyDo },
    { "Press it now", NULL, appPressDo },
    { "The button is", appFire, appFireDo },
    { "Button 2 is", appFire2, appFire2Do },
    { "The screen", vColourIs, appColourDo },
    { "Start it again", NULL, appResetDo },
    { "On a TMS9918A", t8ViewIs, t8ViewDo },
};
static bool appShot(t_NappShot *s)
{
    s->w    = 480;
    s->h    = 384;
    s->line = t8Line;
    return true;
}
#define NAPP_SHOT           appShot
#define NAPD_HELP           appHelp
#define NAPD_SET            appSet
#define NAPD_NSET           (t8Wide() ? 7 : 8)
#define NAPD_REDRAW         mRedraw
#define NAPD_PAUSE(c, on)   appPause(on)
#define NAPD_TITLE          "TRS-80 Model II"
#define NAPD_HINT           "a disk, .imd"
#define NAPD_NOFILE
#define NAPD_NET(c)         appNet(c)
#define NAPD_KEEP           (0x20000 + LB_WORK + FN_WORK + LB_MAX)
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY)
#define NAPD_START(c, f)    appPlug(c, f)
#define NAPD_LINE           NabuM2_Line
#define NAPD_RUN            NabuM2_Run
#include "../napp_drv.inl"
