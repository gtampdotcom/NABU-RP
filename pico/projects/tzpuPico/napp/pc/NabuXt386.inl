/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuXt386.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - the PC emulator's CPU when it can be a 386 (the plugin's, napp/pc; the firmware
//                  has NabuXtCpu.inl): an 80186 as NabuXtCpu.inl's, or with c386 an 80386 in real mode.
//
//                  The 386's real mode: 32-bit registers (EAX...), operands of 32 bits (66h) and addresses of
//                  32 bits (67h, ModRM with SIB), FS and GS (64h 65h), and 0F's: Jcc near, SETcc, MOVZX MOVSX,
//                  BT BTS BTR BTC, BSF BSR, SHLD SHRD, IMUL r,rm, PUSH and POP FS GS, LSS LFS LGS, MOV to and
//                  from CRn DRn TRn, SMSW LMSW, SGDT SIDT LGDT LIDT, CLTS. As a 386's: FLAGS bits 12-14 (IOPL,
//                  NT) can be set, 15 is 0, EFLAGS' AC and ID cannot be (so it is found to be a 386, not a
//                  486); PUSH SP pushes SP as it was; a divide error is at the instruction. No protected mode:
//                  CR0's PE stays 0. The A20 line is off: addresses wrap at 1M. No 387.
//
//                  Given by NabuXt.c, as for NabuXtCpu.inl: pcRead8/pcWrite8, pcIn/pcOut, pcBiosCall (0F FF nn),
//                  pcIrq.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUXT386_INL
#define NABUXT386_INL

#ifndef XTCPU_HOT
#define XTCPU_HOT
#endif
#define XTCPU_IS386         1
#define C_AI                static inline __attribute__((always_inline))

enum { F_CF = 0x001, F_PF = 0x004, F_AF = 0x010, F_ZF = 0x040, F_SF = 0x080, F_TF = 0x100, F_IF = 0x200, F_DF = 0x400, F_OF = 0x800 };
enum { R_AX, R_CX, R_DX, R_BX, R_SP, R_BP, R_SI, R_DI };
enum { S_ES, S_CS, S_SS, S_DS, S_FS, S_GS };

typedef union { uint32_t d; uint16_t w; uint8_t b[2]; } t_CReg;

static t_CReg   cRg[8];                                 // EAX ECX EDX EBX ESP EBP ESI EDI
static uint16_t cS[6];                                  // ES CS SS DS FS GS
static uint16_t cIp, cF;
static uint16_t cIp0;                                   // Where the instruction began, its prefixes too.
static int      cSegOv;                                 // A segment named by a prefix, -1 if none.
static uint8_t  cRep;                                   // 0, 0xF2 (REPNZ), 0xF3 (REP, REPZ).
static bool     cHalted, cNoInt;                        // HLT; MOV SS, POP SS, STI: no interrupt before the next.
static int32_t  cLeft;                                  // Cycles of this slice that are left.
static uint32_t cTotal;
static uint8_t  cParity[256];
static bool     c386;                                   // A 386 (else a 186).
static bool     cO32, cA32;                             // This instruction's 66h, 67h.
static uint32_t cAm = 0xFFFF;                           // Its offsets' mask: 16 bits, or 32 with 67h.
static uint32_t cCr[4], cDr[8], cTr[8];
static uint8_t  cGdt[6], cIdt[6] = { 0xFF, 0x03, 0, 0, 0, 0 };

static uint8_t  mMod, mReg, mRm;                        // The ModRM byte.
static uint32_t mOff;                                   // A memory operand: its offset and segment.
static int      mSeg;

#define AL  (cRg[R_AX].b[0])
#define AH  (cRg[R_AX].b[1])
#define CL  (cRg[R_CX].b[0])
#define AX  (cRg[R_AX].w)
#define CX  (cRg[R_CX].w)
#define DX  (cRg[R_DX].w)
#define BX  (cRg[R_BX].w)
#define SP  (cRg[R_SP].w)
#define BP  (cRg[R_BP].w)
#define SI  (cRg[R_SI].w)
#define DI  (cRg[R_DI].w)
#define EAX (cRg[R_AX].d)
#define ECX (cRg[R_CX].d)
#define EDX (cRg[R_DX].d)
#define EBX (cRg[R_BX].d)
#define ESP (cRg[R_SP].d)
#define EBP (cRg[R_BP].d)
#define ESI (cRg[R_SI].d)
#define EDI (cRg[R_DI].d)

C_AI uint8_t *cReg8(int i)                              // AL CL DL BL AH CH DH BH
{
    return &cRg[i & 3].b[i >> 2];
}

C_AI uint32_t cMask(int s) { return s == 1 ? 0xFFu : s == 2 ? 0xFFFFu : 0xFFFFFFFFu; }
C_AI uint32_t cTop(int s)  { return s == 1 ? 0x80u : s == 2 ? 0x8000u : 0x80000000u; }

C_AI uint32_t cGetR(int s, int i)
{
    return s == 1 ? *cReg8(i) : s == 2 ? cRg[i].w : cRg[i].d;
}

C_AI void cSetR(int s, int i, uint32_t v)
{
    if (s == 1)
        *cReg8(i) = (uint8_t)v;
    else if (s == 2)
        cRg[i].w = (uint16_t)v;
    else
        cRg[i].d = v;
}

C_AI uint32_t cLin(int seg, uint32_t off)
{
    return (((uint32_t)cS[seg] << 4) + off) & 0xFFFFF;
}

C_AI uint8_t cRd8(int seg, uint32_t off)
{
    return pcRead8(cLin(seg, off));
}

C_AI uint16_t cRd16(int seg, uint32_t off)
{
    return (uint16_t)(pcRead8(cLin(seg, off)) | (pcRead8(cLin(seg, (off + 1) & cAm)) << 8));
}

C_AI uint32_t cRd32(int seg, uint32_t off)
{
    return cRd16(seg, off) | ((uint32_t)cRd16(seg, (off + 2) & cAm) << 16);
}

C_AI void cWr8(int seg, uint32_t off, uint8_t v)
{
    pcWrite8(cLin(seg, off), v);
}

C_AI void cWr16(int seg, uint32_t off, uint16_t v)
{
    pcWrite8(cLin(seg, off), (uint8_t)v);
    pcWrite8(cLin(seg, (off + 1) & cAm), (uint8_t)(v >> 8));
}

C_AI void cWr32(int seg, uint32_t off, uint32_t v)
{
    cWr16(seg, off, (uint16_t)v);
    cWr16(seg, (off + 2) & cAm, (uint16_t)(v >> 16));
}

C_AI uint32_t cRdS(int s, int seg, uint32_t off)
{
    return s == 1 ? cRd8(seg, off) : s == 2 ? cRd16(seg, off) : cRd32(seg, off);
}

C_AI void cWrS(int s, int seg, uint32_t off, uint32_t v)
{
    if (s == 1)
        cWr8(seg, off, (uint8_t)v);
    else if (s == 2)
        cWr16(seg, off, (uint16_t)v);
    else
        cWr32(seg, off, v);
}

C_AI uint8_t cFetch8(void)
{
    uint8_t v = pcRead8(cLin(S_CS, cIp));
    cIp++;
    return v;
}

C_AI uint16_t cFetch16(void)
{
    uint16_t v = cFetch8();
    return (uint16_t)(v | (cFetch8() << 8));
}

