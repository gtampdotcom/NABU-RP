/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            m6502.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - a 6502: NabuNes.c's, with the decimal mode of an NMOS 6502 (as MAME's m6502 does
//                  it: do_adc_d, do_sbc_d) and without the NES's mapper.
//
//                  Included by a board, which first defines:
//                    uint8_t S6_RD(uint16_t a), void S6_WR(uint16_t a, uint8_t v)
//                    uint8_t s6Ram[]          0000-01FF at least: the zero page and the stack
//                    S6_HOT                   where the loop goes
//                  and if it wants them:
//                    S6_DUMMY(a, v)           a read-modify-write's first write, of what it read (a C64's I/O sees it)
//                    S6_JAM(op)               an opcode that jams a 6502 (0x02 ...): a trap, say
//                    S6_MORE                  the rest of the opcodes that are not documented (ANC ALR ARR SBX ...)
//                    S6_STACK_RD(a), S6_STACK_WR(a, v), S6_ZP_RD(z)
//                                             the stack and the zero page's pointers elsewhere than s6Ram[] (an
//                                             Atari 2600's: its 128 bytes of RAM are both, and the TIA is below)
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

static uint8_t   s6A, s6X, s6Y, s6S, s6C, s6Z, s6I, s6D, s6V, s6N;       // s6Z: zero if it is set. s6N: bit 7.
static uint16_t  s6PC;
static int32_t   s6Cyc;
static bool      s6Nmi, s6NmiLine, s6Irq, s6Reset;

static const uint8_t s6Cycles[256] = {
    7,6,2,8,3,3,5,5,3,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,4,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,3,2,2,2,3,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    6,6,2,8,3,3,5,5,4,2,2,2,5,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4, 2,6,2,6,4,4,4,4,2,5,2,5,5,5,5,5,
    2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4, 2,5,2,5,4,4,4,4,2,4,2,4,4,4,4,4,
    2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
    2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6, 2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7
};

#ifdef S6_STACK_RD
#define S6PUSH(v)   S6_STACK_WR((uint16_t)(0x100 + s6S--), (uint8_t)(v))
#define S6POP()     S6_STACK_RD((uint16_t)(0x100 + (uint8_t)(++s6S)))
#else
#define S6PUSH(v)   (s6Ram[0x100 + s6S--] = (uint8_t)(v))
#define S6POP()     (s6Ram[0x100 + (uint8_t)(++s6S)])
#endif
#define S6NZ(v)     (s6Z = s6N = (uint8_t)(v))
#define S6FE()      S6_RD(s6PC++)
#define S6FLAGS(b)  ((uint8_t)((s6N & 0x80) | (s6V << 6) | 0x20 | ((b) << 4) | (s6D << 3) | (s6I << 2) | ((s6Z == 0) << 1) | s6C))

static inline uint16_t s6fe16(void)
{
    uint8_t l = S6FE();
    return (uint16_t)(l | (S6FE() << 8));
}

static inline uint16_t s6zp16(uint8_t z)
{
#ifdef S6_ZP_RD
    uint8_t l = S6_ZP_RD(z);
    return (uint16_t)(l | (S6_ZP_RD((uint8_t)(z + 1)) << 8));
#else
    return (uint16_t)(s6Ram[z] | (s6Ram[(uint8_t)(z + 1)] << 8));
#endif
}

static inline void s6SetFlags(uint8_t p)
{
    s6N = p;
    s6V = (p >> 6) & 1;
    s6D = (p >> 3) & 1;
    s6I = (p >> 2) & 1;
    s6Z = !(p & 2);
    s6C = p & 1;
    if ((s6Z == 0) && (p & 0x80))
        s6N = 0x80;
}

static inline void s6Adc(uint8_t v)
{
    if (s6D)
    {
        uint8_t c  = s6C;
        uint8_t al = (uint8_t)((s6A & 15) + (v & 15) + c);
        if (al > 9)
            al += 6;
        uint8_t ah = (uint8_t)((s6A >> 4) + (v >> 4) + (al > 15));
        s6Z = (uint8_t)(s6A + v + c);
        s6N = (uint8_t)(ah << 4);
        s6V = (uint8_t)(((~(s6A ^ v) & (s6A ^ (ah << 4))) >> 7) & 1);
        if (ah > 9)
            ah += 6;
        s6C = ah > 15;
        s6A = (uint8_t)((ah << 4) | (al & 15));
        return;
    }
    int t = s6A + v + s6C;
    s6V = (uint8_t)(((~(s6A ^ v) & (s6A ^ t)) >> 7) & 1);
    s6C = t > 0xFF;
    s6A = (uint8_t)t;
    S6NZ(s6A);
}

