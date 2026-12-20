/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSciG.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - SCI1's screen kernel: ports and windows, saved bits, the palette, fonts and
//                  text, cels, Animate, controls, events and movement (part of NabuSci).
//
//                  Each call follows ScummVM's SCI engine (GPLv2 or later): graphics/ports.cpp,
//                  paint16.cpp, animate.cpp, compare.cpp, text16.cpp, controls16.cpp, palette16.cpp,
//                  engine/kgraphics.cpp, kevent.cpp and kmovement.cpp.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

// Signal bits of a cast member.
#define SG_STOPUPDATE   0x0001
#define SG_VIEWUPDATED  0x0002
#define SG_NOUPDATE     0x0004
#define SG_HIDDEN       0x0008
#define SG_FIXEDPRI     0x0010
#define SG_ALWAYSUPDATE 0x0020
#define SG_FORCEUPDATE  0x0040
#define SG_REMOVEVIEW   0x0080
#define SG_FROZEN       0x0100
#define SG_HITOBSTACLE  0x0400
#define SG_DOESNTTURN   0x0800
#define SG_IGNOREACTOR  0x4000
#define SG_DISPOSEME    0x8000

#define WS_TRANSPARENT  0x01
#define WS_NOFRAME      0x02
#define WS_TITLE        0x04
#define WS_TOPMOST      0x08
#define WS_USER         0x80

#define SM_ALL          (SM_VIS | SM_PRI | SM_CTL)

#ifndef SCI_HUNK_SIZE
#define SCI_HUNK_SIZE   (256u * 1024u)
#endif
#define SCI_HUNKS       96
#define SCI_PORTS       32
#define SCI_CAST        64

// What is on the screen: the visual screen as last shown. The host draws it, and sciDirty says
// where it changed since the host last looked.
static uint8_t  *sciDisp;
static t_SciRect sciDirty;
static bool      sciDirtyAny;
static uint8_t   sciScrPal[256][3];                 // The palette on the screen, intensity applied.
static uint8_t   sciIntensity[256];
static uint8_t   sciPicNotValid;
static int16_t   sciMouseX = 160, sciMouseY = 100;
static bool      sciCursorOn;
static int16_t   sciCursorView = -1, sciCursorLoop, sciCursorCel;
static int       sciSetCursorType = -1;             // 0: SCI0 style, 1: SCI1.1 style
static int       sciMoveCountInc = -1;              // Motion counts moves (1) or not (0)
static int       sciFastCast = -1;
static int       sel_palette = -1, sel_moveDone = -1, sel_isBlocked = -1, sel_looper = -1, sel_topString = -1,
                 sel_bMovCnt = -1;

