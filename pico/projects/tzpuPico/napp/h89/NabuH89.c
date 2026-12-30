// NabuH89.c - the Heathkit H89 (1979; Zenith's Z-89) for the NABU picoZ80 (h89.c: its plugin).
//   Two Z80s at 2.048 MHz, as in the machine: its computer (the monitor's and the H17's ROMs, 64K) and its terminal, an H19, which runs
//   its own ROM: two 8250s and a line of 9600 baud are between them. The H17 disk controller, by the byte as the disk turns, with
//   three drives of ten hard sectors (.h8d); the 2 ms clock; FujiNet's card, an 82C55 at D0h (napp_fujibs.inl).
//   Not here: the H37, H47 and H67 disks, the other serial ports, a printer.
//   What it does is from its ROMs, from MAME's src/mame/heathkit/h89.cpp and h19.cpp (BSD-3-Clause; Sandro Ronco, Mark Garlanger), and the
//   card from fujinet-lib's bus/h89.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp_fw.h"

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#include "NabuPic.inl"
#include "NabuZip.inl"

#if defined(__arm__)
#define H_HOT           __attribute__((section(".time_critical.h89")))
#else
#define H_HOT
#endif
#define BOX_HOT         H_HOT
#include "../napp_box.inl"
#include "../napp_text80.inl"

#define H_CLOCK         2048000u
#define H_TICK          4096                            // 2 ms.

static uint8_t   hMonitor[0x1000], hDiskRom[0x800];     // The computer's ROMs,
static uint8_t   tRom[0x1000], tFont[0x800];            // the terminal's.
static uint8_t   hRam[0x10000], hDiskRam[0x400], hNone[0x400];
static uint8_t   tRam[0x400], tVram[0x800];
static uint8_t  *hGet[2][64], *hPut[2][64];             // Each processor's memory, by 1K; NULL: not written.
static uint8_t **mGet, **mPut;                          // That of the one that runs.
static int       hCpu;                                  // 0 the computer, 1 the terminal.
static uint32_t  hNow;                                  // Cycles: the start of what runs now (z.t from there).
static uint8_t   hPort;                                 // F2h: 02h the clock's interrupt, 20h RAM from 0000 on, 40h the disk's other side.
static uint8_t   hSwitch;                               // SW501: no test of the memory, 9600 baud; a disk is started by itself.
static bool      hTick, hOn;
static uint32_t  hTickAt;

static uint8_t hAck(void);
static uint8_t hIn(uint16_t port);
static void    hOut(uint16_t port, uint8_t v);
static inline void H_HOT hWr(uint16_t a, uint8_t v)
{
    uint8_t *p = mPut[a >> 10];
    if (p != NULL)
        p[a & 0x3FF] = v;
}
#define Z_HOT           H_HOT
#define ZGET(a)         (mGet[(uint16_t)(a) >> 10][(a) & 0x3FF])
#define ZPUT(a, v)      hWr(a, v)
#define ZIN(p)          (z.t += 4, hIn(p))
#define ZOUT(p, v)      (z.t += 4, hOut(p, v))
#define ZACK()          hAck()
#define ZTRAP(op)       ((void)(op))
#define ZM1             0
#define ZIM0
#include "../fujinet/FcZ80.inl"
static __typeof__(z) hZ[2];                             // The one that does not run.

static inline uint32_t hTime(void)      { return hNow + (uint32_t)z.t; }

static void hPart(int cpu, uint32_t from, uint32_t to, uint8_t *get, uint8_t *put, uint32_t size)       // size: then it is there again.
{
    for (uint32_t a = from; a < to; a += 0x400)
    {
        hGet[cpu][a >> 10] = get == NULL ? hNone : get + (a - from) % size;
        hPut[cpu][a >> 10] = put == NULL ? NULL : put + (a - from) % size;
    }
}

static void hMaps(void)
{
    hPart(0, 0, 0x10000, hRam, hRam, 0x10000);
    if (hPort & 0x20)
        return;
    hPart(0, 0x0000, 0x2000, NULL, NULL, 0x400);
    hPart(0, 0x0000, 0x1000, hMonitor, NULL, 0x1000);
    hPart(0, 0x1800, 0x2000, hDiskRom, NULL, 0x800);
}

