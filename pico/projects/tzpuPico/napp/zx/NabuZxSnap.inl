// NabuZxSnap.inl - the Spectrum's snapshots: .z80, .sna, .szx, .sp. The machine has been reset; they put theirs in it.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

// Unpacks a .z80's memory: ED ED n v is v, n times. How many bytes came out.
static uint32_t snZ80(const uint8_t *p, uint32_t n, uint8_t *to, uint32_t room)
{
    uint32_t out = 0;
    for (uint32_t i = 0; i < n && out < room;)
        if (p[i] == 0xED && i + 3 < n && p[i + 1] == 0xED)
        {
            for (int k = p[i + 2]; k > 0 && out < room; k--)
                to[out++] = p[i + 3];
            i += 4;
        }
        else
            to[out++] = p[i++];
    return out;
}

static void sn48(const uint8_t *p)                      // 4000-FFFF.
{
    memcpy(zxBank[5], p, 0x4000);
    memcpy(zxBank[2], p + 0x4000, 0x4000);
    memcpy(zxBank[0], p + 0x8000, 0x4000);
}

static const char *snLoadZ80(const uint8_t *p, uint32_t n)
{
#define W(a)    ((uint16_t)(p[a] | (p[(a) + 1] << 8)))
    if (n < 31)
        return "Not a snapshot:";
    uint8_t f = p[12] == 255 ? 1 : p[12];
    uint32_t at = 30, more = 0;
    int      model = ZX_48;
    z.pc = W(6);
    if (z.pc == 0)
    {
        if (n < 34)
            return "Not a snapshot:";
        more = W(30);
        z.pc = W(32);
        at   = 32 + more;
        int hw = p[34];
        bool v2 = more == 23;
        if (hw == 9)
            model = ZX_PENTAGON;
        else if (v2 ? hw >= 3 : hw >= 4)
            model = ZX_128;
        if ((v2 ? hw == 2 : hw == 2) || at > n)
            return "Not a Spectrum's snapshot:";
    }
    zxModelSet(model);
    if (more == 0)
    {
        uint8_t *to = zxScratch;
        memset(to, 0, 0xC000);
        if (f & 0x20)
            snZ80(p + 30, n - 30, to, 0xC000);
        else
            memcpy(to, p + 30, n - 30 < 0xC000 ? n - 30 : 0xC000);
        sn48(to);
    }
    else
    {
        while (at + 3 <= n)
        {
            uint32_t len = W(at);
            int      page = p[at + 2], b = model != ZX_48 ? page - 3 : page == 8 ? 5 : page == 4 ? 2 : page == 5 ? 0 : -1;
            uint32_t have = len == 0xFFFF ? 0x4000 : len;
            at += 3;
            if (at + have > n)
                have = n - at;
            if (b >= 0 && b < 8)
            {
                if (len == 0xFFFF)
                    memcpy(zxBank[b], p + at, have);
                else
                    snZ80(p + at, have, zxBank[b], 0x4000);
            }
            at += have;
        }
        for (int i = 0; i < 16; i++)
            if (model != ZX_48 || (p[37] & 4))
                zxAyWrite((uint8_t)i, p[39 + i]);
        zxAy = p[38] & 15;
        if (model != ZX_48)
            zxPort7ffd(p[35]);
    }
    z.af.w  = (uint16_t)(p[0] << 8 | p[1]);
    zBC = W(2); zHL = W(4); z.sp = W(8);
    z.i = p[10];
    z.r = p[11];
    z.r7 = (uint8_t)(f << 7);
    zDE = W(13); z.bc2.w = W(15); z.de2.w = W(17); z.hl2.w = W(19);
    z.af2.w = (uint16_t)(p[21] << 8 | p[22]);
    z.iy.w = W(23); z.ix.w = W(25);
    z.iff1 = p[27] != 0;
    z.iff2 = p[28] != 0;
    z.im   = p[29] & 3;
    zxBorder = (f >> 1) & 7;
    return NULL;
}

