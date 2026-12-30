// FcZ80.inl - a Z80 by the T-state, without delays. From napp/zx/NabuZxZ80.inl (there: with the Spectrum's).
// Before including it: ZGET(a), ZPUT(a, v), ZIN(port), ZOUT(port, v) (they add their time), ZACK() (an interrupt's vector),
// ZIM0 (optional: IM 0 runs the RST that ZACK() gives), ZRETI() (optional: a RETI, for the Z80's own chips), ZTRAP(op) (ED FC to ED FF: the emulator's own), ZM1 (T-states more for an opcode: an MSX's), Z_HOT.
// z80Run(until) runs to z.t >= until; z.irq: its INT line; z.nmi: an NMI is to come.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

typedef union { struct { uint8_t l, h; } b; uint16_t w; } t_ZPair;
static struct
{
    t_ZPair  af, bc, de, hl, ix, iy, wz, af2, bc2, de2, hl2;
    uint16_t pc, sp;
    uint8_t  i, r, r7, im;
    bool     iff1, iff2, halt, after, irq, nmi;              // after: EI's (or a prefix's) next instruction comes first.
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

// An access at a: its T-states.
static inline uint8_t zRd(uint16_t a)       { z.t += 3; return ZGET(a); }
static inline void zWr(uint16_t a, uint8_t v) { z.t += 3; ZPUT(a, v); }
static inline uint8_t zOp(void)             { uint16_t a = z.pc++; z.t += 4 + ZM1; z.r++; return ZGET(a); }
#define zI(a, n)        ((void)(a), z.t += (n))
#define ZIR(n)          zI((uint16_t)(z.i << 8), n)
#define ZRD(a)          zRd((uint16_t)(a))
#define ZWR(a, v)       zWr((uint16_t)(a), (uint8_t)(v))
static inline uint8_t zNext(void)           { uint16_t a = z.pc++; return zRd(a); }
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
    uint8_t op = zOp(), v;
    int     n = (op >> 3) & 7, r = op & 7;
    if (r != 6)
    {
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
    zI(zHL, 1);
    if ((op >> 6) == 1)
    {
        zBit(n, v, z.wz.b.h);
        return;
    }
    ZWR(zHL, (op >> 6) == 0 ? zShift(n, v) : (op >> 6) == 2 ? (uint8_t)(v & ~(1 << n)) : (uint8_t)(v | (1 << n)));
}

static void Z_HOT zBlockIo(uint8_t v, unsigned k)       // INI ... OTDR's flags.
{
    zF = (uint8_t)(zSz[zB] | ((v >> 6) & ZF_N) | (k > 255 ? ZF_H | ZF_C : 0) | (zSzp[(k & 7) ^ zB] & ZF_P));
}

static void Z_HOT zEd(void)
{
    uint8_t op = zOp(), v;
    if (op >= 0x40 && op < 0x80)
    {
        int n = (op >> 3) & 7;
        uint16_t *rr = n >> 1 == 0 ? &zBC : n >> 1 == 1 ? &zDE : n >> 1 == 2 ? &zHL : &z.sp;
        switch (op & 7)
        {
            case 0:
                v = ZIN(zBC);
                zF = (uint8_t)((zF & ZF_C) | zSzp[v]);
                if (n != 6)
                    *zReg8[n] = v;
                z.wz.w = (uint16_t)(zBC + 1);
                return;
            case 1:
                ZOUT(zBC, n == 6 ? 0 : *zReg8[n]);
                z.wz.w = (uint16_t)(zBC + 1);
                return;
            case 2:
                ZIR(7);
                if (n & 1) zAdc16(*rr); else zSbc16(*rr);
                return;
            case 3:
            {
                uint16_t a = zNext16();
                if (n & 1) *rr = zRd16(a); else zWr16(a, *rr);
                z.wz.w = (uint16_t)(a + 1);
                return;
            }
            case 4:
                v  = zA;
                zA = 0;
                zSub(v, 0);
                return;
            case 5:
                z.pc   = z.wz.w = zPop();
                z.iff1 = z.iff2;
#ifdef ZRETI
                if (n == 1)
                    ZRETI();
#endif
                return;
            case 6:
                z.im = (n & 3) < 2 ? 0 : (uint8_t)((n & 3) - 1);
                return;
            default:
                switch (n)
                {
                    case 0: ZIR(1); z.i = zA; return;
                    case 1: ZIR(1); z.r = zA; z.r7 = zA & 0x80; return;
                    case 2: case 3:
                        ZIR(1);
                        zA = n == 2 ? z.i : (uint8_t)((z.r & 0x7F) | z.r7);
                        zF = (uint8_t)((zF & ZF_C) | zSz[zA] | (z.iff2 ? ZF_P : 0));
                        return;
                    case 4: case 5:
                        v = ZRD(zHL);
                        zI(zHL, 4);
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
                        return;
                    default: return;
                }
        }
    }
    if ((op & 0xE4) != 0xA0)
    {
        if (op >= 0xFC)
            ZTRAP(op);
        return;
    }
    uint16_t on;                                        // What is on the bus while it goes back.
    int  d = (op & 8) ? -1 : 1;
    bool again = false;
    switch (op & 3)
    {
        case 0:
            v = ZRD(zHL);
            ZWR(zDE, v);
            zI(on = zDE, 2);
            zHL = (uint16_t)(zHL + d);
            zDE = (uint16_t)(zDE + d);
            zBC--;
            v  = (uint8_t)(v + zA);
            zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_C)) | (v & ZF_X) | ((v << 4) & ZF_Y) | (zBC != 0 ? ZF_P : 0));
            again = zBC != 0;
            break;
        case 1:
        {
            v = ZRD(zHL);
            zI(on = zHL, 5);
            uint8_t r = (uint8_t)(zA - v), h = (zA ^ v ^ r) & ZF_H, y = (uint8_t)(r - (h ? 1 : 0));
            zHL = (uint16_t)(zHL + d);
            zBC--;
            zF = (uint8_t)((zF & ZF_C) | ZF_N | h | (zSz[r] & (ZF_S | ZF_Z)) | (y & ZF_X) | ((y << 4) & ZF_Y) | (zBC != 0 ? ZF_P : 0));
            z.wz.w = (uint16_t)(z.wz.w + d);
            again = zBC != 0 && r != 0;
            break;
        }
        case 2:
            ZIR(1);
            v = ZIN(zBC);
            z.wz.w = (uint16_t)(zBC + d);
            zB--;
            ZWR(on = zHL, v);
            zHL = (uint16_t)(zHL + d);
            zBlockIo(v, v + (unsigned)((zC + d) & 255));
            again = zB != 0;
            break;
        default:
            ZIR(1);
            v = ZRD(zHL);
            zB--;
            ZOUT(on = zBC, v);
            zHL = (uint16_t)(zHL + d);
            z.wz.w = (uint16_t)(zBC + d);
            zBlockIo(v, v + (unsigned)zL);
            again = zB != 0;
            break;
    }
    if (again && (op & 16))
    {
        z.pc  -= 2;
        z.wz.w = (uint16_t)(z.pc + 1);
        zI(on, 5);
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
static void Z_HOT zExSp(uint16_t *rr)                   // EX (SP), rr.
{
    uint16_t v = zRd16(z.sp), to = (uint16_t)(z.sp + 1);
    zI(to, 1);
    ZWR(to, *rr >> 8);
    ZWR(z.sp, *rr);
    zI(z.sp, 2);
    *rr = v;
}

static bool Z_HOT zXy(t_ZPair *xy)
{
    uint8_t  op = ZGET(z.pc), v;
    uint16_t a;
#define ZXYA()  do { a = (uint16_t)(xy->w + (int8_t)zNext()); z.wz.w = a; zI((uint16_t)(z.pc - 1), 5); } while (0)
    switch (op)
    {
        case 0x09: case 0x19: case 0x29: case 0x39:
            (void)zOp();
            ZIR(7);
            xy->w = zAdd16(xy->w, op == 0x09 ? zBC : op == 0x19 ? zDE : op == 0x29 ? xy->w : z.sp);
           
            break;
        case 0x21: (void)zOp(); xy->w = zNext16(); break;
        case 0x22: (void)zOp(); a = zNext16(); zWr16(a, xy->w); z.wz.w = (uint16_t)(a + 1); break;
        case 0x2A: (void)zOp(); a = zNext16(); xy->w = zRd16(a); z.wz.w = (uint16_t)(a + 1); break;
        case 0x23: (void)zOp(); ZIR(2); xy->w++; break;
        case 0x2B: (void)zOp(); ZIR(2); xy->w--; break;
        case 0x24: (void)zOp(); xy->b.h = zInc(xy->b.h); break;
        case 0x25: (void)zOp(); xy->b.h = zDec(xy->b.h); break;
        case 0x2C: (void)zOp(); xy->b.l = zInc(xy->b.l); break;
        case 0x2D: (void)zOp(); xy->b.l = zDec(xy->b.l); break;
        case 0x26: (void)zOp(); xy->b.h = zNext(); break;
        case 0x2E: (void)zOp(); xy->b.l = zNext(); break;
        case 0x34: (void)zOp(); ZXYA(); v = ZRD(a); zI(a, 1); ZWR(a, zInc(v)); break;
        case 0x35: (void)zOp(); ZXYA(); v = ZRD(a); zI(a, 1); ZWR(a, zDec(v)); break;
        case 0x36: (void)zOp(); a = z.wz.w = (uint16_t)(xy->w + (int8_t)zNext()); v = zNext(); zI((uint16_t)(z.pc - 1), 2); ZWR(a, v); break;
        case 0xE1: (void)zOp(); xy->w = zPop(); break;
        case 0xE3: (void)zOp(); a = xy->w; zExSp(&a); xy->w = z.wz.w = a; break;
        case 0xE5: (void)zOp(); ZIR(1); zPush(xy->w); break;
        case 0xE9: (void)zOp(); z.pc = xy->w; break;
        case 0xF9: (void)zOp(); ZIR(2); z.sp = xy->w; break;
        case 0xCB:
        {
            (void)zOp();
            a = z.wz.w = (uint16_t)(xy->w + (int8_t)zNext());
            uint8_t cb = zNext(), r = cb & 7;
            zI((uint16_t)(z.pc - 1), 2);
            int     n = (cb >> 3) & 7;
            v = ZRD(a);
            zI(a, 1);
            if ((cb >> 6) == 1)
            {
                zBit(n, v, (uint8_t)(a >> 8));
               
                break;
            }
            v = (cb >> 6) == 0 ? zShift(n, v) : (cb >> 6) == 2 ? (uint8_t)(v & ~(1 << n)) : (uint8_t)(v | (1 << n));
            ZWR(a, v);
            if (r != 6)
                *zReg8[r] = v;
           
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
                    (void)zOp();
                    v = from == 4 ? xy->b.h : from == 5 ? xy->b.l : *zReg8[from];
                    if (alu)          zAlu(to, v);
                    else if (to == 4) xy->b.h = v;
                    else if (to == 5) xy->b.l = v;
                    else              *zReg8[to] = v;
                   
                    break;
                }
                (void)zOp();
                ZXYA();
                if (alu)            zAlu(to, ZRD(a));
                else if (from == 6) *zReg8[to] = ZRD(a);
                else                ZWR(a, *zReg8[from]);
               
                break;
            }
            return false;
    }
    return true;
}

