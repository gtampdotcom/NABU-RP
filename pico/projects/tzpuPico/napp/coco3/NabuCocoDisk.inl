// NabuCocoDisk.inl - the CoCo's disk controller (an FD-501/502: a latch and a WD1773) and what is on its disk, for NabuCoco3.c.
// One drive, 0 (a hard disk's floppies: four of them, NabuCocoSdc.inl). The disk is an image in PSRAM: .dsk (or with JVC's header), .vdk; sectors of 256 bytes. A byte is there as soon as the last
// one is taken, so nothing is ever late and the HALT line never has to stop the CPU: what it would have waited for comes at once.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

enum { FE_NONE, FE_DRQ, FE_DONE, FE_LOST };
#define FD_TRACKS       80
#define FD_HALT         0x80
#define FD_DENSITY      0x20                            // It lets the NMI through, too.
#define FS_BUSY         0x01
#define FS_DRQ          0x02                            // Type I: the index hole.
#define FS_LOST         0x04                            // Type I: track 0.
#define FS_RNF          0x10
#define FS_LOADED       0x20
#define FD_MS           3580                            // Units of time.

static bool            fdOn;                            // There is a controller.
static uint8_t        *fdImg;                           // Its image's first sector; NULL no disk.
static uint32_t        fdHead, fdSize;                  // The header's length, the image's after it.
static uint8_t         fdSpt, fdSides, fdTracks, fdFirst;
static uint8_t         fdLatch, fdCmd, fdStat, fdTrk, fdSec, fdData, fdHeads[4];
static bool            fdType1, fdDrq, fdIntrq, fdNmi, fdWriting, fdDirIn;
static int             fdEv;
static int32_t         fdDue;                           // In the line, as c3TimDue.
static uint8_t        *fdPtr;
static uint32_t        fdLeft;
static uint8_t         fdBuf[6], fdIds;
static uint16_t        fdTurn;                          // Lines of its 5 turns a second.
static uint8_t         fdFmt, fdFmtPrev, fdId[4];       // Format: 1 a sector's number, 2 its data.
static uint16_t        fdFmtLeft;
static uint8_t        *fdFmtTo;
static uint8_t         fdDirty[(FD_TRACKS * 2 + 7) / 8];
static bool            fdUnsaved;
static uint8_t         fdQuiet;                         // Frames since something was written.

#include "NabuCocoSdc.inl"

static inline int fdDrive(void) { return (fdLatch & 1) ? 0 : (fdLatch & 2) ? 1 : (fdLatch & 4) ? 2 : (fdLatch & 0x40) ? 3 : 0; }
#define fdHeadAt        fdHeads[fdDrive()]

static uint8_t *fdOnDrive(int drive, int track, int side, int sec)
{
    sec -= fdFirst;
    if (fdImg == NULL || track >= fdTracks || side >= fdSides || sec < 0 || sec >= fdSpt)
        return NULL;
    if (fdHd)
        return hdSector(hdBase(hdVol == HD_OS9 ? hdVol : hdVol + drive) + (uint32_t)track * fdSpt + (uint32_t)sec);
    return fdImg + (((uint32_t)track * fdSides + (uint32_t)side) * fdSpt + (uint32_t)sec) * 256u;
}
static uint8_t *fdSector(int track, int side, int sec) { return fdOnDrive(0, track, side, sec); }
static inline int  fdSide(void)  { return (fdLatch & 0x40) && (fdLatch & 7) ? 1 : 0; }
static inline bool fdReady(void) { return fdImg != NULL && ((fdLatch & 1) || (fdHd && hdVol != HD_OS9 && (fdLatch & 0x46) && hdVol + fdDrive() < hdFloppies)); }

static void C3_HOT fdLines(void)
{
    if (fdIntrq && (fdLatch & FD_DENSITY))
        fdLatch &= (uint8_t)~FD_HALT;
    bool nmi = fdIntrq && (fdLatch & FD_DENSITY);
    if (nmi && !fdNmi)
    {
        cpu9.nmi = 1;
        m6809_stop(&cpu9);
    }
    fdNmi = nmi;
}