static const char *snLoadSna(const uint8_t *p, uint32_t n)
{
    if (n < 49179)
        return "Not a snapshot:";
    zxModelSet(n >= 49183 ? ZX_128 : ZX_48);
    z.i = p[0];
    z.hl2.w = W(1); z.de2.w = W(3); z.bc2.w = W(5); z.af2.w = W(7);
    zHL = W(9); zDE = W(11); zBC = W(13); z.iy.w = W(15); z.ix.w = W(17);
    z.iff1 = z.iff2 = (p[19] & 4) != 0;
    z.r = p[20];
    z.r7 = p[20] & 0x80;
    z.af.w = W(21);
    z.sp = W(23);
    z.im = p[25] & 3;
    zxBorder = p[26] & 7;
    if (n < 49183)
    {
        sn48(p + 27);
        z.pc = (uint16_t)(zxPeek(z.sp) | (zxPeek((uint16_t)(z.sp + 1)) << 8));
        z.sp = (uint16_t)(z.sp + 2);
        return NULL;
    }
    uint8_t v = p[49181];
    z.pc = W(49179);
    memcpy(zxBank[5], p + 27, 0x4000);
    memcpy(zxBank[2], p + 27 + 0x4000, 0x4000);
    memcpy(zxBank[v & 7], p + 27 + 0x8000, 0x4000);
    uint32_t at = 49183;
    for (int b = 0; b < 8 && at + 0x4000 <= n; b++)
        if (b != 5 && b != 2 && b != (v & 7))
        {
            memcpy(zxBank[b], p + at, 0x4000);
            at += 0x4000;
        }
    zxPort7ffd(v);
    if (p[49182] != 0 && zxTrdos != NULL)
        zxBeta = true;
    return NULL;
}

static const char *snLoadSzx(const uint8_t *p, uint32_t n)
{
    if (n < 8 || memcmp(p, "ZXST", 4) != 0)
        return "Not a snapshot:";
    zxModelSet(p[6] < 2 ? ZX_48 : p[6] == 7 ? ZX_PENTAGON : ZX_128);
    for (uint32_t at = 8; at + 8 <= n;)
    {
        const uint8_t *b = p + at + 8;
        uint32_t       len = zip32(p + at + 4);
        if (len > n - at - 8)
            break;
#define B(a)    ((uint16_t)(b[a] | (b[(a) + 1] << 8)))
        if (memcmp(p + at, "Z80R", 4) == 0 && len >= 32)
        {
            z.af.w = B(0); zBC = B(2); zDE = B(4); zHL = B(6);
            z.af2.w = B(8); z.bc2.w = B(10); z.de2.w = B(12); z.hl2.w = B(14);
            z.ix.w = B(16); z.iy.w = B(18); z.sp = B(20); z.pc = B(22);
            z.i = b[24]; z.r = b[25]; z.r7 = b[25] & 0x80;
            z.iff1 = b[26] != 0; z.iff2 = b[27] != 0; z.im = b[28] & 3;
            if (len > 34 && (b[34] & 2))
                z.halt = true;
        }
        else if (memcmp(p + at, "SPCR", 4) == 0 && len >= 4)
        {
            zxBorder = b[0] & 7;
            if (zxModel != ZX_48)
                zxPort7ffd(b[1]);
        }
        else if (memcmp(p + at, "AY\0\0", 4) == 0 && len >= 18)
        {
            zxAy = b[1] & 15;
            for (int i = 0; i < 16; i++)
                zxAyWrite((uint8_t)i, b[2 + i]);
        }
        else if (memcmp(p + at, "RAMP", 4) == 0 && len > 3 && b[2] < 8)
        {
            if (!(b[0] & 1))
                memcpy(zxBank[b[2]], b + 3, len - 3 < 0x4000 ? len - 3 : 0x4000);
            else if (len > 9 && !zipInflate(b + 5, len - 9, zxBank[b[2]], 0x4000))  // zlib's: its head and its sum aside.
                return "This snapshot can't be read:";
        }
        at += 8 + len;
#undef B
    }
    return NULL;
}

static const char *snLoadSp(const uint8_t *p, uint32_t n)
{
    if (n < 38 || p[0] != 'S' || p[1] != 'P')
        return "Not a snapshot:";
    uint32_t len = W(2), to = W(4);
    zxModelSet(ZX_48);
    zBC = W(6); zDE = W(8); zHL = W(10); z.af.w = W(12); z.ix.w = W(14); z.iy.w = W(16);
    z.bc2.w = W(18); z.de2.w = W(20); z.hl2.w = W(22); z.af2.w = W(24);
    z.r = p[26]; z.r7 = p[26] & 0x80; z.i = p[27]; z.sp = W(28); z.pc = W(30);
    zxBorder = p[34] & 7;
    z.iff1 = (p[36] & 1) != 0; z.iff2 = (p[36] & 4) != 0;
    z.im = (p[36] & 8) ? 0 : (p[36] & 2) ? 2 : 1;
    for (uint32_t i = 0; i < len && 38 + i < n && to + i < 0x10000; i++)
        zxPoke((uint16_t)(to + i), p[38 + i]);
    return NULL;
#undef W
}