static void Z_HOT zInt(void)
{
    z.halt = z.iff1 = z.iff2 = false;
    z.r++;
    uint8_t vec = ZACK();
    z.t += 7;
    zPush(z.pc);
#ifdef ZIM0
    if (z.im == 0)                                      // An RST, on the bus.
        z.pc = vec & 0x38;
    else
#endif
    z.pc = z.im == 2 ? zRd16((uint16_t)((z.i << 8) | vec)) : 0x38;
    z.wz.w = z.pc;
}

static void Z_HOT z80Run(int32_t until)
{
    while (z.t < until)
    {
        uint8_t  op, v;
        uint16_t a;
        if (z.nmi && !z.after)
        {
            z.nmi = z.halt = z.iff1 = false;
            z.r++;
            z.t += 5;
            zPush(z.pc);
            z.pc = z.wz.w = 0x66;
            continue;
        }
        if (z.irq && z.iff1 && !z.after)
        {
            zInt();
            continue;
        }
        z.after = false;
        if (z.halt)
        {
            do                                          // NOPs.
            {
                z.t += 4 + ZM1;
                z.r++;
            } while (z.t < until);
            return;
        }
        op = zOp();
        switch (op)
        {
#define LDRR(o, d) \
            case o + 0: d = zB; break; case o + 1: d = zC; break; case o + 2: d = zD; break; case o + 3: d = zE; break; \
            case o + 4: d = zH; break; case o + 5: d = zL; break; case o + 6: d = ZRD(zHL); break; case o + 7: d = zA; break;
            LDRR(0x40, zB) LDRR(0x48, zC) LDRR(0x50, zD) LDRR(0x58, zE) LDRR(0x60, zH) LDRR(0x68, zL) LDRR(0x78, zA)
            case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x77: ZWR(zHL, *zReg8[op & 7]); break;
            case 0x76: z.halt = true; break;
#define ALU(o, f) \
            case o + 0: v = zB; f; break; case o + 1: v = zC; f; break; case o + 2: v = zD; f; break; case o + 3: v = zE; f; break; \
            case o + 4: v = zH; f; break; case o + 5: v = zL; f; break; case o + 6: v = ZRD(zHL); f; break; case o + 7: v = zA; f; break; \
            case o + 0x46: v = zNext(); f; break;
            ALU(0x80, zAdd(v, 0)) ALU(0x88, zAdd(v, zF & 1)) ALU(0x90, zSub(v, 0)) ALU(0x98, zSub(v, zF & 1))
            ALU(0xA0, (zA &= v, zF = zSzp[zA] | ZF_H)) ALU(0xA8, (zA ^= v, zF = zSzp[zA])) ALU(0xB0, (zA |= v, zF = zSzp[zA])) ALU(0xB8, zCp(v))

            case 0x00: break;
            case 0x01: zBC = zNext16(); break;
            case 0x11: zDE = zNext16(); break;
            case 0x21: zHL = zNext16(); break;
            case 0x31: z.sp = zNext16(); break;
            case 0x02: ZWR(zBC, zA); z.wz.w = (uint16_t)(((zBC + 1) & 255) | (zA << 8)); break;
            case 0x12: ZWR(zDE, zA); z.wz.w = (uint16_t)(((zDE + 1) & 255) | (zA << 8)); break;
            case 0x0A: zA = ZRD(zBC); z.wz.w = (uint16_t)(zBC + 1); break;
            case 0x1A: zA = ZRD(zDE); z.wz.w = (uint16_t)(zDE + 1); break;
            case 0x22: a = zNext16(); zWr16(a, zHL); z.wz.w = (uint16_t)(a + 1); break;
            case 0x2A: a = zNext16(); zHL = zRd16(a); z.wz.w = (uint16_t)(a + 1); break;
            case 0x32: a = zNext16(); ZWR(a, zA); z.wz.w = (uint16_t)(((a + 1) & 255) | (zA << 8)); break;
            case 0x3A: a = zNext16(); zA = ZRD(a); z.wz.w = (uint16_t)(a + 1); break;
            case 0x03: ZIR(2); zBC++; break;
            case 0x13: ZIR(2); zDE++; break;
            case 0x23: ZIR(2); zHL++; break;
            case 0x33: ZIR(2); z.sp++; break;
            case 0x0B: ZIR(2); zBC--; break;
            case 0x1B: ZIR(2); zDE--; break;
            case 0x2B: ZIR(2); zHL--; break;
            case 0x3B: ZIR(2); z.sp--; break;
            case 0x04: zB = zInc(zB); break;
            case 0x0C: zC = zInc(zC); break;
            case 0x14: zD = zInc(zD); break;
            case 0x1C: zE = zInc(zE); break;
            case 0x24: zH = zInc(zH); break;
            case 0x2C: zL = zInc(zL); break;
            case 0x3C: zA = zInc(zA); break;
            case 0x34: v = ZRD(zHL); zI(zHL, 1); ZWR(zHL, zInc(v)); break;
            case 0x05: zB = zDec(zB); break;
            case 0x0D: zC = zDec(zC); break;
            case 0x15: zD = zDec(zD); break;
            case 0x1D: zE = zDec(zE); break;
            case 0x25: zH = zDec(zH); break;
            case 0x2D: zL = zDec(zL); break;
            case 0x3D: zA = zDec(zA); break;
            case 0x35: v = ZRD(zHL); zI(zHL, 1); ZWR(zHL, zDec(v)); break;
            case 0x06: zB = zNext(); break;
            case 0x0E: zC = zNext(); break;
            case 0x16: zD = zNext(); break;
            case 0x1E: zE = zNext(); break;
            case 0x26: zH = zNext(); break;
            case 0x2E: zL = zNext(); break;
            case 0x3E: zA = zNext(); break;
            case 0x36: v = zNext(); ZWR(zHL, v); break;
            case 0x09: ZIR(7); zHL = zAdd16(zHL, zBC); break;
            case 0x19: ZIR(7); zHL = zAdd16(zHL, zDE); break;
            case 0x29: ZIR(7); zHL = zAdd16(zHL, zHL); break;
            case 0x39: ZIR(7); zHL = zAdd16(zHL, z.sp); break;
            case 0x07: zA = (uint8_t)((zA << 1) | (zA >> 7)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y | ZF_C))); break;
            case 0x0F: v = zA & 1; zA = (uint8_t)((zA >> 1) | (v << 7)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | v); break;
            case 0x17: v = zA >> 7; zA = (uint8_t)((zA << 1) | (zF & 1)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | v); break;
            case 0x1F: v = zA & 1; zA = (uint8_t)((zA >> 1) | (zF << 7)); zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | v); break;
            case 0x27: zDaa(); break;
            case 0x2F: zA = (uint8_t)~zA; zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P | ZF_C)) | ZF_H | ZF_N | (zA & (ZF_X | ZF_Y))); break;
            case 0x37: zF = (uint8_t)((zF & (ZF_S | ZF_Z | ZF_P)) | (zA & (ZF_X | ZF_Y)) | ZF_C); break;
            case 0x3F: zF = (uint8_t)(((zF & (ZF_S | ZF_Z | ZF_P | ZF_C)) | (zA & (ZF_X | ZF_Y)) | ((zF & ZF_C) << 4)) ^ ZF_C); break;
            case 0x08: a = z.af.w; z.af.w = z.af2.w; z.af2.w = a; break;
            case 0xD9:
                a = zBC; zBC = z.bc2.w; z.bc2.w = a;
                a = zDE; zDE = z.de2.w; z.de2.w = a;
                a = zHL; zHL = z.hl2.w; z.hl2.w = a;
                break;
            case 0xEB: a = zDE; zDE = zHL; zHL = a; break;
            case 0xE3: a = zHL; zExSp(&a); zHL = z.wz.w = a; break;
            case 0x10:
                ZIR(1);
                v = zNext();
                if (--zB != 0)
                {
                    zI((uint16_t)(z.pc - 1), 5);
                    z.pc = z.wz.w = (uint16_t)(z.pc + (int8_t)v);
                }
                break;
            case 0x18: v = zNext(); zI((uint16_t)(z.pc - 1), 5); z.pc = z.wz.w = (uint16_t)(z.pc + (int8_t)v); break;
            case 0x20: case 0x28: case 0x30: case 0x38:
                v = zNext();
                if (zCond((op >> 3) & 3))
                {
                    zI((uint16_t)(z.pc - 1), 5);
                    z.pc = z.wz.w = (uint16_t)(z.pc + (int8_t)v);
                }
                break;
            case 0xC3: z.pc = z.wz.w = zNext16(); break;
            case 0xC2: case 0xCA: case 0xD2: case 0xDA: case 0xE2: case 0xEA: case 0xF2: case 0xFA:
                a = z.wz.w = zNext16();
                if (zCond((op >> 3) & 7))
                    z.pc = a;
                break;
            case 0xE9: z.pc = zHL; break;
            case 0xCD: a = z.wz.w = zNext16(); zI((uint16_t)(z.pc - 1), 1); zPush(z.pc); z.pc = a; break;
            case 0xC4: case 0xCC: case 0xD4: case 0xDC: case 0xE4: case 0xEC: case 0xF4: case 0xFC:
                a = z.wz.w = zNext16();
                if (zCond((op >> 3) & 7))
                {
                    zI((uint16_t)(z.pc - 1), 1);
                    zPush(z.pc);
                    z.pc = a;
                }
                break;
            case 0xC9: z.pc = z.wz.w = zPop(); break;
            case 0xC0: case 0xC8: case 0xD0: case 0xD8: case 0xE0: case 0xE8: case 0xF0: case 0xF8:
                ZIR(1);
                if (zCond((op >> 3) & 7))
                {
                    z.pc = z.wz.w = zPop();
                }
                break;
            case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:
                ZIR(1); zPush(z.pc); z.pc = z.wz.w = op & 0x38; break;
            case 0xC1: zBC = zPop(); break;
            case 0xD1: zDE = zPop(); break;
            case 0xE1: zHL = zPop(); break;
            case 0xF1: z.af.w = zPop(); break;
            case 0xC5: ZIR(1); zPush(zBC); break;
            case 0xD5: ZIR(1); zPush(zDE); break;
            case 0xE5: ZIR(1); zPush(zHL); break;
            case 0xF5: ZIR(1); zPush(z.af.w); break;
            case 0xF9: ZIR(2); z.sp = zHL; break;
            case 0xD3: v = zNext(); ZOUT((uint16_t)(v | (zA << 8)), zA); z.wz.w = (uint16_t)(((v + 1) & 255) | (zA << 8)); break;
            case 0xDB: a = (uint16_t)(zNext() | (zA << 8)); zA = ZIN(a); z.wz.w = (uint16_t)(a + 1); break;
            case 0xF3: z.iff1 = z.iff2 = false; break;
            case 0xFB: z.iff1 = z.iff2 = z.after = true; break;
            case 0xCB: zCb(); break;
            case 0xED: zEd(); break;
            case 0xDD: case 0xFD:
                if (!zXy(op == 0xDD ? &z.ix : &z.iy))
                {
                    z.after = true;
                }
                break;
        }
    }
}