C_AI uint32_t cFetch32(void)
{
    uint32_t v = cFetch16();
    return v | ((uint32_t)cFetch16() << 16);
}

C_AI uint32_t cFetchS(int s)
{
    return s == 1 ? cFetch8() : s == 2 ? cFetch16() : cFetch32();
}

// The stack: SP, 16 bits, whatever the instruction's address size.
C_AI void cPush16(uint16_t v)
{
    SP -= 2;
    pcWrite8(cLin(S_SS, SP), (uint8_t)v);
    pcWrite8(cLin(S_SS, (uint16_t)(SP + 1)), (uint8_t)(v >> 8));
}

C_AI void cPush32(uint32_t v)
{
    SP -= 4;
    for (int i = 0; i < 4; i++)
        pcWrite8(cLin(S_SS, (uint16_t)(SP + i)), (uint8_t)(v >> (i * 8)));
}

C_AI uint16_t cPop16(void)
{
    uint16_t v = (uint16_t)(pcRead8(cLin(S_SS, SP)) | (pcRead8(cLin(S_SS, (uint16_t)(SP + 1))) << 8));
    SP += 2;
    return v;
}

C_AI uint32_t cPop32(void)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        v |= (uint32_t)pcRead8(cLin(S_SS, (uint16_t)(SP + i))) << (i * 8);
    SP += 4;
    return v;
}

C_AI void cPush(uint16_t v)                             // NabuXtCpu.inl's: 16 bits.
{
    cPush16(v);
}

C_AI uint16_t cPop(void)
{
    return cPop16();
}

C_AI void cPushO(uint32_t v)                            // The operand size's.
{
    if (cO32)
        cPush32(v);
    else
        cPush16((uint16_t)v);
}

C_AI uint32_t cPopO(void)
{
    return cO32 ? cPop32() : cPop16();
}

C_AI int cDefSeg(int seg)
{
    return cSegOv >= 0 ? cSegOv : seg;
}

// ---------------------------------------------------------------------------
// ModRM: 16-bit addresses, or 32-bit ones (67h) with SIB.
// ---------------------------------------------------------------------------
static XTCPU_HOT void cModrm(void)
{
    uint8_t m = cFetch8();
    mMod = m >> 6;
    mReg = (m >> 3) & 7;
    mRm  = m & 7;
    if (mMod == 3)
        return;
    uint32_t ea;
    int      seg = S_DS;
    if (!cA32)
    {
        switch (mRm)
        {
        case 0:  ea = (uint16_t)(BX + SI); cLeft -= 7; break;
        case 1:  ea = (uint16_t)(BX + DI); cLeft -= 8; break;
        case 2:  ea = (uint16_t)(BP + SI); seg = S_SS; cLeft -= 8; break;
        case 3:  ea = (uint16_t)(BP + DI); seg = S_SS; cLeft -= 7; break;
        case 4:  ea = SI; cLeft -= 5; break;
        case 5:  ea = DI; cLeft -= 5; break;
        case 6:
            if (mMod == 0)
            {
                ea = cFetch16();
                cLeft -= 6;
            }
            else
            {
                ea  = BP;
                seg = S_SS;
                cLeft -= 5;
            }
            break;
        default: ea = BX; cLeft -= 5; break;
        }
        if (mMod == 1)
            ea += (uint32_t)(int32_t)(int8_t)cFetch8();
        else if (mMod == 2)
            ea += cFetch16();
        mOff = ea & 0xFFFF;
    }
    else
    {
        if (mRm == 4)                                   // SIB
        {
            uint8_t sib = cFetch8(), base = sib & 7, idx = (sib >> 3) & 7;
            if (base == 5 && mMod == 0)
                ea = cFetch32();
            else
            {
                ea = cRg[base].d;
                if (base == R_SP || base == R_BP)
                    seg = S_SS;
            }
            if (idx != 4)
                ea += cRg[idx].d << (sib >> 6);
        }
        else if (mRm == 5 && mMod == 0)
            ea = cFetch32();
        else
        {
            ea = cRg[mRm].d;
            if (mRm == R_BP)
                seg = S_SS;
        }
        if (mMod == 1)
            ea += (uint32_t)(int32_t)(int8_t)cFetch8();
        else if (mMod == 2)
            ea += cFetch32();
        cLeft -= 6;
        mOff = ea;
    }
    mSeg = cDefSeg(seg);
}

C_AI uint32_t cGetE(int s)
{
    return mMod == 3 ? cGetR(s, mRm) : cRdS(s, mSeg, mOff);
}

C_AI void cSetE(int s, uint32_t v)
{
    if (mMod == 3)
        cSetR(s, mRm, v);
    else
        cWrS(s, mSeg, mOff, v);
}

C_AI uint8_t cGetE8(void)            { return (uint8_t)cGetE(1); }
C_AI uint16_t cGetE16(void)          { return (uint16_t)cGetE(2); }
C_AI void cSetE8(uint8_t v)          { cSetE(1, v); }
C_AI void cSetE16(uint16_t v)        { cSetE(2, v); }

// ---------------------------------------------------------------------------
// Flags
// ---------------------------------------------------------------------------
C_AI void cSzp(uint32_t r, int s)
{
    r &= cMask(s);
    cF = (uint16_t)((cF & ~(F_ZF | F_SF | F_PF)) | (r ? 0 : F_ZF) | (r & cTop(s) ? F_SF : 0) | cParity[r & 0xFF]);
}

C_AI void cSzp8(uint8_t r)   { cSzp(r, 1); }
C_AI void cSzp16(uint16_t r) { cSzp(r, 2); }

C_AI void cSetF(uint16_t f, bool on)
{
    cF = on ? (cF | f) : (uint16_t)(cF & ~f);
}

// op: 0 ADD 1 OR 2 ADC 3 SBB 4 AND 5 SUB 6 XOR 7 CMP. The result (CMP: a).
C_AI uint32_t cAlu(int op, uint32_t a, uint32_t b, int s)
{
    uint32_t m = cMask(s), t = cTop(s), c = 0;
    uint64_t r;
    a &= m;
    b &= m;
    switch (op)
    {
    case 2: c = cF & F_CF; // fall through
    case 0:
        r = (uint64_t)a + b + c;
        cF = (uint16_t)((cF & ~(F_CF | F_OF | F_AF)) | ((r >> (8 * s)) & 1 ? F_CF : 0) | (((a ^ (uint32_t)r) & (b ^ (uint32_t)r) & t) ? F_OF : 0) | ((a ^ b ^ (uint32_t)r) & 0x10));
        cSzp((uint32_t)r, s);
        return (uint32_t)r & m;
    case 3: c = cF & F_CF; // fall through
    case 5:
    case 7:
        r = (uint64_t)a - b - c;
        cF = (uint16_t)((cF & ~(F_CF | F_OF | F_AF)) | ((r >> (8 * s)) & 1 ? F_CF : 0) | (((a ^ b) & (a ^ (uint32_t)r) & t) ? F_OF : 0) | ((a ^ b ^ (uint32_t)r) & 0x10));
        cSzp((uint32_t)r, s);
        return op == 7 ? a : (uint32_t)r & m;
    case 1: r = a | b; break;
    case 4: r = a & b; break;
    default: r = a ^ b; break;
    }
    cF &= ~(F_CF | F_OF | F_AF);
    cSzp((uint32_t)r, s);
    return (uint32_t)r;
}

