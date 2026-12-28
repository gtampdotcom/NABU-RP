// NabuZxTape.inl - the Spectrum's tapes: .tap and .tzx, from memory. The ROM's loader gets its block at once (tpTrap); a
// loader of a program's own hears the pulses (tpEar), and the turns of its loop that would hear nothing are skipped (tpSkip).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

static const uint8_t *tpImg;                            // NULL: none.
static uint32_t       tpSize, tpAt;                     // tpAt: the next block's place.
static bool           tpTzx, tpPlay, tpQuick = true;
static uint32_t       tpBlocks;                         // That were read (the log's).
static uint32_t       tpLoopAt;
static uint16_t       tpLoops;

// The block that plays.
enum { TP_NONE, TP_PILOT, TP_SYNC1, TP_SYNC2, TP_DATA, TP_PULSES, TP_DIRECT, TP_PAUSE, TP_GENERAL };
static struct
{
    uint8_t        what, bit, last, half;
    uint16_t       pilot, s1, s2, zero, one, pause;
    uint32_t       count, left;                         // Pulses; bytes.
    const uint8_t *p;
} tp;
static struct                                           // Block 19: its symbols are made of pulses of any length.
{
    const uint8_t *pilot, *runs, *data, *sym;           // The two alphabets, the pilot's symbols and their repeats; the one that is played.
    uint32_t       runsLeft, dataLeft;
    uint16_t       again;
    uint8_t        pilotN, dataN, n, at, bits;          // Pulses in a symbol of each, of this one; the next one; bits for a symbol.
} tg;
static bool           tpLevel;
static int64_t        tpHeld;                           // The level lasts till then, once the tape has stopped.
static int64_t        tpEdge;                           // When the level changes next, by tpNow().
static int64_t        tpSkipped;                        // The tape is this far ahead of the machine.

static inline uint16_t tp16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t tp24(const uint8_t *p) { return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16); }

static void tpInsert(const uint8_t *p, uint32_t n)
{
    tpTzx   = n > 10 && memcmp(p, "ZXTape!\x1A", 8) == 0;
    tpImg   = p;
    tpSize  = n;
    tpAt    = tpTzx ? 10 : 0;
    tpPlay  = tpLevel = false;
    tpHeld  = 0;
    tp.what = TP_NONE;
    tpBlocks = tpLoops = 0;
}

// The TZX block at a: its whole length, 0: past the end.
static uint32_t tzLen(uint32_t a)
{
    const uint8_t *p = tpImg + a + 1;
    uint32_t       have = a < tpSize ? tpSize - a - 1 : 0, n;
    if (a >= tpSize)
        return 0;
#define TZ_NEED(k)  if (have < (k)) return 0
    switch (tpImg[a])
    {
        case 0x10: TZ_NEED(4);  n = 4u + tp16(p + 2); break;
        case 0x11: TZ_NEED(18); n = 18u + tp24(p + 15); break;
        case 0x12: n = 4; break;
        case 0x13: TZ_NEED(1);  n = 1u + p[0] * 2u; break;
        case 0x14: TZ_NEED(10); n = 10u + tp24(p + 7); break;
        case 0x15: TZ_NEED(8);  n = 8u + tp24(p + 5); break;
        case 0x20: case 0x23: case 0x24: n = 2; break;
        case 0x22: case 0x25: case 0x27: n = 0; break;
        case 0x26: TZ_NEED(2);  n = 2u + tp16(p) * 2u; break;
        case 0x28: case 0x32: TZ_NEED(2); n = 2u + tp16(p); break;
        case 0x21: case 0x30: TZ_NEED(1); n = 1u + p[0]; break;
        case 0x31: TZ_NEED(2);  n = 2u + p[1]; break;
        case 0x33: TZ_NEED(1);  n = 1u + p[0] * 3u; break;
        case 0x34: n = 8; break;
        case 0x35: TZ_NEED(20); n = 20u + (tp16(p + 16) | ((uint32_t)tp16(p + 18) << 16)); break;
        case 0x5A: n = 9; break;
        default:   TZ_NEED(4);  n = 4u + (tp16(p) | ((uint32_t)tp16(p + 2) << 16)); break;  // (18, 19, 2A, 2B and those to come.)
    }
#undef TZ_NEED
    return n > have ? 0 : n + 1;
}

