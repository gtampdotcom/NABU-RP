// NabuAdamNet.inl - the Adam's AdamNet: not its 6801s, but what they do for a program: the control block (PCB) and the devices'
// (DCBs) in the Z80's memory, the keyboard, a printer, two disk drives, two tape drives, and a FujiNet with two network units.
// A DCB: its command (1 status, 2 reset, 3 write, 4 read), then how it ended (80h and up); the buffer, its length, the block (4),
// the unit, ... 16 the device, 17 the longest message, 19 its kind, 20 its state.
// Before it: adRd(a), adWr(a, v): the memory as the Z80 sees it; napp_lobby.inl.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
enum { AN_OK = 0x80, AN_NAK = 0x8C, AN_TIMEOUT = 0x9B };
enum { AN_KEYS = 1, AN_PRINTER, AN_CLOCK, AN_DISK, AN_TAPE = 8, AN_NET, AN_NET2, AN_FUJI = 15 };
#define AN_PCB          0xFEC0
#define AN_BLOCK        1024u
#define AN_DRIVES       4                               // 0, 1 the disk drives; 2, 3 the tape drives.

static struct
{
    uint8_t *d;                                         // The image, whole.
    uint32_t size;
    bool     dsk;                                       // Its sectors are interleaved.
    char     path[200];                                 // "": it is not on the card, what is written is lost at the end.
} anDrive[AN_DRIVES];
static uint16_t anPcb;
static uint8_t  anKeyQ[32], anKeyIn, anKeyOut;
static struct
{
    uint8_t  busy, step;                                // The device whose command the network has; step: 1 a bare read's status, 2 its bytes.
    uint8_t  failed[16];
    bool     none, lobby;                               // none: a bare read had nothing. lobby: the next start is for the lobby.
    uint8_t  from;                                      // Whose the answer is.
    uint16_t n;
    uint8_t  answer[AN_BLOCK] __attribute__((aligned(4)));
} an;

static void anKey(uint8_t c)
{
    if ((uint8_t)(anKeyIn - anKeyOut) < sizeof(anKeyQ))
        anKeyQ[anKeyIn++ % sizeof(anKeyQ)] = c;
}

static void anReset(void)
{
    memset(&an, 0, sizeof(an));
    anPcb   = AN_PCB;
    anKeyIn = anKeyOut = 0;
    if (lbWork != NULL)
        fnReset();
}

static uint16_t an16(uint16_t a)            { return (uint16_t)(adRd(a) | (adRd((uint16_t)(a + 1)) << 8)); }
static void     anSet16(uint16_t a, uint16_t v) { adWr(a, (uint8_t)v); adWr((uint16_t)(a + 1), (uint8_t)(v >> 8)); }

static void anSays(uint16_t d, uint16_t longest, uint8_t kind, uint8_t state)
{
    anSet16((uint16_t)(d + 17), longest);
    adWr((uint16_t)(d + 19), kind);
    adWr((uint16_t)(d + 20), state);
}

// ---------------------------------------------------------------------------
// Disks and tapes: blocks of 1K
// ---------------------------------------------------------------------------
static uint32_t anHalf(int drive, uint32_t block, int half)
{
    static const uint8_t at[4][2] = { { 0, 5 }, { 2, 7 }, { 4, 1 }, { 6, 3 } };
    return anDrive[drive].dsk ? (block / 4 * 8 + at[block & 3][half]) * 512u : block * AN_BLOCK + (uint32_t)half * 512u;
}

static uint8_t anBlock(uint16_t d, int drive, uint8_t cmd)
{
    if (anDrive[drive].size == 0)
        return AN_TIMEOUT;
    uint32_t block = an16((uint16_t)(d + 5)) | (uint32_t)an16((uint16_t)(d + 7)) << 16, all = anDrive[drive].size / AN_BLOCK;
    uint16_t buf = an16((uint16_t)(d + 1)), len = an16((uint16_t)(d + 3));
    if (all < 0x10000)
        block &= 0xFFFF;
    if (cmd == 3 && block == 0xFACE)                    // To be formatted.
    {
        memset(anDrive[drive].d, 0xE5, all * AN_BLOCK);
        if (anDrive[drive].path[0] != 0)
            (void)napp->sdWrite(anDrive[drive].path, anDrive[drive].d, all * AN_BLOCK);
        return AN_OK;
    }
    if (block >= all)
        return 0x82;
    if (len == 0 || len > AN_BLOCK)
        len = AN_BLOCK;
    for (int half = 0; half < 2; half++)
    {
        uint32_t at = anHalf(drive, block, half);
        uint8_t *p  = anDrive[drive].d + at;
        bool     any = false;
        for (uint32_t i = 0; i < 512 && (uint32_t)half * 512u + i < len; i++)
        {
            uint16_t a = (uint16_t)(buf + half * 512 + i);
            if (cmd == 4)
                adWr(a, p[i]);
            else
            {
                uint8_t v = adRd(a);
                any |= v != p[i];
                p[i] = v;
            }
        }
        if (any && anDrive[drive].path[0] != 0 && !(NAPP_HAS(napp, sdWriteAt) && napp->sdWriteAt(anDrive[drive].path, at, p, 512)))
            return 0x86;                                // It cannot be written.
    }
    return AN_OK;
}

