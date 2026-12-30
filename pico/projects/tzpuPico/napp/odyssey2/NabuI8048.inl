// NabuI8048.inl - the Intel 8048 for NabuOdyssey2.c, by the instruction.
//   Included twice: the first time without MGET, for M8 alone. Before the second: MGET(address), MXGET(a), MXPUT(a, v), MP1(v), MP2(v) (written), MP2IN(), MBUSIN(), MT1(), MBURN(cycles) (time goes on, the
//   timer's too: it calls m8Count()), M_HOT.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#ifndef MGET
enum { MC = 0x80, MA = 0x40, MF = 0x20, MB = 0x10 };    // PSW: carry, half carry, F0, the bank of registers.
static struct
{
    uint16_t pc, a11;
    uint8_t  a, psw, p1, p2, timer, pre, t1;
    bool     f1, irq, inIrq, xOn, tOn, tFlag, tOver;
    uint8_t  count;                                     // 1 the timer runs, 2 it counts T1.
    uint8_t *r;                                         // The registers.
    uint8_t  ram[64];
} M8;
#else

static inline void M_HOT m8Bank(void)                   { M8.r = M8.ram + (M8.psw & MB ? 24 : 0); }
static inline uint8_t M_HOT m8Next(void)
{
    uint8_t v = MGET(M8.pc);
    M8.pc = (uint16_t)(((M8.pc + 1) & 0x7FF) | (M8.pc & 0x800));
    return v;
}
static void M_HOT m8Count(int n)                        // n cycles: the timer.
{
    uint8_t was = M8.timer;
    bool    over = false;
    if (M8.count == 1)
    {
        M8.pre   = (uint8_t)(M8.pre + n);
        M8.timer = (uint8_t)(M8.timer + (M8.pre >> 5));
        M8.pre  &= 31;
        over     = was != 0 && M8.timer == 0;
    }
    else if (M8.count == 2)
        for (; n > 0; n--)
        {
            M8.t1 = (uint8_t)(M8.t1 << 1 | MT1());
            if ((M8.t1 & 3) == 2 && ++M8.timer == 0)
                over = true;
        }
    if (over)
    {
        M8.tFlag = true;
        M8.tOver = M8.tOver || M8.tOn;
    }
}
static inline void M_HOT m8Jump(uint16_t a)             { M8.pc = (uint16_t)(a | (M8.inIrq ? 0 : M8.a11)); }
static void M_HOT m8Call(uint16_t a)
{
    int sp = M8.psw & 7;
    M8.ram[8 + 2 * sp] = (uint8_t)M8.pc;
    M8.ram[9 + 2 * sp] = (uint8_t)((M8.pc >> 8 & 15) | (M8.psw & 0xF0));
    M8.psw = (uint8_t)((M8.psw & 0xF0) | ((sp + 1) & 7));
    m8Jump(a);
}
static void M_HOT m8Ret(bool psw)
{
    int sp = (M8.psw - 1) & 7;
    uint8_t hi = M8.ram[9 + 2 * sp];
    M8.pc  = (uint16_t)((M8.ram[8 + 2 * sp] | hi << 8) & (M8.inIrq ? 0x7FF : 0xFFF));
    M8.psw = (uint8_t)(((psw ? hi : M8.psw) & 0xF0) | sp);
    if (psw)
        m8Bank();
}
static inline void M_HOT m8If(bool yes)
{
    uint16_t page = M8.pc & 0xF00;
    uint8_t  to = m8Next();
    if (yes)
        M8.pc = page | to;
}
static inline void M_HOT m8Add(uint8_t v, int c)
{
    int t = M8.a + v + c;
    M8.psw = (uint8_t)((M8.psw & ~(MC | MA)) | ((M8.a & 15) + (v & 15) + c > 15 ? MA : 0) | (t > 0xFF ? MC : 0));
    M8.a   = (uint8_t)t;
}
static void m8Reset(void)
{
    M8.pc  = M8.a11 = 0;
    M8.psw &= MC | MA;
    M8.f1  = M8.xOn = M8.tOn = M8.tFlag = M8.tOver = M8.inIrq = false;
    M8.count = 0;
    M8.p1  = M8.p2 = 0xFF;
    m8Bank();
    MP1(0xFF);
    MP2(0xFF);
}