static XTCPU_HOT uint8_t  cAlu8(int op, uint8_t a, uint8_t b)    { return (uint8_t)cAlu(op, a, b, 1); }
static XTCPU_HOT uint16_t cAlu16(int op, uint16_t a, uint16_t b) { return (uint16_t)cAlu(op, a, b, 2); }

C_AI uint32_t cInc(uint32_t a, int d, int s)            // INC (d 1), DEC (d -1): the carry stays.
{
    uint32_t m = cMask(s), t = cTop(s), r = (a + (uint32_t)d) & m;
    cF = (uint16_t)((cF & ~(F_OF | F_AF)) | ((d > 0 ? r == t : r == t - 1) ? F_OF : 0) | ((a ^ r) & 0x10));
    cSzp(r, s);
    return r;
}

// Shifts and rotates: op as ModRM's reg (0 ROL 1 ROR 2 RCL 3 RCR 4 SHL 5 SHR 6 SHL 7 SAR).
static XTCPU_HOT uint32_t cShift(int op, uint32_t v, unsigned n, int s)
{
    unsigned bits = 8u * (unsigned)s;
    uint32_t top = cTop(s), mask = cMask(s);
    uint32_t a = v & mask;
    n &= 31;
    if (n == 0)
        return a;
    cLeft -= (int32_t)(4 * n);
    unsigned cf = cF & F_CF;
    switch (op)
    {
    case 0:
        for (unsigned i = 0; i < n; i++)
        {
            cf = (a & top) ? 1 : 0;
            a  = ((a << 1) | cf) & mask;
        }
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a & top) ? 1 : 0) ^ cf);
        return a;
    case 1:
        for (unsigned i = 0; i < n; i++)
        {
            cf = a & 1;
            a  = (a >> 1) | (cf ? top : 0);
        }
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a ^ (a << 1)) & top) != 0);
        return a;
    case 2:
        for (unsigned i = 0; i < n; i++)
        {
            unsigned out = (a & top) ? 1 : 0;
            a  = ((a << 1) | cf) & mask;
            cf = out;
        }
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a & top) ? 1 : 0) ^ cf);
        return a;
    case 3:
        for (unsigned i = 0; i < n; i++)
        {
            unsigned out = a & 1;
            a  = (a >> 1) | (cf ? top : 0);
            cf = out;
        }
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a ^ (a << 1)) & top) != 0);
        return a;
    case 4:
    case 6:
        cf = n <= bits ? (unsigned)((a >> (bits - n)) & 1) : 0;
        a  = (uint32_t)(((uint64_t)a << n) & mask);
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a & top) ? 1 : 0) ^ cf);
        break;
    case 5:
        cf = n <= bits ? (unsigned)((a >> (n - 1)) & 1) : 0;
        cSetF(F_OF, (v & top) != 0 && n == 1);
        a  = n < bits ? a >> n : 0;
        cSetF(F_CF, cf);
        break;
    default:
    {
        int32_t  sv = s == 4 ? (int32_t)a : s == 2 ? (int16_t)a : (int8_t)a;
        unsigned k  = n < bits ? n : bits;
        cf = (unsigned)(sv >> (k - 1)) & 1;
        a  = (uint32_t)(k >= 32 ? (sv >> 31) : (sv >> k)) & mask;
        cSetF(F_CF, cf);
        cF &= ~F_OF;
        break;
    }
    }
    cF &= ~F_AF;
    cSzp(a, s);
    return a;
}

// ---------------------------------------------------------------------------
// Interrupts
// ---------------------------------------------------------------------------
C_AI uint16_t cFlagsOut(void)                           // FLAGS as pushed: the 186's top four bits are ones.
{
    return (uint16_t)(c386 ? ((cF & 0x7FD5) | 2) : (cF | 0xF002));
}

C_AI void cFlagsIn(uint32_t v)
{
    cF = (uint16_t)(c386 ? ((v & 0x7FD5) | 2) : ((v & 0x0FD5) | 0xF002));
}

static XTCPU_HOT void cInt(uint8_t n)
{
    cPush16(cFlagsOut());
    cPush16(cS[S_CS]);
    cPush16(cIp);
    cF &= ~(F_IF | F_TF);
    cIp       = pcRead8(n * 4u) | (uint16_t)(pcRead8(n * 4u + 1) << 8);
    cS[S_CS]  = pcRead8(n * 4u + 2) | (uint16_t)(pcRead8(n * 4u + 3) << 8);
    cHalted   = false;
    cLeft    -= 51;
}

static void cBad(void)                                  // An opcode it does not have: INT 6, at it.
{
    cIp = cIp0;
    cInt(6);
}

static void cDivError(void)                             // The 186: after the instruction; the 386: at it.
{
    if (c386)
        cIp = cIp0;
    cInt(0);
}

// ---------------------------------------------------------------------------
// Strings: REP repeats up to so many at a time, then the instruction again, so that interrupts come.
// SI DI CX, or ESI EDI ECX with 67h.
// ---------------------------------------------------------------------------
#define C_REP_SLICE     64

C_AI uint32_t cSiV(void)          { return cA32 ? ESI : SI; }
C_AI uint32_t cDiV(void)          { return cA32 ? EDI : DI; }
C_AI void     cSiAdd(int32_t d)   { if (cA32) ESI += (uint32_t)d; else SI = (uint16_t)(SI + d); }
C_AI void     cDiAdd(int32_t d)   { if (cA32) EDI += (uint32_t)d; else DI = (uint16_t)(DI + d); }
C_AI uint32_t cCount(void)        { return cA32 ? ECX : CX; }
C_AI uint32_t cCountDec(void)     { if (cA32) return --ECX; return --CX; }

C_AI uint32_t cInS(int s, uint16_t port)
{
    uint32_t v = 0;
    for (int i = 0; i < s; i++)
        v |= (uint32_t)pcIn((uint16_t)(port + i)) << (i * 8);
    return v;
}

C_AI void cOutS(int s, uint16_t port, uint32_t v)
{
    for (int i = 0; i < s; i++)
        pcOut((uint16_t)(port + i), (uint8_t)(v >> (i * 8)));
}

C_AI void cStringS(uint8_t op, int s)
{
    int      src = cDefSeg(S_DS);
    int32_t  d   = (cF & F_DF) ? -s : s;
    int      n   = cRep ? C_REP_SLICE : 1;
    if (cRep && cCount() == 0)
        return;
    while (n-- > 0)
    {
        switch (op)
        {
        case 0xA4: case 0xA5: cWrS(s, S_ES, cDiV(), cRdS(s, src, cSiV())); cSiAdd(d); cDiAdd(d); cLeft -= 17; break;
        case 0xA6: case 0xA7: cAlu(7, cRdS(s, src, cSiV()), cRdS(s, S_ES, cDiV()), s); cSiAdd(d); cDiAdd(d); cLeft -= 22; break;
        case 0xAA: case 0xAB: cWrS(s, S_ES, cDiV(), cGetR(s, R_AX)); cDiAdd(d); cLeft -= 10; break;
        case 0xAC: case 0xAD: cSetR(s, R_AX, cRdS(s, src, cSiV())); cSiAdd(d); cLeft -= 13; break;
        case 0xAE: case 0xAF: cAlu(7, cGetR(s, R_AX), cRdS(s, S_ES, cDiV()), s); cDiAdd(d); cLeft -= 15; break;
        case 0x6C: case 0x6D: cWrS(s, S_ES, cDiV(), cInS(s, DX)); cDiAdd(d); cLeft -= 14; break;
        default: cOutS(s, DX, cRdS(s, src, cSiV())); cSiAdd(d); cLeft -= 14; break;
        }
        if (!cRep)
            return;
        if (cCountDec() == 0)
            return;
        if ((op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF) && ((cF & F_ZF) != 0) != (cRep == 0xF3))
            return;
    }
    cIp = cIp0;                                         // More: again, after any interrupt.
}

