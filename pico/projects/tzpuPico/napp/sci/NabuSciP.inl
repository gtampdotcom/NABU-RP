/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSciP.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - SCI1's AvoidPath: the shortest way between two points around a room's
//                  polygons, over the graph of their corners (part of NabuSci).
//
//                  The interface and the access rules follow ScummVM's SCI engine (GPLv2 or later):
//                  engine/kpathing.cpp. The search here is a smaller one of our own.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define SCI_POLYS       24
#define SCI_PVERTS      128
#define SCI_PLAST       0x7777

enum { PA_TOTAL, PA_NEAREST, PA_BARRED, PA_CONTAINED };
typedef struct { int16_t x, y; } t_SciPt;
typedef struct { int type, first, n; bool ignore; } t_SciPoly;

static t_SciPt   sciPv[SCI_PVERTS + 2];             // Corners, then the start and the end.
static t_SciPoly sciPolys[SCI_POLYS];
static int       sciNPoly, sciNPv;
static int       sel_points = -1;

static SCI_HOT bool sciPolyRead(uint16_t o, t_SciPoly *p)
{
    if (sel_points < 0)
        sel_points = sciSelFind("points");
    if (!sciIsObj(o) || sel_points < 0)
        return false;
    uint16_t pts = sciGet(o, sel_points);
    int n = (int16_t)sciGet(o, sel_size);
    if (pts == 0 || n < 1 || sciNPv + n > SCI_PVERTS)
        return false;
    p->type = (int16_t)sciGet(o, sel_type);
    p->first = sciNPv;
    p->n = n;
    p->ignore = false;
    for (int i = 0; i < n; i++)
    {
        sciPv[sciNPv].x = (int16_t)sciW((uint16_t)(pts + 4 * i));
        sciPv[sciNPv].y = (int16_t)sciW((uint16_t)(pts + 4 * i + 2));
        sciNPv++;
    }
    return true;
}

static SCI_HOT void sciPolysRead(uint16_t list)
{
    sciNPoly = sciNPv = 0;
    if (list == 0)
        return;
    for (uint16_t nd = sciW(list); nd && sciNPoly < SCI_POLYS; nd = sciW((uint16_t)(nd + LN_NEXT)))
        if (sciPolyRead(sciW((uint16_t)(nd + LN_VAL)), &sciPolys[sciNPoly]))
            sciNPoly++;
}

static SCI_HOT int32_t sciCross(t_SciPt a, t_SciPt b, t_SciPt c)
{
    return (int32_t)(b.x - a.x) * (c.y - a.y) - (int32_t)(b.y - a.y) * (c.x - a.x);
}

// Strictly inside (twice the coordinates, so midpoints stay whole). On the edge: not inside.
static SCI_HOT bool sciPolyInside2(const t_SciPoly *p, int32_t x2, int32_t y2)
{
    bool in = false;
    for (int i = 0, j = p->n - 1; i < p->n; j = i++)
    {
        t_SciPt a = sciPv[p->first + i], b = sciPv[p->first + j];
        int32_t ax = 2 * a.x, ay = 2 * a.y, bx = 2 * b.x, by = 2 * b.y;
        int64_t c = (int64_t)(bx - ax) * (y2 - ay) - (int64_t)(by - ay) * (x2 - ax);
        if (c == 0 && x2 >= (ax < bx ? ax : bx) && x2 <= (ax > bx ? ax : bx) && y2 >= (ay < by ? ay : by) && y2 <= (ay > by ? ay : by))
            return false;
        if ((ay > y2) != (by > y2))
        {
            int64_t xi = (int64_t)(bx - ax) * (y2 - ay);
            int64_t d = by - ay;
            // x2 < ax + xi / d
            bool left = d > 0 ? (int64_t)(x2 - ax) * d < xi : (int64_t)(x2 - ax) * d > xi;
            if (left)
                in = !in;
        }
    }
    return in;
}
static SCI_HOT bool sciPolyInside(const t_SciPoly *p, t_SciPt q) { return sciPolyInside2(p, 2 * q.x, 2 * q.y); }

