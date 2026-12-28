// NabuCpcDisk.inl - the Amstrad CPC 6128's disk drive: a uPD765A and a .dsk image (standard and EXTENDED) in memory.
// Bytes come each 32 us, sectors as the disk turns (300 a minute); fdQuick: without waiting for the disk
// (fdFast: not a disk with tracks of its own kind, its protection times them). The image is
// written to; which tracks: fdDirty. Before including it: fdNow() (us, 32 bits), CPC_HOT.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define FD_TRACKS       90
#define FD_SECTORS      30
#define FD_TURN         6250                            // Bytes a turn.
#define FD_BYTE         32

typedef struct { uint8_t id[4], st1, st2; uint16_t len, pos; uint32_t at; } t_FdSec;    // len, at: in the image; pos: its ID on the track.
typedef struct { t_FdSec s[FD_SECTORS]; uint8_t n, gap, fill; uint32_t at, size; int track; } t_FdTrack;

static uint8_t  *fdImg;                                 // NULL: no disk.
static uint32_t  fdSize;
static uint8_t   fdFlip;                                // 1: it is in the drive the other way round.
static bool      fdExt, fdQuick, fdOdd, fdMotor, fdUnsaved, fdLock;
static int       fdTracks, fdSides, fdCyl;              // fdCyl: where the head is.
static uint8_t   fdDirty[FD_TRACKS * 2 / 8 + 1];
static uint8_t   fdQuiet;                               // Frames since the last of it was written.
static t_FdTrack fdTr;                                  // The track in use.

enum { FP_CMD, FP_WAIT, FP_READ, FP_WRITE, FP_FORMAT, FP_RESULT };
static uint8_t   fdPhase, fdCmd[9], fdN, fdNeed, fdRes[7], fdResN, fdResAt, fdSt0, fdSt1, fdSt2;
static uint8_t   fdSeekSt[2];                           // SENSE INTERRUPT's: 0 none, else ST0.
static bool      fdSeeking;
static uint32_t  fdSeekBy, fdDue, fdStep;               // When the seek, the next byte is ready; us a track.
static int       fdSec, fdLeft, fdAt, fdHave, fdCopy;
static uint8_t   fdFmt[FD_SECTORS * 4];
static uint32_t  fdReads;                               // Sectors, for the log.

static bool CPC_HOT fdFast(void) { return fdQuick && !fdOdd; }

static uint32_t fdTrackAt(int t, uint32_t *size)        // t: cylinder * sides + side. 0: none.
{
    if (fdImg == NULL || t < 0 || t >= fdTracks * fdSides)
        return 0;
    uint32_t at = 0x100;
    if (!fdExt)
    {
        *size = fdImg[0x32] | (fdImg[0x33] << 8);
        at   += (uint32_t)t * *size;
    }
    else
    {
        for (int i = 0; i < t; i++)
            at += (uint32_t)fdImg[0x34 + i] << 8;
        *size = (uint32_t)fdImg[0x34 + t] << 8;
    }
    return *size >= 0x100 && at + 0x100 <= fdSize ? at : 0;
}

