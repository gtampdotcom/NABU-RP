/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSciVm.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - SCI1's machine: the heap, scripts, objects, the byte code (part of NabuSci)
//
//                  As Sierra's interpreter, the scripts are in a heap of 64K and addresses are 16 bits;
//                  the stack is in it too, so that a variable has an address. How a send runs, one
//                  selector after another, follows ScummVM's SCI engine (GPLv2 or later).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define SH_STACK        0x0400
#define SH_STACK_END    0x2400
#define SH_FREE         0x2400
#define SCI_SCRIPTS     64
#ifndef SCI_IMG_SIZE
#define SCI_IMG_SIZE    (256u * 1024u)
#endif
#define SCI_CLASSES     256
#define SCI_XS          128

static uint8_t  *sciHeap;                            // 65536 + 2, from the includer
static SCI_HOT uint16_t sciW(uint16_t a)             { return (uint16_t)(sciHeap[a] | (sciHeap[a + 1] << 8)); }
static SCI_HOT void     sciSetW(uint16_t a, uint16_t v) { sciHeap[a] = (uint8_t)v; sciHeap[a + 1] = (uint8_t)(v >> 8); }

// ---------------------------------------------------------------------------
// The heap. Blocks from SH_FREE: a word of size (even, with itself) | 1 when used. 0: the end.
// ---------------------------------------------------------------------------
// Disposed clones, freed at the next Animate rather than at once: a script may still send to one it has just
// disposed (Quest for Glory 1's mover gets moveDone after its client let it go), as Sierra's interpreter allowed,
// and ScummVM until it collects them. IsObject says no to them meanwhile.
#define SCI_DEAD        32
static uint16_t sciDead[SCI_DEAD];
static int      sciDeadN;

static SCI_HOT void sciHeapInit(void)
{
    sciDeadN = 0;
    memset(sciHeap, 0, 65536 + 2);
    sciSetW(SH_FREE, (uint16_t)(0xFFFE - SH_FREE));
    sciSetW(0xFFFE, 0);
}

static SCI_HOT uint16_t sciAllocH(uint16_t n)       // n bytes, zeroed, 0 if none
{
    uint16_t need = (uint16_t)((n + 3) & ~1u);
    for (uint16_t a = SH_FREE; sciW(a) != 0; )
    {
        uint16_t s = sciW(a) & 0xFFFE;
        if (!(sciW(a) & 1))
        {
            while (sciW((uint16_t)(a + s)) != 0 && !(sciW((uint16_t)(a + s)) & 1))
                s = (uint16_t)(s + sciW((uint16_t)(a + s)));
            sciSetW(a, s);
            if (s >= need)
            {
                if (s - need >= 8)
                {
                    sciSetW((uint16_t)(a + need), (uint16_t)(s - need));
                    s = need;
                }
                sciSetW(a, (uint16_t)(s | 1));
                memset(sciHeap + a + 2, 0, s - 2u);
                return (uint16_t)(a + 2);
            }
        }
        a = (uint16_t)(a + s);
    }
    sciErr = "heap full";
    return 0;
}

static SCI_HOT void sciFreeH(uint16_t p)
{
    if (p >= SH_FREE + 2 && (sciW((uint16_t)(p - 2)) & 1))
        sciSetW((uint16_t)(p - 2), sciW((uint16_t)(p - 2)) & 0xFFFE);
}

static SCI_HOT bool sciIsDead(uint16_t o)
{
    for (int i = 0; i < sciDeadN; i++)
        if (sciDead[i] == o)
            return true;
    return false;
}

static SCI_HOT void sciDeadFlush(void)
{
    for (int i = 0; i < sciDeadN; i++)
    {
        uint16_t c = sciDead[i], b = (uint16_t)(sciV11 ? c : c - 8);
        sciSetW(b, 0);
        sciFreeH(b);
    }
    sciDeadN = 0;
}

static SCI_HOT void sciHeapMerge(void)              // Joins neighbouring free blocks.
{
    for (uint16_t a = SH_FREE; sciW(a) != 0; a = (uint16_t)(a + (sciW(a) & 0xFFFE)))
        if (!(sciW(a) & 1))
        {
            uint16_t sz = sciW(a);
            while (sciW((uint16_t)(a + sz)) != 0 && !(sciW((uint16_t)(a + sz)) & 1))
                sz = (uint16_t)(sz + sciW((uint16_t)(a + sz)));
            sciSetW(a, sz);
        }
}

// The free block that holds [lo, hi), or 0.
static SCI_HOT uint16_t sciFreeAround(uint32_t lo, uint32_t hi)
{
    for (uint16_t a = SH_FREE; sciW(a) != 0; a = (uint16_t)(a + (sciW(a) & 0xFFFE)))
    {
        uint32_t sz = sciW(a) & 0xFFFEu;
        if (a > lo)
            return 0;
        if (lo < a + sz)
            return (!(sciW(a) & 1) && hi <= a + sz) ? a : 0;
    }
    return 0;
}

static SCI_HOT uint16_t sciHeapFree(void)
{
    uint32_t f = 0;
    for (uint16_t a = SH_FREE; sciW(a) != 0; a = (uint16_t)(a + (sciW(a) & 0xFFFE)))
        if (!(sciW(a) & 1))
            f += sciW(a);
    return (uint16_t)(f > 0xFFFF ? 0xFFFF : f);
}

// ---------------------------------------------------------------------------
// Scripts, classes, selectors
// ---------------------------------------------------------------------------
#define SCI_GAPS        40
typedef struct
{
    int16_t  num;
    uint16_t base, size, locals, nlocals, exports, nexports;
    uint32_t img;                                   // Offset of its copy in sciImg.
    uint8_t  ngap;
    uint16_t gapFrom[SCI_GAPS], gapTo[SCI_GAPS];    // Code ranges: heap blocks of others now.
} t_SciScript;
// Code runs from a private copy of each script, so only objects, strings and locals keep
// heap room: Sierra's games expect half the 64K heap free, which whole scripts do not allow.
static uint8_t    *sciImg;
static uint32_t    sciImgSize;
static uint16_t    sciCodeBase = 0xFFFF;            // Cache of the last code lookup.
static const uint8_t *sciCodePtr;
static t_SciScript sciScr[SCI_SCRIPTS];
static int         sciScrN;
static uint16_t    sciClassAddr[SCI_CLASSES];
static uint16_t    sciClassScript[SCI_CLASSES];
static int         sciClassN;
static bool        sciLofsAbs, sciWideExports;
static uint8_t     sciScr0;                         // Where a script's blocks start: 2 in early SCI0 (KQ4), 0.
static uint16_t    sciGlobals;                       // Script 0's locals.

#define SI_CLASS        0x8000
#define SI_CLONE        0x0001

// SCI1.1's objects begin with their header (0x1234, the count of variables, the offsets of the selectors' and
// methods' tables in the script, its script): species, super, -info- and name are 10 bytes further on than SCI0's.
// Its code is not in the heap: the image has it, and the script's base (its heap's) is the code's base too.
#define SCI_OB          (sciV11 ? 10 : 0)
#define SCI_SUPER(o)    sciW((uint16_t)((o) + SCI_OB + 2))
#define SCI_INFO(o)     sciW((uint16_t)((o) + SCI_OB + 4))
#define SCI_ILEN(s)     (sciV11 ? (uint32_t)(s)->gapFrom[0] : (uint32_t)(s)->size)    // The image's length.
static SCI_BIG uint16_t sciClassProp[SCI_CLASSES];  // SCI1.1: where each class's selector table is in its script.

