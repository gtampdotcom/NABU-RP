/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuXtCpu.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - the PC emulator's CPU: an 80186 in real mode (the 8086's instructions and the
//                  186's: PUSH immediate, PUSHA/POPA, IMUL immediate, shifts by an immediate, ENTER/LEAVE,
//                  BOUND, INS/OUTS). Included by NabuXt.c, which gives it:
//                    pcRead8/pcWrite8 (a 20-bit address), pcIn/pcOut (a port), pcBiosCall (0F FF nn, the BIOS's
//                    own), pcIrq (an interrupt that is waiting, -1 if none).
//
//                  As the 186: the shift count is taken modulo 32, PUSH SP pushes the new SP, the flags' top four
//                  bits read as ones, 0F and the opcodes it does not have are interrupt 6. No coprocessor: its
//                  instructions do nothing (FNINIT/FNSTSW leave memory as it was, as when there is none).
//                  Cycles are about an 8088's, for the timer: the program's sense of time.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUXTCPU_INL
#define NABUXTCPU_INL

#ifndef XTCPU_HOT
#define XTCPU_HOT                                       // In RAM on the RP2350: NabuXt.c says where.
#endif

enum { F_CF = 0x001, F_PF = 0x004, F_AF = 0x010, F_ZF = 0x040, F_SF = 0x080, F_TF = 0x100, F_IF = 0x200, F_DF = 0x400, F_OF = 0x800 };
enum { R_AX, R_CX, R_DX, R_BX, R_SP, R_BP, R_SI, R_DI };
enum { S_ES, S_CS, S_SS, S_DS };

static uint16_t cR[8];                                  // AX CX DX BX SP BP SI DI
static uint16_t cS[4];                                  // ES CS SS DS
static uint16_t cIp, cF;
static uint16_t cIp0;                                   // Where the instruction began, its prefixes too.
static int      cSegOv;                                 // A segment named by a prefix, -1 if none.
static uint8_t  cRep;                                   // 0, 0xF2 (REPNZ), 0xF3 (REP, REPZ).
static bool     cHalted, cNoInt;                        // HLT; MOV SS, POP SS, STI: no interrupt before the next.
static int32_t  cLeft;                                  // Cycles of this slice that are left.
static uint32_t cTotal;                                 // Cycles in all, of slices done.
static uint8_t  cParity[256];

static uint8_t  mMod, mReg, mRm;                        // The ModRM byte.
static uint16_t mOff;                                   // A memory operand: its offset and segment.
static int      mSeg;

#define AL  (((uint8_t *)cR)[0])
#define AH  (((uint8_t *)cR)[1])
#define CL  (((uint8_t *)cR)[2])
#define AX  cR[R_AX]
#define CX  cR[R_CX]
#define DX  cR[R_DX]
#define BX  cR[R_BX]
#define SP  cR[R_SP]
#define BP  cR[R_BP]
#define SI  cR[R_SI]
#define DI  cR[R_DI]

static inline uint8_t *cReg8(int i)                     // AL CL DL BL AH CH DH BH: little-endian, on both.
{
    return &((uint8_t *)cR)[((i & 3) << 1) | (i >> 2)];
}

static inline uint32_t cLin(int seg, uint16_t off)
{
    return (((uint32_t)cS[seg] << 4) + off) & 0xFFFFF;
}

static inline uint8_t cRd8(int seg, uint16_t off)
{
    return pcRead8(cLin(seg, off));
}

static inline uint16_t cRd16(int seg, uint16_t off)
{
    return (uint16_t)(pcRead8(cLin(seg, off)) | (pcRead8(cLin(seg, (uint16_t)(off + 1))) << 8));
}

static inline void cWr8(int seg, uint16_t off, uint8_t v)
{
    pcWrite8(cLin(seg, off), v);
}

static inline void cWr16(int seg, uint16_t off, uint16_t v)
{
    pcWrite8(cLin(seg, off), (uint8_t)v);
    pcWrite8(cLin(seg, (uint16_t)(off + 1)), (uint8_t)(v >> 8));
}

static inline uint8_t cFetch8(void)
{
    uint8_t v = pcRead8(cLin(S_CS, cIp));
    cIp++;
    return v;
}

static inline uint16_t cFetch16(void)
{
    uint16_t v = cRd16(S_CS, cIp);
    cIp += 2;
    return v;
}

