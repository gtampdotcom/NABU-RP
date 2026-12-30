// napp_fujidw.inl - a FujiNet on DriveWire, as the CoCo has it: a line of bytes each way. After napp_lobby.inl.
// A command is its opcode (E2 the FUJI device, E3 a network unit and that unit's number, E5 the clock), the command, its
// parameters (the network's are always two) and its data, as long as that command always has. Its answer is asked for in
// turn: 00 whether it is done (01 is said when it is), 02 how it went (1: well), 01 what it says, as many bytes as are asked.
// Numbers are high byte first.
//   dwReset()    the machine is turned on.
//   dwPoll()     about each line of the picture, or less: a command's next step.
//   dwPut(v)     a byte from the computer.   dwHas()  whether there is one for it.   dwGet()  that one.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
static struct
{
    uint8_t        head[8], cmd, unit, result, got, say;    // say: bytes of got's kind that wait: a 01, or how it went.
    bool           busy, asked;                 // asked: whether it is done, as it was not.
    uint16_t       at, heads, data;             // Of this command: bytes had, of its head, of its data.
    const uint8_t *out;                         // The answer: outN of it, then zeros up to outAll.
    uint32_t       outN, outAll, outAt;
    uint32_t       when;
} dw;

static void dwReset(void)       { memset(&dw, 0, sizeof(dw)); }
static bool dwHas(void)         { return dw.say != 0 || dw.outAt < dw.outAll; }
static uint8_t dwGet(void)
{
    if (dw.say != 0)
    {
        dw.say = 0;
        return dw.got;
    }
    if (dw.outAt >= dw.outAll)
        return 0;
    uint32_t i = dw.outAt++;
    return i < dw.outN ? dw.out[i] : 0;
}

static __attribute__((unused)) void dwDrop(void)   { dw.say = 0; dw.outAt = dw.outAll; }    // (The PMD 85's: what waits is not wanted.)
static void dwSay(uint8_t v)    { dw.got = v; dw.say = 1; }

static void dwDone(int r)
{
    static uint8_t swapped[4];
    uint8_t        dev = dw.head[0] == 0xE3 ? 0 : dw.head[0];
    dw.busy   = false;
    dw.out    = fnAns;
    dw.outN   = r == FN_OK ? fnAnsN : 0;
    dw.outAll = dw.outAt = 0;
    dw.result = r == FN_OK ? 1 : 144;
    if (dev == 0)
    {
        uint8_t e = dw.unit >= 1 && dw.unit <= FN_UNITS ? fnU[dw.unit - 1].err : 0;
        if (r != FN_OK && e > 1)
            dw.result = e;
        if (r == FN_OK && dw.cmd == 'S' && dw.outN >= 4)
        {
            swapped[0] = fnAns[1], swapped[1] = fnAns[0], swapped[2] = fnAns[2], swapped[3] = fnAns[3];
            dw.out = swapped;
        }
    }
    else if (dw.cmd == 0xDD && r == FN_OK)      // An app key: its length, and always 64 bytes.
    {
        uint8_t *p = (uint8_t *)fnAns, lo = p[0];
        p[0]    = p[1];
        p[1]    = lo;
        dw.outN = 66;
    }
    if (dev == 0xE5)                            // The clock says it without being asked.
        dw.outAll = dw.outN;
    if (dw.asked)
        dwSay(1);
    dw.asked = false;
}

static void dwPoll(void)
{
    if (!dw.busy)
        return;
    int r = fnPoll();
    if (r != FN_PENDING)
        dwDone(r);
}

// The opcode and the command are there: how much more of a head, and of data, it has.
static void dwLong(void)
{
    uint8_t c = dw.cmd;
    dw.data = 0;
    if (dw.head[0] == 0xE3)
    {
        dw.heads = c == 0 || c == 0xFF ? 3 : 5;
        if (c == 'O' || c == 'Q' || c == 'D' || c == 0xFD || c == 0xFE || (c >= ' ' && c <= ',' && c != '%' && c != '&'))
            dw.data = 256;
        else if (c == '%')
            dw.data = 4;
        return;
    }
    dw.heads = 2;
    if (dw.head[0] != 0xE2)
        return;
    switch (c)
    {
    case 0xE2: dw.heads = 5; dw.data = 256; break;
    case 0xDE: dw.heads = 4; dw.data = 64;  break;
    case 0xD8: dw.heads = 4; dw.data = 256; break;
    case 0xF7: dw.heads = 3; dw.data = 256; break;
    case 0xF8: dw.heads = 4; break;
    case 0xDC: dw.data  = 6; break;
    case 0xF3: dw.data  = 8 * 32; break;
    case 0xF1: dw.data  = 8 * 38; break;
    case 0xFB: dw.data  = 97; break;
    case 0xF9: case 0xE9: case 0xE6: case 0xD6: case 0xD9: case 0xDA: case 0xFC: dw.heads = 3; break;
    }
}

