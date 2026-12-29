// napp_fujisp.inl - a FujiNet on an Apple's SmartPort, for the card in slot 7. After napp_lobby.inl.
// Unit 1 is the hard disk, 2 the FUJI device, 3 the network (which of eight: the list's last byte, when it has it), 4 the
// clock. A CONTROL call is a command with its data; what that answers is had by the next STATUS call. A STATUS call may
// be a command too. The program goes on once the network has answered (spTrap() leaves the 6502 where it is until then).
// Before it: RD(), WR(), cPC, cS, cA, cX, cY, cC, cZ, cN, SP_WAIT (its cycles), SP_BLOCK(write, block, address) a block
// of the hard disk (0, or the error), SP_BLOCKS how many there are (0: no disk).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
#define SP_QUEUE    1024
static uint8_t  spQueue[SP_QUEUE] NN_BIG;
static uint16_t spQueued;
static uint8_t  spNet = 1;                              // The network unit of a call without one.
static bool     spBusy;

static void spReset(void)
{
    spBusy   = false;
    spQueued = 0;
    spNet    = 1;
}

static uint16_t sp16(uint16_t a) { return (uint16_t)(RD(a) | RD((uint16_t)(a + 1)) << 8); }

static void spSay(uint16_t to, const uint8_t *d, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        WR((uint16_t)(to + i), d[i]);
    cX = (uint8_t)n;
    cY = (uint8_t)(n >> 8);
}

static uint8_t spStatus(uint8_t unit, uint8_t code, uint16_t to)        // The device's own: 0 its state, 3 what it is too.
{
    static const char *const name[] = { "FUJINET_DISK_0", "THE_FUJI", "NETWORK", "FN_CLOCK" };
    static const uint8_t     type[] = { 0x02, 0x10, 0x11, 0x13 }, state[] = { 0xF8, 0x30, 0x70, 0x30 };
    uint8_t d[25];
    memset(d, 0, sizeof(d));
    if (unit == 0)
    {
        d[0] = 4;
        spSay(to, d, 8);
        return 0;
    }
    uint32_t n = unit == 1 ? SP_BLOCKS : 0;
    d[0] = unit == 1 && n == 0 ? 0xE8 : state[unit - 1];
    d[1] = (uint8_t)n;
    d[2] = (uint8_t)(n >> 8);
    d[3] = (uint8_t)(n >> 16);
    if (code == 0)
    {
        spSay(to, d, 4);
        return 0;
    }
    d[4] = (uint8_t)strlen(name[unit - 1]);
    memset(d + 5, ' ', 16);
    memcpy(d + 5, name[unit - 1], d[4]);
    d[21] = type[unit - 1];
    d[22] = unit == 1 ? 0x20 : 0;
    d[24] = 1;
    spSay(to, d, 25);
    return 0;
}

static int spCommand(uint8_t dev, uint8_t cmd, uint16_t from, uint32_t n)
{
    uint8_t a[4] = { 0 }, np = fnParams(dev, cmd, n);
    if (!lbReady())
        return FN_NODEV;
    for (int i = 0; i < np; i++)
        a[i] = RD(from++);
    n -= np;
    if (n > FN_IN - 260)
        n = FN_IN - 260;
    for (uint32_t i = 0; i < n; i++)
        fnInBuf[i] = RD((uint16_t)(from + i));
    memset(fnInBuf + n, 0, 260);
#ifdef NAPP_HOST
    if (getenv("FNMB") != NULL)
    {
        char t[80];
        snprintf(t, sizeof(t), "mailbox: smartport %02X, %02X (%c), %02X %02X, %u bytes", dev, cmd, cmd >= 32 && cmd < 127 ? cmd : '.', a[0], a[1], (unsigned)n);
        napp->log(t);
    }
#endif
    if (np == 1 && dev > 0x70 && (cmd == 0xFC || cmd == 'T'))      // One byte is the mode, elsewhere the second.
        a[1] = a[0];
    if (dev == 0x70 && cmd == 0xE2)
        a[1] = (uint8_t)(a[1] << 4 | (a[2] & 15));
    if (dev > 0x70 && cmd == 'W')
        a[0] = (uint8_t)n, a[1] = (uint8_t)(n >> 8);
    return fnStart(dev, cmd, a[0], a[1], n);
}

static int spRead(uint8_t dev, uint32_t max)            // What there is, no more than that.
{
    if (!lbReady())
        return FN_NODEV;
    uint32_t n = fnStart(dev, 'S', 0, 0, 0) == FN_OK && fnAnsN >= 2 ? (uint32_t)(fnAns[0] | (fnAns[1] << 8)) : 0;
    if (n > max)
        n = max;
    return n == 0 ? FN_ERR : fnStart(dev, 'R', (uint8_t)n, (uint8_t)(n >> 8), 0);
}