static SCI_HOT bool sciRectEmpty(const t_SciRect *r) { return r->left >= r->right || r->top >= r->bottom; }
static SCI_HOT t_SciRect sciRect(int top, int left, int bottom, int right)
{
    t_SciRect r = { (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right };
    return r;
}
static SCI_HOT void sciRectClip(t_SciRect *a, const t_SciRect *c)    // Common::Rect::clip
{
    if (a->top < c->top) a->top = c->top; else if (a->top > c->bottom) a->top = c->bottom;
    if (a->left < c->left) a->left = c->left; else if (a->left > c->right) a->left = c->right;
    if (a->bottom > c->bottom) a->bottom = c->bottom; else if (a->bottom < c->top) a->bottom = c->top;
    if (a->right > c->right) a->right = c->right; else if (a->right < c->left) a->right = c->left;
}
static SCI_HOT void sciRectExtend(t_SciRect *a, const t_SciRect *b)
{
    if (b->top < a->top) a->top = b->top;
    if (b->left < a->left) a->left = b->left;
    if (b->bottom > a->bottom) a->bottom = b->bottom;
    if (b->right > a->right) a->right = b->right;
}
static SCI_HOT void sciRectGrow(t_SciRect *a, int n) { a->top -= n; a->left -= n; a->bottom += n; a->right += n; }
static SCI_HOT void sciRectMove(t_SciRect *a, int left, int top)
{
    a->bottom = (int16_t)(a->bottom - a->top + top); a->right = (int16_t)(a->right - a->left + left);
    a->top = (int16_t)top; a->left = (int16_t)left;
}
static SCI_HOT void sciRectShift(t_SciRect *a, int dx, int dy) { a->left += dx; a->right += dx; a->top += dy; a->bottom += dy; }

// ---------------------------------------------------------------------------
// Hunk memory: saved bits and palettes. Handles are 1..SCI_HUNKS.
// ---------------------------------------------------------------------------
typedef struct { uint32_t at, len; } t_SciHunk;
static uint8_t  *sciHunkMem;
static uint32_t  sciHunkSize;
static t_SciHunk sciHunks[SCI_HUNKS];

static SCI_HOT uint16_t sciHunkAlloc(uint32_t len)
{
    int slot = -1;
    len = (len + 3) & ~3u;
    if (len == 0)
        len = 4;
    for (int i = 0; i < SCI_HUNKS && slot < 0; i++)
        if (sciHunks[i].len == 0)
            slot = i;
    if (slot < 0)
        return 0;
    uint32_t a = 0;
    for (;;)
    {
        bool moved = false;
        for (int i = 0; i < SCI_HUNKS; i++)
            if (sciHunks[i].len && a < sciHunks[i].at + sciHunks[i].len && a + len > sciHunks[i].at)
            {
                a = sciHunks[i].at + sciHunks[i].len;
                moved = true;
            }
        if (!moved)
            break;
    }
    if (a + len > sciHunkSize)
        return 0;
    sciHunks[slot].at = a;
    sciHunks[slot].len = len;
    return (uint16_t)(slot + 1);
}
static SCI_HOT uint8_t *sciHunkPtr(uint16_t h)
{
    return (h >= 1 && h <= SCI_HUNKS && sciHunks[h - 1].len) ? sciHunkMem + sciHunks[h - 1].at : NULL;
}
static SCI_HOT void sciHunkFree(uint16_t h)
{
    if (h >= 1 && h <= SCI_HUNKS)
        sciHunks[h - 1].len = 0;
}

// ---------------------------------------------------------------------------
// The palette. sciPal is the system palette; sciPalFlag its used flags.
// ---------------------------------------------------------------------------
static SCI_HOT void sciPalOnScreen(void)
{
    for (int i = 0; i < 256; i++)
        for (int k = 0; k < 3; k++)
        {
            int v = sciPal[i][k] * sciIntensity[i] / 100;
            sciScrPal[i][k] = (uint8_t)(v > 255 ? 255 : v);
        }
    sciPalNew = true;
}

static SCI_HOT int sciMatchColor(int r, int g, int b)    // | 0x8000 when exact
{
    int best = 0x7FFF, bestNr = 255, diff = 0;
    for (int i = 0; i < 256; i++)
    {
        if (!sciPalFlag[i])
            continue;
        diff = abs(sciPal[i][0] - r) + abs(sciPal[i][1] - g) + abs(sciPal[i][2] - b);
        if (diff <= best)
        {
            best = diff;
            bestNr = i;
        }
    }
    return diff == 0 ? (bestNr | 0x8000) : bestNr;
}

// Merges 256 x (used, r, g, b) into the system palette (SCI0/1: real merging). map, if given,
// gets where each colour went. True when the system palette changed.
static SCI_HOT bool sciPalMerge(const uint8_t *src, uint8_t *map, bool force)
{
    bool changed = false;
    for (int i = 1; i < 255; i++)
    {
        const uint8_t *c = src + 4 * i;
        if (!c[0])
            continue;
        if (force || !sciPalFlag[i])
        {
            sciPalFlag[i] = c[0];
            if (c[1] != sciPal[i][0] || c[2] != sciPal[i][1] || c[3] != sciPal[i][2])
            {
                sciPal[i][0] = c[1]; sciPal[i][1] = c[2]; sciPal[i][2] = c[3];
                changed = true;
            }
            if (map) map[i] = (uint8_t)i;
            continue;
        }
        if (sciPal[i][0] == c[1] && sciPal[i][1] == c[2] && sciPal[i][2] == c[3])
        {
            if (map) map[i] = (uint8_t)i;
            continue;
        }
        int res = sciMatchColor(c[1], c[2], c[3]);
        if (res & 0x8000)
        {
            if (map) map[i] = (uint8_t)res;
            continue;
        }
        int j = 1;
        for (; j < 256; j++)
            if (!sciPalFlag[j])
            {
                sciPalFlag[j] = c[0];
                sciPal[j][0] = c[1]; sciPal[j][1] = c[2]; sciPal[j][2] = c[3];
                if (map) map[i] = (uint8_t)j;
                changed = true;
                break;
            }
        if (j == 256)
        {
            if (map) map[i] = (uint8_t)res;
            sciPalFlag[res & 0xFF] |= 0x10;
        }
    }
    for (int i = 0; i < 256; i++)
        sciPalUsed[i] = sciPalFlag[i] != 0;
    sciPalStamp++;
    return changed;
}

// A palette resource or a view's palette in 256 x (used, r, g, b), in buf.
static SCI_HOT bool sciPalFromData(const uint8_t *d, uint32_t len, uint8_t *buf)
{
    memset(buf, 0, 1024);
    if (len < 37)
        return false;
    if ((d[0] == 0 && d[1] == 1) || (d[0] == 0 && d[1] == 0 && sciLe16(d + 29) == 0))
    {
        if (len < 260 + 1024)
            return false;
        memcpy(buf, d + 260, 1024);
        return true;
    }
    int format = d[32], start = d[25], count = sciLe16(d + 29);
    uint32_t at = 37;
    for (int c = start; c < start + count && c < 256; c++)
    {
        if (format == 1)
        {
            if (at + 3 > len) break;
            buf[4 * c] = 1; buf[4 * c + 1] = d[at]; buf[4 * c + 2] = d[at + 1]; buf[4 * c + 3] = d[at + 2];
            at += 3;
        }
        else
        {
            if (at + 4 > len) break;
            memcpy(buf + 4 * c, d + at, 4);
            at += 4;
        }
    }
    return true;
}

// set(): merge unless already merged since the last change, show it if the picture is valid.
static SCI_HOT void sciPalSetFrom(const uint8_t *src, uint8_t *map, bool force)
{
    bool changed = sciPalMerge(src, map, force);
    if (changed && sciPicNotValid == 0)
        sciPalOnScreen();
}

// The colour map of a view: its own palette merged in when the system palette changed.
typedef struct { int16_t num; uint16_t stamp; uint8_t map[256]; } t_SciVMap;
static t_SciVMap sciVMaps[6];
static int       sciVMapNext;
static uint8_t   sciIdentity[256];

static SCI_HOT const uint8_t *sciViewMap(int num, const uint8_t *v, uint32_t len)
{
    uint16_t po = sciLe16(v + 6);
    if (po == 0 || po == 0x100 || po >= len)
        return sciIdentity;
    t_SciVMap *e = NULL;
    for (int i = 0; i < 6; i++)
        if (sciVMaps[i].num == num)
            e = &sciVMaps[i];
    if (e && e->stamp == sciPalStamp)
        return e->map;
    static uint8_t buf[1024];
    if (!sciPalFromData(v + po, len - po, buf))
        return sciIdentity;
    if (e == NULL)
    {
        e = &sciVMaps[sciVMapNext];
        sciVMapNext = (sciVMapNext + 1) % 6;
        e->num = (int16_t)num;
        memcpy(e->map, sciIdentity, 256);
    }
    sciPalSetFrom(buf, e->map, false);
    e->stamp = sciPalStamp;
    return e->map;
}

static SCI_HOT bool sciPalFromResource(int n, bool force)
{
    uint32_t len;
    uint8_t *d = sciLoad(11, n, &len);
    static uint8_t buf[1024];
    if (d == NULL || !sciPalFromData(d, len, buf))
        return false;
    sciPalSetFrom(buf, NULL, force);
    return true;
}

// ---------------------------------------------------------------------------
// Ports and windows
// ---------------------------------------------------------------------------
typedef struct
{
    uint16_t  id;
    bool      used, isWin, drawn, greyed;
    int16_t   top, left;                            // The origin on the screen.
    t_SciRect rect;                                 // In its own coordinates.
    int16_t   curTop, curLeft, fontHeight, fontId, penClr, backClr, penMode;
    uint16_t  style, saveMask, hSaved1, hSaved2;
    uint8_t   counterTillFree;
    t_SciRect dims, restoreRect;
    char      title[48];
} t_SciPort;

static t_SciPort  sciPorts[SCI_PORTS];              // [1]: the window manager's, [2]: the picture's.
static t_SciPort  sciMenuPort;
static t_SciPort *sciCur;
static t_SciPort *sciWList[SCI_PORTS + 2];          // Front first; the back one is in front on the screen.
static int        sciWListN;
static int        sciFreeCounter;
static int16_t    sciBandBottomP = 189;
#define sciWmgr   (&sciPorts[1])
#define sciPicW   (&sciPorts[2])

static SCI_HOT t_SciPort *sciSetPort(t_SciPort *p) { t_SciPort *o = sciCur; sciCur = p; return o; }

static SCI_HOT t_SciPort *sciPortById(uint16_t id)
{
    if (id == 0xFFFF) return &sciMenuPort;
    if (id <= 1) return sciWmgr;
    if (id < SCI_PORTS && sciPorts[id].used) return &sciPorts[id];
    return NULL;
}

// Fonts. The resource is looked up for each use: it may move when others load.
static SCI_HOT const uint8_t *sciFont(int id)
{
    uint32_t len;
    const uint8_t *f = sciLoad(SR_FONT, id, &len);
    if (f == NULL)
        f = sciLoad(SR_FONT, id & 0x7FF, &len);
    return f;
}
static SCI_HOT int sciCharW(int c)
{
    const uint8_t *f = sciFont(sciCur->fontId);
    if (f == NULL || c >= sciLe16(f + 2))
        return 0;
    return f[sciLe16(f + 6 + 2 * c)];
}
static SCI_HOT void sciSetFont(int id)
{
    const uint8_t *f = sciFont(id);
    sciCur->fontId = (int16_t)id;
    sciCur->fontHeight = f ? (int16_t)sciLe16(f + 4) : 8;
}
static SCI_HOT void sciCharDraw(int c, int top, int left, int color, bool greyed)
{
    const uint8_t *f = sciFont(sciCur->fontId);
    if (f == NULL || c >= sciLe16(f + 2))
        return;
    const uint8_t *d = f + sciLe16(f + 6 + 2 * c);
    int w = d[0], h = d[1];
    uint8_t b = 0, mask = 0xFF;
    int greyedTop = top;
    d += 2;
    for (int y = 0; y < h; y++)
    {
        if (greyed)
            mask = ((greyedTop++) % 2) ? 0xAA : 0x55;
        for (int x = 0; x < w; x++)
        {
            if ((x & 7) == 0)
                b = *d++ & mask;
            if (b & 0x80)
            {
                int sx = left + x, sy = top + y;
                if (sx >= 0 && sx < SCI_W && sy >= 0 && sy < SCI_H)
                    sciVis[sy * SCI_W + sx] = (uint8_t)color;
            }
            b <<= 1;
        }
    }
}

static SCI_HOT void sciOpenPort(t_SciPort *p)
{
    p->fontId = 0;
    p->fontHeight = 8;
    t_SciPort *o = sciSetPort(p);
    sciSetFont(0);
    sciSetPort(o);
    p->top = p->left = 0;
    p->greyed = false;
    p->penClr = 0;
    p->backClr = SCI_WHITE;
    p->penMode = 0;
    p->rect = sciRect(0, 0, SCI_H, SCI_W);
}

static SCI_HOT void sciOffsetRect(t_SciRect *r) { sciRectShift(r, sciCur->left, sciCur->top); }
static SCI_HOT void sciSetOrigin(int left, int top) { sciCur->left = (int16_t)(left & 0xFFFE); sciCur->top = (int16_t)top; }

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------
static SCI_HOT void sciShowRect(t_SciRect r)        // On the screen coordinates: to the display.
{
    t_SciRect s = sciRect(0, 0, SCI_H, SCI_W);
    sciRectClip(&r, &s);
    if (sciRectEmpty(&r))
        return;
    for (int y = r.top; y < r.bottom; y++)
        memcpy(sciDisp + y * SCI_W + r.left, sciVis + y * SCI_W + r.left, (size_t)(r.right - r.left));
    if (!sciDirtyAny) { sciDirty = r; sciDirtyAny = true; }
    else              sciRectExtend(&sciDirty, &r);
}

static SCI_HOT void sciBitsShow(t_SciRect r)
{
    sciRectClip(&r, &sciCur->rect);
    if (sciRectEmpty(&r))
        return;
    sciOffsetRect(&r);
    r.left &= ~1;
    r.right = (int16_t)((r.right + 1) & ~1);
    sciShowRect(r);
}

static SCI_HOT void sciFillRect(t_SciRect r, int flags, int color, int pri, int ctl)
{
    sciRectClip(&r, &sciCur->rect);
    if (sciRectEmpty(&r))
        return;
    int mode = sciCur->penMode;
    sciOffsetRect(&r);
    t_SciRect s = sciRect(0, 0, SCI_H, SCI_W);
    sciRectClip(&r, &s);
    if (flags & SM_VIS)
    {
        for (int y = r.top; y < r.bottom; y++)
            for (int x = r.left; x < r.right; x++)
            {
                uint8_t *p = sciVis + y * SCI_W + x;
                if (mode == 2)
                {
                    if (*p == (uint8_t)color)    *p = (uint8_t)pri;
                    else if (*p == (uint8_t)pri) *p = (uint8_t)color;
                }
                else
                    *p = (uint8_t)color;
            }
    }
    if (flags < 2)
        return;
    flags &= SM_PRI | SM_CTL;
    pri &= 15;
    ctl &= 15;
    for (int y = r.top; y < r.bottom; y++)
        for (int x = r.left; x < r.right; x++)
        {
            int o = y * SCI_W + x;
            if (mode != 2)
            {
                if (flags & SM_PRI) sciPri[o] = (uint8_t)pri;
                if (flags & SM_CTL) sciCtl[o] = (uint8_t)ctl;
            }
            else
            {
                if (flags & SM_PRI) sciPri[o] = !sciPri[o];
                if (flags & SM_CTL) sciCtl[o] = !sciCtl[o];
            }
        }
}

static SCI_HOT void sciEraseRect(t_SciRect r) { sciFillRect(r, SM_VIS, sciCur->backClr, 0, 0); }
static SCI_HOT void sciPaintRect(t_SciRect r) { sciFillRect(r, SM_VIS, sciCur->penClr, 0, 0); }
static SCI_HOT void sciInvertRect(t_SciRect r)
{
    int16_t old = sciCur->penMode;
    sciCur->penMode = 2;
    sciFillRect(r, SM_VIS, sciCur->penClr, sciCur->backClr, 0);
    sciCur->penMode = old;
}
static SCI_HOT void sciFrameRect(t_SciRect rect)
{
    t_SciRect r = rect;
    r.right = (int16_t)(rect.left + 1);  sciPaintRect(r);
    r.right = rect.right; r.left = (int16_t)(rect.right - 1); sciPaintRect(r);
    r.left = rect.left; r.bottom = (int16_t)(rect.top + 1); sciPaintRect(r);
    r.bottom = rect.bottom; r.top = (int16_t)(rect.bottom - 1); sciPaintRect(r);
}

// Saved bits: rect (screen), mask, then the planes. The display is not kept: only showing changes it.
static SCI_HOT uint16_t sciBitsSave(t_SciRect r, int mask)
{
    sciRectClip(&r, &sciCur->rect);
    if (sciRectEmpty(&r))
        return 0;
    sciOffsetRect(&r);
    t_SciRect s = sciRect(0, 0, SCI_H, SCI_W);
    sciRectClip(&r, &s);
    if (sciRectEmpty(&r))
        return 0;
    int w = r.right - r.left, h = r.bottom - r.top, planes = !!(mask & SM_VIS) + !!(mask & SM_PRI) + !!(mask & SM_CTL);
    uint16_t hd = sciHunkAlloc(10u + (uint32_t)(w * h * planes));
    uint8_t *p = sciHunkPtr(hd);
    if (p == NULL)
        return 0;
    memcpy(p, &r, 8);
    p[8] = (uint8_t)mask;
    p += 10;
    const uint8_t *src[3] = { sciVis, sciPri, sciCtl };
    for (int k = 0; k < 3; k++)
    {
        if (!(mask & (1 << k)))
            continue;
        for (int y = r.top; y < r.bottom; y++, p += w)
            memcpy(p, src[k] + y * SCI_W + r.left, (size_t)w);
    }
    return hd;
}
static SCI_HOT bool sciBitsRect(uint16_t hd, t_SciRect *r)
{
    uint8_t *p = sciHunkPtr(hd);
    if (p == NULL)
        return false;
    memcpy(r, p, 8);
    return true;
}
static SCI_HOT void sciBitsRestore(uint16_t hd)
{
    uint8_t *p = sciHunkPtr(hd);
    if (p == NULL)
        return;
    t_SciRect r;
    memcpy(&r, p, 8);
    int mask = p[8], w = r.right - r.left;
    p += 10;
    uint8_t *dst[3] = { sciVis, sciPri, sciCtl };
    for (int k = 0; k < 3; k++)
    {
        if (!(mask & (1 << k)))
            continue;
        for (int y = r.top; y < r.bottom; y++, p += w)
            memcpy(dst[k] + y * SCI_W + r.left, p, (size_t)w);
    }
    sciHunkFree(hd);
}
static SCI_HOT void sciBitsFree(uint16_t hd) { sciHunkFree(hd); }

// Cels. The bitmap is unpacked into the scratch area: nothing may load while it is in use.
static SCI_HOT const uint8_t *sciCelBits(int view, int loop, int cel, t_SciCel *c, const uint8_t **map)
{
    uint32_t len;
    const uint8_t *v = sciLoad(SR_VIEW, view, &len);
    if (v == NULL || !sciCel(v, loop, cel, c))
        return NULL;
    if (map)
        *map = sciViewMap(view, v, len);
    int n = c->w * c->h;
    if (n <= 0 || n > 0x20000)
        return NULL;
    uint8_t *out = sciScratch;
    memset(out, c->key, (size_t)n);
    const uint8_t *r = c->rle;
    int p = 0;
    while (p < n)
    {
        uint8_t b = *r++;
        int run = b & 0x3F;
        switch (b & 0xC0)
        {
        case 0x40:
            run += 64;
            /* fall through */
        case 0x00:
            while (run-- > 0) { uint8_t px = *r++; if (p < n) out[p++] = px; }
            break;
        case 0x80:
        {
            uint8_t px = *r++;
            while (run-- > 0 && p < n) out[p++] = px;
            break;
        }
        default:
            p += run;
            break;
        }
    }
    if (c->mirror)
        for (int y = 0; y < c->h; y++)
        {
            uint8_t *row = out + y * c->w;
            for (int a = 0, z = c->w - 1; a < z; a++, z--) { uint8_t t = row[a]; row[a] = row[z]; row[z] = t; }
        }
    return out;
}

static SCI_HOT bool sciCelInfo(int view, int loop, int cel, t_SciCel *c)
{
    uint32_t len;
    const uint8_t *v = sciLoad(SR_VIEW, view, &len);
    return v && sciCel(v, loop, cel, c);
}

static SCI_HOT t_SciRect sciGetCelRect(int view, int loop, int cel, int x, int y, int z)
{
    t_SciCel c;
    if (!sciCelInfo(view, loop, cel, &c))
        return sciRect(y, x, y, x);
    return sciCelRect(&c, x, y, z);
}

static SCI_HOT void sciDrawCel(int view, int loop, int cel, t_SciRect celRect, int pri)
{
    t_SciRect clip = celRect;
    sciRectClip(&clip, &sciCur->rect);
    if (sciRectEmpty(&clip))
        return;
    t_SciRect tr = clip;
    sciOffsetRect(&tr);
    t_SciCel c;
    const uint8_t *map;
    const uint8_t *bits = sciCelBits(view, loop, cel, &c, &map);
    if (bits == NULL)
        return;
    int w = clip.right - clip.left, h = clip.bottom - clip.top;
    if (w > c.w) w = c.w;
    if (h > c.h) h = c.h;
    bits += (clip.top - celRect.top) * c.w + (clip.left - celRect.left);
    uint8_t mask = pri > 15 ? SM_VIS : SM_VIS | SM_PRI;
    for (int y = 0; y < h; y++, bits += c.w)
    {
        int y2 = tr.top + y;
        if (y2 < 0 || y2 >= SCI_H)
            continue;
        for (int x = 0; x < w; x++)
        {
            uint8_t col = bits[x];
            int x2 = tr.left + x;
            if (col == c.key || x2 < 0 || x2 >= SCI_W)
                continue;
            int o = y2 * SCI_W + x2;
            if (pri >= sciPri[o])
            {
                sciVis[o] = map[col];
                if (mask & SM_PRI)
                    sciPri[o] = (uint8_t)pri;
            }
        }
    }
}

static SCI_HOT void sciDrawCelAndShow(int view, int loop, int cel, int left, int top, int pri)
{
    t_SciCel c;
    if (!sciCelInfo(view, loop, cel, &c))
        return;
    t_SciRect r = sciRect(top, left, top + c.h, left + c.w);
    sciDrawCel(view, loop, cel, r, pri);
    if (!sciPicNotValid)
        sciBitsShow(r);
}

// Priority bands
static SCI_HOT void sciBandsInit(int top, int bottom)
{
    sciBandsEq(top, bottom);
    sciBandBottomP = (int16_t)(bottom >= SCI_H ? SCI_H - 1 : bottom);
}
static SCI_HOT int sciCoordToPri(int y)
{
    if (y < 0) return sciBand[0];
    if (y > sciBandBottomP) return sciBand[sciBandBottomP];
    return sciBand[y];
}
static SCI_HOT int sciPriToCoord(int p)
{
    if (p <= 14)
        for (int y = 0; y <= sciBandBottomP; y++)
            if (sciBand[y] == p)
                return y;
    return sciBandBottomP;
}

// ---------------------------------------------------------------------------
// Windows
// ---------------------------------------------------------------------------
static SCI_HOT void sciWListRemove(t_SciPort *p)
{
    for (int i = 0; i < sciWListN; i++)
        if (sciWList[i] == p)
        {
            memmove(&sciWList[i], &sciWList[i + 1], sizeof(sciWList[0]) * (size_t)(sciWListN - i - 1));
            sciWListN--;
            return;
        }
}
static SCI_HOT int sciWListFind(t_SciPort *p)
{
    for (int i = 0; i < sciWListN; i++)
        if (sciWList[i] == p)
            return i;
    return -1;
}

static SCI_HOT void sciFreeWindow(t_SciPort *w)
{
    sciBitsFree(w->hSaved1);
    sciBitsFree(w->hSaved2);
    w->used = false;
}

static void sciTextBox(const char *text, bool show, t_SciRect rect, int align, int fontId);

static SCI_HOT void sciDrawWindow(t_SciPort *w)
{
    if (w->drawn)
        return;
    int style = w->style;
    w->drawn = true;
    t_SciPort *old = sciSetPort(sciWmgr);
    sciCur->penClr = 0;
    if (!(style & WS_TRANSPARENT))
    {
        w->hSaved1 = sciBitsSave(w->restoreRect, SM_VIS);
        if (w->saveMask & SM_PRI)
        {
            w->hSaved2 = sciBitsSave(w->restoreRect, SM_PRI);
            if (!(style & WS_USER))
                sciFillRect(w->restoreRect, SM_PRI, 0, 15, 0);
        }
    }
    if (!(style & WS_USER))
    {
        t_SciRect r = w->dims;
        if (!(style & WS_NOFRAME))
        {
            r.top++; r.left++;
            sciFrameRect(r);
            sciRectShift(&r, -1, -1);
            sciFrameRect(r);
            if (style & WS_TITLE)
            {
                sciRectGrow(&r, -1);
                sciFillRect(r, SM_VIS, 0, 0, 0);
                if (w->title[0])
                {
                    int16_t oc = sciCur->penClr;
                    sciCur->penClr = SCI_WHITE;
                    sciTextBox(w->title, true, r, 1, 0);
                    sciCur->penClr = oc;
                }
                sciRectGrow(&r, 1);
                r.bottom = (int16_t)(w->dims.bottom - 1);
                r.top += 9;
            }
            sciRectGrow(&r, -1);
        }
        if (!(style & WS_TRANSPARENT))
            sciFillRect(r, SM_VIS, w->backClr, 0, 0);
        sciBitsShow(w->dims);
    }
    sciSetPort(old);
}

static SCI_HOT t_SciPort *sciAddWindow(t_SciRect dims, const t_SciRect *restoreRect, const char *title, int style, int pri, bool draw)
{
    int id = 2;
    while (id < SCI_PORTS && sciPorts[id].used)
    {
        if (sciPorts[id].counterTillFree)
        {
            sciFreeWindow(&sciPorts[id]);
            sciFreeCounter--;
            break;
        }
        id++;
    }
    if (id >= SCI_PORTS)
        return NULL;
    t_SciPort *w = &sciPorts[id];
    memset(w, 0, sizeof(*w));
    w->id = (uint16_t)id; w->used = true; w->isWin = true;
    if (style & WS_TOPMOST)
    {
        memmove(&sciWList[1], &sciWList[0], sizeof(sciWList[0]) * (size_t)sciWListN);
        sciWList[0] = w;
    }
    else
        sciWList[sciWListN] = w;
    sciWListN++;
    sciOpenPort(w);
    t_SciRect r = dims;
    r.left &= ~1;
    if (r.right - r.left > SCI_W)
    {
        r.left = 0;
        r.right = SCI_W - 1;
        if (style != WS_USER && !(style & WS_NOFRAME))
            r.right--;
    }
    w->rect = r;
    if (restoreRect)
        w->restoreRect = *restoreRect;
    w->style = (uint16_t)style;
    w->hSaved1 = w->hSaved2 = 0;
    w->drawn = false;
    if (!(style & WS_TRANSPARENT))
        w->saveMask = (uint16_t)(pri == -1 ? SM_VIS : SM_VIS | SM_PRI);
    if (title && (style & WS_TITLE))
    {
        strncpy(w->title, title, sizeof(w->title) - 1);
        w->title[sizeof(w->title) - 1] = 0;
    }
    r = w->rect;
    if (style != WS_USER && !(style & WS_NOFRAME))
    {
        sciRectGrow(&r, 1);
        if (style & WS_TITLE)
        {
            r.top -= 10;
            r.bottom++;
        }
    }
    w->dims = r;
    t_SciRect wm = sciWmgr->rect;
    int oldtop = w->dims.top, oldleft = w->dims.left;
    if (wm.top > w->dims.top)
    {
        sciRectMove(&w->dims, w->dims.left, wm.top);
        if (restoreRect) sciRectMove(&w->restoreRect, w->restoreRect.left, wm.top);
    }
    if (wm.bottom < w->dims.bottom)
    {
        sciRectMove(&w->dims, w->dims.left, wm.bottom - w->dims.bottom + w->dims.top);
        if (restoreRect) sciRectMove(&w->restoreRect, w->restoreRect.left, wm.bottom - w->restoreRect.bottom + w->restoreRect.top);
    }
    if (wm.right < w->dims.right)
    {
        sciRectMove(&w->dims, wm.right + w->dims.left - w->dims.right, w->dims.top);
        if (restoreRect) sciRectMove(&w->restoreRect, wm.right + w->restoreRect.left - w->restoreRect.right, w->restoreRect.top);
    }
    if (wm.left > w->dims.left)
    {
        sciRectMove(&w->dims, wm.left, w->dims.top);
        if (restoreRect) sciRectMove(&w->restoreRect, wm.left, w->restoreRect.top);
    }
    sciRectMove(&w->rect, w->rect.left + w->dims.left - oldleft, w->rect.top + w->dims.top - oldtop);
    if (restoreRect == NULL)
        w->restoreRect = w->dims;
    if (draw)
        sciDrawWindow(w);
    sciSetPort(w);
    sciSetOrigin(w->rect.left, w->rect.top + sciWmgr->top);
    sciRectMove(&w->rect, 0, 0);
    return w;
}

static SCI_HOT void sciUpdateWindow(t_SciPort *w)
{
    if (w->saveMask && w->drawn)
    {
        uint16_t h = sciBitsSave(w->restoreRect, SM_VIS);
        sciBitsRestore(w->hSaved1);
        w->hSaved1 = h;
        if (w->saveMask & SM_PRI)
        {
            h = sciBitsSave(w->restoreRect, SM_PRI);
            sciBitsRestore(w->hSaved2);
            w->hSaved2 = h;
        }
    }
}

static SCI_HOT void sciBeginUpdate(t_SciPort *w)
{
    t_SciPort *old = sciSetPort(sciWmgr);
    int end = sciWListFind(w);
    for (int i = sciWListN - 1; i > end && i >= 0; i--)
        if (sciWList[i]->isWin)
            sciUpdateWindow(sciWList[i]);
    sciSetPort(old);
}

static SCI_HOT void sciEndUpdate(t_SciPort *w)
{
    t_SciPort *old = sciSetPort(sciWmgr);
    int at = sciWListFind(w);
    if (at >= 0)
        for (int i = at + 1; i < sciWListN; i++)
            if (sciWList[i]->isWin)
                sciUpdateWindow(sciWList[i]);
    sciSetPort(old);
}

static void sciReAnimate(t_SciRect r);

static SCI_HOT void sciRedrawBox(t_SciRect r)
{
    sciRectShift(&r, sciCur->left, sciCur->top);
    t_SciPort *old = sciSetPort(sciPicW);
    sciRectShift(&r, -sciCur->left, -sciCur->top);
    sciReAnimate(r);
    sciSetPort(old);
}

static SCI_HOT void sciRemoveWindow(t_SciPort *w, bool reanimate)
{
    sciSetPort(sciWmgr);
    sciBitsRestore(w->hSaved1);
    w->hSaved1 = 0;
    sciBitsRestore(w->hSaved2);
    w->hSaved2 = 0;
    if (!reanimate)
        sciBitsShow(w->restoreRect);
    else
        sciRedrawBox(w->restoreRect);
    sciWListRemove(w);
    sciSetPort(sciWListN ? sciWList[sciWListN - 1] : sciWmgr);
    w->counterTillFree = 15;
    sciFreeCounter++;
}

static SCI_HOT void sciPortsInit(void)
{
    memset(sciPorts, 0, sizeof(sciPorts));
    sciWListN = 0;
    sciFreeCounter = 0;
    sciCur = &sciMenuPort;
    memset(&sciMenuPort, 0, sizeof(sciMenuPort));
    sciMenuPort.id = 0xFFFF; sciMenuPort.used = true;
    sciOpenPort(&sciMenuPort);
    sciSetFont(0);
    sciMenuPort.rect = sciRect(0, 0, SCI_H, SCI_W);
    t_SciPort *wm = sciWmgr;
    wm->id = 1; wm->used = true;
    sciOpenPort(wm);
    sciSetPort(wm);
    sciSetOrigin(0, 10);
    wm->rect.bottom = SCI_H - 10;
    wm->rect.right = SCI_W;
    sciRectMove(&wm->rect, 0, 0);
    wm->curTop = wm->curLeft = 0;
    sciWList[0] = wm;
    sciWListN = 1;
    sciAddWindow(sciRect(10, 0, SCI_H, SCI_W), NULL, NULL, WS_TRANSPARENT | WS_NOFRAME, 0, true);
    sciBandsInit(42, 190);
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
static SCI_HOT int sciGetLongest(const char **tp, int maxWidth)
{
    const char *t = *tp, *lastSpacePtr = NULL;
    int lastSpaceCount = 0, cnt = 0, tempWidth = 0, result;
    int16_t prevFont = sciCur->fontId, prevPen = sciCur->penClr;
    for (;;)
    {
        uint8_t c = (uint8_t)*t;
        if (c == 0x0D || c == 0x0A || c == 0)
        {
            if (c == 0x0D && (uint8_t)t[1] == 0x0A) { cnt++; t++; }
            if (c != 0) { cnt++; t++; }
            sciSetFont(prevFont);
            sciCur->penClr = prevPen;
            *tp = t;
            return cnt;
        }
        if (c == ' ')
        {
            lastSpaceCount = cnt;
            lastSpacePtr = t + 1;
        }
        tempWidth += sciCharW(c);
        if (tempWidth > maxWidth)
            break;
        cnt++; t++;
    }
    if (lastSpaceCount)
    {
        result = lastSpaceCount;
        t = lastSpacePtr;
        while (*t == ' ')
            t++;
    }
    else
        result = cnt;
    sciSetFont(prevFont);
    sciCur->penClr = prevPen;
    *tp = t;
    return result;
}

static SCI_HOT void sciTextWidth(const char *text, int len, int *w, int *h)
{
    *w = *h = 0;
    while (len-- > 0)
    {
        uint8_t c = (uint8_t)*text++;
        if (*h < sciCur->fontHeight)
            *h = sciCur->fontHeight;
        if (c != 0x0A && c != 0x0D)
            *w += sciCharW(c);
    }
}

static SCI_HOT int sciTextSize(t_SciRect *rect, const char *text, int fontId, int maxWidth)
{
    int16_t prevFont = sciCur->fontId, prevPen = sciCur->penClr;
    int maxTextWidth = 0, w, h;
    if (fontId != -1)
        sciSetFont(fontId);
    rect->top = rect->left = 0;
    if (maxWidth < 0)
    {
        sciTextWidth(text, (int)strlen(text), &w, &h);
        rect->bottom = (int16_t)h;
        rect->right = (int16_t)w;
    }
    else
    {
        rect->right = (int16_t)(maxWidth ? maxWidth : 192);
        const char *cur = text, *line = text;
        int total = 0;
        while (*cur)
        {
            int n = sciGetLongest(&cur, rect->right);
            if (n == 0)
                break;
            sciTextWidth(line, n, &w, &h);
            if (w > maxTextWidth) maxTextWidth = w;
            total += h;
            line = cur;
        }
        rect->bottom = (int16_t)total;
        rect->right = (int16_t)(maxWidth ? maxWidth : (rect->right < maxTextWidth ? rect->right : maxTextWidth));
    }
    sciSetFont(prevFont);
    sciCur->penClr = prevPen;
    return rect->right;
}

static SCI_HOT void sciTextDraw(const char *text, int len)
{
    t_SciRect r;
    r.top = sciCur->curTop;
    r.bottom = (int16_t)(r.top + sciCur->fontHeight);
    while (len-- > 0)
    {
        uint8_t c = (uint8_t)*text++;
        if (c == 0x0A || c == 0x0D || c == 0)
            continue;
        int w = sciCharW(c);
        if (sciCur->penMode == 1)
        {
            r.left = sciCur->curLeft;
            r.right = (int16_t)(r.left + w);
            sciEraseRect(r);
        }
        sciCharDraw(c, sciCur->top + sciCur->curTop, sciCur->left + sciCur->curLeft, sciCur->penClr, sciCur->greyed);
        sciCur->curLeft = (int16_t)(sciCur->curLeft + w);
    }
}

static SCI_HOT void sciTextShow(const char *text, int len)
{
    t_SciRect r;
    r.top = sciCur->curTop;
    r.bottom = (int16_t)(r.top + sciCur->fontHeight);
    r.left = sciCur->curLeft;
    sciTextDraw(text, len);
    r.right = sciCur->curLeft;
    sciBitsShow(r);
}

static SCI_HOT void sciTextBox(const char *text, bool show, t_SciRect rect, int align, int fontId)
{
    int16_t prevFont = sciCur->fontId, prevPen = sciCur->penClr;
    const char *cur = text, *line = text;
    int hline = 0, w, h, rw = rect.right - rect.left;
    if (fontId != -1)
        sciSetFont(fontId);
    while (*cur)
    {
        int n = sciGetLongest(&cur, rw);
        if (n == 0)
            break;
        sciTextWidth(line, n, &w, &h);
        int offset = align == -1 ? rw - w : align == 1 ? (rw - w) / 2 : 0;
        sciCur->curLeft = (int16_t)(rect.left + offset);
        sciCur->curTop = (int16_t)(rect.top + hline);
        if (show)
            sciTextShow(line, n);
        else
            sciTextDraw(line, n);
        hline += h;
        line = cur;
    }
    sciSetFont(prevFont);
    sciCur->penClr = prevPen;
}

// A string argument: the heap, or a text resource reference below 1000.
static SCI_HOT const char *sciArgText(uint16_t v, uint16_t index)
{
    return v < 1000 ? sciText(v, index) : sciStr(v);
}

// ---------------------------------------------------------------------------
// Animate
// ---------------------------------------------------------------------------
typedef struct
{
    uint16_t  obj, signal, castHandle;
    int16_t   order, view, loop, cel, x, y, z, pri;
    t_SciRect celRect;
    bool      showBits;
} t_SciCast;
static t_SciCast sciCast[SCI_CAST], sciLastCast[SCI_CAST];
static int       sciCastN, sciLastCastN;

static SCI_HOT bool sciNodeAlive(uint16_t n)
{
    return n >= SH_FREE + 2 && (sciW((uint16_t)(n - 2)) & 1) && (sciW((uint16_t)(n - 2)) & 0xFFFE) >= 10;
}

static SCI_HOT void sciMakeSortedList(uint16_t list)
{
    sciCastN = 0;
    sciLastCastN = 0;
    for (uint16_t n = sciW(list); n && sciCastN < SCI_CAST; n = sciW((uint16_t)(n + LN_NEXT)))
    {
        t_SciCast *e = &sciCast[sciCastN];
        uint16_t o = sciW((uint16_t)(n + LN_VAL));
        e->obj = o; e->castHandle = 0; e->order = (int16_t)sciCastN;
        e->view = (int16_t)sciGet(o, sel_view); e->loop = (int16_t)sciGet(o, sel_loop); e->cel = (int16_t)sciGet(o, sel_cel);
        e->x = (int16_t)sciGet(o, sel_x); e->y = (int16_t)sciGet(o, sel_y); e->z = (int16_t)sciGet(o, sel_z);
        e->pri = (int16_t)sciGet(o, sel_priority); e->signal = sciGet(o, sel_signal);
        e->showBits = false;
        // Sorted by y, then z, then the order given.
        int i = sciCastN++;
        t_SciCast t = *e;
        while (i > 0 && (sciCast[i - 1].y > t.y || (sciCast[i - 1].y == t.y && sciCast[i - 1].z > t.z)))
        {
            sciCast[i] = sciCast[i - 1];
            i--;
        }
        sciCast[i] = t;
    }
}

static SCI_HOT void sciSetNsRect(uint16_t o, const t_SciRect *r)
{
    sciSet(o, sel_nsLeft, (uint16_t)r->left); sciSet(o, sel_nsTop, (uint16_t)r->top);
    sciSet(o, sel_nsRight, (uint16_t)r->right); sciSet(o, sel_nsBottom, (uint16_t)r->bottom);
}

static SCI_HOT void sciAnimFill(uint8_t *oldPicNotValid)
{
    for (int i = 0; i < sciCastN; i++)
    {
        t_SciCast *e = &sciCast[i];
        uint32_t len;
        const uint8_t *v = sciLoad(SR_VIEW, e->view, &len);
        int loops = sciLoops(v);
        if (e->loop >= loops)  { e->loop = 0; sciSet(e->obj, sel_loop, 0); }
        else if (e->loop < 0)  e->loop = (int16_t)(loops - 1);
        int cels = sciCels(v, e->loop);
        if (e->cel >= cels)    { e->cel = 0; sciSet(e->obj, sel_cel, 0); }
        else if (e->cel < 0)   e->cel = (int16_t)(cels - 1);
        e->celRect = sciGetCelRect(e->view, e->loop, e->cel, e->x, e->y, e->z);
        sciSetNsRect(e->obj, &e->celRect);
        if (!(e->signal & SG_FIXEDPRI))
        {
            e->pri = (int16_t)sciCoordToPri(e->y);
            sciSet(e->obj, sel_priority, (uint16_t)e->pri);
        }
        if (e->signal & SG_NOUPDATE)
        {
            if ((e->signal & (SG_FORCEUPDATE | SG_VIEWUPDATED))
                || ((e->signal & SG_HIDDEN) && !(e->signal & SG_REMOVEVIEW))
                || (!(e->signal & SG_HIDDEN) && (e->signal & SG_REMOVEVIEW))
                || (e->signal & SG_ALWAYSUPDATE))
                (*oldPicNotValid)++;
            e->signal &= ~SG_STOPUPDATE;
        }
        else
        {
            if ((e->signal & SG_STOPUPDATE) || (e->signal & SG_ALWAYSUPDATE))
                (*oldPicNotValid)++;
            e->signal &= ~SG_FORCEUPDATE;
        }
    }
}

static SCI_HOT void sciCtlBox(t_SciCast *e)
{
    t_SciRect r = e->celRect;
    int top = sciPriToCoord(e->pri) - 1;
    if (top < r.top) top = r.top;
    if (top > r.bottom - 1) top = r.bottom - 1;
    r.top = (int16_t)top;
    sciFillRect(r, SM_CTL, 0, 0, 15);
}

static SCI_HOT void sciAnimUpdate(void)
{
    for (int i = sciCastN - 1; i >= 0; i--)
    {
        t_SciCast *e = &sciCast[i];
        if (e->signal & SG_NOUPDATE)
        {
            if (!(e->signal & SG_REMOVEVIEW))
            {
                uint16_t h = sciGet(e->obj, sel_underBits);
                if (sciPicNotValid != 1)
                {
                    sciBitsRestore(h);
                    e->showBits = true;
                }
                else
                    sciBitsFree(h);
                sciSet(e->obj, sel_underBits, 0);
            }
            e->signal &= ~SG_FORCEUPDATE;
            if (e->signal & SG_VIEWUPDATED)
                e->signal &= ~(SG_VIEWUPDATED | SG_NOUPDATE);
        }
        else if (e->signal & SG_STOPUPDATE)
        {
            e->signal &= ~SG_STOPUPDATE;
            e->signal |= SG_NOUPDATE;
        }
    }
    for (int i = 0; i < sciCastN; i++)
    {
        t_SciCast *e = &sciCast[i];
        if (e->signal & SG_ALWAYSUPDATE)
        {
            sciDrawCel(e->view, e->loop, e->cel, e->celRect, e->pri);
            e->showBits = true;
            e->signal &= ~(SG_STOPUPDATE | SG_VIEWUPDATED | SG_NOUPDATE | SG_FORCEUPDATE);
            if (!(e->signal & SG_IGNOREACTOR))
                sciCtlBox(e);
        }
    }
    for (int i = 0; i < sciCastN; i++)
    {
        t_SciCast *e = &sciCast[i];
        if (e->signal & SG_NOUPDATE)
        {
            if (e->signal & SG_HIDDEN)
                e->signal |= SG_REMOVEVIEW;
            else
            {
                e->signal &= ~SG_REMOVEVIEW;
                uint16_t h = sciBitsSave(e->celRect, (e->signal & SG_IGNOREACTOR) ? SM_VIS | SM_PRI : SM_ALL);
                sciSet(e->obj, sel_underBits, h);
            }
        }
    }
    for (int i = 0; i < sciCastN; i++)
    {
        t_SciCast *e = &sciCast[i];
        if ((e->signal & SG_NOUPDATE) && !(e->signal & SG_HIDDEN))
        {
            sciDrawCel(e->view, e->loop, e->cel, e->celRect, e->pri);
            e->showBits = true;
            if (!(e->signal & SG_IGNOREACTOR))
                sciCtlBox(e);
        }
    }
}

static SCI_HOT void sciAnimDrawCels(void)
{
    sciLastCastN = 0;
    for (int i = 0; i < sciCastN; i++)
    {
        t_SciCast *e = &sciCast[i];
        if (!(e->signal & (SG_NOUPDATE | SG_HIDDEN | SG_ALWAYSUPDATE)))
        {
            uint16_t h = sciBitsSave(e->celRect, SM_ALL);
            sciSet(e->obj, sel_underBits, h);
            sciDrawCel(e->view, e->loop, e->cel, e->celRect, e->pri);
            e->showBits = true;
            if (e->signal & SG_REMOVEVIEW)
                e->signal &= ~SG_REMOVEVIEW;
            sciLastCast[sciLastCastN++] = *e;
        }
    }
}

static SCI_HOT void sciAnimUpdateScreen(uint8_t oldPicNotValid)
{
    for (int i = 0; i < sciCastN; i++)
    {
        t_SciCast *e = &sciCast[i];
        if (e->showBits || !((e->signal & (SG_REMOVEVIEW | SG_NOUPDATE)) ||
                             (!(e->signal & SG_REMOVEVIEW) && (e->signal & SG_NOUPDATE) && oldPicNotValid)))
        {
            t_SciRect ls;
            ls.left = (int16_t)sciGet(e->obj, sel_lsLeft); ls.top = (int16_t)sciGet(e->obj, sel_lsTop);
            ls.right = (int16_t)sciGet(e->obj, sel_lsRight); ls.bottom = (int16_t)sciGet(e->obj, sel_lsBottom);
            t_SciRect w = ls;
            sciRectClip(&w, &e->celRect);
            if (!sciRectEmpty(&w))
            {
                w = ls;
                sciRectExtend(&w, &e->celRect);
            }
            else
            {
                sciBitsShow(ls);
                w = e->celRect;
            }
            sciSet(e->obj, sel_lsLeft, (uint16_t)e->celRect.left); sciSet(e->obj, sel_lsTop, (uint16_t)e->celRect.top);
            sciSet(e->obj, sel_lsRight, (uint16_t)e->celRect.right); sciSet(e->obj, sel_lsBottom, (uint16_t)e->celRect.bottom);
            sciBitsShow(w);
            if (e->signal & SG_HIDDEN)
                e->signal |= SG_REMOVEVIEW;
        }
    }
}

static SCI_HOT void sciAnimRestoreAndDelete(void)
{
    for (int i = 0; i < sciCastN; i++)
        sciSet(sciCast[i].obj, sel_signal, sciCast[i].signal);
    for (int i = sciCastN - 1; i >= 0; i--)
    {
        t_SciCast *e = &sciCast[i];
        e->signal = sciGet(e->obj, sel_signal);
        if ((e->signal & (SG_NOUPDATE | SG_REMOVEVIEW)) == 0)
        {
            sciBitsRestore(sciGet(e->obj, sel_underBits));
            sciSet(e->obj, sel_underBits, 0);
        }
        if (e->signal & SG_DISPOSEME)
            sciInvoke(e->obj, sel_delete, 0, NULL);
    }
}

static SCI_HOT void sciReAnimate(t_SciRect r)
{
    if (sciLastCastN)
    {
        for (int i = 0; i < sciLastCastN; i++)
        {
            t_SciCast *e = &sciLastCast[i];
            e->castHandle = sciBitsSave(e->celRect, SM_VIS | SM_PRI);
            sciDrawCel(e->view, e->loop, e->cel, e->celRect, e->pri);
        }
        sciBitsShow(r);
        for (int i = sciLastCastN - 1; i >= 0; i--)
            sciBitsRestore(sciLastCast[i].castHandle);
    }
    else
        sciBitsShow(r);
}

static bool sciPicFade;                             // The picture's transition fades the palette in.

static SCI_HOT void sciAnimShowPic(void)
{
    t_SciRect r = sciPicW->rect;
    sciRectShift(&r, sciPicW->left, sciPicW->top);
    if (sciPicFade)                                 // ends at full intensity, as ScummVM's fadeIn
        for (int i = 1; i < (sciV11 ? 256 : 255); i++)
            sciIntensity[i] = 100;
    sciPalOnScreen();
    sciShowRect(r);
    sciPicNotValid = 0;
}

static SCI_HOT bool sciDetectFastCast(void)
{
    uint16_t sup = sciGet(sciGame, -1);
    (void)sup;
    uint16_t g = SCI_SUPER(sciGame);                // the game's super class
    t_SciScript *s = sciScriptOf(g ? g : sciGame);
    if (s == NULL)
        return false;
    const uint8_t *p = sciImg + s->img;
    for (uint32_t i = 0; i + 4 <= SCI_ILEN(s); i++)
        if (p[i] == 0x35 && p[i + 1] == 0x00 && p[i + 2] == 0xA1 && p[i + 3] == 84)
            return true;
    return false;
}

static SCI_HOT bool sciAnimInvoke(uint16_t list)
{
    uint16_t n = sciW(list);
    while (n && sciNodeAlive(n))
    {
        uint16_t o = sciW((uint16_t)(n + LN_VAL));
        if (sciFastCast == 1 && sciW((uint16_t)(sciGlobals + 2 * 84)))
            return false;
        if (!(sciGet(o, sel_signal) & SG_FROZEN))
        {
            sciInvoke(o, sel_doit, 0, NULL);
            if (sciHalt)
                return true;
            if (!sciNodeAlive(n))
                break;
        }
        n = sciW((uint16_t)(n + LN_NEXT));
    }
    return true;
}

static bool     sciAnimBusy;                        // Animate's doits under way: its call, list and member.
static int      sciAnimXs;
static uint16_t sciAnimList, sciAnimNode;

static SCI_HOT uint16_t kAnimate(int argc, uint16_t argp)
{
    sciDeadFlush();
    uint16_t list = argc > 0 ? K(0) : 0;
    bool cycle = argc > 1 && K(1);
    uint8_t oldPicNotValid = sciPicNotValid;
    if (sciFastCast < 0)
        sciFastCast = sciDetectFastCast() ? 1 : 0;
    if (list == 0)
    {
        sciLastCastN = 0;
        if (sciPicNotValid)
            sciAnimShowPic();
        return sciAcc;
    }
    if (cycle)
    {
        // The members' doits run in the calling machine, one each time the call is made again (as ScummVM's
        // animateInvoke, the next node after each): one may open a dialog that waits for keys (QfG1's combat
        // death), which a machine inside a kernel call cannot. Inside one, or in a second Animate, as before.
        bool more = sciAnimBusy && sciAnimXs == sciXsN && sciAnimList == list;
        if (!more && sciAnimBusy && sciAnimXs < sciXsN)
        {
            if (!sciAnimInvoke(list))
                return sciAcc;
        }
        else
        {
            uint16_t n = more ? (sciNodeAlive(sciAnimNode) ? sciW((uint16_t)(sciAnimNode + LN_NEXT)) : 0) : sciW(list);
            sciAnimBusy = false;
            for (; n && sciNodeAlive(n); n = sciW((uint16_t)(n + LN_NEXT)))
            {
                if (sciFastCast == 1 && sciW((uint16_t)(sciGlobals + 2 * 84)))
                    return sciAcc;
                uint16_t o = sciW((uint16_t)(n + LN_VAL));
                if (!(sciGet(o, sel_signal) & SG_FROZEN))
                {
                    sciAnimBusy = true; sciAnimXs = sciXsN; sciAnimList = list; sciAnimNode = n;
                    sciDefer(o, sel_doit, 0, NULL);
                    sciKRetry = true;
                    return sciAcc;
                }
            }
            if (sciHalt)
                return sciAcc;
        }
    }
    t_SciPort *old = sciSetPort(sciPicW);
    sciLastCastN = 0;
    sciMakeSortedList(list);
    sciAnimFill(&oldPicNotValid);
    if (oldPicNotValid)
    {
        sciBeginUpdate(sciPicW);
        sciAnimUpdate();
        sciEndUpdate(sciPicW);
    }
    sciAnimDrawCels();
    if (sciPicNotValid)
        sciAnimShowPic();
    sciAnimUpdateScreen(oldPicNotValid);
    sciAnimRestoreAndDelete();
    sciSetPort(old);
    return sciAcc;
}

static SCI_HOT void sciAddToPicSetPicNotValid(void) { sciPicNotValid = 2; }

static SCI_HOT uint16_t kAddToPic(int argc, uint16_t argp)
{
    if (argc == 1)
    {
        if (K(0) == 0)
            return sciAcc;
        sciSetPort(sciPicW);
        sciMakeSortedList(K(0));
        for (int i = 0; i < sciCastN; i++)
        {
            t_SciCast *e = &sciCast[i];
            if (e->pri == -1)
                e->pri = (int16_t)sciCoordToPri(e->y);
            e->celRect = sciGetCelRect(e->view, e->loop, e->cel, e->x, e->y, e->z);
            sciDrawCel(e->view, e->loop, e->cel, e->celRect, e->pri);
            if (!(e->signal & SG_IGNOREACTOR))
            {
                int top = sciPriToCoord(e->pri) - 1;
                if (top < e->celRect.top) top = e->celRect.top;
                if (top > e->celRect.bottom - 1) top = e->celRect.bottom - 1;
                e->celRect.top = (int16_t)top;
                sciFillRect(e->celRect, SM_CTL, 0, 0, 15);
            }
        }
        sciAddToPicSetPicNotValid();
    }
    else if (argc >= 7)
    {
        int view = K(0), loop = KS(1), cel = KS(2), x = KS(3), y = KS(4), pri = KS(5), ctl = KS(6);
        sciSetPort(sciPicW);
        if (pri == -1)
            pri = sciCoordToPri(y);
        t_SciRect r = sciGetCelRect(view, loop, cel, x, y, 0);
        sciDrawCel(view, loop, cel, r, pri);
        if (ctl != -1)
        {
            int top = sciPriToCoord(pri) - 1;
            if (top < r.top) top = r.top;
            if (top > r.bottom - 1) top = r.bottom - 1;
            r.top = (int16_t)top;
            sciFillRect(r, SM_CTL, 0, 0, ctl);
        }
        sciAddToPicSetPicNotValid();
    }
    return sciAcc;
}

// ---------------------------------------------------------------------------
// Pictures, cels, ports
// ---------------------------------------------------------------------------
static SCI_HOT void sciDrawPicture(int n, bool addTo)
{
    if (!addTo)
        sciFillRect(sciCur->rect, SM_ALL, SCI_WHITE, 0, 0);
    sciPicPort.top = sciPicW->top;
    sciPicPort.left = sciPicW->left;
    sciPicPort.bottom = (int16_t)(sciPicW->top + sciPicW->rect.bottom);
    sciPicPort.right = (int16_t)(sciPicW->left + sciPicW->rect.right);
    sciDrawPic(n, false);
}

static SCI_HOT uint16_t kDrawPic(int argc, uint16_t argp)
{
    int n = K(0);
    bool addTo = false;
    if (argc >= 3)
        addTo = K(2) == 0;                          // SCI1: inverted
    if (argc >= 2)                                  // Fade palette: 30 in early SCI1, 10 later (10 rolled before).
    {
        int st = K(1) & 0xFF;
        sciPicFade = st == 30 || (st == 10 && (sciV11 || sciIntensity[1] == 0));
    }
    t_SciPort *old = sciSetPort(sciPicW);
    if (sciWListN && sciWList[sciWListN - 1] == sciPicW)
    {
        sciPicNotValid = 1;
        sciDrawPicture(n, addTo);
    }
    else
    {
        sciPicNotValid = 1;
        sciBeginUpdate(sciPicW);
        sciDrawPicture(n, addTo);
        sciEndUpdate(sciPicW);
    }
    sciSetPort(old);
    return sciAcc;
}

static SCI_HOT uint16_t kPicNotValid(int argc, uint16_t argp)
{
    int old = sciPicNotValid;
    if (argc > 0 && KS(0) != -1)
        sciPicNotValid = (uint8_t)K(0);
    return (uint16_t)old;
}

static SCI_HOT uint16_t kDrawCel(int argc, uint16_t argp)
{
    int pri = (argc > 5 ? KS(5) : -1) & 0xFF;       // A byte, as Sierra's: -1 is 255, over all.
    sciDrawCelAndShow(KS(0), KS(1), KS(2), KS(3), KS(4), pri);
    return sciAcc;
}

static SCI_HOT uint16_t kNumLoops(int argc, uint16_t argp)
{
    uint32_t len;
    return (uint16_t)sciLoops(sciLoad(SR_VIEW, sciGet(K(0), sel_view), &len));
}
static SCI_HOT uint16_t kNumCels(int argc, uint16_t argp)
{
    uint32_t len;
    return (uint16_t)sciCels(sciLoad(SR_VIEW, sciGet(K(0), sel_view), &len), (int16_t)sciGet(K(0), sel_loop));
}
static SCI_HOT uint16_t kCelWide(int argc, uint16_t argp)
{
    t_SciCel c;
    return sciCelInfo(KS(0), KS(1), argc > 2 ? KS(2) : 0, &c) ? (uint16_t)c.w : 0;
}
static SCI_HOT uint16_t kCelHigh(int argc, uint16_t argp)
{
    t_SciCel c;
    return sciCelInfo(KS(0), KS(1), argc > 2 ? KS(2) : 0, &c) ? (uint16_t)c.h : 0;
}
static SCI_HOT uint16_t kIsItSkip(int argc, uint16_t argp)
{
    t_SciCel c;
    const uint8_t *b = sciCelBits(KS(0), KS(1), KS(2), &c, NULL);
    if (b == NULL)
        return 0;
    int x = K(4), y = K(3);
    if (x > c.w - 1) x = c.w - 1;
    if (y > c.h - 1) y = c.h - 1;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    return b[y * c.w + x] == c.key;
}

static SCI_HOT uint16_t kGetPort(int argc, uint16_t argp) { return sciCur->id; }

static SCI_HOT uint16_t kSetPort(int argc, uint16_t argp)
{
    if (argc == 1)
    {
        if (sciFreeCounter)
            for (int id = 3; id < SCI_PORTS; id++)
            {
                t_SciPort *w = &sciPorts[id];
                if (w->used && w->counterTillFree && !--w->counterTillFree)
                {
                    sciFreeWindow(w);
                    sciFreeCounter--;
                }
            }
        t_SciPort *p = sciPortById(K(0));
        if (p)
            sciSetPort(p);
    }
    else if (argc >= 6)
    {
        sciPicW->rect = sciRect(KS(0), KS(1), KS(2), KS(3));
        sciPicW->top = KS(4);
        sciPicW->left = KS(5);
        if (argc >= 7)
            sciBandsInit(42, 190);
    }
    return sciAcc;
}

static SCI_HOT uint16_t kNewWindow(int argc, uint16_t argp)
{
    t_SciRect r1 = sciRect(KS(0), KS(1), KS(2), KS(3)), r2 = { 0, 0, 0, 0 };
    int x = argc >= 13 ? 4 : 0;
    int style = KS(5 + x);
    int pri = argc > 6 + x ? KS(6 + x) : -1;
    int pen = argc > 7 + x ? KS(7 + x) : 0;
    int back = argc > 8 + x ? KS(8 + x) : 255;
    if (argc >= 13)
        r2 = sciRect(KS(4), KS(5), KS(6), KS(7));
    uint16_t t = K(4 + x);
    const char *title = t >= 1000 ? sciStr(t) : NULL;
    t_SciPort *w = sciAddWindow(r1, (r2.bottom && r2.right) ? &r2 : NULL, title, style, pri, false);
    if (w == NULL)
        return 0;
    w->penClr = (int16_t)pen;
    w->backClr = (int16_t)back;
    sciDrawWindow(w);
    return w->id;
}

static SCI_HOT uint16_t kDisposeWindow(int argc, uint16_t argp)
{
    bool reanimate = argc != 2 || K(1) == 0;
    t_SciPort *w = sciPortById(K(0));
    if (w && w->isWin && !w->counterTillFree)
        sciRemoveWindow(w, reanimate);
    return sciAcc;
}

static SCI_HOT uint16_t kGraph(int argc, uint16_t argp)
{
    int op = K(0);
    argp += 2;                                      // The rest as the sub call's own.
    argc--;
    t_SciRect r;
    int x = KS(1), y = KS(0), x1 = KS(3), y1 = KS(2);
    if (x > x1) { int t = x; x = x1; x1 = t; }
    if (y > y1) { int t = y; y = y1; y1 = t; }
    r = sciRect(y, x, y1, x1);
    switch (op)
    {
    case 2:
        return 256;
    case 4:
    {
        int sx = KS(1), sy = KS(0), ex = KS(3), ey = KS(2);
        int pri = argc > 5 ? KS(5) : -1, ctl = argc > 6 ? KS(6) : -1;
        t_SciRect pr = sciCur->rect;
#define SCI_CLIPI(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
        sy = SCI_CLIPI(sy, pr.top, pr.bottom - 1); sx = SCI_CLIPI(sx, pr.left, pr.right - 1);
        ey = SCI_CLIPI(ey, pr.top, pr.bottom - 1); ex = SCI_CLIPI(ex, pr.left, pr.right - 1);
        sciLine(sx + sciCur->left, sy + sciCur->top, ex + sciCur->left, ey + sciCur->top,
                (uint8_t)KS(4), (uint8_t)pri, (uint8_t)ctl);
        break;
    }
    case 7:
        return sciBitsSave(r, K(4) & SM_ALL);
    case 8:
        sciBitsRestore(K(0));
        break;
    case 9:
        sciEraseRect(r);
        break;
    case 10:
        sciPaintRect(r);
        break;
    case 11:
        sciFillRect(r, K(4), KS(5), KS(6), KS(7));
        break;
    case 12:
        sciBitsShow(r);
        break;
    case 13:
        sciRedrawBox(r);
        break;
    case 14:
        sciBandsInit(K(0), K(1));
        break;
    default:
        break;
    }
    return sciAcc;
}

static SCI_HOT uint16_t kPalette(int argc, uint16_t argp)
{
    int op = K(0);
    argp += 2;
    argc--;
    switch (op)
    {
    case 1:
        sciPalFromResource(K(0), argc == 2 && K(1) == 2);
        break;
    case 2:
    case 3:
    {
        int from = K(0) < 1 ? 1 : K(0) > 255 ? 255 : K(0), to = K(1) < 1 ? 1 : K(1) > 255 ? 255 : K(1);
        for (int c = from; c < to; c++)
            sciPalFlag[c] = (uint8_t)(op == 2 ? sciPalFlag[c] | K(2) : sciPalFlag[c] & ~K(2));
        break;
    }
    case 4:
    {
        int from = K(0) < 1 ? 1 : K(0) > 255 ? 255 : K(0), to = K(1) < 1 ? 1 : K(1) > 255 ? 255 : K(1);
        bool set = argc < 4 || K(3) == 0;
        for (int c = from; c < to; c++)
            sciIntensity[c] = (uint8_t)K(2);
        if (set)
            sciPalOnScreen();
        break;
    }
    case 5:
        return (uint16_t)(sciMatchColor(K(0), K(1), K(2)) & 0xFF);
    case 6:
    {
        static struct { uint8_t from; uint32_t when; } sched[16];
        static int nsched;
        bool changed = false;
        uint32_t now = sciHostTicks();
        for (int a = 0; a + 2 < argc + 0 || a + 2 == argc - 1 + 0; a += 3)
        {
            if (a + 2 >= argc) break;
            int from = K(a), to = K(a + 1), speed = KS(a + 2), s;
            for (s = 0; s < nsched && sched[s].from != from; s++) ;
            if (s == nsched && nsched < 16)
            {
                sched[nsched].from = (uint8_t)from;
                sched[nsched].when = now + (uint32_t)abs(speed);
                nsched++;
            }
            if (s < nsched && sched[s].when <= now && from < to && to <= 256)
            {
                uint8_t col[3], fl;
                if (speed > 0)
                {
                    memcpy(col, sciPal[from], 3); fl = sciPalFlag[from];
                    memmove(sciPal[from], sciPal[from + 1], 3u * (unsigned)(to - from - 1));
                    memmove(&sciPalFlag[from], &sciPalFlag[from + 1], (size_t)(to - from - 1));
                    memcpy(sciPal[to - 1], col, 3); sciPalFlag[to - 1] = fl;
                }
                else
                {
                    memcpy(col, sciPal[to - 1], 3); fl = sciPalFlag[to - 1];
                    memmove(sciPal[from + 1], sciPal[from], 3u * (unsigned)(to - from - 1));
                    memmove(&sciPalFlag[from + 1], &sciPalFlag[from], (size_t)(to - from - 1));
                    memcpy(sciPal[from], col, 3); sciPalFlag[from] = fl;
                }
                sched[s].when = now + (uint32_t)abs(speed);
                changed = true;
            }
        }
        if (changed)
            sciPalOnScreen();
        break;
    }
    case 7:
    {
        uint16_t h = sciHunkAlloc(1024);
        uint8_t *p = sciHunkPtr(h);
        if (p)
            for (int c = 0; c < 256; c++) { *p++ = sciPalFlag[c]; *p++ = sciPal[c][0]; *p++ = sciPal[c][1]; *p++ = sciPal[c][2]; }
        return h;
    }
    case 8:
    {
        uint8_t *p = sciHunkPtr(K(0));
        if (p)
        {
            for (int c = 0; c < 256; c++) { sciPalFlag[c] = *p++; sciPal[c][0] = *p++; sciPal[c][1] = *p++; sciPal[c][2] = *p++; }
            sciHunkFree(K(0));
            sciPalStamp++;
            sciPalOnScreen();
        }
        return K(0);
    }
    default:
        break;
    }
    return sciAcc;
}

// ---------------------------------------------------------------------------
// Text kernels
// ---------------------------------------------------------------------------
static SCI_HOT uint16_t kTextSize(int argc, uint16_t argp)
{
    uint16_t dest = K(0);
    const char *text = sciArgText(K(1), 0);
    int font = K(2), maxWidth = argc > 3 ? K(3) : 0;
    if (dest == 0)
        return sciAcc;
    sciSetW(dest, 0); sciSetW((uint16_t)(dest + 2), 0);
    if (!*text)
    {
        sciSetW((uint16_t)(dest + 4), 0); sciSetW((uint16_t)(dest + 6), 0);
        return sciAcc;
    }
    t_SciRect r;
    sciTextSize(&r, text, font, maxWidth);
    sciSetW((uint16_t)(dest + 4), (uint16_t)(r.bottom - r.top));
    sciSetW((uint16_t)(dest + 6), (uint16_t)(r.right - r.left));
    return sciAcc;
}

static SCI_HOT uint16_t kDisplay(int argc, uint16_t argp)
{
    static char text[1024];
    uint16_t t = K(0);
    int a;
    if (t >= 1000) { strncpy(text, sciStr(t), sizeof(text) - 1); a = 1; }
    else           { strncpy(text, sciText(t, K(1)), sizeof(text) - 1); a = 2; }
    text[sizeof(text) - 1] = 0;
    int align = 0, colorPen = -1, colorBack = -1, width = -1;
    bool redraw = true, saveUnder = false;
    uint16_t result = 0;
    t_SciRect rect;
    t_SciPort old = *sciCur;
    sciCur->penMode = 0;
    sciCur->penClr = 0;
    sciCur->greyed = false;
    while (a < argc)
    {
        uint16_t arg = K(a++);
        switch (arg)
        {
        case 100: sciCur->curLeft = KS(a); sciCur->curTop = KS(a + 1); a += 2; break;
        case 101: align = KS(a++); break;
        case 102: colorPen = K(a++); sciCur->penClr = (int16_t)colorPen; break;
        case 103: colorBack = K(a++); break;
        case 104: sciCur->greyed = K(a++) != 0; break;
        case 105: sciSetFont(K(a++)); break;
        case 106: width = K(a++); break;
        case 107: saveUnder = true; break;
        case 108:
        {
            t_SciRect br;
            uint16_t h = K(a);
            if (sciBitsRect(h, &br))
            {
                sciRectShift(&br, -sciCur->left, -sciCur->top);
                sciBitsRestore(h);
                sciRedrawBox(br);
            }
            a = argc;
            break;
        }
        case 121: redraw = false; break;
        default: break;
        }
    }
    sciTextSize(&rect, text, -1, width);
    sciRectMove(&rect, sciCur->curLeft, sciCur->curTop);
    {
        int lp = rect.right <= SCI_W ? 0 : SCI_W - rect.right;
        int tp = rect.bottom <= SCI_H ? 0 : SCI_H - rect.bottom;
        sciCur->curLeft = (int16_t)(sciCur->curLeft + lp);
        sciCur->curTop = (int16_t)(sciCur->curTop + tp);
        sciRectMove(&rect, sciCur->curLeft, sciCur->curTop);
    }
    if (saveUnder)
        result = sciBitsSave(rect, SM_VIS);
    if (colorBack != -1)
        sciFillRect(rect, SM_VIS, colorBack, 0, 0);
    sciTextBox(text, false, rect, align, -1);
    if (sciPicNotValid == 0 && redraw)
        sciBitsShow(rect);
    int16_t tTop = sciCur->curTop, tLeft = sciCur->curLeft;
    *sciCur = old;
    sciCur->curTop = tTop;
    sciCur->curLeft = tLeft;
    return result;
}

static SCI_HOT uint16_t kDrawStatus(int argc, uint16_t argp)
{
    uint16_t t = K(0);
    int pen = argc > 1 ? KS(1) : 0, back = argc > 2 ? KS(2) : SCI_WHITE;
    if (t == 0)
        return sciAcc;
    const char *text = sciArgText(t, 0);
    t_SciPort *old = sciSetPort(&sciMenuPort);
    sciFillRect(sciRect(0, 0, 9, SCI_W), SM_VIS, back, 0, 0);
    sciCur->penClr = (int16_t)pen;
    sciCur->curLeft = 0;
    sciCur->curTop = 1;
    for (; *text; text++)
    {
        int w = sciCharW((uint8_t)*text);
        sciCharDraw((uint8_t)*text, sciCur->top + sciCur->curTop, sciCur->left + sciCur->curLeft, sciCur->penClr, sciCur->greyed);
        sciCur->curLeft = (int16_t)(sciCur->curLeft + w);
    }
    sciBitsShow(sciRect(0, 0, 9, SCI_W));
    sciFillRect(sciRect(9, 0, 10, SCI_W), SM_VIS, 0, 0, 0);
    sciBitsShow(sciRect(9, 0, 10, SCI_W));
    sciSetPort(old);
    return sciAcc;
}

// ---------------------------------------------------------------------------
// Controls
// ---------------------------------------------------------------------------
static t_SciRect sciEditCursor;
static bool      sciEditCursorOn;
static uint32_t  sciEditBlink;

static SCI_HOT void sciEditCursorDraw(t_SciRect r, const char *text, int pos)
{
    if (!sciEditCursorOn)
    {
        int w = 0;
        for (int i = 0; i < pos; i++)
            w += sciCharW((uint8_t)text[i]);
        sciEditCursor.left = (int16_t)(r.left + w);
        sciEditCursor.top = r.top;
        sciEditCursor.bottom = (int16_t)(r.top + sciCur->fontHeight);
        sciEditCursor.right = (int16_t)(sciEditCursor.left + (text[pos] == 0 ? 1 : sciCharW((uint8_t)text[pos])));
        sciInvertRect(sciEditCursor);
        sciBitsShow(sciEditCursor);
        sciEditCursorOn = true;
        sciEditBlink = sciHostTicks() + 30;
    }
}
static SCI_HOT void sciEditCursorErase(void)
{
    if (sciEditCursorOn)
    {
        sciInvertRect(sciEditCursor);
        sciBitsShow(sciEditCursor);
        sciEditCursorOn = false;
    }
    sciEditBlink = sciHostTicks() + 30;
}

static SCI_HOT void sciDrawControl(uint16_t o, bool hilite)
{
    int type = (int16_t)sciGet(o, sel_type), style = (int16_t)sciGet(o, sel_state);
    int x = (int16_t)sciGet(o, sel_nsLeft), y = (int16_t)sciGet(o, sel_nsTop);
    int x1 = (int16_t)sciGet(o, sel_nsRight), y1 = (int16_t)sciGet(o, sel_nsBottom);
    int font = (int16_t)sciGet(o, sel_font);
    uint16_t tref = sciGet(o, sel_text);
    if (x > x1) x1 = x;
    if (y > y1) y1 = y;
    t_SciRect rect = sciRect(y, x, y1, x1);
    static char text[512];
    text[0] = 0;
    if (tref)
    {
        strncpy(text, sciArgText(tref, 0), sizeof(text) - 1);
        text[sizeof(text) - 1] = 0;
    }
    switch (type)
    {
    case 1:                                         // button
        if (!hilite)
        {
            sciRectGrow(&rect, 1);
            sciEraseRect(rect);
            sciFrameRect(rect);
            sciRectGrow(&rect, -2);
            sciCur->greyed = !(style & 1);
            sciTextBox(text, false, rect, 1, font);
            sciCur->greyed = false;
            sciRectGrow(&rect, 1);
            if (style & 8)
                sciFrameRect(rect);
            if (!sciPicNotValid)
            {
                sciRectGrow(&rect, 1);
                sciBitsShow(rect);
            }
        }
        else
        {
            sciInvertRect(rect);
            sciBitsShow(rect);
        }
        break;
    case 2:                                         // text
        if (!hilite)
        {
            int align = (int16_t)sciGet(o, sel_mode);
            sciRectGrow(&rect, 1);
            sciEraseRect(rect);
            sciRectGrow(&rect, -1);
            sciTextBox(text, false, rect, align, font);
            if (style & 8)
                sciFrameRect(rect);
            if (!sciPicNotValid)
                sciBitsShow(rect);
        }
        else
        {
            sciInvertRect(rect);
            sciBitsShow(rect);
        }
        break;
    case 3:                                         // text edit
    {
        int cursor = (int16_t)sciGet(o, sel_cursor);
        if (cursor > (int)strlen(text))
        {
            cursor = (int)strlen(text);
            sciSet(o, sel_cursor, (uint16_t)cursor);
        }
        t_SciRect tr = rect;
        int16_t oldFont = sciCur->fontId;
        sciRectGrow(&rect, 1);
        sciEditCursorOn = false;
        sciEditCursorErase();
        sciEraseRect(rect);
        sciTextBox(text, false, tr, 0, font);
        sciFrameRect(rect);
        if (style & 8)
        {
            sciSetFont(font);
            sciRectGrow(&rect, -1);
            sciEditCursorDraw(rect, text, cursor);
            sciSetFont(oldFont);
            sciRectGrow(&rect, 1);
        }
        if (!sciPicNotValid)
            sciBitsShow(rect);
        break;
    }
    case 4:                                         // icon
    {
        int view = (int16_t)sciGet(o, sel_view), l = sciGet(o, sel_loop), c = sciGet(o, sel_cel);
        int loop = (l & 0x80) ? l - 256 : l, cel = (c & 0x80) ? c - 256 : c;
        int pri = (sciVarAddr(o, sel_priority) ? (int16_t)sciGet(o, sel_priority) : -1) & 0xFF;   // -1: 255, as DrawCel
        if (!hilite)
        {
            sciDrawCelAndShow(view, loop, cel, rect.left, rect.top, pri);
            if (style & 0x20)
                sciFrameRect(rect);
            if (!sciPicNotValid)
                sciBitsShow(rect);
        }
        else
        {
            sciInvertRect(rect);
            sciBitsShow(rect);
        }
        break;
    }
    case 6:                                         // lists
    case 7:
    {
        if (hilite)
            break;
        bool alias = type == 7;
        int maxChars = (int16_t)sciGet(o, sel_x);
        uint16_t cursorOff = sciGet(o, sel_cursor);
        uint16_t upperOff = sel_topString >= 0 ? sciGet(o, sel_topString)
                          : sciVarAddr(o, sel_brTop) ? sciGet(o, sel_brTop) : sciGet(o, sel_lsTop);
        int count = 0, upperPos = 0, cursorPos = 0;
        if (maxChars > 0)
            for (uint16_t s = tref; tref && sciHeap[s]; s = (uint16_t)(s + maxChars), count++)
            {
                if (s == upperOff) upperPos = count;
                if (s == cursorOff) cursorPos = count;
            }
        t_SciRect wr = rect;
        int16_t oldFont = sciCur->fontId;
        sciEraseRect(wr);
        sciRectGrow(&wr, 1);
        sciFrameRect(wr);
        wr.top++;
        sciTextBox("\x18", false, wr, 1, 0);
        wr.top = (int16_t)(wr.bottom - 10);
        sciTextBox("\x19", false, wr, 1, 0);
        wr.top = (int16_t)(rect.top + 9);
        wr.bottom -= 10;
        sciFrameRect(wr);
        sciRectGrow(&wr, -1);
        sciSetFont(font);
        int fs = sciCur->fontHeight;
        wr.bottom = (int16_t)(wr.top + fs);
        int lastY = rect.bottom - fs;
        for (int i = upperPos; i < count; i++)
        {
            const char *e = sciStr((uint16_t)(tref + i * maxChars));
            sciEraseRect(wr);
            if (e[0])
            {
                int n = (int)strlen(e);
                sciCur->curLeft = wr.left;
                sciCur->curTop = wr.top;
                sciTextDraw(e, n < maxChars ? n : maxChars);
                if (!alias && i == cursorPos)
                    sciInvertRect(wr);
            }
            sciRectShift(&wr, 0, fs);
            if (wr.bottom > lastY)
                break;
        }
        sciSetFont(oldFont);
        sciRectGrow(&rect, 1);
        if (alias && (style & 8))
            sciFrameRect(rect);
        if (!sciPicNotValid)
            sciBitsShow(rect);
        break;
    }
    default:
        break;
    }
}

static SCI_HOT uint16_t kDrawControl(int argc, uint16_t argp) { sciDrawControl(K(0), false); return 0; }
static SCI_HOT uint16_t kHiliteControl(int argc, uint16_t argp) { sciDrawControl(K(0), true); return sciAcc; }

static SCI_HOT uint16_t kEditControl(int argc, uint16_t argp)
{
    uint16_t o = K(0), ev = argc > 1 ? K(1) : 0;
    if (o == 0 || (int16_t)sciGet(o, sel_type) != 3)
        return sciAcc;
    int cursor = sciGet(o, sel_cursor), maxChars = sciGet(o, sel_max);
    uint16_t tref = sciGet(o, sel_text);
    if (tref < 1000)
        return sciAcc;
    char text[256];
    strncpy(text, sciStr(tref), sizeof(text) - 1);
    text[sizeof(text) - 1] = 0;
    int size = (int)strlen(text), key = 0;
    bool changed = false, add = false;
    if (ev && sciGet(ev, sel_type) == 4)
    {
        key = sciGet(ev, sel_message);
        int mod = sciGet(ev, sel_modifiers);
        switch (key)
        {
        case 8:      if (cursor > 0) { cursor--; memmove(text + cursor, text + cursor + 1, (size_t)(size - cursor)); changed = true; } break;
        case 0x5300: if (cursor < size) { memmove(text + cursor, text + cursor + 1, (size_t)(size - cursor)); changed = true; } break;
        case 0x4700: cursor = 0; changed = true; break;
        case 0x4F00: cursor = size; changed = true; break;
        case 0x4B00: if (cursor > 0) { cursor--; changed = true; } break;
        case 0x4D00: if (cursor + 1 <= size) { cursor++; changed = true; } break;
        case 3:      if (mod & 4) { cursor = 0; text[0] = 0; changed = true; } break;
        default:
            if ((mod & 4) && key == 99) { cursor = 0; text[0] = 0; changed = true; }
            else if (key > 31 && key < 256 && size < maxChars) { add = changed = true; }
            break;
        }
    }
    if (changed)
    {
        int16_t oldFont = sciCur->fontId;
        t_SciRect r;
        r.top = (int16_t)sciGet(o, sel_nsTop); r.left = (int16_t)sciGet(o, sel_nsLeft);
        r.bottom = (int16_t)sciGet(o, sel_nsBottom); r.right = (int16_t)sciGet(o, sel_nsRight);
        sciSetFont((int16_t)sciGet(o, sel_font));
        if (add)
        {
            int w = 0;
            for (const char *p = text; *p; p++)
                w += sciCharW((uint8_t)*p);
            w += sciCharW(key);
            if (w >= r.right - r.left || size + 1 >= (int)sizeof(text))
            {
                sciSetFont(oldFont);
                return sciAcc;
            }
            memmove(text + cursor + 1, text + cursor, (size_t)(size - cursor + 1));
            text[cursor++] = (char)key;
        }
        sciEditCursorErase();
        sciEraseRect(r);
        sciTextBox(text, false, r, 0, -1);
        sciBitsShow(r);
        sciEditCursorDraw(r, text, cursor);
        sciSetFont(oldFont);
        strcpy(sciStr(tref), text);
    }
    else if (sciHostTicks() >= sciEditBlink)
    {
        sciInvertRect(sciEditCursor);
        sciBitsShow(sciEditCursor);
        sciEditCursorOn = !sciEditCursorOn;
        sciEditBlink = sciHostTicks() + 30;
    }
    sciSet(o, sel_cursor, (uint16_t)cursor);
    return sciAcc;
}

// ---------------------------------------------------------------------------
// Events and the cursor
// ---------------------------------------------------------------------------
#define SCI_EVQ 16
typedef struct { uint16_t type, msg, mod; } t_SciEv;
static t_SciEv sciEvQ[SCI_EVQ];
static int     sciEvN;

// From the host: a key (type 4, message as DOS: ASCII or scan << 8) or the mouse.
static void sciPushEvent(uint16_t type, uint16_t msg, uint16_t mod)
{
    if (sciEvN < SCI_EVQ)
    {
        sciEvQ[sciEvN].type = type; sciEvQ[sciEvN].msg = msg; sciEvQ[sciEvN].mod = mod;
        sciEvN++;
    }
}

static SCI_HOT void sciSnd0Cues(void);

static SCI_HOT uint16_t kGetEvent(int argc, uint16_t argp)
{
    if (sciVer == 0)
        sciSnd0Cues();
    uint16_t mask = K(0), o = K(1), r = 0;
    t_SciEv ev = { 0, 0, 0 };
    for (int i = 0; i < sciEvN; i++)
        if (sciEvQ[i].type & mask)
        {
            ev = sciEvQ[i];
            if (!(mask & 0x8000))
            {
                memmove(&sciEvQ[i], &sciEvQ[i + 1], sizeof(t_SciEv) * (size_t)(sciEvN - i - 1));
                sciEvN--;
            }
            break;
        }
    sciSet(o, sel_x, (uint16_t)sciMouseX);
    sciSet(o, sel_y, (uint16_t)sciMouseY);
    uint16_t mod = ev.mod & 0x0F;
    switch (ev.type)
    {
    case 4:
    case 8:
        sciSet(o, sel_type, ev.type); sciSet(o, sel_message, ev.msg); sciSet(o, sel_modifiers, mod);
        r = 1;
        break;
    case 1:
    case 2:
        if (mask & ev.type)
        {
            sciSet(o, sel_type, ev.type); sciSet(o, sel_message, 0); sciSet(o, sel_modifiers, mod);
            r = 1;
        }
        break;
    default:
        sciSet(o, sel_type, 0); sciSet(o, sel_message, 0); sciSet(o, sel_modifiers, mod);
        break;
    }
    // Sierra's loops poll here without waiting; give the host its time instead of spinning.
    if (++sciEventCounter > 2 && r == 0 && sciDepth == 0)
    {
        sciWaitUntil = sciHostTicks() + 1;
        sciYield = true;
    }
    return r;
}

static SCI_HOT uint16_t kMapKeyToDir(int argc, uint16_t argp)
{
    static const uint16_t keys[9][2] = {
        { 0x4700, 8 }, { 0x4800, 1 }, { 0x4900, 2 }, { 0x4B00, 7 }, { 0x4C00, 0 }, { 0x4D00, 3 },
        { 0x4F00, 6 }, { 0x5000, 5 }, { 0x5100, 4 } };
    uint16_t o = K(0);
    if (sciGet(o, sel_type) != 4)
        return sciAcc;
    uint16_t m = sciGet(o, sel_message);
    for (int i = 0; i < 9; i++)
        if (keys[i][0] == m)
        {
            sciSet(o, sel_type, 0x40);
            sciSet(o, sel_message, keys[i][1]);
            return 1;
        }
    return 0;
}

static SCI_HOT uint16_t kGlobalToLocal(int argc, uint16_t argp)
{
    uint16_t o = K(0);
    if (o >= 1000)
    {
        sciSet(o, sel_x, (uint16_t)((int16_t)sciGet(o, sel_x) - sciCur->left));
        sciSet(o, sel_y, (uint16_t)((int16_t)sciGet(o, sel_y) - sciCur->top));
    }
    return sciAcc;
}
static SCI_HOT uint16_t kLocalToGlobal(int argc, uint16_t argp)
{
    uint16_t o = K(0);
    if (o >= 1000)
    {
        sciSet(o, sel_x, (uint16_t)((int16_t)sciGet(o, sel_x) + sciCur->left));
        sciSet(o, sel_y, (uint16_t)((int16_t)sciGet(o, sel_y) + sciCur->top));
    }
    return sciAcc;
}

static SCI_HOT uint16_t sciFindObj(const char *name)
{
    for (uint16_t a = SH_FREE + 8; a < 0xFFF0; a += 2)
        if (sciIsObj(a) && strcmp(sciObjName(a), name) == 0)
            return a;
    return 0;
}

static SCI_HOT void sciCursorPos(int x, int y)
{
    sciMouseX = (int16_t)(x + sciCur->left);
    sciMouseY = (int16_t)(y + sciCur->top);
}

static SCI_HOT uint16_t kSetCursor(int argc, uint16_t argp)
{
    if (sciSetCursorType < 0)
    {
        uint16_t h;
        if (!sciFindObj("Cursor"))                  sciSetCursorType = 0;
        else if (!(h = sciFindObj("handCursor")))   sciSetCursorType = 1;
        else                                        sciSetCursorType = sciGet(h, sel_number) == 0 ? 1 : 0;
    }
    if (sciSetCursorType == 0)
    {
        int id = KS(0);
        if (argc >= 4)
            sciCursorPos(KS(2), KS(3));
        if (argc >= 2 && KS(1) == 0)
            id = -1;
        sciCursorOn = id != -1;
        if (id != -1)
            sciCursorView = (int16_t)id;
    }
    else
    {
        switch (argc)
        {
        case 1:
            if (KS(0) == 0) sciCursorOn = false;
            else if (KS(0) > 0) sciCursorOn = true;
            break;
        case 2:
            sciCursorPos(KS(0), KS(1));
            break;
        case 3:
        case 5:
        case 9:
            sciCursorView = KS(0); sciCursorLoop = KS(1); sciCursorCel = KS(2);
            sciCursorOn = true;
            break;
        default:
            break;
        }
    }
    return sciAcc;
}

static SCI_HOT uint16_t kMoveCursor(int argc, uint16_t argp)
{
    sciCursorPos(KS(0), KS(1));
    return sciAcc;
}

// ---------------------------------------------------------------------------
// Where things may be, and how they move
// ---------------------------------------------------------------------------
static SCI_HOT uint16_t sciOnControl(int mask, t_SciRect r)
{
    t_SciPort *old = sciSetPort(sciPicW);
    sciRectClip(&r, &sciCur->rect);
    sciOffsetRect(&r);
    sciSetPort(old);
    uint16_t res = 0;
    if (sciRectEmpty(&r))
        return 0;
    const uint8_t *s = (mask & SM_PRI) ? sciPri : sciCtl;
    for (int y = r.top; y < r.bottom && y < SCI_H; y++)
        for (int x = r.left; x < r.right && x < SCI_W; x++)
            if (x >= 0 && y >= 0)
                res |= (uint16_t)(1u << (s[y * SCI_W + x] & 15));
    return res;
}

static SCI_HOT uint16_t kOnControl(int argc, uint16_t argp)
{
    int mask = SM_CTL, b = 0;
    if (argc != 2 && argc != 4)
    {
        mask = K(0);
        b = 1;
    }
    t_SciRect r;
    r.left = KS(b); r.top = KS(b + 1);
    if (argc > 3) { r.right = KS(b + 2); r.bottom = KS(b + 3); }
    else          { r.right = (int16_t)(r.left + 1); r.bottom = (int16_t)(r.top + 1); }
    return sciOnControl(mask, r);
}

static SCI_HOT uint16_t sciCanBeHere(uint16_t o, uint16_t list)
{
    t_SciRect cr;
    cr.left = (int16_t)sciGet(o, sel_brLeft); cr.top = (int16_t)sciGet(o, sel_brTop);
    cr.right = (int16_t)sciGet(o, sel_brRight); cr.bottom = (int16_t)sciGet(o, sel_brBottom);
    uint16_t signal = sciGet(o, sel_signal);
    if (cr.left > cr.right || cr.top > cr.bottom)
        return 0;
    uint16_t res = sciOnControl(SM_CTL, cr) & sciGet(o, sel_illegalBits);
    if (!res && (signal & (SG_IGNOREACTOR | SG_REMOVEVIEW)) == 0 && list)
    {
        for (uint16_t n = sciW(list); n; n = sciW((uint16_t)(n + LN_NEXT)))
        {
            uint16_t c = sciW((uint16_t)(n + LN_VAL));
            if (c == o || (sciGet(c, sel_signal) & (SG_IGNOREACTOR | SG_REMOVEVIEW | SG_NOUPDATE)))
                continue;
            t_SciRect r;
            r.left = (int16_t)sciGet(c, sel_brLeft); r.top = (int16_t)sciGet(c, sel_brTop);
            r.right = (int16_t)sciGet(c, sel_brRight); r.bottom = (int16_t)sciGet(c, sel_brBottom);
            if (r.right > cr.left && r.left < cr.right && r.bottom > cr.top && r.top < cr.bottom)
                return c;
        }
        return 0;
    }
    return res;
}

static SCI_HOT uint16_t kCanBeHere(int argc, uint16_t argp)  { return sciCanBeHere(K(0), argc > 1 ? K(1) : 0) ? 0 : 1; }
static SCI_HOT uint16_t kCantBeHere(int argc, uint16_t argp) { return sciCanBeHere(K(0), argc > 1 ? K(1) : 0); }

static SCI_HOT uint16_t kSetNowSeen(int argc, uint16_t argp)
{
    uint16_t o = K(0);
    t_SciRect r = sciGetCelRect((int16_t)sciGet(o, sel_view), (int16_t)sciGet(o, sel_loop), (int16_t)sciGet(o, sel_cel),
                                (int16_t)sciGet(o, sel_x), (int16_t)sciGet(o, sel_y), sel_z >= 0 ? (int16_t)sciGet(o, sel_z) : 0);
    if (sciVarAddr(o, sel_nsTop))
        sciSetNsRect(o, &r);
    return sciAcc;
}

static SCI_HOT uint16_t kBaseSetter(int argc, uint16_t argp)
{
    uint16_t o = K(0);
    if (!sciVarAddr(o, sel_brLeft))
        return sciAcc;
    int y = (int16_t)sciGet(o, sel_y);
    t_SciRect r = sciGetCelRect((int16_t)sciGet(o, sel_view), (int16_t)sciGet(o, sel_loop), (int16_t)sciGet(o, sel_cel),
                                (int16_t)sciGet(o, sel_x), y, sel_z >= 0 ? (int16_t)sciGet(o, sel_z) : 0);
    r.bottom = (int16_t)(y + 1);
    r.top = (int16_t)(r.bottom - (int16_t)sciGet(o, sel_yStep));
    sciSet(o, sel_brLeft, (uint16_t)r.left); sciSet(o, sel_brRight, (uint16_t)r.right);
    sciSet(o, sel_brTop, (uint16_t)r.top); sciSet(o, sel_brBottom, (uint16_t)r.bottom);
    return sciAcc;
}

static SCI_HOT uint16_t kCoordPri(int argc, uint16_t argp)
{
    int y = KS(0);
    if (argc < 2 || y != 1)
        return (uint16_t)sciCoordToPri(y);
    return (uint16_t)sciPriToCoord(KS(1));
}

static SCI_HOT void sciDirLoop(uint16_t o, int angle)
{
    uint32_t len;
    if (sciGet(o, sel_signal) & SG_DOESNTTURN)
        return;
    int loop = -1;
    if (angle > 315 || angle < 45)       loop = 3;
    else if (angle > 135 && angle < 225) loop = 2;
    if (loop == -1)
        loop = angle >= 180 ? 1 : 0;
    else if (sciLoops(sciLoad(SR_VIEW, sciGet(o, sel_view), &len)) < 4)
        return;
    sciSet(o, sel_loop, (uint16_t)loop);
}
static SCI_HOT uint16_t kDirLoop(int argc, uint16_t argp) { sciDirLoop(K(0), K(1)); return sciAcc; }

static SCI_HOT uint16_t kSetJump(int argc, uint16_t argp)
{
    uint16_t o = K(0);
    int dx = KS(1), dy = KS(2), gy = KS(3), c, tmp, vx = 0, vy;
    bool neg = dx < 0;
    dx = abs(dx);
    if (dx == 0)
        c = 1;
    else if (dx + dy < 0)
        c = (2 * abs(dy)) / dx;
    else
    {
        c = (dx * 3 / 2 - dy) / dx;
        if (c < 1) c = 1;
    }
    tmp = c * dx + dy;
    if (tmp != 0 && dx != 0)
        vx = (int16_t)((float)(dx * sqrtf((float)gy / (2.0f * (float)tmp))));
    if (neg)
        vx = -vx;
    if (dy < 0 && vx == 0)
        vy = (int)sqrtf((float)gy * (float)abs(2 * dy)) + 1;
    else
        vy = c * vx;
    vy = -abs(vy);
    sciSet(o, sel_xStep, (uint16_t)vx);
    sciSet(o, sel_yStep, (uint16_t)vy);
    return sciAcc;
}

static SCI_HOT uint16_t kInitBresen(int argc, uint16_t argp)
{
    uint16_t m = K(0), c = sciGet(m, sel_client);
    int f = argc >= 2 ? K(1) : 1;
    int mx = (int16_t)sciGet(m, sel_x), my = (int16_t)sciGet(m, sel_y);
    int xs = (int16_t)sciGet(c, sel_xStep) * f, ys = (int16_t)sciGet(c, sel_yStep) * f;
    int step = xs < ys ? ys * 2 : xs * 2;
    int dX = mx - (int16_t)sciGet(c, sel_x), dY = my - (int16_t)sciGet(c, sel_y);
    int16_t mdx = 0, mdy = 0, i1 = 0, i2 = 0, di = 0, incr = 0, xAxis = 0;
    for (;;)
    {
        mdx = (int16_t)xs; mdy = (int16_t)ys; incr = 1;
        if (abs(dX) >= abs(dY))
        {
            xAxis = 1;
            if (dX < 0) mdx = (int16_t)-mdx;
            mdy = (int16_t)(dX ? mdx * dY / dX : 0);
            i1 = (int16_t)(((mdx * dY) - (mdy * dX)) * 2);
            if (dY < 0) { incr = -1; i1 = (int16_t)-i1; }
            i2 = (int16_t)(i1 - dX * 2);
            di = (int16_t)(i1 - dX);
            if (dX < 0) { i1 = (int16_t)-i1; i2 = (int16_t)-i2; di = (int16_t)-di; }
        }
        else
        {
            xAxis = 0;
            if (dY < 0) mdy = (int16_t)-mdy;
            mdx = (int16_t)(dY ? mdy * dX / dY : 0);
            i1 = (int16_t)(((mdy * dX) - (mdx * dY)) * 2);
            if (dX < 0) { incr = -1; i1 = (int16_t)-i1; }
            i2 = (int16_t)(i1 - dY * 2);
            di = (int16_t)(i1 - dY);
            if (dY < 0) { i1 = (int16_t)-i1; i2 = (int16_t)-i2; di = (int16_t)-di; }
            break;
        }
        if (xs <= ys || !xs || ys >= abs(mdy + incr))
            break;
        if (!--step)
            break;
        xs--;
    }
    sciSet(m, sel_dx, (uint16_t)mdx); sciSet(m, sel_dy, (uint16_t)mdy);
    sciSet(m, sel_bI1, (uint16_t)i1); sciSet(m, sel_bI2, (uint16_t)i2); sciSet(m, sel_bDi, (uint16_t)di);
    sciSet(m, sel_bIncr, (uint16_t)incr); sciSet(m, sel_bXAxis, (uint16_t)xAxis);
    return sciAcc;
}

// SCI1 games either count moves in Motion's doit (Abs before DoBresen) or let DoBresen count.
static SCI_HOT int sciOpLen(const uint8_t *p)
{
    int op = p[0] >> 1, b = p[0] & 1, v = b ? 1 : 2;
    switch (op)
    {
    case 0x17: case 0x18: case 0x19: case 0x1A: case 0x1C: case 0x1F: case 0x28: case 0x2C:
    case 0x39: case 0x3A: return 1 + v;
    case 0x20: case 0x21: case 0x22: case 0x2B: return 1 + v + 1;
    case 0x23: return 1 + v + v + 1;
    case 0x25: case 0x2A: return 2;
    case 0x2D: return 1 + v + v;
    case 0x3F: return 3;
    default:
        if (op >= 0x31 && op <= 0x38) return 1 + v;
        if (op >= 0x40) return 1 + v;
        return 1;
    }
}

static SCI_HOT int sciDetectMoveCount(void)
{
    for (int i = 0; i < sciClassN; i++)
    {
        uint16_t c = sciClassAddr[i];
        if (!c || strcmp(sciObjName(c), "Motion") != 0)
            continue;
        uint16_t code = sciMethod(c, sel_doit);
        t_SciScript *s = sciMethodScript;
        if (!code || !s)
            return 1;
        const uint8_t *p = sciImg + s->img + (uint16_t)(code - s->base), *end = sciImg + s->img + SCI_ILEN(s);
        bool abs_ = false;
        while (p < end && (p[0] >> 1) != 0x24)
        {
            if ((p[0] >> 1) == 0x21)
            {
                int k = (p[0] & 1) ? p[1] : sciLe16(p + 1);
                const char *n = sciKNameOf(k);
                if (strcmp(n, "Abs") == 0)
                    abs_ = true;
                else if (strcmp(n, "DoBresen") == 0)
                    return abs_ ? 0 : 1;
            }
            p += sciOpLen(p);
        }
        return 1;
    }
    return 1;
}

static SCI_HOT uint16_t kDoBresen(int argc, uint16_t argp)
{
    uint16_t m = K(0), c = sciGet(m, sel_client);
    bool completed = false;
    if (sciMoveCountInc < 0)
        sciMoveCountInc = sciDetectMoveCount();
    sciSet(c, sel_signal, sciGet(c, sel_signal) & ~SG_HITOBSTACLE);
    int moveCnt = 1, moveSpeed = 0;
    int movSel = sel_bMovCnt >= 0 ? sel_bMovCnt : sel_bMoveCnt;
    if (sciMoveCountInc)
    {
        moveCnt = (int16_t)sciGet(m, movSel) + 1;
        moveSpeed = (int16_t)sciGet(c, sel_moveSpeed);
    }
    uint16_t acc = 0;
    if (moveSpeed < moveCnt)
    {
        moveCnt = 0;
        int cx = (int16_t)sciGet(c, sel_x), cy = (int16_t)sciGet(c, sel_y);
        int mx = (int16_t)sciGet(m, sel_x), my = (int16_t)sciGet(m, sel_y);
        int xAxis = (int16_t)sciGet(m, sel_bXAxis), dx = (int16_t)sciGet(m, sel_dx), dy = (int16_t)sciGet(m, sel_dy);
        int incr = (int16_t)sciGet(m, sel_bIncr), i1 = (int16_t)sciGet(m, sel_bI1), i2 = (int16_t)sciGet(m, sel_bI2);
        int di = (int16_t)sciGet(m, sel_bDi), oi1 = i1, oi2 = i2, odi = di;
        sciSet(m, sel_xLast, (uint16_t)cx);
        sciSet(m, sel_yLast, (uint16_t)cy);
        int nv = sciVarCount(c);
        if (nv > 128) nv = 128;
        uint16_t backup[128];
        for (int i = 0; i < nv; i++)
            backup[i] = sciW((uint16_t)(c + 2 * i));
        if (xAxis) { if (abs(mx - cx) <= abs(dx)) completed = true; }
        else       { if (abs(my - cy) <= abs(dy)) completed = true; }
        if (completed)
        {
            cx = mx;
            cy = my;
        }
        else
        {
            cx += dx;
            cy += dy;
            if (di < 0)
                di += i1;
            else
            {
                di += i2;
                if (xAxis == 0) cx += incr;
                else            cy += incr;
            }
        }
        sciSet(c, sel_x, (uint16_t)cx);
        sciSet(c, sel_y, (uint16_t)cy);
        bool collision;
        if (sel_cantBeHere >= 0)
            collision = (acc = sciInvoke(c, sel_cantBeHere, 0, NULL)) != 0;
        else
            collision = (acc = sciInvoke(c, sel_canBeHere, 0, NULL)) == 0;
        if (collision)
        {
            for (int i = 0; i < nv; i++)
                sciSetW((uint16_t)(c + 2 * i), backup[i]);
            i1 = oi1; i2 = oi2; di = odi;
            sciSet(c, sel_signal, sciGet(c, sel_signal) | SG_HITOBSTACLE);
        }
        sciSet(m, sel_bI1, (uint16_t)i1); sciSet(m, sel_bI2, (uint16_t)i2); sciSet(m, sel_bDi, (uint16_t)di);
        if (sciMoveCountInc)
            sciSet(m, movSel, (uint16_t)moveCnt);
        if (cx == mx && cy == my)
            acc = sciInvoke(m, sel_moveDone, 0, NULL);
        return acc;
    }
    if (sciMoveCountInc)
        sciSet(m, movSel, (uint16_t)moveCnt);
    return sciAcc;
}

static SCI_HOT uint16_t kTextFonts(int argc, uint16_t argp)  { return sciAcc; }
static SCI_HOT uint16_t kShow(int argc, uint16_t argp)       { return sciAcc; }

#include "NabuSciV.inl"

// ---------------------------------------------------------------------------
// SCI0's menu bar, as ScummVM's GfxMenu (engines/sci/graphics/menu.cpp; GPLv2 or later): its items, their
// keys and said specs, and the bar itself. ESC (or the fire button on the bar) opens it; the arrows move,
// Return chooses, ESC closes. A kernel call cannot wait here, so MenuSelect is made again each frame
// while the menu is open (sciKRetry), with the scripts stopped where they are, as Sierra's did.
// ---------------------------------------------------------------------------
#define SCI_MENUS       10
#define SCI_MENU_ITEMS  16
typedef struct
{
    uint16_t key, said, text, tag, right;
    int16_t  textW, rightW;
    uint8_t  textLen, rightLen;                     // textLen 0xFF: all the string (text set by SetMenu).
    bool     on, used, sep;
} t_SciMenuItem;
typedef struct { uint16_t title; int16_t w; } t_SciMenuTitle;
static SCI_BIG t_SciMenuItem  sciMenu[SCI_MENUS][SCI_MENU_ITEMS];
static SCI_BIG t_SciMenuTitle sciMenuT[SCI_MENUS];
static int           sciMenuN, sciMenuChosen;       // sciMenuChosen: items chosen in the open menu, for the log.
static bool          sciMenuOpen;
static int           sciMenuM = 1, sciMenuI = 1;    // The item chosen last (ScummVM's _curMenuId, _curItemId).
static uint16_t      sciMenuBarSave, sciMenuBoxSave;
static t_SciRect     sciMenuBox;
static t_SciPort    *sciMenuOldPort;

static uint16_t kAddMenu(int argc, uint16_t argp)
{
    if (sciMenuN >= SCI_MENUS)
        return sciAcc;
    const char *c = sciStr(K(1));
    int len = (int)strlen(c);
    sciMenuT[sciMenuN].title = K(0);
    sciMenuT[sciMenuN].w = 0;
    t_SciMenuItem *m = sciMenu[sciMenuN++];
    memset(m, 0, sizeof(sciMenu[0]));
    int at = 0;
    for (int i = 0; i < SCI_MENU_ITEMS; i++)
    {
        int beg = at, tagPos = -1, rightPos = -1, ctrlPos = -1, altPos = -1, funcPos = -1;
        while (at < len && c[at] != ':')
        {
            switch (c[at])
            {
            case '=': if (rightPos != at - 1 && tagPos < 0) tagPos = at; break;
            case '`': rightPos = at; break;
            case '^': ctrlPos = at; break;
            case '@': altPos = at; break;
            case '#': if (rightPos >= 0) funcPos = at; break;
            default: break;
            }
            at++;
        }
        int end = at;
        t_SciMenuItem *it = &m[i];
        it->used = it->on = true;
        if (ctrlPos >= 0 && ctrlPos + 1 < len)      // Ctrl: the control character.
            it->key = (uint16_t)(tolower((unsigned char)c[ctrlPos + 1]) & 0x1F);
        if (altPos >= 0 && altPos + 1 < len && !it->key)
            it->key = (uint16_t)(0x1000 | tolower((unsigned char)c[altPos + 1]));      // Alt: none on the NABU.
        if (funcPos >= 0 && funcPos + 1 < len && c[funcPos + 1] >= '0' && c[funcPos + 1] <= '9')
            it->key = (uint16_t)((c[funcPos + 1] == '0' ? 0x44 : 0x3B + c[funcPos + 1] - '1') << 8);
        int textEnd = rightPos >= 0 ? rightPos : tagPos >= 0 ? tagPos : end, seps = 0;
        for (int k = beg; k < textEnd; k++)
        {
            if (c[k] == '!' || c[k] == '-' || c[k] == ' ')
                seps++;
            else if (c[k] == '%' || c[k] == '#')
            {
                seps += 2;
                k++;
            }
        }
        if (seps == textEnd - beg)
            it->sep = true;
        else
        {
            it->text = (uint16_t)(K(1) + beg);
            it->textLen = (uint8_t)(textEnd - beg < 0xFE ? textEnd - beg : 0xFE);
            const char *ct = strstr(c + beg, "Ctrl-");
            if (ct && ct + 5 < c + textEnd)
                it->key = (uint16_t)(tolower((unsigned char)ct[5]) & 0x1F);
        }
        if (rightPos >= 0)
        {
            int rs = rightPos + 1, re = tagPos >= rs ? tagPos : end;
            if (re > rs && c[re - 1] == ' ')
                re--;
            it->right = (uint16_t)(K(1) + rs);
            it->rightLen = (uint8_t)(re - rs < 0xFE ? re - rs : 0xFE);
            if (re - rs == 1 && (c[rs] == '-' || c[rs] == '+' || c[rs] == '='))
                it->key = (uint16_t)c[rs];
        }
        if (tagPos >= 0)
            it->tag = (uint16_t)atoi(c + tagPos + 1);
        at = end + 1;
        if (at >= len)
            break;
    }
    return sciAcc;
}

static SCI_HOT t_SciMenuItem *sciMenuItem(uint16_t id)
{
    int m = (id >> 8) - 1, i = (id & 0xFF) - 1;
    if (m < 0 || m >= sciMenuN || i < 0 || i >= SCI_MENU_ITEMS || !sciMenu[m][i].used)
        return NULL;
    return &sciMenu[m][i];
}

static SCI_HOT uint16_t kSetMenu(int argc, uint16_t argp)
{
    t_SciMenuItem *it = sciMenuItem(K(0));
    for (int a = 1; it && a + 1 < argc; a += 2)
        switch (K(a))
        {
        case 0x6D: it->said = K(a + 1); break;
        case 0x6E: it->text = K(a + 1); it->textLen = 0xFF; break;
        case 0x6F: it->key  = (uint16_t)tolower(K(a + 1) & 0xFF); break;
        case 0x70: it->on   = K(a + 1) != 0; break;
        case 0x71: it->tag  = K(a + 1); break;
        default: break;
        }
    return sciAcc;
}

static SCI_HOT uint16_t kGetMenu(int argc, uint16_t argp)
{
    t_SciMenuItem *it = sciMenuItem(K(0));
    if (it == NULL)
        return 0;
    switch (K(1))
    {
    case 0x6D: return it->said;
    case 0x6E: return it->text;
    case 0x6F: return it->key;
    case 0x70: return it->on;
    case 0x71: return it->tag;
    default:   return 0;
    }
}

static int sciMenuItems(int m)              // Items of menu m (0-based).
{
    int n = 0;
    while (n < SCI_MENU_ITEMS && sciMenu[m][n].used)
        n++;
    return n;
}

// An item's text for the font: right-aligned ones show their keys as the font's Ctrl/Alt signs.
static int sciMenuText(char *buf, uint16_t a, int len, bool keys)
{
    const char *s = sciStr(a);
    int n = 0;
    if (a == 0)
        return 0;
    for (int i = 0; (len == 0xFF ? s[i] != 0 : i < len) && n < 60; i++)
    {
        char ch = s[i];
        if (keys && (ch == '^' || ch == '@'))
        {
            buf[n++] = ch == '^' ? 3 : 2;
            if (s[i + 1])
                buf[n++] = (char)toupper((unsigned char)s[++i]);
            continue;
        }
        if (keys && ch == '#')
            ch = 'F';
        buf[n++] = ch;
    }
    buf[n] = 0;
    return n;
}

static void sciMenuWidths(void)
{
    char b[64];
    int w, h;
    for (int m = 0; m < sciMenuN; m++)
    {
        int n = sciMenuText(b, sciMenuT[m].title, 0xFF, false);
        sciTextWidth(b, n, &w, &h);
        sciMenuT[m].w = (int16_t)w;
        for (int i = 0; i < sciMenuItems(m); i++)
        {
            t_SciMenuItem *it = &sciMenu[m][i];
            n = sciMenuText(b, it->text, it->textLen, false);
            sciTextWidth(b, n, &w, &h);
            it->textW = (int16_t)w;
            n = sciMenuText(b, it->right, it->rightLen, true);
            sciTextWidth(b, n, &w, &h);
            it->rightW = (int16_t)w;
        }
    }
}

static void sciMenuDrawBar(void)
{
    char b[64];
    sciFillRect(sciRect(0, 0, 9, SCI_W), SM_VIS, SCI_WHITE, 0, 0);
    sciFillRect(sciRect(9, 0, 10, SCI_W), SM_VIS, 0, 0, 0);
    sciCur->penClr = 0;
    sciCur->curLeft = 8;
    sciCur->curTop = 1;
    for (int m = 0; m < sciMenuN; m++)
        sciTextDraw(b, sciMenuText(b, sciMenuT[m].title, 0xFF, false));
}

static void sciMenuInvertItem(int item)
{
    if (item <= 0)
        return;
    t_SciRect r = sciMenuBox;
    r.top = (int16_t)(r.top + (item - 1) * sciCur->fontHeight + 1);
    r.bottom = (int16_t)(r.top + sciCur->fontHeight);
    r.left++;
    r.right--;
    sciInvertRect(r);
    sciBitsShow(r);
}

static void sciMenuDraw(int oldM, int newM)
{
    char b[64];
    if (sciMenuBoxSave)
    {
        sciBitsRestore(sciMenuBoxSave);
        sciMenuBoxSave = 0;
        sciBitsShow(sciMenuBox);
        sciRedrawBox(sciMenuBox);
    }
    sciMenuBox.top = 9;
    t_SciRect tr = sciRect(0, 7, 9, 7);
    for (int m = 1; m <= sciMenuN; m++)
    {
        tr.left = tr.right;
        tr.right = (int16_t)(tr.right + sciMenuT[m - 1].w);
        if (m == newM)
            sciMenuBox.left = tr.left;
        if (m == newM || m == oldM)
        {
            t_SciRect r = tr;
            sciRectShift(&r, 1, 0);
            sciInvertRect(r);
        }
    }
    sciBitsShow(sciRect(0, 0, 9, SCI_W));
    int n = sciMenuItems(newM - 1), maxW = 0, maxRW = 0;
    for (int i = 0; i < n; i++)
    {
        if (sciMenu[newM - 1][i].textW > maxW)  maxW = sciMenu[newM - 1][i].textW;
        if (sciMenu[newM - 1][i].rightW > maxRW) maxRW = sciMenu[newM - 1][i].rightW;
    }
    sciMenuBox.bottom = (int16_t)(sciMenuBox.top + 2 + n * sciCur->fontHeight);
    sciMenuBox.right = (int16_t)(sciMenuBox.left + 16 + 4 + 2 + maxW + maxRW - (maxRW ? 0 : 5));
    if (sciMenuBox.right > SCI_W)
        sciRectShift(&sciMenuBox, SCI_W - sciMenuBox.right, 0);
    sciMenuBoxSave = sciBitsSave(sciMenuBox, SM_VIS);
    sciFillRect(sciMenuBox, SM_VIS, 0, 0, 0);
    t_SciRect r = sciMenuBox;
    r.left++; r.right--; r.bottom--;
    sciFillRect(r, SM_VIS, SCI_WHITE, 0, 0);
    r.left += 8;
    int top = r.top + 1;
    for (int i = 0; i < n; i++, top += sciCur->fontHeight)
    {
        t_SciMenuItem *it = &sciMenu[newM - 1][i];
        if (!it->sep)
        {
            sciCur->greyed = !it->on;
            sciCur->curLeft = r.left;
            sciCur->curTop = (int16_t)top;
            sciTextDraw(b, sciMenuText(b, it->text, it->textLen, false));
            sciCur->curLeft = (int16_t)(r.right - it->rightW - 5);
            sciTextDraw(b, sciMenuText(b, it->right, it->rightLen, true));
        }
        else
            for (int x = r.left - 7, y = top + (sciCur->fontHeight >> 1) - 1; x < r.right - 1; x += 2)
                sciFillRect(sciRect(y, x, y + 1, x + 1), SM_VIS, 0, 0, 0);
    }
    sciCur->greyed = false;
    sciFillRect(sciRect(9, 0, 10, SCI_W), SM_VIS, 0, 0, 0);
    sciBitsShow(sciMenuBox);
}

// The item at (m, i), 1-based, as ScummVM's interactiveGetItem: menus wrap; a missing item is the last or first.
static void sciMenuGet(int *m, int *i, bool menuChanged)
{
    if (*m > sciMenuN) *m = 1;
    if (*m <= 0)       *m = sciMenuN;
    int n = sciMenuItems(*m - 1);
    if (*i >= 1 && *i <= n)
        return;
    *i = (*i == 0 || menuChanged) ? n : 1;
}

static void sciMenuClose(void)
{
    if (sciMenuBoxSave)
    {
        sciBitsRestore(sciMenuBoxSave);
        sciMenuBoxSave = 0;
        sciBitsShow(sciMenuBox);
        sciRedrawBox(sciMenuBox);
    }
    if (sciMenuBarSave)
    {
        sciBitsRestore(sciMenuBarSave);
        sciMenuBarSave = 0;
        sciBitsShow(sciRect(0, 0, 10, SCI_W));
    }
    if (sciMenuOldPort)
        sciSetPort(sciMenuOldPort);
    sciMenuOldPort = NULL;
    sciMenuOpen = false;
}

static void sciMenuStart(void)
{
    sciMenuGet(&sciMenuM, &sciMenuI, false);
    sciMenuOldPort = sciSetPort(&sciMenuPort);
    sciSetFont(0);
    sciMenuWidths();
    sciMenuBarSave = sciBitsSave(sciRect(0, 0, 10, SCI_W), SM_VIS);
    sciCur->penClr = 0;
    sciCur->backClr = SCI_WHITE;
    sciMenuDrawBar();
    sciMenuDraw(0, sciMenuM);
    sciMenuInvertItem(sciMenuI);
    sciBitsShow(sciRect(0, 0, 10, SCI_W));
    sciMenuOpen = true;
}

// The open menu's keys and clicks: the item chosen (id), -1 if closed without one, 0 if still open.
static int sciMenuStep(void)
{
    while (sciEvN > 0)
    {
        t_SciEv ev = sciEvQ[0];
        memmove(&sciEvQ[0], &sciEvQ[1], sizeof(t_SciEv) * (size_t)(sciEvN - 1));
        sciEvN--;
        int newM = sciMenuM, newI = sciMenuI;
        if (ev.type == 4)
        {
            uint16_t key = ev.msg;
            t_SciMenuItem *e = &sciMenu[sciMenuM - 1][sciMenuI - 1];
            for (int guard = 0; guard < 40; guard++)
            {
                switch (key)
                {
                case 27:     return -1;
                case 13:     if (e->on) return (sciMenuM << 8) | sciMenuI; break;
                case 0x4B00: newM--; newI = 1; break;
                case 0x4D00: newM++; newI = 1; break;
                case 0x4800: newI--; break;
                case 0x5000: newI++; break;
                default:     break;
                }
                if (newM != sciMenuM || newI != sciMenuI)
                {
                    sciMenuGet(&newM, &newI, newM != sciMenuM);
                    e = &sciMenu[newM - 1][newI - 1];
                    if (key == 0x4B00 || key == 0x4D00)
                        key = 0x5000;
                }
                if (!e->sep)
                    break;
            }
        }
        else if (ev.type == 1)                      // A click: on the bar, a menu; below, an item.
        {
            if (sciMouseY < 10)
            {
                int x = 8, m = 0;
                for (int k = 1; k <= sciMenuN && !m; x += sciMenuT[k - 1].w, k++)
                    if (sciMouseX >= x && sciMouseX < x + sciMenuT[k - 1].w)
                        m = k;
                if (m)
                {
                    newM = m;
                    newI = 1;
                }
            }
            else if (sciMouseX >= sciMenuBox.left && sciMouseX < sciMenuBox.right && sciMouseY >= sciMenuBox.top + 1)
            {
                int i = (sciMouseY - sciMenuBox.top - 1) / sciCur->fontHeight + 1;
                if (i >= 1 && i <= sciMenuItems(sciMenuM - 1))
                {
                    t_SciMenuItem *e = &sciMenu[sciMenuM - 1][i - 1];
                    if (e->on && !e->sep)
                    {
                        sciMenuI = i;
                        return (sciMenuM << 8) | i;
                    }
                }
            }
            else
                return -1;
        }
        if (newM != sciMenuM || newI != sciMenuI)
        {
            if (newM != sciMenuM)
                sciMenuDraw(sciMenuM, newM);
            else
                sciMenuInvertItem(sciMenuI);
            sciMenuInvertItem(newI);
            sciMenuM = newM;
            sciMenuI = newI;
        }
    }
    return 0;
}

static uint16_t kMenuSelect(int argc, uint16_t argp)
{
    uint16_t ev = K(0), r = 0;
    bool claim = false;
    if (sel_claimed == -2)
        sel_claimed = sciSelFind("claimed");
    if (sciMenuOpen)
    {
        int s = sciMenuStep();
        if (s == 0)
        {
            sciKRetry = true;                       // Still open: this call again next frame.
            sciWaitUntil = sciHostTicks() + 1;
            sciYield = true;
            return 0;
        }
        sciMenuClose();
        sciSet(ev, sel_claimed, 1);
        sciMenuChosen += s > 0;
        return s > 0 ? (uint16_t)s : 0;
    }
    int type = (int16_t)sciGet(ev, sel_type);
    if (type == 4)
    {
        uint16_t key = sciGet(ev, sel_message);
        if (key == 27)
        {
            if (sciMenuN > 0 && sciDepth == 0)
            {
                sciMenuStart();
                sciKRetry = true;
                sciWaitUntil = sciHostTicks() + 1;
                sciYield = true;
                return 0;
            }
            return 0;
        }
        if (key == 0)
            return 0;
        for (int m = 0; m < sciMenuN && !r; m++)
            for (int i = 0; i < SCI_MENU_ITEMS && !r; i++)
            {
                t_SciMenuItem *it = &sciMenu[m][i];
                if (it->used && it->on && it->key && it->key == ((key >= 'A' && key <= 'Z') ? key + 32 : key))
                    r = (uint16_t)(((m + 1) << 8) | (i + 1));
            }
    }
    else if (type == 0x80 && svOn && svValid)       // Typed: an item whose said spec it matches.
    {
        for (int m = 0; m < sciMenuN && !r; m++)
            for (int i = 0; i < SCI_MENU_ITEMS && !r; i++)
            {
                t_SciMenuItem *it = &sciMenu[m][i];
                if (it->used && it->on && it->said >= SH_FREE && svSaidSpec(sciHeap + it->said, sciHeap + 0x10000))
                {
                    svDontClaim = false;
                    if (svMatch(svPn, svSn, 0) == 1)
                        r = (uint16_t)(((m + 1) << 8) | (i + 1));
                }
            }
    }
    else if (type == 1 && sciMouseY < 10 && sciMenuN > 0 && sciDepth == 0)
    {
        sciMenuStart();
        sciPushEvent(1, 0, 0);                      // The click picks the menu under it.
        sciKRetry = true;
        sciWaitUntil = sciHostTicks() + 1;
        sciYield = true;
        return 0;
    }
    if (r || claim)
        sciSet(ev, sel_claimed, 1);
    return r;
}

// DrawMenuBar(1) shows the bar, DrawMenuBar(0) clears it (ScummVM's kernelDrawMenuBar).
static uint16_t kDrawMenuBar(int argc, uint16_t argp)
{
    t_SciPort *old = sciSetPort(&sciMenuPort);
    if (K(0))
    {
        sciSetFont(0);
        sciMenuWidths();
        sciMenuDrawBar();
        sciBitsShow(sciRect(0, 0, 9, SCI_W));
    }
    else
    {
        sciFillRect(sciRect(0, 0, 9, SCI_W), SM_VIS, 0, 0, 0);
        sciBitsShow(sciRect(0, 0, 10, SCI_W));
    }
    sciSetPort(old);
    return sciAcc;
}

#include "NabuSciS.inl"
#include "NabuSciP.inl"
#include "NabuSciF.inl"

// ---------------------------------------------------------------------------
static SCI_HOT void sciGfxInit(void)
{
    sciSndInit();
    sciFileInit();
    if (sciHunkMem == NULL)                         // From the top of the cache.
    {
        sciHunkSize = SCI_HUNK_SIZE;
        sciPoolSize -= sciHunkSize;
        sciHunkMem = sciPool + sciPoolSize;
    }
    if (sciDisp == NULL)
    {
        sciPoolSize -= SCI_W * SCI_H;
        sciDisp = sciPool + sciPoolSize;
    }
    memset(sciHunks, 0, sizeof(sciHunks));
    memset(sciVis, 0, SCI_W * SCI_H);
    memset(sciPri, 0, SCI_W * SCI_H);
    memset(sciCtl, 0, SCI_W * SCI_H);
    memset(sciDisp, 0, SCI_W * SCI_H);
    sciDirty = sciRect(0, 0, SCI_H, SCI_W);
    sciDirtyAny = true;
    for (int i = 0; i < 256; i++)
    {
        sciIdentity[i] = (uint8_t)i;
        sciIntensity[i] = 100;
        sciPal[i][0] = sciPal[i][1] = sciPal[i][2] = 0;
        sciPalFlag[i] = 0;
    }
    for (int i = 0; i < 6; i++)
        sciVMaps[i].num = -1;
    sciPalFlag[0] = sciPalFlag[255] = 1;
    sciPal[255][0] = sciPal[255][1] = sciPal[255][2] = 255;
    sciPalStamp = 1;
    sciPicNotValid = 0;
    if (sciVer == 0)
    {
        // EGA. A picture's pixel may be two colours dithered (sciSeen): shown as their mean, which the
        // NABU's picture likes better than a checkerboard. 0-15 are the plain ones.
        static const uint8_t ega[16][3] = {
            { 0x00, 0x00, 0x00 }, { 0x00, 0x00, 0xAA }, { 0x00, 0xAA, 0x00 }, { 0x00, 0xAA, 0xAA },
            { 0xAA, 0x00, 0x00 }, { 0xAA, 0x00, 0xAA }, { 0xAA, 0x55, 0x00 }, { 0xAA, 0xAA, 0xAA },
            { 0x55, 0x55, 0x55 }, { 0x55, 0x55, 0xFF }, { 0x55, 0xFF, 0x55 }, { 0x55, 0xFF, 0xFF },
            { 0xFF, 0x55, 0x55 }, { 0xFF, 0x55, 0xFF }, { 0xFF, 0xFF, 0x55 }, { 0xFF, 0xFF, 0xFF } };
        for (int i = 0; i < 256; i++)
        {
            int a = i & 15, b = (i ^ (i >> 4)) & 15;
            for (int k = 0; k < 3; k++)
                sciPal[i][k] = (uint8_t)((ega[a][k] + ega[b][k] + 1) / 2);
            sciPalFlag[i] = 1;
        }
    }
    else
        sciPalFromResource(999, true);
    sciPalOnScreen();
    sciCastN = sciLastCastN = 0;
    sciEvN = 0;
    sciFastCast = -1;
    sciMoveCountInc = -1;
    sciSetCursorType = -1;
    sciMenuN = 0;
    sel_palette = sciSelFind("palette");
    sel_moveDone = sciSelFind("moveDone");
    sel_isBlocked = sciSelFind("isBlocked");
    sel_looper = sciSelFind("looper");
    sel_topString = sciSelFind("topString");
    sel_bMovCnt = sciSelFind("b-moveCnt");
    sciPortsInit();
}

#define SCI_GFX_KERNEL \
    { "Animate", kAnimate }, { "AddToPic", kAddToPic }, { "DrawPic", kDrawPic }, { "PicNotValid", kPicNotValid }, \
    { "DrawCel", kDrawCel }, { "NumLoops", kNumLoops }, { "NumCels", kNumCels }, { "CelWide", kCelWide }, \
    { "CelHigh", kCelHigh }, { "IsItSkip", kIsItSkip }, { "GetPort", kGetPort }, { "SetPort", kSetPort }, \
    { "NewWindow", kNewWindow }, { "DisposeWindow", kDisposeWindow }, { "Graph", kGraph }, { "Palette", kPalette }, \
    { "TextSize", kTextSize }, { "Display", kDisplay }, { "DrawStatus", kDrawStatus }, { "DrawControl", kDrawControl }, \
    { "HiliteControl", kHiliteControl }, { "EditControl", kEditControl }, { "GetEvent", kGetEvent }, \
    { "MapKeyToDir", kMapKeyToDir }, { "GlobalToLocal", kGlobalToLocal }, { "LocalToGlobal", kLocalToGlobal }, \
    { "SetCursor", kSetCursor }, { "MoveCursor", kMoveCursor }, { "OnControl", kOnControl }, \
    { "CanBeHere", kCanBeHere }, { "CantBeHere", kCantBeHere }, { "SetNowSeen", kSetNowSeen }, \
    { "BaseSetter", kBaseSetter }, { "CoordPri", kCoordPri }, { "DirLoop", kDirLoop }, { "SetJump", kSetJump }, \
    { "InitBresen", kInitBresen }, { "DoBresen", kDoBresen }, { "TextFonts", kTextFonts }, \
    { "TextColors", kTextFonts }, { "Show", kShow }, { "ShakeScreen", kShow }, { "SetVideoMode", kShow }, \
    { "DrawMenuBar", kDrawMenuBar }, { "AddMenu", kAddMenu }, { "SetMenu", kSetMenu }, \
    { "GetMenu", kGetMenu }, { "MenuSelect", kMenuSelect }, { "AssertPalette", kShow }, { "DoSound", kDoSound }, { "AvoidPath", kAvoidPath }, \
    { "FileIO", kFileIO }, { "SaveGame", kSaveGame }, { "RestoreGame", kRestoreGame }, \
    { "GetSaveFiles", kGetSaveFiles }, { "CheckSaveGame", kCheckSaveGame }, { "RestartGame", kRestartGame }