static void CPC_HOT fdLoad(int cyl, int side)           // The track into fdTr.
{
    side ^= fdFlip;
    int t = side >= fdSides || cyl >= fdTracks ? -2 : cyl * fdSides + side;
    if (fdTr.track == t)
        return;
    fdTr.track = t;
    fdTr.n     = 0;
    fdTr.at    = fdTrackAt(t, &fdTr.size);
    const uint8_t *h = fdImg + fdTr.at;
    if (fdTr.at == 0 || memcmp(h, "Track-Info", 10) != 0)
        return;
    uint32_t at = fdTr.at + 0x100, all = 146;
    fdTr.gap  = h[0x16];
    fdTr.fill = h[0x17];
    for (int i = 0; i < h[0x15] && i < FD_SECTORS - 1; i++)
    {
        const uint8_t *q = h + 0x18 + i * 8;
        t_FdSec       *s = &fdTr.s[fdTr.n];
        memcpy(s->id, q, 4);
        s->st1 = q[4];
        s->st2 = q[5];
        s->len = (uint16_t)(fdExt ? q[6] | (q[7] << 8) : (h[0x14] > 7 ? 0 : 128 << h[0x14]));
        s->at  = at;
        at += s->len;
        if (s->at + s->len > fdSize)
            s->len = (uint16_t)(s->at < fdSize ? fdSize - s->at : 0);
        fdTr.n++;
        all += 62u + (s->id[3] > 6 ? s->len : 128u << s->id[3]);
    }
    int gap = fdTr.n > 0 ? ((int)FD_TURN - (int)all) / fdTr.n : 0;     // What is left, shared; at most as it says.
    gap = gap < 0 ? 0 : gap > 82 ? 82 : gap;
    uint32_t pos = 146;
    for (int i = 0; i < fdTr.n; i++)
    {
        t_FdSec *s = &fdTr.s[i];
        s->pos = (uint16_t)(all > FD_TURN ? 146 + (uint32_t)i * (FD_TURN - 146) / fdTr.n : pos);
        pos   += 62u + (uint32_t)gap + (s->id[3] > 6 ? s->len : 128u << s->id[3]);
    }
}

// Has it a track that is not 8 to 10 good sectors of 512 bytes?
static bool fdOddTrack(void)
{
    for (int t = 0; t < fdTracks * fdSides; t++)
    {
        fdLoad(t / fdSides, t % fdSides);
        if (fdTr.n != 0 && (fdTr.n < 8 || fdTr.n > 10))
            return true;
        for (int i = 0; i < fdTr.n; i++)
        {
            const t_FdSec *s = &fdTr.s[i];
            if (s->id[0] != t / fdSides || s->id[3] != 2 || (s->st1 & 0x7F) != 0 || s->st2 != 0 || (s->len != 512 && s->len != 0))
                return true;
        }
    }
    return false;
}

// A disk goes in: false, it is none.
static bool fdInsert(uint8_t *img, uint32_t size)
{
    fdImg      = NULL;
    fdTr.track = -1;
    memset(fdDirty, 0, sizeof(fdDirty));
    fdUnsaved  = false;
    fdFlip     = 0;
    if (size < 0x200 || (memcmp(img, "MV - CPC", 8) != 0 && memcmp(img, "EXTENDED", 8) != 0 && memcmp(img, "MV - C", 6) != 0))
        return false;
    fdExt    = img[0] == 'E';
    fdTracks = img[0x30] > FD_TRACKS ? FD_TRACKS : img[0x30];
    fdSides  = img[0x31] == 2 ? 2 : 1;
    fdSize   = size;
    fdImg    = img;
    fdOdd    = fdOddTrack();
    fdTr.track = -1;
    return fdTracks > 0;
}

static void fdPower(void)
{
    fdPhase   = FP_CMD;
    fdN       = 0;
    fdSeeking = fdMotor = false;
    fdSeekSt[0] = fdSeekSt[1] = 0;
    fdCyl     = 0;
    fdStep    = 12000;
    fdTr.track = -1;
}

static void CPC_HOT fdResult(uint8_t st0)               // C, H, R, N: as the command has them.
{
    fdRes[0] = (uint8_t)(st0 | (fdCmd[1] & 7));
    fdRes[1] = fdSt1;
    fdRes[2] = fdSt2;
    memcpy(fdRes + 3, fdCmd + 2, 4);
    fdResN   = 7;
    fdResAt  = 0;
    fdPhase  = FP_RESULT;
}

// From now until the ID at pos has gone by.
static uint32_t CPC_HOT fdTurnTo(uint32_t pos)
{
    if (fdFast())
        return 200;
    uint32_t at = (fdNow() / FD_BYTE) % FD_TURN;
    return ((pos + FD_TURN - at) % FD_TURN) * FD_BYTE;
}

