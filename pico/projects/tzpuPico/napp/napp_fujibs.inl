// napp_fujibs.inl - a FujiNet at the other end of a computer's port, as fujinet-firmware's lib/bus/rs232 is: FujiBus packets in SLIP
// frames, a byte at a time. After napp_lobby.inl; the commands are napp_fuji.inl's. For the H89's 82C55 and the Model II's SIO.
//   A packet: device, command, its length (2 bytes), a checksum, which parameters there are, those, then data. An answer: the
//   same device, 06h (or 15h: it was not done), and its data.
// bsPut(byte): from the computer. bsGet(): to it, -1 there is none; bsHas(): is there one? bsPoll(), some times a picture. bsReset().
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
#define BS_IN           (FN_IN - 200)
#define BS_OUT          0x2100
static uint8_t bsIn[BS_IN] NN_BIG, bsOut[BS_OUT * 2] NN_BIG;
static struct
{
    uint32_t in, out, at;
    uint8_t  dev, cmd;
    bool     esc, busy, over;
} bs;

static void bsReset(void)   { memset(&bs, 0, sizeof(bs)); }

static uint8_t bsSum(uint32_t c, const uint8_t *p, uint32_t n)
{
    while (n-- > 0)
    {
        c += *p++;
        c = (c >> 8) + (c & 0xFF);
    }
    return (uint8_t)c;
}

static void bsSlip(uint8_t v)
{
    if (v == 0xC0 || v == 0xDB)
    {
        bsOut[bs.out++] = 0xDB;
        v = v == 0xC0 ? 0xDC : 0xDD;
    }
    bsOut[bs.out++] = v;
}

static void bsDone(int r)
{
    uint32_t n = r == FN_OK ? fnAnsN : 0;
    if (n > BS_OUT - 16)
        n = BS_OUT - 16;
    uint8_t h[6] = { bs.dev, r == FN_OK ? 0x06 : 0x15, (uint8_t)(n + 6), (uint8_t)((n + 6) >> 8), 0, 0 };
    h[4] = bsSum(bsSum(0, h, 6), fnAns, n);
    bs.busy = false;
    bs.out  = bs.at = 0;
    bsOut[bs.out++] = 0xC0;
    for (int i = 0; i < 6; i++)
        bsSlip(h[i]);
    for (uint32_t i = 0; i < n; i++)
        bsSlip(fnAns[i]);
    bsOut[bs.out++] = 0xC0;
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("fujibus: %d, %u bytes", r, (unsigned)n);
#endif
}

static void bsRun(uint32_t n)
{
    static const uint8_t many[8] = { 0, 1, 2, 3, 4, 2, 4, 4 };
    uint8_t  a[8] = { 0 }, sum = bsIn[4];
    if (n < 6 || (uint32_t)(bsIn[2] | bsIn[3] << 8) != n)
        return;
    bsIn[4] = 0;
    if (bsSum(0, bsIn, n) != sum)
        return;
    uint8_t  k = many[bsIn[5] & 7];
    uint8_t *d = bsIn + 6 + k;
    n = n >= 6u + k ? n - 6 - k : 0;
    memcpy(a, bsIn + 6, k);
    bs.dev = bsIn[0], bs.cmd = bsIn[1];
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("fujibus: device %02X %02X, fields %02X, %02X %02X %02X %02X, %u bytes", bs.dev, bs.cmd, bsIn[5], a[0], a[1], a[2], a[3], (unsigned)n);
#endif
    if (!lbReady())
    {
        fnAnsN = 0;
        bsDone(FN_NAK);
        return;
    }
    memcpy(fnInBuf, d, n);
    memset(fnInBuf + n, 0, 200);
    if (bs.dev != 0x70 && bs.cmd == '%' && k == 4)      // SEEK: the engine has the place as data.
        memcpy(fnInBuf, a, n = 4);
    if (bs.dev != 0x70 && bs.cmd == 'W' && k == 0)
        a[0] = (uint8_t)n, a[1] = (uint8_t)(n >> 8);
    if (bs.dev == 0x70 && bs.cmd == 0xE2 && k == 3)     // A disk's path: slot, host, mode.
        a[1] = (uint8_t)(a[1] << 4 | (a[2] & 15));
    bs.busy = true;
    int r = fnStart(bs.dev, bs.cmd, a[0], a[1], n);
    if (r != FN_PENDING)
        bsDone(r);
}

static void bsPut(uint8_t v)
{
    if (v == 0xC0)                                      // A frame's end, or its start.
    {
        uint32_t n = bs.over ? 0 : bs.in;
        bs.in  = 0;
        bs.esc = bs.over = false;
        if (n > 0 && !bs.busy)
        {
            bs.out = bs.at = 0;                         // What was not read of the last one is gone.
            bsRun(n);
        }
        return;
    }
    if (v == 0xDB && !bs.esc)
    {
        bs.esc = true;
        return;
    }
    if (bs.esc)
        v = v == 0xDC ? 0xC0 : v == 0xDD ? 0xDB : v;
    bs.esc = false;
    if (bs.in < BS_IN)
        bsIn[bs.in++] = v;
    else
        bs.over = true;
}
static bool bsHas(void)     { return bs.at < bs.out; }
static int  bsGet(void)     { return bs.at < bs.out ? bsOut[bs.at++] : -1; }

static void bsPoll(void)
{
    if (!bs.busy)
        return;
    int r = fnPoll();
    if (r != FN_PENDING)
        bsDone(r);
}
#pragma GCC pop_options