// The next block with something to hear, or a stop: tpAt is there. False: the tape's end.
static bool tpFind(void)
{
    if (tpImg == NULL)
        return false;
    if (!tpTzx)
        return tpAt + 2 < tpSize;
    for (int guard = 0; guard < 4096; guard++)
    {
        uint32_t n = tzLen(tpAt);
        const uint8_t *p = tpImg + tpAt + 1;
        if (n == 0)
            return false;
        switch (tpImg[tpAt])
        {
            case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x19:
                return true;
            case 0x20:
                return true;
            case 0x24:
                tpLoops  = tp16(p);
                tpLoopAt = tpAt + n;
                break;
            case 0x25:
                if (tpLoops > 1)
                {
                    tpLoops--;
                    tpAt = tpLoopAt;
                    continue;
                }
                break;
            case 0x23:
            {
                int32_t to = (int32_t)tpAt;
                for (int k = (int16_t)tp16(p); k > 0 && to >= 0; k--)
                    to += (int32_t)tzLen((uint32_t)to);
                if (to > (int32_t)tpAt)
                {
                    tpAt = (uint32_t)to;
                    continue;
                }
                break;
            }
            case 0x2A:
                if (zxLocked())                         // "Stop the tape if it is a 48K".
                    return true;
                break;
            default: break;
        }
        tpAt += n;
    }
    return false;
}

// The next block's bytes, if it is as the ROM writes them.
static const uint8_t *tpStandard(uint32_t *n, uint32_t *whole)
{
    while (tpFind())
    {
        const uint8_t *p = tpImg + tpAt;
        if (!tpTzx)
        {
            uint32_t len = tp16(p);
            *whole = len + 2;
            if (len > tpSize - tpAt - 2)
                len = tpSize - tpAt - 2;
            *n = len;
            return p + 2;
        }
        *whole = tzLen(tpAt);
        if (*p == 0x20 && tp16(p + 1) != 0)             // A pause.
        {
            tpAt += *whole;
            continue;
        }
        if (*p == 0x10)
        {
            *n = tp16(p + 3);
            return p + 5;
        }
        if (*p == 0x11 && tp16(p + 7) > 700 && tp16(p + 7) < 1000 && tp16(p + 9) > 1400 && tp16(p + 9) < 2000 && p[13] == 8)
        {
            *n = tp24(p + 16);
            return p + 19;
        }
        return NULL;
    }
    return NULL;
}

// The ROM's LD-BYTES, after its keys' and border's part (056B): the flag wanted is in A', its carry: load, not verify.
static bool tpTrap(void)
{
    uint32_t       n, whole;
    const uint8_t *p;
    if (tpImg == NULL || !tpQuick || tp.what != TP_NONE || (p = tpStandard(&n, &whole)) == NULL)
        return false;
    tpAt += whole;
    tpBlocks++;
    tpPlay = false;
    uint8_t want = z.af2.b.h, x;
    bool    load = (z.af2.b.l & ZF_C) != 0, ok = false;
    x = 0;
    if (n > 0 && p[0] == want)
    {
        uint32_t i = 1;
        x = want;
        ok = true;
        for (; i < n && zDE != 0; i++, zDE--, z.ix.w++)
        {
            x ^= p[i];
            if (load)
                zxPoke(z.ix.w, p[i]);
            else if (zxPeek(z.ix.w) != p[i])
            {
                ok = false;
                break;
            }
        }
        if (ok)
        {
            if (zDE != 0 || i >= n)                     // It ended too soon.
                ok = false;
            else
            {
                x ^= p[i];
                zL = p[i];
                ok = x == 0;
            }
        }
    }
    zH = x;
    zA = x;
    zB = 0xB0;
    zF = ok ? ZF_C | ZF_N : ZF_Z;
    z.pc = 0x05E2;                                      // Its RET.
    return true;
}