// ---------------------------------------------------------------------------
// The FujiNet: what is written is a command; what that answers is then read
// ---------------------------------------------------------------------------
static uint8_t anFor(uint8_t dev)                       // napp_fuji.inl's number for it.
{
    return dev == AN_FUJI ? 0x70 : dev == AN_CLOCK ? 0x45 : (uint8_t)(0x71 + dev - AN_NET);
}

static void anDone(int r)                               // The network has finished it.
{
    uint8_t dev = an.busy, step = an.step;
    uint32_t n = r == FN_OK ? fnAnsN : 0;
    an.busy = an.step = 0;
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: adamnet %u (%u) = %d, %u bytes %.24s", dev, step, r, (unsigned)n, n > 0 ? (const char *)fnAns : "");
#endif
    if (step == 1)                                      // How much there is: that.
    {
        uint32_t have = n >= 2 ? (uint32_t)(fnAns[0] | (fnAns[1] << 8)) : 0;
        if (have > AN_BLOCK)
            have = AN_BLOCK;
        an.none = have == 0;
        if (have == 0)
            return;
        an.busy = dev;
        an.step = 2;
        r = fnStart(anFor(dev), 'R', (uint8_t)have, (uint8_t)(have >> 8), 0);
        if (r != FN_PENDING)
            anDone(r);
        return;
    }
    if (step == 0)
        an.failed[dev] = r != FN_OK;
    if (n > AN_BLOCK)
        n = AN_BLOCK;
    if (n > 0)
        memcpy(an.answer, fnAns, n);
    an.n    = (uint16_t)n;
    an.from = dev;
    an.none = step == 2 && n == 0;
}

static void anSend(uint8_t dev, uint16_t buf, uint32_t n)
{
    uint8_t  a[4] = { 0 }, on = anFor(dev), cmd = adRd(buf++);
    uint8_t  np = fnParams(on, cmd, --n);
    an.n    = 0;
    an.none = false;
    for (int i = 0; i < np; i++)
        a[i] = adRd(buf++);
    n -= np;
    for (uint32_t i = 0; i < n; i++)
        fnInBuf[i] = adRd((uint16_t)(buf + i));
    memset(fnInBuf + n, 0, 260);
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: adamnet %u: %02X (%c), %02X %02X, %u bytes %.60s", dev, cmd, cmd >= 32 && cmd < 127 ? cmd : '.', a[0], a[1], (unsigned)n, n > 0 ? (const char *)fnInBuf : "");
#endif
    if (np == 1 && on > 0x70 && (cmd == 0xFC || cmd == 'T'))        // One byte is the mode, elsewhere the second.
        a[1] = a[0];
    if (on == 0x70 && cmd == 0xE2)
        a[1] = (uint8_t)(a[1] << 4 | (a[2] & 15));
    if (on == 0x70 && (cmd == 0xD9 || cmd == 0xFF))     // CONFIG is wanted at the next start: here that is the lobby.
        an.lobby = cmd == 0xFF || a[0] != 0 || (np == 0 && n > 0 && fnInBuf[0] != 0);
    if (on > 0x70 && cmd == 'W')
        a[0] = (uint8_t)n, a[1] = (uint8_t)(n >> 8);
    an.busy = dev;
    an.step = 0;
    int r = fnStart(on, cmd, a[0], a[1], n);
    if (r != FN_PENDING)
        anDone(r);
}