static uint32_t m8Two[8];                                  // The opcodes of two cycles; set by m8Table().
static void m8Table(void)
{
    static const uint8_t two[] = { 0x02, 0x03, 0x08, 0x09, 0x0A, 0x0C, 0x0D, 0x0E, 0x0F, 0x13, 0x16, 0x23, 0x26, 0x36, 0x39, 0x3A, 0x3C, 0x3D, 0x3E, 0x3F, 0x43, 0x46, 0x53,
        0x56, 0x76, 0x80, 0x81, 0x83, 0x86, 0x88, 0x89, 0x8A, 0x8C, 0x8D, 0x8E, 0x8F, 0x90, 0x91, 0x93, 0x96, 0x98, 0x99, 0x9A, 0x9C, 0x9D, 0x9E, 0x9F, 0xA3, 0xB0, 0xB1, 0xB3, 0xB6,
        0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xC6, 0xD3, 0xE3, 0xE6, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xF6 };
    memset(m8Two, 0, sizeof(m8Two));
    for (unsigned i = 0; i < sizeof(two); i++)
        m8Two[two[i] >> 5] |= 1u << (two[i] & 31);
    for (int i = 0; i < 256; i++)
        if ((i & 0x0F) == 4 || (i & 0x1F) == 0x12)      // JMP and CALL, JB.
            m8Two[i >> 5] |= 1u << (i & 31);
}