static void CPC_HOT fdSectorStart(void)                 // The sector of fdCmd is looked for; then its first byte.
{
    uint8_t code = fdCmd[0] & 0x1F;
    int     best = -1, side = (fdCmd[1] >> 2) & 1;
    uint32_t wait = 0;
    fdLoad(fdCyl, side);
    if (code == 0x02)                                   // READ TRACK: one after the other from the index.
    {
        if (fdSec < fdTr.n)
            best = fdSec;
        if (best >= 0)
            wait = fdSec == 0 ? fdTurnTo(fdTr.s[0].pos) : 62 * FD_BYTE;
        if (best >= 0 && memcmp(fdTr.s[best].id, fdCmd + 2, 4) != 0)
            fdSt1 |= 0x04;
    }
    else
        for (int i = 0; i < fdTr.n; i++)
            if (memcmp(fdTr.s[i].id, fdCmd + 2, 4) == 0)
            {
                uint32_t w = fdTurnTo(fdTr.s[i].pos);
                if (best < 0 || w < wait)
                {
                    best = i;
                    wait = w;
                }
            }
    if (best < 0)
    {
        fdSt1 |= fdTr.n == 0 ? 0x01 : 0x04;
        for (int i = 0; i < fdTr.n; i++)
            if (fdTr.s[i].id[0] != fdCmd[2])
                fdSt2 |= fdTr.s[i].id[0] == 0xFF ? 0x02 : 0x10;
        fdSec   = -1;
        fdPhase = FP_WAIT;
        fdDue   = fdNow() + (fdFast() ? 1000 : 2 * FD_TURN * FD_BYTE);
        return;
    }
    t_FdSec *s = &fdTr.s[best];
    int      n = fdCmd[5] == 0 ? (fdCmd[8] < 128 ? fdCmd[8] : 128) : 128 << (fdCmd[5] > 8 ? 8 : fdCmd[5]);
    fdSec  = best;
    fdLeft = n;
    fdAt   = 0;
    fdHave = s->len;
    fdCopy = 0;
    if (n > 0 && fdHave >= 2 * n)                       // A sector that reads differently each time: some copies of it.
    {
        static uint8_t turn;
        fdCopy = (turn++ % (fdHave / n)) * n;
        fdHave = n;
    }
    fdDue = fdNow() + wait + 44 * FD_BYTE;
    fdReads++;
    if (code == 0x05 || code == 0x09)
        fdPhase = FP_WRITE;
    else
    {
        bool deleted = (s->st2 & 0x40) != 0, want = code == 0x0C;
        if (deleted != want && (fdCmd[0] & 0x20))       // Skipped.
        {
            fdLeft = 0;
            fdSt2 |= 0;
        }
        else if (deleted != want)
            fdSt2 |= 0x40;
        fdPhase = FP_READ;
    }
}