static inline void s6Sbc(uint8_t v)
{
    if (s6D)
    {
        uint8_t  c    = !s6C;
        uint16_t diff = (uint16_t)(s6A - v - c);
        uint8_t  al   = (uint8_t)((s6A & 15) - (v & 15) - c);
        if ((int8_t)al < 0)
            al -= 6;
        uint8_t ah = (uint8_t)((s6A >> 4) - (v >> 4) - ((int8_t)al < 0));
        S6NZ(diff);
        s6V = (uint8_t)((((s6A ^ v) & (s6A ^ diff)) >> 7) & 1);
        s6C = !(diff & 0xFF00);
        if ((int8_t)ah < 0)
            ah -= 6;
        s6A = (uint8_t)((ah << 4) | (al & 15));
        return;
    }
    v = (uint8_t)~v;
    int t = s6A + v + s6C;
    s6V = (uint8_t)(((~(s6A ^ v) & (s6A ^ t)) >> 7) & 1);
    s6C = t > 0xFF;
    s6A = (uint8_t)t;
    S6NZ(s6A);
}

static inline void s6Cmp(uint8_t r, uint8_t v)
{
    s6C = r >= v;
    S6NZ(r - v);
}

static void s6Interrupt(uint16_t vector, bool brk)
{
    S6PUSH(s6PC >> 8);
    S6PUSH(s6PC);
    S6PUSH(S6FLAGS(brk));
    s6I  = 1;
    s6PC = (uint16_t)(S6_RD(vector) | (S6_RD((uint16_t)(vector + 1)) << 8));
}

static void s6ResetCpu(void)
{
    s6A = s6X = s6Y = 0;
    s6S = 0xFD;
    s6SetFlags(0x24);
    s6Nmi = false;
    s6PC  = (uint16_t)(S6_RD(0xFFFC) | (S6_RD(0xFFFD) << 8));
}

// The NMI is an edge.
static inline void s6SetNmi(bool on)
{
    if (on && !s6NmiLine)
        s6Nmi = true;
    s6NmiLine = on;
}

#define S6A_IMM   ea = s6PC++;
#define S6A_ZP    ea = S6FE();
#define S6A_ZX    ea = (uint8_t)(S6FE() + s6X);
#define S6A_ZY    ea = (uint8_t)(S6FE() + s6Y);
#define S6A_AB    ea = s6fe16();
#ifdef S6_PAGEX
// S6_PAGEX(a): the read a 6502 makes before an indexed address is right, of its page before the carry (always for
// a write or a read-modify-write, for a read only if it crossed a page). For hardware that sees every access.
#define S6PX      S6_PAGEX((uint16_t)((ba & 0xFF00) | (ea & 0x00FF)));
#define S6PXR     if (((ea ^ ba) >> 8) != 0) { s6Cyc++; S6PX }
#define S6A_AX    ba = s6fe16(); ea = (uint16_t)(ba + s6X); S6PX
#define S6A_AY    ba = s6fe16(); ea = (uint16_t)(ba + s6Y); S6PX
#define S6A_IY    ba = s6zp16(S6FE()); ea = (uint16_t)(ba + s6Y); S6PX
#define S6A_AXR   ba = s6fe16(); ea = (uint16_t)(ba + s6X); S6PXR
#define S6A_AYR   ba = s6fe16(); ea = (uint16_t)(ba + s6Y); S6PXR
#define S6A_IYR   ba = s6zp16(S6FE()); ea = (uint16_t)(ba + s6Y); S6PXR
#define S6A_IX    ea = s6zp16((uint8_t)(S6FE() + s6X));
#else
#define S6A_AX    ba = s6fe16(); ea = (uint16_t)(ba + s6X);
#define S6A_AY    ba = s6fe16(); ea = (uint16_t)(ba + s6Y);
#define S6A_IX    ea = s6zp16((uint8_t)(S6FE() + s6X));
#define S6A_IY    ba = s6zp16(S6FE()); ea = (uint16_t)(ba + s6Y);
#define S6A_AXR   S6A_AX s6Cyc += ((ea ^ ba) >> 8) != 0;
#define S6A_AYR   S6A_AY s6Cyc += ((ea ^ ba) >> 8) != 0;
#define S6A_IYR   S6A_IY s6Cyc += ((ea ^ ba) >> 8) != 0;
#endif

