// NabuF8.inl - the Fairchild F8 (3850 and its 3851s) for NabuChf.c, by the instruction: its clocks are 4 or 6 a machine cycle.
//   Before it: FGET(address), FPUT(address, value), FIN(port), FOUT(port, value), F_HOT. f8Run(clocks) goes on until F8.t <= 0.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
enum { FS = 1, FC = 2, FZ = 4, FO = 8, FI = 16 };       // W: S is that the sign is +.
static struct
{
    uint16_t pc, pc1, dc, dc1;
    uint8_t  a, w, is;
    int      t;
    uint8_t  r[64];
} F8;

static inline void F_HOT fSZ(uint8_t v, uint8_t also)   // S and Z of v, and C or O.
{
    F8.w = (uint8_t)((F8.w & FI) | also | (v & 0x80 ? 0 : FS) | (v == 0 ? FZ : 0));
}
static inline uint8_t F_HOT fAdd(uint8_t a, uint8_t b, int c)
{
    int r = a + b + c;
    fSZ((uint8_t)r, (uint8_t)((r > 0xFF ? FC : 0) | ((a ^ r) & (b ^ r) & 0x80 ? FO : 0)));
    return (uint8_t)r;
}
static inline uint8_t F_HOT fDec(uint8_t a, uint8_t b)  // Decimal: a has its 66 already.
{
    uint8_t r = fAdd(a, b, 0), lo = r & 15, hi = r & 0xF0;
    if ((a & 15) + (b & 15) < 16)
        lo = (lo + 10) & 15;
    if (!(F8.w & FC))
        hi = (uint8_t)(hi + 0xA0);
    return hi | lo;
}
static inline uint8_t * F_HOT fReg(int n)               // 0-11, or by the ISAR: 12 it, 13 and on, 14 and back (in its eight).
{
    if (n < 12)
        return &F8.r[n];
    uint8_t *p = &F8.r[F8.is];
    if (n == 13)
        F8.is = (uint8_t)((F8.is & 0x38) | ((F8.is + 1) & 7));
    else if (n == 14)
        F8.is = (uint8_t)((F8.is & 0x38) | ((F8.is - 1) & 7));
    return p;
}

static void f8Reset(void)
{
    F8.pc1 = F8.pc;
    F8.pc  = 0;
    F8.w   = 0;
}