static void CPC_HOT fdSectorEnd(void)
{
    uint8_t  code = fdCmd[0] & 0x1F;
    t_FdSec *s = &fdTr.s[fdSec];
    if (code == 0x05 || code == 0x09)
    {
        uint8_t *q = fdImg + fdTr.at + 0x18 + fdSec * 8;
        s->st1 = q[4] = 0;
        s->st2 = q[5] = code == 0x09 ? 0x40 : 0;
        fdDirty[fdTr.track >> 3] |= (uint8_t)(1 << (fdTr.track & 7));
        fdUnsaved = true;
        fdQuiet   = 0;
    }
    else
    {
        fdSt1 |= s->st1 & 0x25;
        fdSt2 |= s->st2 & 0x21;
        if (((s->st1 & 0x20) && code != 0x02) || (fdSt2 & 0x41))
        {
            fdResult((s->st1 & 0x20) || (fdSt2 & 1) ? 0x40 : fdCmd[4] == fdCmd[6] ? 0x40 : 0);
            if (!(s->st1 & 0x20) && fdCmd[4] == fdCmd[6])
                fdRes[1] |= 0x80;
            return;
        }
    }
    if (code == 0x02)
    {
        if (++fdSec >= fdCmd[6] || fdSec >= fdTr.n)
        {
            fdSt1 |= 0x80;
            fdResult(0x40);
            return;
        }
        fdCmd[4]++;
        fdSectorStart();
        return;
    }
    if (fdCmd[4] == fdCmd[6])
    {
        if ((fdCmd[0] & 0x80) && !(fdCmd[1] & 4))       // Both sides.
        {
            fdCmd[1] |= 4;
            fdCmd[3] ^= 1;
            fdCmd[4]  = 1;
            fdSectorStart();
            return;
        }
        fdSt1 |= 0x80;                                  // Nothing tells it to stop: the end of the cylinder.
        fdResult(0x40);
        return;
    }
    fdCmd[4]++;
    fdSectorStart();
}

static void fdFormat(void)                              // The track anew, if the image has the room.
{
    int      n = fdCmd[3], len = fdCmd[2] > 6 ? 0 : 128 << fdCmd[2];
    uint8_t *h = fdImg + fdTr.at;
    if (fdTr.at == 0 || n > 29 || 0x100u + (uint32_t)(n * len) > fdTr.size || fdTr.at + 0x100u + (uint32_t)(n * len) > fdSize)
    {
        fdSt1 = 0x02;
        fdResult(0x40);
        return;
    }
    memcpy(h, "Track-Info\r\n", 12);
    h[0x14] = fdCmd[2];
    h[0x15] = (uint8_t)n;
    h[0x16] = fdCmd[4];
    h[0x17] = fdCmd[5];
    for (int i = 0; i < n; i++)
    {
        memcpy(h + 0x18 + i * 8, fdFmt + i * 4, 4);
        h[0x1C + i * 8] = h[0x1D + i * 8] = 0;
        h[0x1E + i * 8] = (uint8_t)len;
        h[0x1F + i * 8] = (uint8_t)(len >> 8);
    }
    memset(h + 0x100, fdCmd[5], (size_t)(n * len));
    fdDirty[fdTr.track >> 3] |= (uint8_t)(1 << (fdTr.track & 7));
    fdUnsaved  = true;
    fdQuiet    = 0;
    fdTr.track = -1;
    fdResult(0);
}

static void CPC_HOT fdTick(void)                        // What time has done.
{
    uint32_t now = fdNow();
    if (fdSeeking && (int32_t)(now - fdSeekBy) >= 0)
        fdSeeking = false;
    if (fdPhase == FP_WAIT && (int32_t)(now - fdDue) >= 0)
    {
        if ((fdCmd[0] & 0x1F) == 0x0A && fdSec >= 0)
        {
            fdResult(0);
            memcpy(fdRes + 3, fdTr.s[fdSec].id, 4);
        }
        else
            fdResult(0x40);
    }
    if (fdPhase == FP_READ)
    {
        if (fdLeft == 0)
        {
            if ((int32_t)(now - fdDue) >= 0)
                fdSectorEnd();
        }
        else if ((int32_t)(now - fdDue) > 4 * FD_BYTE)  // Nobody took it.
        {
            fdSt1 |= 0x10;
            fdResult(0x40);
        }
    }
    else if (fdPhase == FP_WRITE)
    {
        if (fdLeft == 0)
        {
            if ((int32_t)(now - fdDue) >= 0)
                fdSectorEnd();
        }
        else if ((int32_t)(now - fdDue) > 4 * FD_BYTE)
        {
            fdSt1 |= 0x10;
            fdResult(0x40);
        }
    }
    else if (fdPhase == FP_FORMAT && fdLeft == 0 && (int32_t)(now - fdDue) >= 0)
        fdFormat();
}