static XTCPU_HOT void cString(uint8_t op)
{
    if (!(op & 1))
        cStringS(op, 1);
    else if (cO32)
        cStringS(op, 4);
    else
        cStringS(op, 2);
}

// ---------------------------------------------------------------------------
// Groups
// ---------------------------------------------------------------------------
static XTCPU_HOT void cGroup3(int s)                    // F6, F7
{
    uint32_t a = cGetE(s);
    switch (mReg)
    {
    case 0:
    case 1: cAlu(4, a, cFetchS(s), s); cLeft -= 5; return;
    case 2: cSetE(s, ~a); cLeft -= 3; return;
    case 3: cSetE(s, cAlu(5, 0, a, s)); cLeft -= 3; return;
    default: break;
    }
    if (s == 1)
    {
        switch (mReg)
        {
        case 4:
        {
            uint16_t r = (uint16_t)(AL * a);
            AX = r;
            cSetF(F_CF | F_OF, (r >> 8) != 0);
            cSzp8((uint8_t)r);
            cLeft -= 70;
            break;
        }
        case 5:
        {
            int16_t r = (int16_t)((int8_t)AL * (int8_t)a);
            AX = (uint16_t)r;
            cSetF(F_CF | F_OF, r != (int8_t)r);
            cSzp8((uint8_t)r);
            cLeft -= 80;
            break;
        }
        case 6:
        {
            cLeft -= 80;
            if (a == 0 || AX / a > 0xFF)
            {
                cDivError();
                return;
            }
            uint16_t q = (uint16_t)(AX / a), r = (uint16_t)(AX % a);
            AL = (uint8_t)q;
            AH = (uint8_t)r;
            break;
        }
        default:
        {
            cLeft -= 100;
            int16_t n = (int16_t)AX;
            if (a == 0)
            {
                cDivError();
                return;
            }
            int32_t q = n / (int8_t)a, r = n % (int8_t)a;
            if (q > 127 || q < -128)
            {
                cDivError();
                return;
            }
            AL = (uint8_t)q;
            AH = (uint8_t)r;
            break;
        }
        }
        return;
    }
    if (s == 2)
    {
        switch (mReg)
        {
        case 4:
        {
            uint32_t r = (uint32_t)AX * a;
            AX = (uint16_t)r;
            DX = (uint16_t)(r >> 16);
            cSetF(F_CF | F_OF, DX != 0);
            cSzp16(AX);
            cLeft -= 118;
            break;
        }
        case 5:
        {
            int32_t r = (int32_t)(int16_t)AX * (int16_t)a;
            AX = (uint16_t)r;
            DX = (uint16_t)((uint32_t)r >> 16);
            cSetF(F_CF | F_OF, r != (int16_t)r);
            cSzp16(AX);
            cLeft -= 128;
            break;
        }
        case 6:
        {
            cLeft -= 144;
            uint32_t n = ((uint32_t)DX << 16) | AX;
            if (a == 0 || n / a > 0xFFFF)
            {
                cDivError();
                return;
            }
            AX = (uint16_t)(n / a);
            DX = (uint16_t)(n % a);
            break;
        }
        default:
        {
            cLeft -= 165;
            int32_t n = (int32_t)(((uint32_t)DX << 16) | AX);
            if (a == 0 || (n == INT32_MIN && (int16_t)a == -1))
            {
                cDivError();
                return;
            }
            int32_t q = n / (int16_t)a, r = n % (int16_t)a;
            if (q > 32767 || q < -32768)
            {
                cDivError();
                return;
            }
            AX = (uint16_t)q;
            DX = (uint16_t)r;
            break;
        }
        }
        return;
    }
    switch (mReg)
    {
    case 4:
    {
        uint64_t r = (uint64_t)EAX * a;
        EAX = (uint32_t)r;
        EDX = (uint32_t)(r >> 32);
        cSetF(F_CF | F_OF, EDX != 0);
        cSzp(EAX, 4);
        cLeft -= 150;
        break;
    }
    case 5:
    {
        int64_t r = (int64_t)(int32_t)EAX * (int32_t)a;
        EAX = (uint32_t)r;
        EDX = (uint32_t)((uint64_t)r >> 32);
        cSetF(F_CF | F_OF, r != (int32_t)r);
        cSzp(EAX, 4);
        cLeft -= 150;
        break;
    }
    case 6:
    {
        cLeft -= 180;
        uint64_t n = ((uint64_t)EDX << 32) | EAX;
        if (a == 0 || n / a > 0xFFFFFFFFull)
        {
            cDivError();
            return;
        }
        EAX = (uint32_t)(n / a);
        EDX = (uint32_t)(n % a);
        break;
    }
    default:
    {
        cLeft -= 200;
        int64_t n = (int64_t)(((uint64_t)EDX << 32) | EAX);
        if (a == 0 || (n == INT64_MIN && (int32_t)a == -1))
        {
            cDivError();
            return;
        }
        int64_t q = n / (int32_t)a, r = n % (int32_t)a;
        if (q > INT32_MAX || q < INT32_MIN)
        {
            cDivError();
            return;
        }
        EAX = (uint32_t)q;
        EDX = (uint32_t)r;
        break;
    }
    }
}

static XTCPU_HOT bool cCond(int c)                      // Jcc's condition, 0-15.
{
    bool r;
    switch (c >> 1)
    {
    case 0:  r = cF & F_OF; break;
    case 1:  r = cF & F_CF; break;
    case 2:  r = cF & F_ZF; break;
    case 3:  r = (cF & (F_CF | F_ZF)) != 0; break;
    case 4:  r = cF & F_SF; break;
    case 5:  r = cF & F_PF; break;
    case 6:  r = ((cF & F_SF) != 0) != ((cF & F_OF) != 0); break;
    default: r = (cF & F_ZF) || (((cF & F_SF) != 0) != ((cF & F_OF) != 0)); break;
    }
    return (c & 1) ? !r : r;
}

C_AI int32_t cSx(uint32_t v, int s)                     // Signed, of s bytes.
{
    return s == 1 ? (int8_t)v : s == 2 ? (int16_t)v : (int32_t)v;
}

// ---------------------------------------------------------------------------
// ADD OR ADC SBB AND SUB XOR CMP, and the others that are the same for each size.
// ---------------------------------------------------------------------------
C_AI void cAluOp(int alu, int form, int s)
{
    uint32_t r;
    switch (form)
    {
    case 0:                                             // rm, r
        cModrm();
        r = cAlu(alu, cGetE(s), cGetR(s, mReg), s);
        if (alu != 7)
            cSetE(s, r);
        cLeft -= mMod == 3 ? 3 : 16;
        break;
    case 1:                                             // r, rm
        cModrm();
        r = cAlu(alu, cGetR(s, mReg), cGetE(s), s);
        if (alu != 7)
            cSetR(s, mReg, r);
        cLeft -= mMod == 3 ? 3 : 9;
        break;
    default:                                            // A, immediate
        r = cAlu(alu, cGetR(s, R_AX), cFetchS(s), s);
        if (alu != 7)
            cSetR(s, R_AX, r);
        cLeft -= 4;
        break;
    }
}