// ---------------------------------------------------------------------------
// The line between the two: an 8250 at each end
// ---------------------------------------------------------------------------
typedef struct
{
    uint8_t  ier, lcr, mcr, spare, thr, tsr, rbr, lsr;
    uint16_t div;
    bool     full, busy, thri, brk;                     // full: the THR has a byte; busy: one is sent. thri: its interrupt.
    uint32_t done, byte;                                // When it is; how long one takes.
} t_Ace;
static t_Ace hAce[2];

static void H_HOT aceLine(int n)                        // Its interrupt, to its processor.
{
    t_Ace *a = &hAce[n];
    bool   on = ((a->ier & 4) && (a->lsr & 0x1E)) || ((a->ier & 1) && (a->lsr & 1)) || ((a->ier & 2) && a->thri);
    bool   irq = n == 0 ? on || hTick : on;
    if (n == hCpu)
        z.irq = irq;
    else
        hZ[n].irq = irq;
}

static void aceRate(int n)
{
    uint32_t d = hAce[n].div != 0 ? hAce[n].div : 0x10000u;
    uint32_t bits = 7u + (hAce[n].lcr & 3u) + (hAce[n].lcr & 4 ? 1 : 0) + (hAce[n].lcr & 8 ? 1 : 0);
    hAce[n].byte = n == 0 ? bits * d * 160 / 9 : bits * d * 32 / 3;     // 1.8432 and 3.072 MHz, by 16.
}

static void aceGot(int n, uint8_t v, uint8_t how)
{
    t_Ace *a = &hAce[n];
    if (a->lsr & 1)
        a->lsr |= 2;                                    // The one before was not read.
    a->rbr  = v;
    a->lsr |= (uint8_t)(1 | how);
    aceLine(n);
}

static void H_HOT aceStep(int n, uint32_t now)          // What was sent has come to the other end.
{
    t_Ace *a = &hAce[n];
    while (a->busy && (int32_t)(now - a->done) >= 0)
    {
        aceGot(n ^ 1, a->tsr, 0);
        a->busy = false;
        if (a->full)
        {
            a->tsr   = a->thr;
            a->full  = false;
            a->busy  = a->thri = true;
            a->done += a->byte;
            aceLine(n);
        }
    }
}

static uint8_t H_HOT aceRead(int n, int reg)
{
    t_Ace  *a = &hAce[n];
    uint8_t v = 0;
    aceStep(0, hTime());
    aceStep(1, hTime());
    switch (reg & 7)
    {
    case 0:
        if (a->lcr & 0x80)
            return (uint8_t)a->div;
        v = a->rbr;
        a->lsr &= 0xFE;
        aceLine(n);
        return v;
    case 1: return a->lcr & 0x80 ? (uint8_t)(a->div >> 8) : a->ier;
    case 2:
        if ((a->ier & 4) && (a->lsr & 0x1E))
            return 6;
        if ((a->ier & 1) && (a->lsr & 1))
            return 4;
        if ((a->ier & 2) && a->thri)
        {
            a->thri = false;
            aceLine(n);
            return 2;
        }
        return 1;
    case 3: return a->lcr;
    case 4: return a->mcr;
    case 5:
        v = (uint8_t)(a->lsr | (a->full ? 0 : 0x20) | (a->full || a->busy ? 0 : 0x40));
        a->lsr &= 0xE1;
        aceLine(n);
        return v;
    case 6: return 0xB0;                                // CTS, DSR and carrier are there.
    }
    return a->spare;
}