// Where a polygon blocks: barred ones from inside, contained ones from outside.
static SCI_HOT bool sciPolyBlocks2(const t_SciPoly *p, int32_t x2, int32_t y2)
{
    bool in = sciPolyInside2(p, x2, y2);
    return p->type == PA_CONTAINED ? !in : in;
}

static SCI_HOT bool sciSegClear(t_SciPt a, t_SciPt b)
{
    for (int k = 0; k < sciNPoly; k++)
    {
        const t_SciPoly *p = &sciPolys[k];
        if (p->ignore)
            continue;
        for (int i = 0, j = p->n - 1; i < p->n; j = i++)
        {
            t_SciPt c = sciPv[p->first + j], d = sciPv[p->first + i];
            int32_t d1 = sciCross(a, b, c), d2 = sciCross(a, b, d), d3 = sciCross(c, d, a), d4 = sciCross(c, d, b);
            if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0)))
                return false;
        }
        // Through the inside from corner to corner, or along a reflex corner.
        if (sciPolyBlocks2(p, a.x + b.x, a.y + b.y))
            return false;
        int32_t qx = (3 * a.x + b.x), qy = (3 * a.y + b.y), rx = (a.x + 3 * b.x), ry = (a.y + 3 * b.y);
        if ((qx % 2 == 0 && qy % 2 == 0 && sciPolyBlocks2(p, qx / 2, qy / 2)) ||
            (rx % 2 == 0 && ry % 2 == 0 && sciPolyBlocks2(p, rx / 2, ry / 2)))
            return false;
    }
    return true;
}

// The point on the polygon's edge nearest q.
static SCI_HOT t_SciPt sciPolyNearest(const t_SciPoly *p, t_SciPt q)
{
    t_SciPt best = sciPv[p->first];
    int64_t bd = -1;
    for (int i = 0, j = p->n - 1; i < p->n; j = i++)
    {
        t_SciPt a = sciPv[p->first + j], b = sciPv[p->first + i];
        int32_t dx = b.x - a.x, dy = b.y - a.y, len = dx * dx + dy * dy;
        int32_t t = len ? ((q.x - a.x) * dx + (q.y - a.y) * dy) : 0;
        t_SciPt c;
        if (len == 0 || t <= 0)  c = a;
        else if (t >= len)       c = b;
        else
        {
            c.x = (int16_t)(a.x + (int32_t)((int64_t)dx * t / len));
            c.y = (int16_t)(a.y + (int32_t)((int64_t)dy * t / len));
        }
        int64_t d = (int64_t)(c.x - q.x) * (c.x - q.x) + (int64_t)(c.y - q.y) * (c.y - q.y);
        if (bd < 0 || d < bd)
        {
            bd = d;
            best = c;
        }
    }
    return best;
}

static SCI_HOT uint16_t sciPathOut(const t_SciPt *pts, int n)
{
    uint16_t a = sciAllocH((uint16_t)(4 * (n + 1)));
    if (a == 0)
        return 0;
    for (int i = 0; i < n; i++)
    {
        sciSetW((uint16_t)(a + 4 * i), (uint16_t)pts[i].x);
        sciSetW((uint16_t)(a + 4 * i + 2), (uint16_t)pts[i].y);
    }
    sciSetW((uint16_t)(a + 4 * n), SCI_PLAST);
    sciSetW((uint16_t)(a + 4 * n + 2), SCI_PLAST);
    return a;
}