static void C3_HOT fdSet(int ev, int32_t wait)
{
    if (ev != FE_LOST && (fdLatch & FD_HALT))           // The CPU stands till then, but for the instruction it is at and one more.
        wait = 8 * c3Mul;
    fdEv  = ev;
    fdDue = c3Time() + wait;
    if (ev != FE_LOST)
        m6809_stop(&cpu9);
}

static void fdWrote(const uint8_t *at)
{
    if (fdHd)
        hdWrote(at);
    else
    {
        uint32_t t = (uint32_t)(at - fdImg) / (fdSpt * 256u);
        fdDirty[t >> 3] |= (uint8_t)(1 << (t & 7));
    }
    fdUnsaved = true;
    fdQuiet   = 0;
}

static bool fdFind(void)                                // The sector its registers name.
{
    fdPtr  = fdReady() && fdTrk == fdHeadAt ? fdOnDrive(fdDrive(), fdHeadAt, fdSide(), fdSec) : NULL;
    fdLeft = 256;
    return fdPtr != NULL;
}

static void C3_HOT fdEvent(void)                        // fdDue has come.
{
    int ev = fdEv;
    fdEv = FE_NONE;
    if (ev == FE_DRQ)
    {
        fdDrq = true;
        fdSet(FE_LOST, 250 * FD_MS);
        return;
    }
    if (ev == FE_LOST)
        fdStat |= FS_LOST;
    fdStat   &= (uint8_t)~FS_BUSY;
    fdDrq     = false;
    fdIntrq   = true;
    fdWriting = false;
    fdLines();
}

static void fdCommand(uint8_t v)
{
    fdIntrq = false;
    fdLines();
    if ((v & 0xF0) == 0xD0)                             // Stop.
    {
        if (!(fdStat & FS_BUSY))
        {
            fdType1 = true;
            fdStat  = 0;
        }
        fdStat   &= (uint8_t)~FS_BUSY;
        fdDrq     = fdWriting = false;
        fdEv      = FE_NONE;
        if (v & 8)
        {
            fdIntrq = true;
            fdLines();
        }
        return;
    }
    if (fdStat & FS_BUSY)
        return;
    fdCmd     = v;
    fdStat    = FS_BUSY;
    fdDrq     = fdWriting = false;
    fdType1   = v < 0x80;
    if (v < 0x80)
    {
        int to = fdHeadAt;
        if (v < 0x10)
            to = fdTrk = 0;
        else if (v < 0x20)
        {
            to    = fdHeadAt + fdData - fdTrk;
            fdTrk = fdData;
        }
        else
        {
            if (v >= 0x40)
                fdDirIn = v < 0x60;
            to = fdHeadAt + (fdDirIn ? 1 : -1);
            if (v & 0x10)
                fdTrk = (uint8_t)(fdTrk + (fdDirIn ? 1 : -1));
        }
        fdHeadAt = (uint8_t)(to < 0 ? 0 : to > FD_TRACKS + 2 ? FD_TRACKS + 2 : to);
        if ((v & 4) && (!fdReady() || fdHeadAt != fdTrk || fdHeadAt >= fdTracks))
            fdStat |= FS_RNF;
        fdSet(FE_DONE, FD_MS);
    }
    else if (v < 0xC0)                                  // A sector.
    {
        fdWriting = v >= 0xA0;
        if (fdFind())
            fdSet(FE_DRQ, FD_MS / 2);
        else
        {
            fdStat |= FS_RNF;
            fdSet(FE_DONE, 100 * FD_MS);
        }
    }
    else if (v < 0xE0)                                  // The next sector's number.
    {
        if (fdReady() && fdHeadAt < fdTracks && fdSide() < fdSides)
        {
            fdIds    = (uint8_t)((fdIds + 1) % fdSpt);
            fdBuf[0] = fdHeadAt;
            fdBuf[1] = (uint8_t)fdSide();
            fdBuf[2] = (uint8_t)(fdFirst + fdIds);
            fdBuf[3] = 1;
            fdBuf[4] = fdBuf[5] = 0;
            fdPtr    = fdBuf;
            fdLeft   = 6;
            fdSec    = fdHeadAt;
            fdSet(FE_DRQ, FD_MS / 2);
        }
        else
        {
            fdStat |= FS_RNF;
            fdSet(FE_DONE, 100 * FD_MS);
        }
    }
    else if (v < 0xF0 || !fdReady())                    // A whole track read: not done.
    {
        fdStat |= FS_LOST;
        fdSet(FE_DONE, 200 * FD_MS);
    }
    else                                                // Format.
    {
        fdWriting = true;
        fdLeft    = 6250;
        fdFmt     = fdFmtPrev = 0;
        fdFmtTo   = NULL;
        fdSet(FE_DRQ, FD_MS / 2);
    }
}

