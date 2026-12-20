/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuZip.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Files in a .zip
//
//                  No variables: it can be used before the plugin it belongs to is loaded.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUZIP_INL
#define NABUZIP_INL

#ifndef ZIP_HOT
#define ZIP_HOT                             // A plugin that only unpacks when it runs can have them in its RAM.
#endif

typedef struct
{
    const uint8_t *in, *end;
    uint32_t       bits;
    int            have;
    uint8_t       *out;
    uint32_t       at, size;
    bool           bad;
} t_Inflate;

typedef struct { uint16_t count[16], symbol[288]; } t_Huffman;

// Unpacked over its own zip (a SNES game: NabuMenu.c), what it writes must not reach what is still to be read.
#define ZIP_OVER(z, len)    ((z)->out < (z)->end && (z)->out + (z)->at + (len) > (z)->in)

static ZIP_HOT uint32_t zipBits(t_Inflate *z, int n)
{
    while (z->have < n)
    {
        if (z->in >= z->end)
        {
            z->bad = true;
            return 0;
        }
        z->bits |= (uint32_t)*z->in++ << z->have;
        z->have += 8;
    }
    uint32_t v = z->bits & ((1u << n) - 1);
    z->bits >>= n;
    z->have  -= n;
    return v;
}

static ZIP_HOT void zipCodes(t_Huffman *h, const uint8_t *length, int n)
{
    uint16_t offs[16];

    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < n; i++)
        h->count[length[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++)
        offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (int i = 0; i < n; i++)
    {
        if (length[i] != 0)
            h->symbol[offs[length[i]]++] = (uint16_t)i;
    }
}

static ZIP_HOT int zipSymbol(t_Inflate *z, const t_Huffman *h)
{
    int code = 0, first = 0, at = 0;

    for (int len = 1; len < 16; len++)
    {
        code |= (int)zipBits(z, 1);
        int count = h->count[len];
        if (code - count < first)
            return h->symbol[at + code - first];
        at   += count;
        first = (first + count) << 1;
        code <<= 1;
        if (z->bad)
            break;
    }
    z->bad = true;
    return 256;
}

static ZIP_HOT void zipBlock(t_Inflate *z, const t_Huffman *lit, const t_Huffman *dist)
{
    static const uint16_t lenBase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t  lenMore[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t disBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                          8193, 12289, 16385, 24577 };
    static const uint8_t  disMore[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

    while (!z->bad)
    {
        int s = zipSymbol(z, lit);
        if (s == 256)
            return;
        if (s < 256)
        {
            if (z->at >= z->size || ZIP_OVER(z, 1))
                z->bad = true;
            else
                z->out[z->at++] = (uint8_t)s;
            continue;
        }
        if (s > 285)
            z->bad = true;
        if (z->bad)
            return;
        uint32_t len = lenBase[s - 257] + zipBits(z, lenMore[s - 257]);
        int      d   = zipSymbol(z, dist);
        if (d > 29)
            z->bad = true;
        if (z->bad)
            return;
        uint32_t back = disBase[d] + zipBits(z, disMore[d]);
        if (back > z->at || z->at + len > z->size || ZIP_OVER(z, len))
        {
            z->bad = true;
            return;
        }
        for (; len > 0; len--, z->at++)
            z->out[z->at] = z->out[z->at - back];
    }
}

static ZIP_HOT bool zipInflate(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t size)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    t_Inflate z = { in, in + n, 0, 0, out, 0, size, false };
    t_Huffman lit, dist;
    uint8_t   length[320];
    bool      last = false;

    while (!last && !z.bad)
    {
        last = zipBits(&z, 1);
        uint32_t kind = zipBits(&z, 2);
        if (kind == 0)
        {
            z.bits = 0;
            z.have = 0;
            if (z.end - z.in < 4)
                return false;
            uint32_t len = z.in[0] | (z.in[1] << 8);
            z.in += 4;
            if ((uint32_t)(z.end - z.in) < len || z.at + len > size || (out < z.end && out + z.at > z.in))
                return false;
            memmove(out + z.at, z.in, len);
            z.in += len;
            z.at += len;
            continue;
        }
        if (kind == 3)
            return false;
        int nlit = 288, ndist = 30;
        if (kind == 1)
        {
            memset(length, 8, 144);
            memset(length + 144, 9, 112);
            memset(length + 256, 7, 24);
            memset(length + 280, 8, 8);
            memset(length + 288, 5, 30);
        }
        else
        {
            nlit       = (int)zipBits(&z, 5) + 257;
            ndist      = (int)zipBits(&z, 5) + 1;
            int ncode  = (int)zipBits(&z, 4) + 4;
            if (nlit > 286 || ndist > 30)
                return false;
            memset(length, 0, 19);
            for (int i = 0; i < ncode; i++)
                length[order[i]] = (uint8_t)zipBits(&z, 3);
            zipCodes(&lit, length, 19);
            for (int i = 0; i < nlit + ndist && !z.bad;)
            {
                int     s    = zipSymbol(&z, &lit), times = 1;
                uint8_t what = (uint8_t)s;
                if (s == 16)
                {
                    if (i == 0)
                        return false;
                    what  = length[i - 1];
                    times = 3 + (int)zipBits(&z, 2);
                }
                else if (s >= 17)
                {
                    what  = 0;
                    times = s == 17 ? 3 + (int)zipBits(&z, 3) : 11 + (int)zipBits(&z, 7);
                }
                if (z.bad || i + times > nlit + ndist)
                    return false;
                memset(length + i, what, (size_t)times);
                i += times;
            }
        }
        zipCodes(&lit, length, nlit);
        zipCodes(&dist, length + nlit, ndist);
        zipBlock(&z, &lit, &dist);
    }
    return !z.bad && z.at == size;
}