// ---------------------------------------------------------------------------
// Its pulses
// ---------------------------------------------------------------------------
static bool tpStart(void)                               // The next block. False: it stops.
{
    if (!tpFind())
        return false;
    const uint8_t *p = tpImg + tpAt, *q = p + 1;
    tp.pilot = 2168; tp.s1 = 667; tp.s2 = 735; tp.zero = 855; tp.one = 1710; tp.pause = 1000; tp.last = 8;
    tp.bit = tp.half = 0;
    tpBlocks++;
    if (!tpTzx)
    {
        tp.left = tp16(p);
        tp.p    = p + 2;
        tpAt   += tp.left + 2;
        if (tp.left > (uint32_t)(tpImg + tpSize - tp.p))
            tp.left = (uint32_t)(tpImg + tpSize - tp.p);
        tp.count = tp.p[0] < 128 ? 8063 : 3223;
        tp.what  = TP_PILOT;
        return true;
    }
    uint8_t what = *p;
    tpAt += tzLen(tpAt);
    switch (what)
    {
        case 0x10:
            tp.pause = tp16(q);
            tp.left  = tp16(q + 2);
            tp.p     = q + 4;
            tp.count = tp.left > 0 && tp.p[0] < 128 ? 8063 : 3223;
            tp.what  = TP_PILOT;
            return true;
        case 0x11:
            tp.pilot = tp16(q); tp.s1 = tp16(q + 2); tp.s2 = tp16(q + 4); tp.zero = tp16(q + 6); tp.one = tp16(q + 8);
            tp.count = tp16(q + 10);
            tp.last  = q[12];
            tp.pause = tp16(q + 13);
            tp.left  = tp24(q + 15);
            tp.p     = q + 18;
            tp.what  = TP_PILOT;
            return true;
        case 0x12:
            tp.pilot = tp16(q);
            tp.count = tp16(q + 2);
            tp.left  = tp.pause = 0;
            tp.s1    = 0;
            tp.what  = TP_PILOT;
            return true;
        case 0x13:
            tp.count = q[0];
            tp.p     = q + 1;
            tp.what  = TP_PULSES;
            return true;
        case 0x14:
            tp.zero = tp16(q); tp.one = tp16(q + 2);
            tp.last  = q[4];
            tp.pause = tp16(q + 5);
            tp.left  = tp24(q + 7);
            tp.p     = q + 10;
            tp.what  = TP_DATA;
            return true;
        case 0x15:
            tp.zero  = tp16(q);
            tp.pause = tp16(q + 2);
            tp.last  = q[4];
            tp.left  = tp24(q + 5);
            tp.p     = q + 8;
            tp.what  = TP_DIRECT;
            return true;
        case 0x19:
        {
            uint32_t have = tp16(q) | ((uint32_t)tp16(q + 2) << 16);
            tp.what = TP_NONE;
            if (have < 14)
                return true;                            // (The next one.)
            uint32_t runs = tp16(q + 6) | ((uint32_t)tp16(q + 8) << 16), data = tp16(q + 12) | ((uint32_t)tp16(q + 14) << 16);
            uint32_t as = q[11] != 0 ? q[11] : 256, ds = q[17] != 0 ? q[17] : 256;
            uint64_t pilotSize = runs > 0 ? as * (1u + 2u * q[10]) : 0, dataSize = data > 0 ? ds * (1u + 2u * q[16]) : 0;
            for (tg.bits = 0; (1u << tg.bits) < ds; tg.bits++)
                ;
            if (14 + pilotSize + (uint64_t)runs * 3 + dataSize + ((uint64_t)data * tg.bits + 7) / 8 > have)
                return true;
            tg.pilot    = q + 18;
            tg.runs     = tg.pilot + pilotSize;
            tg.data     = tg.runs + runs * 3;
            tp.p        = tg.data + dataSize;
            tg.runsLeft = runs;
            tg.dataLeft = data;
            tg.pilotN   = q[10];
            tg.dataN    = q[16];
            tg.sym      = NULL;
            tg.again    = 0;
            for (uint32_t i = 0; i < runs; i++)
                if (tg.runs[i * 3] >= as)
                    return true;
            tp.pause    = tp16(q + 4);
            tp.what     = TP_GENERAL;
            return true;
        }
        case 0x20:
            tp.pause = tp16(q);
            tp.what  = TP_PAUSE;
            return tp.pause != 0;
        default:                                        // 2A.
            return false;
    }
}