static void M_HOT m8Step(void)                          // An instruction, and before it an interrupt.
{
    static uint16_t jni;                                // Where a JNI was that has just looked: 0 it was none.
    if (!M8.inIrq)
    {
        if (M8.irq && M8.xOn)
        {
            MBURN(2);
            M8.inIrq = true;
            if (jni != 0)                               // The interrupt that it waited for comes with it: it jumps.
            {
                M8.pc = jni;
                m8If(true);
            }
            m8Call(3);
        }
        else if (M8.tOver && M8.tOn)
        {
            MBURN(2);
            M8.inIrq = true;
            m8Call(7);
            M8.tOver = false;
        }
    }
    jni = 0;
    uint8_t  op = m8Next(), *x, v;
    MBURN(m8Two[op >> 5] >> (op & 31) & 1 ? 2 : 1);
    x = op & 8 ? &M8.r[op & 7] : &M8.ram[M8.r[op & 1] & 63];    // Most of them: @R0, @R1, R0 to R7.
    switch (op)
    {
#define M_ALL(o)    case o: case o + 1: case o + 8: case o + 9: case o + 10: case o + 11: case o + 12: case o + 13: case o + 14: case o + 15
#define M_R(o)      case o: case o + 1: case o + 2: case o + 3: case o + 4: case o + 5: case o + 6: case o + 7
    M_ALL(0x10): ++*x; break;
    M_ALL(0x20): v = *x; *x = M8.a; M8.a = v; break;
    M_ALL(0x40): M8.a |= *x; break;
    M_ALL(0x50): M8.a &= *x; break;
    M_ALL(0x60): m8Add(*x, 0); break;
    M_ALL(0x70): m8Add(*x, M8.psw >> 7); break;
    M_ALL(0xA0): *x = M8.a; break;
    M_ALL(0xB0): *x = m8Next(); break;
    M_ALL(0xD0): M8.a ^= *x; break;
    M_ALL(0xF0): M8.a = *x; break;
    M_R(0xC8): --*x; break;
    M_R(0xE8): m8If(--*x != 0); break;
    case 0x30: case 0x31: v = *x; *x = (uint8_t)((v & 0xF0) | (M8.a & 15)); M8.a = (uint8_t)((M8.a & 0xF0) | (v & 15)); break;
    case 0x80: case 0x81: M8.a = MXGET(M8.r[op & 1]); break;
    case 0x90: case 0x91: MXPUT(M8.r[op & 1], M8.a); break;
    case 0x03: m8Add(m8Next(), 0); break;
    case 0x13: m8Add(m8Next(), M8.psw >> 7); break;
    case 0x23: M8.a = m8Next(); break;
    case 0x43: M8.a |= m8Next(); break;
    case 0x53: M8.a &= m8Next(); break;
    case 0xD3: M8.a ^= m8Next(); break;
    case 0xA3: M8.a = MGET((M8.pc & 0xF00) | M8.a); break;
    case 0xE3: M8.a = MGET(0x300 | M8.a); break;
    case 0xB3: M8.pc = (uint16_t)((M8.pc & 0xF00) | MGET((M8.pc & 0xF00) | M8.a)); break;
    case 0x04: case 0x24: case 0x44: case 0x64: case 0x84: case 0xA4: case 0xC4: case 0xE4: v = m8Next(); m8Jump((uint16_t)((op & 0xE0) << 3 | v)); break;
    case 0x14: case 0x34: case 0x54: case 0x74: case 0x94: case 0xB4: case 0xD4: case 0xF4: v = m8Next(); m8Call((uint16_t)((op & 0xE0) << 3 | v)); break;
    case 0x12: case 0x32: case 0x52: case 0x72: case 0x92: case 0xB2: case 0xD2: case 0xF2: m8If(M8.a >> (op >> 5) & 1); break;
    case 0x83: m8Ret(false); break;
    case 0x93: M8.inIrq = false; m8Ret(true); break;
    case 0x07: M8.a--; break;
    case 0x17: M8.a++; break;
    case 0x27: M8.a = 0; break;
    case 0x37: M8.a = (uint8_t)~M8.a; break;
    case 0x47: M8.a = (uint8_t)(M8.a << 4 | M8.a >> 4); break;
    case 0x57:
        if ((M8.a & 15) > 9 || (M8.psw & MA))
        {
            if (M8.a > 0xF9)
                M8.psw |= MC;
            M8.a = (uint8_t)(M8.a + 6);
        }
        if ((M8.a & 0xF0) > 0x90 || (M8.psw & MC))
        {
            M8.a = (uint8_t)(M8.a + 0x60);
            M8.psw |= MC;
        }
        break;
    case 0x67: v = M8.a; M8.a = (uint8_t)(v >> 1 | (M8.psw & MC)); M8.psw = (uint8_t)((M8.psw & ~MC) | (v & 1 ? MC : 0)); break;
    case 0x77: M8.a = (uint8_t)(M8.a >> 1 | M8.a << 7); break;
    case 0xE7: M8.a = (uint8_t)(M8.a << 1 | M8.a >> 7); break;
    case 0xF7: v = M8.a; M8.a = (uint8_t)(v << 1 | M8.psw >> 7); M8.psw = (uint8_t)((M8.psw & ~MC) | (v & MC)); break;
    case 0x97: M8.psw &= (uint8_t)~MC; break;
    case 0xA7: M8.psw ^= MC; break;
    case 0x85: M8.psw &= (uint8_t)~MF; break;
    case 0x95: M8.psw ^= MF; break;
    case 0xA5: M8.f1 = false; break;
    case 0xB5: M8.f1 = !M8.f1; break;
    case 0xC7: M8.a = M8.psw | 8; break;
    case 0xD7: M8.psw = M8.a & 0xF7; m8Bank(); break;
    case 0xC5: M8.psw &= (uint8_t)~MB; m8Bank(); break;
    case 0xD5: M8.psw |= MB; m8Bank(); break;
    case 0xE5: M8.a11 = 0; break;
    case 0xF5: M8.a11 = 0x800; break;
    case 0x05: M8.xOn = true; break;
    case 0x15: M8.xOn = false; break;
    case 0x25: M8.tOn = true; break;
    case 0x35: M8.tOn = M8.tOver = false; break;
    case 0x42: M8.a = M8.timer; break;
    case 0x62: M8.timer = M8.a; break;
    case 0x55: M8.count = 1; M8.pre = 0; break;
    case 0x45:
        if (M8.count != 2)
            M8.t1 = MT1();
        M8.count = 2;
        break;
    case 0x65: M8.count = 0; break;
    case 0x16: m8If(M8.tFlag); M8.tFlag = false; break;
    case 0x26: m8If(true); break;                       // T0 is low: nothing is there.
    case 0x36: m8If(false); break;
    case 0x46: m8If(!MT1()); break;
    case 0x56: m8If(MT1()); break;
    case 0x76: m8If(M8.f1); break;
    case 0xB6: m8If(M8.psw & MF); break;
    case 0x86:
        if (!M8.irq)
            jni = M8.pc;
        m8If(M8.irq);
        break;
    case 0x96: m8If(M8.a != 0); break;
    case 0xC6: m8If(M8.a == 0); break;
    case 0xE6: m8If(!(M8.psw & MC)); break;
    case 0xF6: m8If(M8.psw & MC); break;
    case 0x08: M8.a = MBUSIN(); break;
    case 0x09: M8.a = M8.p1; break;
    case 0x0A: M8.a = MP2IN() & M8.p2; break;
    case 0x39: M8.p1 = M8.a; MP1(M8.p1); break;
    case 0x3A: M8.p2 = M8.a; MP2(M8.p2); break;
    case 0x89: M8.p1 |= m8Next(); MP1(M8.p1); break;
    case 0x99: M8.p1 &= m8Next(); MP1(M8.p1); break;
    case 0x8A: M8.p2 |= m8Next(); MP2(M8.p2); break;
    case 0x9A: M8.p2 &= m8Next(); MP2(M8.p2); break;
    case 0x88: case 0x98: m8Next(); break;              // The bus: nothing takes it.
    case 0x0C: case 0x0D: case 0x0E: case 0x0F:         // An 8243, which is not there.
        M8.p2 |= 15;
        MP2(M8.p2);
        M8.a = MP2IN() & 15;
        break;
    case 0x3C: case 0x3D: case 0x3E: case 0x3F: case 0x8C: case 0x8D: case 0x8E: case 0x8F: case 0x9C: case 0x9D: case 0x9E: case 0x9F:
        M8.p2 = (uint8_t)((M8.p2 & 0xF0) | (M8.a & 15));
        MP2(M8.p2);
        break;
    default: break;                                     // 00 NOP, 02 OUTL BUS, 75 ENT0 CLK, and those that are none.
    }
}
#endif