static void dwRun(void)
{
    const uint8_t *h = dw.head;
    bool           net = h[0] == 0xE3;
    uint8_t        a1 = dw.heads > (net ? 3 : 2) ? h[net ? 3 : 2] : 0, a2 = dw.heads > (net ? 4 : 3) ? h[net ? 4 : 3] : 0;
    if (h[0] != 0xE5 && dw.cmd == 0x00)         // Is it done? (Asked again, as it is not: once is enough.)
    {
        if (dw.busy)
            dw.asked = true;
        else
            dwSay(1);
        return;
    }
    if (h[0] != 0xE5 && dw.cmd == 0x02)
    {
        dwSay(dw.result);
        return;
    }
    if (h[0] != 0xE5 && dw.cmd == 0x01)
    {
        dw.outAt  = 0;
        dw.outAll = net ? (uint32_t)a1 << 8 | a2 : dw.outN;
        return;
    }
    if (!lbReady())
    {
        dwDone(FN_NODEV);
        return;
    }
    if (net && (dw.cmd == 'R' || dw.cmd == 'W'))
        h = NULL;
    if (dw.cmd == 0xDC && !net)                 // An app key's owner.
    {
        uint8_t v  = fnInBuf[0];
        fnInBuf[0] = fnInBuf[1];
        fnInBuf[1] = v;
    }
    if (dw.cmd == 0xE2 && !net)
        a2 = (uint8_t)(a2 << 4 | (dw.head[4] & 15));
    uint32_t n = dw.data < FN_IN - 260 ? dw.data : FN_IN - 260;
    if (dw.cmd == 0xDE && !net)
        n = a2 < n ? a2 : n;
    memset(fnInBuf + n, 0, 260);
#ifdef NABU_HOST
    if (getenv("FNMB") != NULL)
        debugf("drivewire: %02X %u, %02X (%c), %02X %02X, %u bytes", dw.head[0], net ? dw.unit : 0, dw.cmd, dw.cmd >= 32 && dw.cmd < 127 ? dw.cmd : '.', a1, a2, (unsigned)n);
#endif
    dw.busy = true;
    int r = fnStart(net ? (uint8_t)(0x70 + dw.unit) : dw.head[0] == 0xE5 ? 0x45 : 0x70, dw.cmd, h == NULL ? a2 : a1, h == NULL ? a1 : a2, n);
    if (r != FN_PENDING)
        dwDone(r);
}

static void dwPut(uint8_t v)
{
    uint32_t now = napp->millis();
    if (dw.at > 0 && now - dw.when > 2000)      // The rest of it never came.
        dw.at = 0;
    dw.when = now;
    if (dw.at == 0)
    {
        if (v != 0xE2 && v != 0xE3 && v != 0xE5)
            return;
        dw.heads = v == 0xE3 ? 3 : 2;
        dw.data  = 0;
    }
    if (dw.at < dw.heads)
    {
        dw.head[dw.at++] = v;
        if (dw.at == dw.heads)
        {
            if (dw.at == (dw.head[0] == 0xE3 ? 3 : 2))
            {
                dw.cmd = v;
                if (dw.head[0] == 0xE3)
                    dw.unit = dw.head[1];
                dwLong();
                if (dw.head[0] == 0xE3 && (dw.cmd == 1 || dw.cmd == 2))
                    dw.heads = 5;
            }
            if (dw.at == dw.heads && dw.head[0] == 0xE3 && dw.cmd == 'W')
                dw.data = (uint16_t)(dw.head[3] << 8 | dw.head[4]);
        }
    }
    else
    {
        uint32_t i = dw.at++ - dw.heads;
        if (i < FN_IN - 260 && lbReady())
            fnInBuf[i] = v;
    }
    if (dw.at == dw.heads + dw.data)
    {
        dw.at = 0;
        dwRun();
    }
}
#pragma GCC pop_options
