// NabuXtMem.inl - memory past the PC's 640K: expanded (EMS 4.0, INT 67h, its window at D0000h) and, with the 386,
// extended (XMS 3.0, INT 2Fh AX=43xxh), as EMM386 and HIMEM.SYS give it: in the BIOS, so CONFIG.SYS needs neither.
// Included by NabuXt.c.
//
// Both take pages of 16K of the PSRAM that the PC does not use (emStart): what a floppy disk of 1.44M or less leaves of
// the disk's buffer, and what there is after the PC's. A page of EMS is the CPU's pages there (pcRd, pcWr): no copying.
// The driver's name, EMMXXXX0, is at E000:000Ah, where INT 67h leads, and once DOS is up a device of DOS's too.
// There is no memory at 100000h itself, so no HMA, and nothing for protected mode.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define NXT_EMSROM      0x417000                        // 4K: E0000h.
#define EM_SEG          0xE000
#define EM_FRAME        0xD000
#define EM_PAGE         16384u
#define EM_MAX          240                             // Pages at most (a byte each); FFh: none.
#define EM_HANDLES      64
enum { EH_FREE, EH_EMS, EH_XMS };
typedef struct
{
    uint8_t  kind, locks, saved;                        // saved: EMS function 47h's.
    uint8_t  first, pages;                              // Its part of emTab.
    uint8_t  map[4];
    uint32_t kb;                                        // XMS: as asked for.
    char     name[8];
} t_EmHandle;
static t_EmHandle emH[EM_HANDLES];                      // 0 is EMS's own, with no pages.
static uint8_t    emTab[EM_MAX];                        // The pages of the handles, each one's together, in its order.
static uint8_t    emBusy[EM_MAX];
static uint8_t    emNow[4];                             // The window's four.
static int        emTotal, emTaken, emLow;              // Pages; so many of them in the disk's buffer.
static uint8_t   *emAt[2];                              // Where they are.
static uint8_t   *emRom;
static uint16_t   xmsAt;

static uint8_t *emPtr(int page)
{
    return page < emLow ? emAt[0] + page * EM_PAGE : emAt[1] + (page - emLow) * EM_PAGE;
}

static void emMap(int i, uint8_t page)                  // One of the window's.
{
    emNow[i] = page;
    uint8_t *p = page < emTotal ? emPtr(page) : NULL;
    for (int k = 0; k < 4; k++)
    {
        pcRd[0xD0 + i * 4 + k] = p != NULL ? p + k * 4096 : pcOpen;
        pcWr[0xD0 + i * 4 + k] = p != NULL ? p + k * 4096 : pcSink;
    }
}

static bool emSize(int h, int want)                     // A handle's pages: so many. False: there are not enough.
{
    t_EmHandle *e = &emH[h];
    int more = want - e->pages, end = e->first + e->pages;
    if (e->pages == 0)
        end = e->first = (uint8_t)emTaken;
    if (more > emTotal - emTaken)
        return false;
    if (more < 0)
        for (int i = end + more; i < end; i++)
            emBusy[emTab[i]] = 0;
    memmove(&emTab[end + more], &emTab[end], (size_t)(emTaken - end));
    for (int i = 1; i < EM_HANDLES; i++)
        if (i != h && emH[i].kind != EH_FREE && emH[i].pages != 0 && emH[i].first >= end)
            emH[i].first = (uint8_t)(emH[i].first + more);
    for (int i = end, p = 0; i < end + more; i++)
    {
        while (emBusy[p])
            p++;
        emBusy[p] = 1;
        emTab[i]  = (uint8_t)p;
    }
    e->pages = (uint8_t)want;
    emTaken += more;
    return true;
}

static int emNew(uint8_t kind)                          // A handle; 0: none left.
{
    for (int i = 1; i < EM_HANDLES; i++)
        if (emH[i].kind == EH_FREE)
        {
            memset(&emH[i], 0, sizeof(emH[i]));
            emH[i].kind = kind;
            return i;
        }
    return 0;
}

