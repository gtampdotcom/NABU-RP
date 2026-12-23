// Nabu6309.inl - what Hitachi's 6309 has more than the 6809: its registers E, F, V and MD, its instructions, its native mode.
// Included by vectrex/Nabu6809.inl (M6809_HD, true while the CPU is one); the undefined opcodes of the 6809 come here.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#ifndef HD_REST                                         // The first part: what the core's start needs.
static struct { uint8_t e, f, md; uint16_t v; } hd;
#define HD_NATIVE       (M6809_HD && (hd.md & 1))
#define HDW()           ((uint16_t)(hd.e << 8 | hd.f))
#define HDW_SET(x)      do { uint16_t w_ = (uint16_t)(x); hd.e = (uint8_t)(w_ >> 8); hd.f = (uint8_t)w_; } while (0)

static inline bool M_FN(_hdidx)(m6809_t *c, uint16_t pc, uint8_t pb, uint16_t r, uint32_t *out)    // The index modes with E, F and W. (pc: after the postbyte.)
{
    uint16_t ea;
    uint32_t cyc = 1, bytes = 0;
    if (pb != 0x9F && ((pb & 15) == 15 || (pb & 0x1F) == 0x10))        // Of W itself.
    {
        switch (pb >> 5 & 3)
        {
            case 0:  ea = HDW(); cyc = 0; break;
            case 1:  ea = (uint16_t)(HDW() + (FETCH(pc) << 8 | FETCH(pc + 1))); bytes = 2; cyc = 2; break;
            case 2:  ea = HDW(); HDW_SET(ea + 2); break;
            default: ea = (uint16_t)(HDW() - 2); HDW_SET(ea); break;
        }
        pb = (pb & 15) ? 0 : 0x10;
    }
    else if ((pb & 15) == 7)
        ea = (uint16_t)(r + (int8_t)hd.e);
    else if ((pb & 15) == 10)
        ea = (uint16_t)(r + (int8_t)hd.f);
    else if ((pb & 15) == 14)
        ea = (uint16_t)(r + HDW());
    else
        return false;
    if (pb & 0x10)
    {
        ea = RD16(ea);
        cyc += 3;
    }
    *out = ea | bytes << 16 | cyc << 24;
    return true;
}

#else                                                   // The instructions.
static uint16_t M_FN(_hdget)(m6809_t *c, unsigned r)    // TFR's and EXG's.
{
    uint8_t v;
    switch (r & 15)
    {
        case 0:  return D();
        case 1:  return c->x;
        case 2:  return c->y;
        case 3:  return c->u;
        case 4:  return c->s;
        case 5:  return c->pc;
        case 6:  return HDW();
        case 7:  return hd.v;
        case 8:  v = c->a; break;
        case 9:  v = c->b; break;
        case 10: v = c->cc; break;
        case 11: v = c->dp; break;
        case 14: v = hd.e; break;
        case 15: v = hd.f; break;
        default: v = 0; break;
    }
    return (uint16_t)(v << 8 | v);
}
static void M_FN(_hdset)(m6809_t *c, unsigned r, uint16_t v)
{
    switch (r & 15)
    {
        case 0:  SET_D(v); break;
        case 1:  c->x = v; break;
        case 2:  c->y = v; break;
        case 3:  c->u = v; break;
        case 4:  c->s = v; break;
        case 5:  c->pc = v; break;
        case 6:  HDW_SET(v); break;
        case 7:  hd.v = v; break;
        case 8:  c->a = (uint8_t)(v >> 8); break;
        case 9:  c->b = (uint8_t)v; break;
        case 10: c->cc = (uint8_t)v; break;
        case 11: c->dp = (uint8_t)(v >> 8); break;
        case 14: hd.e = (uint8_t)(v >> 8); break;
        case 15: hd.f = (uint8_t)v; break;
        default: break;
    }
}