static inline void cPush(uint16_t v)
{
    SP -= 2;
    cWr16(S_SS, SP, v);
}

static inline uint16_t cPop(void)
{
    uint16_t v = cRd16(S_SS, SP);
    SP += 2;
    return v;
}

static inline int cDefSeg(int seg)
{
    return cSegOv >= 0 ? cSegOv : seg;
}

// ---------------------------------------------------------------------------
// ModRM
// ---------------------------------------------------------------------------
static XTCPU_HOT void cModrm(void)
{
    uint8_t m = cFetch8();
    mMod = m >> 6;
    mReg = (m >> 3) & 7;
    mRm  = m & 7;
    if (mMod == 3)
        return;
    uint16_t ea;
    int      seg = S_DS;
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
    {
        ea = (uint16_t)(ea + (int8_t)cFetch8());
        cLeft -= 4;
    }
    else if (mMod == 2)
    {
        ea = (uint16_t)(ea + cFetch16());
        cLeft -= 4;
    }
    mOff = ea;
    mSeg = cDefSeg(seg);
}

static inline uint8_t cGetE8(void)
{
    return mMod == 3 ? *cReg8(mRm) : cRd8(mSeg, mOff);
}

static inline uint16_t cGetE16(void)
{
    return mMod == 3 ? cR[mRm] : cRd16(mSeg, mOff);
}

static inline void cSetE8(uint8_t v)
{
    if (mMod == 3)
        *cReg8(mRm) = v;
    else
        cWr8(mSeg, mOff, v);
}

static inline void cSetE16(uint16_t v)
{
    if (mMod == 3)
        cR[mRm] = v;
    else
        cWr16(mSeg, mOff, v);
}

// ---------------------------------------------------------------------------
// Flags
// ---------------------------------------------------------------------------
static inline void cSzp8(uint8_t r)
{
    cF = (uint16_t)((cF & ~(F_ZF | F_SF | F_PF)) | (r ? 0 : F_ZF) | (r & 0x80 ? F_SF : 0) | cParity[r]);
}

static inline void cSzp16(uint16_t r)
{
    cF = (uint16_t)((cF & ~(F_ZF | F_SF | F_PF)) | (r ? 0 : F_ZF) | (r & 0x8000 ? F_SF : 0) | cParity[r & 0xFF]);
}

static inline void cSetF(uint16_t f, bool on)
{
    cF = on ? (cF | f) : (cF & ~f);
}

// op: 0 ADD 1 OR 2 ADC 3 SBB 4 AND 5 SUB 6 XOR 7 CMP. The result (CMP: a).
static XTCPU_HOT uint8_t cAlu8(int op, uint8_t a, uint8_t b)
{
    unsigned r, c = 0;
    switch (op)
    {
    case 2: c = cF & F_CF; // fall through
    case 0:
        r = a + b + c;
        cF = (uint16_t)((cF & ~(F_CF | F_OF | F_AF)) | (r >> 8 ? F_CF : 0) | (((a ^ r) & (b ^ r) & 0x80) ? F_OF : 0) | ((a ^ b ^ r) & 0x10));
        cSzp8((uint8_t)r);
        return (uint8_t)r;
    case 3: c = cF & F_CF; // fall through
    case 5:
    case 7:
        r = (unsigned)a - b - c;
        cF = (uint16_t)((cF & ~(F_CF | F_OF | F_AF)) | (r >> 8 ? F_CF : 0) | (((a ^ b) & (a ^ r) & 0x80) ? F_OF : 0) | ((a ^ b ^ r) & 0x10));
        cSzp8((uint8_t)r);
        return op == 7 ? a : (uint8_t)r;
    case 1: r = a | b; break;
    case 4: r = a & b; break;
    default: r = a ^ b; break;
    }
    cF &= ~(F_CF | F_OF | F_AF);
    cSzp8((uint8_t)r);
    return (uint8_t)r;
}

