// NabuCdp1802.inl - an RCA 1802, by its machine cycles. Before including it: CGET(a), CPUT(a, v), CIN(port), COUT(port, v), CEF(n) (0 to 3,
// true: the line is on), CQ(v), CDMA(v) (a byte that the picture chip took), C_HOT; and what is asked for at a cycle's end:
// CWANT_DMA(c), CWANT_INT(c). c18.at: the machine cycles so far. An instruction is two of them, a long one three; the lines are looked
// at in an instruction's second, and DMA and interrupts come after an instruction, DMA the first.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
static struct
{
    uint16_t r[16];
    uint8_t  d, df, p, x, t, ie, q;
    bool     idle;
    uint32_t at;
} c18;

static void c18Reset(void)                              // CLEAR, and the cycle after it.
{
    c18.t  = (uint8_t)(c18.x << 4 | c18.p);
    c18.x  = c18.p = c18.q = 0;
    c18.ie = 1;
    c18.r[0] = 0;
    c18.idle = false;
    c18.at++;
    CQ(0);
}

static uint8_t C_HOT c18Add(unsigned a, unsigned b, unsigned c)
{
    unsigned v = a + b + c;
    c18.df = v > 0xFF;
    return (uint8_t)v;
}

static void C_HOT c18Exec(uint8_t op)
{
    uint16_t *n = &c18.r[op & 15], *p = &c18.r[c18.p], *x = &c18.r[c18.x];
    uint8_t   v, low = op & 15;
    bool      is = false;
    switch (op >> 4)
    {
    case 0x0:                                           // LDN, IDL.
        if (low == 0)
            c18.idle = true;
        else
            c18.d = CGET(*n);
        break;
    case 0x1: ++*n; break;
    case 0x2: --*n; break;
    case 0x3:                                           // Branches in the page.
        switch (low & 7)
        {
        case 0:  is = true; break;
        case 1:  is = c18.q != 0; break;
        case 2:  is = c18.d == 0; break;
        case 3:  is = c18.df != 0; break;
        default: is = CEF(low & 3); break;
        }
        if (is != (low >= 8))
            *p = (uint16_t)((*p & 0xFF00) | CGET(*p));
        else
            ++*p;
        break;
    case 0x4: c18.d = CGET(*n); ++*n; break;
    case 0x5: CPUT(*n, c18.d); break;
    case 0x6:
        if (low == 0)                                   // IRX.
            ++*x;
        else if (low < 8)
        {
            v = CGET(*x);
            COUT(low, v);
            ++*x;
        }
        else
        {
            c18.d = CIN(low & 7);
            CPUT(*x, c18.d);
        }
        break;
    case 0x7:
        switch (low)
        {
        case 0x0: case 0x1:                             // RET, DIS.
            v = CGET(*x);
            ++*x;
            c18.p  = v & 15;
            c18.x  = v >> 4;
            c18.ie = low == 0;
            break;
        case 0x2: c18.d = CGET(*x); ++*x; break;
        case 0x3: CPUT(*x, c18.d); --*x; break;
        case 0x4: c18.d = c18Add(CGET(*x), c18.d, c18.df); break;
        case 0x5: c18.d = c18Add(CGET(*x), (uint8_t)~c18.d, c18.df); break;
        case 0x6: v = c18.d; c18.d = (uint8_t)(v >> 1 | c18.df << 7); c18.df = v & 1; break;
        case 0x7: c18.d = c18Add(c18.d, (uint8_t)~CGET(*x), c18.df); break;
        case 0x8: CPUT(*x, c18.t); break;
        case 0x9:                                       // MARK.
            c18.t = (uint8_t)(c18.x << 4 | c18.p);
            CPUT(c18.r[2], c18.t);
            c18.x = c18.p;
            c18.r[2]--;
            break;
        case 0xA: case 0xB: c18.q = low & 1; CQ(c18.q); break;
        case 0xC: c18.d = c18Add(CGET(*p), c18.d, c18.df); ++*p; break;
        case 0xD: c18.d = c18Add(CGET(*p), (uint8_t)~c18.d, c18.df); ++*p; break;
        case 0xE: v = c18.d; c18.d = (uint8_t)(v << 1 | c18.df); c18.df = v >> 7; break;
        case 0xF: c18.d = c18Add(c18.d, (uint8_t)~CGET(*p), c18.df); ++*p; break;
        }
        break;
    case 0x8: c18.d = (uint8_t)*n; break;
    case 0x9: c18.d = (uint8_t)(*n >> 8); break;
    case 0xA: *n = (uint16_t)((*n & 0xFF00) | c18.d); break;
    case 0xB: *n = (uint16_t)((*n & 0x00FF) | c18.d << 8); break;
    case 0xC:                                           // Long branches, long skips, NOP.
        c18.at++;
        switch (low & 3)
        {
        case 0:  is = true; break;
        case 1:  is = c18.q != 0; break;
        case 2:  is = c18.d == 0; break;
        default: is = c18.df != 0; break;
        }
        if (low == 0 || low == 1 || low == 2 || low == 3 || low == 9 || low == 10 || low == 11)
        {
            if (is != (low >= 8))
            {
                v  = CGET(*p);
                *p = (uint16_t)(v << 8 | CGET((uint16_t)(*p + 1)));
            }
            else
                *p = (uint16_t)(*p + 2);
        }
        else
        {
            if (low == 4)                               // NOP.
                is = false;
            else if (low == 8)                          // NLBR, a skip always.
                is = true;
            else if (low == 12)                         // LSIE.
                is = c18.ie != 0;
            else if (low < 8)                           // LSNQ, LSNZ, LSNF: 5, 6, 7.
                is = !is;
            if (is)
                *p = (uint16_t)(*p + 2);
        }
        break;
    case 0xD: c18.p = low; break;
    case 0xE: c18.x = low; break;
    case 0xF:
        if (low == 6)                                   // SHR.
        {
            c18.df = c18.d & 1;
            c18.d >>= 1;
            break;
        }
        if (low == 14)                                  // SHL.
        {
            c18.df = c18.d >> 7;
            c18.d  = (uint8_t)(c18.d << 1);
            break;
        }
        if (low < 8)
            v = CGET(*x);
        else
        {
            v = CGET(*p);
            ++*p;
        }
        switch (low & 7)
        {
        case 0: c18.d = v; break;
        case 1: c18.d |= v; break;
        case 2: c18.d &= v; break;
        case 3: c18.d ^= v; break;
        case 4: c18.d = c18Add(v, c18.d, 0); break;
        case 5: c18.d = c18Add(v, (uint8_t)~c18.d, 1); break;
        case 7: c18.d = c18Add(c18.d, (uint8_t)~v, 1); break;
        }
        break;
    }
}

static void C_HOT c18Run(uint32_t to)                   // To the machine cycle to, or a little over it.
{
    while ((int32_t)(to - c18.at) > 0)
    {
        if (c18.idle)
            c18.at++;
        else
        {
            uint8_t op = CGET(c18.r[c18.p]);
            c18.r[c18.p]++;
            c18.at++;
            c18Exec(op);                                // (c18.at: where its second cycle starts, what CEF() goes by.)
            c18.at++;
        }
        while (CWANT_DMA(c18.at))
        {
            c18.idle = false;
            CDMA(CGET(c18.r[0]));
            c18.r[0]++;
            c18.at++;
        }
        if (c18.ie && CWANT_INT(c18.at))
        {
            c18.idle = false;
            c18.t  = (uint8_t)(c18.x << 4 | c18.p);
            c18.x  = 2;
            c18.p  = 1;
            c18.ie = 0;
            c18.at++;
            while (CWANT_DMA(c18.at))
            {
                CDMA(CGET(c18.r[0]));
                c18.r[0]++;
                c18.at++;
            }
        }
    }
}
