// NabuCpcZ80.inl - a Z80 whose time is the Amstrad CPC's: the gate array stretches each access to the next microsecond, so
// an instruction takes a whole number of them. All its documented flags, X and Y but for a few corners (SCF, CCF, BIT n,(HL):
// from A and H), the undocumented instructions.
// Before including it: ZRD(a), ZWR(a, v), ZIN(port, at) and ZOUT(port, v, at) (at: the microsecond of it), ZACK() (the
// interrupt is taken: its vector), Z_HOT. z80Run(until) runs to z.t >= until, or z.stop; z.irq: its INT line.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

typedef union { struct { uint8_t l, h; } b; uint16_t w; } t_ZPair;
static struct
{
    t_ZPair  af, bc, de, hl, ix, iy, wz, af2, bc2, de2, hl2;
    uint16_t pc, sp;
    uint8_t  i, r, r7, im;
    bool     iff1, iff2, halt, after, irq;              // after: EI's (or a prefix's) next instruction comes first.
    volatile bool stop;
    int32_t  t;
} z;

enum { ZF_C = 1, ZF_N = 2, ZF_P = 4, ZF_X = 8, ZF_H = 16, ZF_Y = 32, ZF_Z = 64, ZF_S = 128 };
static uint8_t zSz[256], zSzp[256];                     // S, Z, Y, X of a value; and with its parity.

#define zA      z.af.b.h
#define zF      z.af.b.l
#define zB      z.bc.b.h
#define zC      z.bc.b.l
#define zD      z.de.b.h
#define zE      z.de.b.l
#define zH      z.hl.b.h
#define zL      z.hl.b.l
#define zBC     z.bc.w
#define zDE     z.de.w
#define zHL     z.hl.w

static void z80Tables(void)
{
    for (int i = 0; i < 256; i++)
    {
        int p = i ^ (i >> 4);
        p ^= p >> 2;
        p ^= p >> 1;
        zSz[i]  = (uint8_t)((i & (ZF_S | ZF_X | ZF_Y)) | (i == 0 ? ZF_Z : 0));
        zSzp[i] = (uint8_t)(zSz[i] | (p & 1 ? 0 : ZF_P));
    }
}

static void z80Reset(void)
{
    memset(&z, 0, sizeof(z));
    z.af.w = z.sp = 0xFFFF;
}

static inline uint8_t zNext(void)           { uint16_t a = z.pc++; return ZRD(a); }
static inline uint16_t zNext16(void)        { uint16_t v = zNext(); return (uint16_t)(v | (zNext() << 8)); }
static inline uint16_t zRd16(uint16_t a)    { uint16_t v = ZRD(a); return (uint16_t)(v | (ZRD((uint16_t)(a + 1)) << 8)); }
static inline void zWr16(uint16_t a, uint16_t v) { ZWR(a, (uint8_t)v); ZWR((uint16_t)(a + 1), (uint8_t)(v >> 8)); }
static inline void zPush(uint16_t v)
{
    z.sp--;
    ZWR(z.sp, (uint8_t)(v >> 8));
    z.sp--;
    ZWR(z.sp, (uint8_t)v);
}
static inline uint16_t zPop(void)
{
    uint16_t v = zRd16(z.sp);
    z.sp = (uint16_t)(z.sp + 2);
    return v;
}

