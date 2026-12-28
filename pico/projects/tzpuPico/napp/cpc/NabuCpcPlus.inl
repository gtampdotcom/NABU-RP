// NabuCpcPlus.inl - what the CPC Plus and the GX4000 have more: the ASIC. Its cartridge (.cpr) in banks of 16K, 4096 colours,
// 16 sprites, a split screen, soft scroll, an interrupt at any line and three lists of sound that play by themselves.
// Its registers are at 4000-7FFF when they are switched in: read from asPage, written through asWrite.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define AS_PAGE         0x4000

static uint8_t       *asPage;                           // The registers as they are read, in PSRAM.
static const uint8_t *asCart;                           // NULL: a machine with disks. Its banks, one after the other.
static bool           asOn;                             // The ASIC is there: a cartridge runs, or the machine is a 6128 Plus.
static uint8_t        asMask;                           // Its banks - 1.
static bool           asOpen;                           // Unlocked.
static uint8_t        asRmr2, asSeq, asWas;
static uint8_t        asPri, asSplit, asScroll, asIvr, asDcsr;
static uint16_t       asSsa;
static bool           asRaster;                         // Its interrupt waits.
static int            asHde;                            // The screen's first character in this line (mX).
static uint8_t        asDots[16][256];                  // The sprites' dots.
static struct { int16_t x, y; uint8_t mx, my, at[5]; } asSpr[16];  // mx, my: 0 not shown, else 1-3: 1, 2, 4 times.
static uint8_t        asSprInk[16];                     // Their colours, 1 to 15.
static uint8_t        asOnes;                           // The last sprite that is shown + 1.
static struct { uint16_t at, loop, pause, times; uint8_t scale, left; } asDma[3];

// The colours: 0-26 are the CPC's own; from CI_OWN on, those of 4096 that are in use. One that no ink has had for some
// pictures is given away.
#define CI_OWN          28
#define CI_ALL          256
static uint16_t       ciRgb[CI_ALL];
static uint32_t       ciWhen[CI_ALL];                   // The picture that had it last.
static uint8_t       *ciOf;                             // 4096: a colour's number, 0 none; in PSRAM.
static bool           ciNew;

static uint8_t CPC_HOT ciGet(uint16_t rgb)
{
    uint8_t c = ciOf[rgb];
    if (c != 0 && ciRgb[c] == rgb)
    {
        ciWhen[c] = cFrames;
        return c;
    }
    static uint8_t next = CI_OWN;
    int            best = -1;
    uint32_t       old = 0;
    for (int n = 0; n < CI_ALL - CI_OWN; n++)
    {
        int  i = next;
        bool used = false;
        next = next == CI_ALL - 1 ? CI_OWN : (uint8_t)(next + 1);
        for (int k = 0; k < 17 && !used; k++)
            used = gaInk[k] == i || (k < 16 && asSprInk[k] == i);
        if (used)
            continue;
        uint32_t age = cFrames + 1000 - ciWhen[i];
        if (age > old)
        {
            old  = age;
            best = i;
            if (age > 1000 + 6)
                break;
        }
    }
    c = (uint8_t)(best < 0 ? CI_OWN : best);
    ciRgb[c]  = rgb;
    ciWhen[c] = cFrames;
    ciOf[rgb] = c;
    ciNew     = true;
    return c;
}

static void CPC_HOT asInk(int n)                        // Entry n of the palette: 0-15 the pens, 16 the border, 17-31 the sprites.
{
    const uint8_t *p = asPage + 0x2400 + n * 2;
    uint8_t       *to = n <= 16 ? &gaInk[n] : &asSprInk[n - 16];
    ciWhen[*to] = cFrames;
    *to = ciGet((uint16_t)((p[0] & 0xF0) << 4 | (p[1] & 15) << 4 | (p[0] & 15)));
}

static void asGaInk(int pen, uint8_t c)                 // The gate array's old way: one of 27.
{
    static const uint8_t level[3] = { 0, 6, 15 };
    uint8_t *p = asPage + 0x2400 + pen * 2;
    p[0] = (uint8_t)(level[c / 3 % 3] << 4 | level[c % 3]);
    p[1] = level[c / 9];
    ciWhen[gaInk[pen]] = cFrames;
    gaInk[pen] = c;
}

static inline void asIrq(void)
{
    z.irq = asRaster || (asDcsr & 0x70) != 0;
}

static void asSprite(int n)                             // Its registers were written.
{
    const uint8_t *a = asSpr[n].at;
    asSpr[n].x  = (int16_t)((int16_t)((a[0] | a[1] << 8) << 6) >> 6);
    asSpr[n].y  = (int16_t)((int16_t)((a[2] | a[3] << 8) << 7) >> 7);
    asSpr[n].mx = (a[4] >> 2) & 3;
    asSpr[n].my = a[4] & 3;
    asOnes = 0;
    for (int i = 0; i < 16; i++)
        if (asSpr[i].mx != 0 && asSpr[i].my != 0)
            asOnes = (uint8_t)(i + 1);
}