static SCI_HOT t_SciScript *sciScriptOf(uint16_t a)
{
    for (int i = 0; i < sciScrN; i++)
        if (a >= sciScr[i].base && a < sciScr[i].base + sciScr[i].size)
        {
            bool gap = false;                       // Its code went: another may sit there.
            for (int g = 0; g < sciScr[i].ngap; g++)
                if (a >= sciScr[i].gapFrom[g] && a < sciScr[i].gapTo[g])
                    gap = true;
            if (!gap)
                return &sciScr[i];
        }
    return NULL;
}

// The image of the script whose base is cb, as a pointer that pc - cb indexes.
static SCI_HOT const uint8_t *sciCode(uint16_t cb)
{
    if (cb != sciCodeBase)
    {
        sciCodePtr = NULL;
        for (int i = 0; i < sciScrN; i++)
            if (sciScr[i].base == cb)
                sciCodePtr = sciImg + sciScr[i].img;
        if (sciCodePtr == NULL)                     // No such script.
            return NULL;
        sciCodeBase = cb;
    }
    return sciCodePtr;
}

// First fit in the image arena.
static SCI_HOT bool sciImgAlloc(uint32_t len, uint32_t *at)
{
    uint32_t a = 0;
    len = (len + 3) & ~3u;
    for (;;)
    {
        bool moved = false;
        for (int i = 0; i < sciScrN; i++)
        {
            uint32_t f = sciScr[i].img, t = f + ((SCI_ILEN(&sciScr[i]) + 3u) & ~3u);
            if (a < t && a + len > f)
            {
                a = t;
                moved = true;
            }
        }
        if (!moved)
            break;
    }
    if (a + len > sciImgSize)
        return false;
    *at = a;
    return true;
}

static SCI_HOT t_SciScript *sciScriptNum(int n)
{
    for (int i = 0; i < sciScrN; i++)
        if (sciScr[i].num == n)
            return &sciScr[i];
    return NULL;
}

static t_SciScript *sciScriptLoad(int n);
static bool sciLoadTrace;

static uint16_t sciClass(int n);

// SCI1.1: the selector tables of a script's classes, from its heap resource.
static void sciClassProps11(const t_SciScript *s)
{
    uint32_t hl;
    const uint8_t *h = sciLoad(SR_HEAP, s->num, &hl);
    if (h == NULL || hl < 4)
        return;
    for (uint32_t o = 4 + 2u * sciLe16(h + 2); o + 18 <= hl && sciLe16(h + o) == 0x1234 && sciLe16(h + o + 2) >= 9; o += 2u * sciLe16(h + o + 2))
        if ((sciLe16(h + o + 14) & SI_CLASS) && sciLe16(h + o + 10) < SCI_CLASSES)
            sciClassProp[sciLe16(h + o + 10)] = sciLe16(h + o + 4);
}

// SCI1.1: the script resource is the code, to the image; the heap resource (locals, objects, strings, then
// the relocations) to a block of the heap.
static t_SciScript *sciScriptLoad11(int n)
{
    uint32_t slen, hlen, img;
    uint8_t *r = sciLoad(SR_SCRIPT, n, &slen);
    if (r == NULL || sciScrN >= SCI_SCRIPTS || slen > 0xFFFF)
    {
        sciErr = r == NULL ? "script resource missing" : "too many scripts";
        return NULL;
    }
    if (!sciImgAlloc(slen, &img))
    {
        sciErr = "script image area full";
        return NULL;
    }
    memcpy(sciImg + img, r, slen);
    const uint8_t *h = sciLoad(SR_HEAP, n, &hlen);
    if (h == NULL || hlen < 4 || hlen > 0xC000)
    {
        sciErr = "heap resource missing";
        return NULL;
    }
    uint16_t base = sciAllocH((uint16_t)hlen);
    if (base == 0)
    {
#ifdef SCI_TRACE
        if (sciLoadTrace) printf("[script %d heap %04X: heap full]\n", n, (unsigned)hlen);
#endif
        return NULL;
    }
    memcpy(sciHeap + base, h, hlen);
    t_SciScript *s = &sciScr[sciScrN++];
    memset(s, 0, sizeof(*s));
    s->num = (int16_t)n; s->base = base; s->size = (uint16_t)hlen; s->img = img; s->gapFrom[0] = (uint16_t)slen;
    s->nexports = sciLe16(sciImg + img + 6);
    s->exports  = 8;                                // in the image
    s->nlocals  = sciW((uint16_t)(base + 2));
    s->locals   = (uint16_t)(base + 4);
    if (n == 0)
        sciGlobals = s->locals;
    uint16_t rt = sciW(base);                       // The relocations: words of the heap that are offsets in it.
    if (rt + 2u <= hlen)
        for (uint16_t i = 0, cnt = sciW((uint16_t)(base + rt)); i < cnt && rt + 4u + 2u * i <= hlen; i++)
        {
            uint16_t off = sciW((uint16_t)(base + rt + 2 + 2 * i));
            if (off + 2u <= rt)
                sciSetW((uint16_t)(base + off), (uint16_t)(sciW((uint16_t)(base + off)) + base));
        }
    uint16_t first = (uint16_t)(base + 4 + 2 * s->nlocals), end = (uint16_t)(base + hlen);
#ifdef SCI_TRACE
    if (sciLoadTrace)
        printf("[load script %d heap %04X size %04X code %05X]\n", n, (unsigned)base, (unsigned)hlen, (unsigned)slen);
#endif
    // Classes: their places, and -propDict- made the class's own (Obj's isMemberOf compares them), as ScummVM.
    for (uint16_t o = first; o + 18u <= end && sciW(o) == 0x1234 && sciW((uint16_t)(o + 2)) >= 9; o = (uint16_t)(o + 2 * sciW((uint16_t)(o + 2))))
    {
        uint16_t sp = sciW((uint16_t)(o + 10));
        if ((SCI_INFO(o) & SI_CLASS) && sp < SCI_CLASSES)
        {
            sciClassAddr[sp] = o;
            sciClassProp[sp] = sciW((uint16_t)(o + 4));
            sciSetW((uint16_t)(o + 4), o);
        }
    }
#ifdef SCI_DBG11
    { char m[120]; int nc = 0, no = 0; uint16_t lo = 0;
      for (uint16_t o = first; o + 18u <= end && sciW(o) == 0x1234 && sciW((uint16_t)(o + 2)) >= 9; o = (uint16_t)(o + 2 * sciW((uint16_t)(o + 2)))) { no++; nc += (SCI_INFO(o) & SI_CLASS) != 0; lo = o; }
      snprintf(m, sizeof(m), "load %d base %04X heap %u code %u objs %d classes %d first %04X(%04X) last %04X", n, base, (unsigned)hlen, (unsigned)slen, no, nc, first, sciW(first), lo); sciHostLog(m); }
#endif
    sciCodeBase = 0xFFFF;
    for (uint16_t o = first; o + 18u <= end && sciW(o) == 0x1234 && sciW((uint16_t)(o + 2)) >= 9; o = (uint16_t)(o + 2 * sciW((uint16_t)(o + 2))))
    {
        uint16_t su = sciW((uint16_t)(o + 12));
        sciSetW((uint16_t)(o + 8), (uint16_t)n);    // -classScript-
        su = su == 0xFFFF ? 0 : sciClass(su);
        sciSetW((uint16_t)(o + 12), su);
        if (!(SCI_INFO(o) & SI_CLASS))
            sciSetW((uint16_t)(o + 4), su ? sciW((uint16_t)(su + 4)) : 0);
    }
    return sciScriptNum(n);
}