static inline void zAdd(uint8_t v, int c)
{
    int r = zA + v + c;
    zF = (uint8_t)(zSz[r & 255] | ((r >> 8) & ZF_C) | ((zA ^ v ^ r) & ZF_H) | ((((zA ^ ~v) & (zA ^ r)) >> 5) & ZF_P));
    zA = (uint8_t)r;
}
static inline void zSub(uint8_t v, int c)
{
    int r = zA - v - c;
    zF = (uint8_t)(zSz[r & 255] | ((r >> 8) & ZF_C) | ZF_N | ((zA ^ v ^ r) & ZF_H) | ((((zA ^ v) & (zA ^ r)) >> 5) & ZF_P));
    zA = (uint8_t)r;
}
static inline void zCp(uint8_t v)
{
    int r = zA - v;
    zF = (uint8_t)((zSz[r & 255] & ~(ZF_X | ZF_Y)) | (v & (ZF_X | ZF_Y)) | ((r >> 8) & ZF_C) | ZF_N | ((zA ^ v ^ r) & ZF_H) | ((((zA ^ v) & (zA ^ r)) >> 5) & ZF_P));
}
static inline uint8_t zInc(uint8_t v)
{
    v++;
    zF = (uint8_t)((zF & ZF_C) | zSz[v] | ((v & 15) == 0 ? ZF_H : 0) | (v == 0x80 ? ZF_P : 0));
    return v;
}
static inline uint8_t zDec(uint8_t v)
{
    v--;
    zF = (uint8_t)((zF & ZF_C) | zSz[v] | ZF_N | ((v & 15) == 15 ? ZF_H : 0) | (v == 0x7F ? ZF_P : 0));
    return v;
}
static void Z_HOT zAlu(int op, uint8_t v)
{
    switch (op)
    {
        case 0: zAdd(v, 0); break;
        case 1: zAdd(v, zF & 1); break;
        case 2: zSub(v, 0); break;
        case 3: zSub(v, zF & 1); break;
        case 4: zA &= v; zF = zSzp[zA] | ZF_H; break;
        case 5: zA ^= v; zF = zSzp[zA]; break;
        case 6: zA |= v; zF = zSzp[zA]; break;
        default: zCp(v); break;
    }
}
static inline uint16_t zAdd16(uint16_t a, uint16_t v)
{
    uint32_t r = (uint32_t)a + v;
    z.wz.w = (uint16_t)(a + 1);
    zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | ((r >> 16) & 1) | ((r >> 8) & (ZF_X | ZF_Y)) | (((a ^ v ^ r) >> 8) & ZF_H));
    return (uint16_t)r;
}
static void Z_HOT zAdc16(uint16_t v)
{
    uint32_t a = zHL, r = a + v + (zF & 1);
    z.wz.w = (uint16_t)(a + 1);
    zF = (uint8_t)(((r >> 16) & 1) | ((r >> 8) & (ZF_S | ZF_X | ZF_Y)) | ((r & 0xFFFF) == 0 ? ZF_Z : 0) | (((a ^ v ^ r) >> 8) & ZF_H) | (((~(a ^ v) & (a ^ r)) >> 13) & ZF_P));
    zHL = (uint16_t)r;
}
static void Z_HOT zSbc16(uint16_t v)
{
    uint32_t a = zHL, r = a - v - (zF & 1);
    z.wz.w = (uint16_t)(a + 1);
    zF = (uint8_t)(((r >> 16) & 1) | ZF_N | ((r >> 8) & (ZF_S | ZF_X | ZF_Y)) | ((r & 0xFFFF) == 0 ? ZF_Z : 0) | (((a ^ v ^ r) >> 8) & ZF_H) | ((((a ^ v) & (a ^ r)) >> 13) & ZF_P));
    zHL = (uint16_t)r;
}
static uint8_t Z_HOT zShift(int op, uint8_t v)          // CB's 00-3F.
{
    int c;
    switch (op)
    {
        case 0: c = v >> 7; v = (uint8_t)((v << 1) | c); break;
        case 1: c = v & 1;  v = (uint8_t)((v >> 1) | (c << 7)); break;
        case 2: c = v >> 7; v = (uint8_t)((v << 1) | (zF & 1)); break;
        case 3: c = v & 1;  v = (uint8_t)((v >> 1) | (zF << 7)); break;
        case 4: c = v >> 7; v = (uint8_t)(v << 1); break;
        case 5: c = v & 1;  v = (uint8_t)((v >> 1) | (v & 0x80)); break;
        case 6: c = v >> 7; v = (uint8_t)((v << 1) | 1); break;
        default: c = v & 1; v >>= 1; break;
    }
    zF = (uint8_t)(zSzp[v] | c);
    return v;
}
static inline void zBit(int n, uint8_t v, uint8_t xy)
{
    uint8_t r = v & (uint8_t)(1 << n);
    zF = (uint8_t)((zF & ZF_C) | ZF_H | (r & ZF_S) | (r == 0 ? ZF_Z | ZF_P : 0) | (xy & (ZF_X | ZF_Y)));
}
static void Z_HOT zDaa(void)
{
    uint8_t a = zA, add = 0, c = zF & ZF_C;
    if ((zF & ZF_H) || (a & 15) > 9)
        add = 6;
    if (c || a > 0x99)
    {
        add |= 0x60;
        c = ZF_C;
    }
    zA = (uint8_t)((zF & ZF_N) ? a - add : a + add);
    zF = (uint8_t)((zF & ZF_N) | c | zSzp[zA] | ((a ^ zA) & ZF_H));
}