static void CPC_HOT asWrite(uint16_t a, uint8_t v)      // a: 4000-7FFF.
{
    a &= 0x3FFF;
    if (a < 0x1000)
    {
        asDots[a >> 8][a & 255] = v & 15;
        asPage[a] = v & 15;
        return;
    }
    if (a < 0x2000 || a >= 0x3000)
        return;
    if (a < 0x2080)
    {
        int n = (a >> 3) & 15, r = a & 7;
        r = r > 4 ? 4 : r;
        crTill(z.t);
        asSpr[n].at[r] = v;
        asSprite(n);
        if (r < 4)
        {
            if (r & 1)
                v = r == 1 ? ((v & 3) == 3 ? 0xFF : v & 3) : (v & 1 ? 0xFF : 0);
            asPage[a] = v;
        }
        return;
    }
    if (a >= 0x2400 && a < 0x2440)
    {
        v = (a & 1) ? v & 15 : v;
        if (asPage[a] == v)
            return;
        crTill(z.t);
        asPage[a] = v;
        asInk((a & 63) >> 1);
        return;
    }
    switch (a)
    {
        case 0x2800: crTill(z.t); asPri = v; break;
        case 0x2801: crTill(z.t); asSplit = v; break;
        case 0x2802: asSsa = (uint16_t)((asSsa & 255) | (v & 0x3F) << 8); break;
        case 0x2803: asSsa = (uint16_t)((asSsa & 0x3F00) | v); break;
        case 0x2804: crTill(z.t); asScroll = v; break;
        case 0x2805: asIvr = v; break;
        case 0x2C00: case 0x2C04: case 0x2C08: { int n = (a >> 2) & 3; asDma[n].at = (uint16_t)((asDma[n].at & 0xFF00) | (v & 0xFE)); break; }
        case 0x2C01: case 0x2C05: case 0x2C09: { int n = (a >> 2) & 3; asDma[n].at = (uint16_t)((asDma[n].at & 0xFE) | v << 8); break; }
        case 0x2C02: case 0x2C06: case 0x2C0A: asDma[(a >> 2) & 3].scale = v; break;
        case 0x2C0F:
            crTill(z.t);
            for (int n = 0; n < 3; n++)
                if ((v & ~asDcsr) & (1 << n))           // It starts: with no pause left over.
                    asDma[n].pause = 0;
            asDcsr = (uint8_t)((asDcsr & 0xF0 & ~(v & 0x70)) | (v & 7));
            asPage[a] = asDcsr;
            asIrq();
            z.stop = true;
            return;
        default: return;
    }
}

// The CRTC's port has the word that opens it: a byte that is not 0, 0, and these. CD at the end opens it, another one locks it.
static const uint8_t asWord[] = { 0xFF, 0x77, 0xB3, 0x51, 0xA8, 0xD4, 0x62, 0x39, 0x9C, 0x46, 0x2B, 0x15, 0x8A };

static bool asWanted(const uint8_t *p, uint32_t n)      // A disk has that word: its program is for a Plus, or knows one.
{
    const uint8_t *end = p + n;
    while (end - p >= 12 && (p = memchr(p, asWord[1], (size_t)(end - p - 11))) != NULL)
    {
        if (memcmp(p, asWord + 1, 12) == 0)
            return true;
        p++;
    }
    return false;
}

static void asKnock(uint8_t v)
{
    if (v == 0 && (asWas != 0 || asSeq == 1))           // (One 0 or more.)
        asSeq = 1;
    else if (asSeq > 0 && asSeq <= sizeof(asWord))
        asSeq = v == asWord[asSeq - 1] ? (uint8_t)(asSeq + 1) : 0;
    else if (asSeq == sizeof(asWord) + 1)
    {
        asOpen = v == 0xCD;
        asSeq  = 0;
        cMap();
    }
    asWas = v;
}

static void CPC_HOT asSound(void)                       // At each HSYNC: a word of each list.
{
    for (int n = 0; n < 3; n++)
    {
        if (!(asDcsr & (1 << n)))
            continue;
        if (asDma[n].pause != 0)
        {
            if (asDma[n].left != 0)
                asDma[n].left--;
            else
            {
                asDma[n].left = asDma[n].scale;
                asDma[n].pause--;
            }
            if (asDma[n].pause != 0)
                continue;
        }
        uint16_t w = (uint16_t)(cRam[asDma[n].at] | cRam[(uint16_t)(asDma[n].at + 1)] << 8);
        asDma[n].at = (uint16_t)(asDma[n].at + 2);
        switch (w >> 12)
        {
            case 0:
                cAt = cr.t;
                ayShadow[(w >> 8) & 15] = (uint8_t)w;
                sndReg((w >> 8) & 15, (uint8_t)w);
                break;
            case 1:
                asDma[n].pause = w & 0xFFF;
                asDma[n].left  = asDma[n].scale;
                break;
            case 2:
                asDma[n].times = w & 0xFFF;
                asDma[n].loop  = asDma[n].at;
                break;
            case 4:
                if ((w & 1) && asDma[n].times > 0)
                {
                    asDma[n].times--;
                    asDma[n].at = asDma[n].loop;
                }
                if (w & 0x10)
                    asDcsr |= (uint8_t)(0x40 >> n);
                if (w & 0x20)
                    asDcsr &= (uint8_t)~(1 << n);
                asPage[0x2C0F] = asDcsr;
                break;
            default: break;
        }
    }
    asIrq();
}