#define S6D_ORA   s6A |= S6_RD(ea); S6NZ(s6A);
#define S6D_AND   s6A &= S6_RD(ea); S6NZ(s6A);
#define S6D_EOR   s6A ^= S6_RD(ea); S6NZ(s6A);
#define S6D_ADC   s6Adc(S6_RD(ea));
#define S6D_SBC   s6Sbc(S6_RD(ea));
#define S6D_CMP   s6Cmp(s6A, S6_RD(ea));
#define S6D_CPX   s6Cmp(s6X, S6_RD(ea));
#define S6D_CPY   s6Cmp(s6Y, S6_RD(ea));
#define S6D_LDA   s6A = S6_RD(ea); S6NZ(s6A);
#define S6D_LDX   s6X = S6_RD(ea); S6NZ(s6X);
#define S6D_LDY   s6Y = S6_RD(ea); S6NZ(s6Y);
#define S6D_LAX   s6A = s6X = S6_RD(ea); S6NZ(s6A);
#define S6D_STA   S6_WR(ea, s6A);
#define S6D_STX   S6_WR(ea, s6X);
#define S6D_STY   S6_WR(ea, s6Y);
#define S6D_SAX   S6_WR(ea, s6A & s6X);
#define S6D_BIT   m = S6_RD(ea); s6Z = s6A & m; s6N = m; s6V = (m >> 6) & 1;
#define S6D_NOP   (void)S6_RD(ea);
#ifdef S6_DUMMY
#define S6DW(a, v)  S6_DUMMY(a, v);
#else
#define S6DW(a, v)
#endif
#define S6D_ASL   m = S6_RD(ea); S6DW(ea, m) s6C = m >> 7; m = (uint8_t)(m << 1); S6_WR(ea, m); S6NZ(m);
#define S6D_LSR   m = S6_RD(ea); S6DW(ea, m) s6C = m & 1; m >>= 1; S6_WR(ea, m); S6NZ(m);
#define S6D_ROL   m = S6_RD(ea); S6DW(ea, m) t = s6C; s6C = m >> 7; m = (uint8_t)((m << 1) | t); S6_WR(ea, m); S6NZ(m);
#define S6D_ROR   m = S6_RD(ea); S6DW(ea, m) t = s6C; s6C = m & 1; m = (uint8_t)((m >> 1) | (t << 7)); S6_WR(ea, m); S6NZ(m);
#define S6D_INC   m = S6_RD(ea); S6DW(ea, m) m++; S6_WR(ea, m); S6NZ(m);
#define S6D_DEC   m = S6_RD(ea); S6DW(ea, m) m--; S6_WR(ea, m); S6NZ(m);
#define S6D_LAS   m = (uint8_t)(S6_RD(ea) & s6S); s6A = s6X = s6S = m; S6NZ(m);
#define S6D_SHA   S6_WR(ea, (uint8_t)(s6A & s6X & ((ea >> 8) + 1)));
#define S6D_SHX   S6_WR(ea, (uint8_t)(s6X & ((ea >> 8) + 1)));
#define S6D_SHY   S6_WR(ea, (uint8_t)(s6Y & ((ea >> 8) + 1)));
#define S6D_TAS   s6S = s6A & s6X; S6_WR(ea, (uint8_t)(s6S & ((ea >> 8) + 1)));
#define S6D_SLO   S6D_ASL s6A |= m; S6NZ(s6A);
#define S6D_RLA   S6D_ROL s6A &= m; S6NZ(s6A);
#define S6D_SRE   S6D_LSR s6A ^= m; S6NZ(s6A);
#define S6D_RRA   S6D_ROR s6Adc(m);
#define S6D_DCP   S6D_DEC s6Cmp(s6A, m);
#define S6D_ISB   S6D_INC s6Sbc(m);

#define S6OP(code, mode, what)  case code: { S6A_##mode S6D_##what } break;
#define S6BR(code, cond)        case code: m = S6FE(); if (cond) { ba = s6PC; s6PC = (uint16_t)(s6PC + (int8_t)m); s6Cyc += 1 + (((ba ^ s6PC) >> 8) != 0); } break;