static uint8_t *const zReg8[8] = { &z.bc.b.h, &z.bc.b.l, &z.de.b.h, &z.de.b.l, &z.hl.b.h, &z.hl.b.l, NULL, &z.af.b.h };

static inline bool zCond(int n)
{
    static const uint8_t m[4] = { ZF_Z, ZF_C, ZF_P, ZF_S };
    return ((zF & m[n >> 1]) != 0) == ((n & 1) != 0);
}

static void Z_HOT zCb(void)
{
    uint8_t op = zNext(), v;
    int     n = (op >> 3) & 7, r = op & 7;
    z.r++;
    if (r != 6)
    {
        z.t += 2;
        v = *zReg8[r];
        switch (op >> 6)
        {
            case 0:  *zReg8[r] = zShift(n, v); break;
            case 1:  zBit(n, v, v); break;
            case 2:  *zReg8[r] = (uint8_t)(v & ~(1 << n)); break;
            default: *zReg8[r] = (uint8_t)(v | (1 << n)); break;
        }
        return;
    }
    v = ZRD(zHL);
    if ((op >> 6) == 1)
    {
        zBit(n, v, z.wz.b.h);
        z.t += 3;
        return;
    }
    ZWR(zHL, (op >> 6) == 0 ? zShift(n, v) : (op >> 6) == 2 ? (uint8_t)(v & ~(1 << n)) : (uint8_t)(v | (1 << n)));
    z.t += 4;
}

static void Z_HOT zBlockIo(uint8_t v, unsigned k)       // INI ... OTDR's flags.
{
    zF = (uint8_t)(zSz[zB] | ((v >> 6) & ZF_N) | (k > 255 ? ZF_H | ZF_C : 0) | (zSzp[(k & 7) ^ zB] & ZF_P));
}