// The call: JSR here, then the command and the list's address. at: this byte's own address.
static void spTrap(uint16_t at)
{
    uint8_t  lo = (uint8_t)(cS + 1), hi = (uint8_t)(cS + 2);
    uint16_t p = (uint16_t)(RD((uint16_t)(0x100 | lo)) | RD((uint16_t)(0x100 | hi)) << 8);
    uint8_t  cmd = RD((uint16_t)(p + 1)), err = 0;
    uint16_t list = sp16((uint16_t)(p + 2)), buf = sp16((uint16_t)(list + 2));
    uint8_t  count = RD(list), unit = RD((uint16_t)(list + 1)), code = RD((uint16_t)(list + 4));
    uint8_t  net = cmd >= 8 ? (count >= 5 ? RD((uint16_t)(list + 6)) : spNet) : (count >= 4 ? RD((uint16_t)(list + 5)) : spNet);
    uint8_t  dev = unit == 2 ? 0x70 : unit == 4 ? 0x45 : (uint8_t)(0x70 + (net >= 1 && net <= 8 ? net : 1));
    int      r = FN_OK;
    bool     asked = spBusy;
    if (!spBusy)
        cX = cY = 0;
    if (spBusy)
        r = fnPoll();
    else if (unit > 4)
        err = 0x28;
    else if (cmd == 0 && (unit <= 1 || code == 0 || code == 3))
        err = code == 0 || code == 3 ? spStatus(unit, code, buf) : 0x21;
    else if (cmd == 0 && spQueued > 0)
    {
        spSay(buf, spQueue, spQueued);
        spQueued = 0;
    }
    else if (cmd == 0)
        asked = true, r = spCommand(dev, code, 0, 0);
    else if ((cmd == 1 || cmd == 2) && unit == 1)
    {
        uint32_t b = (uint32_t)(sp16((uint16_t)(list + 4)) | RD((uint16_t)(list + 6)) << 16);
        err = SP_BLOCKS == 0 ? 0x2F : b >= SP_BLOCKS ? 0x2D : SP_BLOCK(cmd == 2, b, buf);
        cX  = 0;
        cY  = 2;
    }
    else if (cmd == 4 && unit >= 2)
    {
        spQueued = 0;
        if (unit == 3 && code == SP_SET_UNIT)
            spNet = RD((uint16_t)(buf + 2));
        else
            asked = true, r = spCommand(dev, code, (uint16_t)(buf + 2), sp16(buf));
    }
    else if (cmd == 8 && unit == 3)
        asked = true, r = spRead(dev, sp16((uint16_t)(list + 4)));
    else if (cmd == 9 && unit == 3)
        asked = true, r = spCommand(dev, 'W', buf, sp16((uint16_t)(list + 4)));
    else if (cmd >= 1 && cmd <= 9 && (cmd == 1 || cmd == 2 || cmd >= 8))
        err = 0x27;                                     // The rest (format, init, open, close): done.
    else if (cmd > 9)
        err = 0x01;
    spBusy = r == FN_PENDING;
    if (spBusy)
    {
        cPC = at;
        SP_WAIT;
        return;
    }
#ifdef NAPP_HOST
    if (getenv("FNMB") != NULL && unit >= 2)
    {
        char t[120];
        snprintf(t, sizeof(t), "mailbox: smartport call %u, unit %u.%u, code %02X: r %d, %u bytes, queued %u: %.24s", cmd, unit, net, code, r, (unsigned)fnAnsN, spQueued,
                 asked && r == FN_OK && fnAnsN > 24 ? (const char *)fnAns : "");
        napp->log(t);
    }
#endif
    if (asked)
    {
        if (r != FN_OK)
            err = 0x27;
        else if (cmd == 4)
        {
            spQueued = (uint16_t)(fnAnsN < SP_QUEUE ? fnAnsN : SP_QUEUE);
            memcpy(spQueue, fnAns, spQueued);
        }
        else if (cmd != 9)
            spSay(buf, fnAns, fnAnsN);
    }
    p = (uint16_t)(p + 3);
    WR((uint16_t)(0x100 | lo), (uint8_t)p);
    WR((uint16_t)(0x100 | hi), (uint8_t)(p >> 8));
    cA = cZ = cN = err;
    cC = err != 0;
}
#pragma GCC pop_options
