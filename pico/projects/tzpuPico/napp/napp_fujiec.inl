// napp_fujiec.inl - a FujiNet on a Commodore's serial bus: devices 16 (the network), 29 (the clock) and 30 (the FUJI
// device), each on channel 15. After napp_lobby.inl.
// Two bytes are a command: 1 or 2 and what it is; after a 2, what is sent next are its parameters and data. Its answer
// is read from there: 0 (done) or 1 (not), and what it says.
// The first programs did it another way, which is here too: the command and all that is its own at once, its answer with
// no 0 or 1 before it; and the network's address as the name of a file on another channel, read as one.
//   ieIs(dev)    whether it is one of them.   ieListen(dev), ieSecond(v), iePut(v), ieEnd()   the computer talks to it.
//   ieTalk(dev)  it talks.   ieGet(&v, &last)   a byte: 1, 0 there is none, -1 not yet.   ieWaits(): not yet done.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
static struct
{
    uint8_t  dev, second, talker;                       // The one that listens (0: none), its channel; the one that talks.
    uint8_t  cmd, cmdDev, head[2];
    bool     more, busy;                                // The next bytes are the command's; the network is at it.
    uint16_t n;                                         // Bytes sent this time.
    bool     had, bad;                                  // There is an answer; it was refused.
    uint32_t at, size;
    bool     old;                                       // The first programs' way: no 0 or 1.
    uint8_t  file;                                      // 1: an address is open as one, 2: asked how much there is, 3: its bytes.
} ie;

static void ieReset(void)        { memset(&ie, 0, sizeof(ie)); }
static bool ieIs(uint8_t dev)    { return dev == 16 || dev == 29 || dev == 30; }

static void ieDone(int r)
{
    ie.busy = false;
    ie.had  = true;
    ie.bad  = r != FN_OK;
    ie.at   = ie.old;
    ie.size = r == FN_OK ? fnAnsN : 0;
}

static bool ieWaits(void)
{
    if (ie.busy)
    {
        int r = fnPoll();
        if (r != FN_PENDING)
            ieDone(r);
    }
    return ie.busy;
}

static void ieListen(uint8_t dev)
{
    ie.dev    = dev;
    ie.second = 0x60;
    ie.n      = 0;
}
static void ieTalk(uint8_t dev)  { ie.talker = dev; }
static void ieSecond(uint8_t v)  { ie.second = v; }

#ifdef NABU_HOST
static uint8_t ieDbg[120];
#endif
static void iePut(uint8_t v)
{
#ifdef NABU_HOST
    if (ie.n < 120)
        ieDbg[ie.n] = v;
#endif
    if ((ie.second & 15) != 15)                         // A file's name.
    {
        if ((ie.second & 0xF0) == 0xF0 && ie.n < 256 && lbReady())
            fnInBuf[ie.n++] = v;
        return;
    }
    if (!ie.more && ie.n < 2)
        ie.head[ie.n] = v;
    if ((ie.more || ie.n >= 1) && ie.n < FN_IN - 260 && lbReady())
        fnInBuf[ie.n] = v;
    if (ie.n < 0xFFFF)
        ie.n++;
}

static void ieRun(uint32_t n)
{
    uint8_t dev = ie.cmdDev == 16 ? 0x71 : ie.cmdDev == 29 ? 0x45 : 0x70, cmd = ie.cmd, a[4] = { 0 };
    if (!lbReady())
    {
        ieDone(FN_NODEV);
        return;
    }
    if (n > FN_IN - 260)
        n = FN_IN - 260;
    uint8_t np = cmd == 'R' && n >= 2 ? 2 : fnParams(dev, cmd, n);
    memcpy(a, fnInBuf, np);
    n -= np;
    memmove(fnInBuf, fnInBuf + np, n);
    memset(fnInBuf + n, 0, 260);
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: iec %02X, %02X (%c), %02X %02X, %u bytes", dev, cmd, cmd >= 32 && cmd < 127 ? cmd : '.', a[0], a[1], (unsigned)n);
#endif
    if (np == 1 && dev > 0x70 && (cmd == 0xFC || cmd == 'T'))           // One byte is the mode, elsewhere the second.
        a[1] = a[0];
    if (dev == 0x70 && cmd == 0xE2)
        a[1] = (uint8_t)(a[1] << 4 | (a[2] & 15));
    if (dev > 0x70 && cmd == 'W')
        a[0] = (uint8_t)n, a[1] = (uint8_t)(n >> 8);
    if (dev > 0x70 && cmd == 'R')                       // What there is, no more than was asked for.
    {
        uint32_t has = fnStart(dev, 'S', 0, 0, 0) == FN_OK && fnAnsN >= 2 ? (uint32_t)(fnAns[0] | (fnAns[1] << 8)) : 0;
        uint32_t max = (uint32_t)(a[0] | (a[1] << 8));
        if (has > max)
            has = max;
        if (has == 0)
        {
            ieDone(FN_ERR);
            return;
        }
        a[0] = (uint8_t)has, a[1] = (uint8_t)(has >> 8);
    }
    ie.had  = false;
    ie.busy = true;
    int r = fnStart(dev, cmd, a[0], a[1], n);
    if (r != FN_PENDING)
        ieDone(r);
}

