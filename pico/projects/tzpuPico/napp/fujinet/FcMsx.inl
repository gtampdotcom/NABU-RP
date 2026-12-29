// FcMsx.inl - what an MSX's program has of a FujiNet: the MSX-UNAPI implementation "FUJINET", as fujinet-lib's
// bus/msx/fujinet-unapi-msx.h has it. Its ROM is made here, in slot 2: its routines are an instruction of this emulator's
// (ED FC to ED FE) each, which does it all.
//   A program finds it with EXTBIO (DE = 2222h, the name at F847h), or, before the BIOS has started it, by the name at 4010h.
//   The entry: A 0 what it is, 1 a command with bytes to send, 2 with an answer; HL: device, command, how many parameters
//   (their kinds), four of them, the buffer, its length. L back: 1 if it was done.
// An older way is there for a cartridge that has it (M.U.L.E.): the FujiNet's own registers over the cartridge's last bytes:
//   BFFCh a byte that came, BFFDh bit 7: there is one (bit 6: a FujiNet), BFFEh a byte to send, BFFFh 6: back to the FujiNet's program. The bytes
//   are its bus's packets: C0h, device, command, length, sum, kinds, parameters, data, C0h (DB DC a C0h in it, DB DD a DBh).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
#define MU_SLOT     2
#define MU_INIT     0x4020
#define MU_EXTBIO   0x4024
#define MU_ENTRY    0x4028
static uint8_t  muRom[0x400] NN_BIG;
static uint8_t  muState;                                // 0 nothing; 1 a command is under way; 2 it is done: muSaid.
static int      muSaid;

static uint8_t muGet(uint16_t a)            { return ZGET(a); }
static uint16_t muGet2(uint16_t a)          { return (uint16_t)(muGet(a) | (muGet((uint16_t)(a + 1)) << 8)); }

static void muMake(void)
{
    memset(muRom, 0xFF, sizeof(muRom));
    memcpy(muRom, "AB", 2);
    memset(muRom + 2, 0, 14);
    muRom[2] = (uint8_t)MU_INIT;
    muRom[3] = MU_INIT >> 8;
    memcpy(muRom + 0x10, "FUJINET", 8);
    for (int i = 0; i < 3; i++)
        memcpy(muRom + 0x20 + i * 4, (const uint8_t[]){ 0xED, (uint8_t)(0xFC + i), 0xC9 }, 3);
    muState = 0;
}

static void muInit(void)                                // Its hook at EXTBIO, once.
{
    if (muGet(0xFFCA) == 0xF7 && muGet(0xFFCB) == MU_SLOT)
        return;
    static const uint8_t hook[5] = { 0xF7, MU_SLOT, (uint8_t)MU_EXTBIO, MU_EXTBIO >> 8, 0xC9 };
    for (int i = 0; i < 5; i++)
        ZPUT((uint16_t)(0xFFCA + i), hook[i]);
    ZPUT(0xFB20, muGet(0xFB20) | 1);                    // HOKVLD: there is one.
}

static void muExtbio(void)
{
    static const char name[] = "FUJINET";
    if (zDE != 0x2222)
        return;
    for (int i = 0; i < 8; i++)
        if (toupper(muGet((uint16_t)(0xF847 + i))) != name[i])
            return;
    if (zA == 0)                                        // How many there are.
        zB++;
    else if (zA == 1)                                   // Where the first one is: its slot, no RAM segment, its entry.
    {
        zA  = MU_SLOT;
        zB  = 0xFF;
        zHL = MU_ENTRY;
    }
    else
        zA--;
}

static void muDone(int r, uint16_t p)
{
    bool ok = r == FN_OK;
    muState = 0;
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: %d, %u bytes", r, (unsigned)fnAnsN);
#endif
    if (ok && zA == 2)
    {
        uint16_t to = muGet2((uint16_t)(p + 7)), n = muGet2((uint16_t)(p + 9));
        for (uint32_t i = 0; i < n; i++)
            ZPUT((uint16_t)(to + i), i < fnAnsN ? fnAns[i] : 0);
        z.t += n * 21;
    }
    zHL = ok;
}

