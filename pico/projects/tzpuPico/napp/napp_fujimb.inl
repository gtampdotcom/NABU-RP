// napp_fujimb.inl - the mailbox of a FujiNet cartridge, for a console's emulator: registers that the console writes, and memory
// that it reads. A command is written (device, command, parameters and data), then a new sequence number; its answer is there
// when the number comes back. As fujinet-firmware's pico/common/src/fujimail.c does it; the commands are napp_fuji.inl's.
//
// Before including it (after napp_lobby.inl), offsets in the memory that the console sees, mbMem (MB_SIZE bytes, or MB_MEM, a
// memory that there is):
//   MB_DATA, MB_SLICE, MB_SLICES   the answer: how much is seen at once, and how many times that there is.
//   MB_STATUS        the status bytes (ACKSEQ the first), to MB_STATUS_END.
//   MB_PROTO         the protocol's version.
// Or another way to give the answer: MB_PAINT(ok), a statement, with MB_SLICE the longest answer (it is in mb.rx, mb.rxN bytes; mb.seq
// the number); and then the console's registers are its emulator's, which fills mb and calls mbRun(number).
// mbOn: the cartridge that runs is a FujiNet program. mbReg(register, value), mbTx(byte): what the console writes. mbPoll(), some
// times a picture. mbStart(): a cartridge starts.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
enum { MS_ACKSEQ, MS_LINK, MS_ERR, MS_REPLY, MS_RXLO, MS_RXHI, MS_BOOT, MS_PCT, MS_BOOTERR, MS_F, MS_N, MS_PROTO, MS_ECHO, MS_GOT = 0x16, MS_TOT = 0x19 };

#ifdef MB_MEM
#define mbMem MB_MEM
#elif !defined(MB_PAINT)
static uint8_t mbMem[MB_SIZE];
#else
#define MB_SLICES 1
#endif
static bool    mbOn;
static struct
{
    uint8_t  dev, cmd, params, slice, last, seq;
    bool     busy, boot;                    // busy: a command's answer is not there yet. boot: a cartridge was mounted.
    uint16_t txN, rxN;
    uint8_t  tx[320], rx[MB_SLICE * MB_SLICES];
} mb;

#ifndef MB_PAINT
static void mbSlice(void)
{
    memcpy(mbMem + MB_DATA, mb.rx + mb.slice * MB_SLICE, MB_SLICE);
    mbMem[MB_STATUS + MS_ECHO] = mb.slice;
}

static void mb24(int at, uint32_t v)
{
    mbMem[MB_STATUS + at] = (uint8_t)v, mbMem[MB_STATUS + at + 1] = (uint8_t)(v >> 8), mbMem[MB_STATUS + at + 2] = (uint8_t)(v >> 16);
}
#endif

static void mbStart(void)
{
    memset(&mb, 0, sizeof(mb));
#ifndef MB_PAINT
    memset(mbMem + MB_DATA, 0, MB_SLICE);
    memset(mbMem + MB_STATUS, 0, MB_STATUS_END - MB_STATUS);
    mbMem[MB_STATUS + MS_F]     = 'F';
    mbMem[MB_STATUS + MS_N]     = 'N';
    mbMem[MB_STATUS + MS_PROTO] = MB_PROTO;
    mbMem[MB_STATUS + MS_LINK]  = 1;
#endif
}

