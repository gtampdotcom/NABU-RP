// Nabu2650.inl - the Signetics 2650 (as a 2650A), for an emulator. Its registers, the second set, the stack of 8, all of its instructions, the
// time in clocks (3 a machine cycle). No interrupts: the consoles that have it use none.
// Before including it: SGET(a), SPUT(a, v): the memory, 15 bits; S_SENSE: the sense line, 0 or 1; S_HOT: where its code is.
// s2650Reset(); s2650Run(t): until c.t is t or more (the caller takes it off again).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
enum { SL_C = 1, SL_COM = 2, SL_OVF = 4, SL_WC = 8, SL_RS = 16, SL_IDC = 32, SL_CC = 0xC0 };
#define S_PAGE      0x6000
#define S_IN        0x1FFF

static struct
{
    uint8_t  r[7];                                      // R0, R1-R3 of the set in use, R1-R3 of the other.
    uint8_t  psu, psl;                                  // psu: flag, interrupts off, the stack's place. The sense bit is S_SENSE.
    uint16_t pc, ras[8];
    int32_t  t;
    bool     halt;
} c;

static void s2650Reset(void)
{
    memset(&c, 0, sizeof(c));
}

static inline uint16_t sNext(uint16_t a)                // The next byte of its 8K.
{
    return (uint16_t)((a & S_PAGE) | ((a + 1) & S_IN));
}
static inline uint8_t S_HOT sArg(void)
{
    uint8_t v = SGET(c.pc);
    c.pc = sNext(c.pc);
    return v;
}
static inline void sCC(uint8_t v)
{
    c.psl = (uint8_t)((c.psl & ~SL_CC) | (v == 0 ? 0 : v & 0x80 ? 0x80 : 0x40));
}
static inline uint16_t S_HOT sPtr(uint16_t a)                 // An address in memory, the high byte first.
{
    c.t += 6;
    uint16_t v = (uint16_t)(SGET(a) << 8);
    return (uint16_t)((v | SGET(sNext(a))) & 0x7FFF);
}
static inline uint16_t sRel(uint16_t page, uint16_t from, uint8_t h)
{
    uint16_t a = (uint16_t)(page | ((from + (int8_t)(uint8_t)(h << 1) / 2) & S_IN));
    return h & 0x80 ? sPtr(a) : a;
}
static inline uint16_t S_HOT sEaRel(void)
{
    uint8_t h = sArg();
    return sRel(c.pc & S_PAGE, c.pc, h);
}
static uint16_t S_HOT sEaAbs(int *r)                    // An instruction's that is no branch: indexed, it is R0's.
{
    uint8_t  h = sArg(), l = sArg();
    uint16_t a = (uint16_t)((c.pc & S_PAGE) | (((h << 8) | l) & S_IN));
    if (h & 0x80)
        a = sPtr(a);
    switch (h & 0x60)
    {
    case 0x00: return a;
    case 0x20: c.r[*r]++; break;
    case 0x40: c.r[*r]--; break;
    }
    a  = (uint16_t)((a & S_PAGE) | ((a + c.r[*r]) & S_IN));
    *r = 0;
    return a;
}
static inline uint16_t S_HOT sEaBra(void)
{
    uint8_t  h = sArg();
    uint16_t a = (uint16_t)((h << 8 | sArg()) & 0x7FFF);
    return h & 0x80 ? sPtr(a) : a;
}
static inline void sCall(uint16_t to)
{
    c.psu = (uint8_t)((c.psu & ~7) | ((c.psu + 1) & 7));
    c.ras[c.psu & 7] = c.pc;
    c.pc = to;
}
static inline void sBack(void)
{
    c.pc  = c.ras[c.psu & 7];
    c.psu = (uint8_t)((c.psu & ~7) | ((c.psu - 1) & 7));
}
static void sSwap(void)
{
    for (int i = 1; i < 4; i++)
    {
        uint8_t v = c.r[i];
        c.r[i] = c.r[i + 3];
        c.r[i + 3] = v;
    }
}
static inline uint8_t sAdd(uint8_t a, uint8_t b)
{
    int k = (c.psl & SL_WC) ? c.psl & SL_C : 0, v = a + b + k;
    c.psl &= (uint8_t)~(SL_C | SL_OVF | SL_IDC);
    if (v > 255)
        c.psl |= SL_C;
    if ((a & 15) + (b & 15) + k > 15)
        c.psl |= SL_IDC;
    if (~(a ^ b) & (a ^ v) & 0x80)
        c.psl |= SL_OVF;
    sCC((uint8_t)v);
    return (uint8_t)v;
}
static inline uint8_t sSub(uint8_t a, uint8_t b)
{
    int k = (c.psl & SL_WC) ? !(c.psl & SL_C) : 0, v = a - b - k;
    c.psl &= (uint8_t)~(SL_C | SL_OVF | SL_IDC);
    if (v >= 0)
        c.psl |= SL_C;
    if ((a & 15) - (b & 15) - k >= 0)
        c.psl |= SL_IDC;
    if ((a ^ b) & (a ^ v) & 0x80)
        c.psl |= SL_OVF;
    sCC((uint8_t)v);
    return (uint8_t)v;
}
static inline void sCom(uint8_t a, uint8_t b)
{
    int d = c.psl & SL_COM ? a - b : (int8_t)a - (int8_t)b;
    c.psl = (uint8_t)((c.psl & ~SL_CC) | (d == 0 ? 0 : d < 0 ? 0x80 : 0x40));
}
static inline void sTurn(uint8_t *r, bool left)
{
    uint8_t was = *r, v, out = left ? was >> 7 : was & 1, in = (c.psl & SL_WC) ? c.psl & SL_C : out;
    v = left ? (uint8_t)(was << 1 | in) : (uint8_t)(was >> 1 | in << 7);
    c.psl &= (uint8_t)~SL_OVF;
    if (c.psl & SL_WC)
        c.psl = (uint8_t)((c.psl & ~(SL_C | SL_IDC)) | out | (v & SL_IDC));
    if ((v ^ was) & 0x80)
        c.psl |= SL_OVF;
    sCC(v);
    *r = v;
}
static inline uint8_t sPsu(void) { return (uint8_t)((c.psu & 0x67) | (S_SENSE ? 0x80 : 0)); }
static inline void sTest(uint8_t v, uint8_t m) { c.psl = (uint8_t)((c.psl & ~SL_CC) | ((v & m) == m ? 0 : 0x80)); }