// Till s6Cyc reaches it.
static void S6_HOT s6Run(int32_t until)
{
    if (s6Reset)
    {
        s6Cyc = until;
        return;
    }
    while (s6Cyc < until)
    {
        uint16_t ea = 0, ba = 0;
        uint8_t  m = 0, t = 0;

        if (s6Nmi)
        {
            s6Nmi = false;
            s6Interrupt(0xFFFA, false);
            s6Cyc += 7;
        }
        else if (s6Irq && !s6I)
        {
            s6Interrupt(0xFFFE, false);
            s6Cyc += 7;
        }
#ifdef S6_STEP
        S6_STEP();
#endif
        uint8_t op = S6FE();
        s6Cyc += s6Cycles[op];
        switch (op)
        {
            S6OP(0x01, IX, ORA)  S6OP(0x05, ZP, ORA)  S6OP(0x09, IMM, ORA) S6OP(0x0D, AB, ORA)
            S6OP(0x11, IYR, ORA) S6OP(0x15, ZX, ORA)  S6OP(0x19, AYR, ORA) S6OP(0x1D, AXR, ORA)
            S6OP(0x21, IX, AND)  S6OP(0x25, ZP, AND)  S6OP(0x29, IMM, AND) S6OP(0x2D, AB, AND)
            S6OP(0x31, IYR, AND) S6OP(0x35, ZX, AND)  S6OP(0x39, AYR, AND) S6OP(0x3D, AXR, AND)
            S6OP(0x41, IX, EOR)  S6OP(0x45, ZP, EOR)  S6OP(0x49, IMM, EOR) S6OP(0x4D, AB, EOR)
            S6OP(0x51, IYR, EOR) S6OP(0x55, ZX, EOR)  S6OP(0x59, AYR, EOR) S6OP(0x5D, AXR, EOR)
            S6OP(0x61, IX, ADC)  S6OP(0x65, ZP, ADC)  S6OP(0x69, IMM, ADC) S6OP(0x6D, AB, ADC)
            S6OP(0x71, IYR, ADC) S6OP(0x75, ZX, ADC)  S6OP(0x79, AYR, ADC) S6OP(0x7D, AXR, ADC)
            S6OP(0x81, IX, STA)  S6OP(0x85, ZP, STA)  S6OP(0x8D, AB, STA)
            S6OP(0x91, IY, STA)  S6OP(0x95, ZX, STA)  S6OP(0x99, AY, STA)  S6OP(0x9D, AX, STA)
            S6OP(0xA1, IX, LDA)  S6OP(0xA5, ZP, LDA)  S6OP(0xA9, IMM, LDA) S6OP(0xAD, AB, LDA)
            S6OP(0xB1, IYR, LDA) S6OP(0xB5, ZX, LDA)  S6OP(0xB9, AYR, LDA) S6OP(0xBD, AXR, LDA)
            S6OP(0xC1, IX, CMP)  S6OP(0xC5, ZP, CMP)  S6OP(0xC9, IMM, CMP) S6OP(0xCD, AB, CMP)
            S6OP(0xD1, IYR, CMP) S6OP(0xD5, ZX, CMP)  S6OP(0xD9, AYR, CMP) S6OP(0xDD, AXR, CMP)
            S6OP(0xE1, IX, SBC)  S6OP(0xE5, ZP, SBC)  S6OP(0xE9, IMM, SBC) S6OP(0xEB, IMM, SBC) S6OP(0xED, AB, SBC)
            S6OP(0xF1, IYR, SBC) S6OP(0xF5, ZX, SBC)  S6OP(0xF9, AYR, SBC) S6OP(0xFD, AXR, SBC)
            S6OP(0x06, ZP, ASL)  S6OP(0x0E, AB, ASL)  S6OP(0x16, ZX, ASL)  S6OP(0x1E, AX, ASL)
            S6OP(0x26, ZP, ROL)  S6OP(0x2E, AB, ROL)  S6OP(0x36, ZX, ROL)  S6OP(0x3E, AX, ROL)
            S6OP(0x46, ZP, LSR)  S6OP(0x4E, AB, LSR)  S6OP(0x56, ZX, LSR)  S6OP(0x5E, AX, LSR)
            S6OP(0x66, ZP, ROR)  S6OP(0x6E, AB, ROR)  S6OP(0x76, ZX, ROR)  S6OP(0x7E, AX, ROR)
            S6OP(0xC6, ZP, DEC)  S6OP(0xCE, AB, DEC)  S6OP(0xD6, ZX, DEC)  S6OP(0xDE, AX, DEC)
            S6OP(0xE6, ZP, INC)  S6OP(0xEE, AB, INC)  S6OP(0xF6, ZX, INC)  S6OP(0xFE, AX, INC)
            S6OP(0x86, ZP, STX)  S6OP(0x8E, AB, STX)  S6OP(0x96, ZY, STX)
            S6OP(0x84, ZP, STY)  S6OP(0x8C, AB, STY)  S6OP(0x94, ZX, STY)
            S6OP(0xA2, IMM, LDX) S6OP(0xA6, ZP, LDX)  S6OP(0xAE, AB, LDX)  S6OP(0xB6, ZY, LDX) S6OP(0xBE, AYR, LDX)
            S6OP(0xA0, IMM, LDY) S6OP(0xA4, ZP, LDY)  S6OP(0xAC, AB, LDY)  S6OP(0xB4, ZX, LDY) S6OP(0xBC, AXR, LDY)
            S6OP(0xE0, IMM, CPX) S6OP(0xE4, ZP, CPX)  S6OP(0xEC, AB, CPX)
            S6OP(0xC0, IMM, CPY) S6OP(0xC4, ZP, CPY)  S6OP(0xCC, AB, CPY)
            S6OP(0x24, ZP, BIT)  S6OP(0x2C, AB, BIT)
            // Not documented.
            S6OP(0xA3, IX, LAX)  S6OP(0xA7, ZP, LAX)  S6OP(0xAF, AB, LAX)  S6OP(0xB3, IYR, LAX) S6OP(0xB7, ZY, LAX) S6OP(0xBF, AYR, LAX)
            S6OP(0x83, IX, SAX)  S6OP(0x87, ZP, SAX)  S6OP(0x8F, AB, SAX)  S6OP(0x97, ZY, SAX)
            S6OP(0x03, IX, SLO)  S6OP(0x07, ZP, SLO)  S6OP(0x0F, AB, SLO)  S6OP(0x13, IY, SLO)  S6OP(0x17, ZX, SLO) S6OP(0x1B, AY, SLO) S6OP(0x1F, AX, SLO)
            S6OP(0x23, IX, RLA)  S6OP(0x27, ZP, RLA)  S6OP(0x2F, AB, RLA)  S6OP(0x33, IY, RLA)  S6OP(0x37, ZX, RLA) S6OP(0x3B, AY, RLA) S6OP(0x3F, AX, RLA)
            S6OP(0x43, IX, SRE)  S6OP(0x47, ZP, SRE)  S6OP(0x4F, AB, SRE)  S6OP(0x53, IY, SRE)  S6OP(0x57, ZX, SRE) S6OP(0x5B, AY, SRE) S6OP(0x5F, AX, SRE)
            S6OP(0x63, IX, RRA)  S6OP(0x67, ZP, RRA)  S6OP(0x6F, AB, RRA)  S6OP(0x73, IY, RRA)  S6OP(0x77, ZX, RRA) S6OP(0x7B, AY, RRA) S6OP(0x7F, AX, RRA)
            S6OP(0xC3, IX, DCP)  S6OP(0xC7, ZP, DCP)  S6OP(0xCF, AB, DCP)  S6OP(0xD3, IY, DCP)  S6OP(0xD7, ZX, DCP) S6OP(0xDB, AY, DCP) S6OP(0xDF, AX, DCP)
            S6OP(0xE3, IX, ISB)  S6OP(0xE7, ZP, ISB)  S6OP(0xEF, AB, ISB)  S6OP(0xF3, IY, ISB)  S6OP(0xF7, ZX, ISB) S6OP(0xFB, AY, ISB) S6OP(0xFF, AX, ISB)
            S6OP(0x04, ZP, NOP)  S6OP(0x44, ZP, NOP)  S6OP(0x64, ZP, NOP)  S6OP(0x0C, AB, NOP)
            S6OP(0x14, ZX, NOP)  S6OP(0x34, ZX, NOP)  S6OP(0x54, ZX, NOP)  S6OP(0x74, ZX, NOP)  S6OP(0xD4, ZX, NOP) S6OP(0xF4, ZX, NOP)
            S6OP(0x1C, AXR, NOP) S6OP(0x3C, AXR, NOP) S6OP(0x5C, AXR, NOP) S6OP(0x7C, AXR, NOP) S6OP(0xDC, AXR, NOP) S6OP(0xFC, AXR, NOP)
            S6OP(0x80, IMM, NOP) S6OP(0x82, IMM, NOP) S6OP(0x89, IMM, NOP) S6OP(0xC2, IMM, NOP) S6OP(0xE2, IMM, NOP)
            case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xEA: case 0xFA: break;

            case 0x0A: s6C = s6A >> 7; s6A = (uint8_t)(s6A << 1); S6NZ(s6A); break;
            case 0x4A: s6C = s6A & 1; s6A >>= 1; S6NZ(s6A); break;
            case 0x2A: t = s6C; s6C = s6A >> 7; s6A = (uint8_t)((s6A << 1) | t); S6NZ(s6A); break;
            case 0x6A: t = s6C; s6C = s6A & 1; s6A = (uint8_t)((s6A >> 1) | (t << 7)); S6NZ(s6A); break;
            case 0xAA: s6X = s6A; S6NZ(s6X); break;
            case 0x8A: s6A = s6X; S6NZ(s6A); break;
            case 0xA8: s6Y = s6A; S6NZ(s6Y); break;
            case 0x98: s6A = s6Y; S6NZ(s6A); break;
            case 0xBA: s6X = s6S; S6NZ(s6X); break;
            case 0x9A: s6S = s6X; break;
            case 0xE8: s6X++; S6NZ(s6X); break;
            case 0xC8: s6Y++; S6NZ(s6Y); break;
            case 0xCA: s6X--; S6NZ(s6X); break;
            case 0x88: s6Y--; S6NZ(s6Y); break;
            case 0x18: s6C = 0; break;
            case 0x38: s6C = 1; break;
            case 0x58: s6I = 0; break;
            case 0x78: s6I = 1; break;
            case 0xB8: s6V = 0; break;
            case 0xD8: s6D = 0; break;
            case 0xF8: s6D = 1; break;
            case 0x48: S6PUSH(s6A); break;
            case 0x68: s6A = S6POP(); S6NZ(s6A); break;
            case 0x08: S6PUSH(S6FLAGS(1)); break;
            case 0x28: s6SetFlags(S6POP()); break;
            case 0x00: s6PC++; s6Interrupt(0xFFFE, true); break;
            case 0x40: s6SetFlags(S6POP()); m = S6POP(); s6PC = (uint16_t)(m | (S6POP() << 8)); break;
            case 0x20: m = S6FE(); S6PUSH(s6PC >> 8); S6PUSH(s6PC); s6PC = (uint16_t)(m | (S6_RD(s6PC) << 8)); break;
            case 0x60: m = S6POP(); s6PC = (uint16_t)((m | (S6POP() << 8)) + 1); break;
            case 0x4C: s6PC = s6fe16(); break;
            case 0x6C: ea = s6fe16(); m = S6_RD(ea); s6PC = (uint16_t)(m | (S6_RD((uint16_t)((ea & 0xFF00) | ((ea + 1) & 0xFF))) << 8)); break;
            S6BR(0x10, !(s6N & 0x80)) S6BR(0x30, s6N & 0x80) S6BR(0x50, !s6V) S6BR(0x70, s6V)
            S6BR(0x90, !s6C) S6BR(0xB0, s6C) S6BR(0xD0, s6Z != 0) S6BR(0xF0, s6Z == 0)
#ifdef S6_MORE
            case 0x0B: case 0x2B: s6A &= S6FE(); S6NZ(s6A); s6C = s6A >> 7; break;                            // ANC
            case 0x4B: s6A &= S6FE(); s6C = s6A & 1; s6A >>= 1; S6NZ(s6A); break;                           // ALR
            case 0x6B: s6A &= S6FE(); s6A = (uint8_t)((s6A >> 1) | (s6C << 7)); S6NZ(s6A);                  // ARR
                       s6C = (s6A >> 6) & 1; s6V = (uint8_t)(((s6A >> 6) ^ (s6A >> 5)) & 1); break;
            case 0xCB: m = S6FE(); t = s6A & s6X; s6C = t >= m; s6X = (uint8_t)(t - m); S6NZ(s6X); break;     // SBX
            case 0xAB: s6A = s6X = (uint8_t)((s6A | 0xEE) & S6FE()); S6NZ(s6A); break;                         // LXA
            case 0x8B: s6A = (uint8_t)((s6A | 0xEE) & s6X & S6FE()); S6NZ(s6A); break;                         // XAA
            S6OP(0xBB, AYR, LAS) S6OP(0x9F, AY, SHA) S6OP(0x93, IY, SHA) S6OP(0x9E, AY, SHX) S6OP(0x9C, AX, SHY)
            S6OP(0x9B, AY, TAS)
#endif
#ifdef S6_JAM
            default: S6_JAM(op); break;                 // The rest jam a 6502.
#else
            default: break;                             // The rest jam a 6502: carry on.
#endif
        }
    }
}