static void fdCommand(void)
{
    uint8_t code = fdCmd[0] & 0x1F, us = fdCmd[1] & 3;
    bool    b = (us & 1) != 0, ready = !b && fdMotor && fdImg != NULL;      // Only US0 has a wire: 2 is A as well.
    fdN = 0;
    fdSt1 = fdSt2 = 0;
    switch (code)
    {
        case 0x03:                                      // SPECIFY
            fdStep  = (uint32_t)(16 - (fdCmd[1] >> 4)) * 2000u;
            fdPhase = FP_CMD;
            return;
        case 0x04:                                      // SENSE DRIVE
            fdRes[0] = (uint8_t)((fdCmd[1] & 7) | (ready ? 0x20 : 0) | (!b && fdCyl == 0 ? 0x10 : 0) | (!b && fdImg != NULL && fdSides == 2 ? 0x08 : 0) | (!b && (fdLock || fdImg == NULL) ? 0x40 : 0));
            fdResN   = 1;
            fdResAt  = 0;
            fdPhase  = FP_RESULT;
            return;
        case 0x07: case 0x0F:                           // RECALIBRATE, SEEK
        {
            int to = code == 0x07 ? 0 : fdCmd[2], by = to > fdCyl ? to - fdCyl : fdCyl - to;
            fdPhase = FP_CMD;
            if (!ready)
                fdSeekSt[b] = (uint8_t)(0x48 | (fdCmd[1] & 7));
            else
            {
                fdSeekSt[0] = (uint8_t)(0x20 | (fdCmd[1] & 7));
                fdCyl       = to;
            }
            fdSeeking = true;
            fdSeekBy  = fdNow() + (ready ? (fdFast() ? 200u : (uint32_t)by * fdStep) : 0) + 100;
            return;
        }
        case 0x08:                                      // SENSE INTERRUPT
            fdRes[0] = 0x80;
            fdResN   = 1;
            fdTick();
            for (int i = 0; i < 2; i++)
                if (fdSeekSt[i] != 0 && !fdSeeking)
                {
                    fdRes[0]    = fdSeekSt[i];
                    fdRes[1]    = i ? 0 : (uint8_t)fdCyl;
                    fdResN      = 2;
                    fdSeekSt[i] = 0;
                    break;
                }
            fdResAt = 0;
            fdPhase = FP_RESULT;
            return;
        case 0x02: case 0x05: case 0x06: case 0x09: case 0x0A: case 0x0C: case 0x0D:
            if (!ready)
            {
                fdResult(0x48);
                return;
            }
            if ((code == 0x05 || code == 0x09 || code == 0x0D) && fdLock)
            {
                fdSt1 = 0x02;
                fdResult(0x40);
                return;
            }
            fdSec = 0;
            if (code == 0x0A)                           // READ ID: the next one that comes.
            {
                uint32_t wait = 2 * FD_TURN * FD_BYTE;
                fdLoad(fdCyl, (fdCmd[1] >> 2) & 1);
                fdSec = -1;
                static uint8_t turn;
                turn++;
                for (int i = 0; i < fdTr.n; i++)
                {
                    uint32_t w = fdFast() ? (uint32_t)((i + fdTr.n - turn % fdTr.n) % fdTr.n) * 40 + 200 : fdTurnTo(fdTr.s[i].pos);
                    if (w < wait)
                    {
                        wait  = w;
                        fdSec = i;
                    }
                }
                if (fdSec < 0)
                    fdSt1 = 0x01;
                fdDue   = fdNow() + wait + 8 * FD_BYTE;
                fdPhase = FP_WAIT;
                return;
            }
            if (code == 0x0D)
            {
                fdLoad(fdCyl, (fdCmd[1] >> 2) & 1);
                fdLeft  = fdCmd[3] * 4;
                fdAt    = 0;
                fdDue   = fdNow() + fdTurnTo(0);
                fdPhase = FP_FORMAT;
                return;
            }
            fdSectorStart();
            return;
        default:
            fdRes[0] = 0x80;
            fdResN   = 1;
            fdResAt  = 0;
            fdPhase  = FP_RESULT;
            return;
    }
}