static void H_HOT aceWrite(int n, int reg, uint8_t v)
{
    t_Ace *a = &hAce[n];
    aceStep(0, hTime());
    aceStep(1, hTime());
    switch (reg & 7)
    {
    case 0:
        if (a->lcr & 0x80)
        {
            a->div = (uint16_t)((a->div & 0xFF00) | v);
            aceRate(n);
            break;
        }
        a->thri = false;
        if (a->busy)
        {
            a->thr  = v;
            a->full = true;
        }
        else
        {
            a->tsr  = v;
            a->busy = a->thri = true;
            a->done = hTime() + a->byte;
        }
        break;
    case 1:
        if (a->lcr & 0x80)
        {
            a->div = (uint16_t)((a->div & 0xFF) | (v << 8));
            aceRate(n);
            break;
        }
        if ((v & 2) && !(a->ier & 2) && !a->full)
            a->thri = true;
        a->ier = v & 15;
        break;
    case 3:
        if ((v & 0x40) && !(a->lcr & 0x40))             // The BREAK key.
            aceGot(n ^ 1, 0, 0x18);
        a->lcr = v;
        aceRate(n);
        break;
    case 4: a->mcr = v & 31; break;
    case 7: a->spare = v; break;
    }
    aceLine(n);
}

static uint8_t hAck(void)                               // The computer's: the line before the clock.
{
    if (hCpu != 0)
        return 0xFF;
    t_Ace *a = &hAce[0];
    bool   on = ((a->ier & 4) && (a->lsr & 0x1E)) || ((a->ier & 1) && (a->lsr & 1)) || ((a->ier & 2) && a->thri);
    if (!on)
    {
        hTick = false;                                  // (The H89's is off again when F2h is written, or it is taken.)
        aceLine(0);
    }
    return on ? 0xDF : 0xCF;
}

// ---------------------------------------------------------------------------
// The H17: disks of ten hard sectors, 128 kbit/s, 300 rpm. A sector: 320 bytes' time from its hole on.
// ---------------------------------------------------------------------------
#define D_DRIVES        3
#define D_BYTE          128                             // Cycles.
#define D_SLOT          320                             // Bytes.
#define D_TURN          (10 * D_SLOT * D_BYTE)
#define D_HEAD          26                              // Where the header's FDh is, and the data's.
#define D_DATA          46
#define D_HOLE          2560                            // Cycles.
// The index's hole is between the last sector's and the first's: halfway, but here 4 ms after the last's. The ROM looks 8 to 10 ms
// for a second hole and then waits 12 to 14: whether it finds sector 0 after 9 is chance, and a drive that turns in step with the
// clock, as this one, has the same bad luck each time.
#define D_INDEX         8192
#define D_SECTOR        256
static struct
{
    uint8_t *d;
    uint32_t size, room;
    uint8_t  tracks, sides, track;                      // track: the head's.
    uint8_t  volume;
    bool     fixed;                                     // Not to be written.
    char     path[128];
} dDrive[D_DRIVES];
static uint8_t  dCtl, dSync, dFill, dRx, dThr;
static bool     dRda, dOver, dFound, dSeen, dFull, dFct;
static uint32_t dAt;                                    // The byte's time that comes next, since 0.
static struct { bool on, data; int n, slot; uint8_t head[4], sec[D_SECTOR]; } dW;                                   // What is written.

static int dSel(void)       { return dCtl & 2 ? 0 : dCtl & 4 ? 1 : dCtl & 8 ? 2 : -1; }
static bool dTurns(int n)   { return n >= 0 && (dCtl & 0x10) && dDrive[n].size != 0; }

static uint8_t *dSector(int n, int s)                   // Under the head; NULL: none there.
{
    int side = (hPort >> 6) & 1;
    if (n < 0 || dDrive[n].track >= dDrive[n].tracks || side >= dDrive[n].sides)
        return NULL;
    uint32_t at = ((uint32_t)(dDrive[n].track * dDrive[n].sides + side) * 10 + (uint32_t)s) * D_SECTOR;
    return at + D_SECTOR <= dDrive[n].size ? dDrive[n].d + at : NULL;
}

static uint8_t H_HOT dRoll(uint8_t c, uint8_t v)        // The checksum.
{
    c ^= v;
    return (uint8_t)(c << 1 | c >> 7);
}