static SCI_HOT uint16_t sciClass(int n)
{
    if (n < 0 || n >= sciClassN)
        return 0;
    if (sciClassAddr[n] == 0 && sciScriptLoad(sciClassScript[n]) == NULL)
    {
        char msg[80];
        snprintf(msg, sizeof(msg), "class %d: script %d: %s", n, sciClassScript[n], sciErr ? sciErr : "?");
        sciHostLog(msg);
    }
    return sciClassAddr[n];
}

static SCI_HOT t_SciScript *sciScriptLoad(int n)
{
    t_SciScript *s = sciScriptNum(n);
    if (s)
        return s;
    if (sciV11)
        return sciScriptLoad11(n);
    uint32_t len;
    uint8_t *r = sciLoad(SR_SCRIPT, n, &len);
    if (r == NULL || sciScrN >= SCI_SCRIPTS || len > 0xF000)
    {
        sciErr = r == NULL ? "script resource missing" : "too many scripts";
        return NULL;
    }
    uint32_t img;
    if (!sciImgAlloc(len, &img))
    {
        sciErr = "script image area full";
        return NULL;
    }
    // Code runs from the image, so code blocks (2) need no heap room. The rest goes to the heap
    // in pieces: piece 0 has the usual block header before the script, each later piece has its
    // header in the last word of the code before it. Code ranges may lie over others' blocks.
    uint16_t gf[SCI_GAPS], gt[SCI_GAPS];
    int      ng = 0;
    for (uint32_t at = sciScr0; at + 4 <= len; )
    {
        uint16_t type = sciLe16(r + at), size = sciLe16(r + at + 2);
        if (type == 0 || size < 4 || at + size > len)
            break;
        uint32_t e = at + size;
        if (type == 2 && size >= 16 && !(size & 1) && !(at & 1) && at > 0)
        {
            if (ng && gt[ng - 1] + 2u == at)
                gt[ng - 1] = (uint16_t)(e - 2);
            else if (ng < SCI_GAPS)
            {
                gf[ng] = (uint16_t)at;
                gt[ng] = (uint16_t)(e - 2);
                ng++;
            }
        }
        at += size;
    }
#define SCI_PLO(k) ((k) == 0 ? -2 : (int32_t)gt[(k) - 1])
#define SCI_PHI(k) ((k) < ng ? (int32_t)gf[k] : (int32_t)((len + 1) & ~1u))
    sciHeapMerge();
    int32_t base = 0;
    for (uint16_t a = SH_FREE; sciW(a) != 0 && !base; a = (uint16_t)(a + (sciW(a) & 0xFFFE)))
    {
        if (sciW(a) & 1)
            continue;
        for (int k = 0; k <= ng && !base; k++)
        {
            int32_t b = (int32_t)a - SCI_PLO(k);
            if (b < SH_FREE + 2 || b + SCI_PHI(ng) > 0xFFFE || (b & 1))
                continue;
            bool ok = true;
            for (int j = 0; j <= ng && ok; j++)
                ok = sciFreeAround((uint32_t)(b + SCI_PLO(j)), (uint32_t)(b + SCI_PHI(j))) != 0;
            if (ok)
                base = b;
        }
    }
    if (base == 0)
    {
        sciErr = "heap full";
#ifdef SCI_TRACE
        if (sciLoadTrace) printf("[script %d size %04X: heap full]\n", n, (unsigned)len);
#endif
        return NULL;
    }
    for (int j = 0; j <= ng; j++)
    {
        uint32_t l = (uint32_t)(base + SCI_PLO(j)), h = (uint32_t)(base + SCI_PHI(j));
        uint16_t a = sciFreeAround(l, h);
        uint32_t fend = a + (sciW(a) & 0xFFFEu);
        if (l > a)
            sciSetW(a, (uint16_t)(l - a));
        sciSetW((uint16_t)l, (uint16_t)((h - l) | 1));
        if (h < fend)
            sciSetW((uint16_t)h, (uint16_t)(fend - h));
    }
    // Relocate in the image, then copy the pieces to the heap.
    uint8_t *P = sciImg + img;
    r = sciLoad(SR_SCRIPT, n, &len);
    memcpy(P, r, len);
    s = &sciScr[sciScrN++];
    memset(s, 0, sizeof(*s));
#ifdef SCI_TRACE
    if (sciLoadTrace)
    {
        unsigned by[16] = { 0 };
        for (uint32_t at = sciScr0; at + 4 <= len; )
        {
            uint16_t ty = sciLe16(P + at), sz = sciLe16(P + at + 2);
            if (ty == 0 || sz < 4) break;
            by[ty & 15] += sz;
            at += sz;
        }
        printf("[load script %d at %04X size %04X pieces %d: obj %u code %u str %u said %u class %u exp %u reloc %u loc %u syn %u]\n",
               n, (unsigned)base, (unsigned)len, ng + 1, by[1], by[2], by[5], by[4], by[6], by[7], by[8], by[10], by[9]);
    }
#endif
    s->num = (int16_t)n; s->base = (uint16_t)base; s->size = (uint16_t)len; s->img = img;
    uint16_t objs[160];
    int      nobj = 0;
    if (sciScr0 && sciLe16(P) && sciLe16(P) < 0x2000)  // Early SCI0: the locals, as many as the word in front says.
    {
        s->nlocals = sciLe16(P);
        s->locals  = sciAllocH((uint16_t)(2 * s->nlocals));
        if (s->locals == 0)
            s->nlocals = 0;
    }
    for (uint32_t at = sciScr0; at + 4 <= len; )
    {
        uint16_t b = (uint16_t)(base + at);
        uint16_t type = sciLe16(P + at), size = sciLe16(P + at + 2);
        if (type == 0 || size < 4)
            break;
        if ((type == 1 || type == 6) && nobj < 160)
        {
            uint16_t o = (uint16_t)(b + 12);
            objs[nobj++] = o;
            if (type == 6 && sciLe16(P + at + 12) < SCI_CLASSES)
                sciClassAddr[sciLe16(P + at + 12)] = o;
        }
        else if (type == 7)
        {
            s->nexports = sciLe16(P + at + 4);
            s->exports  = (uint16_t)(b + 6);
        }
        else if (type == 10)
        {
            s->locals  = (uint16_t)(b + 4);
            s->nlocals = (uint16_t)(size / 2 - 2);
        }
        else if (type == 8)
        {
            int      cnt = sciLe16(P + at + 4);
            uint32_t e = at + 6;
            if (cnt && sciLe16(P + e) == 0)
                e += 2;
            for (int i = 0; i < cnt && e + 2 <= len; i++, e += 2)
            {
                uint16_t off = sciLe16(P + e);
                if (off + 2u <= len)
                {
                    uint16_t v = (uint16_t)(sciLe16(P + off) + base);
                    P[off] = (uint8_t)v;
                    P[off + 1] = (uint8_t)(v >> 8);
                }
            }
        }
        at += size;
    }
    if (n == 0)
        sciGlobals = s->locals;
    for (int j = 0; j <= ng; j++)
    {
        uint32_t l = (uint32_t)(SCI_PLO(j) + 2), h = (uint32_t)SCI_PHI(j);
        if (h > len)
        {
            sciHeap[base + len] = 0;
            h = len;
        }
        if (h > l)
            memcpy(sciHeap + base + l, P + l, h - l);
    }
    for (int g = 0; g < ng; g++)
    {
        s->gapFrom[g] = (uint16_t)(base + gf[g]);
        s->gapTo[g] = (uint16_t)(base + gt[g]);
    }
    s->ngap = (uint8_t)ng;
#undef SCI_PLO
#undef SCI_PHI
    sciCodeBase = 0xFFFF;
    for (int i = 0; i < nobj; i++)
    {
        uint16_t o = objs[i];
        uint16_t sp = sciW(o), su = sciW((uint16_t)(o + 2));
        sciSetW(o, sciClass(sp));
        sciSetW((uint16_t)(o + 2), su == 0xFFFF ? 0 : sciClass(su));
    }
    return sciScriptNum(n);         // Others may have been loaded meanwhile.
}