// The bit instructions: 0 BT 1 BTS 2 BTR 3 BTC; bit: the register's (r) or the immediate's.
static XTCPU_HOT void cBitOp(int what, uint32_t bit, bool r, int s)
{
    unsigned bits = 8u * (unsigned)s;
    if (mMod != 3 && r)                                 // Memory and a register: the bit can be outside the operand.
    {
        int32_t sb = cSx(bit, s);
        mOff = (mOff + (uint32_t)((sb >> (s == 2 ? 4 : 5)) * s)) & cAm;
    }
    uint32_t n = bit & (bits - 1), v = cGetE(s);
    cSetF(F_CF, (v >> n) & 1);
    if (what == 0)
    {
        cLeft -= 6;
        return;
    }
    v = what == 1 ? (v | (1u << n)) : what == 2 ? (v & ~(1u << n)) : (v ^ (1u << n));
    cSetE(s, v);
    cLeft -= 8;
}

// SHLD (left), SHRD.
static XTCPU_HOT void cShiftD(bool left, unsigned n, int s)
{
    unsigned bits = 8u * (unsigned)s;
    uint32_t m = cMask(s), d = cGetE(s), src = cGetR(s, mReg), r;
    n &= 31;
    if (n == 0)
        return;
    if (left)
    {
        uint64_t v = ((uint64_t)d << bits) | src;
        cSetF(F_CF, n <= bits && ((d >> (bits - n)) & 1));
        v <<= n;
        r = (uint32_t)(v >> bits) & m;
    }
    else
    {
        uint64_t v = ((uint64_t)src << bits) | d;
        cSetF(F_CF, (v >> (n - 1)) & 1);
        v >>= n;
        r = (uint32_t)v & m;
    }
    cSetF(F_OF, ((r ^ d) & cTop(s)) != 0);
    cSzp(r, s);
    cSetE(s, r);
    cLeft -= 3 + (int32_t)n;
}

// 0F's (the 386's): op2, the byte after 0F.
static XTCPU_HOT void c0F(uint8_t op2)
{
    int os = cO32 ? 4 : 2;
    cLeft -= 3;
    if (op2 >= 0x80 && op2 <= 0x8F)                     // Jcc near
    {
        int32_t d = cO32 ? (int32_t)cFetch32() : (int16_t)cFetch16();
        if (cCond(op2 & 15))
        {
            cIp = (uint16_t)(cIp + d);
            cLeft -= 7;
        }
        return;
    }
    if (op2 >= 0x90 && op2 <= 0x9F)                     // SETcc
    {
        cModrm();
        cSetE(1, cCond(op2 & 15) ? 1 : 0);
        return;
    }
    switch (op2)
    {
    case 0x01:
        cModrm();
        switch (mReg)
        {
        case 0:
        case 1:                                         // SGDT SIDT
        {
            if (mMod == 3)
            {
                cBad();
                return;
            }
            const uint8_t *t = mReg ? cIdt : cGdt;
            for (int i = 0; i < 6; i++)
                cWr8(mSeg, (mOff + i) & cAm, (uint8_t)(i == 5 && !cO32 ? 0xFF : t[i]));
            break;
        }
        case 2:
        case 3:                                         // LGDT LIDT: kept, for SGDT SIDT.
        {
            if (mMod == 3)
            {
                cBad();
                return;
            }
            uint8_t *t = mReg == 3 ? cIdt : cGdt;
            for (int i = 0; i < 6; i++)
                t[i] = cRd8(mSeg, (mOff + i) & cAm);
            if (!cO32)
                t[5] = 0;
            break;
        }
        case 4:                                         // SMSW
            cSetE(mMod == 3 ? os : 2, cCr[0] & 0xFFFF);
            break;
        case 6:                                         // LMSW: PE stays 0.
            cCr[0] = (cCr[0] & ~0x0Eu) | (cGetE(2) & 0x0Eu);
            break;
        default:
            cBad();
            break;
        }
        return;
    case 0x06:                                          // CLTS
        cCr[0] &= ~8u;
        return;
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x26:
    {
        cModrm();                                       // Registers only, whatever mod says.
        uint32_t *t = (op2 & ~2) == 0x20 ? cCr : (op2 & ~2) == 0x21 ? cDr : cTr;
        int       n = (op2 & ~2) == 0x20 ? (mReg & 3) : mReg;
        if (op2 & 2)
        {
            t[n] = cRg[mRm].d;
            if (t == cCr && n == 0)
                cCr[0] = (cCr[0] & ~1u) | 0x10;         // No protected mode; ET: there would be a 387.
        }
        else
            cRg[mRm].d = t[n];
        return;
    }
    case 0xA0: cPushO(cS[S_FS]); return;
    case 0xA8: cPushO(cS[S_GS]); return;
    case 0xA1: cS[S_FS] = (uint16_t)cPopO(); return;
    case 0xA9: cS[S_GS] = (uint16_t)cPopO(); return;
    case 0xA3: cModrm(); cBitOp(0, cGetR(os, mReg), true, os); return;
    case 0xAB: cModrm(); cBitOp(1, cGetR(os, mReg), true, os); return;
    case 0xB3: cModrm(); cBitOp(2, cGetR(os, mReg), true, os); return;
    case 0xBB: cModrm(); cBitOp(3, cGetR(os, mReg), true, os); return;
    case 0xBA:
    {
        cModrm();
        uint8_t b = cFetch8();
        if (mReg < 4)
            cBad();
        else
            cBitOp(mReg - 4, b, false, os);
        return;
    }
    case 0xA4: cModrm(); cShiftD(true, cFetch8(), os); return;
    case 0xA5: cModrm(); cShiftD(true, CL, os); return;
    case 0xAC: cModrm(); cShiftD(false, cFetch8(), os); return;
    case 0xAD: cModrm(); cShiftD(false, CL, os); return;
    case 0xAF:                                          // IMUL r, rm
    {
        cModrm();
        int64_t r = (int64_t)cSx(cGetR(os, mReg), os) * cSx(cGetE(os), os);
        cSetR(os, mReg, (uint32_t)r);
        cSetF(F_CF | F_OF, r != cSx((uint32_t)r, os));
        cSzp((uint32_t)r, os);
        cLeft -= 20;
        return;
    }
    case 0xB2: case 0xB4: case 0xB5:                    // LSS LFS LGS
        cModrm();
        if (mMod == 3)
        {
            cBad();
            return;
        }
        cSetR(os, mReg, cRdS(os, mSeg, mOff));
        cS[op2 == 0xB2 ? S_SS : op2 == 0xB4 ? S_FS : S_GS] = cRd16(mSeg, (mOff + (uint32_t)os) & cAm);
        return;
    case 0xB6: cModrm(); cSetR(os, mReg, cGetE(1)); return;                       // MOVZX
    case 0xB7: cModrm(); cSetR(os, mReg, cGetE(2)); return;
    case 0xBE: cModrm(); cSetR(os, mReg, (uint32_t)(int32_t)(int8_t)cGetE(1)); return;      // MOVSX
    case 0xBF: cModrm(); cSetR(os, mReg, (uint32_t)(int32_t)(int16_t)cGetE(2)); return;
    case 0xBC:                                          // BSF
    case 0xBD:                                          // BSR
    {
        cModrm();
        uint32_t v = cGetE(os);
        if (v == 0)
        {
            cF |= F_ZF;
            return;
        }
        cF &= ~F_ZF;
        cSetR(os, mReg, op2 == 0xBC ? (uint32_t)__builtin_ctz(v) : (uint32_t)(31 - __builtin_clz(v)));
        cLeft -= 10;
        return;
    }
    default:
        cBad();
        return;
    }
}