static uint8_t H_HOT dByte(int n, uint32_t at)                // What passes the head.
{
    int      s = (int)(at / D_SLOT % 10), i = (int)(at % D_SLOT);
    uint8_t *d = dSector(n, s);
    if (d == NULL)
        return 0;
    if (i >= D_HEAD && i <= D_HEAD + 4)
    {
        int     side = (hPort >> 6) & 1, track = dDrive[n].sides > 1 ? dDrive[n].track * 2 + side : dDrive[n].track;
        uint8_t h[5] = { 0xFD, track == 0 ? 0 : dDrive[n].volume, (uint8_t)track, (uint8_t)s, 0 };
        h[4] = dRoll(dRoll(dRoll(0, h[1]), h[2]), h[3]);
        return h[i - D_HEAD];
    }
    if (i == D_DATA)
        return 0xFD;
    if (i > D_DATA && i <= D_DATA + D_SECTOR)
        return d[i - D_DATA - 1];
    if (i == D_DATA + D_SECTOR + 1)
    {
        uint8_t c = 0;
        for (int k = 0; k < D_SECTOR; k++)
            c = dRoll(c, d[k]);
        return c;
    }
    return 0;
}

static void dKeep(int n)                                // A sector was written: into the image, and its file.
{
    uint8_t *d = dSector(n, dW.slot);
    if (d == NULL || dDrive[n].fixed || memcmp(d, dW.sec, D_SECTOR) == 0)
        return;
    memcpy(d, dW.sec, D_SECTOR);
    if (dDrive[n].path[0] != 0 && NAPP_HAS(napp, sdWriteAt))
        (void)napp->sdWriteAt(dDrive[n].path, (uint32_t)(d - dDrive[n].d), d, D_SECTOR);
}

static void dPut(int n, uint8_t v, uint32_t at)         // A byte's time of writing.
{
    if (dW.n < 0)
    {
        if (v == 0xFD)
        {
            dW.data = (int)(at % D_SLOT) >= D_HEAD + 8;
            dW.slot = (int)(at / D_SLOT % 10);
            dW.n    = 0;
        }
        return;
    }
    if (!dW.data)
    {
        if (++dW.n >= 4)
            dW.n = -1;
        return;
    }
    dW.sec[dW.n++] = v;
    if (dW.n == D_SECTOR)
    {
        dKeep(n);
        dW.n = -1;
    }
}

static void H_HOT dStep(void)                                 // To now.
{
    uint32_t now = hTime() / D_BYTE;
    int      n = dSel();
    bool     turns = dTurns(n);
    if (now - dAt > 4 * D_SLOT * 10)                    // Nobody has looked for a while.
        dAt = now - D_SLOT * 10;
    for (; dAt != now; dAt++)
    {
        if (dCtl & 1)                                   // It writes.
        {
            uint8_t v = dFull ? dThr : dFill;
            dFct  = !dFull;
            dFull = false;
            if (turns)
                dPut(n, v, dAt);
            continue;
        }
        dFull = false;
        if (!turns)
            continue;
        uint8_t v = dByte(n, dAt);
        if (!dFound && v != dSync)
            continue;
        dSeen  = v == dSync;
        dFound = true;
        if (dRda)
            dOver = true;
        dRx  = v;
        dRda = true;
    }
}

static uint8_t dRead(int reg)
{
    uint8_t v = 0;
    int     n;
    dStep();
    switch (reg & 3)
    {
    case 0:
        dRda = dOver = false;
        return dRx;
    case 1:
        v = (uint8_t)((dRda ? 1 : 0) | (dOver ? 2 : 0) | (dFct ? 0x40 : 0) | (dFull ? 0 : 0x80));
        dFct = false;
        return v;
    case 2:                                             // It looks for the sync byte again.
        dFound = dSeen = dRda = dOver = false;
        return dSync;
    }
    n = dSel();
    if (n >= 0)
    {
        uint32_t at = hTime() % D_TURN, in = at % (D_SLOT * D_BYTE);
        if (dDrive[n].size == 0 || in < D_HOLE)         // No disk: light all the time.
            v |= 1;
        if (at / (D_SLOT * D_BYTE) == 9 && in >= D_INDEX && in < D_INDEX + D_HOLE)
            v |= 1;
        if (dDrive[n].track == 0)
            v |= 2;
        if (dDrive[n].size == 0 || dDrive[n].fixed)
            v |= 4;
    }
    return (uint8_t)(v | (dSeen ? 8 : 0));
}

