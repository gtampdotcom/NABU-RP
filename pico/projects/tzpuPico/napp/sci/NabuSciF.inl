/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSciF.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - SCI1's files: FileIO, and saving, restoring and restarting the game
//                  (part of NabuSci).
//
//                  The calls follow ScummVM's SCI engine (GPLv2 or later): engine/kfile.cpp and
//                  sci.cpp (restoring runs the game's replay method on an empty stack). The saved
//                  game format is our own: the 64K heap, the script table and the screen's state.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define SCI_FILES       8
#define SCI_SAVES       20
#define SCI_SAVEDESC    36
#define SCI_SIGNAL      0xFFFF

static int sciFiles[SCI_FILES];                     // SCI handle i+1: the host's, -1 when free.
static int sciRestoreSlot = -1;
static bool sciStart(void);
static char sciSaveGameName[16];

static SCI_HOT const char *sciFileName(uint16_t a)
{
    const char *n = sciStr(a);
    if (n[0] == '/' && n[1] == '\\')
        n += 2;
    return n;
}

static SCI_HOT int sciFileHost(uint16_t h)
{
    return (h >= 1 && h <= SCI_FILES) ? sciFiles[h - 1] : -1;
}

static SCI_HOT uint16_t sciFileNew(int host)
{
    for (int i = 0; i < SCI_FILES; i++)
        if (sciFiles[i] < 0)
        {
            sciFiles[i] = host;
            return (uint16_t)(i + 1);
        }
    sciHostFClose(host);
    return SCI_SIGNAL;
}

static SCI_HOT uint16_t kFileIO(int argc, uint16_t argp)
{
    int op = K(0);
    switch (op)
    {
    case 0:                                         // open: 0 open or create, 1 open or fail, 2 create
    {
        const char *name = sciFileName(K(1));
        int mode = argc > 2 ? K(2) : 0, h = -1;
        if (!name[0])
            return SCI_SIGNAL;
        if (mode != 2)
        {
            h = sciHostOpen(name, 2);
            if (h < 0)
                h = sciHostOpen(name, 0);
        }
        if (h < 0 && mode != 1)
            h = sciHostOpen(name, 1);
        return h < 0 ? SCI_SIGNAL : sciFileNew(h);
    }
    case 1:                                         // close
    {
        int h = sciFileHost(K(1));
        if (h < 0)
            return 0;
        sciHostFClose(h);
        sciFiles[K(1) - 1] = -1;
        return 1;
    }
    case 2:                                         // read raw
    {
        int h = sciFileHost(K(1));
        uint16_t buf = K(2), n = K(3);
        if (h < 0 || buf + (uint32_t)n > 0x10000)
            return 0;
        int r = sciHostFRead(h, sciHeap + buf, n);
        return (uint16_t)(r < 0 ? 0 : r);
    }
    case 3:                                         // write raw
    {
        int h = sciFileHost(K(1));
        uint16_t buf = K(2), n = K(3);
        if (h < 0 || buf + (uint32_t)n > 0x10000)
            return 0;
        int r = sciHostFWrite(h, sciHeap + buf, n);
        return (uint16_t)(r < 0 ? 0 : r);
    }
    case 4:                                         // unlink
        return sciHostFDelete(sciFileName(K(1)));
    case 5:                                         // read string: as fgets
    {
        uint16_t buf = K(1);
        int max = K(2), h = sciFileHost(K(3)), n = 0;
        if (h < 0 || max < 1)
            return 0;
        char *d = sciStr(buf);
        while (n < max - 1)
        {
            char c;
            if (sciHostFRead(h, &c, 1) != 1)
                break;
            d[n++] = c;
            if (c == '\n')
                break;
        }
        d[n] = 0;
        return n ? buf : 0;
    }
    case 6:                                         // write string
    {
        int h = sciFileHost(K(1));
        const char *s = sciStr(K(2));
        if (h >= 0)
            sciHostFWrite(h, s, (uint32_t)strlen(s));
        return 0;
    }
    case 7:                                         // seek
    {
        int h = sciFileHost(K(1));
        if (h < 0)
            return SCI_SIGNAL;
        return (uint16_t)sciHostFSeek(h, KS(2), K(3));
    }
    case 10:                                        // exists
    {
        int h = sciHostOpen(sciFileName(K(1)), 0);
        if (h < 0)
            return 0;
        sciHostFClose(h);
        return 1;
    }
    default:                                        // find first/next, rename: nothing found
        return 0;
    }
}