static void Z_HOT zEd(void)
{
    uint8_t op = zNext(), v;
    z.r++;
    if (op >= 0x40 && op < 0x80)
    {
        int n = (op >> 3) & 7;
        uint16_t *rr = n >> 1 == 0 ? &zBC : n >> 1 == 1 ? &zDE : n >> 1 == 2 ? &zHL : &z.sp;
        switch (op & 7)
        {
            case 0:
                v = ZIN(zBC, z.t + 3);
                zF = (uint8_t)((zF & ZF_C) | zSzp[v]);
                if (n != 6)
                    *zReg8[n] = v;
                z.wz.w = (uint16_t)(zBC + 1);
                z.t += 4;
                return;
            case 1:
                ZOUT(zBC, n == 6 ? 0 : *zReg8[n], z.t + 3);
                z.wz.w = (uint16_t)(zBC + 1);
                z.t += 4;
                return;
            case 2:
                if (n & 1) zAdc16(*rr); else zSbc16(*rr);
                z.t += 4;
                return;
            case 3:
            {
                uint16_t a = zNext16();
                if (n & 1) *rr = zRd16(a); else zWr16(a, *rr);
                z.wz.w = (uint16_t)(a + 1);
                z.t += 6;
                return;
            }
            case 4:
                v  = zA;
                zA = 0;
                zSub(v, 0);
                z.t += 2;
                return;
            case 5:
                z.pc   = z.wz.w = zPop();
                z.iff1 = z.iff2;
                z.t   += 4;
                return;
            case 6:
                z.im = (n & 3) < 2 ? 0 : (uint8_t)((n & 3) - 1);
                z.t += 2;
                return;
            default:
                switch (n)
                {
                    case 0: z.i = zA; z.t += 3; return;
                    case 1: z.r = zA; z.r7 = zA & 0x80; z.t += 3; return;
                    case 2: case 3:
                        zA = n == 2 ? z.i : (uint8_t)((z.r & 0x7F) | z.r7);
                        zF = (uint8_t)((zF & ZF_C) | zSz[zA] | (z.iff2 ? ZF_P : 0));
                        z.t += 3;
                        return;
                    case 4: case 5:
                        v = ZRD(zHL);
                        if (n == 4)
                        {
                            ZWR(zHL, (uint8_t)((v >> 4) | (zA << 4)));
                            zA = (uint8_t)((zA & 0xF0) | (v & 15));
                        }
                        else
                        {
                            ZWR(zHL, (uint8_t)((v << 4) | (zA & 15)));
                            zA = (uint8_t)((zA & 0xF0) | (v >> 4));
                        }
                        zF = (uint8_t)((zF & ZF_C) | zSzp[zA]);
                        z.wz.w = (uint16_t)(zHL + 1);
                        z.t += 5;
                        return;
                    default: z.t += 2; return;
                }
        }
    }
    if ((op & 0xE4) != 0xA0)
    {
        z.t += 2;
        return;
    }
    int  d = (op & 8) ? -1 : 1;
    bool again = false;
    switch (op & 3)
    {
        case 0:
            v = ZRD(zHL);
            ZWR(zDE, v);
            zHL = (uint16_t)(zHL + d);
            zDE = (uint16_t)(zDE + d);
            zBC--;
            v  = (uint8_t)(v + zA);
            zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_C)) | (v & ZF_X) | ((v << 4) & ZF_Y) | (zBC != 0 ? ZF_P : 0));
            z.t  += 5;
            again = zBC != 0;
            break;
        case 1:
        {
            v = ZRD(zHL);
            uint8_t r = (uint8_t)(zA - v), h = (zA ^ v ^ r) & ZF_H, y = (uint8_t)(r - (h ? 1 : 0));
            zHL = (uint16_t)(zHL + d);
            zBC--;
            zF = (uint8_t)((zF & ZF_C) | ZF_N | h | (zSz[r] & (ZF_S | ZF_Z)) | (y & ZF_X) | ((y << 4) & ZF_Y) | (zBC != 0 ? ZF_P : 0));
            z.wz.w = (uint16_t)(z.wz.w + d);
            z.t  += 4;
            again = zBC != 0 && r != 0;
            if (again && (op & 16))
                z.t++;
            break;
        }
        case 2:
            v = ZIN(zBC, z.t + 3);
            z.wz.w = (uint16_t)(zBC + d);
            zB--;
            ZWR(zHL, v);
            zHL = (uint16_t)(zHL + d);
            zBlockIo(v, v + (unsigned)((zC + d) & 255));
            z.t  += 5;
            again = zB != 0;
            break;
        default:
            v = ZRD(zHL);
            zB--;
            ZOUT(zBC, v, z.t + 4);
            zHL = (uint16_t)(zHL + d);
            z.wz.w = (uint16_t)(zBC + d);
            zBlockIo(v, v + (unsigned)zL);
            z.t  += 5;
            again = zB != 0;
            break;
    }
    if (again && (op & 16))
    {
        z.pc  -= 2;
        z.wz.w = (uint16_t)(z.pc + 1);
        z.t++;
        // (While it repeats X and Y are the PC's.)
        zF = (uint8_t)((zF & ~(ZF_X | ZF_Y)) | ((z.pc >> 8) & (ZF_X | ZF_Y)));
        if ((op & 3) >= 2)                              // And H and P, INIR's and OTIR's.
        {
            uint8_t p = zF & ZF_P, h = zF & ZF_H;
            if (zF & ZF_C)
            {
                h = 0;
                if (zF & ZF_N)
                {
                    p ^= (zSzp[(zB - 1) & 7] & ZF_P) ^ ZF_P;
                    if ((zB & 15) == 0) h = ZF_H;
                }
                else
                {
                    p ^= (zSzp[(zB + 1) & 7] & ZF_P) ^ ZF_P;
                    if ((zB & 15) == 15) h = ZF_H;
                }
            }
            else
                p ^= (zSzp[zB & 7] & ZF_P) ^ ZF_P;
            zF = (uint8_t)((zF & ~(ZF_P | ZF_H)) | p | h);
        }
    }
}