static SCI_HOT void sciScriptDispose(int n)
{
    t_SciScript *s = sciScriptNum(n);
    if (s == NULL || n == 0)
        return;
    for (int i = 0; i < sciClassN; i++)
        if (sciClassAddr[i] && sciScriptOf(sciClassAddr[i]) == s)
            sciClassAddr[i] = 0;
    sciFreeH(s->base);
    for (int g = 0; g < s->ngap; g++)
        sciFreeH((uint16_t)(s->gapTo[g] + 2));
    if (sciScr0 && s->locals)                       // Early SCI0's locals, apart.
        sciFreeH(s->locals);
    *s = sciScr[--sciScrN];
    sciCodeBase = 0xFFFF;
}

static SCI_HOT uint16_t sciExport(t_SciScript *s, int i)
{
    if (s == NULL || i >= s->nexports)
        return 0;
    if (sciV11)                                     // An offset in the code, or in the heap (objects).
    {
        uint16_t o = sciLe16(sciImg + s->img + 8 + 2 * i);
        return o ? (uint16_t)(s->base + o) : 0;
    }
    uint16_t off = sciW((uint16_t)(s->exports + 2 * (sciWideExports ? 2 * i : i)));
    return off ? (uint16_t)(s->base + off) : 0;
}

static SCI_HOT bool sciIsObj(uint16_t o)
{
    if (sciV11)
        return o >= SH_FREE + 2 && o < 0xFFE0 && !(o & 1) && sciW(o) == 0x1234;
    return o >= SH_FREE + 8 && o < 0xFFF0 && sciW((uint16_t)(o - 8)) == 0x1234;
}

static SCI_HOT int sciVarCount(uint16_t o) { return sciW((uint16_t)(sciV11 ? o + 2 : o - 2)); }

// The address of selector sel in o, or 0 when it is not one of its variables.
static SCI_HOT uint16_t sciVarAddr(uint16_t o, int sel)
{
    if (!sciIsObj(o))
        return 0;
    uint16_t sp = o;                                // Its class has the selectors' numbers.
    for (int d = 0; d < 32 && sciIsObj(sp) && !(SCI_INFO(sp) & SI_CLASS); d++)
        sp = SCI_SUPER(sp);
    if (!sciIsObj(sp))
        return 0;
    if (sciV11)                                     // The class's table is in its script.
    {
        uint16_t cn = sciW((uint16_t)(sp + 10));
        t_SciScript *cs = cn < SCI_CLASSES ? sciScriptNum((int16_t)sciW((uint16_t)(sp + 8))) : NULL;
        if (cs == NULL)
            return 0;
        int n = sciVarCount(sp), m = sciVarCount(o);
        uint32_t at = sciClassProp[cn];
        const uint8_t *ids = sciImg + cs->img + at;
        for (int i = 0; i < n && i < m && at + 2u * i + 2 <= SCI_ILEN(cs); i++)
            if (sciLe16(ids + 2 * i) == sel)
                return (uint16_t)(o + 2 * i);
        return 0;
    }
    int n = sciVarCount(sp), m = sciVarCount(o);
    uint16_t ids = (uint16_t)(sp + 2 * n);
    for (int i = 0; i < n && i < m; i++)
        if (sciW((uint16_t)(ids + 2 * i)) == sel)
            return (uint16_t)(o + 2 * i);
    return 0;
}

// The code of method sel for o, or 0.
static t_SciScript *sciMethodScript;               // Whose code sciMethod found.
static SCI_HOT uint16_t sciMethod(uint16_t o, int sel)
{
    for (int depth = 0; sciV11 && sciIsObj(o) && depth < 32; depth++, o = SCI_SUPER(o))
    {
        t_SciScript *s = sciScriptNum((int16_t)sciW((uint16_t)(o + 8)));
        uint32_t at = sciW((uint16_t)(o + 6));
        if (s == NULL || at + 2 > SCI_ILEN(s))
            continue;
        const uint8_t *m = sciImg + s->img + at;
        for (int i = 0, cnt = sciLe16(m); i < cnt && at + 6u + 4u * i <= SCI_ILEN(s); i++)
            if (sciLe16(m + 2 + 4 * i) == sel)
            {
                sciMethodScript = s;
                return (uint16_t)(s->base + sciLe16(m + 4 + 4 * i));
            }
    }
    for (int depth = 0; !sciV11 && sciIsObj(o) && depth < 32; depth++)
    {
        uint16_t m = (uint16_t)(o + sciW((uint16_t)(o - 4)) - 2);
        int      cnt = sciW(m);
        for (int i = 0; i < cnt && i < 256; i++)
        {
            if (sciW((uint16_t)(m + 2 + 2 * i)) == sel)
            {
                t_SciScript *s = sciScriptOf(m);
                sciMethodScript = s;
                return s ? (uint16_t)(s->base + sciW((uint16_t)(m + 4 + 2 * cnt + 2 * i))) : 0;
            }
        }
        o = sciW((uint16_t)(o + 2));
    }
    return 0;
}