static uint8_t CPC_HOT fdStatus(void)                   // FB7E
{
    uint8_t v = 0;
    fdTick();
    if (fdSeeking)
        v |= (uint8_t)(1 << (fdSeekSt[1] ? 1 : 0));
    switch (fdPhase)
    {
        case FP_CMD:    v |= fdN > 0 ? 0x90 : 0x80; break;
        case FP_WAIT:   v |= 0x10; break;
        case FP_RESULT: v |= 0xD0; break;
        default:
            v |= fdPhase == FP_READ ? 0x70 : 0x30;
            if (fdLeft > 0 && (int32_t)(fdNow() - fdDue) >= 0)
                v |= 0x80;
            break;
    }
    return v;
}

static uint8_t CPC_HOT fdRead(void)                     // FB7F
{
    fdTick();
    if (fdPhase == FP_RESULT)
    {
        uint8_t v = fdRes[fdResAt];
        if (++fdResAt >= fdResN)
        {
            fdPhase = FP_CMD;
            fdN     = 0;
        }
        return v;
    }
    if (fdPhase != FP_READ || fdLeft == 0 || (int32_t)(fdNow() - fdDue) < 0)
        return 0xFF;
    uint8_t v = fdAt < fdHave ? fdImg[fdTr.s[fdSec].at + (uint32_t)(fdCopy + fdAt)] : fdTr.fill;
    fdAt++;
    fdDue += FD_BYTE;
    if (--fdLeft == 0)
        fdDue += 2 * FD_BYTE;                           // Its CRC.
    return v;
}

static void CPC_HOT fdWrite(uint8_t v)
{
    static const uint8_t need[32] = { 1, 1, 9, 3, 2, 9, 9, 2, 1, 9, 2, 1, 9, 6, 1, 3, 1, 9, 1, 1, 1, 1, 1, 1, 1, 9, 1, 1, 1, 9, 1, 1 };
    fdTick();
    if (fdPhase == FP_CMD)
    {
        if (fdN == 0)
            fdNeed = need[v & 0x1F];
        fdCmd[fdN++] = v;
        if (fdN >= fdNeed)
            fdCommand();
    }
    else if (fdPhase == FP_WRITE && fdLeft > 0 && (int32_t)(fdNow() - fdDue) >= 0)
    {
        if (fdAt < fdHave)
            fdImg[fdTr.s[fdSec].at + (uint32_t)(fdCopy + fdAt)] = v;
        fdAt++;
        fdDue += FD_BYTE;
        if (--fdLeft == 0)
            fdDue += 2 * FD_BYTE;
    }
    else if (fdPhase == FP_FORMAT && fdLeft > 0)
    {
        if (fdAt < (int)sizeof(fdFmt))
            fdFmt[fdAt] = v;
        fdAt++;
        if (--fdLeft == 0)
            fdDue = fdNow() + (fdFast() ? 1000 : FD_TURN * FD_BYTE);
    }
}

// ---------------------------------------------------------------------------
// The disk's directory: which program to start
// ---------------------------------------------------------------------------
typedef struct { char name[17]; bool hidden, com, titled; int score; } t_FdFile;
#define FD_FILES        64
static t_FdFile *fdFile;                                // FD_FILES of them (PSRAM).
static int       fdFiles;
static bool      fdPlus;                                // CP/M Plus is on it.
static bool      fdComs;                                // It has CP/M's programs, no CP/M and nothing for BASIC: fdFile has those.
static bool      fdCpm;                                 // Its first track starts CP/M or a program of its own.

