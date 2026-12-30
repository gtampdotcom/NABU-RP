// NabuM2.c - the TRS-80 Model II (Tandy, 1979) for the NABU picoZ80 (trs80m2.c: its plugin).
//   A Z80 at 4 MHz with 64K, its CTC, SIO, DMA and PIO with their interrupts, the FD1791 with an 8" drive by the byte as the disk
//   turns (.imd, or 256256 bytes of 26 x 128), the 6845's 80 columns, the keyboard by its codes. FujiNet is at the serial port A.
//   Not here: a second drive, the hard disk, a printer, the Model 16's 68000, reading a track raw.
//   What it does is from its ROM, from MAME's src/mame/trs/trs80m2.cpp (BSD-3-Clause; Curt Coder), Zilog's and Western Digital's data
//   sheets, and from fujinet-lib's bus/model2.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp_fw.h"

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#include "NabuPic.inl"
#include "NabuZip.inl"

#if defined(__arm__)
#define M_HOT           __attribute__((section(".time_critical.m2")))
#else
#define M_HOT
#endif
#define BOX_HOT         M_HOT
#include "../napp_box.inl"
#include "../napp_text80.inl"

static uint8_t   mRom[0x800], mFont[0x800], mRam[0x10000], mVram[0x800], mNone[0x800];
static uint8_t  *mGet[32], *mPut[32];                   // By 2K; NULL: not written.
static uint8_t   mBank, mCrt[32], mCrtAt;               // mBank: port FF.
static bool      mBoot, mOn, mOwn;                      // mBoot: the ROM is there. mOwn: our own CP/M (NabuM2Cpm.inl).
static uint32_t  mNow, mFrames;                         // Cycles: the start of what runs now (z.t from there).

static uint8_t mAck(void);
static void    mReti(void);
static void    mTrap(void);
static uint8_t mIn(uint16_t port);
static void    mOut(uint16_t port, uint8_t v);
static inline void M_HOT mWr(uint16_t a, uint8_t v)
{
    uint8_t *p = mPut[a >> 11];
    if (p != NULL)
        p[a & 0x7FF] = v;
}
#define Z_HOT           M_HOT
#define ZGET(a)         (mGet[(uint16_t)(a) >> 11][(a) & 0x7FF])
#define ZPUT(a, v)      mWr(a, v)
#define ZIN(p)          (z.t += 4, mIn(p))
#define ZOUT(p, v)      (z.t += 4, mOut(p, v))
#define ZACK()          mAck()
#define ZRETI()         mReti()
#define ZTRAP(op)       mTrap()
#define ZM1             0
#include "../fujinet/FcZ80.inl"

static inline uint32_t mTime(void)      { return mNow + (uint32_t)z.t; }

static void mMaps(void)
{
    for (int i = 0; i < 32; i++)
    {
        bool there = i < 16 || (mBank & 15) == 1;
        mGet[i] = there ? mRam + i * 0x800 : mNone;
        mPut[i] = there ? mRam + i * 0x800 : NULL;
    }
    if (mBoot)
        mGet[0] = mRom;
    if (mBank & 0x80)
        mGet[31] = mPut[31] = mVram;
}

// ---------------------------------------------------------------------------
// The interrupts, first the most important: the CTC's four, the SIO, the DMA, the PIO's two
// ---------------------------------------------------------------------------
enum { I_CTC = 0, I_SIO = 4, I_DMA = 5, I_PIO = 6 };
static uint8_t iWant, iIn;                              // Wanted; being served, until its RETI.

static void M_HOT iLine(void)
{
    uint8_t w = iWant & (uint8_t)-iWant;
    z.irq = w != 0 && (iIn == 0 || w < (iIn & (uint8_t)-iIn));
}
static void iSet(int n, bool on)
{
    if (on)
        iWant |= (uint8_t)(1 << n);
    else
        iWant &= (uint8_t)~(1 << n);
    iLine();
}
static void mReti(void)
{
    iIn &= (uint8_t)(iIn - 1);
    iLine();
}

// ---------------------------------------------------------------------------
// The CTC: 0 to 2 count 2 MHz or the processor's clock, 3 the keyboard's keys
// ---------------------------------------------------------------------------
static struct { uint8_t ctl, tc; bool next, on; uint32_t at, turn; int left; } cCh[4];
static uint8_t cVec;

static void cStart(int n)
{
    uint32_t tc = cCh[n].tc != 0 ? cCh[n].tc : 256;
    cCh[n].on   = true;
    cCh[n].left = (int)tc;
    cCh[n].turn = tc * (cCh[n].ctl & 0x40 ? 2u : cCh[n].ctl & 0x20 ? 256u : 16u);
    cCh[n].at   = mTime() + cCh[n].turn;
}

static void cWrite(int n, uint8_t v)
{
    if (cCh[n].next)
    {
        cCh[n].tc   = v;
        cCh[n].next = false;
        if (!cCh[n].on || (cCh[n].ctl & 2))
            cStart(n);
        cCh[n].ctl &= 0xFD;
        return;
    }
    if (!(v & 1))
    {
        if (n == 0)
            cVec = v & 0xF8;
        return;
    }
    cCh[n].ctl  = v;
    cCh[n].next = (v & 4) != 0;
    if (v & 2)
        cCh[n].on = false;
    if (!(v & 0x80))
        iSet(I_CTC + n, false);
}