static void C3_HOT fdFormat(uint8_t v)
{
    if (fdFmt == 0)
    {
        if (fdFmtPrev == 0xF5 && v == 0xFE)
        {
            fdFmt     = 1;
            fdFmtLeft = 4;
        }
        else if (fdFmtPrev == 0xF5 && (v == 0xFB || v == 0xF8) && fdFmtTo != NULL)
        {
            fdFmt     = 2;
            fdFmtLeft = 256;
        }
    }
    else if (fdFmt == 1)
    {
        fdId[4 - fdFmtLeft] = v;
        if (--fdFmtLeft == 0)
        {
            fdFmt   = 0;
            fdFmtTo = fdId[0] == fdHeadAt && fdId[3] == 1 ? fdOnDrive(fdDrive(), fdHeadAt, fdSide(), fdId[2]) : NULL;
        }
    }
    else
    {
        *fdFmtTo++ = v;
        if (--fdFmtLeft == 0)
        {
            fdWrote(fdFmtTo - 256);
            fdFmt   = 0;
            fdFmtTo = NULL;
        }
    }
    fdFmtPrev = v;
}

static void C3_HOT fdMoved(void)                        // A byte was taken or given.
{
    if (--fdLeft != 0)
    {
        fdDue = c3Time() + 250 * FD_MS;
        return;
    }
    fdDrq = false;
    if (fdCmd < 0xC0)
    {
        if (fdWriting)
            fdWrote(fdPtr - 256);
        if (fdCmd & 0x10)                               // And the next one.
        {
            fdSec++;
            if (fdFind())
                fdSet(FE_DRQ, FD_MS / 4);
            else
            {
                fdStat |= FS_RNF;
                fdSet(FE_DONE, 100 * FD_MS);
            }
            return;
        }
    }
    fdSet(FE_DONE, 100);
}

static uint8_t C3_HOT fdRead(uint8_t a)
{
    if (a < 0x48)                                       // (FF42, FF43: the card's flash memory; its upper bits are there to be seen.)
        return a == 0x43 && fdHd ? sdcFlash & 0xF8 : C3_FLOAT;
    if (sdcOn)
        return sdcRead(a);
    switch (a & 3)
    {
        case 0:
        {
            uint8_t v = fdStat;
            if (fdType1)
                v = (uint8_t)((v & ~(FS_DRQ | FS_LOST)) | FS_LOADED | (fdReady() && fdTurn < 60 ? FS_DRQ : 0) | (fdHeadAt == 0 ? FS_LOST : 0));
            else if (fdDrq)
                v |= FS_DRQ;
            fdIntrq = false;
            fdLines();
            return v;
        }
        case 1:  return fdTrk;
        case 2:  return fdSec;
        default:
            if (fdDrq && !fdWriting)
            {
                fdData = *fdPtr++;
                fdMoved();
            }
            return fdData;
    }
}