static inline uint32_t zip32(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Is it one? Where its directory is, and how many files it has.
static ZIP_HOT const uint8_t *zipDir(const uint8_t *zip, uint32_t size, int *files)
{
    if (size < 22)
        return NULL;
    for (uint32_t i = size - 22; ; i--)
    {
        if (zip32(zip + i) == 0x06054B50)
        {
            uint32_t at = zip32(zip + i + 16);
            *files = zip[i + 10] | (zip[i + 11] << 8);
            return at < size ? zip + at : NULL;
        }
        if (i == 0 || size - i > 65557)
            return NULL;
    }
}

// The file of that size that has that CRC, or else that name (without its folders).
static ZIP_HOT bool zipRead(const uint8_t *zip, uint32_t size, const char *name, uint32_t crc, uint8_t *out, uint32_t want)
{
    int            files;
    const uint8_t *dir = zipDir(zip, size, &files), *found = NULL;

    for (int i = 0; dir != NULL && i < files && dir + 46 <= zip + size && zip32(dir) == 0x02014B50; i++)
    {
        int len = dir[28] | (dir[29] << 8), base = 0;
        if (zip32(dir + 24) == want && dir + 46 + len <= zip + size)
        {
            for (int k = 0; k < len; k++)
            {
                if (dir[46 + k] == '/')
                    base = k + 1;
            }
            if (zip32(dir + 16) == crc)
            {
                found = dir;
                break;
            }
            if (len - base == (int)strlen(name) && strncasecmp((const char *)dir + 46 + base, name, (size_t)(len - base)) == 0)
                found = dir;
        }
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    if (found == NULL)
        return false;
    uint32_t packed = zip32(found + 20), at = zip32(found + 42);
    int      method = found[10] | (found[11] << 8);
    if (at + 30 > size || zip32(zip + at) != 0x04034B50)
        return false;
    at += 30u + (zip[at + 26] | (zip[at + 27] << 8)) + (zip[at + 28] | (zip[at + 29] << 8));
    if (at > size || packed > size - at)
        return false;
    if (method == 0 && packed == want)
    {
        memmove(out, zip + at, want);
        return true;
    }
    return method == 8 && zipInflate(zip + at, packed, out, want);
}

#endif  // NABUZIP_INL