static uint8_t cRead(int n)
{
    if (!cCh[n].on || (n == 3 && (cCh[n].ctl & 0x40)))
        return (uint8_t)(cCh[n].on ? cCh[n].left : cCh[n].tc);
    uint32_t one = cCh[n].ctl & 0x40 ? 2 : cCh[n].ctl & 0x20 ? 256 : 16;
    return (uint8_t)((cCh[n].at - mTime() + one - 1) / one);
}

static void cEdge(bool up)                              // The keyboard's line to channel 3.
{
    if (!cCh[3].on || !(cCh[3].ctl & 0x40) || up != ((cCh[3].ctl & 0x10) != 0) || --cCh[3].left > 0)
        return;
    cCh[3].left = cCh[3].tc != 0 ? cCh[3].tc : 256;
    if (cCh[3].ctl & 0x80)
        iSet(I_CTC + 3, true);
}

static void M_HOT cStep(uint32_t now)
{
    for (int n = 0; n < 4; n++)
    {
        if (!cCh[n].on || (n == 3 && (cCh[n].ctl & 0x40)) || (int32_t)(now - cCh[n].at) < 0)
            continue;
        cCh[n].at += ((now - cCh[n].at) / cCh[n].turn + 1) * cCh[n].turn;
        if (cCh[n].ctl & 0x80)
            iSet(I_CTC + n, true);
    }
}

// ---------------------------------------------------------------------------
// The SIO: A is FujiNet's, by its rate; nothing is at B
// ---------------------------------------------------------------------------
static struct { uint8_t wr[8], at; uint8_t rx; bool have, first, txWant; uint32_t rxAt, txAt; } sCh[2];

static uint32_t sByte(int n)                            // A byte's cycles, by the CTC's channel.
{
    static const uint8_t  by[4] = { 1, 16, 32, 64 };
    uint32_t c = cCh[n == 0 ? 0 : 2].on ? cCh[n == 0 ? 0 : 2].turn : 416;
    return c * by[sCh[n].wr[4] >> 6] * 10;
}

static bool sRx(int n)      { return sCh[n].have && ((sCh[n].wr[1] >> 3 & 3) > 1 || ((sCh[n].wr[1] >> 3 & 3) == 1 && sCh[n].first)); }
static void sLine(void)     { iSet(I_SIO, sRx(0) || sRx(1) || (sCh[0].txWant && (sCh[0].wr[1] & 2)) || (sCh[1].txWant && (sCh[1].wr[1] & 2))); }

static uint8_t sVector(void)
{
    uint8_t v = sCh[1].wr[2];
    if (!(sCh[1].wr[1] & 4))
        return v;
    int why = sRx(0) ? 6 : sCh[0].txWant && (sCh[0].wr[1] & 2) ? 4 : sRx(1) ? 2 : sCh[1].txWant && (sCh[1].wr[1] & 2) ? 0 : 3;
    return (uint8_t)((v & 0xF1) | why << 1);
}

static void M_HOT sStep(uint32_t now)
{
    if (!sCh[0].have && (sCh[0].wr[3] & 1) && (int32_t)(now - sCh[0].rxAt) >= 0 && bsHas())
    {
        sCh[0].rx   = (uint8_t)bsGet();
        sCh[0].have = true;
        sCh[0].rxAt = now + sByte(0);
        sLine();
    }
    for (int n = 0; n < 2; n++)
        if (sCh[n].txAt != 0 && (int32_t)(now - sCh[n].txAt) >= 0)
        {
            sCh[n].txAt   = 0;
            sCh[n].txWant = true;
            sLine();
        }
}

static uint8_t M_HOT sRead(int reg)
{
    int     n = reg & 1;
    uint8_t v = 0;
    sStep(mTime());
    if (!(reg & 2))
    {
        v = sCh[n].rx;
        sCh[n].have = sCh[n].first = false;
        sLine();
        return v;
    }
    int r = sCh[n].at;
    sCh[n].at = 0;
    if (r == 0)
        return (uint8_t)((sCh[n].have ? 1 : 0) | (n == 0 && (iWant & 1 << I_SIO) ? 2 : 0) | (sCh[n].txAt == 0 ? 4 : 0) | (n == 0 ? 0x28 : 0));
    if (r == 1)
        return sCh[n].txAt == 0 ? 1 : 0;
    return r == 2 && n == 1 ? sVector() : 0;
}

static void M_HOT sWrite(int reg, uint8_t v)
{
    int n = reg & 1;
    sStep(mTime());
    if (!(reg & 2))
    {
        sCh[n].txAt   = (mTime() + sByte(n)) | 1;
        sCh[n].txWant = false;
        if (n == 0)
            bsPut(v);
        sLine();
        return;
    }
    if (sCh[n].at != 0)
    {
        sCh[n].wr[sCh[n].at] = v;
        sCh[n].at = 0;
        sLine();
        return;
    }
    sCh[n].at = v & 7;
    switch (v >> 3 & 7)
    {
    case 3:
        memset(sCh[n].wr, 0, sizeof(sCh[n].wr));
        sCh[n].have = sCh[n].txWant = sCh[n].first = false;
        sCh[n].txAt = 0;
        break;
    case 4: sCh[n].first = true; break;
    case 5: sCh[n].txWant = false; break;
    case 7:
        if (n == 0)
            mReti();
        break;
    }
    sLine();
}

// ---------------------------------------------------------------------------
// The PIO: A has the disk controller's INTRQ (bit 0) and the printer's lines; nobody is at B
// ---------------------------------------------------------------------------
static struct { uint8_t mode, dir, vec, ctl, mask, out; bool wDir, wMask, was; } pCh[2];
static bool    fIntrq;
static uint8_t pLines(void);