static const uint8_t *fdSector(int cyl, uint8_t r)
{
    fdLoad(cyl, 0);
    for (int i = 0; i < fdTr.n; i++)
        if (fdTr.s[i].id[2] == r && fdTr.s[i].len >= 512)
            return fdImg + fdTr.s[i].at;
    return NULL;
}

static bool fdStarts(const char *name, const char *with)
{
    return strncmp(name, with, strlen(with)) == 0;
}

// As many letters as it has at the start of one of the title's words, 4 or more.
static int fdWord(const char *title, const char *name)
{
    for (const char *t = title; *t != 0 && *t != '('; t++)
        if (t == title || t[-1] == ' ' || t[-1] == '-')
        {
            int n = 0;
            while (name[n] != 0 && name[n] != '.' && (t[n] >= 'a' && t[n] <= 'z' ? t[n] - 32 : t[n]) == name[n])
                n++;
            if (n >= 4 && (name[n] == 0 || name[n] == '.'))
                return n;
        }
    return 0;
}

static void fdCatalogue(const char *title)              // title: the file's name; a program with its letters is the likelier.
{
    static const uint8_t first[3] = { 0xC1, 0x41, 0x01 }, track[3] = { 0, 2, 1 };
    fdFiles = 0;
    fdCpm   = fdPlus = fdComs = false;
    int runs = 0;
    if (fdImg == NULL)
        return;
    const uint8_t *boot = fdSector(0, 0x41);
    fdCpm = boot != NULL && !(boot[0] == boot[1] && boot[1] == boot[2] && boot[2] == boot[3]);
    // The format as AMSDOS finds it: from an ID of the first track.
    fdLoad(0, 0);
    int f = fdTr.n == 0 ? -1 : (fdTr.s[0].id[2] & 0xC0) == 0x40 ? 1 : (fdTr.s[0].id[2] & 0xC0) == 0xC0 ? 0 : 2;
    if (f < 0)
        return;
    for (int s = 0; s < 4; s++)
    {
        const uint8_t *d = fdSector(track[f], (uint8_t)(first[f] + s));
        for (int e = 0; d != NULL && e < 16; e++, d += 32)
        {
            char name[13];
            int  n = 0;
            bool ok = d[0] == 0 && d[12] == 0 && (d[1] & 0x7F) > ' ';
            for (int i = 1; i <= 11 && ok; i++)
            {
                char c = (char)(d[i] & 0x7F);
                if (i == 9 && (d[9] & 0x7F) != ' ')
                    name[n++] = '.';
                if (c < ' ' || c == 0x7F)
                    ok = false;
                else if (c != ' ')
                    name[n++] = c;
            }
            name[n] = 0;
            const char *x = strchr(name, '.');
            if (ok && x != NULL && strcmp(x, ".EMS") == 0)
                fdPlus = true;
            for (int i = 0; i < fdFiles && ok; i++)
                ok = strcmp(fdFile[i].name, name) != 0;
            if (!ok || fdFiles >= FD_FILES || (d[15] == 0 && d[16] == 0))
                continue;
            // Its first sector: AMSDOS's header says what it is. BASIC, or a program with a start, can be run.
            int            each = f == 2 ? 8 : 9, k = d[16] * 2, score = 0;
            const uint8_t *h = fdSector(track[f] + k / each, (uint8_t)(first[f] + k % each));
            unsigned       sum = 0;
            for (int i = 0; h != NULL && i < 67; i++)
                sum += h[i];
            bool head = sum != 0 && sum == (unsigned)(h[67] | (h[68] << 8)), usual = x == NULL || strcmp(x, ".BAS") == 0 || strcmp(x, ".BIN") == 0;
            if (h == NULL)
                continue;
            if (head && ((h[18] >> 1) & 7) == 0)
                score = usual ? 80 : 35;
            else if (head)
                score = (h[26] | h[27]) != 0 ? (usual ? 60 : 32) : !usual ? 0 : x == NULL ? 12 : 6;
            else if (h[0] >= '0' && h[0] <= '9' && x != NULL && strcmp(x, ".BAS") == 0)
                score = 70;                             // BASIC as text.
            if (head && ((h[18] >> 1) & 7) == 0 && (h[24] | (h[25] << 8)) < 8)
                score = 0;                              // A BASIC program with nothing in it.
            bool com = score == 0 && !head && x != NULL && strcmp(x, ".COM") == 0;
            if (score == 0 && !com)
                continue;
            runs += !com;
            if (head && ((h[18] >> 1) & 7) != 0 && h[22] >= 0xC0)
                score -= 20;                            // It goes into the screen: a picture, mostly.
            else if (x != NULL && strcmp(x, ".BAS") == 0)
                score += 2;                             // AMSDOS's own order: none (below), .BAS, .BIN.
            if (d[10] & 0x80)
                score -= 30;
            if ((fdStarts(name, "DISC") || fdStarts(name, "DISK")) && !(name[4] >= '2' && name[4] <= '9'))
                score += name[4] == 0 || name[4] == '.' || name[4] == '1' ? 50 : 40;
            if (fdStarts(name, "MENU"))
                score += 12;
            if (fdStarts(name, "464"))                  // The same for the other machine.
                score -= 5;
            int  same = 0, at = 0;
            for (int i = 0, k = 0; name[i] != 0 && name[i] != '.'; i++, same++)
            {
                while (title[k] != 0 && title[k] != '(' && (title[k] >= 'a' ? title[k] - 32 : title[k]) != name[i])
                    k++;
                if (title[k] == 0 || title[k] == '(')
                    break;
                if (name[i] >= '0' && name[i] <= '9' && k > at && (title[k - 1] == 'v' || title[k - 1] == '.')) // "HERCULE2" is not "Hercule v2.0".
                    break;
                if (i == 0 && k != 0)
                    break;
                at = ++k;
            }
            int word = same >= 3 || !usual ? 0 : fdWord(title, name);
            score += word * 5;
            score += same >= 3 ? 6 * same + (name[same] == 0 || name[same] == '.' ? 4 : 0) + (x == NULL ? 3 : 0) : 0;
            if (name[0] == '-' || name[0] == '!')
                score += 20;
            strcpy(fdFile[fdFiles].name, name);
            fdFile[fdFiles].hidden = (d[10] & 0x80) != 0;
            fdFile[fdFiles].score  = com ? 0 : score > 1 ? score : 1;
            fdFile[fdFiles].com    = com;
            fdFile[fdFiles].titled = same >= 3 || word != 0;
            fdFiles++;
        }
    }
    fdComs = runs == 0 && fdFiles > 0 && !fdCpm;
    if (!fdComs)
    {
        int n = 0;
        for (int i = 0; i < fdFiles; i++)
            if (!fdFile[i].com)
                fdFile[n++] = fdFile[i];
        fdFiles = n;
    }
    for (int i = 0; i < fdFiles; i++)                   // A loader has the rest of it in a .BIN of its name.
    {
        const char *x = strchr(fdFile[i].name, '.');
        for (int k = 0; k < fdFiles && x != NULL && !fdFile[i].titled && !fdStarts(fdFile[i].name, "LOAD") && strcmp(x, ".BAS") == 0; k++)
            if (k != i && strncmp(fdFile[i].name, fdFile[k].name, (size_t)(x - fdFile[i].name)) == 0 && strcmp(fdFile[k].name + (x - fdFile[i].name), ".BIN") == 0)
                fdFile[i].score += 3;
    }
    for (int i = 1; i < fdFiles; i++)                   // The likeliest first.
        for (int k = i; k > 0 && fdFile[k].score > fdFile[k - 1].score; k--)
        {
            t_FdFile t = fdFile[k];
            fdFile[k]     = fdFile[k - 1];
            fdFile[k - 1] = t;
        }
}