static void dWrite(int reg, uint8_t v)
{
    dStep();
    switch (reg & 3)
    {
    case 0: dThr = v; dFull = true; return;
    case 1: dFill = v; return;
    case 2: dSync = v; return;
    }
    uint8_t was = dCtl;
    dCtl = v;
    if ((v & 1) && !(was & 1))
        dW.n = -1;
    if ((v & 0x40) && !(was & 0x40))                    // A step.
    {
        int n = dSel();
        if (n >= 0)
        {
            if ((v & 0x20) && dDrive[n].track < 90)
                dDrive[n].track++;
            else if (!(v & 0x20) && dDrive[n].track > 0)
                dDrive[n].track--;
        }
    }
}

static const char *dGeometry(uint32_t size, uint8_t *tracks, uint8_t *sides)
{
    *tracks = size > 220000 ? 80 : 40;
    *sides  = size > 410000 || (size > 110000 && size < 220000) ? 2 : 1;
    if (size == 204800)                                 // 40 tracks of two sides, or 80 of one: Heath's own drive is the first.
        *tracks = 40, *sides = 2;
    if (size > 220000 && size < 410000)
        *tracks = 80, *sides = 1;
    return size >= 2560 && size <= 409600 + 2560 && size % 256 == 0 ? NULL : "Not an H89 disk";
}

static void dInsert(int n, uint8_t *d, uint32_t size, const char *path)
{
    dDrive[n].d    = d;
    dDrive[n].size = size;
    if (size == 0)
        return;
    dGeometry(size, &dDrive[n].tracks, &dDrive[n].sides);
    // An HDOS disk has its number in its label, the tenth sector; CP/M's is 0.
    bool hdos = size > 0xA00 && d[0x906] == 1 && d[0x907] == 0 && d[0x908] >= 0x15 && d[0x908] <= 0x30;
    dDrive[n].volume = hdos ? d[0x900] : 0;
    dDrive[n].fixed  = false;
    napp_strlcpy(dDrive[n].path, path, sizeof(dDrive[n].path));
}

static bool dBoots(const uint8_t *d, uint32_t size)     // Is there a program in the first sector?
{
    int same = 0;
    for (int i = 0; i < 256 && size >= 256; i++)
        same += d[i] == d[0];
    return size >= 256 && same < 200;
}

// ---------------------------------------------------------------------------
// FujiNet's card: an 82C55, port A both ways (mode 2). C7 the ESP32 has taken it, C5 it has one for the computer; C0-C2 are latches.
// ---------------------------------------------------------------------------
static uint8_t  pLatch, pMode = 0x9B, pIn;
static bool     pFull;                                  // IBF.
static uint32_t pTaken;                                 // When what was written is.

static void pStep(void)
{
    if (!pFull && bsHas())
    {
        pIn   = (uint8_t)bsGet();
        pFull = true;
    }
}

static uint8_t pRead(int reg)
{
    uint8_t v;
    switch (reg & 3)
    {
    case 0:
        pFull = false;
        v = pIn;
        pStep();
        return v;
    case 2:
        pStep();
        v = (uint8_t)(((int32_t)(hTime() - pTaken) >= 0 ? 0x80 : 0) | 0x50 | (pFull ? 0x20 : 0));
        return (uint8_t)(v | (pMode & 1 ? 7 : pLatch & 7));
    }
    return 0xFF;
}

static void pWrite(int reg, uint8_t v)
{
    switch (reg & 3)
    {
    case 0:
        pTaken = hTime() + 40;                          // 20 us.
        bsPut(v);
        break;
    case 2: pLatch = v; break;
    case 3:
        if (v & 0x80)
        {
            pMode  = v;
            pLatch = 0;
        }
        else if (v & 1)
            pLatch |= (uint8_t)(1 << ((v >> 1) & 7));
        else
            pLatch &= (uint8_t)~(1 << ((v >> 1) & 7));
        break;
    }
}