static void pCheck(void)                                // Mode 3, when a line has changed: do those that count say so?
{
    if (pCh[0].mode != 3)
        return;
    uint8_t in = (uint8_t)((pLines() & pCh[0].dir) | (pCh[0].out & ~pCh[0].dir)), care = (uint8_t)~pCh[0].mask;
    in = (uint8_t)((pCh[0].ctl & 0x20 ? in : ~in) & care);
    bool now = care != 0 && (pCh[0].ctl & 0x40 ? in == care : in != 0);
    if (now && !pCh[0].was && (pCh[0].ctl & 0x80))
        iSet(I_PIO, true);
    pCh[0].was = now;
}

static void fIrq(bool on)
{
    if (fIntrq != on)
    {
        fIntrq = on;
        pCheck();
    }
}

static uint8_t pRead(int reg)
{
    if (reg != 0)
        return reg == 1 ? pCh[1].out : 0xFF;
    return pCh[0].mode == 3 ? (uint8_t)((pLines() & pCh[0].dir) | (pCh[0].out & ~pCh[0].dir)) : pCh[0].mode == 0 ? pCh[0].out : pLines();
}

static void pWrite(int reg, uint8_t v)
{
    int n = reg & 1;
    if (!(reg & 2))
        pCh[n].out = v;
    else if (pCh[n].wDir)
        pCh[n].dir = v, pCh[n].wDir = false;
    else if (pCh[n].wMask)
        pCh[n].mask = v, pCh[n].wMask = false;
    else if (!(v & 1))
        pCh[n].vec = v;
    else if ((v & 15) == 15)
        pCh[n].mode = v >> 6, pCh[n].wDir = v >> 6 == 3;
    else if ((v & 15) == 7)
    {
        pCh[n].ctl   = v;
        pCh[n].wMask = (v & 0x10) != 0;
        pCh[n].was   = false;
        iSet(I_PIO + n, false);
    }
    else if ((v & 15) == 3)
        pCh[n].ctl = (uint8_t)((pCh[n].ctl & 0x7F) | (v & 0x80));
}

// ---------------------------------------------------------------------------
// The disk: an 8" drive, 360 rpm. A track: its sectors as the .imd has them.
// ---------------------------------------------------------------------------
#define D_TRACKS        160                             // Two sides of 80.
#define D_SECS          32
#define D_ROOM          0x138000u
#define D_BAD           2                               // A sector's flags: 1 deleted, 2 its checksum is wrong, 4 it has no data.
typedef struct { uint8_t c, h, r, f; } t_Sec;
typedef struct { uint32_t at; uint8_t n, mode, size, spare; t_Sec s[D_SECS]; } t_Track;
static t_Track __attribute__((section(".psram.m2t"))) dTrack[D_TRACKS];
static uint8_t __attribute__((section(".psram.m2r"))) dRaw[10500];      // A track that is formatted.
static struct
{
    uint8_t *d;
    uint32_t used;                                      // Of D_ROOM.
    bool     in, two, raw;                              // two: it has a second side. raw: no .imd, 26 x 128.
    uint16_t dirty;                                     // Pictures until it is written.
    char     path[128];
} dD;

enum { F_IDLE, F_STEP, F_FIND, F_READ, F_WAIT, F_WRITE, F_TAIL, F_NONE, F_ADDR, F_INDEX, F_FORMAT };
static struct
{
    uint8_t  track, sector, data, status, cmd, head;    // head: where the drive's is.
    uint8_t  sel;                                       // Port EF: 40h side 0, 80h MFM.
    uint8_t  how;
    bool     one, drq, busy;                            // one: status is of a command that moves the head.
    int8_t   dir;
    uint32_t at;
    uint8_t *p;
    t_Sec   *s;
    int      n, len;
    uint8_t  id[6];
} f;

static bool     fReady(void)    { return dD.in && !(f.sel & 1); }
static uint32_t fOne(void)      { return f.sel & 0x80 ? 64 : 128; }     // A byte's cycles.
static uint32_t fTurn(void)     { return f.sel & 0x80 ? 10416 : 5208; } // A turn's bytes.
static t_Track *fUnder(void)
{
    int side = f.sel & 0x40 ? 0 : 1, t = f.head * 2 + side;
    return fReady() && t < D_TRACKS && dTrack[t].n != 0 && (dTrack[t].mode < 3) == ((f.sel & 0x80) == 0) ? &dTrack[t] : NULL;
}
static uint8_t pLines(void)     // Disk's INTRQ, 0 of two sides, 0 changed; no printer: busy.
{
    return (uint8_t)((fIntrq ? 1 : 0) | (dD.in && dD.two && !(f.sel & 1) ? 0 : 2) | 4 | 0x80 | 0x40);
}

static void fEnd(uint8_t status)
{
    f.status |= status;
    f.busy = f.drq = false;
    f.how  = F_IDLE;
    fIrq(true);
}

