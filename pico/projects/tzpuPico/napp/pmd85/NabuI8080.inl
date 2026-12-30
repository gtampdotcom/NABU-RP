// NabuI8080.inl - an Intel 8080A by the T-state (NabuPmd.c's).
// Before including it: IGET(a), IPUT(a, v), IIN(port), IOUT(port, v), I_HOT. iRun(until): till i.t >= until. i.irq: its INT line, answered
// with RST 7; i.taken: how often it was.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

static struct
{
    uint8_t  r[8];                                      // B C D E H L F A.
    uint16_t pc, sp;
    bool     ie, after, halt, irq;                      // after: EI's next instruction comes first.
    uint32_t t, taken;
} i80;

enum { I_C = 1, I_ONE = 2, I_P = 4, I_H = 16, I_Z = 64, I_S = 128 };
static uint8_t iSzp[256];

static void iTables(void)
{
    for (int n = 0; n < 256; n++)
    {
        int p = n ^ (n >> 4);
        p ^= p >> 2;
        p ^= p >> 1;
        iSzp[n] = (uint8_t)(I_ONE | (n & I_S) | (n == 0 ? I_Z : 0) | (p & 1 ? 0 : I_P));
    }
}

#define iF      i80.r[6]
#define iA      i80.r[7]
#define IPAIR(n) ((uint16_t)(i80.r[(n) * 2] << 8 | i80.r[(n) * 2 + 1]))
#define iHL     IPAIR(2)

static inline uint8_t iNext(void)       { uint16_t a = i80.pc++; return IGET(a); }
static inline uint16_t iNext16(void)    { uint16_t v = iNext(); return (uint16_t)(v | iNext() << 8); }
static inline uint16_t iRd16(uint16_t a) { uint16_t v = IGET(a); a++; return (uint16_t)(v | IGET(a) << 8); }
static inline void iPush(uint16_t v)
{
    i80.sp--;
    IPUT(i80.sp, (uint8_t)(v >> 8));
    i80.sp--;
    IPUT(i80.sp, (uint8_t)v);
}
static inline uint16_t iPop(void)       { uint16_t v = iRd16(i80.sp); i80.sp = (uint16_t)(i80.sp + 2); return v; }
static inline void iSet(int n, uint16_t v)
{
    if (n == 3)
        i80.sp = v;
    else
        i80.r[n * 2] = (uint8_t)(v >> 8), i80.r[n * 2 + 1] = (uint8_t)v;
}
static inline uint8_t iReg(int n)       { return n == 6 ? IGET(iHL) : i80.r[n]; }
static inline void iPutReg(int n, uint8_t v)
{
    if (n == 6)
        IPUT(iHL, v);
    else
        i80.r[n] = v;
}

static void I_HOT iAlu(int op, uint8_t v)
{
    uint8_t  a = iA;
    unsigned c = iF & I_C, x;
    switch (op)
    {
    case 0: c = 0; __attribute__((fallthrough));        // ADD, ADC.
    case 1:
        x  = a + v + c;
        iA = (uint8_t)x;
        iF = (uint8_t)(iSzp[iA] | (x >> 8) | ((a ^ v ^ x) & I_H));
        return;
    case 2: case 7: c = 0; __attribute__((fallthrough)); // SUB, CMP, SBB.
    case 3:
        x  = a - v - c;
        iF = (uint8_t)(iSzp[x & 0xFF] | (x >> 8 & 1) | (~(a ^ v ^ x) & I_H));
        if (op != 7)
            iA = (uint8_t)x;
        return;
    case 4:                                             // ANA: its half carry is of the two bits 3.
        iA = a & v;
        iF = (uint8_t)(iSzp[iA] | ((a | v) << 1 & I_H));
        return;
    case 5: iA = a ^ v; break;
    default: iA = a | v; break;
    }
    iF = iSzp[iA];
}

static void I_HOT iDaa(void)
{
    uint8_t a = iA, by = 0, c = iF & I_C;
    if ((a & 15) > 9 || (iF & I_H))
        by = 6;
    if ((a >> 4) > 9 || c || ((a >> 4) == 9 && (a & 15) > 9))
        by |= 0x60, c = 1;
    iAlu(0, by);
    iF = (uint8_t)((iF & ~I_C) | c);
}

static inline bool iCond(int n)                         // NZ Z NC C PO PE P M.
{
    static const uint8_t bit[4] = { I_Z, I_C, I_P, I_S };
    return ((iF & bit[n >> 1]) != 0) == (n & 1);
}