static void C3_HOT fdWrite(uint8_t a, uint8_t v)
{
    if (a == 0x42 || a == 0x43)
    {
        if (a == 0x42)
            sdcFlash = v;
        return;
    }
    if (a < 0x48)
    {
        sdcOn = fdHd && v == 0x43;
        if (sdcOn)
        {
            sdcDone(0);
            return;
        }
        fdLatch = v;
        fdLines();
        if ((fdLatch & FD_HALT) && (fdEv == FE_DRQ || fdEv == FE_DONE))
            fdSet(fdEv, 0), fdDue = c3Time();           // It would stand till then.
        return;
    }
    if (sdcOn)
    {
        sdcWrite(a, v);
        return;
    }
    switch (a & 3)
    {
        case 0:  fdCommand(v); break;
        case 1:  fdTrk = v; break;
        case 2:  fdSec = v; break;
        default:
            fdData = v;
            if (fdDrq && fdWriting)
            {
                if (fdCmd >= 0xF0)
                    fdFormat(v);
                else
                    *fdPtr++ = v;
                fdMoved();
            }
    }
}

static void fdPower(void)
{
    fdLatch = fdCmd = fdStat = fdTrk = fdSec = fdData = 0;
    sdcOn   = false;
    sdcFlash = 0;
    memset(fdHeads, 0, sizeof(fdHeads));
    sdcDone(0);
    fdType1 = true;
    fdDrq   = fdIntrq = fdNmi = fdWriting = false;
    fdEv    = FE_NONE;
}

// An image of size bytes, with room for 80 tracks. False: not one.
static bool fdInsert(uint8_t *img, uint32_t size)
{
    uint32_t head = size & 255, body;
    int      tracks = 0;

    fdImg   = NULL;
    fdSpt   = 18;
    fdSides = fdFirst = 1;
    if (size > 12 && img[0] == 'd' && img[1] == 'k')
    {
        head    = img[2] | ((uint32_t)img[3] << 8);
        tracks  = img[8];
        fdSides = img[9];
    }
    else if (head != 0)
    {
        fdSpt = img[0];
        if (head > 1) fdSides = img[1];
        if (head > 2 && img[2] != 1) return false;
        if (head > 3) fdFirst = img[3];
        if (head > 4 && img[4] != 0) return false;
    }
    if (head >= size || fdSpt == 0 || fdSpt > 36 || fdSides < 1 || fdSides > 2)
        return false;
    body = size - head;
    if (head == 0 && body > 80 * 18 * 256)              // (80 tracks on one side is as big as 40 on two: the more usual.)
        fdSides = 2;
    if (head == 0 && body == 40 * 2 * 18 * 256)
        fdSides = 2;
    uint32_t one = (uint32_t)fdSpt * fdSides * 256u;
    if (tracks == 0)
        tracks = (int)((body + one - 1) / one);
    if (tracks > FD_TRACKS || body < 256)
        return false;
    tracks   = tracks < 35 ? 35 : tracks;
    fdTracks = (uint8_t)tracks;
    fdHead   = head;
    fdSize   = one * (uint32_t)tracks;
    if (fdSize > body)                                  // The end of an empty one is left out.
        memset(img + size, 0xFF, fdSize - body);
    fdImg    = img + head;
    memset(fdDirty, 0, sizeof(fdDirty));
    fdUnsaved = false;
    return true;
}

// ---------------------------------------------------------------------------
// Its programs, by BASIC's directory: which to start, and what is typed for it.
// ---------------------------------------------------------------------------
static int             c3Prog;                          // -1 none: BASIC.
static char            c3Cmd[32];
static const char     *c3Type;                          // Still to be typed.
static uint8_t         c3TypeAt;                        // Frames since BASIC was there.