// How long until the next header that will do passes; its sector in f.s. Of r: -1 any.
static bool fFind(int r)
{
    t_Track *t = fUnder();
    uint32_t turn = fTurn(), at = mTime() / fOne() % turn, best = 0xFFFFFFFFu;
    f.s = NULL;
    for (int i = 0; t != NULL && i < t->n; i++)
    {
        if (r >= 0 && (t->s[i].r != r || t->s[i].c != f.track || ((f.cmd & 2) && (t->s[i].h & 1) != (f.cmd >> 3 & 1))))
            continue;
        uint32_t to = (80 + (uint32_t)i * (turn - 160) / t->n + turn - at) % turn;
        if (to < best)
        {
            best = to;
            f.s  = &t->s[i];
            f.p  = dD.d + t->at + ((uint32_t)i << (7 + t->size));
            f.len = 128 << t->size;
            f.id[0] = f.s->c, f.id[1] = f.s->h, f.id[2] = f.s->r, f.id[3] = t->size, f.id[4] = f.id[5] = 0;
        }
    }
    f.at = mTime() + (f.s != NULL ? best : turn * 5) * fOne();
    return f.s != NULL;
}

static void fCommand(uint8_t c)
{
    if ((c & 0xF0) == 0xD0)
    {
        bool was = f.busy;
        f.busy = f.drq = false;
        f.how  = F_IDLE;
        if (!was)
            f.one = true, f.status = 0;
        if (c & 15)
            fIrq(true);
        return;
    }
    if (f.busy)
        return;
    f.cmd    = c;
    f.busy   = true;
    f.drq    = false;
    f.status = 0;
    f.n      = 0;
    f.one    = c < 0x80;
    fIrq(false);
    if (c < 0x80)
    {
        static const uint8_t ms[4] = { 3, 6, 10, 15 };
        int steps = 1, from = f.head;
        if (c < 0x10)
        {
            f.track = 0;
            f.dir   = -1;
            steps   = f.head;
            f.head  = f.sel & 1 ? f.head : 0;
        }
        else if (c < 0x20)
        {
            f.dir  = f.data < f.track ? -1 : 1;
            steps  = f.data < f.track ? f.track - f.data : f.data - f.track;
            f.track = f.data;
        }
        else
        {
            if (c >= 0x40)
                f.dir = c >= 0x60 ? -1 : 1;
            if (c & 0x10)
                f.track = (uint8_t)(f.track + f.dir);
        }
        if (c >= 0x10 && !(f.sel & 1))
        {
            int to = from + f.dir * steps;
            f.head = (uint8_t)(to < 0 ? 0 : to > 79 ? 79 : to);
        }
        f.how = F_STEP;
        f.at  = mTime() + 200 + (uint32_t)(steps * ms[c & 3] + (c & 4 ? 15 : 0)) * 4000;
        return;
    }
    if (!fReady())
    {
        fEnd(0);
        return;
    }
    f.how = c < 0xC0 ? F_FIND : c < 0xE0 ? F_ADDR : c < 0xF0 ? F_NONE : F_INDEX;
    if (f.how == F_INDEX)
    {
        uint32_t turn = fTurn();
        f.drq = true;
        f.at  = mTime() + (turn - mTime() / fOne() % turn) * fOne();
        return;
    }
    if (!fFind(c < 0xC0 ? f.sector : -1))
        f.how = F_NONE;
    if ((c & 4) && f.how != F_NONE)                     // The head's 15 ms: what passes in them is missed.
    {
        uint32_t at = f.at, turn = fTurn() * fOne();
        while (at - mTime() < 60000)
            at += turn;
        f.at = at;
    }
    f.at += 7 * fOne();
}

static void fFormat(void)                               // The track that was written becomes its sectors.
{
    int      side = f.sel & 0x40 ? 0 : 1, t = f.head * 2 + side, n = f.n;
    bool     fm = (f.sel & 0x80) == 0;
    t_Track  k, *to = &dTrack[t];
    uint32_t most = 0, at;
    if (t >= D_TRACKS)
        return;
    for (int i = 0; i < to->n; i++)
        most += 128u << to->size;
    memset(&k, 0, sizeof(k));
    k.mode = fm ? 0 : 3;
    for (int pass = 0; pass < 2; pass++)
    {
        int s = -1;
        for (int i = 1; i < n - 6; i++)
        {
            bool mark = fm || dRaw[i - 1] == 0xF5;
            if (mark && dRaw[i] == 0xFE && dRaw[i + 5] == 0xF7 && s + 1 < D_SECS)
            {
                s++;
                k.s[s].c = dRaw[i + 1], k.s[s].h = dRaw[i + 2], k.s[s].r = dRaw[i + 3], k.s[s].f = 0;
                k.size   = dRaw[i + 4] & 3;
                k.n      = (uint8_t)(s + 1);
                i += 5;
            }
            else if (mark && s >= 0 && dRaw[i] >= 0xF8 && dRaw[i] <= 0xFB)
            {
                int len = 128 << k.size;
                if (i + 1 + len > n)
                    break;
                if (pass == 1)
                {
                    memcpy(dD.d + k.at + (uint32_t)s * len, dRaw + i + 1, (size_t)len);
                    k.s[s].f = dRaw[i] == 0xF8 ? 1 : 0;
                }
                i += len;
            }
        }
        if (pass == 0)
        {
            uint32_t need = (uint32_t)k.n << (7 + k.size);
            at = need <= most ? to->at : dD.used;
            if (at + need > D_ROOM)
                return;
            if (at == dD.used)
                dD.used += need;
            k.at = at;
        }
    }
    if (dD.raw && (k.n != 26 || k.size != 0 || !fm))    // Its file has no room for that.
        return;
    *to = k;
    if (side != 0 && k.n != 0)
        dD.two = true;
    dD.dirty = 180;
}