static void I_HOT iRun(uint32_t until)
{
    while ((int32_t)(until - i80.t) > 0)
    {
        if (i80.irq && i80.ie && !i80.after)
        {
            i80.irq = i80.ie = i80.halt = false;
            i80.taken++;
            iPush(i80.pc);
            i80.pc = 0x38;
            i80.t += 11;
            continue;
        }
        i80.after = false;
        if (i80.halt)
        {
            i80.t = until;
            return;
        }
        uint8_t op = iNext(), v;
        int     to = op >> 3 & 7, from = op & 7, pair = op >> 4 & 3;
        switch (op >> 6)
        {
        case 1:
            if (op == 0x76)
            {
                i80.halt = true;
                i80.t += 7;
                break;
            }
            iPutReg(to, iReg(from));
            i80.t += to == 6 || from == 6 ? 7 : 5;
            break;
        case 2:
            iAlu(to, iReg(from));
            i80.t += from == 6 ? 7 : 4;
            break;
        case 0:
            switch (from)
            {
            case 0: i80.t += 4; break;                  // NOP, all eight.
            case 1:
                if (op & 8)                             // DAD.
                {
                    uint32_t x = (uint32_t)iHL + (pair == 3 ? i80.sp : IPAIR(pair));
                    iSet(2, (uint16_t)x);
                    iF = (uint8_t)((iF & ~I_C) | x >> 16);
                }
                else
                    iSet(pair, iNext16());
                i80.t += 10;
                break;
            case 2:
                if (op < 0x20)                          // STAX, LDAX.
                {
                    if (op & 8)
                        iA = IGET(IPAIR(pair));
                    else
                        IPUT(IPAIR(pair), iA);
                    i80.t += 7;
                }
                else
                {
                    uint16_t a = iNext16();
                    i80.t += op < 0x30 ? 16 : 13;
                    if (op == 0x22)
                    {
                        IPUT(a, i80.r[5]);
                        a++;
                        IPUT(a, i80.r[4]);
                    }
                    else if (op == 0x2A)
                        iSet(2, iRd16(a));
                    else if (op == 0x32)
                        IPUT(a, iA);
                    else
                        iA = IGET(a);
                }
                break;
            case 3:                                     // INX, DCX.
                iSet(pair, (uint16_t)((pair == 3 ? i80.sp : IPAIR(pair)) + (op & 8 ? -1 : 1)));
                i80.t += 5;
                break;
            case 4: case 5:
                v = (uint8_t)(iReg(to) + (from == 4 ? 1 : -1));
                iPutReg(to, v);
                iF = (uint8_t)((iF & I_C) | iSzp[v] | (((v & 15) == (from == 4 ? 0 : 15)) == (from == 4) ? I_H : 0));
                i80.t += to == 6 ? 10 : 5;
                break;
            case 6:
                v = iNext();
                iPutReg(to, v);
                i80.t += to == 6 ? 10 : 7;
                break;
            default:
                i80.t += 4;
                v = iA;
                switch (to)
                {
                case 0: iA = (uint8_t)(v << 1 | v >> 7); iF = (uint8_t)((iF & ~I_C) | v >> 7); break;
                case 1: iA = (uint8_t)(v >> 1 | v << 7); iF = (uint8_t)((iF & ~I_C) | (v & 1)); break;
                case 2: iA = (uint8_t)(v << 1 | (iF & I_C)); iF = (uint8_t)((iF & ~I_C) | v >> 7); break;
                case 3: iA = (uint8_t)(v >> 1 | iF << 7); iF = (uint8_t)((iF & ~I_C) | (v & 1)); break;
                case 4: iDaa(); break;
                case 5: iA = (uint8_t)~v; break;
                case 6: iF |= I_C; break;
                default: iF ^= I_C; break;
                }
            }
            break;
        default:
            switch (from)
            {
            case 0:
                i80.t += 5;
                if (iCond(to))
                    i80.pc = iPop(), i80.t += 6;
                break;
            case 1:
                if (!(op & 8))                          // POP.
                {
                    uint16_t x = iPop();
                    if (pair == 3)
                        iA = (uint8_t)(x >> 8), iF = (uint8_t)((x & 0xD5) | I_ONE);
                    else
                        iSet(pair, x);
                    i80.t += 10;
                }
                else if (pair < 2)                      // RET, and D9h.
                    i80.pc = iPop(), i80.t += 10;
                else
                {
                    if (pair == 2)
                        i80.pc = iHL;
                    else
                        i80.sp = iHL;
                    i80.t += 5;
                }
                break;
            case 2:
            {
                uint16_t a = iNext16();
                if (iCond(to))
                    i80.pc = a;
                i80.t += 10;
                break;
            }
            case 3:
                switch (to)
                {
                case 0: case 1: i80.pc = iNext16(); i80.t += 10; break;
                case 2: v = iNext(); IOUT(v, iA); i80.t += 10; break;
                case 3: v = iNext(); iA = IIN(v); i80.t += 10; break;
                case 4:
                {
                    uint16_t x = iRd16(i80.sp), a = (uint16_t)(i80.sp + 1);
                    IPUT(i80.sp, i80.r[5]);
                    IPUT(a, i80.r[4]);
                    iSet(2, x);
                    i80.t += 18;
                    break;
                }
                case 5:
                {
                    uint16_t x = iHL;
                    iSet(2, IPAIR(1));
                    iSet(1, x);
                    i80.t += 4;
                    break;
                }
                case 6: i80.ie = false; i80.t += 4; break;
                default: i80.after = !i80.ie; i80.ie = true; i80.t += 4; break;
                }
                break;
            case 4:
            {
                uint16_t a = iNext16();
                i80.t += 11;
                if (iCond(to))
                    iPush(i80.pc), i80.pc = a, i80.t += 6;
                break;
            }
            case 5:
                if (op & 8)                             // CALL, and DDh, EDh, FDh.
                {
                    uint16_t a = iNext16();
                    iPush(i80.pc);
                    i80.pc = a;
                    i80.t += 17;
                }
                else
                {
                    iPush(pair == 3 ? (uint16_t)(iA << 8 | iF) : IPAIR(pair));
                    i80.t += 11;
                }
                break;
            case 6: iAlu(to, iNext()); i80.t += 7; break;
            default: iPush(i80.pc); i80.pc = (uint16_t)(to * 8); i80.t += 11; break;
            }
        }
    }
}