// Selector names of SCI1.1 games that ship without vocab 997 (Laura Bow 2), as ScummVM's
// static_selectors.cpp lists them: SCI0 names from 0, SCI1 from 83, SCI1.1 from 98, then remaps.
static const char * const sciSelStatic[] = {
    "y", "x", "view", "loop", "cel", "underBits", "nsTop", "nsLeft", "nsBottom", "nsRight",
    "lsTop", "lsLeft", "lsBottom", "lsRight", "signal", "illegalBits", "brTop", "brLeft", "brBottom", "brRight",
    "name", "key", "time", "text", "elements", "color", "back", "mode", "style", "state",
    "font", "type", "window", "cursor", "max", "mark", "who", "message", "edit", "play",
    "number", "nodePtr", "client", "dx", "dy", "b-moveCnt", "b-i1", "b-i2", "b-di", "b-xAxis",
    "b-incr", "xStep", "yStep", "moveSpeed", "cantBeHere", "heading", "mover", "doit", "isBlocked", "looper",
    "priority", "modifiers", "replay", "setPri", "at", "next", "done", "width", "wordFail", "syntaxFail",
    "semanticFail", "pragmaFail", "said", "claimed", "value", "save", "restore", "title", "button", "icon",
    "draw", "delete", "z",
    "parseLang", "printLang", "subtitleLang", "size", "points", "palette", "dataInc", "handle", "min", "sec",
    "frame", "vol", "pri", "perform", "moveDone",
    "topString", "flags", "quitGame", "restart", "hide", "scaleSignal", "scaleX", "scaleY", "maxScale", "vanishingX",
    "vanishingY",
};

// xLast and yLast follow illegalBits (15) in the Actor class of script 998 (ScummVM's
// findSpecificSelectors); read straight from the resources so nothing gets loaded.
static int sciSelActor(int next)
{
    uint32_t hl, cl;
    uint8_t *h = sciLoad(SR_HEAP, 998, &hl);
    if (h == NULL || hl < 4)
        return -1;
    uint32_t o = 4 + 2u * sciLe16(h + 2);
    for (; o + 18 <= hl && sciLe16(h + o) == 0x1234; )
    {
        int vc = sciLe16(h + o + 2), nm = sciLe16(h + o + 16), pd = sciLe16(h + o + 4);
        if (vc <= 0)
            break;
        if (nm > 0 && (uint32_t)nm + 6 <= hl && memcmp(h + nm, "Actor", 6) == 0)
        {
            uint8_t *c = sciLoad(SR_SCRIPT, 998, &cl);     // may evict the heap resource: done with it
            if (c == NULL)
                return -1;
            for (int i = 0; i + next < vc && (uint32_t)pd + 2u * (i + next) + 2 <= cl; i++)
                if (sciLe16(c + pd + 2 * i) == 15)
                    return sciLe16(c + pd + 2 * (i + next));
            return -1;
        }
        o += 2u * vc;
    }
    return -1;
}

static SCI_HOT int sciSelFind(const char *name)
{
    uint32_t len;
    uint8_t *v = sciLoad(SR_VOCAB, 997, &len);
    if (v == NULL)
    {
        if (!sciV11)
            return -1;
        if (strcmp(name, "xLast") == 0 || strcmp(name, "yLast") == 0)
            return sciSelActor(name[0] == 'x' ? 1 : 2);
        for (int i = 0; i < (int)(sizeof(sciSelStatic) / sizeof(sciSelStatic[0])); i++)
            if (strcmp(sciSelStatic[i], name) == 0)
                return i;
        return -1;
    }
    int cnt = sciLe16(v) + 1, nl = (int)strlen(name);
    for (int i = 0; i < cnt; i++)
    {
        int off = sciLe16(v + 2 + 2 * i), l = sciLe16(v + off);
        if (l == nl && memcmp(v + off + 2, name, (size_t)l) == 0)
            return sciScr0 ? 2 * i : i;             // Early SCI0 numbers its selectors in twos.
    }
    return -1;
}

static SCI_HOT const char *sciSelName(int sel, char *buf)
{
    uint32_t len;
    uint8_t *v = sciLoad(SR_VOCAB, 997, &len);
    buf[0] = 0;
    if (sciScr0)
        sel /= 2;
    if (v == NULL && sciV11 && sel >= 0 && sel < (int)(sizeof(sciSelStatic) / sizeof(sciSelStatic[0])))
        return sciSelStatic[sel];
    if (v == NULL || sel < 0 || sel > sciLe16(v))
        return buf;
    int off = sciLe16(v + 2 + 2 * sel), l = sciLe16(v + off);
    if (l > 30) l = 30;
    memcpy(buf, v + off + 2, (size_t)l);
    buf[l] = 0;
    return buf;
}