static void S_HOT s2650Run(int32_t until)
{
    while (c.t < until)
    {
        if (c.halt)
        {
            c.t = until;
            return;
        }
        uint8_t op = sArg();
        int     r  = op & 3, cc = c.psl >> 6;
        uint8_t v;
        switch (op >> 2)
        {
        // The seven that work on a value: with a register, a byte, relative, absolute.
#define S_VALUE(base, DO) \
        case (base) + 1: c.t += 6; v = sArg(); DO; break; \
        case (base) + 2: c.t += 9; v = SGET(sEaRel()); DO; break; \
        case (base) + 3: c.t += 12; { uint16_t a = sEaAbs(&r); v = SGET(a); } DO; break;
        case 0x00: c.t += 6; c.r[0] = c.r[r]; sCC(c.r[0]); break;                                   // LOD
        S_VALUE(0x00, (c.r[r] = v, sCC(v)))
        case 0x08: c.t += 6; c.r[0] ^= c.r[r]; sCC(c.r[0]); break;                                  // EOR
        S_VALUE(0x08, (c.r[r] ^= v, sCC(c.r[r])))
        case 0x10:                                                                                  // AND, HALT
            c.t += 6;
            if (r == 0)
                c.halt = true;
            else
            {
                c.r[0] &= c.r[r];
                sCC(c.r[0]);
            }
            break;
        S_VALUE(0x10, (c.r[r] &= v, sCC(c.r[r])))
        case 0x18: c.t += 6; c.r[0] |= c.r[r]; sCC(c.r[0]); break;                                  // IOR
        S_VALUE(0x18, (c.r[r] |= v, sCC(c.r[r])))
        case 0x20: c.t += 6; c.r[0] = sAdd(c.r[0], c.r[r]); break;                                  // ADD
        S_VALUE(0x20, (c.r[r] = sAdd(c.r[r], v)))
        case 0x28: c.t += 6; c.r[0] = sSub(c.r[0], c.r[r]); break;                                  // SUB
        S_VALUE(0x28, (c.r[r] = sSub(c.r[r], v)))
        case 0x38: c.t += 6; sCom(c.r[0], c.r[r]); break;                                           // COM
        S_VALUE(0x38, (sCom(c.r[r], v)))
        case 0x30:                                                                                  // STR
            c.t += 6;
            if (r != 0)
            {
                c.r[r] = c.r[0];
                sCC(c.r[0]);
            }
            break;
        case 0x32: c.t += 9; { uint16_t a = sEaRel(); SPUT(a, c.r[r]); } break;
        case 0x33: c.t += 12; { uint16_t a = sEaAbs(&r); SPUT(a, c.r[r]); } break;

        case 0x04:                                                                                  // SPSU, SPSL
            c.t += 6;
            if (r == 2)
                c.r[0] = sPsu();
            else if (r == 3)
                c.r[0] = c.psl;
            else
                break;
            sCC(c.r[0]);
            break;
        case 0x24:                                                                                  // LPSU, LPSL
            c.t += 6;
            if (r == 2)
                c.psu = c.r[0] & 0x67;
            else if (r == 3)
            {
                if ((c.psl ^ c.r[0]) & SL_RS)
                    sSwap();
                c.psl = c.r[0];
            }
            break;
        case 0x1D:                                                                                  // CPSU, CPSL, PPSU, PPSL
            c.t += 9;
            v = sArg();
            if (r == 0)
                c.psu &= (uint8_t)~v;
            else if (r == 2)
                c.psu |= v & 0x67;
            else
            {
                uint8_t to = r == 1 ? (uint8_t)(c.psl & ~v) : (uint8_t)(c.psl | v);
                if ((to ^ c.psl) & SL_RS)
                    sSwap();
                c.psl = to;
            }
            break;
        case 0x2D:                                                                                  // TPSU, TPSL
            c.t += 9;
            if (r < 2)
            {
                v = sArg();
                sTest(r == 0 ? sPsu() : c.psl, v);
            }
            break;
        case 0x3D: c.t += 9; v = sArg(); sTest(c.r[r], v); break;                                   // TMI
        case 0x25:                                                                                  // DAR
            c.t += 9;
            v = c.r[r];
            if (!(c.psl & SL_C))
                v = (uint8_t)(v + 0xA0);
            if (!(c.psl & SL_IDC))
                v = (uint8_t)((v & 0xF0) | ((v + 10) & 15));
            c.r[r] = v;
            sCC(v);
            break;
        case 0x14: c.t += 6; sTurn(&c.r[r], false); break;                                          // RRR
        case 0x34: c.t += 6; sTurn(&c.r[r], true); break;                                           // RRL

        case 0x05:                                                                                  // RETC
        case 0x0D:                                                                                  // RETE
            c.t += 9;
            if (r == 3 || r == cc)
            {
                sBack();
                if (op & 0x20)
                    c.psu &= (uint8_t)~0x20;
            }
            break;
        // The branches: whether, then relative and absolute, to go or to call.
#define S_GO_R(IF)      { c.t += 9; if (IF) { uint16_t a = sEaRel(); c.pc = a; } else c.pc = sNext(c.pc); }
#define S_GO_A(IF)      { c.t += 9; if (IF) c.pc = sEaBra(); else c.pc = sNext(sNext(c.pc)); }
#define S_CALL_R(IF)    { c.t += 9; if (IF) { uint16_t a = sEaRel(); sCall(a); } else c.pc = sNext(c.pc); }
#define S_CALL_A(IF)    { c.t += 9; if (IF) { uint16_t a = sEaBra(); sCall(a); } else c.pc = sNext(sNext(c.pc)); }
        case 0x06: S_GO_R(r == 3 || r == cc) break;                                                 // BCT
        case 0x07: S_GO_A(r == 3 || r == cc) break;
        case 0x0E: S_CALL_R(r == 3 || r == cc) break;                                               // BST
        case 0x0F: S_CALL_A(r == 3 || r == cc) break;
        case 0x16: S_GO_R(c.r[r] != 0) break;                                                       // BRN
        case 0x17: S_GO_A(c.r[r] != 0) break;
        case 0x1E: S_CALL_R(c.r[r] != 0) break;                                                     // BSN
        case 0x1F: S_CALL_A(c.r[r] != 0) break;
        case 0x36: c.r[r]++; S_GO_R(c.r[r] != 0) break;                                             // BIR
        case 0x37: c.r[r]++; S_GO_A(c.r[r] != 0) break;
        case 0x3E: c.r[r]--; S_GO_R(c.r[r] != 0) break;                                             // BDR
        case 0x3F: c.r[r]--; S_GO_A(c.r[r] != 0) break;
        case 0x26:                                                                                  // BCFR, ZBRR
            if (r == 3)
            {
                c.t += 9;
                v    = sArg();
                c.pc = sRel(0, 0, v);
            }
            else
                S_GO_R(r != cc)
            break;
        case 0x27:                                                                                  // BCFA, BXA
            if (r == 3)
            {
                c.t += 9;
                uint16_t a = sEaBra();
                c.pc = (uint16_t)((a + c.r[3]) & 0x7FFF);
            }
            else
                S_GO_A(r != cc)
            break;
        case 0x2E:                                                                                  // BSFR, ZBSR
            if (r == 3)
            {
                c.t += 9;
                v = sArg();
                sCall(sRel(0, 0, v));
            }
            else
                S_CALL_R(r != cc)
            break;
        case 0x2F:                                                                                  // BSFA, BSXA
            if (r == 3)
            {
                c.t += 9;
                uint16_t a = sEaBra();
                sCall((uint16_t)((a + c.r[3]) & 0x7FFF));
            }
            else
                S_CALL_A(r != cc)
            break;
        // Its ports: nothing is there.
        case 0x0C: case 0x1C: c.t += 6; c.r[r] = 0xFF; sCC(0xFF); break;                            // REDC, REDD
        case 0x15: c.t += 9; sArg(); c.r[r] = 0xFF; sCC(0xFF); break;                               // REDE
        case 0x35: c.t += 9; sArg(); break;                                                         // WRTE
        case 0x2C: case 0x3C: c.t += 6; break;                                                      // WRTC, WRTD
        default:   c.t += 6; break;
        }
    }
}