// ---------------------------------------------------------------------------
// Saved games: <game>SG.<slot>
// ---------------------------------------------------------------------------
#define SCI_SAVE_MAGIC  0x4943534E                  // "NSCI"
#define SCI_SAVE_VER    1

typedef struct
{
    uint32_t magic;
    uint16_t version, nscr;
    char     desc[SCI_SAVEDESC];
} t_SciSaveHead;

typedef struct
{
    uint16_t obj;
    int16_t  num, hold, volume;
    uint8_t  playing, paused;
    uint16_t loop, dataInc;
    uint32_t elapsed, loopTick;
    int16_t  next;
} t_SciSaveSong;

static SCI_HOT void sciSaveName(char *out, const char *game, int slot)
{
    char g[9];
    int i = 0;
    for (; game[i] && i < 6; i++)
        g[i] = game[i];
    g[i] = 0;
    snprintf(out, 16, "%sSG.%03d", g, slot);
}

static SCI_HOT bool sciSaveHead(const char *game, int slot, t_SciSaveHead *hd)
{
    char name[16];
    sciSaveName(name, game, slot);
    int h = sciHostOpen(name, 0);
    if (h < 0)
        return false;
    bool ok = sciHostFRead(h, hd, sizeof(*hd)) == (int)sizeof(*hd) && hd->magic == SCI_SAVE_MAGIC && hd->version == SCI_SAVE_VER;
    sciHostFClose(h);
    return ok;
}

static SCI_HOT uint16_t kGetSaveFiles(int argc, uint16_t argp)
{
    const char *game = sciStr(K(0));
    uint16_t descs = K(1), ids = K(2);
    int n = 0;
    t_SciSaveHead hd;
    for (int slot = 0; slot < SCI_SAVES; slot++)
    {
        if (!sciSaveHead(game, slot, &hd))
            continue;
        hd.desc[SCI_SAVEDESC - 1] = 0;
        strcpy(sciStr((uint16_t)(descs + n * SCI_SAVEDESC)), hd.desc);
        if (ids)
            sciSetW((uint16_t)(ids + 2 * n), (uint16_t)slot);
        n++;
    }
    sciHeap[(uint16_t)(descs + n * SCI_SAVEDESC)] = 0;
    return (uint16_t)n;
}

static SCI_HOT uint16_t kCheckSaveGame(int argc, uint16_t argp)
{
    t_SciSaveHead hd;
    int slot = KS(1);
    return slot >= 0 && slot < SCI_SAVES && sciSaveHead(sciStr(K(0)), slot, &hd);
}

static SCI_HOT bool sciSaveWrite(int h, const void *p, uint32_t n) { return sciHostFWrite(h, p, n) == (int)n; }
static SCI_HOT bool sciSaveRead(int h, void *p, uint32_t n)        { return sciHostFRead(h, p, n) == (int)n; }