static void emFree(int h)
{
    emSize(h, 0);
    emH[h].kind = EH_FREE;
}

static void emReset(void)                               // The PC starts: all free.
{
    memset(emH, 0, sizeof(emH));
    memset(emBusy, 0, sizeof(emBusy));
    emH[0].kind = EH_EMS;
    emTaken = 0;
    for (int i = 0; i < 4; i++)
        emMap(i, 0xFF);
#ifdef XT_FUJI
    vidVector(0xF5, EM_SEG + 0x20, 0x12);
#endif
    if (emTotal > 0)
        vidVector(0x67, EM_SEG, 0x20);
}

// mem: the PC's; end: where what the plugin was given ends. The disk's buffer is all the disk's if it needs more
// than 1.44M; else a larger one does not go in later (pcDiskMax).
static void emStart(uint8_t *mem, uint32_t end)
{
    static const uint8_t code[] = { 0x0F, 0xFF, 0x67, 0xCF,         // 20h INT 67h
                                    0x0F, 0xFF, CB_EMS, 0xCB,       // 24h the device's strategy
                                    0x0F, 0xFF, CB_EMS1, 0xCB };    // 28h and what it is to do
    static const uint8_t head[18] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xC0, 0x24, 0, 0x28, 0, 'E', 'M', 'M', 'X', 'X', 'X', 'X', '0' };
    uint32_t disk = pcDiskMax, from = (0xB0000 + disk + EM_PAGE - 1) & ~(EM_PAGE - 1);
    emAt[0] = mem + from;
    emLow   = (int)((NXT_VGA_RAM - from) / EM_PAGE);
    emAt[1] = mem + NXT_END;
    emTotal = emLow + (end > NXT_END ? (int)((end - NXT_END) / EM_PAGE) : 0);
    if (emTotal > EM_MAX)
        emTotal = EM_MAX;
    emRom = mem + NXT_EMSROM;
    memset(emRom, 0xFF, 4096);
    memcpy(emRom, head, sizeof(head));
    memcpy(emRom + 0x20, code, sizeof(code));
#ifdef XT_FUJI                                          // Programs look for FUJINET.SYS: a drive's driver, where INT F5h leads.
    static const uint8_t fuji[] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x20, 0x11, 0, 0x11, 0, 1, 'F', 'U', 'J', 'I', 'N', 'E',
                                    0xCB, 0x0F, 0xFF, CB_FUJI, 0xCF };
    memcpy(emRom + 0x200, fuji, sizeof(fuji));
#endif
    pcRd[EM_SEG >> 8] = emRom;
    pcLog("NabuXt: %dK of expanded or extended memory", emTotal * 16);
}

#ifdef XT_FUJI
static uint8_t *emAway(uint32_t size)                   // So many bytes for the network, from the end. NULL: they are in use.
{
    int n = (int)((size + EM_PAGE - 1) / EM_PAGE), to = emTotal - n;
    if (to < emLow || emTaken > to)
        return NULL;
    for (int i = to; i < emTotal; i++)
        if (emBusy[i])
            return NULL;
    emTotal = to;
    return emPtr(to);
}

static bool emDiskRoom(void)                            // There was no floppy, and the disk's buffer was all pages: one goes in now.
{
    if (emTaken > 0)
        return false;
    uint32_t from = (0xB0000 + PC_DISK_USUAL + EM_PAGE - 1) & ~(EM_PAGE - 1);
    int      low  = (int)((NXT_VGA_RAM - from) / EM_PAGE);
    emTotal  -= emLow - low;
    emLow     = low;
    emAt[0]   = pcRam + from;
    pcDiskMax = PC_DISK_USUAL;
    return true;
}
#endif