static XTCPU_HOT uint16_t cAlu16(int op, uint16_t a, uint16_t b)
{
    uint32_t r, c = 0;
    switch (op)
    {
    case 2: c = cF & F_CF; // fall through
    case 0:
        r = (uint32_t)a + b + c;
        cF = (uint16_t)((cF & ~(F_CF | F_OF | F_AF)) | (r >> 16 ? F_CF : 0) | (((a ^ r) & (b ^ r) & 0x8000) ? F_OF : 0) | ((a ^ b ^ r) & 0x10));
        cSzp16((uint16_t)r);
        return (uint16_t)r;
    case 3: c = cF & F_CF; // fall through
    case 5:
    case 7:
        r = (uint32_t)a - b - c;
        cF = (uint16_t)((cF & ~(F_CF | F_OF | F_AF)) | (r >> 16 ? F_CF : 0) | (((a ^ b) & (a ^ r) & 0x8000) ? F_OF : 0) | ((a ^ b ^ r) & 0x10));
        cSzp16((uint16_t)r);
        return op == 7 ? a : (uint16_t)r;
    case 1: r = a | b; break;
    case 4: r = a & b; break;
    default: r = a ^ b; break;
    }
    cF &= ~(F_CF | F_OF | F_AF);
    cSzp16((uint16_t)r);
    return (uint16_t)r;
}

static XTCPU_HOT uint8_t cInc8(uint8_t a, int d)                  // INC (d 1), DEC (d -1): the carry stays.
{
    uint8_t r = (uint8_t)(a + d);
    cF = (uint16_t)((cF & ~(F_OF | F_AF)) | ((d > 0 ? r == 0x80 : r == 0x7F) ? F_OF : 0) | ((a ^ r) & 0x10));
    cSzp8(r);
    return r;
}

static XTCPU_HOT uint16_t cInc16(uint16_t a, int d)
{
    uint16_t r = (uint16_t)(a + d);
    cF = (uint16_t)((cF & ~(F_OF | F_AF)) | ((d > 0 ? r == 0x8000 : r == 0x7FFF) ? F_OF : 0) | ((a ^ r) & 0x10));
    cSzp16(r);
    return r;
}

// Shifts and rotates: op as ModRM's reg (0 ROL 1 ROR 2 RCL 3 RCR 4 SHL 5 SHR 6 SHL 7 SAR). w: 16 bits.
static XTCPU_HOT uint16_t cShift(int op, uint16_t v, unsigned n, bool w)
{
    unsigned bits = w ? 16 : 8, top = w ? 0x8000u : 0x80u, mask = w ? 0xFFFFu : 0xFFu;
    uint32_t a = v & mask;
    n &= 31;
    if (n == 0)
        return (uint16_t)a;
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
        return (uint16_t)a;
    case 1:
        for (unsigned i = 0; i < n; i++)
        {
            cf = a & 1;
            a  = (a >> 1) | (cf ? top : 0);
        }
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a ^ (a << 1)) & top) != 0);
        return (uint16_t)a;
    case 2:
        for (unsigned i = 0; i < n; i++)
        {
            unsigned out = (a & top) ? 1 : 0;
            a  = ((a << 1) | cf) & mask;
            cf = out;
        }
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a & top) ? 1 : 0) ^ cf);
        return (uint16_t)a;
    case 3:
        for (unsigned i = 0; i < n; i++)
        {
            unsigned out = a & 1;
            a  = (a >> 1) | (cf ? top : 0);
            cf = out;
        }
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a ^ (a << 1)) & top) != 0);
        return (uint16_t)a;
    case 4:
    case 6:
        cf = n <= bits ? ((a >> (bits - n)) & 1) : 0;
        a  = n < 32 ? (a << n) & mask : 0;
        cSetF(F_CF, cf);
        cSetF(F_OF, ((a & top) ? 1 : 0) ^ cf);
        break;
    case 5:
        cf = n <= bits ? ((a >> (n - 1)) & 1) : 0;
        cSetF(F_OF, (v & top) != 0 && n == 1);
        a  = n < bits ? a >> n : 0;
        cSetF(F_CF, cf);
        break;
    default:
    {
        int32_t s = w ? (int16_t)a : (int8_t)a;
        unsigned k = n < bits ? n : bits;
        cf = (unsigned)(s >> (k - 1)) & 1;
        a  = (uint32_t)(s >> k) & mask;
        cSetF(F_CF, cf);
        cF &= ~F_OF;
        break;
    }
    }
    cF &= ~F_AF;
    if (w)
        cSzp16((uint16_t)a);
    else
        cSzp8((uint8_t)a);
    return (uint16_t)a;
}