static uint16_t M_FN(_hdalu)(m6809_t *c, unsigned op, uint16_t a, uint16_t b, bool wide)    // ADDR's order: add, adc, sub, sbc, and, or, eor, cmp.
{
    uint16_t r;
    unsigned cin = (op == 1 || op == 3) ? c->cc & CC_C : 0;
    uint8_t  h = c->cc & CC_H;
    switch (op)
    {
        case 0: case 1:
            if (!wide)
            {
                r = M_FN(_add8)(c, (uint8_t)a, (uint8_t)b, cin);
                break;
            }
            {
                uint32_t s = (uint32_t)a + b + cin;
                M_FN(_nz16)(c, (uint16_t)s);
                c->cc = (uint8_t)((c->cc & ~CC_C) | (((a ^ s) & (b ^ s) & 0x8000) ? CC_V : 0) | (s >> 16 ? CC_C : 0));
                return (uint16_t)s;
            }
        case 2: case 3: case 7:
            if (!wide)
            {
                r = M_FN(_sub8)(c, (uint8_t)a, (uint8_t)b, cin);
                break;
            }
            {
                uint32_t s = (uint32_t)a - b - cin;
                M_FN(_nz16)(c, (uint16_t)s);
                c->cc = (uint8_t)((c->cc & ~CC_C) | (((a ^ b) & (a ^ s) & 0x8000) ? CC_V : 0) | (s >> 16 ? CC_C : 0));
                return (uint16_t)s;
            }
        default:
            r = op == 4 ? a & b : op == 5 ? a | b : a ^ b;
            if (wide)
                M_FN(_nz16)(c, r);
            else
                M_FN(_nz8)(c, (uint8_t)r);
            break;
    }
    c->cc = (uint8_t)((c->cc & ~CC_H) | h);
    return r;
}

static uint16_t M_FN(_hdrmw)(m6809_t *c, unsigned op, uint16_t m)      // The shifts and the like of D and W.
{
    uint16_t r;
    uint8_t  cc = c->cc, cf = cc & CC_C, vf = cc & CC_V;
    switch (op & 15)
    {
        case 0x0: return M_FN(_hdalu)(c, 2, 0, m, true);
        case 0x3: r = (uint16_t)~m; cf = CC_C; vf = 0; break;
        case 0x4: r = m >> 1; cf = m & 1; break;
        case 0x6: r = (uint16_t)(m >> 1 | cf << 15); cf = m & 1; break;
        case 0x7: r = (uint16_t)(m >> 1 | (m & 0x8000)); cf = m & 1; break;
        case 0x8: r = (uint16_t)(m << 1); cf = m >> 15; vf = ((r ^ m) & 0x8000) ? CC_V : 0; break;
        case 0x9: r = (uint16_t)(m << 1 | cf); cf = m >> 15; vf = ((r ^ m) & 0x8000) ? CC_V : 0; break;
        case 0xA: r = (uint16_t)(m - 1); vf = m == 0x8000 ? CC_V : 0; break;
        case 0xC: r = (uint16_t)(m + 1); vf = m == 0x7FFF ? CC_V : 0; break;
        case 0xD: r = m; vf = 0; break;
        default:  r = 0; cf = vf = 0; break;
    }
    M_FN(_nz16)(c, r);
    c->cc = (uint8_t)((c->cc & ~(CC_C | CC_V)) | cf | vf);
    return r;
}

static int M_FN(_hdtrap)(m6809_t *c, uint8_t why)       // An undefined instruction (40h), a division by 0 (80h). c->pc is right.
{
    hd.md |= why;
    c->cc |= CC_E;
    M_FN(_push_all)(c);
    c->cc |= CC_I | CC_F;
    c->pc = RD16(0xFFF0);
    return 20;
}

static void M_FN(_hdq)(m6809_t *c, uint32_t q)          // Q, and its N and Z.
{
    SET_D(q >> 16);
    HDW_SET(q);
    c->cc = (uint8_t)((c->cc & ~(CC_N | CC_Z | CC_V)) | (q >> 31 ? CC_N : 0) | (q ? 0 : CC_Z));
}

static int M_FN(_hddiv)(m6809_t *c, uint16_t w, bool q) // DIVD (q: DIVQ).
{
    int32_t  a = q ? (int32_t)((uint32_t)D() << 16 | HDW()) : (int16_t)D(), b = q ? (int16_t)w : (int8_t)w;
    int32_t  lim = q ? 0x8000 : 0x80;
    uint8_t  cc = c->cc & ~(CC_N | CC_Z | CC_V | CC_C);
    if (b == 0)
        return M_FN(_hdtrap)(c, 0x80) + 5;
    int64_t  r = (int64_t)a / b, m = (int64_t)a % b;
    if (r >= 2 * lim || r < -2 * lim)                   // Given up.
    {
        if (a < 0)                                      // (It has lost its sign.)
        {
            uint32_t p = 0u - (uint32_t)a;
            if (q)
            {
                SET_D(p >> 16);
                HDW_SET(p);
            }
            else
                SET_D(p);
        }
        c->cc = (uint8_t)(cc | CC_V | (a < 0 ? CC_N : 0));
        return q ? 34 - 21 : 25 - 12;
    }
    bool     over = r >= lim || r < -lim;
    if (r < -lim)
        r = -r;
    if (q)
    {
        SET_D(m);
        HDW_SET(r);
    }
    else
    {
        c->a = (uint8_t)m;
        c->b = (uint8_t)r;
    }
    if (over)
        cc |= CC_V | CC_N;
    else
        cc |= r < 0 ? CC_N : r == 0 ? CC_Z : 0;
    if (r & 1)
        cc |= CC_C;
    c->cc = cc;
    return q ? 34 : 25;
}

