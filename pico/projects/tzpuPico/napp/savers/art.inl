// art.inl - drawing for the screensavers' own pictures (toasters, fishtank): shapes in a small canvas, a colour's number a
// dot, 0 nothing there; and a canvas as an F18A's or a PICO9918's sprites of 8 colours.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
typedef struct { uint8_t *p; int w, h; } t_Canvas;
typedef struct { float x, y; } t_Pt;

static inline void dot(const t_Canvas *c, int x, int y, uint8_t v)
{
    if (x >= 0 && y >= 0 && x < c->w && y < c->h)
        c->p[y * c->w + x] = v;
}

static inline void shape(const t_Canvas *c, const t_Pt *p, int n, uint8_t v)   // A dot is in it if its middle is.
{
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++)
        {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            bool  in = false;
            for (int i = 0, j = n - 1; i < n; j = i++)
                if ((p[i].y > py) != (p[j].y > py) && px < (p[j].x - p[i].x) * (py - p[i].y) / (p[j].y - p[i].y) + p[i].x)
                    in = !in;
            if (in)
                c->p[y * c->w + x] = v;
        }
}
#define SHAPE(c, v, ...) do { static const t_Pt p_[] = { __VA_ARGS__ }; shape(c, p_, (int)(sizeof(p_) / sizeof(p_[0])), v); } while (0)

static inline void oval(const t_Canvas *c, float cx, float cy, float rx, float ry, uint8_t v)
{
    for (int y = (int)(cy - ry) - 1; y <= (int)(cy + ry) + 1; y++)
        for (int x = (int)(cx - rx) - 1; x <= (int)(cx + rx) + 1; x++)
        {
            float dx = ((float)x + 0.5f - cx) / rx, dy = ((float)y + 0.5f - cy) / ry;
            if (dx * dx + dy * dy <= 1)
                dot(c, x, y, v);
        }
}

// What is there but at its edge, where it is v: a dark line round it.
static inline void outline(const t_Canvas *c, uint8_t v)
{
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++)
        {
            uint8_t *q = &c->p[y * c->w + x];
            if (*q || c->w * c->h == 0)
                continue;
            bool by = (x > 0 && q[-1] && q[-1] != v) || (x < c->w - 1 && q[1] && q[1] != v)
                   || (y > 0 && q[-c->w] && q[-c->w] != v) || (y < c->h - 1 && q[c->w] && q[c->w] != v);
            if (by)
                *q = v;
        }
}

// Plane plane (0-2) of the 16 x 16 dots at (x, y): the 32 bytes of a sprite.
static inline void plane16(const t_Canvas *c, int x, int y, int plane, uint8_t *o)
{
    for (int half = 0; half < 2; half++)
        for (int r = 0; r < 16; r++)
        {
            uint8_t b = 0;
            for (int i = 0; i < 8; i++)
                b = (uint8_t)(b << 1 | (c->p[(y + r) * c->w + x + half * 8 + i] >> plane & 1));
            *o++ = b;
        }
}

// A sprite's four bytes at (x, y), x -32 on; nothing is seen of one that is out of the picture.
static inline uint8_t *spriteAt(uint8_t *s, int x, int y, uint8_t name, uint8_t colour)
{
    if (x <= -16 || x >= W || y <= -16 || y >= H)
    {
        s[0] = 0xD1;
        s[1] = s[2] = s[3] = 0;
        return s + 4;
    }
    s[0] = (uint8_t)(y - 1);
    s[1] = (uint8_t)(x < 0 ? x + 32 : x);
    s[2] = name;
    s[3] = (uint8_t)(colour | (x < 0 ? 0x80 : 0));
    return s + 4;
}