static const uint8_t muMany[8] = { 0, 1, 2, 3, 4, 2, 4, 4 };    // Bytes of parameters, by their kind.

// A command with k bytes of parameters and n of data, which are in fnInBuf: fnStart()'s answer.
static int muStart(uint8_t dev, uint8_t cmd, uint8_t *a, uint32_t k, uint32_t n)
{
    memset(fnInBuf + n, 0, 260);
    if (dev != 0x70 && cmd == '%' && k == 4)            // SEEK: the engine has the place as data.
        memcpy(fnInBuf, a, n = 4);
    if (dev == 0x70 && cmd == 0xE2 && k == 3)           // A disk's path: slot, host, mode.
        a[1] = (uint8_t)(a[1] << 4 | (a[2] & 15));
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: device %02X %02X, %u: %02X %02X %02X %02X, %u bytes", dev, cmd, (unsigned)k, a[0], a[1], a[2], a[3], (unsigned)n);
#endif
    return fnStart(dev, cmd, a[0], a[1], n);
}

static void muCall(void)
{
    uint16_t p = zHL;
    if (zA != 1 && zA != 2)                             // What it is: version 1.0, its name.
    {
        zBC = 0x0100;
        zDE = 0x0100;
        zHL = 0x4010;
        return;
    }
    if (muState == 1)                                   // Come to again until it is done.
    {
        z.pc -= 2;
        z.t  += 60;
        return;
    }
    if (muState == 2)
    {
        muDone(muSaid, p);
        return;
    }
    uint8_t  dev = muGet(p), cmd = muGet((uint16_t)(p + 1)), kinds = muGet((uint16_t)(p + 2)), a[4] = { 0 };
    uint32_t k = muMany[kinds & 7], n = zA == 1 ? muGet2((uint16_t)(p + 9)) : 0;
    uint16_t from = muGet2((uint16_t)(p + 7));
    if (!lbReady())
    {
        muDone(FN_NAK, p);
        return;
    }
    for (uint32_t i = 0; i < k; i++)
        a[i] = muGet((uint16_t)(p + 3 + i));
    if (n > FN_IN - 260)
        n = FN_IN - 260;
    for (uint32_t i = 0; i < n; i++)
        fnInBuf[i] = muGet((uint16_t)(from + i));
    int r = muStart(dev, cmd, a, k, n);
    if (r != FN_PENDING)
    {
        muDone(r, p);
        return;
    }
    muState = 1;
    z.pc   -= 2;
}

// The port.
#define MW_MAX      (FN_IN - 200)
static uint8_t  mwIn[MW_MAX] NN_BIG, mwOut[1024 * 2 + 32] NN_BIG;
static uint32_t mwInN, mwOutN, mwOutAt;
static bool     mwOn, mwEsc, mwBusy;                    // mwOn: the cartridge uses it.
static uint8_t  mwDev;

static bool mwUsed(const uint8_t *d, uint32_t n)        // LD A,(BFFDh), and the other two, somewhere.
{
    int got = 0;
    for (uint32_t i = 0; i + 2 < n; i++)
        if (d[i + 2] == 0xBF)
            got |= d[i] == 0x3A && d[i + 1] == 0xFD ? 1 : (d[i] == 0x3A || d[i] == 0x2A || d[i] == 0x21) && d[i + 1] == 0xFC ? 2 :
                   (d[i] == 0x32 || d[i] == 0x21) && d[i + 1] == 0xFE ? 4 : 0;
    return got == 7;
}

static void mwStart(void)
{
    mwInN  = mwOutN = mwOutAt = 0;
    mwEsc  = mwBusy = false;
}