// An instruction that the 6809 does not have. op: its opcode, 100h, 200h more after 10h, 11h. pc: after the opcode; the next one is in c->pc.
static int M_FN(_hdop)(m6809_t *c, uint16_t pc, unsigned op)
{
    const uintptr_t fbase = M6809_FETCH_BASE(pc);
    int      cyc = 0, how = op >> 4 & 3;                // The operand: 0 immediate, 1 direct, 2 indexed, 3 extended.
    uint16_t ea = 0, w = 0, from = pc;
    uint8_t  im = 0;
    uint32_t idx;
    (void)fbase;

    if (op < 0x100 && op != 0x14 && op != 0xCD)         // OIM, AIM, EIM, TIM.
    {
        unsigned lo = op & 15;
        if ((op & 0xF0) != 0 && (op & 0xF0) != 0x60 && (op & 0xF0) != 0x70)
            goto bad;
        im = IMM8();
        ea = (op & 0xF0) == 0 ? EA_DIR() : (op & 0xF0) == 0x60 ? EA_IDX() : EA_EXT();
        uint8_t m = RD(ea);
        m = lo == 1 ? m | im : lo == 5 ? m ^ im : m & im;
        M_FN(_nz8)(c, m);
        if (lo != 11)
            WR(ea, m);
        cyc += (op & 0xF0) == 0x70 ? 7 : lo == 11 && (op & 0xF0) == 0x60 ? 7 : 6;
        goto done;
    }
    switch (op)
    {
        case 0x14:                                      // SEXW
        {
            uint8_t z = 0;
            SET_D(hd.e & 0x80 ? 0xFFFF : 0);
            z = (HDW() == 0 && D() == 0) ? CC_Z : 0;
            c->cc = (uint8_t)((c->cc & ~(CC_N | CC_Z)) | (hd.e & 0x80 ? CC_N : 0) | z);
            cyc = 4;
            goto done;
        }
        case 0xCD:                                      // LDQ #
        {
            uint32_t h = IMM16();
            M_FN(_hdq)(c, h << 16 | IMM16());
            cyc = 5;
            goto done;
        }
        case 0x130: case 0x131: case 0x132: case 0x133: case 0x134: case 0x135: case 0x136: case 0x137:     // ADDR ...
        {
            unsigned r0, r1, n = op & 7;
            bool     wide;
            im   = IMM8();
            r0   = im >> 4;
            r1   = im & 15;
            wide = !(r1 & 8) || !(r0 & 8);              // One of 16 bits: the other is its whole pair.
            if (wide && (r1 & 8))
                r1 = r1 < 10 ? 0 : r1 >= 14 ? 6 : r1;
            c->pc = pc;
            if (wide && (r0 & 8))
                r0 = r0 < 10 ? 0 : r0 >= 14 ? 6 : r0;
            uint16_t s = r0 == 10 ? c->cc : r0 == 11 ? (uint16_t)(c->dp << 8) : M_FN(_hdget)(c, r0), d = M_FN(_hdget)(c, r1);
            if (!wide && r0 == 11)
                s = c->dp;
            d = M_FN(_hdalu)(c, n, d, s, wide);
            if (n != 7)
                M_FN(_hdset)(c, r1, wide ? d : (uint16_t)((d & 0xFF) * 0x101));
            pc  = c->pc;
            cyc = 4;
            goto done;
        }
        case 0x138: PUSHS16(HDW()); cyc = 6; goto done;
        case 0x139: w = PULLS16(); HDW_SET(w); cyc = 6; goto done;
        case 0x13A: PUSHU16(HDW()); cyc = 6; goto done;
        case 0x13B: w = PULLU16(); HDW_SET(w); cyc = 6; goto done;
        case 0x140: case 0x143: case 0x144: case 0x146: case 0x147: case 0x148: case 0x149: case 0x14A: case 0x14C: case 0x14D: case 0x14F:
            w = M_FN(_hdrmw)(c, op, D());
            SET_D(w);
            cyc = 3;
            goto done;
        case 0x153: case 0x154: case 0x156: case 0x159: case 0x15A: case 0x15C: case 0x15D: case 0x15F:
            w = M_FN(_hdrmw)(c, op, HDW());
            HDW_SET(w);
            cyc = 3;
            goto done;
        case 0x230: case 0x231: case 0x232: case 0x233: case 0x234: case 0x235: case 0x236: case 0x237:     // BAND ... STBT
        {
            im = IMM8();
            ea = EA_DIR();
            uint8_t *r = (im >> 6) == 0 ? &c->cc : (im >> 6) == 1 ? &c->a : &c->b, m = RD(ea);
            unsigned rb = im & 7, mb = im >> 3 & 7, a, b, n = op & 7;  // (STBT: the other way round.)
            if ((im >> 6) == 3)
                goto bad;
            if (n == 7)
            {
                m = (uint8_t)((m & ~(1 << rb)) | ((*r >> mb & 1) << rb));
                WR(ea, m);
                cyc = 8;
                goto done;
            }
            a = *r >> rb & 1;
            b = (m >> mb & 1) ^ (n < 6 ? n & 1 : 0);
            b = n == 6 ? b : n < 2 ? a & b : n < 4 ? a | b : a ^ b;
            *r = (uint8_t)((*r & ~(1 << rb)) | (b << rb));
            cyc = n == 6 ? 7 : 7;
            goto done;
        }
        case 0x238: case 0x239: case 0x23A: case 0x23B:                 // TFM; an interrupt comes between two bytes.
        {
            im = IMM8();
            unsigned  r0 = im >> 4, r1 = im & 15;
            uint16_t *p[5] = { NULL, &c->x, &c->y, &c->u, &c->s }, d = D();
            int       s0 = op == 0x238 || op == 0x23A ? 1 : op == 0x239 ? -1 : 0, s1 = op == 0x238 || op == 0x23B ? 1 : op == 0x239 ? -1 : 0;
            if (r0 > 4 || r1 > 4)
                goto bad;
            w   = HDW();
            cyc = 6;
            while (w != 0)
            {
                uint16_t *a = r0 == 0 ? &d : p[r0], *b = r1 == 0 ? &d : p[r1];
                uint8_t   m = RD(*a);
                WR(*b, m);
                *a = (uint16_t)(*a + s0);
                *b = (uint16_t)(*b + s1);
                w--;
                cyc += 3;
                if (cyc >= c->icount)
                    break;
            }
            HDW_SET(w);
            if (r0 == 0 || r1 == 0)
                SET_D(d);
            if (w != 0)
                pc = (uint16_t)(from - 2);
            goto done;
        }
        case 0x23C:                                     // BITMD
            im = IMM8();
            w  = hd.md & im & 0xC0;
            hd.md &= (uint8_t)~(im & 0xC0);
            c->cc = (uint8_t)((c->cc & ~(CC_N | CC_Z | CC_V)) | (w ? 0 : CC_Z) | (w & 0x80 ? CC_N : 0));
            cyc = 4;
            goto done;
        case 0x23D:                                     // LDMD
            hd.md = (uint8_t)((hd.md & 0xC0) | (IMM8() & 3));
            cyc = 5;
            goto done;
        case 0x243: case 0x24A: case 0x24C: case 0x24D: case 0x24F:
            hd.e = M_FN(_rmw)(c, op, hd.e);
            cyc = 3;
            goto done;
        case 0x253: case 0x25A: case 0x25C: case 0x25D: case 0x25F:
            hd.f = M_FN(_rmw)(c, op, hd.f);
            cyc = 3;
            goto done;
        default: break;
    }

    // 80-FF after 10h and 11h.
    unsigned what = op & 0x3CF;
    bool     store = what == 0x187 || what == 0x1CD || what == 0x287 || what == 0x2C7;
    bool     four  = what == 0x1CC || what == 0x1CD;
    bool     byte  = op >= 0x200 && what != 0x28E && what != 0x28F;
    if (!(op & 0x80) || ((store || four) && how == 0))
        goto bad;
    switch (what)
    {
        case 0x180: case 0x181: case 0x182: case 0x184: case 0x185: case 0x186: case 0x187: case 0x188: case 0x189: case 0x18A: case 0x18B:
        case 0x1CC: case 0x1CD:
        case 0x280: case 0x281: case 0x286: case 0x287: case 0x28B: case 0x28D: case 0x28E: case 0x28F:
        case 0x2C0: case 0x2C1: case 0x2C6: case 0x2C7: case 0x2CB:
            break;
        default: goto bad;
    }
    if (how == 0)
    {
        w   = byte ? IMM8() : IMM16();
        cyc = byte ? 3 : 4;
        if (what == 0x186)
            cyc = 4;
        else if (!byte && op < 0x200)
            cyc = 5;
    }
    else
    {
        ea = how == 1 ? EA_DIR() : how == 2 ? EA_IDX() : EA_EXT();
        if (!store)
            w = byte ? RD(ea) : RD16(ea);
        cyc += (byte ? 5 : 7) + (how == 3) + (four ? 1 : 0) - (what == 0x186 || what == 0x187);
    }
    switch (what)
    {
        case 0x180: w = M_FN(_hdalu)(c, 2, HDW(), w, true); HDW_SET(w); break;
        case 0x181: M_FN(_hdalu)(c, 7, HDW(), w, true); break;
        case 0x182: w = M_FN(_hdalu)(c, 3, D(), w, true); SET_D(w); break;
        case 0x184: w &= D(); SET_D(w); M_FN(_nz16)(c, w); break;
        case 0x185: M_FN(_nz16)(c, D() & w); break;
        case 0x186: HDW_SET(w); M_FN(_nz16)(c, w); break;
        case 0x187: w = HDW(); M_FN(_nz16)(c, w); WR16(ea, w); break;
        case 0x188: w ^= D(); SET_D(w); M_FN(_nz16)(c, w); break;
        case 0x189: w = M_FN(_hdalu)(c, 1, D(), w, true); SET_D(w); break;
        case 0x18A: w |= D(); SET_D(w); M_FN(_nz16)(c, w); break;
        case 0x18B: w = M_FN(_hdalu)(c, 0, HDW(), w, true); HDW_SET(w); break;
        case 0x1CC:
        {
            uint32_t h = w;
            M_FN(_hdq)(c, h << 16 | RD16(ea + 2));
            break;
        }
        case 0x1CD:
        {
            uint16_t l = HDW();
            w = D();
            WR16(ea, w);
            WR16(ea + 2, l);
            M_FN(_hdq)(c, (uint32_t)w << 16 | l);
            break;
        }
        case 0x280: hd.e = M_FN(_sub8)(c, hd.e, (uint8_t)w, 0); break;
        case 0x281: (void)M_FN(_sub8)(c, hd.e, (uint8_t)w, 0); break;
        case 0x286: hd.e = (uint8_t)w; M_FN(_nz8)(c, hd.e); break;
        case 0x287: M_FN(_nz8)(c, hd.e); WR(ea, hd.e); break;
        case 0x28B: hd.e = M_FN(_add8)(c, hd.e, (uint8_t)w, 0); break;
        case 0x2C0: hd.f = M_FN(_sub8)(c, hd.f, (uint8_t)w, 0); break;
        case 0x2C1: (void)M_FN(_sub8)(c, hd.f, (uint8_t)w, 0); break;
        case 0x2C6: hd.f = (uint8_t)w; M_FN(_nz8)(c, hd.f); break;
        case 0x2C7: M_FN(_nz8)(c, hd.f); WR(ea, hd.f); break;
        case 0x2CB: hd.f = M_FN(_add8)(c, hd.f, (uint8_t)w, 0); break;
        case 0x28F:                                     // MULD
            M_FN(_hdq)(c, (uint32_t)((int32_t)(int16_t)D() * (int16_t)w));
            c->cc &= (uint8_t)~CC_C;
            cyc += 23;
            break;
        default:                                        // DIVD, DIVQ
            c->pc = pc;
            return cyc + M_FN(_hddiv)(c, w, what == 0x28E) - 3;
    }
done:
    c->pc = pc;
    return cyc;
bad:
    c->pc = pc;
    return M_FN(_hdtrap)(c, 0x40);
}
#undef HDW
#undef HDW_SET
#undef HD_REST
#endif