static SCI_HOT uint16_t kSaveGame(int argc, uint16_t argp)
{
    sciDeadFlush();
    if (K(0) == 0 || argc < 3 || K(2) == 0)
        return 0;
    int slot = KS(1);
    if (slot < 0 || slot >= SCI_SAVES)
        return 0;
    char name[16];
    sciSaveName(name, sciStr(K(0)), slot);
    int h = sciHostOpen(name, 1);
    if (h < 0)
        return 0;
    t_SciSaveHead hd;
    memset(&hd, 0, sizeof(hd));
    hd.magic = SCI_SAVE_MAGIC;
    hd.version = SCI_SAVE_VER;
    hd.nscr = (uint16_t)sciScrN;
    strncpy(hd.desc, sciStr(K(2)), SCI_SAVEDESC - 1);
    bool ok = sciSaveWrite(h, &hd, sizeof(hd)) && sciSaveWrite(h, sciHeap, 0x10000)
           && sciSaveWrite(h, sciClassAddr, sizeof(sciClassAddr)) && sciSaveWrite(h, sciScr, sizeof(t_SciScript) * (uint32_t)sciScrN)
           && sciSaveWrite(h, sciPal, sizeof(sciPal)) && sciSaveWrite(h, sciPalFlag, sizeof(sciPalFlag))
           && sciSaveWrite(h, sciIntensity, sizeof(sciIntensity));
    uint32_t now = sciHostTicks();
    for (int i = 0; i < SCI_SONGS && ok; i++)
    {
        t_SciSong *s = &sciSongs[i];
        t_SciSaveSong v;
        memset(&v, 0, sizeof(v));
        if (s->used)
        {
            v.obj = s->obj; v.num = s->num; v.hold = s->hold; v.volume = s->volume;
            v.playing = s->playing; v.paused = s->paused; v.loop = s->loop; v.dataInc = s->dataInc;
            v.elapsed = (s->paused ? s->pausedAt : now) - s->start;
            v.loopTick = s->loopTick; v.next = (int16_t)s->next;
        }
        ok = sciSaveWrite(h, &v, sizeof(v));
    }
    sciHostFClose(h);
    if (!ok)
        sciHostFDelete(name);
    return ok;
}

static SCI_HOT uint16_t kRestoreGame(int argc, uint16_t argp)
{
    t_SciSaveHead hd;
    int slot = KS(1);
    if (K(0) == 0 || slot < 0 || slot >= SCI_SAVES || !sciSaveHead(sciStr(K(0)), slot, &hd))
        return 0;
    strncpy(sciSaveGameName, sciStr(K(0)), sizeof(sciSaveGameName) - 1);
    sciRestoreSlot = slot;
    sciAbort = 2;
    return 1;
}

static SCI_HOT uint16_t kRestartGame(int argc, uint16_t argp)
{
    sciAbort = 1;
    return 0;
}

// A script's private copy again, relocated for the base it had.
static SCI_HOT bool sciScriptImage(t_SciScript *s)
{
    uint32_t len, img;
    const uint8_t *r = sciLoad(SR_SCRIPT, s->num, &len);
    if (r == NULL || len != SCI_ILEN(s) || !sciImgAlloc(len, &img))
        return false;
    uint8_t *P = sciImg + img;
    memcpy(P, r, len);
    s->img = img;
    if (sciV11)                                     // Its code needs no relocating; its classes' tables.
    {
        sciClassProps11(s);
        return true;
    }
    for (uint32_t at = sciScr0; at + 4 <= len; )
    {
        uint16_t type = sciLe16(P + at), size = sciLe16(P + at + 2);
        if (type == 0 || size < 4)
            break;
        if (type == 8)
        {
            int cnt = sciLe16(P + at + 4);
            uint32_t e = at + 6;
            if (cnt && sciLe16(P + e) == 0)
                e += 2;
            for (int i = 0; i < cnt && e + 2 <= len; i++, e += 2)
            {
                uint16_t off = sciLe16(P + e);
                if (off + 2u <= len)
                {
                    uint16_t v = (uint16_t)(sciLe16(P + off) + s->base);
                    P[off] = (uint8_t)v;
                    P[off + 1] = (uint8_t)(v >> 8);
                }
            }
        }
        at += size;
    }
    return true;
}