static uint8_t CPC_HOT asTaken(void)                    // An interrupt is taken: its vector.
{
    uint8_t by = 6;
    if (asRaster)
    {
        asRaster = false;
        asDcsr  |= 0x80;
    }
    else
    {
        by = (asDcsr & 0x10) ? 4 : (asDcsr & 0x20) ? 2 : 0;
        asDcsr &= 0x7F;
        if (!(asIvr & 1))
            asDcsr &= (uint8_t)~(0x40 >> (by >> 1));
    }
    asPage[0x2C0F] = asDcsr;
    asIrq();
    return (uint8_t)((asIvr & 0xF8) | by);
}

// The screen's part of a line is drawn, from character asHde to mX: the scroll, and the sprites on it.
static void CPC_HOT asLine(int line)
{
    int from = asHde - 14, to = mX - 14, each = mHi ? 16 : 8;
    from = from < 0 ? 0 : from;
    to   = to > 48 ? 48 : to;
    if (to <= from)
        return;
    uint8_t *p = mLine + from * each;
    int      w = (to - from) * each, by = (asScroll & 15) >> (mHi ? 0 : 1);
    if (by != 0)
    {
        memmove(p + by, p, (size_t)(w - by));
        memset(p, gaInk[16], (size_t)by);
    }
    int x0 = (asHde - 14 - from) * 16;                  // Where the screen's first dot is, seen from p (dots of mode 2).
    for (int i = asOnes - 1; i >= 0; i--)
    {
        if (asSpr[i].mx == 0 || asSpr[i].my == 0)
            continue;
        int y = line - asSpr[i].y;
        if (y < 0 || y >= 8 << asSpr[i].my)
            continue;
        const uint8_t *d = asDots[i] + ((y >> (asSpr[i].my - 1)) << 4);
        int            x = asSpr[i].x + x0, end = x + (8 << asSpr[i].mx), sh = asSpr[i].mx - 1, all = (to - from) * 16;
        if (x >= all || end <= 0)
            continue;
        int step = mHi ? 1 : 2, at = x < 0 ? 0 : (x + step - 1) & ~(step - 1);
        end = end > all ? all : end;
        for (; at < end; at += step)
        {
            uint8_t c = d[(at - x) >> sh];
            if (c != 0)
                p[mHi ? at : at >> 1] = asSprInk[c];
        }
    }
    if (asScroll & 0x80)
        memset(p, gaInk[16], (size_t)each);
}

static void asPower(void)
{
    asOpen = asRaster = false;
    asRmr2 = asSeq = asWas = 0;
    asPri = asSplit = asScroll = asDcsr = asOnes = 0;
    asSsa = 0;
    asIvr = 1;
    memset(asDots, 0, sizeof(asDots));
    memset(asSpr, 0, sizeof(asSpr));
    memset(asDma, 0, sizeof(asDma));
    memset(asSprInk, 0, sizeof(asSprInk));
    if (asPage == NULL)
        return;
    memset(asPage, 0, AS_PAGE);
    memset(asPage + 0x2808, 0x3F, 5);                   // The analogue sticks: none.
    asPage[0x280E] = 0x3F;
}

// A cartridge's file: RIFF, "AMS!", and its banks, cb00 to cb31. They are put one after the other at to. How many, 0: it is none.
static int asFile(const uint8_t *f, uint32_t size, uint8_t *to, uint32_t room)
{
    int banks = 0;
    if (size < 20 || memcmp(f, "RIFF", 4) != 0 || memcmp(f + 8, "AMS!", 4) != 0 || room < 32 * 0x4000u)
        return 0;
    memset(to, 0xFF, 32 * 0x4000u);
    for (uint32_t at = 12; at + 8 <= size;)
    {
        uint32_t n = zip32(f + at + 4);
        if (n > size - at - 8)
            n = size - at - 8;                          // Cut short.
        if (f[at] == 'c' && f[at + 1] == 'b')
        {
            int b = (f[at + 2] - '0') * 10 + f[at + 3] - '0';
            if (b >= 0 && b < 32)
            {
                memcpy(to + b * 0x4000, f + at + 8, n < 0x4000 ? n : 0x4000);
                banks = b + 1 > banks ? b + 1 : banks;
            }
        }
        at += 8 + n + (n & 1);
    }
    return banks;
}