static SCI_HOT uint16_t kAvoidPath(int argc, uint16_t argp)
{
    t_SciPt start = { KS(0), KS(1) };
    if (argc == 3)
    {
        sciPolysRead(0);
        t_SciPoly p;
        if (!sciPolyRead(K(2), &p))
            return 0;
        // Barred for the test: inside or on its edge.
        bool on = !sciPolyInside(&p, start);
        if (on)
        {
            t_SciPt q = sciPolyNearest(&p, start);
            return q.x == start.x && q.y == start.y;
        }
        return 1;
    }
    if (argc < 6)
        return 0;
    t_SciPt end = { KS(2), KS(3) }, out[SCI_PVERTS + 6];
    int nout = 0;
    bool prepend = false, append = false;
    t_SciPt pre = start, app = end;
    sciPolysRead(K(4));

    // The end off the screen: walk to the edge on the way to it, then on.
    if (end.x < 0 || end.x > 319 || end.y < 0 || end.y > 189)
    {
        t_SciPt e = end;
        int32_t dx = end.x - start.x, dy = end.y - start.y;
        double t = 1.0;                              // The part of the way still on the screen.
        if (end.x < 0 && dx)   { double u = (double)(0 - start.x) / dx;   if (u < t) t = u; }
        if (end.x > 319 && dx) { double u = (double)(319 - start.x) / dx; if (u < t) t = u; }
        if (end.y < 0 && dy)   { double u = (double)(0 - start.y) / dy;   if (u < t) t = u; }
        if (end.y > 189 && dy) { double u = (double)(189 - start.y) / dy; if (u < t) t = u; }
        if (t < 0) t = 0;
        e.x = (int16_t)(start.x + dx * t);
        e.y = (int16_t)(start.y + dy * t);
        append = true;
        app = end;
        end = e;
    }

    for (int k = 0; k < sciNPoly; k++)
    {
        t_SciPoly *p = &sciPolys[k];
        bool sIn = sciPolyInside(p, start), eIn = sciPolyInside(p, end);
        switch (p->type)
        {
        case PA_TOTAL:
            if (sIn || eIn)
                p->ignore = true;
            break;
        case PA_NEAREST:
            if (sIn)
                p->ignore = true;
            else if (eIn)
                end = sciPolyNearest(p, end);
            break;
        case PA_BARRED:
            if (sIn)
            {
                prepend = true;
                pre = start;
                start = sciPolyNearest(p, start);
            }
            if (eIn)
            {
                end = sciPolyNearest(p, end);
                append = false;
            }
            break;
        case PA_CONTAINED:
            t_SciPt q = sciPolyNearest(p, start);
            if (!sIn && (q.x != start.x || q.y != start.y))
            {
                prepend = true;
                pre = start;
                start = q;
            }
            if (!eIn)
            {
                end = sciPolyNearest(p, end);
                append = false;
            }
            break;
        default:
            p->ignore = true;
            break;
        }
    }

    int s = sciNPv, e = sciNPv + 1, nv = sciNPv + 2;
    sciPv[s] = start;
    sciPv[e] = end;
    static int32_t dist[SCI_PVERTS + 2];
    static int16_t prev[SCI_PVERTS + 2];
    static bool    done[SCI_PVERTS + 2];
    for (int i = 0; i < nv; i++)
    {
        dist[i] = 0x7FFFFFFF;
        prev[i] = -1;
        done[i] = false;
    }
    for (int k = 0; k < sciNPoly; k++)               // Corners of ignored polygons are no stops.
        if (sciPolys[k].ignore)
            for (int i = 0; i < sciPolys[k].n; i++)
                done[sciPolys[k].first + i] = true;
    dist[s] = 0;
    for (;;)
    {
        int u = -1;
        for (int i = 0; i < nv; i++)
            if (!done[i] && dist[i] != 0x7FFFFFFF && (u < 0 || dist[i] < dist[u]))
                u = i;
        if (u < 0 || u == e)
            break;
        done[u] = true;
        for (int v = 0; v < nv; v++)
        {
            if (done[v] || v == u)
                continue;
            int32_t dx = sciPv[v].x - sciPv[u].x, dy = sciPv[v].y - sciPv[u].y;
            int32_t d = dist[u] + (int32_t)sqrtf((float)(dx * dx + dy * dy) * 16.0f);
            if (d < dist[v] && sciSegClear(sciPv[u], sciPv[v]))
            {
                dist[v] = d;
                prev[v] = (int16_t)u;
            }
        }
    }

    if (prepend)
        out[nout++] = pre;
    if (dist[e] == 0x7FFFFFFF)                       // No way there: stay put.
    {
        out[nout++] = start;
        out[nout++] = start;
        return sciPathOut(out, nout);
    }
    int chain[SCI_PVERTS + 2], nc = 0;
    for (int v = e; v >= 0 && nc < SCI_PVERTS + 2; v = prev[v])
        chain[nc++] = v;
    for (int i = nc - 1; i >= 0; i--)
        out[nout++] = sciPv[chain[i]];
    if (append)
        out[nout++] = app;
    return sciPathOut(out, nout);
}