// DD and FD: false: the prefix does nothing, the instruction is as without it.
static bool Z_HOT zXy(t_ZPair *xy)
{
    uint8_t  op = ZRD(z.pc), v;
    uint16_t a;
#define ZXYA()  do { a = (uint16_t)(xy->w + (int8_t)zNext()); z.wz.w = a; } while (0)
    switch (op)
    {
        case 0x09: case 0x19: case 0x29: case 0x39:
            z.pc++;
            xy->w = zAdd16(xy->w, op == 0x09 ? zBC : op == 0x19 ? zDE : op == 0x29 ? xy->w : z.sp);
            z.t += 4;
            break;
        case 0x21: z.pc++; xy->w = zNext16(); z.t += 4; break;
        case 0x22: z.pc++; a = zNext16(); zWr16(a, xy->w); z.wz.w = (uint16_t)(a + 1); z.t += 6; break;
        case 0x2A: z.pc++; a = zNext16(); xy->w = zRd16(a); z.wz.w = (uint16_t)(a + 1); z.t += 6; break;
        case 0x23: z.pc++; xy->w++; z.t += 3; break;
        case 0x2B: z.pc++; xy->w--; z.t += 3; break;
        case 0x24: z.pc++; xy->b.h = zInc(xy->b.h); z.t += 2; break;
        case 0x25: z.pc++; xy->b.h = zDec(xy->b.h); z.t += 2; break;
        case 0x2C: z.pc++; xy->b.l = zInc(xy->b.l); z.t += 2; break;
        case 0x2D: z.pc++; xy->b.l = zDec(xy->b.l); z.t += 2; break;
        case 0x26: z.pc++; xy->b.h = zNext(); z.t += 3; break;
        case 0x2E: z.pc++; xy->b.l = zNext(); z.t += 3; break;
        case 0x34: z.pc++; ZXYA(); ZWR(a, zInc(ZRD(a))); z.t += 6; break;
        case 0x35: z.pc++; ZXYA(); ZWR(a, zDec(ZRD(a))); z.t += 6; break;
        case 0x36: z.pc++; ZXYA(); v = zNext(); ZWR(a, v); z.t += 6; break;
        case 0xE1: z.pc++; xy->w = zPop(); z.t += 4; break;
        case 0xE3: z.pc++; a = zRd16(z.sp); zWr16(z.sp, xy->w); xy->w = z.wz.w = a; z.t += 7; break;
        case 0xE5: z.pc++; zPush(xy->w); z.t += 5; break;
        case 0xE9: z.pc = xy->w; z.t += 2; break;
        case 0xF9: z.pc++; z.sp = xy->w; z.t += 3; break;
        case 0xCB:
        {
            z.pc++;
            ZXYA();
            uint8_t cb = zNext(), r = cb & 7;
            int     n = (cb >> 3) & 7;
            v = ZRD(a);
            if ((cb >> 6) == 1)
            {
                zBit(n, v, (uint8_t)(a >> 8));
                z.t += 6;
                break;
            }
            v = (cb >> 6) == 0 ? zShift(n, v) : (cb >> 6) == 2 ? (uint8_t)(v & ~(1 << n)) : (uint8_t)(v | (1 << n));
            ZWR(a, v);
            if (r != 6)
                *zReg8[r] = v;
            z.t += 7;
            break;
        }
        default:
            if (op >= 0x40 && op < 0xC0 && op != 0x76)
            {
                int  to = (op >> 3) & 7, from = op & 7;
                bool alu = op >= 0x80, hl = from == 4 || from == 5;
                if (!alu)
                    hl = hl || to == 4 || to == 5;
                if (from != 6 && (alu || to != 6))
                {
                    if (!hl)
                        return false;
                    z.pc++;
                    v = from == 4 ? xy->b.h : from == 5 ? xy->b.l : *zReg8[from];
                    if (alu)          zAlu(to, v);
                    else if (to == 4) xy->b.h = v;
                    else if (to == 5) xy->b.l = v;
                    else              *zReg8[to] = v;
                    z.t += 2;
                    break;
                }
                z.pc++;
                ZXYA();
                if (alu)            zAlu(to, ZRD(a));
                else if (from == 6) *zReg8[to] = ZRD(a);
                else                ZWR(a, *zReg8[from]);
                z.t += 5;
                break;
            }
            return false;
    }
    z.r++;
    return true;
}