// DOS is up (fsBootStep, its list of lists): the device, after its first, NUL.
static void emDevice(uint32_t lol)
{
    static const uint8_t at[3] = { 0x22, 0x28, 0x17 };  // DOS 3.1 and later, 3.0, 2.
    for (int i = 0; i < 3 && emTotal > 0; i++)
    {
        uint32_t nul = lol + at[i];
        if (pcRead8(nul + 10) != 'N' || pcRead8(nul + 11) != 'U' || pcRead8(nul + 12) != 'L' || pcRead8(nul + 13) != ' ')
            continue;
        for (int k = 0; k < 4; k++)
            emRom[k] = pcRead8(nul + (uint32_t)k);
        fsWr16(nul, 0);
        fsWr16(nul + 2, EM_SEG);
        return;
    }
}

static void emDevDo(void)                               // What DOS asks it: only whether it is ready.
{
    uint32_t r = ((uint32_t)emDevEs << 4) + emDevBx;
    uint8_t  c = pcRead8((r + 2) & 0xFFFFF);
    fsWr16((r + 3) & 0xFFFFF, c == 6 || c == 7 || c == 10 || c == 11 || c == 13 || c == 14 ? 0x0100 : 0x8103);
}

// ---------------------------------------------------------------------------
// Copying
// ---------------------------------------------------------------------------
typedef struct { int h; uint32_t at; } t_EmPos;         // h -1: the PC's first megabyte.

static uint8_t *emSpan(const t_EmPos *p, bool wr, uint32_t *n)      // Its memory, *n bytes of it at most; NULL: the VGA's.
{
    uint32_t left;
    uint8_t *m;
    if (p->h < 0)
    {
        uint32_t a = p->at & 0xFFFFF;
        m    = wr ? pcWr[a >> 12] : pcRd[a >> 12];
        left = 4096 - (a & 4095);
        m    = m == vgaTrapPg ? NULL : m + (a & 4095);
    }
    else
    {
        m    = emPtr(emTab[emH[p->h].first + p->at / EM_PAGE]) + p->at % EM_PAGE;
        left = EM_PAGE - p->at % EM_PAGE;
    }
    if (*n > left)
        *n = left;
    return m;
}

static uint8_t emGet(const t_EmPos *p, uint32_t i)
{
    t_EmPos  q = { p->h, p->at + i };
    uint32_t n = 1;
    return q.h < 0 ? pcRead8(q.at & 0xFFFFF) : *emSpan(&q, false, &n);
}

static void emPut(const t_EmPos *p, uint32_t i, uint8_t v)
{
    t_EmPos  q = { p->h, p->at + i };
    uint32_t n = 1;
    if (q.h < 0)
        pcWrite8(q.at & 0xFFFFF, v);
    else
        *emSpan(&q, true, &n) = v;
}

static void emCopy(t_EmPos d, t_EmPos s, uint32_t len, bool swap)
{
    cLeft -= (int32_t)(len >> 2);
    if (swap)
    {
        for (uint32_t i = 0; i < len; i++)
        {
            uint8_t a = emGet(&s, i), b = emGet(&d, i);
            emPut(&s, i, b);
            emPut(&d, i, a);
        }
        return;
    }
    if (d.h == s.h && d.at > s.at && d.at < s.at + len)     // Onto its own end: from there.
    {
        while (len-- > 0)
            emPut(&d, len, emGet(&s, len));
        return;
    }
    while (len > 0)
    {
        uint32_t n  = len;
        uint8_t *sm = emSpan(&s, false, &n), *dm = emSpan(&d, true, &n);
        if (sm != NULL && dm != NULL)
            memmove(dm, sm, n);
        else
            for (uint32_t i = 0; i < n; i++)
                emPut(&d, i, emGet(&s, i));
        s.at += n;
        d.at += n;
        len  -= n;
    }
}

// ---------------------------------------------------------------------------
// EMS: INT 67h
// ---------------------------------------------------------------------------
static bool emIs(int h) { return h < EM_HANDLES && emH[h].kind == EH_EMS; }

static uint8_t emWindow(int i, uint16_t page, int h)    // A page of a handle's, FFFFh none, in the window's i.
{
    if (!emIs(h))
        return 0x83;
    if (i > 3)
        return 0x8B;
    if (page != 0xFFFF && page >= emH[h].pages)
        return 0x8A;
    emMap(i, page == 0xFFFF ? 0xFF : emTab[emH[h].first + page]);
    return 0;
}