// ---------------------------------------------------------------------------
// The terminal's own: its keyboard, its screen's 6845, its bell
// ---------------------------------------------------------------------------
#define K_QUEUE         32
static struct { uint8_t code, shift; } kQueue[K_QUEUE];
static uint8_t  kIn, kOut, kCode, kShift;
static bool     kStrobe;
static uint32_t kNext;                                  // Not before.
static uint8_t  tCrt[32], tSel;
static uint32_t tNmiAt;
static uint32_t tBell, tClick;                          // Cycles of the bell, of a key's click.

static void kPut(uint8_t code, uint8_t shift)
{
    if ((uint8_t)(kIn - kOut) >= K_QUEUE)
        return;
    kQueue[kIn % K_QUEUE].code  = code;
    kQueue[kIn % K_QUEUE].shift = shift;
    kIn++;
}

static void kPad(int digit)                             // The keypad's, as the arrow or its other function: whichever way the keypad is.
{
    kPut((uint8_t)(0x10 + digit), tRam[0xC8] & 0x40 ? 0 : 1);
}

static void kAscii(uint8_t c)
{
    if (c >= 1 && c <= 26 && c != 8 && c != 9 && c != 10 && c != 13)
        kPut((uint8_t)(0xE0 | c), 0);                   // CTRL and a letter.
    else if (c >= 0x1C && c <= 0x1F)
        kPut((uint8_t)(0xC0 | c), 0);
    else
        kPut(c, 0);
}

static uint32_t tFrame(void)                            // How long a picture is.
{
    uint32_t lines = (uint32_t)((tCrt[4] & 0x7F) + 1) * ((tCrt[9] & 31) + 1u) + (tCrt[5] & 31), n = lines * (tCrt[0] + 1u) * 4 / 3;
    return n < 20000 ? 34000 : n;
}

static uint8_t tIn(uint16_t port)
{
    uint8_t v;
    switch ((port >> 5) & 7)
    {
    case 0: return 0x8C;                                // SW401: 9600 baud, no parity, full duplex.
    case 1: return 0x02;                                // SW402: a line as the cursor, no click, VT52.
    case 2: return aceRead(1, port);
    case 3: return tSel >= 12 && tSel < 18 && (port & 1) ? tCrt[tSel] : 0xFF;
    case 4:
        v       = kCode;
        kStrobe = false;
        aceLine(1);
        z.irq   = z.irq || kStrobe;
        return v;
    case 5: return (uint8_t)(0x7E | kShift | (kStrobe ? 0 : 0x80));
    }
    return 0xFF;
}

static void tOut(uint16_t port, uint8_t v)
{
    switch ((port >> 5) & 7)
    {
    case 2:
        aceWrite(1, port, v);
        z.irq = z.irq || kStrobe;
        break;
    case 3:
        if (port & 1)
            tCrt[tSel & 31] = v;
        else
            tSel = v & 31;
        break;
    case 6: tClick = 12288; break;
    case 7: tBell = 409600; break;
    }
}

// ---------------------------------------------------------------------------
// The ports
// ---------------------------------------------------------------------------
static uint8_t H_HOT hIn(uint16_t port)
{
    if (hCpu != 0)
        return tIn(port);
    port &= 0xFF;
    if (port >= 0xE8 && port < 0xF0)
        return aceRead(0, port);
    if (port >= 0x7C && port < 0x80)
        return dRead(port);
    if (port >= 0xD0 && port < 0xD4)
        return pRead(port);
    if (port == 0xF2)
        return hSwitch;
    if (port == 0xF0 || port == 0xF1 || port == 0xFA || port == 0xFB)   // The H8's: its programs' go on by an NMI.
        z.nmi = true;
    return 0xFF;
}