static void Z_HOT zInt(void)
{
    z.halt = z.iff1 = z.iff2 = false;
    z.r++;
    uint8_t vec = ZACK();
    zPush(z.pc);
    if (z.im == 2)
    {
        z.pc = zRd16((uint16_t)((z.i << 8) | vec));
        z.t += 7;
    }
    else
    {
        z.pc = 0x38;
        z.t += 5;
    }
    z.wz.w = z.pc;
}

static void Z_HOT z80Run(int32_t until)
{
    z.stop = false;
    while (z.t < until && !z.stop)
    {
        uint8_t  op, v;
        uint16_t a;
        if (z.irq && z.iff1 && !z.after)
        {
            zInt();
            continue;
        }
        z.after = false;
        if (z.halt)
        {
            z.r += (uint8_t)(until - z.t);
            z.t  = until;
            return;
        }
        op = zNext();
        z.r++;
        switch (op)
        {
#define LDRR(o, d) \
            case o + 0: d = zB; z.t++; break; case o + 1: d = zC; z.t++; break; case o + 2: d = zD; z.t++; break; case o + 3: d = zE; z.t++; break; \
            case o + 4: d = zH; z.t++; break; case o + 5: d = zL; z.t++; break; case o + 6: d = ZRD(zHL); z.t += 2; break; case o + 7: d = zA; z.t++; break;
            LDRR(0x40, zB) LDRR(0x48, zC) LDRR(0x50, zD) LDRR(0x58, zE) LDRR(0x60, zH) LDRR(0x68, zL) LDRR(0x78, zA)
            case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x77: ZWR(zHL, *zReg8[op & 7]); z.t += 2; break;
            case 0x76: z.halt = true; z.t++; break;
#define ALU(o, f) \
            case o + 0: v = zB; f; z.t++; break; case o + 1: v = zC; f; z.t++; break; case o + 2: v = zD; f; z.t++; break; case o + 3: v = zE; f; z.t++; break; \
            case o + 4: v = zH; f; z.t++; break; case o + 5: v = zL; f; z.t++; break; case o + 6: v = ZRD(zHL); f; z.t += 2; break; case o + 7: v = zA; f; z.t++; break; \
            case o + 0x46: v = zNext(); f; z.t += 2; break;
            ALU(0x80, zAdd(v, 0)) ALU(0x88, zAdd(v, zF & 1)) ALU(0x90, zSub(v, 0)) ALU(0x98, zSub(v, zF & 1))
            ALU(0xA0, (zA &= v, zF = zSzp[zA] | ZF_H)) ALU(0xA8, (zA ^= v, zF = zSzp[zA])) ALU(0xB0, (zA |= v, zF = zSzp[zA])) ALU(0xB8, zCp(v))

            case 0x00: z.t++; break;
            case 0x01: zBC = zNext16(); z.t += 3; break;
            case 0x11: zDE = zNext16(); z.t += 3; break;
            case 0x21: zHL = zNext16(); z.t += 3; break;
            case 0x31: z.sp = zNext16(); z.t += 3; break;
            case 0x02: ZWR(zBC, zA); z.wz.w = (uint16_t)(((zBC + 1) & 255) | (zA << 8)); z.t += 2; break;
            case 0x12: ZWR(zDE, zA); z.wz.w = (uint16_t)(((zDE + 1) & 255) | (zA << 8)); z.t += 2; break;
            case 0x0A: zA = ZRD(zBC); z.wz.w = (uint16_t)(zBC + 1); z.t += 2; break;
            case 0x1A: zA = ZRD(zDE); z.wz.w = (uint16_t)(zDE + 1); z.t += 2; break;
            case 0x22: a = zNext16(); zWr16(a, zHL); z.wz.w = (uint16_t)(a + 1); z.t += 5; break;
            case 0x2A: a = zNext16(); zHL = zRd16(a); z.wz.w = (uint16_t)(a + 1); z.t += 5; break;
            case 0x32: a = zNext16(); ZWR(a, zA); z.wz.w = (uint16_t)(((a + 1) & 255) | (zA << 8)); z.t += 4; break;
            case 0x3A: a = zNext16(); zA = ZRD(a); z.wz.w = (uint16_t)(a + 1); z.t += 4; break;
            case 0x03: zBC++; z.t += 2; break;
            case 0x13: zDE++; z.t += 2; break;
            case 0x23: zHL++; z.t += 2; break;
            case 0x33: z.sp++; z.t += 2; break;
            case 0x0B: zBC--; z.t += 2; break;
            case 0x1B: zDE--; z.t += 2; break;
            case 0x2B: zHL--; z.t += 2; break;
            case 0x3B: z.sp--; z.t += 2; break;
            case 0x04: zB = zInc(zB); z.t++; break;
            case 0x0C: zC = zInc(zC); z.t++; break;
            case 0x14: zD = zInc(zD); z.t++; break;
            case 0x1C: zE = zInc(zE); z.t++; break;
            case 0x24: zH = zInc(zH); z.t++; break;
            case 0x2C: zL = zInc(zL); z.t++; break;
            case 0x3C: zA = zInc(zA); z.t++; break;
            case 0x34: ZWR(zHL, zInc(ZRD(zHL))); z.t += 3; break;
            case 0x05: zB = zDec(zB); z.t++; break;
            case 0x0D: zC = zDec(zC); z.t++; break;
            case 0x15: zD = zDec(zD); z.t++; break;
            case 0x1D: zE = zDec(zE); z.t++; break;
            case 0x25: zH = zDec(zH); z.t++; break;
            case 0x2D: zL = zDec(zL); z.t++; break;
            case 0x3D: zA = zDec(zA); z.t++; break;
            case 0x35: ZWR(zHL, zDec(ZRD(zHL))); z.t += 3; break;
            case 0x06: zB = zNext(); z.t += 2; break;
            case 0x0E: zC = zNext(); z.t += 2; break;
            case 0x16: zD = zNext(); z.t += 2; break;
            case 0x1E: zE = zNext(); z.t += 2; break;
            case 0x26: zH = zNext(); z.t += 2; break;
            case 0x2E: zL = zNext(); z.t += 2; break;
            case 0x3E: zA = zNext(); z.t += 2; break;
            case 0x36: v = zNext(); ZWR(zHL, v); z.t += 3; break;
            case 0x09: zHL = zAdd16(zHL, zBC); z.t += 3; break;
            case 0x19: zHL = zAdd16(zHL, zDE); z.t += 3; break;
            case 0x29: zHL = zAdd16(zHL, zHL); z.t += 3; break;
            case 0x39: zHL = zAdd16(zHL, z.sp); z.t += 3; break;
            case 0x07: zA = (uint8_t)((zA << 1) | (zA >> 7)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y | ZF_C))); z.t++; break;
            case 0x0F: v = zA & 1; zA = (uint8_t)((zA >> 1) | (v << 7)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | v); z.t++; break;
            case 0x17: v = zA >> 7; zA = (uint8_t)((zA << 1) | (zF & 1)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | v); z.t++; break;
            case 0x1F: v = zA & 1; zA = (uint8_t)((zA >> 1) | (zF << 7)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | v); z.t++; break;
            case 0x27: zDaa(); z.t++; break;
            case 0x2F: zA = (uint8_t)~zA; zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P | ZF_C)) | ZF_H | ZF_N | (zA & (ZF_X | ZF_Y))); z.t++; break;
            case 0x37: zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | ZF_C); z.t++; break;
            case 0x3F: zF = (uint8_t)(((zF & (ZF_S | ZF_Z | ZF_P | ZF_C)) | (zA & (ZF_X | ZF_Y)) | ((zF & ZF_C) << 4)) ^ ZF_C); z.t++; break;
            case 0x08: a = z.af.w; z.af.w = z.af2.w; z.af2.w = a; z.t++; break;
            case 0xD9:
                a = zBC; zBC = z.bc2.w; z.bc2.w = a;
                a = zDE; zDE = z.de2.w; z.de2.w = a;
                a = zHL; zHL = z.hl2.w; z.hl2.w = a;
                z.t++;
                break;
            case 0xEB: a = zDE; zDE = zHL; zHL = a; z.t++; break;
            case 0xE3: a = zRd16(z.sp); zWr16(z.sp, zHL); zHL = z.wz.w = a; z.t += 6; break;
            case 0x10:
                v = zNext();
                z.t += 3;
                if (--zB != 0)
                {
                    z.pc = z.wz.w = (uint16_t)(z.pc + (int8_t)v);
                    z.t++;
                }
                break;
            case 0x18: v = zNext(); z.pc = z.wz.w = (uint16_t)(z.pc + (int8_t)v); z.t += 3; break;
            case 0x20: case 0x28: case 0x30: case 0x38:
                v = zNext();
                z.t += 2;
                if (zCond((op >> 3) & 3))
                {
                    z.pc = z.wz.w = (uint16_t)(z.pc + (int8_t)v);
                    z.t++;
                }
                break;
            case 0xC3: z.pc = z.wz.w = zNext16(); z.t += 3; break;
            case 0xC2: case 0xCA: case 0xD2: case 0xDA: case 0xE2: case 0xEA: case 0xF2: case 0xFA:
                a = z.wz.w = zNext16();
                if (zCond((op >> 3) & 7))
                    z.pc = a;
                z.t += 3;
                break;
            case 0xE9: z.pc = zHL; z.t++; break;
            case 0xCD: a = z.wz.w = zNext16(); zPush(z.pc); z.pc = a; z.t += 5; break;
            case 0xC4: case 0xCC: case 0xD4: case 0xDC: case 0xE4: case 0xEC: case 0xF4: case 0xFC:
                a = z.wz.w = zNext16();
                z.t += 3;
                if (zCond((op >> 3) & 7))
                {
                    zPush(z.pc);
                    z.pc = a;
                    z.t += 2;
                }
                break;
            case 0xC9: z.pc = z.wz.w = zPop(); z.t += 3; break;
            case 0xC0: case 0xC8: case 0xD0: case 0xD8: case 0xE0: case 0xE8: case 0xF0: case 0xF8:
                z.t += 2;
                if (zCond((op >> 3) & 7))
                {
                    z.pc = z.wz.w = zPop();
                    z.t += 2;
                }
                break;
            case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:
                zPush(z.pc); z.pc = z.wz.w = op & 0x38; z.t += 4; break;
            case 0xC1: zBC = zPop(); z.t += 3; break;
            case 0xD1: zDE = zPop(); z.t += 3; break;
            case 0xE1: zHL = zPop(); z.t += 3; break;
            case 0xF1: z.af.w = zPop(); z.t += 3; break;
            case 0xC5: zPush(zBC); z.t += 4; break;
            case 0xD5: zPush(zDE); z.t += 4; break;
            case 0xE5: zPush(zHL); z.t += 4; break;
            case 0xF5: zPush(z.af.w); z.t += 4; break;
            case 0xF9: z.sp = zHL; z.t += 2; break;
            case 0xD3: v = zNext(); ZOUT((uint16_t)(v | (zA << 8)), zA, z.t + 2); z.wz.w = (uint16_t)(((v + 1) & 255) | (zA << 8)); z.t += 3; break;
            case 0xDB: a = (uint16_t)(zNext() | (zA << 8)); zA = ZIN(a, z.t + 2); z.wz.w = (uint16_t)(a + 1); z.t += 3; break;
            case 0xF3: z.iff1 = z.iff2 = false; z.t++; break;
            case 0xFB: z.iff1 = z.iff2 = z.after = true; z.t++; break;
            case 0xCB: zCb(); break;
            case 0xED: zEd(); break;
            case 0xDD: case 0xFD:
                if (!zXy(op == 0xDD ? &z.ix : &z.iy))
                {
                    z.after = true;
                    z.t++;
                }
                break;
        }
    }
}