static void M_HOT fStep(uint32_t now)
{
    while (f.how != F_IDLE && (int32_t)(now - f.at) >= 0)
    {
        uint32_t one = fOne();
        switch (f.how)
        {
        case F_STEP:
        {
            t_Track *t = fUnder();
            fEnd((f.cmd & 4) && (t == NULL || t->s[0].c != f.track) ? 0x10 : 0);
            break;
        }
        case F_NONE: fEnd(0x10); break;
        case F_FIND:
            if (f.s->f & 4)                             // A header without data.
            {
                f.how = F_NONE;
                f.at += fTurn() * one * 4;
                break;
            }
            if (f.cmd & 0x20)
            {
                f.how  = F_WAIT;
                f.drq  = true;
                f.at  += (one == 128 ? 11 : 22) * one;
                break;
            }
            f.how  = F_READ;
            f.at  += (one == 128 ? 18 : 38) * one;
            f.status |= f.s->f & 1 ? 0x20 : 0;
            break;
        case F_ADDR:
        {
            uint16_t c = one == 128 ? 0xEF21 : 0xB230;  // The checksum so far: FEh, of MFM its three A1h before it.
            for (int i = 0; i < 4; i++)
            {
                c ^= (uint16_t)(f.id[i] << 8);
                for (int k = 0; k < 8; k++)
                    c = (uint16_t)(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1);
            }
            f.id[4]  = (uint8_t)(c >> 8), f.id[5] = (uint8_t)c;
            f.p      = f.id;
            f.len    = 6;
            f.sector = f.id[0];
            f.how    = F_READ;
            break;
        }
        case F_READ:
            if (f.drq)
                f.status |= 4;
            f.data = f.p[f.n++];
            f.drq  = true;
            f.at  += one;
            if (f.n >= f.len)
                f.how = F_TAIL, f.at += one;
            break;
        case F_WAIT:
            if (f.drq)                                  // Nothing to write in time.
            {
                fEnd(4);
                break;
            }
            f.how  = F_WRITE;
            f.at  += (one == 128 ? 7 : 16) * one;
            break;
        case F_WRITE:
            if (f.drq)
                f.status |= 4, f.data = 0;
            f.p[f.n++] = f.data;
            f.drq      = f.n < f.len;
            f.at      += one;
            if (!f.drq)
            {
                f.s->f   = (uint8_t)(f.cmd & 1);
                dD.dirty = 180;
                f.how    = F_TAIL;
                f.at    += 2 * one;
            }
            break;
        case F_TAIL:                                    // Its checksum has passed. DRQ stays: the last byte can yet be read.
        {
            bool last = f.drq;
            if (f.cmd < 0xC0 && (f.cmd & 0x10) && !(f.s->f & D_BAD))
            {
                f.sector++;
                f.n = 0;
                f.how = fFind(f.sector) ? F_FIND : F_NONE;
                f.at += 7 * one;
                break;
            }
            fEnd(f.cmd < 0xA0 && (f.s->f & D_BAD) ? 8 : 0);
            f.drq = last;
            break;
        }
        case F_INDEX:
            if (f.drq)
            {
                fEnd(4);
                break;
            }
            f.how = F_FORMAT;
            break;
        case F_FORMAT:
            if (f.drq)
                f.status |= 4, f.data = 0;
            if (f.n < (int)sizeof(dRaw))
                dRaw[f.n++] = f.data;
            f.drq = true;
            f.at += one;
            if (f.n >= (int)fTurn())
            {
                fFormat();
                fEnd(0);
            }
            break;
        }
    }
}

static uint8_t M_HOT fRead(int reg)
{
    fStep(mTime());
    switch (reg & 3)
    {
    case 1: return f.track;
    case 2: return f.sector;
    case 3:
        f.drq = false;
        return f.data;
    }
    uint8_t v = (uint8_t)(f.status | (f.busy ? 1 : 0) | (fReady() ? 0 : 0x80));
    if (f.one)
        v |= (uint8_t)((f.head == 0 && !(f.sel & 1) ? 4 : 0) | (fReady() && mTime() / 128 % 5208 < 53 ? 2 : 0) | (f.cmd & 8 ? 0x20 : 0));
    else
        v |= f.drq ? 2 : 0;
    fIrq(false);
    return v;
}

static void M_HOT fWrite(int reg, uint8_t v)
{
    fStep(mTime());
    switch (reg & 3)
    {
    case 0: fCommand(v); break;
    case 1: f.track = v; break;
    case 2: f.sector = v; break;
    case 3: f.data = v; f.drq = false; break;
    }
}

// ---------------------------------------------------------------------------
// The DMA; the disk's DRQ is its RDY
// ---------------------------------------------------------------------------
static struct
{
    uint8_t  wr[7], icb, vec, mask, match, read, status;
    uint8_t  todo[8], at, n;                            // Registers that follow: which.
    uint16_t a, b, len, ca, cb, count;
    bool     on, force, irq;
    uint8_t  got[7], gotN, gotAt;
} a;
enum { A_AL, A_AH, A_BL, A_BH, A_LL, A_LH, A_AT, A_BT, A_MASK, A_MATCH, A_ICB, A_PULSE, A_VEC, A_READ };

static void aAsk(uint8_t which)     { if (a.n < 8) a.todo[a.n++] = which; }
static void aLoad(void)             { a.ca = a.a; a.cb = a.b; a.count = 0; }

static uint8_t aState(void)          { return (uint8_t)((a.status & 0xFD) | (f.drq == ((a.wr[5] & 8) != 0) ? 0 : 2) | 0xC0); }

static void aIrq(uint8_t why)
{
    if (!a.irq)
        return;
    if (a.icb & 0x20)
        a.vec = (uint8_t)((a.vec & 0xF9) | why << 1);
    a.status &= 0xF7;
    iSet(I_DMA, true);
}