static void mbDone(int r)
{
    mb.busy = false;
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: %u: %d, %u bytes", mb.seq, r, (unsigned)fnAnsN);
#endif
    mb.rxN  = 0;
    memset(mb.rx, 0, sizeof(mb.rx));
    if (r == FN_OK && fnAnsN > 0)
    {
        mb.rxN = (uint16_t)(fnAnsN < sizeof(mb.rx) ? fnAnsN : sizeof(mb.rx));
        memcpy(mb.rx, fnAns, mb.rxN);
    }
#ifdef MB_PAINT
    if (mb.dev == 0x70 && mb.cmd == 0xF8 && r == FN_OK && lbHave)
        lbGo = true;
    MB_PAINT(r == FN_OK);
#else
    uint8_t *s = mbMem + MB_STATUS;
    if (mb.dev == 0x70 && mb.cmd == 0xF8)                       // MOUNT IMAGE: the cartridge is had, or not.
    {
        mb.boot       = r == FN_OK && lbHave;
        s[MS_BOOT]    = mb.boot ? 2 : 0x80;
        s[MS_PCT]     = mb.boot ? 100 : 0;
        s[MS_BOOTERR] = mb.boot ? 0 : 2;
        if (MB_STATUS_END - MB_STATUS > MS_TOT + 2)
            mb24(MS_GOT, mb.boot ? lbSize : 0), mb24(MS_TOT, mb.boot ? lbSize : 0);
    }
    s[MS_REPLY] = r == FN_OK ? 0x06 : 0x15;
    s[MS_ERR]   = 0;
    s[MS_RXLO]  = (uint8_t)mb.rxN;
    s[MS_RXHI]  = (uint8_t)(mb.rxN >> 8);
    mb.slice    = 0;
    mbSlice();
    s[MS_ACKSEQ] = mb.seq;                                      // The last: all the rest is there.
#endif
}

static void mbRun(uint8_t seq)
{
    uint8_t  a[8] = { 0 };
    uint32_t p = 0, n, k = 0;
    bool     bad = false;
    mb.last = mb.seq = seq;
    for (int i = 0; i < mb.params && i < 8 && p < mb.txN; i++)  // Each: its size, its bytes. All of them in a row.
    {
        uint8_t size = mb.tx[p++];
        bad = bad || (size != 1 && size != 2 && size != 4);
        for (; size > 0 && p < mb.txN; size--, p++)
            if (k < sizeof(a))
                a[k++] = mb.tx[p];
    }
    n = mb.txN - p;
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("mailbox: %u: device %02X %02X, %u parameters, %02X %02X %02X %02X, %u bytes", seq, mb.dev, mb.cmd, mb.params, a[0], a[1], a[2], a[3], (unsigned)n);
#endif
    if (bad || !lbReady())
    {
        mbDone(FN_NAK);
        return;
    }
    memcpy(fnInBuf, mb.tx + p, n);
    memset(fnInBuf + n, 0, 260);
    if (mb.dev != 0x70 && mb.cmd == '%' && k == 4)              // SEEK: the engine has the place as data.
        memcpy(fnInBuf, a, n = 4);
    if (mb.dev != 0x70 && mb.cmd == 'W' && mb.params == 0)
        a[0] = (uint8_t)n, a[1] = (uint8_t)(n >> 8);
    if (mb.dev == 0x70 && mb.cmd == 0xE2 && k == 3)             // A disk's path: slot, host, mode.
        a[1] = (uint8_t)(a[1] << 4 | (a[2] & 15));
    mb.busy = true;
    int r = fnStart(mb.dev, mb.cmd, a[0], a[1], n);
    if (r != FN_PENDING)
        mbDone(r);
}

static void mbPoll(void)
{
    if (!mbOn || !mb.busy)
        return;
    int r = fnPoll();
    if (r != FN_PENDING)
        mbDone(r);
}

#ifndef MB_PAINT
static void mbReg(uint8_t reg, uint8_t v)
{
    switch (reg)
    {
    case 0x00: mb.dev = v; break;
    case 0x01: mb.cmd = v; break;
    case 0x02: mb.params = v; break;
    case 0x05: mb.txN = 0; break;
    case 0x06:
        mb.slice = v % MB_SLICES;
        mbSlice();
        break;
    case 0x10:                                                  // A number again is no command again.
        if (v != 0 && v != mb.last && !mb.busy)
            mbRun(v);
        break;
    case 0x11:
        if (v == 0xB5 && mb.boot)                               // The cartridge that was mounted: the emulator starts it.
            lbGo = true;
        break;
    }
}

static void mbTx(uint8_t v)
{
    if (mb.txN < sizeof(mb.tx))
        mb.tx[mb.txN++] = v;
}
#endif
#pragma GCC pop_options