static void H_HOT hOut(uint16_t port, uint8_t v)
{
    if (hCpu != 0)
    {
        tOut(port, v);
        return;
    }
    port &= 0xFF;
    if (port >= 0xE8 && port < 0xF0)
        aceWrite(0, port, v);
    else if (port >= 0x7C && port < 0x80)
    {
        dWrite(port, v);
        if (port == 0x7F && !(hPort & 0x20))
            hPart(0, 0x1400, 0x1800, hDiskRam, v & 0x80 ? hDiskRam : NULL, 0x400);
    }
    else if (port >= 0xD0 && port < 0xD4)
        pWrite(port, v);
    else if (port == 0xF2)
    {
        uint8_t was = hPort;
        dStep();
        hPort = v;
        hTick = false;
        aceLine(0);
        if ((was ^ v) & 0x20)
        {
            hMaps();
            if (!(v & 0x20))
                hPart(0, 0x1400, 0x1800, hDiskRam, dCtl & 0x80 ? hDiskRam : NULL, 0x400);
        }
    }
    else if (port == 0xF0 || port == 0xF1 || port == 0xFA || port == 0xFB)
        z.nmi = true;
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
static void H_HOT hRunOne(int cpu, int32_t n)
{
    hCpu = cpu;
    mGet = hGet[cpu];
    mPut = hPut[cpu];
    z    = hZ[cpu];
    z80Run(n);
    hZ[cpu] = z;
}

static void H_HOT hSlice(int32_t n)                     // So many cycles of both.
{
    z.t = 0;                                            // hTime() is hNow.
    aceStep(0, hNow);
    aceStep(1, hNow);
    if ((int32_t)(hNow - hTickAt) >= 0)
    {
        hTickAt += H_TICK;
        if (hPort & 2)
            hTick = true;
    }
    if (!kStrobe && kIn != kOut && (int32_t)(hNow - kNext) >= 0)
    {
        kCode   = kQueue[kOut % K_QUEUE].code;
        kShift  = kQueue[kOut % K_QUEUE].shift;
        kStrobe = true;
        kNext   = hNow + 20000;
        kOut++;
    }
    hCpu = -1;
    aceLine(0);
    aceLine(1);
    hZ[1].irq = hZ[1].irq || kStrobe;
    if ((int32_t)(hNow - tNmiAt) >= 0)
    {
        tNmiAt    = hNow + tFrame();
        hZ[1].nmi = true;
    }
    hRunOne(0, n);
    hRunOne(1, n);
    hZ[0].t -= n;
    hZ[1].t -= n;
    hNow    += (uint32_t)n;
    tBell    = tBell > (uint32_t)n ? tBell - (uint32_t)n : 0;
    tClick   = tClick > (uint32_t)n ? tClick - (uint32_t)n : 0;
}

static void hReset(bool clear)                          // SHIFT and RESET; clear: it is turned on.
{
    if (clear)
    {
        memset(hRam, 0, sizeof(hRam));
        memset(tVram, 0x20, sizeof(tVram));
        memset(tRam, 0, sizeof(tRam));
    }
    memset(hNone, 0xFF, sizeof(hNone));
    memset(hAce, 0, sizeof(hAce));
    memset(&dW, 0, sizeof(dW));
    hAce[0].div = 12, hAce[1].div = 20;
    aceRate(0), aceRate(1);
    hPort = dCtl = dFill = 0;
    hSwitch = dDrive[0].size != 0 ? 0xA0 : 0x20;
    dSync = 0xFD;
    dFound = dSeen = dRda = dOver = dFull = dFct = false;
    hTick = kStrobe = false;
    kIn = kOut = 0;
    hNow = hTickAt = 0;
    dAt    = pTaken = kNext = 0;
    tNmiAt = 34000;
    tBell  = tClick = 0;
    pLatch = 0, pMode = 0x9B, pFull = false;
    bsReset();
    z80Tables();
    z80Reset();
    hZ[0] = hZ[1] = z;
    hMaps();
    hPart(0, 0x1400, 0x1800, hDiskRam, NULL, 0x400);
    hPart(1, 0, 0x10000, NULL, NULL, 0x400);
    hPart(1, 0x0000, 0x1000, tRom, NULL, 0x1000);
    hPart(1, 0x2000, 0x3000, tRom, NULL, 0x1000);
    hPart(1, 0x4000, 0x8000, tRam, tRam, 0x400);
    hPart(1, 0xC000, 0x10000, tVram, tVram, 0x800);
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

// Its characters of 8x10 dots as 6x8: the letters are 5 dots wide, in 1 to 9 of the lines; of the graphics' the two dots and
// lines that are not missed.
static void vFonts(void)
{
    static const uint8_t col[6] = { 0, 1, 3, 4, 6, 7 }, row[8] = { 0, 1, 3, 4, 5, 6, 8, 9 };
    for (int c = 0; c < 128; c++)
    {
        const uint8_t *g = &tFont[c * 16];
        uint8_t       *to = &t8Font[c * 8];
        if (c >= 32 && c < 127)
        {
            for (int y = 0; y < 7; y++)
                to[y] = (uint8_t)(g[y + 1] << 2);
            to[7] = (uint8_t)((g[9] != 0 ? g[9] : g[8]) << 2);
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

static uint32_t hFrames;
static int vScreen(void)                                // The 25 rows; where the cursor is, -1 not to be seen.
{
    uint32_t start = (uint32_t)((tCrt[12] & 0x3F) << 8 | tCrt[13]), at = ((uint32_t)((tCrt[14] & 0x3F) << 8 | tCrt[15]) - start) & 0x7FF;
    bool     line = (tCrt[10] & 31) >= 5, blink = (tCrt[10] & 0x60) != 0, off = (tCrt[10] & 0x60) == 0x20;
    int      rows = tCrt[6] < 25 ? tCrt[6] : 25;
    memset(t8Name, ' ', sizeof(t8Name));
    memset(t8Attr, 0x10, sizeof(t8Attr));
    for (int i = 0; i < rows * 80; i++)
    {
        uint8_t v = tVram[(start + (uint32_t)i) & 0x7FF];
        t8Name[i] = v & 0x7F;
        t8Attr[i] = v & 0x80 ? 0x01 : 0x10;
    }
    if ((int)at >= rows * 80 || off)
        return -1;
    if (!blink || (hFrames >> (tCrt[10] & 0x20 ? 4 : 3) & 1))
    {
        if (line)                                       // A character of its own: the one there, underlined.
        {
            memcpy(t8Font + 1024, t8Font + t8Name[at] * 8, 8);
            t8Font[1024 + 7] ^= 0xFC;
            t8Name[at] = 0x80;
        }
        else
            t8Attr[at] ^= 0x11;
    }
    return (int)at;
}

// ---------------------------------------------------------------------------
// The driver
// ---------------------------------------------------------------------------
void NabuHost_H89Frame(void);
static void hControls(t_Z80CPU *cpu);
static uint32_t hPart8;                                 // Of a cycle.

static void hRedraw(t_Z80CPU *cpu)                      // After the menu.
{
    vColours();
    t8Start(cpu);
}

void H_HOT NabuH89_Line(t_Z80CPU *cpu)
{
    if (!hOn || !picStep(cpu))
        return;
    hPart8 += 33395;                                    // 130.45 cycles a line: 262 of them, 59.92 times a second.
    hSlice((int32_t)(hPart8 >> 8));
    hPart8 &= 0xFF;
    boxMade++;
    boxPeriod(0, 112);                                  // 1000 Hz.
    boxPut(7, 0x40 | 0x3E);
    boxPut(8, tBell > 0 ? 12 : tClick > 0 ? 9 : 0);
    if (picY == 240)
    {
        hFrames++;
        if (picDue())
            t8Show(cpu, vScreen());
#ifdef NABU_HOST
        NabuHost_H89Frame();
#endif
    }
    if (picY == 0)
        hControls(cpu);
}

#ifndef NABU_HOST
void H_HOT NabuH89_Run(t_Z80CPU *cpu)
{
    NabuH89_Line(cpu);
    picPace();
}
#endif

static void NabuH89_Start(t_Z80CPU *cpu)
{
    static const uint16_t none[PIC_COLOURS] = { 0 };
    boxPicture(cpu, none);
    vFonts();
    hRedraw(cpu);
    boxSoundStart(cpu);
    hOn = true;
}