static void ieEnd(void)
{
    uint8_t dev = ie.dev;
    ie.dev = 0;
    if (dev == 16 && (ie.second & 15) != 15)
    {
        if ((ie.second & 0xF0) == 0xE0 && ie.file != 0) // Closed.
        {
            ie.file = 0;
            fnStart(0x71, 'C', 0, 0, 0);
        }
        else if ((ie.second & 0xF0) == 0xF0 && ie.n > 0 && lbReady())
        {
            memset(fnInBuf + ie.n, 0, 260);
            ie.old  = true;
            ie.had  = false;
            ie.busy = true;
            ie.file = 1;
            int r = fnStart(0x71, 'O', 12, 0, ie.n);
            if (r != FN_PENDING)
                ieDone(r);
            if (!ie.busy && ie.bad)
                ie.file = 0;
        }
        return;
    }
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL && dev != 0)
    {
        char hex[400] = "";
        for (int i = 0; i < ie.n && i < 120; i++)
            sprintf(hex + i * 3, "%02X ", ieDbg[i]);
        debugf("mailbox: iec to %u, channel %02X, %u bytes: %s", dev, ie.second, ie.n, hex);
    }
#endif
    if (dev == 0 || (ie.second & 15) != 15 || ie.n == 0)
        return;
    if (ie.more && dev == ie.cmdDev)
    {
        ie.more = false;
        ieRun(ie.n);
        return;
    }
    ie.more = false;
    ie.old = ie.head[0] >= 0xC0 && (ie.n == 1 || ie.n > 2);
    if (ie.old)
    {
        uint32_t from = ie.head[0] == 0xDE ? 3 : 1, n = ie.n - from;    // A key's length, then the key.
        ie.cmdDev = dev;
        ie.cmd    = ie.head[0];
        if (ie.cmd == 0xDE && ie.n >= 3 && (uint32_t)(fnInBuf[1] | (fnInBuf[2] << 8)) < n)
            n = fnInBuf[1] | (fnInBuf[2] << 8);
        if (ie.n < from)
            n = 0;
        if (lbReady())
            memmove(fnInBuf, fnInBuf + from, n);
        ieRun(n);
        return;
    }
    if (ie.n != 2 || (ie.head[0] != 1 && ie.head[0] != 2))
    {
        ieDone(FN_ERR);
        return;
    }
    ie.cmdDev = dev;
    ie.cmd    = ie.head[1];
    if (ie.head[0] == 2)
    {
        ie.more = true;
        ie.had  = false;
    }
    else
        ieRun(0);
}

static int ieGet(uint8_t *v, bool *last)
{
    *last = false;
    if (ieWaits())
        return -1;
    bool file = ie.file != 0 && ie.talker == 16;
    if (file && !(ie.file == 3 && ie.had))              // The next of the file: how much there is, then that.
    {
        uint32_t has = 0;
        if (ie.file == 2)
        {
            has     = !ie.bad && ie.size >= 2 ? (uint32_t)(fnAns[0] | (fnAns[1] << 8)) : 0;
            ie.had  = false;
            ie.file = 1;
            if (has == 0)
                return 0;
        }
        ie.more = has > 512;
        if (ie.more)
            has = 512;
        ie.file = has != 0 ? 3 : 2;
        ie.old  = true;
        ie.busy = true;
        int r = fnStart(0x71, has != 0 ? 'R' : 'S', (uint8_t)has, (uint8_t)(has >> 8), 0);
        if (r != FN_PENDING)
            ieDone(r);
        return -1;
    }
    if (!ie.had || (ie.old && ie.at > ie.size))
    {
        ie.had = false;
        return 0;
    }
    *v    = ie.at == 0 ? ie.bad : fnAns[ie.at - 1];
    *last = ie.at == ie.size && !(file && ie.more);
    if (ie.at++ >= ie.size)
        ie.had = false;
    return 1;
}
#pragma GCC pop_options