// The pulse that comes: how long, after which the level turns (*to: it becomes this; -1 it turns). 0: it stops.
static uint32_t ZX_HOT tpPulse(int *to)
{
    *to = -1;
    for (int guard = 0; guard < 64; guard++)
        switch (tp.what)
        {
            case TP_NONE:
                if (!tpStart())
                    return 0;
                break;
            case TP_PILOT:
                if (tp.count > 0)
                {
                    tp.count--;
                    return tp.pilot;
                }
                tp.what = tp.s1 == 0 && tp.left == 0 ? TP_NONE : TP_SYNC1;
                break;
            case TP_SYNC1: tp.what = TP_SYNC2; return tp.s1;
            case TP_SYNC2: tp.what = TP_DATA; return tp.s2;
            case TP_DATA:
                if (tp.left == 0 || (tp.left == 1 && tp.bit >= tp.last))
                {
                    tp.what = TP_PAUSE;
                    break;
                }
                {
                    uint32_t len = (tp.p[0] << tp.bit) & 0x80 ? tp.one : tp.zero;
                    if (tp.half ^= 1)
                        return len;
                    if (++tp.bit == 8)
                    {
                        tp.bit = 0;
                        tp.p++;
                        tp.left--;
                    }
                    return len;
                }
            case TP_PULSES:
                if (tp.count == 0)
                {
                    tp.what = TP_NONE;
                    break;
                }
                tp.count--;
                tp.p += 2;
                return tp16(tp.p - 2);
            case TP_DIRECT:                             // Its samples: as many as are the same.
            {
                uint32_t len = 0;
                bool     now = tp.left > 0 && ((tp.p[0] << tp.bit) & 0x80);
                tpLevel = now;
                while (tp.left > 0 && !(tp.left == 1 && tp.bit >= tp.last) && (((tp.p[0] << tp.bit) & 0x80) != 0) == now && len < 1000000)
                {
                    len += tp.zero;
                    if (++tp.bit == 8)
                    {
                        tp.bit = 0;
                        tp.p++;
                        tp.left--;
                    }
                }
                if (tp.left == 0 || (tp.left == 1 && tp.bit >= tp.last))
                    tp.what = TP_PAUSE;
                if (len > 0)
                    return len;
                break;
            }
            case TP_GENERAL:
                if (tg.sym != NULL && tg.at < tg.n && tp16(tg.sym + 1 + tg.at * 2) != 0)
                {
                    if (tg.at == 0 && (tg.sym[0] & 3) != 0)     // (It has turned.) 1: it should not have; 2: low, 3: high.
                        tpLevel = (tg.sym[0] & 3) == 1 ? !tpLevel : (tg.sym[0] & 3) == 3;
                    return tp16(tg.sym + 1 + tg.at++ * 2);
                }
                tg.at = 0;
                if (tg.sym != NULL && tg.again > 0)
                    tg.again--;
                else if (tg.runsLeft > 0)
                {
                    tg.sym   = tg.pilot + tg.runs[0] * (1u + 2u * tg.pilotN);
                    tg.n     = tg.pilotN;
                    tg.again = tp16(tg.runs + 1);
                    tg.runs += 3;
                    tg.runsLeft--;
                    if (tg.again == 0)
                        tg.sym = NULL;
                    else
                        tg.again--;
                }
                else if (tg.dataLeft > 0)
                {
                    uint32_t v = 0;
                    for (int i = 0; i < tg.bits; i++)
                    {
                        v = v << 1 | ((tp.p[0] >> (7 - tp.bit)) & 1);
                        if (++tp.bit == 8)
                        {
                            tp.bit = 0;
                            tp.p++;
                        }
                    }
                    const uint8_t *sym = tg.data + v * (1u + 2u * tg.dataN);
                    tg.sym = sym < tpImg + tpSize - (1 + 2 * tg.dataN) ? sym : NULL;
                    tg.n   = tg.dataN;
                    tg.dataLeft--;
                }
                else
                    tp.what = TP_PAUSE;
                break;
            default:                                    // The pause: 1 ms as it ended, then low.
            {
                uint32_t ms = tp.pause;
                tp.what = TP_NONE;
                if (ms == 0)
                    break;
                if (ms > 1)
                {
                    tp.pause = (uint16_t)(ms - 1);
                    tp.what  = TP_PAUSE;
                    if (tp.half != 9)
                    {
                        tp.half = 9;
                        tp.pause = (uint16_t)(ms - 1);
                        *to = 0;
                        return 3500;
                    }
                    tp.what = TP_NONE;
                }
                *to = 0;
                return ms * 3500;
            }
        }
    return 0;
}