// ---------------------------------------------------------------------------
// Interrupts
// ---------------------------------------------------------------------------
static XTCPU_HOT void cInt(uint8_t n)
{
    cPush((uint16_t)(cF | 0xF002));
    cPush(cS[S_CS]);
    cPush(cIp);
    cF &= ~(F_IF | F_TF);
    cIp       = pcRead8(n * 4u) | (uint16_t)(pcRead8(n * 4u + 1) << 8);
    cS[S_CS]  = pcRead8(n * 4u + 2) | (uint16_t)(pcRead8(n * 4u + 3) << 8);
    cHalted   = false;
    cLeft    -= 51;
}

static void cBad(void)                                  // An opcode the 186 does not have: INT 6, at it.
{
    cIp = cIp0;
    cInt(6);
}

static void cDivError(void)                             // As the 8086 and the 186: after the instruction.
{
    cInt(0);
}

// ---------------------------------------------------------------------------
// Strings: REP repeats up to so many at a time, then the instruction again, so that interrupts come.
// ---------------------------------------------------------------------------
#define C_REP_SLICE     64

static XTCPU_HOT void cString(uint8_t op)
{
    int      src = cDefSeg(S_DS);
    int      d   = (cF & F_DF) ? -1 : 1;
    bool     w   = op & 1;
    int      n   = cRep ? C_REP_SLICE : 1;
    if (cRep && CX == 0)
        return;
    while (n-- > 0)
    {
        switch (op)
        {
        case 0xA4: cWr8(S_ES, DI, cRd8(src, SI)); SI += d; DI += d; cLeft -= 17; break;
        case 0xA5: cWr16(S_ES, DI, cRd16(src, SI)); SI += 2 * d; DI += 2 * d; cLeft -= 17; break;
        case 0xA6: cAlu8(7, cRd8(src, SI), cRd8(S_ES, DI)); SI += d; DI += d; cLeft -= 22; break;
        case 0xA7: cAlu16(7, cRd16(src, SI), cRd16(S_ES, DI)); SI += 2 * d; DI += 2 * d; cLeft -= 22; break;
        case 0xAA: cWr8(S_ES, DI, AL); DI += d; cLeft -= 10; break;
        case 0xAB: cWr16(S_ES, DI, AX); DI += 2 * d; cLeft -= 10; break;
        case 0xAC: AL = cRd8(src, SI); SI += d; cLeft -= 13; break;
        case 0xAD: AX = cRd16(src, SI); SI += 2 * d; cLeft -= 13; break;
        case 0xAE: cAlu8(7, AL, cRd8(S_ES, DI)); DI += d; cLeft -= 15; break;
        case 0xAF: cAlu16(7, AX, cRd16(S_ES, DI)); DI += 2 * d; cLeft -= 15; break;
        case 0x6C: cWr8(S_ES, DI, pcIn(DX)); DI += d; cLeft -= 14; break;
        case 0x6D: cWr16(S_ES, DI, (uint16_t)(pcIn(DX) | (pcIn((uint16_t)(DX + 1)) << 8))); DI += 2 * d; cLeft -= 14; break;
        case 0x6E: pcOut(DX, cRd8(src, SI)); SI += d; cLeft -= 14; break;
        default:
        {
            uint16_t v = cRd16(src, SI);
            pcOut(DX, (uint8_t)v);
            pcOut((uint16_t)(DX + 1), (uint8_t)(v >> 8));
            SI += 2 * d;
            cLeft -= 14;
            break;
        }
        }
        if (!cRep)
            return;
        if (--CX == 0)
            return;
        if ((op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF) && ((cF & F_ZF) != 0) != (cRep == 0xF3))
            return;
    }
    cIp = cIp0;                                         // More: again, after any interrupt.
}