static uint8_t aRead(void)
{
    if (a.gotAt < a.gotN)
        return a.got[a.gotAt++];
    return aState();
}

static void aCommand(uint8_t v)
{
    switch (v)
    {
    case 0xC3: a.on = a.irq = a.force = false; a.status = 0x3A; a.gotN = a.gotAt = 0; memset(a.wr, 0, sizeof(a.wr)); a.n = a.at = 0; iSet(I_DMA, false); break;
    case 0xC7: case 0xCB: break;
    case 0xCF: aLoad(); a.force = false; a.status |= 0x30; break;
    case 0xD3: a.count = 0; a.status |= 0x30; break;
    case 0xAF: a.irq = false; break;
    case 0xAB: a.irq = true; break;
    case 0xA3: a.irq = a.force = false; iSet(I_DMA, false); break;
    case 0xB7: a.on = true; break;
    case 0xBF: a.got[0] = aState(); a.gotN = 1; a.gotAt = 0; break;
    case 0x8B: a.status |= 0x30; break;
    case 0xA7:
    {
        uint8_t all[7] = { aState(), (uint8_t)a.count, (uint8_t)(a.count >> 8), (uint8_t)a.ca, (uint8_t)(a.ca >> 8), (uint8_t)a.cb, (uint8_t)(a.cb >> 8) };
        a.gotN = a.gotAt = 0;
        for (int i = 0; i < 7; i++)
            if (a.read >> i & 1)
                a.got[a.gotN++] = all[i];
        break;
    }
    case 0xB3: a.force = true; break;
    case 0x87: a.on = true; break;
    case 0x83: a.on = false; break;
    case 0xBB: aAsk(A_READ); break;
    }
}

static void aWrite(uint8_t v)
{
    if (a.at < a.n)
    {
        switch (a.todo[a.at++])
        {
        case A_AL: a.a = (uint16_t)((a.a & 0xFF00) | v); break;
        case A_AH: a.a = (uint16_t)((a.a & 0xFF) | v << 8); break;
        case A_BL: a.b = (uint16_t)((a.b & 0xFF00) | v); break;
        case A_BH: a.b = (uint16_t)((a.b & 0xFF) | v << 8); break;
        case A_LL: a.len = (uint16_t)((a.len & 0xFF00) | v); break;
        case A_LH: a.len = (uint16_t)((a.len & 0xFF) | v << 8); break;
        case A_MASK: a.mask = v; break;
        case A_MATCH: a.match = v; break;
        case A_ICB:
            a.icb = v;
            if (v & 8)
                aAsk(A_PULSE);
            if (v & 0x10)
                aAsk(A_VEC);
            break;
        case A_VEC: a.vec = v; break;
        case A_READ: a.read = v & 0x7F; break;
        }
        return;
    }
    a.at = a.n = 0;
    if (!(v & 0x80))
    {
        if (v & 3)
        {
            a.wr[0] = v;
            for (int i = 0; i < 4; i++)
                if (v & 8 << i)
                    aAsk((uint8_t)(i == 0 ? A_AL : i == 1 ? A_AH : i == 2 ? A_LL : A_LH));
        }
        else
        {
            a.wr[v & 4 ? 1 : 2] = v;
            if (v & 0x40)
                aAsk(v & 4 ? A_AT : A_BT);
        }
    }
    else if ((v & 3) == 0)
    {
        a.wr[3] = v;
        a.irq   = a.irq || (v & 0x20);
        if (v & 8)
            aAsk(A_MASK);
        if (v & 0x10)
            aAsk(A_MATCH);
        if (v & 0x40)
            a.on = true;
    }
    else if ((v & 3) == 1)
    {
        a.wr[4] = v;
        if (v & 4)
            aAsk(A_BL);
        if (v & 8)
            aAsk(A_BH);
        if (v & 0x10)
            aAsk(A_ICB);
    }
    else if ((v & 7) == 2)
        a.wr[5] = v;
    else if ((v & 3) == 3)
        aCommand(v);
}

static void M_HOT aRun(int32_t until)                   // As long as RDY is there; the processor waits.
{
    while (a.on && z.t < until)
    {
        bool ready = a.force || (f.drq == ((a.wr[5] & 8) != 0));
        if (!ready)
        {
            if ((a.wr[4] & 0x60) == 0x20)               // Continuous: the bus is kept.
            {
                z.t += 8;
                fStep(mTime());
                continue;
            }
            return;
        }
        bool     ab = (a.wr[0] & 4) != 0;
        uint8_t  from = a.wr[ab ? 1 : 2], to = a.wr[ab ? 2 : 1];
        uint16_t src = ab ? a.ca : a.cb, dst = ab ? a.cb : a.ca;
        uint8_t  v = from & 8 ? mIn(src) : ZGET(src);
        if (a.wr[0] & 1)
        {
            if (to & 8)
                mOut(dst, v);
            else
                mWr(dst, v);
        }
        z.t += 7;
        a.ca = (uint16_t)(a.ca + (a.wr[1] & 0x20 ? 0 : a.wr[1] & 0x10 ? 1 : -1));
        a.cb = (uint16_t)(a.cb + (a.wr[2] & 0x20 ? 0 : a.wr[2] & 0x10 ? 1 : -1));
        a.count++;
        a.status |= 1;
        if ((a.wr[0] & 2) && ((v ^ a.match) & ~a.mask) == 0)
        {
            a.status &= 0xEF;
            if (a.icb & 1)
                aIrq(1);
            if (a.wr[3] & 4)
                a.on = false;
        }
        if (a.count == (uint16_t)(a.len + 1))
        {
            a.status &= 0xDF;
            if (a.wr[5] & 0x20)
                aLoad();
            else
                a.on = false;
            if (a.icb & 2)
                aIrq(2);
        }
        fStep(mTime());
    }
}

