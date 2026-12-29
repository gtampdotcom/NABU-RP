// napp_fujilx.inl - a FujiNet on the Lynx's ComLynx. After napp_lobby.inl.
// A packet is the device, its length (high byte first), the command and what it takes, and all of that exclusive-ored. It
// is answered 06 (it came well) or 15; then, done, what it says as a packet with no device, or 06 or 15 again.
//   lxPut(v)   a byte the Lynx sent.    lxPoll()  about each line.    lxByte()  the next byte for the Lynx, -1: none.
// Command F0 (the port, low byte first, and the host) makes of the cable a stream: what it says goes to there as it is
// and what comes is said, until the Lynx is reset. (Not: Redeye, by which cartridges for several Lynxes would play.)
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
enum { LX_ACK = 0x06, LX_NAK = 0x15 };
static struct
{
    uint8_t        dev, cmd, a[4], np, sum, said;       // said: LX_ACK or LX_NAK, to be sent before the answer.
    bool           busy, reply;
    uint16_t       at, len;
    const uint8_t *out;
    uint32_t       outN, outAt;                         // The answer, its length before it and its sum after it.
    uint8_t        outSum;
    uint32_t       when;
} lx;

static void lxReset(void)
{
    memset(&lx, 0, sizeof(lx));
    fnStreamOn = false;
}

static int lxNext(void)
{
    if (lx.said != 0)
    {
        int v = lx.said;
        lx.said = 0;
        return v;
    }
    if (!lx.reply)
        return -1;
    uint32_t i = lx.outAt++;
    if (i < 2)
        return i == 0 ? (int)(lx.outN >> 8) : (int)(lx.outN & 255);
    if (i < lx.outN + 2)
    {
        lx.outSum ^= lx.out[i - 2];
        return lx.out[i - 2];
    }
    lx.reply = false;
    return lx.outSum;
}

static void lxDone(int r)
{
    bool net = lx.dev != 0x70 && lx.dev != 0x45;
    lx.busy = false;
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: comlynx = %d, %u bytes %02X %02X %02X", r, (unsigned)fnAnsN, fnAns[0], fnAns[1], fnAns[2]);
#endif
    if (r == FN_OK && (fnAnsN > 0 || (!net && lx.cmd == 0xDD)))
    {
        lx.out    = fnAns;
        lx.outN   = fnAnsN;
        lx.outAt  = 0;
        lx.outSum = 0;
        lx.reply  = true;
        return;
    }
    lx.said = r == FN_OK ? LX_ACK : LX_NAK;
}

static void lxPoll(void)
{
    if (!lx.busy || lx.said != 0)
        return;
    int r = fnPoll();
    if (r != FN_PENDING)
        lxDone(r);
}

static void lxRun(void)
{
    uint32_t n = lx.len - 1u - lx.np;
    uint8_t  a1 = lx.a[0], a2 = lx.a[1];
    if (n > FN_IN - 260)
        n = FN_IN - 260;
    memset(fnInBuf + n, 0, 260);
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: comlynx %02X, %02X (%c), %02X %02X, %u bytes", lx.dev, lx.cmd, lx.cmd >= 32 && lx.cmd < 127 ? lx.cmd : '.', a1, a2, (unsigned)n);
    if (getenv("FNMB") != NULL && lx.dev == 0x70)
        debugf("mailbox: comlynx data %02X %02X %02X %02X %02X %02X", fnInBuf[0], fnInBuf[1], fnInBuf[2], fnInBuf[3], fnInBuf[4], fnInBuf[5]);
#endif
    if (lx.np == 1 && lx.dev > 0x70 && (lx.cmd == 0xFC || lx.cmd == 'T'))      // One byte is the mode, elsewhere the second.
        a2 = a1;
    if (lx.dev == 0x70 && lx.cmd == 0xE2)
        a2 = (uint8_t)(a2 << 4 | (lx.a[2] & 15));
    if (lx.dev == 0x70 && lx.cmd == 0xF0)
        a1 = lx.a[1], a2 = lx.a[0], n = 64;
    if (lx.dev > 0x70 && lx.cmd == 'W')
        a1 = (uint8_t)n, a2 = (uint8_t)(n >> 8);
    if (lx.dev > 0x70 && lx.cmd == 'R')                 // All that there is, which the Lynx has asked for just before.
    {
        n = fnStart(lx.dev, 'S', 0, 0, 0) == FN_OK && fnAnsN >= 2 ? (uint32_t)(fnAns[0] | (fnAns[1] << 8)) : 0;
        if (n > 1024)
            n = 1024;
        if (n == 0)
        {
            lxDone(FN_ERR);
            return;
        }
        a1 = (uint8_t)n, a2 = (uint8_t)(n >> 8);
        n  = 0;
    }
    lx.busy = true;
    int r = fnStart(lx.dev, lx.cmd, a1, a2, n);
    if (r != FN_PENDING)
    {
        lx.said = 0;
        lxDone(r);
        if (lx.said != 0)                               // Two of them: the packet's own is first.
            lx.busy = false;
    }
}

static uint8_t lxAfter;                                 // What is said once the packet's own has gone.
static void lxPut(uint8_t v)
{
    if (fnStreamOn)
    {
        fnStreamOut(v);
        return;
    }
    uint32_t now = napp->millis();
    if (lx.at > 0 && now - lx.when > 1000)
        lx.at = 0;
    lx.when = now;
    if (lx.at == 0)
    {
        if (v != 0x45 && (v < 0x70 || v > 0x78))        // (Its LX_ACK for an answer.)
            return;
        memset(&lx, 0, sizeof(lx));
        lx.when = now;
        lx.dev  = v;
        lx.at   = 1;
        return;
    }
    uint32_t i = lx.at++;
    if (i == 1)
        lx.len = (uint16_t)(v << 8);
    else if (i == 2)
    {
        lx.len |= v;
        if (lx.len == 0 || lx.len > 2048)
            lx.at = 0;
    }
    else if (i < lx.len + 3u)
    {
        lx.sum ^= v;
        i -= 3;
        if (i == 0)
        {
            lx.cmd = v;
            lx.np  = fnParams(lx.dev, v, lx.len - 1u);
        }
        else if (i <= lx.np)
            lx.a[i - 1] = v;
        else if (lbReady())
            fnInBuf[i - 1 - lx.np] = v;
    }
    else
    {
        lx.at = 0;
        if (v != lx.sum || !lbReady())
        {
            lx.said = LX_NAK;
            return;
        }
        lxRun();
        lxAfter = lx.said;
        lx.said = LX_ACK;
    }
}

static int lxByte(void)                                 // lxNext(), and the second LX_ACK or LX_NAK.
{
    int v = lxNext();
    if (v >= 0 && lxAfter != 0 && lx.said == 0 && !lx.reply && !lx.busy)
    {
        lx.said = lxAfter;
        lxAfter = 0;
    }
    if (v < 0 && fnStreamOn)                            // (It is asked when the Lynx has said nothing for some time.)
    {
        fnStreamPump();
        v = fnStreamIn();
    }
    return v;
}
#pragma GCC pop_options