static SCI_HOT bool sciRestore(int slot)
{
    char name[16];
    sciSaveName(name, sciSaveGameName, slot);
    int h = sciHostOpen(name, 0);
    if (h < 0)
        return false;
    t_SciSaveHead hd;
    static SCI_BIG t_SciScript scr[SCI_SCRIPTS];
    bool ok = sciSaveRead(h, &hd, sizeof(hd)) && hd.magic == SCI_SAVE_MAGIC && hd.version == SCI_SAVE_VER && hd.nscr <= SCI_SCRIPTS
           && sciSaveRead(h, sciHeap, 0x10000) && sciSaveRead(h, sciClassAddr, sizeof(sciClassAddr))
           && sciSaveRead(h, scr, sizeof(t_SciScript) * hd.nscr)
           && sciSaveRead(h, sciPal, sizeof(sciPal)) && sciSaveRead(h, sciPalFlag, sizeof(sciPalFlag))
           && sciSaveRead(h, sciIntensity, sizeof(sciIntensity));
    t_SciSaveSong songs[SCI_SONGS];
    for (int i = 0; i < SCI_SONGS && ok; i++)
        ok = sciSaveRead(h, &songs[i], sizeof(songs[i]));
    sciHostFClose(h);
    if (!ok)
    {
        sciErr = "saved game unreadable";
        return false;
    }
    sciDeadN = 0;                                   // The heap's as it was saved, with none.
    sciScrN = 0;
    sciZombieN = 0;
    sciAnimBusy = false;
    for (int i = 0; i < hd.nscr; i++)
    {
        sciScr[sciScrN] = scr[i];
        sciScrN++;
        sciScr[sciScrN - 1].img = 0x7FFFFFFF;       // Out of the way while its own place is found.
        if (!sciScriptImage(&sciScr[sciScrN - 1]))
        {
            sciErr = "saved game: script image";
            return false;
        }
    }
    sciCodeBase = 0xFFFF;
    sciGlobals = sciScriptNum(0)->locals;
    sciGame = sciExport(sciScriptNum(0), 0);
    // The screen: the scripts' replay draws it again.
    memset(sciHunks, 0, sizeof(sciHunks));
    for (int i = 0; i < 6; i++)
        sciVMaps[i].num = -1;
    for (int i = 0; i < 256; i++)
        sciPalUsed[i] = sciPalFlag[i] != 0;
    sciPalStamp++;
    sciCastN = sciLastCastN = 0;
    sciEvN = 0;
    sciPicNotValid = 0;
    sciPortsInit();
    sciPalOnScreen();
    uint32_t now = sciHostTicks();
    memset(sciSongs, 0, sizeof(sciSongs));
    for (int i = 0; i < SCI_SONGS; i++)
    {
        t_SciSaveSong *v = &songs[i];
        if (!v->obj)
            continue;
        t_SciSong *s = &sciSongs[i];
        s->used = true; s->obj = v->obj; s->num = v->num; s->hold = v->hold; s->volume = v->volume;
        sciSongParse(s);
        s->playing = v->playing && s->ok; s->paused = v->paused; s->loop = v->loop; s->dataInc = v->dataInc;
        s->start = now - v->elapsed; s->pausedAt = now; s->loopTick = v->loopTick; s->next = v->next;
    }
    for (int i = 0; i < SCI_FILES; i++)
        if (sciFiles[i] >= 0)
        {
            sciHostFClose(sciFiles[i]);
            sciFiles[i] = -1;
        }
    return true;
}

// The host calls this after each sciRun(): restarts and restores happen here, off the stack.
static SCI_HOT void sciService(void)
{
    int a = sciAbort;
    sciAbort = 0;
    if (a == 1)
    {
        sciStart();
        sciRestarting = 1;
    }
    else if (a == 2)
    {
        if (!sciRestore(sciRestoreSlot))
        {
            sciHalt = true;
            return;
        }
        static int sel_replay = -1;
        if (sel_replay < 0)
            sel_replay = sciSelFind("replay");
        sciXsN = sciXsBase = 0;
        sciDepth = 0;
        sciHalt = sciYield = false;
        sciLastWait = sciHostTicks();
        sciRestarting = 2;
        sciSetW(SH_STACK, (uint16_t)sel_replay);
        sciSetW(SH_STACK + 2, 0);
        sciSend(sciGame, sciGame, SH_STACK + 4, 2, SH_STACK);
    }
}

static SCI_HOT void sciFileInit(void)
{
    for (int i = 0; i < SCI_FILES; i++)
        sciFiles[i] = -1;
    sciAbort = 0;
}