static uint8_t mAck(void)
{
    uint8_t w = iWant & (uint8_t)-iWant;
    int     n = 0;
    while (n < 7 && !(w >> n & 1))
        n++;
    iIn   |= w;
    if (n != I_SIO)
        iWant &= (uint8_t)~w;
    uint8_t v = n < 4 ? (uint8_t)(cVec | n << 1) : n == I_SIO ? sVector() : n == I_DMA ? a.vec : pCh[n - I_PIO].vec;
    if (n == I_DMA)
        a.status |= 8;
    if (n == I_SIO)                                     // A transmitter's is over with it; a byte's when it is read.
        for (int c = 0; c < 2; c++)
            if (!sRx(0) && !sRx(1) && sCh[c].txWant)
            {
                sCh[c].txWant = false;
                break;
            }
    iLine();
    return v;
}

// ---------------------------------------------------------------------------
// The keyboard: codes. Its line is channel 3's.
// ---------------------------------------------------------------------------
static uint8_t  kQueue[32], kIn, kOut, kData;
static bool     kThere;
static uint32_t kNext;
static void kPut(uint8_t c)
{
    if ((uint8_t)(kIn - kOut) < sizeof(kQueue))
        kQueue[kIn++ % sizeof(kQueue)] = c;
}

// ---------------------------------------------------------------------------
// The ports
// ---------------------------------------------------------------------------
static uint8_t M_HOT mIn(uint16_t port)
{
    port &= 0xFF;
    if (port >= 0xE4 && port < 0xE8)
        return fRead(port);
    if (port >= 0xF4 && port < 0xF8)
        return sRead(port);
    if (port >= 0xE0 && port < 0xE4)
        return pRead(port & 3);
    if (port >= 0xF0 && port < 0xF4)
        return cRead(port & 3);
    switch (port)
    {
    case 0xF8: return aRead();
    case 0xFC:
        if (kThere)
        {
            kThere = false;
            cEdge(true);
        }
        return kData;
    case 0xFD: return mCrtAt >= 12 && mCrtAt < 18 ? mCrt[mCrtAt] : 0;
    case 0xFE: z.nmi = false; return 0;
    case 0xFF: return (uint8_t)((mBank & 0x30) | (picY < 192 ? 0x40 : 0) | (kThere ? 0x80 : 0));
    }
    return port >= 0xC0 && port < 0xD0 ? 0 : 0xFF;      // No hard disk.
}

static void M_HOT mOut(uint16_t port, uint8_t v)
{
    port &= 0xFF;
    if (port >= 0xE4 && port < 0xE8)
        fWrite(port, v);
    else if (port >= 0xF4 && port < 0xF8)
        sWrite(port, v);
    else if (port >= 0xE0 && port < 0xE4)
        pWrite(port & 3, v);
    else if (port >= 0xF0 && port < 0xF4)
        cWrite(port & 3, v);
    else
        switch (port)
        {
        case 0xEF: fStep(mTime()); f.sel = v; break;
        case 0xF8:
            aWrite(v);
            if (a.on)                                   // It has the bus at once.
                aRun(z.t + 28000);
            break;
        case 0xF9: mBoot = v & 1; mMaps(); break;
        case 0xFC: mCrtAt = v & 31; break;
        case 0xFD: mCrt[mCrtAt] = v; break;
        case 0xFF: mBank = v; mMaps(); break;
        }
}

#include "NabuM2Cpm.inl"

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
static void M_HOT mSlice(int32_t n)
{
    while (z.t < n)
    {
        uint32_t now  = mTime();
        int32_t  part = f.how >= F_READ && f.how != F_NONE ? z.t + 24 : f.how != F_IDLE || a.on ? z.t + 64 : n;
        if (part > n)
            part = n;
        fStep(now);
        cStep(now);
        sStep(now);
        if (!kThere && !mOwn && kIn != kOut && (int32_t)(now - kNext) >= 0)
        {
            kData  = kQueue[kOut++ % sizeof(kQueue)];
            kThere = true;
            kNext  = now + 120000;                      // 30 ms: not two at once.
            cEdge(false);
        }
        if (a.on)
            aRun(part);
        z80Run(part);
    }
    z.t  -= n;
    mNow += (uint32_t)n;
}