// ---------------------------------------------------------------------------
// One instruction (with its prefixes).
// ---------------------------------------------------------------------------
static XTCPU_HOT void cStep(void)
{
    cIp0   = cIp;
    cSegOv = -1;
    cRep   = 0;
    cO32   = cA32 = false;
    cAm    = 0xFFFF;
    uint8_t op;
    for (;;)
    {
        op = cFetch8();
        if (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E)
            cSegOv = (op >> 3) & 3;
        else if (op == 0xF2 || op == 0xF3)
            cRep = op;
        else if (op >= 0x64 && op <= 0x67 && c386)
        {
            if (op == 0x66)
                cO32 = true;
            else if (op == 0x67)
            {
                cA32 = true;
                cAm  = 0xFFFFFFFF;
            }
            else
                cSegOv = op - 0x60;                     // FS GS
        }
        else if (op != 0xF0)
            break;
        cLeft -= 2;
    }
    int os = cO32 ? 4 : 2;

    if (op < 0x40 && (op & 7) < 6)                      // ADD OR ADC SBB AND SUB XOR CMP
    {
        int alu = op >> 3, form = (op >> 1) & 3;
        if (!(op & 1))
            cAluOp(alu, form, 1);
        else if (cO32)
            cAluOp(alu, form, 4);
        else
            cAluOp(alu, form, 2);
        return;
    }

    switch (op)
    {
    case 0x06: case 0x0E: case 0x16: case 0x1E:
        cPushO(cS[op >> 3]);
        cLeft -= 10;
        break;
    case 0x07: case 0x17: case 0x1F:
        cS[op >> 3] = (uint16_t)cPopO();
        if (op == 0x17)
            cNoInt = true;
        cLeft -= 8;
        break;
    case 0x0F:                                          // 0F FF nn: the BIOS's own; the 386's; else the 186 has none.
    {
        uint8_t op2 = cFetch8();
        if (op2 == 0xFF)
        {
            pcBiosCall(cFetch8());
            cLeft -= 20;
        }
        else if (c386)
            c0F(op2);
        else
            cBad();
        break;
    }
    case 0x27:                                          // DAA
    {
        uint8_t a = AL, cf = cF & F_CF;
        if ((a & 15) > 9 || (cF & F_AF))
        {
            AL += 6;
            cF |= F_AF;
        }
        else
            cF &= ~F_AF;
        if (a > 0x99 || cf)
        {
            AL += 0x60;
            cF |= F_CF;
        }
        else
            cF &= ~F_CF;
        cSzp8(AL);
        cLeft -= 4;
        break;
    }
    case 0x2F:                                          // DAS
    {
        uint8_t a = AL, cf = cF & F_CF;
        if ((a & 15) > 9 || (cF & F_AF))
        {
            AL -= 6;
            cF |= F_AF;
        }
        else
            cF &= ~F_AF;
        if (a > 0x99 || cf)
        {
            AL -= 0x60;
            cF |= F_CF;
        }
        else
            cF &= ~F_CF;
        cSzp8(AL);
        cLeft -= 4;
        break;
    }
    case 0x37:                                          // AAA
    case 0x3F:                                          // AAS
        if ((AL & 15) > 9 || (cF & F_AF))
        {
            if (op == 0x37)
            {
                AL += 6;
                AH += 1;
            }
            else
            {
                AL -= 6;
                AH -= 1;
            }
            cF |= F_AF | F_CF;
        }
        else
            cF &= ~(F_AF | F_CF);
        AL &= 15;
        cLeft -= 8;
        break;
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
        if (cO32)
            cRg[op & 7].d = cInc(cRg[op & 7].d, 1, 4);
        else
            cRg[op & 7].w = (uint16_t)cInc(cRg[op & 7].w, 1, 2);
        cLeft -= 2;
        break;
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        if (cO32)
            cRg[op & 7].d = cInc(cRg[op & 7].d, -1, 4);
        else
            cRg[op & 7].w = (uint16_t)cInc(cRg[op & 7].w, -1, 2);
        cLeft -= 2;
        break;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
        if (op == 0x54 && !c386)                        // The 8086 and the 186: the new SP.
            cPush16((uint16_t)(SP - 2));
        else
            cPushO(cGetR(os, op & 7));
        cLeft -= 11;
        break;
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
    {
        uint32_t v = cPopO();
        cSetR(os, op & 7, v);
        cLeft -= 8;
        break;
    }
    case 0x60:                                          // PUSHA, PUSHAD
    {
        uint32_t sp = cGetR(os, R_SP);
        for (int i = 0; i < 8; i++)
            cPushO(i == R_SP ? sp : cGetR(os, i));
        cLeft -= 36;
        break;
    }
    case 0x61:                                          // POPA, POPAD
        for (int i = 7; i >= 0; i--)
        {
            uint32_t v = cPopO();
            if (i != R_SP)
                cSetR(os, i, v);
        }
        cLeft -= 51;
        break;
    case 0x62:                                          // BOUND
    {
        cModrm();
        if (mMod == 3)
        {
            cBad();
            break;
        }
        int32_t v = cSx(cGetR(os, mReg), os), lo = cSx(cRdS(os, mSeg, mOff), os), hi = cSx(cRdS(os, mSeg, (mOff + (uint32_t)os) & cAm), os);
        cLeft -= 33;
        if (v < lo || v > hi)
        {
            cIp = cIp0;
            cInt(5);
        }
        break;
    }
    case 0x68:
        cPushO(cFetchS(os));
        cLeft -= 10;
        break;
    case 0x6A:
        cPushO((uint32_t)(int32_t)(int8_t)cFetch8());
        cLeft -= 10;
        break;
    case 0x69:
    case 0x6B:
    {
        cModrm();
        int32_t a = cSx(cGetE(os), os);
        int32_t b = op == 0x69 ? cSx(cFetchS(os), os) : (int8_t)cFetch8();
        int64_t r = (int64_t)a * b;
        cSetR(os, mReg, (uint32_t)r);
        cSetF(F_CF | F_OF, r != cSx((uint32_t)r, os));
        cSzp((uint32_t)r, os);
        cLeft -= 25;
        break;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F:
    case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        cString(op);
        cLeft -= 2;
        break;
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
    {
        int8_t d = (int8_t)cFetch8();
        if (cCond(op & 15))
        {
            cIp = (uint16_t)(cIp + d);
            cLeft -= 16;
        }
        else
            cLeft -= 4;
        break;
    }
    case 0x80: case 0x81: case 0x82: case 0x83:
    {
        cModrm();
        int      s = (op & 1) ? os : 1;
        uint32_t b = op == 0x81 ? cFetchS(os) : op == 0x83 ? (uint32_t)(int32_t)(int8_t)cFetch8() : cFetch8();
        uint32_t r = s == 1 ? cAlu(mReg, cGetE(1), b, 1) : s == 2 ? cAlu(mReg, cGetE(2), b, 2) : cAlu(mReg, cGetE(4), b, 4);
        if (mReg != 7)
            cSetE(s, r);
        cLeft -= mMod == 3 ? 4 : 17;
        break;
    }
    case 0x84:
        cModrm();
        cAlu(4, cGetE(1), *cReg8(mReg), 1);
        cLeft -= mMod == 3 ? 3 : 9;
        break;
    case 0x85:
        cModrm();
        cAlu(4, cGetE(os), cGetR(os, mReg), os);
        cLeft -= mMod == 3 ? 3 : 9;
        break;
    case 0x86:
    {
        cModrm();
        uint8_t t = cGetE8();
        cSetE8(*cReg8(mReg));
        *cReg8(mReg) = t;
        cLeft -= mMod == 3 ? 4 : 17;
        break;
    }
    case 0x87:
    {
        cModrm();
        uint32_t t = cGetE(os);
        cSetE(os, cGetR(os, mReg));
        cSetR(os, mReg, t);
        cLeft -= mMod == 3 ? 4 : 17;
        break;
    }
    case 0x88: cModrm(); cSetE8(*cReg8(mReg)); cLeft -= mMod == 3 ? 2 : 9; break;
    case 0x89:
        cModrm();
        if (cO32)
            cSetE(4, cRg[mReg].d);
        else
            cSetE(2, cRg[mReg].w);
        cLeft -= mMod == 3 ? 2 : 9;
        break;
    case 0x8A: cModrm(); *cReg8(mReg) = cGetE8(); cLeft -= mMod == 3 ? 2 : 8; break;
    case 0x8B:
        cModrm();
        if (cO32)
            cRg[mReg].d = cGetE(4);
        else
            cRg[mReg].w = cGetE16();
        cLeft -= mMod == 3 ? 2 : 8;
        break;
    case 0x8C:
        cModrm();
        if (c386 && mReg > 5)
        {
            cBad();
            break;
        }
        cSetE(mMod == 3 ? os : 2, cS[c386 ? mReg : (mReg & 3)]);
        cLeft -= mMod == 3 ? 2 : 9;
        break;
    case 0x8D:
        cModrm();
        if (mMod == 3)
            cBad();
        else
            cSetR(os, mReg, mOff);
        cLeft -= 2;
        break;
    case 0x8E:
    {
        cModrm();
        int sr = c386 ? mReg : (mReg & 3);
        if (c386 && (sr == S_CS || sr > 5))
        {
            cBad();
            break;
        }
        cS[sr] = cGetE16();
        if (sr == S_SS)
            cNoInt = true;
        cLeft -= mMod == 3 ? 2 : 8;
        break;
    }
    case 0x8F:
    {
        uint32_t v = cPopO();                           // Before the address: [SP] is the one after.
        cModrm();
        cSetE(os, v);
        cLeft -= 17;
        break;
    }
    case 0x90:
        cLeft -= 3;
        break;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
    {
        uint32_t t = cGetR(os, R_AX);
        cSetR(os, R_AX, cGetR(os, op & 7));
        cSetR(os, op & 7, t);
        cLeft -= 3;
        break;
    }
    case 0x98:
        if (cO32)
            EAX = (uint32_t)(int32_t)(int16_t)AX;
        else
            AX = (uint16_t)(int8_t)AL;
        cLeft -= 2;
        break;
    case 0x99:
        if (cO32)
            EDX = (EAX & 0x80000000u) ? 0xFFFFFFFFu : 0;
        else
            DX = (AX & 0x8000) ? 0xFFFF : 0;
        cLeft -= 5;
        break;
    case 0x9A:
    {
        uint32_t ip = cFetchS(os);
        uint16_t cs = cFetch16();
        cPushO(cS[S_CS]);
        cPushO(cIp);
        cIp = (uint16_t)ip;
        cS[S_CS] = cs;
        cLeft -= 28;
        break;
    }
    case 0x9B: cLeft -= 4; break;                       // WAIT
    case 0x9C: cPushO(cFlagsOut()); cLeft -= 10; break;                   // PUSHF(D): EFLAGS' top half 0.
    case 0x9D: cFlagsIn(cPopO()); cLeft -= 8; break;                      // POPF(D): AC, ID stay 0.
    case 0x9E: cF = (uint16_t)((cF & 0xFF00) | (AH & 0xD5) | 2); cLeft -= 4; break;
    case 0x9F: AH = (uint8_t)(cF | 2); cLeft -= 4; break;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3:
    {
        uint32_t off = cA32 ? cFetch32() : cFetch16();
        int      seg = cDefSeg(S_DS), s = (op & 1) ? os : 1;
        if (op & 2)
            cWrS(s, seg, off, cGetR(s, R_AX));
        else
            cSetR(s, R_AX, cRdS(s, seg, off));
        cLeft -= 10;
        break;
    }
    case 0xA8: cAlu(4, AL, cFetch8(), 1); cLeft -= 4; break;
    case 0xA9: cAlu(4, cGetR(os, R_AX), cFetchS(os), os); cLeft -= 4; break;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        *cReg8(op & 7) = cFetch8();
        cLeft -= 4;
        break;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        if (cO32)
            cRg[op & 7].d = cFetch32();
        else
            cRg[op & 7].w = cFetch16();
        cLeft -= 4;
        break;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3:
    {
        cModrm();
        int      s = (op & 1) ? os : 1;
        unsigned n = op <= 0xC1 ? cFetch8() : op <= 0xD1 ? 1 : CL;
        cSetE(s, cShift(mReg, cGetE(s), n, s));
        cLeft -= mMod == 3 ? 2 : 15;
        break;
    }
    case 0xC2:
    {
        uint16_t n = cFetch16();
        cIp = (uint16_t)cPopO();
        SP += n;
        cLeft -= 24;
        break;
    }
    case 0xC3: cIp = (uint16_t)cPopO(); cLeft -= 20; break;
    case 0xC4:
    case 0xC5:
        cModrm();
        if (mMod == 3)
        {
            cBad();
            break;
        }
        cSetR(os, mReg, cRdS(os, mSeg, mOff));
        cS[op == 0xC4 ? S_ES : S_DS] = cRd16(mSeg, (mOff + (uint32_t)os) & cAm);
        cLeft -= 24;
        break;
    case 0xC6: cModrm(); cSetE8(cFetch8()); cLeft -= 10; break;
    case 0xC7: cModrm(); cSetE(os, cFetchS(os)); cLeft -= 10; break;
    case 0xC8:                                          // ENTER
    {
        uint16_t size  = cFetch16();
        uint8_t  level = cFetch8() & 31;
        cPushO(cGetR(os, R_BP));
        uint16_t frame = SP;
        for (int i = 1; i < level; i++)
        {
            BP = (uint16_t)(BP - os);
            cPushO(cRdS(os, S_SS, BP));
        }
        if (level > 0)
            cPushO(frame);
        cSetR(os, R_BP, frame);
        SP -= size;
        cLeft -= 15 + 16 * level;
        break;
    }
    case 0xC9: SP = BP; cSetR(os, R_BP, cPopO()); cLeft -= 8; break;      // LEAVE
    case 0xCA:
    {
        uint16_t n = cFetch16();
        cIp = (uint16_t)cPopO();
        cS[S_CS] = (uint16_t)cPopO();
        SP += n;
        cLeft -= 33;
        break;
    }
    case 0xCB: cIp = (uint16_t)cPopO(); cS[S_CS] = (uint16_t)cPopO(); cLeft -= 34; break;
    case 0xCC: cInt(3); break;
    case 0xCD:
    {
        uint8_t n = cFetch8();
#ifdef XTCPU_INT_HOOK
        if (XTCPU_INT_HOOK(n))                          // The machine's, before the vector's.
            break;
#endif
        cInt(n);
        break;
    }
    case 0xCE:
        if (cF & F_OF)
            cInt(4);
        cLeft -= 4;
        break;
    case 0xCF:                                          // IRET, IRETD
        cIp = (uint16_t)cPopO();
        cS[S_CS] = (uint16_t)cPopO();
        cFlagsIn(cPopO());
        cLeft -= 44;
        break;
    case 0xD4:                                          // AAM
    {
        uint8_t n = cFetch8();
        if (n == 0)
        {
            cDivError();
            break;
        }
        AH = AL / n;
        AL = AL % n;
        cSzp8(AL);
        cLeft -= 83;
        break;
    }
    case 0xD5:                                          // AAD
    {
        uint8_t n = cFetch8();
        AL = (uint8_t)(AL + AH * n);
        AH = 0;
        cSzp8(AL);
        cLeft -= 60;
        break;
    }
    case 0xD6: AL = (cF & F_CF) ? 0xFF : 0; cLeft -= 3; break;     // SALC
    case 0xD7: AL = cRd8(cDefSeg(S_DS), ((cA32 ? EBX : BX) + AL) & cAm); cLeft -= 11; break;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        cModrm();                                       // No coprocessor.
        cLeft -= 2;
        break;
    case 0xE0: case 0xE1: case 0xE2:
    {
        int8_t   d = (int8_t)cFetch8();
        uint32_t c = cCountDec();
        bool     go = c != 0 && (op == 0xE2 || ((cF & F_ZF) != 0) == (op == 0xE1));
        if (go)
            cIp = (uint16_t)(cIp + d);
        cLeft -= go ? 17 : 5;
        break;
    }
    case 0xE3:
    {
        int8_t d = (int8_t)cFetch8();
        if (cCount() == 0)
            cIp = (uint16_t)(cIp + d);
        cLeft -= 6;
        break;
    }
    case 0xE4: AL = pcIn(cFetch8()); cLeft -= 10; break;
    case 0xE5: { uint8_t p = cFetch8(); cSetR(os, R_AX, cInS(os, p)); cLeft -= 14; break; }
    case 0xE6: pcOut(cFetch8(), AL); cLeft -= 10; break;
    case 0xE7: { uint8_t p = cFetch8(); cOutS(os, p, cGetR(os, R_AX)); cLeft -= 14; break; }
    case 0xE8:
    {
        uint32_t d = cFetchS(os);
        cPushO(cIp);
        cIp = (uint16_t)(cIp + d);
        cLeft -= 23;
        break;
    }
    case 0xE9: { uint32_t d = cFetchS(os); cIp = (uint16_t)(cIp + d); cLeft -= 15; break; }
    case 0xEA: { uint32_t ip = cFetchS(os); cS[S_CS] = cFetch16(); cIp = (uint16_t)ip; cLeft -= 15; break; }
    case 0xEB: { int8_t d = (int8_t)cFetch8(); cIp = (uint16_t)(cIp + d); cLeft -= 15; break; }
    case 0xEC: AL = pcIn(DX); cLeft -= 8; break;
    case 0xED: cSetR(os, R_AX, cInS(os, DX)); cLeft -= 12; break;
    case 0xEE: pcOut(DX, AL); cLeft -= 8; break;
    case 0xEF: cOutS(os, DX, cGetR(os, R_AX)); cLeft -= 12; break;
    case 0xF1:
        if (c386)                                       // ICEBP
            cInt(1);
        cLeft -= 2;
        break;
    case 0xF4: cHalted = true; cLeft -= 2; break;
    case 0xF5: cF ^= F_CF; cLeft -= 2; break;
    case 0xF6: cModrm(); cGroup3(1); break;
    case 0xF7: cModrm(); cGroup3(os); break;
    case 0xF8: cF &= ~F_CF; cLeft -= 2; break;
    case 0xF9: cF |= F_CF; cLeft -= 2; break;
    case 0xFA: cF &= ~F_IF; cLeft -= 2; break;
    case 0xFB: cF |= F_IF; cNoInt = true; cLeft -= 2; break;
    case 0xFC: cF &= ~F_DF; cLeft -= 2; break;
    case 0xFD: cF |= F_DF; cLeft -= 2; break;
    case 0xFE:
        cModrm();
        if (mReg > 1)
        {
            cBad();
            break;
        }
        cSetE8((uint8_t)cInc(cGetE8(), mReg ? -1 : 1, 1));
        cLeft -= mMod == 3 ? 3 : 15;
        break;
    case 0xFF:
        cModrm();
        switch (mReg)
        {
        case 0: cSetE(os, cInc(cGetE(os), 1, os)); cLeft -= mMod == 3 ? 2 : 15; break;
        case 1: cSetE(os, cInc(cGetE(os), -1, os)); cLeft -= mMod == 3 ? 2 : 15; break;
        case 2:
        {
            uint32_t t = cGetE(os);
            cPushO(cIp);
            cIp = (uint16_t)t;
            cLeft -= 21;
            break;
        }
        case 3:
        case 5:
        {
            if (mMod == 3)
            {
                cBad();
                break;
            }
            uint32_t ip = cRdS(os, mSeg, mOff);
            uint16_t cs = cRd16(mSeg, (mOff + (uint32_t)os) & cAm);
            if (mReg == 3)
            {
                cPushO(cS[S_CS]);
                cPushO(cIp);
            }
            cIp = (uint16_t)ip;
            cS[S_CS] = cs;
            cLeft -= mReg == 3 ? 37 : 24;
            break;
        }
        case 4: cIp = (uint16_t)cGetE(os); cLeft -= 11; break;
        case 6:
        {
            uint32_t v = cGetE(os);
            if (!c386 && mMod == 3 && mRm == R_SP)
                v = (uint16_t)(v - 2);
            cPushO(v);
            cLeft -= 16;
            break;
        }
        default:
            cBad();
            break;
        }
        break;
    default:                                            // 63 (ARPL: not in real mode), 64-67 on the 186, and the like.
        cBad();
        break;
    }
}

static void cReset(void)
{
    memset(cRg, 0, sizeof(cRg));
    memset(cS, 0, sizeof(cS));
    memset(cCr, 0, sizeof(cCr));
    cS[S_CS] = 0xFFFF;
    cIp      = 0;
    cF       = c386 ? 0x0002 : 0xF002;
    cHalted  = cNoInt = false;
    for (int i = 0; i < 256; i++)
    {
        int b = 0;
        for (int k = 0; k < 8; k++)
            b += (i >> k) & 1;
        cParity[i] = (b & 1) ? 0 : F_PF;
    }
}

// Runs until the slice's cycles are spent. An interrupt is taken between instructions.
static XTCPU_HOT void cRun(int32_t cycles)
{
    cLeft += cycles;
    while (cLeft > 0)
    {
        if (!cNoInt && (cF & F_IF))
        {
            int n = pcIrq();
            if (n >= 0)
                cInt((uint8_t)n);
        }
        cNoInt = false;
        if (cHalted)
        {
            cLeft = 0;
            break;
        }
        bool trap = (cF & F_TF) != 0;
#ifdef XTCPU_TRACE
        XTCPU_TRACE();
#endif
        cStep();
#ifdef XTCPU_AFTER
        XTCPU_AFTER();
#endif
        if (trap && !cNoInt)
            cInt(1);
    }
}

#endif  // NABUXT386_INL