static int emSegOf(uint16_t seg)                        // The window's part at a segment; 4: none.
{
    int i = (seg - EM_FRAME) >> 10;
    return seg < EM_FRAME || (seg & 0x3FF) || i > 3 ? 4 : i;
}

static uint8_t emRegion(uint32_t at, t_EmPos *p, uint32_t len)      // Function 57h's: a kind, a handle, an offset, a page.
{
    uint16_t h = fsRd16(at + 1), off = fsRd16(at + 3), seg = fsRd16(at + 5);
    if (pcRead8(at) == 0)
    {
        p->h  = -1;
        p->at = ((uint32_t)seg << 4) + off;
        return p->at + len > 0x100000 ? 0xA2 : 0;
    }
    if (!emIs(h))
        return 0x83;
    p->h  = h;
    p->at = seg * EM_PAGE + off;
    return off >= EM_PAGE ? 0x95 : seg >= emH[h].pages && len ? 0x8A : p->at + len > emH[h].pages * EM_PAGE ? 0x93 : 0;
}

static void int67(void)
{
    uint8_t  fn = AH, sub = AL, r = 0;
    uint16_t h  = DX;
    uint32_t si = ((uint32_t)cS[S_DS] << 4) + SI, di = ((uint32_t)cS[S_ES] << 4) + DI;
    if (emTotal == 0)
    {
        AH = 0x84;
        return;
    }
    switch (fn)
    {
    case 0x40: break;
    case 0x41: BX = EM_FRAME; break;
    case 0x42:
        BX = (uint16_t)(emTotal - emTaken);
        DX = (uint16_t)emTotal;
        break;
    case 0x43:
    case 0x5A:                                          // The same, and none is all right.
    {
        int n;
        if (BX == 0 && fn == 0x43)
            r = 0x89;
        else if (BX > emTotal)
            r = 0x87;
        else if (BX > emTotal - emTaken)
            r = 0x88;
        else if ((n = emNew(EH_EMS)) == 0)
            r = 0x85;
        else
        {
            emSize(n, BX);
            DX = (uint16_t)n;
        }
        break;
    }
    case 0x44: r = emWindow(sub, BX, h); break;
    case 0x45:
        if (!emIs(h))
            r = 0x83;
        else if (emH[h].saved)
            r = 0x86;
        else if (h == 0)
            emSize(0, 0);
        else
            emFree(h);
        break;
    case 0x46: AL = 0x40; break;
    case 0x47:
        r = !emIs(h) ? 0x83 : emH[h].saved ? 0x8D : 0;
        if (r == 0)
        {
            memcpy(emH[h].map, emNow, 4);
            emH[h].saved = 1;
        }
        break;
    case 0x48:
        r = !emIs(h) ? 0x83 : !emH[h].saved ? 0x8E : 0;
        if (r == 0)
        {
            for (int i = 0; i < 4; i++)
                emMap(i, emH[h].map[i]);
            emH[h].saved = 0;
        }
        break;
    case 0x4B:
        BX = 0;
        for (int i = 0; i < EM_HANDLES; i++)
            BX = (uint16_t)(BX + (emH[i].kind == EH_EMS));
        break;
    case 0x4C:
        if (emIs(h))
            BX = emH[h].pages;
        else
            r = 0x83;
        break;
    case 0x4D:
    {
        uint16_t n = 0;
        for (int i = 0; i < EM_HANDLES; i++)
            if (emH[i].kind == EH_EMS)
            {
                fsWr16(di + n * 4u, (uint16_t)i);
                fsWr16(di + n * 4u + 2, emH[i].pages);
                n++;
            }
        BX = n;
        break;
    }
    case 0x4E:                                          // The window kept in a program's own memory, 4 bytes.
        if (sub > 3)
            r = 0x8F;
        else if (sub == 3)
            AL = 4;
        else
        {
            uint8_t m[4];
            for (int i = 0; i < 4; i++)
                m[i] = pcRead8((si + (uint32_t)i) & 0xFFFFF);
            if (sub != 1)
                for (int i = 0; i < 4; i++)
                    pcWrite8((di + (uint32_t)i) & 0xFFFFF, emNow[i]);
            if (sub != 0)
                for (int i = 0; i < 4; i++)
                    emMap(i, m[i]);
        }
        break;
    case 0x4F:                                          // Some of it: how many, then each's number and page.
        if (sub == 0)
        {
            uint16_t n = fsRd16(si);
            for (uint32_t i = 0; i < n && i < 4 && r == 0; i++)
            {
                int w = emSegOf(fsRd16(si + 2 + i * 2));
                if (w > 3)
                    r = 0x8B;
                else
                {
                    pcWrite8((di + 1 + i * 2) & 0xFFFFF, (uint8_t)w);
                    pcWrite8((di + 2 + i * 2) & 0xFFFFF, emNow[w]);
                }
            }
            pcWrite8(di & 0xFFFFF, (uint8_t)(r != 0 || n > 4 ? 0 : n));
        }
        else if (sub == 1)
            for (uint32_t i = 0, n = pcRead8(si & 0xFFFFF); i < n && i < 4; i++)
                emMap(pcRead8((si + 1 + i * 2) & 0xFFFFF) & 3, pcRead8((si + 2 + i * 2) & 0xFFFFF));
        else if (sub == 2)
            AL = (uint8_t)(1 + (BX & 0xFF) * 2);
        else
            r = 0x8F;
        break;
    case 0x50:                                          // Many at once: a page, and the window's number or segment.
        if (sub > 1)
            r = 0x8F;
        for (uint32_t i = 0; i < CX && r == 0; i++)
        {
            uint16_t w = fsRd16(si + i * 4 + 2);
            r = emWindow(sub == 0 ? (w > 3 ? 4 : w) : emSegOf(w), fsRd16(si + i * 4), h);
        }
        break;
    case 0x51:
        if (!emIs(h))
            r = 0x83;
        else if (BX > emTotal)
            r = 0x87;
        else if (BX > emTotal || !emSize(h, BX))
            r = 0x88;
        BX = emIs(h) ? emH[h].pages : 0;
        break;
    case 0x52:                                          // None is kept through a restart.
        if (sub == 0 || sub == 2)
            AL = 0;
        else
            r = sub == 1 ? 0x91 : 0x8F;
        break;
    case 0x53:
        if (!emIs(h))
            r = 0x83;
        else if (sub > 1)
            r = 0x8F;
        else
            for (uint32_t i = 0; i < 8; i++)
                if (sub == 0)
                    pcWrite8((di + i) & 0xFFFFF, (uint8_t)emH[h].name[i]);
                else
                    emH[h].name[i] = (char)pcRead8((si + i) & 0xFFFFF);
        break;
    case 0x54:
        if (sub == 0)
        {
            uint8_t n = 0;
            for (int i = 0; i < EM_HANDLES; i++)
                if (emH[i].kind == EH_EMS)
                {
                    fsWr16(di + n * 10u, (uint16_t)i);
                    for (uint32_t k = 0; k < 8; k++)
                        pcWrite8((di + n * 10u + 2 + k) & 0xFFFFF, (uint8_t)emH[i].name[k]);
                    n++;
                }
            AL = n;
        }
        else if (sub == 1)
        {
            char name[8];
            for (uint32_t k = 0; k < 8; k++)
                name[k] = (char)pcRead8((si + k) & 0xFFFFF);
            r = 0xA0;
            for (int i = 0; i < EM_HANDLES && r != 0; i++)
                if (emH[i].kind == EH_EMS && name[0] != 0 && memcmp(name, emH[i].name, 8) == 0)
                {
                    DX = (uint16_t)i;
                    r  = 0;
                }
        }
        else if (sub == 2)
            BX = EM_HANDLES;
        else
            r = 0x8F;
        break;
    case 0x57:
    {
        t_EmPos  s, d;
        uint32_t len = fsRd16(si) | ((uint32_t)fsRd16(si + 2) << 16);
        if (sub > 1)
            r = 0x8F;
        else if (len > 0x100000)
            r = 0x96;
        else if ((r = emRegion(si + 4, &s, len)) == 0 && (r = emRegion(si + 11, &d, len)) == 0)
            emCopy(d, s, len, sub == 1);
        break;
    }
    case 0x58:
        if (sub > 1)
            r = 0x8F;
        else
        {
            for (uint32_t i = 0; i < 4 && sub == 0; i++)
            {
                fsWr16(di + i * 4, (uint16_t)(EM_FRAME + i * 0x400));
                fsWr16(di + i * 4 + 2, (uint16_t)i);
            }
            CX = 4;
        }
        break;
    case 0x59:
        if (sub == 0)
        {
            static const uint16_t hw[5] = { 0x400, 0, 4, 0, 0 };
            for (uint32_t i = 0; i < 5; i++)
                fsWr16(di + i * 2, hw[i]);
        }
        else if (sub == 1)
        {
            BX = (uint16_t)(emTotal - emTaken);
            DX = (uint16_t)emTotal;
        }
        else
            r = 0x8F;
        break;
    default:
#ifdef NABU_HOST
        pcLog("XTE EMS %02X%02X", fn, sub);
#endif
        r = 0x84;
        break;
    }
    AH = r;
}