static void F_HOT f8Run(int t)
{
    F8.t += t;
    while (F8.t > 0)
    {
        uint8_t  op = FGET(F8.pc), n = op & 15, v = 0;
        uint16_t w;
        F8.pc++;
        int      took = 4;
        switch (op >> 4)
        {
        case 0x0:
            switch (n)
            {
            case 0x0: case 0x1: case 0x2: case 0x3: F8.a = F8.r[12 + n]; break;
            case 0x4: case 0x5: case 0x6: case 0x7: F8.r[8 + n] = F8.a; break;
            case 0x8: F8.r[12] = (uint8_t)(F8.pc1 >> 8); F8.r[13] = (uint8_t)F8.pc1; took = 16; break;
            case 0x9: F8.pc1 = (uint16_t)(F8.r[12] << 8 | F8.r[13]); took = 16; break;
            case 0xA: F8.a = F8.is; break;
            case 0xB: F8.is = F8.a & 0x3F; break;
            case 0xC: F8.pc1 = F8.pc; F8.pc = (uint16_t)(F8.r[12] << 8 | F8.r[13]); took = 16; break;
            case 0xD: F8.pc = (uint16_t)(F8.r[14] << 8 | F8.r[15]); took = 16; break;
            case 0xE: F8.r[14] = (uint8_t)(F8.dc >> 8); F8.r[15] = (uint8_t)F8.dc; took = 16; break;
            case 0xF: F8.dc = (uint16_t)(F8.r[14] << 8 | F8.r[15]); took = 16; break;
            }
            break;
        case 0x1:
            switch (n)
            {
            case 0x0: F8.dc = (uint16_t)(F8.r[10] << 8 | F8.r[11]); took = 16; break;
            case 0x1: F8.r[10] = (uint8_t)(F8.dc >> 8); F8.r[11] = (uint8_t)F8.dc; took = 16; break;
            case 0x2: F8.a >>= 1; fSZ(F8.a, 0); break;
            case 0x3: F8.a = (uint8_t)(F8.a << 1); fSZ(F8.a, 0); break;
            case 0x4: F8.a >>= 4; fSZ(F8.a, 0); break;
            case 0x5: F8.a = (uint8_t)(F8.a << 4); fSZ(F8.a, 0); break;
            case 0x6: F8.a = FGET(F8.dc); F8.dc++; took = 10; break;
            case 0x7: FPUT(F8.dc, F8.a); F8.dc++; took = 10; break;
            case 0x8: F8.a = (uint8_t)~F8.a; fSZ(F8.a, 0); break;
            case 0x9: F8.a = fAdd(F8.a, 0, (F8.w & FC) != 0); break;
            case 0xA: F8.w &= (uint8_t)~FI; took = 8; break;
            case 0xB: F8.w |= FI; took = 8; break;
            case 0xC: F8.pc = F8.pc1; took = 8; break;
            case 0xD: F8.w = F8.r[9] & 0x1F; took = 8; break;
            case 0xE: F8.r[9] = F8.w; break;
            case 0xF: F8.a = fAdd(F8.a, 1, 0); break;
            }
            break;
        case 0x2:
            if (n < 10)
                v = FGET(F8.pc), F8.pc++, took = 10;
            switch (n)
            {
            case 0x0: F8.a = v; break;
            case 0x1: F8.a &= v; fSZ(F8.a, 0); break;
            case 0x2: F8.a |= v; fSZ(F8.a, 0); break;
            case 0x3: F8.a ^= v; fSZ(F8.a, 0); break;
            case 0x4: F8.a = fAdd(F8.a, v, 0); break;
            case 0x5: fAdd((uint8_t)~F8.a, v, 1); break;
            case 0x6: F8.a = FIN(v); fSZ(F8.a, 0); took = 16; break;
            case 0x7: FOUT(v, F8.a); took = 16; break;
            case 0x8: case 0x9:                         // PI, JMP: the address's high byte is in A after it.
                w = (uint16_t)(v << 8 | FGET(F8.pc));
                F8.pc++;
                if (n == 8)
                    F8.pc1 = F8.pc;
                F8.a  = v;
                F8.pc = w;
                took = n == 8 ? 26 : 22;
                break;
            case 0xA:
                F8.dc = (uint16_t)(FGET(F8.pc) << 8 | FGET((uint16_t)(F8.pc + 1)));
                F8.pc += 2;
                took = 24;
                break;
            case 0xC: w = F8.dc; F8.dc = F8.dc1; F8.dc1 = w; took = 8; break;
            default: break;                             // NOP.
            }
            break;
        case 0x3: { uint8_t *p = fReg(n); *p = fAdd(*p, 0xFF, 0); took = 6; break; }
        case 0x4: F8.a = *fReg(n); break;
        case 0x5: *fReg(n) = F8.a; break;
        case 0x6:
            if (n < 8)
                F8.is = (uint8_t)((F8.is & 7) | n << 3);
            else
                F8.is = (uint8_t)((F8.is & 0x38) | (n & 7));
            break;
        case 0x7: F8.a = n; break;
        case 0x8:
            if (n >= 8 && n < 14)
                v = FGET(F8.dc), F8.dc++, took = 10;
            switch (n)
            {
            case 0x8: F8.a = fAdd(F8.a, v, 0); break;
            case 0x9: F8.a = fDec(F8.a, v); break;
            case 0xA: F8.a &= v; fSZ(F8.a, 0); break;
            case 0xB: F8.a |= v; fSZ(F8.a, 0); break;
            case 0xC: F8.a ^= v; fSZ(F8.a, 0); break;
            case 0xD: fAdd((uint8_t)~F8.a, v, 1); break;
            case 0xE: F8.dc = (uint16_t)(F8.dc + (int8_t)F8.a); took = 10; break;
            case 0xF:                                   // BR7: unless the ISAR's low three are ones.
                if ((F8.is & 7) != 7)
                    F8.pc = (uint16_t)(F8.pc + (int8_t)FGET(F8.pc)), took = 10;
                else
                    F8.pc++, took = 8;
                break;
            default:                                    // BT: if one of these is set.
                if (F8.w & n)
                    F8.pc = (uint16_t)(F8.pc + (int8_t)FGET(F8.pc)), took = 14;
                else
                    F8.pc++, took = 12;
                break;
            }
            break;
        case 0x9:                                       // BF: if none of these is.
            if (F8.w & n)
                F8.pc++, took = 12;
            else
                F8.pc = (uint16_t)(F8.pc + (int8_t)FGET(F8.pc)), took = 14;
            break;
        case 0xA: F8.a = FIN(n); fSZ(F8.a, 0); took = n < 2 ? 8 : 16; break;
        case 0xB: FOUT(n, F8.a); took = n < 2 ? 8 : 16; break;
        case 0xC: F8.a = fAdd(F8.a, *fReg(n), 0); break;
        case 0xD: F8.a = fDec(F8.a, *fReg(n)); took = 8; break;
        case 0xE: F8.a ^= *fReg(n); fSZ(F8.a, 0); break;
        case 0xF: F8.a &= *fReg(n); fSZ(F8.a, 0); break;
        }
        F8.t -= took;
    }
}