static inline int64_t tpNow(void) { return zxTime() + tpSkipped; }

static bool ZX_HOT tpEar(void)                          // The level now.
{
    int64_t now = tpNow();
    static int next = -1;
    while (tpPlay && tpEdge <= now)
    {
        tpLevel = next < 0 ? !tpLevel : next != 0;
        uint32_t len = tpPulse(&next);
        if (len == 0)
        {
            tpPlay = false;
            tpHeld = now + 3500;
            tp.what = TP_NONE;
            next   = -1;
            ZX_LOG("ZX tape: stopped at %u of %u", (unsigned)tpAt, (unsigned)tpSize);
            break;
        }
        tpEdge += len;
    }
    return tpLevel;
}

// A loader waits for an edge: INC B or DEC B, RET Z, LD A n, IN A,(FE), some of RRA, XOR C, AND 20 ..., and a jump back to it.
// What it does with a, the byte it gets, is done here: if it goes back, its turns until the next edge are counted at once.
// (z.pc: after its IN.)
static void ZX_HOT tpSkip(uint16_t pc, uint8_t a)
{
    int      turn = 4 + 11, step, ops = 2;             // (ops: for R.)
    uint16_t top = pc - 2;
    bool     cf = (zF & ZF_C) != 0, zf = false, hop;
    uint8_t  c;
    if (zxPeek((uint16_t)(pc - 2)) != 0xDB)
        return;
    if (zxPeek((uint16_t)(pc - 4)) == 0x3E)
    {
        top   = (uint16_t)(pc - 4);
        turn += 7;
        ops++;
    }
    if (zxPeek((uint16_t)(top - 1)) == 0xC8)
    {
        top--;
        turn += 5;
        ops++;
    }
    else if (zxPeek((uint16_t)(top - 3)) == 0xCA)
    {
        top   = (uint16_t)(top - 3);
        turn += 10;
        ops++;
    }
    c    = zxPeek(--top);
    step = c == 0x04 ? 1 : c == 0x05 ? -1 : 0;
    if (step == 0)
        return;
    for (int i = 0; i < 9; i++)
    {
        uint16_t to;
        c = zxPeek(pc++);
        ops++;
        if (c >= 0xA0 && c < 0xB8 && (c & 7) != 6)      // AND, XOR, OR r.
        {
            uint8_t v = (c & 7) == 7 ? a : *zReg8[c & 7];
            a  = c < 0xA8 ? a & v : c < 0xB0 ? a ^ v : a | v;
            cf = false;
            zf = a == 0;
            turn += 4;
            continue;
        }
        switch (c)
        {
            case 0x00: turn += 4; break;
            case 0x1F: { bool o = a & 1; a = (uint8_t)(a >> 1 | (cf ? 0x80 : 0)); cf = o; turn += 4; break; }
            case 0x17: { bool o = a >> 7; a = (uint8_t)(a << 1 | (cf ? 1 : 0)); cf = o; turn += 4; break; }
            case 0x07: cf = a >> 7; a = (uint8_t)(a << 1 | a >> 7); turn += 4; break;
            case 0x0F: cf = a & 1; a = (uint8_t)(a >> 1 | a << 7); turn += 4; break;
            case 0xE6: a &= zxPeek(pc++); cf = false; zf = a == 0; turn += 7; break;
            case 0xD0: if (!cf) return; turn += 5; break;
            case 0xD8: if (cf) return; turn += 5; break;
            case 0xC0: if (!zf) return; turn += 5; break;
            case 0xC8: if (zf) return; turn += 5; break;
            case 0x18: case 0x20: case 0x28: case 0x30: case 0x38:
                to   = (uint16_t)(pc + 1 + (int8_t)zxPeek(pc));
                pc++;
                hop  = c == 0x18 || (c == 0x20 ? !zf : c == 0x28 ? zf : c == 0x30 ? !cf : cf);
                if (hop && to != top)
                    return;
                turn += hop ? 12 : 7;
                if (hop)
                    goto back;
                break;
            case 0xC3: case 0xC2: case 0xCA: case 0xD2: case 0xDA:
                to   = (uint16_t)(zxPeek(pc) | (zxPeek((uint16_t)(pc + 1)) << 8));
                pc   = (uint16_t)(pc + 2);
                hop  = c == 0xC3 || (c == 0xC2 ? !zf : c == 0xCA ? zf : c == 0xD2 ? !cf : cf);
                if (hop && to != top)
                    return;
                turn += 10;
                if (hop)
                    goto back;
                break;
            default: return;
        }
    }
    return;
back:;
    int64_t wait = tpEdge - tpNow();
    int     n = wait > 0 ? (int)(wait > 100000 ? 100000 / turn : wait / turn) : 0, most = step > 0 ? 255 - zB : zB - 1;
    n = n < most ? n : most;
    if (n > 0)
    {
        zB   = (uint8_t)(zB + n * step);
        z.r  = (uint8_t)(z.r + n * ops);
        tpSkipped += (int64_t)n * turn;
    }
}