static void mReset(bool clear)
{
    if (clear)
    {
        memset(mRam, 0, sizeof(mRam));
        memset(mVram, ' ', sizeof(mVram));
    }
    memset(mNone, 0, sizeof(mNone));
    memset(mCrt, 0, sizeof(mCrt));
    mCrt[1] = 80, mCrt[6] = 24, mCrt[9] = 9;
    memset(cCh, 0, sizeof(cCh));
    memset(sCh, 0, sizeof(sCh));
    memset(pCh, 0, sizeof(pCh));
    memset(&a, 0, sizeof(a));
    memset(&f, 0, sizeof(f));
    pCh[0].mode = pCh[1].mode = 1;
    a.status = 0x3A;
    f.sel    = 0x4F;
    f.track  = 0xFF;
    f.dir    = 1;
    iWant = iIn = 0;
    fIntrq = kThere = false;
    kIn = kOut = 0;
    mNow = kNext = 0;
    mBank = 1;
    mBoot = !mOwn;
    bsReset();
    z80Tables();
    z80Reset();
    z.t = 0;
    mMaps();
    if (mOwn)
        ownStart();
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
static uint8_t vColour;                                 // 0 green, 1 white, 2 amber.
static const char *vColourIs(void)
{
    static const char *const is[] = { "Green", "White", "Amber" };
    return is[vColour];
}
static void vColours(void)
{
    static const uint16_t is[3] = { 0x4F6, 0xEEE, 0xFB2 };
    memset(t8Rgb, 0, sizeof(t8Rgb));
    t8Rgb[1] = is[vColour];
}

// Its characters of 8x10 dots as 6x8: the letters are 6 dots wide of them and 7 high, two lines are left for their feet. They become
// 5 wide, so that there is room between them: the two in the middle are one (of 7, two times two).
static uint8_t vNarrow(uint8_t g, uint8_t all)
{
    static const uint8_t six[5] = { 0x20, 0x10, 0x0C, 0x02, 0x01 }, seven[5] = { 0x40, 0x30, 0x08, 0x06, 0x01 };
    int     last = 0;
    uint8_t v = 0;
    while (last < 7 && !(all >> last & 1))
        last++;
    g   >>= last;
    all >>= last;
    if (all < 0x20)
        return (uint8_t)(g << (all < 8 ? 4 : 3));
    for (int i = 0; i < 5; i++)
        v |= g & (all < 0x40 ? six[i] : seven[i]) ? 0x80 >> i : 0;
    return v;
}

static void vFonts(void)
{
    static const uint8_t col[6] = { 0, 1, 3, 4, 6, 7 }, row[8] = { 0, 1, 3, 4, 5, 6, 8, 9 };
    for (int c = 0; c < 128; c++)
    {
        const uint8_t *g = &mFont[c * 16];
        uint8_t       *to = &t8Font[c * 8], all = 0;
        for (int y = 0; y < 10; y++)
            all |= g[y];
        int top = g[0] != 0 ? 0 : 1;
        if (c >= 32 && c < 127 && all < 0x80)
        {
            for (int y = 0; y < 7; y++)
                to[y] = vNarrow(g[y + top], all);
            to[7] = vNarrow(g[9] != 0 ? g[9] : g[7 + top], all);
            continue;
        }
        for (int y = 0; y < 8; y++)
        {
            uint8_t v = 0;
            for (int x = 0; x < 6; x++)
                v |= (uint8_t)((g[row[y]] >> (7 - col[x]) & 1) << (7 - x));
            to[y] = v;
        }
    }
    memcpy(t8Font + 1024, t8Font, 1024);
}

static int vScreen(void)                                // The 24 rows; where the cursor is, -1 not to be seen.
{
    uint32_t start = (uint32_t)(mCrt[12] << 8 | mCrt[13]), at = ((uint32_t)(mCrt[14] << 8 | mCrt[15]) - start) & 0x7FF;
    int      wide = mBank & 0x10 ? 40 : 80, rows = mCrt[6] < 24 ? mCrt[6] : 24;
    bool     off = (mCrt[10] & 0x60) == 0x20;
    memset(t8Name, ' ', sizeof(t8Name));
    memset(t8Attr, 0x10, sizeof(t8Attr));
    if (mBank & 0x40)                                   // It is dark.
        return -1;
    for (int i = 0; i < rows * wide; i++)
    {
        uint8_t v = mVram[(start + (uint32_t)i) & 0x7FF];
        int     to = wide == 80 ? i : i / 40 * 80 + 20 + i % 40;
        t8Name[to] = v & 0x7F;
        t8Attr[to] = v & 0x80 ? 0x01 : 0x10;
    }
    if ((int)at >= rows * wide || off)
        return -1;
    if (wide == 40)
        at = at / 40 * 80 + 20 + at % 40;
    if ((mCrt[10] & 0x60) == 0 || (mFrames >> (mCrt[10] & 0x20 ? 4 : 3) & 1))
        t8Attr[at] ^= 0x11;
    return (int)at;
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_M2Frame(void);
static void mControls(t_Z80CPU *cpu);
static uint32_t mPart;                                  // Of a cycle.

static void mRedraw(t_Z80CPU *cpu)                      // After the menu.
{
    vColours();
    t8Start(cpu);
}

void M_HOT NabuM2_Line(t_Z80CPU *cpu)
{
    if (!mOn || !picStep(cpu))
        return;
    mPart += 65224;                                     // 254.78 cycles a line: 262 of them, 59.92 times a second.
    mSlice((int32_t)(mPart >> 8));
    mPart &= 0xFF;
    boxMade++;
    if (picY == 240)
    {
        mFrames++;
        if ((mBank & 0x20) && (mFrames & 1))
            z.nmi = true;
        if (picDue())
            t8Show(cpu, vScreen());
#ifdef NABU_HOST
        NabuHost_M2Frame();
#endif
    }
    if (picY == 0)
        mControls(cpu);
}

#ifndef NABU_HOST
void M_HOT NabuM2_Run(t_Z80CPU *cpu)
{
    NabuM2_Line(cpu);
    picPace();
}
#endif

static void NabuM2_Start(t_Z80CPU *cpu)
{
    static const uint16_t none[PIC_COLOURS] = { 0 };
    boxPicture(cpu, none);
    t8Rows = 24;
    vFonts();
    mRedraw(cpu);
    boxSoundStart(cpu);
    mOn = true;
}