static void mwPut(uint8_t v)                            // One to it, in its way.
{
    if (v == 0xC0 || v == 0xDB)
    {
        mwOut[mwOutN++] = 0xDB;
        v = v == 0xC0 ? 0xDC : 0xDD;
    }
    mwOut[mwOutN++] = v;
}

static uint32_t mwSum(uint32_t sum, const uint8_t *p, uint32_t n)
{
    for (; n > 0; n--)
    {
        sum += *p++;
        sum  = (sum >> 8) + (sum & 0xFF);
    }
    return sum;
}

static void mwAnswer(int r)                             // The packet that says how it went: 6 done, 15h not; what was read.
{
    uint32_t n = r == FN_OK ? fnAnsN : 0;
    if (n > 1024)
        n = 1024;
    uint8_t h[6] = { mwDev, r == FN_OK ? 0x06 : 0x15, (uint8_t)(n + 6), (uint8_t)((n + 6) >> 8), 0, 0 };
    h[4]    = (uint8_t)mwSum(mwSum(0, h, 6), fnAns, n);
    mwBusy  = false;
    mwOutAt = 0;
    mwOutN  = 1;
    mwOut[0] = 0xC0;
    for (int i = 0; i < 6; i++)
        mwPut(h[i]);
    for (uint32_t i = 0; i < n; i++)
        mwPut(fnAns[i]);
    mwOut[mwOutN++] = 0xC0;
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: %d, %u bytes", r, (unsigned)n);
#endif
}

static void mwPacket(void)
{
    uint32_t n = mwInN, at = 6, k = 0;
    uint8_t  a[4] = { 0 }, kinds[8], nk = 0, sum = mwIn[4];
    mwInN = 0;
    if (n < 6 || (uint32_t)(mwIn[2] | mwIn[3] << 8) != n)
        return;
    mwIn[4] = 0;
    if ((uint8_t)mwSum(0, mwIn, n) != sum)
        return;
    mwDev = mwIn[0];
    kinds[nk++] = mwIn[5];
    while ((kinds[nk - 1] & 0x80) && nk < 8 && at < n)
        kinds[nk++] = mwIn[at++];
    for (uint8_t i = 0; i < nk; i++)
        for (uint8_t c = muMany[kinds[i] & 7]; c > 0 && at < n; c--, at++)
            if (k < 4)
                a[k++] = mwIn[at];
    if (!lbReady())
    {
        mwAnswer(FN_NAK);
        return;
    }
    n -= at;
    if (n > FN_IN - 260)
        n = FN_IN - 260;
    memcpy(fnInBuf, mwIn + at, n);
    int r = muStart(mwDev, mwIn[1], a, k, n);
    if (r == FN_PENDING)
        mwBusy = true;
    else
        mwAnswer(r);
}

static uint8_t mwGet(uint16_t a)
{
    if (a == 0xBFFD)
        return mwOutAt < mwOutN ? 0xC0 : 0x40;          // 40h: there is a FujiNet.
    return mwOutAt < mwOutN ? mwOut[mwOutAt++] : 0xFF;
}

static void mwSend(uint8_t v)
{
    if (v == 0xC0)
    {
        if (mwInN > 0 && !mwBusy)
            mwPacket();
        mwInN = 0;
        mwEsc = false;
        return;
    }
    if (v == 0xDB)
    {
        mwEsc = true;
        return;
    }
    if (mwEsc)
        v = v == 0xDC ? 0xC0 : 0xDB;
    mwEsc = false;
    if (mwInN < MW_MAX)
        mwIn[mwInN++] = v;
}

static void muPoll(void)
{
    if (muState != 1 && !mwBusy)
        return;
    int r = fnPoll();
    if (r == FN_PENDING)
        return;
    if (mwBusy)
    {
        mwAnswer(r);
        return;
    }
    muSaid  = r;
    muState = 2;
}
#pragma GCC pop_options