// Each IN of the ULA's port: is it a loader that listens? Then the tape plays. (v: the keys.)
static bool ZX_HOT tpIn(uint16_t pc, uint8_t v)
{
    static int64_t was;
    static uint8_t b, many;
    int64_t now = zxTime();
    uint8_t d = (uint8_t)(zB - b);
    if (now - was <= 1000 && (d <= 1 || d == 255))
    {
        if (many < 255)
            many++;
        if (many >= 12 && !tpPlay && tpImg != NULL && !(tpTzx ? tpAt >= tpSize : tpAt + 2 >= tpSize) && many < 250)
        {
            uint16_t p = pc;                            // (Not the ROM's keys, nor a wait for one.)
            if (tpTzx || p > 0x4000 || !tpQuick || (p >= 0x05E3 && p < 0x0605))
            {
                tpEdge = tpNow();
                tpPlay = true;
                tp.what = TP_NONE;
                ZX_LOG("ZX tape: plays from %u of %u", (unsigned)tpAt, (unsigned)tpSize);
            }
        }
    }
    else
        many = 0;
    was = now;
    b   = zB;
    if (!tpPlay)
        return tpLevel;
    if (tpQuick)
    {
        tpSkip(pc, tpEar() ? v : v & 0xBF);
        b = zB;
    }
    return tpEar();
}
