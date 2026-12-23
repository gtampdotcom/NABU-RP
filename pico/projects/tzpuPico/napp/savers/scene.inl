// scene.inl - a picture of a colour's number a dot for the screensavers that have one (fireworks, lava, snowfall), and its
// bytes for Graphics II: two colours for each 8 dots.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
static uint8_t scene[H * W];                    // 0-15.
static uint8_t sceneMap[16];                    // The VDP's colour for each: the same, or a TMS9918A's.
static uint8_t sceneNear[16][16];               // How far apart two of the VDP's colours are.

static const uint16_t rgbTms[16] = { 0x000, 0x000, 0x2C4, 0x5D7, 0x55E, 0x77F, 0xD54, 0x4EF, 0xF55, 0xF77, 0xDC5, 0xEC8, 0x2B3, 0xC5B, 0xCCC, 0xFFF };

static inline void sceneColours(const uint16_t *rgb, const uint8_t *tms)
{
    for (int i = 0; i < 16; i++)
        sceneMap[i] = more ? (uint8_t)i : tms[i];
    if (!more)
        rgb = rgbTms;
    for (int a = 0; a < 16; a++)
        for (int b = 0; b < 16; b++)
        {
            int dr = (rgb[a] >> 8) - (rgb[b] >> 8), dg = (rgb[a] >> 4 & 15) - (rgb[b] >> 4 & 15), db = (rgb[a] & 15) - (rgb[b] & 15);
            int d  = (3 * dr * dr + 4 * dg * dg + 2 * db * db) / 9;
            sceneNear[a][b] = (uint8_t)(a == b ? 0 : d > 254 ? 255 : d + 1);
        }
}

// Lines y0 to y1 from x0 to x1 (of 8 dots each) into p and c: the two commonest colours, a third is the nearer's. The higher
// number is the foreground; 8 dots of one colour are its background, with no dot.
static inline void sceneBytes(int x0, int x1, int y0, int y1, uint8_t *p, uint8_t *c)
{
    for (int y = y0; y < y1; y++)
        for (int x = x0 & ~7; x < x1; x += 8)
        {
            const uint8_t *s = &scene[y * W + x];
            int a = AT(x, y), one = 0;
            while (one < 8 && s[one] == s[0])
                one++;
            if (one == 8)
            {
                p[a] = 0;
                c[a] = sceneMap[s[0]];
                continue;
            }
            uint8_t v[8], n[16] = { 0 };
            for (int i = 0; i < 8; i++)
                n[v[i] = sceneMap[s[i]]]++;
            int f = v[0], g = -1;
            for (int i = 1; i < 8; i++)
                if (n[v[i]] > n[f])
                    f = v[i];
            for (int i = 0; i < 8; i++)
                if (v[i] != f && (g < 0 || n[v[i]] > n[g]))
                    g = v[i];
            if (g < 0)
            {
                p[a] = 0;
                c[a] = (uint8_t)f;
                continue;
            }
            if (f < g)
            {
                int t = f;
                f = g;
                g = t;
            }
            uint8_t b = 0;
            for (int i = 0; i < 8; i++)
                b = (uint8_t)(b << 1 | (sceneNear[v[i]][f] < sceneNear[v[i]][g]));
            p[a] = b;
            c[a] = (uint8_t)(f << 4 | g);
        }
}