static SCI_HOT const char *sciObjName(uint16_t o)
{
    if (!sciIsObj(o))
        return "?";
    uint16_t n = sciW((uint16_t)(o + SCI_OB + 6));
    return n ? (const char *)sciHeap + n : "?";
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
enum { XS_CALL, XS_VAR };
typedef struct
{
    uint16_t objp, sendp, pc, sp, fp, argp, varAddr, locals, codeBase;
    int16_t  argc;
    uint8_t  type, carry;
    int16_t  sel;
} t_SciXs;

static t_SciXs   sciXs[SCI_XS];
static int       sciXsN, sciXsBase;
static uint16_t  sciAcc, sciPrev;
static int       sciRest;
static bool      sciYield, sciHalt;
static int       sciAbort;                          // 1: restart, 2: restore; sciService() acts on it.
static uint32_t  sciSteps;
static int       sciDepth;                          // Machines inside kernel calls.
#ifdef SCI_TRACE
static bool      sciTrace;
#endif

static uint16_t sciKernel(int n, int argc, uint16_t argp);

// Code addresses may lie in a range given back to the heap, so the caller names the script.
static SCI_HOT void sciFrameScript(t_SciXs *x, t_SciScript *s)
{
    x->locals   = s ? s->locals : 0;
    x->codeBase = s ? s->base : 0;
}

static SCI_HOT t_SciXs *sciPush(void)
{
    if (sciXsN >= SCI_XS)
    {
        sciErr = "exec stack full";
        sciHalt = true;
        return &sciXs[SCI_XS - 1];
    }
    t_SciXs *x = &sciXs[sciXsN++];
    memset(x, 0, sizeof(*x));
    return x;
}

static SCI_HOT void sciVarsel(void)
{
    while (sciXsN > sciXsBase && sciXs[sciXsN - 1].type == XS_VAR)
    {
        t_SciXs *x = &sciXs[sciXsN - 1];
        if (x->argc)
            sciSetW(x->varAddr, sciW((uint16_t)(x->argp + 2)));
        else
            sciAcc = sciW(x->varAddr);
        sciXsN--;
    }
}

// The selectors in argp..: frames, the first on top, as ScummVM's send_selector.
static SCI_HOT void sciSend(uint16_t sendObj, uint16_t workObj, uint16_t sp, int framesize, uint16_t argp)
{
    int  insert = sciXsN;
    bool carry = false;
    while (framesize > 0)
    {
        int sel = sciW(argp), argc = sciW((uint16_t)(argp + 2));
        if (sciScr0)                                // Early SCI0: the low bit says read or write.
            sel &= ~1;
        argp += 2;
        uint16_t var = sciVarAddr(sendObj, sel), code = 0;
        t_SciScript *codeScr = NULL;
        if (!var)
            code = sciMethod(sendObj, sel);
            codeScr = sciMethodScript;
#ifdef SCI_TRACE
        if (sciTrace)
        {
            char n[32];
            printf("%*s%s %s(%04X %s) argc %d%s", sciXsN, "", var ? "var" : "send", sciSelName(sel, n), sendObj, sciObjName(sendObj), argc, var ? "" : "\n");
            if (var) printf(" = %04X\n", argc ? sciW((uint16_t)(argp + 2)) : sciW(var));
        }
#endif
        if (!var && !code)
        {
            static char msg[160];
            char n[32];
            t_SciScript *cs = NULL;
            for (int k = 0; sciXsN && k < sciScrN; k++)
                if (sciScr[k].base == sciXs[sciXsN - 1].codeBase)
                    cs = &sciScr[k];
            int ml = snprintf(msg, sizeof(msg), "send to %s of %s (%04X) in script %d at %04X:", sciSelName(sel, n), sciObjName(sendObj), sendObj,
                              cs ? cs->num : -1, cs ? (unsigned)(sciXs[sciXsN - 1].pc - cs->base) : 0u);
            for (uint16_t o = SCI_SUPER(sendObj), d = 0; d < 6 && ml < (int)sizeof(msg) - 12; d++, o = SCI_SUPER(o))
                ml += snprintf(msg + ml, sizeof(msg) - (size_t)ml, " %s", sciIsObj(o) ? sciObjName(o) : "-");
            sciErr = msg;
            sciHalt = true;
            return;
        }
        if (sciXsN >= SCI_XS)
        {
            sciErr = "exec stack full";
            sciHalt = true;
            return;
        }
        memmove(&sciXs[insert + 1], &sciXs[insert], sizeof(t_SciXs) * (size_t)(sciXsN - insert));
        sciXsN++;
        t_SciXs *x = &sciXs[insert];
        memset(x, 0, sizeof(*x));
        x->objp = workObj; x->sendp = sendObj; x->argc = (int16_t)argc; x->argp = argp; x->sel = (int16_t)sel;
        if (var)
        {
            x->type = XS_VAR;
            x->varAddr = var;
        }
        else
        {
            x->type = XS_CALL;
            x->pc = code;
            x->sp = x->fp = sp;
            x->carry = carry;
            carry = true;
            sciFrameScript(x, codeScr);
        }
        framesize -= 2 + argc;
        argp += (uint16_t)(2 * (argc + 1));
    }
    sciVarsel();
}

static SCI_HOT void sciCallExport(int script, int pub, uint16_t sp, uint16_t obj, int argc, uint16_t argp)
{
    t_SciScript *s = sciScriptLoad(script);
    uint16_t pc = sciExport(s, pub);
    if (!pc)
    {
        sciErr = "no export";
        sciHalt = true;
        return;
    }
    t_SciXs *x = sciPush();
    x->type = XS_CALL; x->objp = x->sendp = obj; x->sp = x->fp = sp; x->argc = (int16_t)argc; x->argp = argp; x->pc = pc;
    sciFrameScript(x, s);
}

static SCI_HOT uint16_t sciVarBase(t_SciXs *x, int type)
{
    return type == 0 ? sciGlobals : type == 1 ? x->locals : type == 2 ? x->fp : x->argp;
}

#define SPUSH(v)    do { sciSetW(x->sp, (uint16_t)(v)); x->sp += 2; } while (0)
#define SPOP()      (x->sp -= 2, sciW(x->sp))

// Runs until the frames at the start are done, a yield, or an error.
static uint32_t sciRunSteps;                        // Since the frame began.

// A send a kernel call asks for, made when it returns, as if the script had made it next: a method that
// waits for keys (a dialog) can then give frames back. The script sees the kernel call's value after it.
static int      sciPendSel = -1, sciPendN, sciRetAccAt = -1;
static uint16_t sciPendObj, sciPendArg[2], sciRetAcc;
static bool     sciKRetry;                          // The kernel call is made again when the scripts go on.

static SCI_HOT void sciDefer(uint16_t o, int sel, int argc, const uint16_t *args)
{
    if (!o || sel < 0 || argc > 2)
        return;
    sciPendObj = o; sciPendSel = sel; sciPendN = argc;
    for (int i = 0; i < argc; i++)
        sciPendArg[i] = args[i];
}

static SCI_HOT void sciRun(void)
{
    int16_t op[4];
    while (!sciHalt && !sciYield && !sciAbort)
    {
        if (sciXsN <= sciXsBase)
            return;
        t_SciXs *x = &sciXs[sciXsN - 1];
        uint16_t pc = x->pc, cb = x->codeBase, ipc = pc;
        const uint8_t *C = sciCode(cb);
        if (C == NULL)
        {
            sciHalt = true;
            sciErr = "code of a script that is gone";
            return;
        }
#define CB(a)  (C[(uint16_t)((a) - cb)])
#define CW(a)  ((uint16_t)(CB(a) | (CB((a) + 1) << 8)))
        uint8_t  ext = CB(pc), opc = ext >> 1;
        pc++;
        bool     b = ext & 1;
        sciSteps++;
        if (++sciRunSteps > 30000000u)                  // A script that never yields: stopped, and where it was said.
        {
            static char msg[160];
            int len = snprintf(msg, sizeof(msg), "no end to script");
            for (int f = sciXsN - 1; f >= 0 && f >= sciXsN - 8 && len < (int)sizeof(msg) - 16; f--)   // Its frames, the last first.
            {
                uint16_t fb = sciXs[f].codeBase, fp = f == sciXsN - 1 ? (uint16_t)(pc - 1) : sciXs[f].pc;
                int      num = -1;
                for (int k = 0; k < sciScrN; k++)
                    if (sciScr[k].base == fb)
                        num = sciScr[k].num;
                len += snprintf(msg + len, sizeof(msg) - (size_t)len, " %d:%04X", num, (unsigned)(uint16_t)(fp - fb));
            }
            sciErr  = msg;
            sciHalt = true;
            return;
        }
        // Operands
        memset(op, 0, sizeof(op));
        switch (opc)
        {
        case 0x17: case 0x18: case 0x19: case 0x1A: case 0x1C: case 0x2C:
            op[0] = b ? (int8_t)CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2; break;
        case 0x39: case 0x3A:
            if (sciLofsAbs) { op[0] = b ? CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2; }
            else            { op[0] = b ? (int8_t)CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2; }
            break;
        case 0x1F: case 0x28:
            op[0] = b ? CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2; break;
        case 0x20:
            op[0] = b ? (int8_t)CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2; op[1] = CB(pc++); break;
        case 0x21: case 0x22: case 0x2B:
            op[0] = b ? CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2; op[1] = CB(pc++); break;
        case 0x23:
            op[0] = b ? CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2;
            op[1] = b ? (int8_t)CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2;
            op[2] = CB(pc++); break;
        case 0x25: case 0x2A:
            op[0] = CB(pc++); break;
        case 0x2D:
            op[0] = b ? (int8_t)CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2;
            op[1] = b ? CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2; break;
        case 0x3F:
            op[0] = (int16_t)CW(pc); pc += 2; break;
        default:
            if (opc >= 0x31 && opc <= 0x38)
            {
                op[0] = b ? CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2;
            }
            else if (opc >= 0x40)
            {
                op[0] = b ? CB(pc++) : (int16_t)CW(pc); pc += b ? 0 : 2;
            }
            break;
        }
        x->pc = pc;
        uint16_t t, a = sciAcc;
        switch (opc)
        {
        case 0x00: sciAcc = (uint16_t)~a; break;
        case 0x01: sciAcc = (uint16_t)(SPOP() + a); break;
        case 0x02: sciAcc = (uint16_t)(SPOP() - a); break;
        case 0x03: sciAcc = (uint16_t)(SPOP() * a); break;
        case 0x04: t = SPOP(); sciAcc = a ? (uint16_t)((int16_t)t / (int16_t)a) : 0; break;
        case 0x05: t = SPOP(); sciAcc = a ? (uint16_t)((int16_t)t % (int16_t)a) : 0; break;
        case 0x06: sciAcc = (uint16_t)(SPOP() >> a); break;
        case 0x07: sciAcc = (uint16_t)(SPOP() << a); break;
        case 0x08: sciAcc = SPOP() ^ a; break;
        case 0x09: sciAcc = SPOP() & a; break;
        case 0x0A: sciAcc = SPOP() | a; break;
        case 0x0B: sciAcc = (uint16_t)-a; break;
        case 0x0C: sciAcc = !a; break;
        case 0x0D: sciPrev = a; sciAcc = SPOP() == a; break;
        case 0x0E: sciPrev = a; sciAcc = SPOP() != a; break;
        case 0x0F: sciPrev = a; sciAcc = (int16_t)SPOP() > (int16_t)a; break;
        case 0x10: sciPrev = a; sciAcc = (int16_t)SPOP() >= (int16_t)a; break;
        case 0x11: sciPrev = a; sciAcc = (int16_t)SPOP() < (int16_t)a; break;
        case 0x12: sciPrev = a; sciAcc = (int16_t)SPOP() <= (int16_t)a; break;
        case 0x13: sciPrev = a; sciAcc = SPOP() > a; break;
        case 0x14: sciPrev = a; sciAcc = SPOP() >= a; break;
        case 0x15: sciPrev = a; sciAcc = SPOP() < a; break;
        case 0x16: sciPrev = a; sciAcc = SPOP() <= a; break;
        case 0x17: if (a) x->pc = (uint16_t)(x->pc + op[0]); break;
        case 0x18: if (!a) x->pc = (uint16_t)(x->pc + op[0]); break;
        case 0x19: x->pc = (uint16_t)(x->pc + op[0]); break;
        case 0x1A: sciAcc = (uint16_t)op[0]; break;
        case 0x1B: SPUSH(a); break;
        case 0x1C: SPUSH(op[0]); break;
        case 0x1D: x->sp -= 2; break;
        case 0x1E: t = sciW((uint16_t)(x->sp - 2)); SPUSH(t); break;
        case 0x1F: x->sp = (uint16_t)(x->sp + 2 * op[0]); break;
        case 0x20:                                  // call
        {
            int      argc = (op[1] >> 1) + 1 + sciRest;
            uint16_t base = (uint16_t)(x->sp - 2 * argc);
            int      fin = sciW(base) + sciRest;
            sciSetW(base, (uint16_t)fin);
            uint16_t npc = (uint16_t)(x->pc + op[0]);
            uint16_t sp = x->sp, obj = x->objp, locals = x->locals, cb = x->codeBase;
            x->sp = base;
            sciRest = 0;
            t_SciXs *n = sciPush();
            n->type = XS_CALL; n->objp = n->sendp = obj; n->sp = n->fp = sp; n->argc = (int16_t)fin; n->argp = base;
            n->pc = npc; n->locals = locals; n->codeBase = cb;
            break;
        }
        case 0x21:                                  // callk
        {
            x->sp = (uint16_t)(x->sp - 2 * ((op[1] >> 1) + 1));
            int rest = sciScr0 ? 0 : sciRest;       // Early SCI0: &rest is for the send, not a kernel call.
            x->sp = (uint16_t)(x->sp - 2 * rest);
            int argc = sciW(x->sp) + rest;
            if (!sciScr0)
                sciRest = 0;
            sciSetW(x->sp, (uint16_t)argc);
            uint16_t argp = x->sp;
            x->sp = (uint16_t)(argp + 2 * (argc + 1));     // Above them, while the kernel may call scripts.
            uint16_t r = sciKernel(op[0], argc, argp);
            x = &sciXs[sciXsN - 1];
            x->sp = argp;
            if (sciKRetry)                          // Not done (an open menu): back to the call, its arguments pushed.
            {
                sciKRetry = false;
                x->pc = ipc;
                x->sp = (uint16_t)(argp + 2 * ((op[1] >> 1) + 1));
                if (sciPendSel >= 0)                // and first a send it asks for (Animate: a cast member's doit),
                {                                   // above them, in this machine: it may wait for keys.
                    uint16_t a = x->sp;
                    int sel = sciPendSel;
                    sciPendSel = -1;
                    sciSetW(a, (uint16_t)sel);
                    sciSetW((uint16_t)(a + 2), (uint16_t)sciPendN);
                    for (int i = 0; i < sciPendN; i++)
                        sciSetW((uint16_t)(a + 4 + 2 * i), sciPendArg[i]);
                    sciSend(sciPendObj, sciPendObj, (uint16_t)(a + 4 + 2 * sciPendN), 2 + sciPendN, a);
                }
                break;
            }
            sciAcc = r;
            if (sciPendSel >= 0)
            {
                int sel = sciPendSel;
                sciPendSel = -1;
                sciSetW(argp, (uint16_t)sel);
                sciSetW((uint16_t)(argp + 2), (uint16_t)sciPendN);
                for (int i = 0; i < sciPendN; i++)
                    sciSetW((uint16_t)(argp + 4 + 2 * i), sciPendArg[i]);
                sciRetAccAt = sciXsN;
                sciRetAcc = r;
                sciSend(sciPendObj, sciPendObj, (uint16_t)(argp + 4 + 2 * sciPendN), 2 + sciPendN, argp);
            }
            break;
        }
        case 0x22:                                  // callb
        case 0x23:                                  // calle
        {
            int scr = opc == 0x22 ? 0 : op[0], pub = opc == 0x22 ? op[0] : op[1], fs = opc == 0x22 ? op[1] : op[2];
            int n = (fs >> 1) + sciRest + 1;
            uint16_t top = x->sp;
            x->sp = (uint16_t)(x->sp - 2 * n);
            sciSetW(x->sp, (uint16_t)(sciW(x->sp) + sciRest));
            sciRest = 0;
            sciCallExport(scr, pub, top, x->objp, sciW(x->sp), x->sp);
            break;
        }
        case 0x24:                                  // ret
        {
            for (;;)
            {
                t_SciXs *o = &sciXs[sciXsN - 1];
                uint16_t osp = o->sp;
                if (sciXsN - 1 == sciXsBase)
                {
                    sciXsN--;
                    return;
                }
                if (o->type == XS_VAR)
                {
                    if (o->argc)
                        sciSetW(o->varAddr, sciW((uint16_t)(o->argp + 2)));
                    else
                        sciAcc = sciW(o->varAddr);
                }
                sciXsN--;
                t_SciXs *nx = &sciXs[sciXsN - 1];
                if (nx->carry || nx->type != XS_CALL)
                {
                    nx->sp = osp;
                    nx->fp = osp;
                    nx->carry = 0;
                }
                if (nx->type != XS_VAR)
                    break;
            }
            if (sciXsN == sciRetAccAt)              // A deferred send is done: the kernel call's value.
            {
                sciAcc = sciRetAcc;
                sciRetAccAt = -1;
            }
            break;
        }
        case 0x25:                                  // send
        {
            uint16_t top = x->sp;
            x->sp = (uint16_t)(x->sp - 2 * ((op[0] >> 1) + sciRest));
            sciSetW((uint16_t)(x->sp + 2), (uint16_t)(sciW((uint16_t)(x->sp + 2)) + sciRest));
            int fs = (op[0] >> 1) + sciRest;
            sciRest = 0;
            sciSend(a, a, top, fs, x->sp);
            break;
        }
        case 0x28: sciAcc = sciClass(op[0]); break;
        case 0x2A:                                  // self
        {
            uint16_t top = x->sp;
            x->sp = (uint16_t)(x->sp - 2 * ((op[0] >> 1) + sciRest));
            sciSetW((uint16_t)(x->sp + 2), (uint16_t)(sciW((uint16_t)(x->sp + 2)) + sciRest));
            int fs = (op[0] >> 1) + sciRest;
            sciRest = 0;
            sciSend(x->objp, x->objp, top, fs, x->sp);
            break;
        }
        case 0x2B:                                  // super
        {
            uint16_t cls = sciClass(op[0]);
            uint16_t top = x->sp;
            x->sp = (uint16_t)(x->sp - 2 * ((op[1] >> 1) + sciRest));
            sciSetW((uint16_t)(x->sp + 2), (uint16_t)(sciW((uint16_t)(x->sp + 2)) + sciRest));
            int fs = (op[1] >> 1) + sciRest;
            sciRest = 0;
            sciSend(cls, x->objp, top, fs, x->sp);
            break;
        }
        case 0x2C:                                  // rest
        {
            int i = (uint16_t)op[0];
            sciRest = x->argc - i + 1;
            if (sciRest < 0) sciRest = 0;
            for (; i <= x->argc; i++)
                SPUSH(sciW((uint16_t)(x->argp + 2 * i)));
            break;
        }
        case 0x2D:                                  // lea
        {
            int ty = ((uint16_t)op[0] >> 1);
            int idx = op[1];
            if (ty & 0x08)
                idx += (int16_t)a;
            sciAcc = (uint16_t)(sciVarBase(x, ty & 3) + 2 * idx);
            break;
        }
        case 0x2E: sciAcc = x->objp; break;
        case 0x30: SPUSH(sciPrev); break;
        case 0x31: sciAcc = sciW((uint16_t)(x->objp + op[0])); break;
        case 0x32: sciSetW((uint16_t)(x->objp + op[0]), a); break;
        case 0x33: SPUSH(sciW((uint16_t)(x->objp + op[0]))); break;
        case 0x34: t = SPOP(); sciSetW((uint16_t)(x->objp + op[0]), t); break;
        case 0x35: case 0x36: case 0x37: case 0x38:
        {
            uint16_t ad = (uint16_t)(x->objp + op[0]);
            t = (uint16_t)(sciW(ad) + ((opc & 1) ? 1 : -1));
            sciSetW(ad, t);
            if (opc <= 0x36) sciAcc = t; else SPUSH(t);
            break;
        }
        case 0x39: case 0x3A:                       // lofsa, lofss
            t = sciV11 ? (uint16_t)(x->codeBase + op[0])                          // SCI1.1: in the script's heap
                : sciLofsAbs ? (uint16_t)op[0] : (uint16_t)(x->pc + op[0]);     // relocated when loaded, as Sierra did
            if (opc == 0x39) sciAcc = t; else SPUSH(t);
            break;
        case 0x3B: SPUSH(0); break;
        case 0x3C: SPUSH(1); break;
        case 0x3D: SPUSH(2); break;
        case 0x3E: if (!b) SPUSH(x->objp); break;
        case 0x3F: break;
        default:
            if (opc >= 0x40)
            {
                int ty = opc & 3, grp = (opc >> 2) & 3, idx = op[0];
                bool ind = (opc & 0x08) != 0;   // ...i forms
                int  kind = opc >> 4;           // 4 load, 5 store, 6 inc, 7 dec
                if (ind) idx += (int16_t)a;
                uint16_t ad = (uint16_t)(sciVarBase(x, ty) + 2 * idx);
                bool toStack = (opc & 0x04) != 0;
                (void)grp;
                if (kind == 4)
                {
                    if (toStack) SPUSH(sciW(ad)); else sciAcc = sciW(ad);
                }
                else if (kind == 5)
                {
                    if (toStack) sciSetW(ad, SPOP());
                    else
                    {
                        if (ind) sciAcc = SPOP();
                        sciSetW(ad, sciAcc);
                    }
                }
                else
                {
                    t = (uint16_t)(sciW(ad) + (kind == 6 ? 1 : -1));
                    sciSetW(ad, t);
                    if (toStack) SPUSH(t); else sciAcc = t;
                }
                break;
            }
            {
                static char msg[40];
                snprintf(msg, sizeof(msg), "bad opcode %02X at %04X", ext, (unsigned)(pc - 1));
                sciErr = msg;
                sciHalt = true;
            }
            break;
        }
    }
}

// Sends sel (with argc arguments from args) to o from C, and runs it to the end. The value is sciAcc.
static SCI_HOT uint16_t sciInvoke(uint16_t o, int sel, int argc, const uint16_t *args)
{
    if (!o || sciHalt || sciAbort)
        return 0;
    uint16_t sp = sciXsN ? sciXs[sciXsN - 1].sp : SH_STACK;
    uint16_t argp = sp;
    sciSetW(sp, (uint16_t)sel); sciSetW((uint16_t)(sp + 2), (uint16_t)argc);
    for (int i = 0; i < argc; i++)
        sciSetW((uint16_t)(sp + 4 + 2 * i), args[i]);
    uint16_t top = (uint16_t)(sp + 4 + 2 * argc);
    if (sciXsN)
        sciXs[sciXsN - 1].sp = top;
    int oldBase = sciXsBase;
    sciXsBase = sciXsN;
    sciDepth++;
    bool oldYield = sciYield;
    sciYield = false;
    sciSend(o, o, top, 2 + argc, argp);
    sciRun();
    sciYield = oldYield;
    sciDepth--;
    sciXsN = sciXsBase;
    sciXsBase = oldBase;
    if (sciXsN)
        sciXs[sciXsN - 1].sp = sp;
    return sciAcc;
}

// A property of o by name, as the kernel uses them.
static SCI_HOT uint16_t sciGet(uint16_t o, int sel)
{
    uint16_t a = sel >= 0 ? sciVarAddr(o, sel) : 0;
    return a ? sciW(a) : 0;
}

static SCI_HOT void sciSet(uint16_t o, int sel, uint16_t v)
{
    uint16_t a = sel >= 0 ? sciVarAddr(o, sel) : 0;
    if (a)
        sciSetW(a, v);
}