// ---------------------------------------------------------------------------
// XMS: what INT 2Fh AX=4310h's address does.
// ---------------------------------------------------------------------------
#ifdef XT_386
static bool xmsOn(void) { return c386 && emTotal > 0; }
#else
static bool xmsOn(void) { return false; }               // It takes a 286 or more.
#endif
static uint16_t xmsAll(void) { return (uint16_t)(xmsOn() ? emTotal * 16 : 0); }
static bool xmsIs(int h) { return h > 0 && h < EM_HANDLES && emH[h].kind == EH_XMS; }

static uint8_t xmsPos(uint32_t at, t_EmPos *p, uint32_t len, bool dst)     // Function 0Bh's: a handle, an offset.
{
    uint16_t h  = fsRd16(at), lo = fsRd16(at + 2), hi = fsRd16(at + 4);
    if (h == 0)
    {
        p->h  = -1;
        p->at = ((uint32_t)hi << 4) + lo;
        return p->at + len > 0x100000 ? 0xA7 : 0;
    }
    if (!xmsIs(h))
        return dst ? 0xA5 : 0xA3;
    p->h  = h;
    p->at = lo | ((uint32_t)hi << 16);
    uint32_t size = emH[h].kb * 1024u;
    return p->at > size ? (dst ? 0xA6 : 0xA4) : len > size - p->at ? 0xA7 : 0;
}