// ---------------------------------------------------------------------------
// Groups
// ---------------------------------------------------------------------------
static XTCPU_HOT void cGroup3(bool w)                             // F6, F7
{
    if (!w)
    {
        uint8_t a = cGetE8();
        switch (mReg)
        {
        case 0:
        case 1: cAlu8(4, a, cFetch8()); cLeft -= 5; break;
        case 2: cSetE8((uint8_t)~a); cLeft -= 3; break;
        case 3: cSetE8(cAlu8(5, 0, a)); cLeft -= 3; break;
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
            uint16_t q = AX / a, r = AX % a;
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
            if (q > 127 || q < -128)                    // -128: the 186 takes it, the 8086 did not.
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
    uint16_t a = cGetE16();
    switch (mReg)
    {
    case 0:
    case 1: cAlu16(4, a, cFetch16()); cLeft -= 5; break;
    case 2: cSetE16((uint16_t)~a); cLeft -= 3; break;
    case 3: cSetE16(cAlu16(5, 0, a)); cLeft -= 3; break;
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
}

static XTCPU_HOT bool cCond(int c)                                // Jcc's condition, 0-15.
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

// ---------------------------------------------------------------------------
// One instruction (with its prefixes).
// ---------------------------------------------------------------------------
static XTCPU_HOT void cStep(void)
{
    cIp0   = cIp;
    cSegOv = -1;
    cRep   = 0;
    uint8_t op;
    for (;;)
    {
        op = cFetch8();
        if (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E)
            cSegOv = (op >> 3) & 3;
        else if (op == 0xF2 || op == 0xF3)
            cRep = op;
        else if (op != 0xF0)
            break;
        cLeft -= 2;
    }

    if (op < 0x40 && (op & 7) < 6)                      // ADD OR ADC SBB AND SUB XOR CMP
    {
        int alu = op >> 3;
        switch (op & 7)
        {
        case 0:
            cModrm();
            {
                uint8_t r = cAlu8(alu, cGetE8(), *cReg8(mReg));
                if (alu != 7)
                    cSetE8(r);
            }
            cLeft -= mMod == 3 ? 3 : 16;
            break;
        case 1:
            cModrm();
            {
                uint16_t r = cAlu16(alu, cGetE16(), cR[mReg]);
                if (alu != 7)
                    cSetE16(r);
            }
            cLeft -= mMod == 3 ? 3 : 16;
            break;
        case 2:
            cModrm();
            {
                uint8_t r = cAlu8(alu, *cReg8(mReg), cGetE8());
                if (alu != 7)
                    *cReg8(mReg) = r;
            }
            cLeft -= mMod == 3 ? 3 : 9;
            break;
        case 3:
            cModrm();
            {
                uint16_t r = cAlu16(alu, cR[mReg], cGetE16());
                if (alu != 7)
                    cR[mReg] = r;
            }
            cLeft -= mMod == 3 ? 3 : 9;
            break;
        case 4:
        {
            uint8_t r = cAlu8(alu, AL, cFetch8());
            if (alu != 7)
                AL = r;
            cLeft -= 4;
            break;
        }
        default:
        {
            uint16_t r = cAlu16(alu, AX, cFetch16());
            if (alu != 7)
                AX = r;
            cLeft -= 4;
            break;
        }
        }
        return;
    }

    switch (op)
    {
    case 0x06: case 0x0E: case 0x16: case 0x1E:
        cPush(cS[op >> 3]);
        cLeft -= 10;
        break;
    case 0x07: case 0x17: case 0x1F:
        cS[op >> 3] = cPop();
        if (op == 0x17)
            cNoInt = true;
        cLeft -= 8;
        break;
    case 0x0F:                                          // 0F FF nn: the BIOS's own; else the 186 does not have it.
        if (pcRead8(cLin(S_CS, cIp)) == 0xFF)
        {
            cIp++;
            pcBiosCall(cFetch8());
            cLeft -= 20;
        }
        else
        {
            cBad();
        }
        break;
    case 0x27:                                          // DAA
    {
        uint8_t a = AL, cf = cF & F_CF;
        if ((a & 15) > 9 || (cF & F_AF))
        {
            AL += 6;
            cF |= F_AF;
        }
        else
        {
            cF &= ~F_AF;
        }
        if (a > 0x99 || cf)
        {
            AL += 0x60;
            cF |= F_CF;
        }
        else
        {
            cF &= ~F_CF;
        }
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
        {
            cF &= ~F_AF;
        }
        if (a > 0x99 || cf)
        {
            AL -= 0x60;
            cF |= F_CF;
        }
        else
        {
            cF &= ~F_CF;
        }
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
        {
            cF &= ~(F_AF | F_CF);
        }
        AL &= 15;
        cLeft -= 8;
        break;
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
        cR[op & 7] = cInc16(cR[op & 7], 1);
        cLeft -= 2;
        break;
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        cR[op & 7] = cInc16(cR[op & 7], -1);
        cLeft -= 2;
        break;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
        if (op == 0x54)                                 // The 8086 and the 186: the new SP.
            cPush((uint16_t)(SP - 2));
        else
            cPush(cR[op & 7]);
        cLeft -= 11;
        break;
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        cR[op & 7] = cPop();
        cLeft -= 8;
        break;
    case 0x60:                                          // PUSHA
    {
        uint16_t sp = SP;
        cPush(AX); cPush(CX); cPush(DX); cPush(BX); cPush(sp); cPush(BP); cPush(SI); cPush(DI);
        cLeft -= 36;
        break;
    }
    case 0x61:                                          // POPA
        DI = cPop(); SI = cPop(); BP = cPop(); (void)cPop(); BX = cPop(); DX = cPop(); CX = cPop(); AX = cPop();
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
        int16_t v = (int16_t)cR[mReg], lo = (int16_t)cRd16(mSeg, mOff), hi = (int16_t)cRd16(mSeg, (uint16_t)(mOff + 2));
        cLeft -= 33;
        if (v < lo || v > hi)
        {
            cIp = cIp0;
            cInt(5);
        }
        break;
    }
    case 0x68:
        cPush(cFetch16());
        cLeft -= 10;
        break;
    case 0x6A:
        cPush((uint16_t)(int8_t)cFetch8());
        cLeft -= 10;
        break;
    case 0x69:
    case 0x6B:
    {
        cModrm();
        int16_t a = (int16_t)cGetE16();
        int16_t b = op == 0x69 ? (int16_t)cFetch16() : (int8_t)cFetch8();
        int32_t r = (int32_t)a * b;
        cR[mReg] = (uint16_t)r;
        cSetF(F_CF | F_OF, r != (int16_t)r);
        cSzp16((uint16_t)r);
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
        {
            cLeft -= 4;
        }
        break;
    }
    case 0x80: case 0x81: case 0x82: case 0x83:
    {
        cModrm();
        if (op & 1)
        {
            uint16_t b = op == 0x81 ? cFetch16() : (uint16_t)(int8_t)cFetch8();
            uint16_t r = cAlu16(mReg, cGetE16(), b);
            if (mReg != 7)
                cSetE16(r);
        }
        else
        {
            uint8_t r = cAlu8(mReg, cGetE8(), cFetch8());
            if (mReg != 7)
                cSetE8(r);
        }
        cLeft -= mMod == 3 ? 4 : 17;
        break;
    }
    case 0x84:
        cModrm();
        cAlu8(4, cGetE8(), *cReg8(mReg));
        cLeft -= mMod == 3 ? 3 : 9;
        break;
    case 0x85:
        cModrm();
        cAlu16(4, cGetE16(), cR[mReg]);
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
        uint16_t t = cGetE16();
        cSetE16(cR[mReg]);
        cR[mReg] = t;
        cLeft -= mMod == 3 ? 4 : 17;
        break;
    }
    case 0x88: cModrm(); cSetE8(*cReg8(mReg)); cLeft -= mMod == 3 ? 2 : 9; break;
    case 0x89: cModrm(); cSetE16(cR[mReg]); cLeft -= mMod == 3 ? 2 : 9; break;
    case 0x8A: cModrm(); *cReg8(mReg) = cGetE8(); cLeft -= mMod == 3 ? 2 : 8; break;
    case 0x8B: cModrm(); cR[mReg] = cGetE16(); cLeft -= mMod == 3 ? 2 : 8; break;
    case 0x8C: cModrm(); cSetE16(cS[mReg & 3]); cLeft -= mMod == 3 ? 2 : 9; break;
    case 0x8D:
        cModrm();
        if (mMod == 3)
            cBad();
        else
            cR[mReg] = mOff;
        cLeft -= 2;
        break;
    case 0x8E:
        cModrm();
        cS[mReg & 3] = cGetE16();
        if ((mReg & 3) == S_SS)
            cNoInt = true;
        cLeft -= mMod == 3 ? 2 : 8;
        break;
    case 0x8F:
    {
        uint16_t v = cPop();                            // Before the address: [SP] is the one after.
        cModrm();
        cSetE16(v);
        cLeft -= 17;
        break;
    }
    case 0x90:
        cLeft -= 3;
        break;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
    {
        uint16_t t = AX;
        AX = cR[op & 7];
        cR[op & 7] = t;
        cLeft -= 3;
        break;
    }
    case 0x98: AX = (uint16_t)(int8_t)AL; cLeft -= 2; break;
    case 0x99: DX = (AX & 0x8000) ? 0xFFFF : 0; cLeft -= 5; break;
    case 0x9A:
    {
        uint16_t ip = cFetch16(), cs = cFetch16();
        cPush(cS[S_CS]);
        cPush(cIp);
        cIp = ip;
        cS[S_CS] = cs;
        cLeft -= 28;
        break;
    }
    case 0x9B: cLeft -= 4; break;                       // WAIT
    case 0x9C: cPush((uint16_t)(cF | 0xF002)); cLeft -= 10; break;
    case 0x9D: cF = (uint16_t)((cPop() & 0x0FD5) | 0xF002); cLeft -= 8; break;
    case 0x9E: cF = (uint16_t)((cF & 0xFF00) | (AH & 0xD5) | 2); cLeft -= 4; break;
    case 0x9F: AH = (uint8_t)(cF | 2); cLeft -= 4; break;
    case 0xA0: AL = cRd8(cDefSeg(S_DS), cFetch16()); cLeft -= 10; break;
    case 0xA1: AX = cRd16(cDefSeg(S_DS), cFetch16()); cLeft -= 10; break;
    case 0xA2: cWr8(cDefSeg(S_DS), cFetch16(), AL); cLeft -= 10; break;
    case 0xA3: cWr16(cDefSeg(S_DS), cFetch16(), AX); cLeft -= 10; break;
    case 0xA8: cAlu8(4, AL, cFetch8()); cLeft -= 4; break;
    case 0xA9: cAlu16(4, AX, cFetch16()); cLeft -= 4; break;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        *cReg8(op & 7) = cFetch8();
        cLeft -= 4;
        break;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        cR[op & 7] = cFetch16();
        cLeft -= 4;
        break;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3:
    {
        cModrm();
        bool     w = op & 1;
        unsigned n = op <= 0xC1 ? cFetch8() : op <= 0xD1 ? 1 : CL;
        if (w)
            cSetE16(cShift(mReg, cGetE16(), n, true));
        else
            cSetE8((uint8_t)cShift(mReg, cGetE8(), n, false));
        cLeft -= mMod == 3 ? 2 : 15;
        break;
    }
    case 0xC2:
    {
        uint16_t n = cFetch16();
        cIp = cPop();
        SP += n;
        cLeft -= 24;
        break;
    }
    case 0xC3: cIp = cPop(); cLeft -= 20; break;
    case 0xC4:
    case 0xC5:
        cModrm();
        if (mMod == 3)
        {
            cBad();
            break;
        }
        cR[mReg] = cRd16(mSeg, mOff);
        cS[op == 0xC4 ? S_ES : S_DS] = cRd16(mSeg, (uint16_t)(mOff + 2));
        cLeft -= 24;
        break;
    case 0xC6: cModrm(); cSetE8(cFetch8()); cLeft -= 10; break;
    case 0xC7: cModrm(); cSetE16(cFetch16()); cLeft -= 10; break;
    case 0xC8:                                          // ENTER
    {
        uint16_t size = cFetch16();
        uint8_t  level = cFetch8() & 31;
        cPush(BP);
        uint16_t frame = SP;
        for (int i = 1; i < level; i++)
        {
            BP -= 2;
            cPush(cRd16(S_SS, BP));
        }
        if (level > 0)
            cPush(frame);
        BP = frame;
        SP -= size;
        cLeft -= 15 + 16 * level;
        break;
    }
    case 0xC9: SP = BP; BP = cPop(); cLeft -= 8; break;   // LEAVE
    case 0xCA:
    {
        uint16_t n = cFetch16();
        cIp = cPop();
        cS[S_CS] = cPop();
        SP += n;
        cLeft -= 33;
        break;
    }
    case 0xCB: cIp = cPop(); cS[S_CS] = cPop(); cLeft -= 34; break;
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
    case 0xCF:
        cIp = cPop();
        cS[S_CS] = cPop();
        cF = (uint16_t)((cPop() & 0x0FD5) | 0xF002);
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
    case 0xD7: AL = cRd8(cDefSeg(S_DS), (uint16_t)(BX + AL)); cLeft -= 11; break;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        cModrm();                                       // No coprocessor.
        cLeft -= 2;
        break;
    case 0xE0: case 0xE1: case 0xE2:
    {
        int8_t d = (int8_t)cFetch8();
        CX--;
        bool go = CX != 0 && (op == 0xE2 || ((cF & F_ZF) != 0) == (op == 0xE1));
        if (go)
            cIp = (uint16_t)(cIp + d);
        cLeft -= go ? 17 : 5;
        break;
    }
    case 0xE3:
    {
        int8_t d = (int8_t)cFetch8();
        if (CX == 0)
            cIp = (uint16_t)(cIp + d);
        cLeft -= 6;
        break;
    }
    case 0xE4: AL = pcIn(cFetch8()); cLeft -= 10; break;
    case 0xE5: { uint8_t p = cFetch8(); AL = pcIn(p); AH = pcIn((uint16_t)(p + 1)); cLeft -= 14; break; }
    case 0xE6: pcOut(cFetch8(), AL); cLeft -= 10; break;
    case 0xE7: { uint8_t p = cFetch8(); pcOut(p, AL); pcOut((uint16_t)(p + 1), AH); cLeft -= 14; break; }
    case 0xE8:
    {
        uint16_t d = cFetch16();
        cPush(cIp);
        cIp = (uint16_t)(cIp + d);
        cLeft -= 23;
        break;
    }
    case 0xE9: { uint16_t d = cFetch16(); cIp = (uint16_t)(cIp + d); cLeft -= 15; break; }
    case 0xEA: { uint16_t ip = cFetch16(); cS[S_CS] = cFetch16(); cIp = ip; cLeft -= 15; break; }
    case 0xEB: { int8_t d = (int8_t)cFetch8(); cIp = (uint16_t)(cIp + d); cLeft -= 15; break; }
    case 0xEC: AL = pcIn(DX); cLeft -= 8; break;
    case 0xED: AL = pcIn(DX); AH = pcIn((uint16_t)(DX + 1)); cLeft -= 12; break;
    case 0xEE: pcOut(DX, AL); cLeft -= 8; break;
    case 0xEF: pcOut(DX, AL); pcOut((uint16_t)(DX + 1), AH); cLeft -= 12; break;
    case 0xF1: cLeft -= 2; break;                       // As LOCK.
    case 0xF4: cHalted = true; cLeft -= 2; break;
    case 0xF5: cF ^= F_CF; cLeft -= 2; break;
    case 0xF6: cModrm(); cGroup3(false); break;
    case 0xF7: cModrm(); cGroup3(true); break;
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
        cSetE8(cInc8(cGetE8(), mReg ? -1 : 1));
        cLeft -= mMod == 3 ? 3 : 15;
        break;
    case 0xFF:
        cModrm();
        switch (mReg)
        {
        case 0: cSetE16(cInc16(cGetE16(), 1)); cLeft -= mMod == 3 ? 2 : 15; break;
        case 1: cSetE16(cInc16(cGetE16(), -1)); cLeft -= mMod == 3 ? 2 : 15; break;
        case 2:
        {
            uint16_t t = cGetE16();
            cPush(cIp);
            cIp = t;
            cLeft -= 21;
            break;
        }
        case 3:
        {
            if (mMod == 3)
            {
                cBad();
                break;
            }
            uint16_t ip = cRd16(mSeg, mOff), cs = cRd16(mSeg, (uint16_t)(mOff + 2));
            cPush(cS[S_CS]);
            cPush(cIp);
            cIp = ip;
            cS[S_CS] = cs;
            cLeft -= 37;
            break;
        }
        case 4: cIp = cGetE16(); cLeft -= 11; break;
        case 5:
            if (mMod == 3)
            {
                cBad();
                break;
            }
            cIp = cRd16(mSeg, mOff);
            cS[S_CS] = cRd16(mSeg, (uint16_t)(mOff + 2));
            cLeft -= 24;
            break;
        case 6:
        {
            uint16_t v = cGetE16();
            if (mMod == 3 && mRm == R_SP)
                v = (uint16_t)(v - 2);
            cPush(v);
            cLeft -= 16;
            break;
        }
        default:
            cBad();
            break;
        }
        break;
    default:                                            // 63-67 and the like.
        cBad();
        break;
    }
}

static void cReset(void)
{
    memset(cR, 0, sizeof(cR));
    memset(cS, 0, sizeof(cS));
    cS[S_CS] = 0xFFFF;
    cIp      = 0;
    cF       = 0xF002;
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

#endif  // NABUXTCPU_INL