// The k-th program: its name (NAME, NAME.EXT) and what starts it. False: no more.
static bool fdProgram(int k, char *name, char *cmd)
{
    for (int i = 0; i < 72 && !(fdHd && hdVol == HD_OS9); i++)
    {
        const uint8_t *s = fdSector(17, 0, fdFirst + 2 + i / 8), *e = s + (i & 7) * 32;
        int            n = 0, kind;
        bool           ok = true;
        if (s == NULL || e[0] == 0xFF)
            break;
        kind = e[11];
        if (e[0] == 0 || (kind != 0 && kind != 2) || e[13] >= 0xC0)
            continue;
        for (int j = 0; j < 11; j++)
            ok = ok && e[j] >= ' ' && e[j] < 0x7F && e[j] != '*' && e[j] != '"';
        bool usual = memcmp(e + 8, kind == 0 ? "BAS" : "BIN", 3) == 0;
        if (!ok || k-- != 0)
            continue;
        for (int j = 0; j < 8 && e[j] != ' '; j++)
            name[n++] = (char)e[j];
        if (!usual)
        {
            name[n++] = '.';
            for (int j = 8; j < 11 && e[j] != ' '; j++)
                name[n++] = (char)e[j];
        }
        name[n] = 0;
        snprintf(cmd, 32, kind == 0 ? "RUN\"%s\"\r" : "LOADM\"%s\":EXEC\r", name);
        return true;
    }
    const uint8_t *boot = fdSector(34, 0, fdFirst);
    if (k == 0 && boot != NULL && boot[0] == 'O' && boot[1] == 'S')
    {
        strcpy(name, "DOS");
        strcpy(cmd, "DOS\r");
        return true;
    }
    return false;
}

static void fdChoose(void)                              // The first in BASIC, else the first.
{
    char name[16], cmd[32];
    c3Prog = -1;
    for (int k = 0; fdImg != NULL && fdProgram(k, name, cmd); k++)
    {
        if (c3Prog < 0)
            c3Prog = k;
        if (cmd[0] == 'R' || strcmp(name, "AUTOEXEC") == 0)
        {
            c3Prog = k;
            break;
        }
    }
}

// A hard disk's part: OS-9, or a floppy.
static void hdPart(int vol)
{
    hdVol    = vol;
    fdSpt    = 18;
    fdSides  = fdFirst = 1;
    fdTracks = vol == HD_OS9 ? FD_TRACKS : 35;
    fdHead   = 0;
    fdSize   = HD_BLOCKS * HD_BLOCK + HD_TABLES;     // (What is after it is free.)
    fdImg    = hdPool;
    fdChoose();
}
static void hdNext(int by)                              // The next part with something in it.
{
    int first = hdOs9 != 0 ? HD_OS9 : 0, n = hdFloppies - first, v = hdVol;
    for (int i = 0; i < n; i++)
    {
        v = first + (v - first + (by < 0 ? n - 1 : 1)) % n;
        const uint8_t *s = v == HD_OS9 ? NULL : hdSector(hdBase(v) + 17 * 18 + 2);
        if (v == HD_OS9 || (s != NULL && s[0] != 0xFF))
            break;
    }
    hdPart(v);
}

static void fdType(void)                                // From the power on: c3Prog is typed when BASIC is there.
{
    char name[16];
    c3Type   = fdImg != NULL && c3Prog >= 0 && fdProgram(c3Prog, name, c3Cmd) ? c3Cmd : NULL;
    c3TypeAt = 0;
}

static void fdTyping(void)                              // A frame: "OK" is on the screen?
{
    if (c3Type == NULL || c3TypeAt >= 15)
        return;
    const uint8_t *s = c3Ram + 0x10400;
    bool           ok = c3TypeAt != 0;
    for (int y = 1; y < 16 && !ok; y++)
        ok = s[y * 32] == 0x4F && s[y * 32 + 1] == 0x4B && s[y * 32 + 2] == 0x60;
    if (ok)
        c3TypeAt++;
}
static int c3NextKey(void)
{
    if (c3Type != NULL && c3TypeAt >= 15)
    {
        int b = (uint8_t)*c3Type++;
        if (*c3Type == 0)
            c3Type = NULL;
        return b;
    }
    return NabuConsole_Key();
}