static uint8_t xmsAlloc(uint32_t kb)
{
    uint32_t n = (kb + 15) / 16;
    int      h;
    if (kb > EM_MAX * 16u || n > (uint32_t)(emTotal - emTaken))
        return 0xA0;
    h = emNew(EH_XMS);
    if (h == 0)
        return 0xA1;
    emSize(h, (int)n);
    emH[h].kb = kb;
    DX = (uint16_t)h;
    return 0;
}

static uint8_t xmsResize(uint32_t kb)
{
    int h = DX;
    if (!xmsIs(h))
        return 0xA2;
    if (emH[h].locks)
        return 0xAB;
    if (kb > EM_MAX * 16u || !emSize(h, (int)((kb + 15) / 16)))
        return 0xA0;
    emH[h].kb = kb;
    return 0;
}

static void xmsCall(void)
{
    static uint8_t a20;
    uint8_t  fn = AH, r = 0;
    int      h  = DX, left = 0;
    uint32_t spare = (uint32_t)(emTotal - emTaken) * 16;
    for (int i = 1; i < EM_HANDLES; i++)
        left += emH[i].kind == EH_FREE;
#ifdef NABU_HOST
    if (pcIntLog > 0)
        pcLog("XTI XMS AX=%04X BX=%04X DX=%04X", AX, BX, DX);
#endif
    switch (fn)
    {
    case 0x00:
        AX = 0x0300;
        BX = 0x0300;
        DX = 0;                                         // No HMA.
        return;
    case 0x01: case 0x02: r = 0x90; break;
    case 0x03: case 0x05: a20 = 1; break;
    case 0x04: case 0x06: a20 = 0; break;
    case 0x07:
        AX = a20;
        BX &= 0xFF00;
        return;
    case 0x08:
    case 0x88:
        BX = (uint16_t)((BX & 0xFF00) | (spare == 0 ? 0xA0 : 0));
        AX = DX = (uint16_t)spare;
#ifdef XT_386
        if (fn == 0x88)
        {
            EAX = EDX = spare;
            ECX = 0x100000 + (uint32_t)emTotal * EM_PAGE - 1;
        }
#endif
        return;
    case 0x09: r = xmsAlloc(DX); break;
#ifdef XT_386
    case 0x89: r = xmsAlloc(EDX); break;
    case 0x8F: r = xmsResize(EBX); break;
#endif
    case 0x0A:
        if (!xmsIs(h))
            r = 0xA2;
        else if (emH[h].locks)
            r = 0xAB;
        else
            emFree(h);
        break;
    case 0x0B:
    {
        uint32_t si  = ((uint32_t)cS[S_DS] << 4) + SI, len = fsRd16(si) | ((uint32_t)fsRd16(si + 2) << 16);
        t_EmPos  s, d;
        if (len & 1)
            r = 0xA7;
        else if ((r = xmsPos(si + 4, &s, len, false)) == 0 && (r = xmsPos(si + 10, &d, len, true)) == 0)
            emCopy(d, s, len, false);
        break;
    }
    case 0x0C:                                          // An address, for what could go there.
        if (!xmsIs(h))
            r = 0xA2;
        else if (emH[h].locks == 255)
            r = 0xAC;
        else
        {
            uint32_t a = 0x100000 + (emH[h].pages ? emTab[emH[h].first] : 0) * EM_PAGE;
            emH[h].locks++;
            DX = (uint16_t)(a >> 16);
            BX = (uint16_t)a;
            AX = 1;
            return;
        }
        break;
    case 0x0D:
        if (!xmsIs(h))
            r = 0xA2;
        else if (emH[h].locks == 0)
            r = 0xAA;
        else
            emH[h].locks--;
        break;
    case 0x0E:
    case 0x8E:
        if (!xmsIs(h))
        {
            r = 0xA2;
            break;
        }
        DX = (uint16_t)emH[h].kb;
        if (fn == 0x8E)
        {
#ifdef XT_386
            EDX = emH[h].kb;
#endif
            CX  = (uint16_t)left;
            BX  = (uint16_t)((emH[h].locks << 8) | (BX & 0xFF));
        }
        else
            BX = (uint16_t)((emH[h].locks << 8) | left);
        AX = 1;
        return;
    case 0x0F: r = xmsResize(BX); break;
    case 0x10: r = 0xB1; DX = 0; break;                 // No memory blocks between 640K and 1M.
    case 0x11: case 0x12: r = 0xB2; break;
    default:
#ifdef NABU_HOST
        pcLog("XTE XMS %02X", fn);
#endif
        r = 0x80;
        break;
    }
    AX = r == 0;
    if (r != 0)
        BX = (uint16_t)((BX & 0xFF00) | r);
}

static bool xms2f(void)                                 // INT 2Fh AX=43xxh: is there one; where.
{
    if (AH != 0x43 || !xmsOn() || (AL != 0x00 && AL != 0x10))
        return false;
    if (AL == 0)
        AL = 0x80;
    else
    {
        cS[S_ES] = PC_ROM_SEG;
        BX       = xmsAt;
    }
    return true;
}

static void xmsRom(void)
{
    static const uint8_t e[] = { 0xEB, 0x03, 0x90, 0x90, 0x90, 0x0F, 0xFF, CB_XMS, 0xCB };   // Others may hook it so.
    xmsAt = romPut(e, sizeof(e));
}