static uint8_t anUnit(uint8_t dev)                      // A network unit's state, without asking for anything.
{
    if (dev != AN_NET && dev != AN_NET2)
        return 0;
    t_FnUnit *u = &fnU[dev - AN_NET];
    if (u->proto == FP_NONE)
        return 0;
    if (u->proto != FP_HTTP && napp->millis() - u->pumped > 5)
        fnPump(u);
    return (uint8_t)((u->rxAt < u->rxN ? 1 : 0) | (u->proto != FP_HTTP && u->up ? 2 : 0) | (u->err != FN_OK && u->err != FE_EOF ? 4 : 0));
}

static uint8_t anFuji(uint16_t d, uint8_t dev, uint8_t cmd)     // 0: later.
{
    if (!lbReady())
        return AN_TIMEOUT;
    if (an.busy)                                        // It answers when it has done what it was told.
        return 0;
    uint16_t buf = an16((uint16_t)(d + 1)), len = an16((uint16_t)(d + 3));
    switch (cmd)
    {
    case 1:
        anSays(d, AN_BLOCK, 0, (uint8_t)(anUnit(dev) | (an.failed[dev] ? 0x20 : 0)));
        return AN_OK;
    case 3:
        if (len > 0 && len <= AN_BLOCK + 64)
            anSend(dev, buf, len);
        return AN_OK;
    case 4:
        if (an.n > 0 && an.from == dev)
        {
            uint32_t n = len != 0 && len < an.n ? len : an.n;
            for (uint32_t i = 0; i < n; i++)
                adWr((uint16_t)(buf + i), an.answer[i]);
            anSet16((uint16_t)(d + 3), (uint16_t)n);
            an.n = 0;
            return AN_OK;
        }
        if ((dev == AN_NET || dev == AN_NET2) && !an.none && !an.failed[dev] && fnU[dev - AN_NET].proto != FP_NONE)
        {
            an.busy = dev;
            an.step = 1;
            int r = fnStart(anFor(dev), 'S', 0, 0, 0);
            if (r != FN_PENDING)
                anDone(r);
            return 0;
        }
        an.none = false;
        return AN_NAK;
    }
    return AN_OK;
}

// ---------------------------------------------------------------------------
// The blocks in memory
// ---------------------------------------------------------------------------
static uint8_t anRun(uint16_t d, uint8_t cmd)
{
    uint8_t dev = adRd((uint16_t)(d + 16)) & 15, unit = adRd((uint16_t)(d + 9)) & 15;
    switch (dev)
    {
    case AN_KEYS:
        if (cmd == 1)
            anSays(d, 1, 0, 0);
        if (cmd != 4)
            return AN_OK;
        if (anKeyIn == anKeyOut)
            return AN_NAK;
        adWr(an16((uint16_t)(d + 1)), anKeyQ[anKeyOut++ % sizeof(anKeyQ)]);
        return AN_OK;
    case AN_PRINTER:                                    // It is there, but does not print.
        if (cmd == 1)
            anSays(d, 16, 0, 0);
        return AN_OK;
    case AN_DISK: case AN_DISK + 1:
        if (cmd == 1)
            anSays(d, AN_BLOCK, 1, anDrive[dev - AN_DISK].size != 0 ? 0x40 : 0x43);
        return cmd < 3 ? AN_OK : anBlock(d, dev - AN_DISK, cmd);
    case AN_TAPE:
        if (unit > 1)
            return AN_TIMEOUT;
        if (cmd == 1)
            anSays(d, AN_BLOCK, 1, (uint8_t)((anDrive[2].size != 0 ? 0 : 0x03) | (anDrive[3].size != 0 ? 0 : 0x30)));
        return cmd < 3 ? AN_OK : anBlock(d, 2 + unit, cmd);
    case AN_CLOCK: case AN_NET: case AN_NET2: case AN_FUJI:
        return anFuji(d, dev, cmd);
    }
    return AN_TIMEOUT;
}

static void anPoll(void)                                // About each millisecond.
{
    if (an.busy)
    {
        int r = fnPoll();
        if (r != FN_PENDING)
            anDone(r);
    }
    uint8_t c = adRd(anPcb);
    if (c >= 1 && c <= 3)
    {
        uint16_t at = anPcb;
        if (c == 3)
            anPcb = an16((uint16_t)(at + 1));
        adWr(at, (uint8_t)(0x80 | c));
    }
    int n = adRd((uint16_t)(anPcb + 3));
    for (int i = 0; i < n && i < 15; i++)
    {
        uint16_t d = (uint16_t)(anPcb + 4 + i * 21);
        c = adRd(d);
        if (c < 1 || c > 4)
            continue;
        c = anRun(d, c);
        if (c != 0)
            adWr(d, c);
    }
}
#pragma GCC pop_options
