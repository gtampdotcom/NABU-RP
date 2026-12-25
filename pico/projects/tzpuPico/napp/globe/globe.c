// globe.c - the Earth turning in space, half in the sun and half in the night with its towns lit, and the moon going round it, for
// the NABU picoZ80 as a native program (.nap), a screensaver: put it in the menu's screensavers/ folder and choose it in the
// Settings. Any key or a joystick moved: back to the menu.
// The map is this program's own: the coasts as a few hundred points put down by hand, filled in when it starts. Each dot of the
// ball has its place on the map worked out once; to turn it is only to look a little farther along the map.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define MW          512                         // The map: round the Earth,
#define MH          160                         // and from the north down.
#define R           78
#define D           (2 * R)
#define CX          128
#define CY          96
#define STEP        4                           // Frames for one of the map's columns: round in 34 s.
enum { C_BG = 1, C_DIM, C_SEA, C_SHORE, C_GREEN, C_WOOD, C_SAND, C_ROCK, C_ICE, N_SEA, N_LAND, N_ICE, C_TOWN, C_MOON, C_MOON2 };
#define TOWN        0x10

static uint8_t  map[MH][MW];
static uint16_t lon[D][D];                      // A dot's column on the map, 0xFFFF: not on the ball;
static uint8_t  lat[D][D];                      // its row.
static int8_t   nx[D], nz[R][R];                // The way it faces, of 100: across, and to the eye (a quarter: the others are the same).
#define QUARTER(i)  ((i) < R ? R - 1 - (i) : (i) - R)

// The coasts: longitude, latitude; 999 ends one. The first number of each is what it is.
static const int16_t coast[] = {
    C_GREEN, -168,66, -162,70, -156,71, -141,70, -128,70, -115,68, -108,68, -95,69, -94,72, -88,68, -82,69, -81,67, -87,64, -94,61, -94,58, -88,56, -82,55, -82,52,
        -79,51, -79,55, -77,57, -78,62, -72,62, -69,59, -64,60, -61,56, -56,53, -60,50, -66,50, -65,48, -61,46, -66,44, -70,43, -70,41, -74,40, -76,37, -76,35, -81,32,
        -80,27, -80,25, -82,27, -83,30, -89,30, -94,29, -97,27, -97,22, -95,18, -91,18, -90,21, -87,21, -88,16, -83,15, -83,11, -80,9, -77,8, -79,7, -83,8, -87,13,
        -94,16, -98,16, -105,20, -106,23, -109,26, -113,31, -115,31, -110,24, -110,23, -112,25, -115,28, -117,32, -121,35, -124,40, -124,47, -123,49, -128,51,
        -133,56, -140,60, -147,61, -152,59, -158,56, -164,54, -158,58, -165,61, -165,64, -161,65, 999,      // North America
    C_ICE, -80,73, -88,73, -85,70, -78,70, -73,68, -73,65, -78,64, -68,62, -62,66, -68,70, 999,             // Baffin and those round it
    C_ICE, -117,73, -105,73, -102,69, -115,69, 999,     C_ICE, -90,76, -80,76, -62,82, -75,83, -92,81, 999,
    C_ICE, -125,74, -117,75, -116,73, -122,71, 999,     C_WOOD, -59,48, -56,51, -53,47, 999,
    C_GREEN, -85,22, -80,23, -74,20, -78,20, 999,       C_GREEN, -74,20, -69,20, -69,18, -74,18, 999,       // Cuba, Hispaniola
    C_ICE, -73,78, -60,82, -33,84, -18,80, -20,73, -25,70, -38,65, -43,60, -49,61, -54,67, -52,70, -58,75, -68,76, 999,     // Greenland
    C_GREEN, -24,65, -16,67, -14,65, -19,63, 999,                                                           // Iceland
    C_GREEN, -77,8, -72,12, -62,10, -52,5, -50,0, -44,-3, -35,-6, -35,-9, -39,-14, -39,-18, -42,-23, -48,-26, -49,-29, -54,-34, -58,-34, -57,-38, -62,-39, -65,-42,
        -66,-46, -69,-51, -68,-55, -73,-53, -75,-48, -73,-42, -73,-37, -71,-30, -70,-19, -76,-14, -81,-6, -80,-2, -78,2, -77,6, 999,        // South America
    C_GREEN, -6,35, 10,37, 11,33, 20,31, 25,32, 32,31, 34,27, 37,21, 39,16, 43,12, 51,12, 48,5, 41,-2, 39,-7, 41,-15, 35,-20, 35,-24, 33,-26, 31,-30, 26,-34, 18,-35,
        15,-27, 12,-18, 14,-11, 9,-1, 9,4, 4,6, -8,4, -13,8, -17,14, -17,21, -10,30, 999,                   // Africa
    C_GREEN, 44,-25, 47,-25, 50,-15, 49,-12, 44,-17, 999,                                                   // Madagascar
    C_GREEN, -9,37, -9,43, -2,43, -1,46, -5,48, 2,51, 8,54, 8,57, 11,57, 11,54, 20,54, 21,57, 24,59, 30,60, 23,60, 21,62, 25,65, 22,66, 17,61, 19,60, 16,56, 13,55,
        11,59, 6,58, 5,62, 12,66, 19,70, 28,71, 41,67, 34,66, 40,65, 44,66, 44,68, 54,68, 68,69, 67,72, 73,72, 73,68, 80,72, 100,76, 105,77, 113,74, 130,71, 140,73,
        160,70, 180,69, 180,65, 178,62, 170,60, 163,59, 162,55, 157,51, 156,57, 163,62, 155,59, 142,59, 136,55, 141,52, 140,48, 135,43, 130,42, 129,36, 126,34, 125,39,
        121,40, 118,39, 122,37, 119,35, 122,31, 121,27, 116,23, 110,21, 106,20, 109,13, 105,9, 102,12, 99,9, 103,1, 100,6, 98,9, 98,15, 94,17, 91,22, 87,21, 80,15,
        80,11, 77,8, 74,15, 72,20, 69,22, 67,25, 57,26, 50,30, 48,30, 50,26, 52,24, 56,26, 57,24, 60,22, 55,17, 44,13, 42,17, 39,21, 35,28, 34,31, 36,36, 30,36, 27,37,
        26,40, 23,40, 24,38, 22,36, 19,41, 14,45, 13,44, 18,40, 16,38, 12,42, 9,44, 3,43, 3,42, -1,39, -2,37, -5,36, 999,   // Europe and Asia
    C_WOOD, -180,69, -180,65, -170,66, 999,             C_SEA, 28,42, 31,46, 37,47, 41,42, 35,42, 31,41, 999,       // Its end over the edge; the Black Sea,
    C_SEA, 47,44, 52,47, 53,42, 54,37, 50,37, 49,41, 999,                                                   // the Caspian
    C_SEA, -92,47, -84,48, -80,44, -83,42, -87,42, 999,                                                     // and the Great Lakes
    C_GREEN, -5,50, 1,51, 1,53, -2,56, -2,57, -5,59, -5,54, -3,53, -5,52, 999,      C_GREEN, -10,52, -6,52, -6,55, -9,54, 999,      // Britain, Ireland
    C_ICE, 11,79, 16,77, 25,80, 15,80, 999,             C_ICE, 52,71, 56,71, 68,77, 60,76, 999,
    C_GREEN, 130,31, 131,34, 136,36, 140,40, 141,42, 142,39, 141,36, 139,35, 135,33, 999,   C_GREEN, 140,42, 142,46, 146,43, 143,42, 999,   // Japan
    C_WOOD, 142,46, 143,54, 144,50, 143,46, 999,        C_WOOD, 120,23, 121,25, 122,25, 121,22, 999,
    C_WOOD, 120,18, 122,18, 122,14, 124,13, 120,14, 999,    C_WOOD, 122,7, 125,10, 127,7, 125,6, 999,       // The Philippines
    C_WOOD, 109,1, 113,3, 117,7, 119,5, 117,1, 116,-4, 111,-3, 999,     C_WOOD, 95,6, 98,4, 104,-2, 106,-6, 102,-5, 999,    // Borneo, Sumatra
    C_WOOD, 105,-6, 114,-7, 114,-9, 106,-8, 999,        C_WOOD, 119,-5, 120,1, 125,2, 121,-1, 123,-5, 121,-3, 999,
    C_WOOD, 131,-1, 138,-2, 147,-6, 151,-10, 143,-9, 138,-8, 133,-4, 999,           C_GREEN, 80,10, 82,7, 80,6, 999,        // New Guinea, Sri Lanka
    C_GREEN, 114,-22, 122,-18, 129,-15, 132,-11, 136,-12, 136,-15, 140,-17, 142,-11, 146,-19, 153,-25, 153,-31, 150,-37, 144,-39, 138,-35, 135,-34, 131,-31, 124,-33,
        118,-35, 115,-34, 114,-26, 999,                                                                     // Australia
    C_WOOD, 145,-41, 148,-41, 147,-44, 999,             C_WOOD, 173,-35, 178,-38, 175,-42, 174,-39, 999,    C_WOOD, 173,-41, 174,-42, 170,-46, 167,-46, 169,-43, 999,
    C_ICE, -180,-78, -150,-77, -130,-74, -100,-72, -75,-73, -68,-67, -57,-63, -62,-70, -60,-75, -35,-78, -20,-73, 0,-70, 30,-69, 55,-66, 90,-66, 110,-66, 135,-66,
        150,-68, 170,-72, 165,-78, 180,-78, 180,-91, -180,-91, 999,                                         // Antarctica
};
// What is no green: an oval round (longitude, latitude), so wide and high.
static const int16_t patch[][5] = {
    { C_SAND, 8, 23, 27, 8 }, { C_SAND, 28, 23, 9, 8 }, { C_SAND, 46, 23, 11, 8 }, { C_SAND, 58, 32, 9, 6 }, { C_SAND, 62, 42, 13, 5 }, { C_SAND, 70, 27, 5, 4 },
    { C_SAND, 98, 42, 17, 4 }, { C_SAND, 129, -25, 12, 7 }, { C_SAND, -110, 32, 8, 7 }, { C_SAND, 20, -24, 6, 5 }, { C_SAND, -69, -45, 4, 7 }, { C_SAND, 45, 8, 6, 5 },
    { C_WOOD, -62, -4, 13, 8 }, { C_WOOD, 20, 0, 11, 5 }, { C_WOOD, 102, 17, 8, 9 }, { C_WOOD, 100, 60, 48, 6 }, { C_WOOD, 45, 61, 20, 4 }, { C_WOOD, -100, 56, 32, 5 },
    { C_WOOD, -76, 48, 12, 5 }, { C_WOOD, 16, 62, 5, 4 }, { C_ROCK, 87, 33, 14, 3 }, { C_ROCK, -112, 44, 4, 9 }, { C_ROCK, -71, -22, 3, 14 }, { C_ROCK, 38, 9, 4, 4 },
    { C_ROCK, 73, 38, 5, 3 }, { C_ROCK, -122, 55, 4, 6 }, { C_ICE, 88, 30, 9, 1 }, { C_ICE, 10, 46, 3, 1 }, { C_ICE, -150, 62, 5, 2 },
};
static const int8_t towns[][2] = {              // Longitude / 2, latitude.
    { -37, 41 }, { -36, 42 }, { -38, 39 }, { -44, 42 }, { -42, 34 }, { -48, 30 }, { -59, 34 }, { -61, 38 }, { -61, 47 }, { -50, 19 }, { -40, 26 }, { -40, 44 }, { -52, 40 },
    { -23, -23 }, { -22, -23 }, { -29, -34 }, { -35, -33 }, { -38, -12 }, { -37, 5 }, { -19, -8 }, { -33, 10 },
    { 0, 51 }, { 1, 49 }, { -2, 40 }, { 6, 52 }, { 6, 45 }, { 8, 48 }, { 10, 52 }, { 14, 41 }, { 19, 56 }, { 15, 50 }, { 3, 51 }, { 15, 60 }, { 12, 38 },
    { 15, 30 }, { 2, 6 }, { 18, -1 }, { 14, -26 }, { 9, -34 }, { 23, 25 }, { 26, 36 }, { 27, 25 }, { 17, 32 }, { -4, 34 },
    { 38, 28 }, { 36, 19 }, { 44, 22 }, { 40, 13 }, { 33, 25 }, { 36, 31 }, { 38, 13 }, { 50, 14 }, { 53, 11 }, { 51, 1 }, { 53, -6 }, { 60, 14 },
    { 58, 40 }, { 60, 31 }, { 57, 23 }, { 52, 30 }, { 63, 37 }, { 69, 35 }, { 67, 35 }, { 57, 30 }, { 60, 25 }, { 75, -33 }, { 72, -37 }, { 76, -27 }, { 58, -32 },
    { 41, 55 }, { 30, 57 }, { 65, 43 },
};

static float column(float lo) { return (lo + 180) * (MW / 360.0f); }
static float row(float la) { return (90 - la) * (MH / 180.0f); }

static void mapMake(void)
{
    memset(map, C_SEA, sizeof(map));
    static float x[160], y[160];
    for (unsigned i = 0; i < sizeof(coast) / sizeof(coast[0]);)
    {
        int c = coast[i++], n = 0;
        for (; coast[i] != 999 && n < 160; i += 2, n++)
        {
            x[n] = column(coast[i]);
            y[n] = row(coast[i + 1]);
        }
        i++;
        for (int r = 0; r < MH; r++)            // What is between the first and the second coast on a line, the third and the fourth ...
        {
            float cut[32], at = (float)r + 0.5f;
            int   cuts = 0;
            for (int k = 0, j = n - 1; k < n; j = k++)
                if ((y[k] <= at) != (y[j] <= at) && cuts < 32)
                {
                    float v = x[k] + (x[j] - x[k]) * (at - y[k]) / (y[j] - y[k]);
                    int   p = cuts++;
                    for (; p > 0 && cut[p - 1] > v; p--)
                        cut[p] = cut[p - 1];
                    cut[p] = v;
                }
            for (int k = 0; k + 1 < cuts; k += 2)
                for (int q = (int)(cut[k] + 0.5f); q < (int)(cut[k + 1] + 0.5f); q++)
                    if (q >= 0 && q < MW)
                        map[r][q] = (uint8_t)c;
        }
    }
    for (unsigned i = 0; i < sizeof(patch) / sizeof(patch[0]); i++)
    {
        const int16_t *p = patch[i];
        float cx = column(p[1]), cy = row(p[2]), rx = p[3] * (MW / 360.0f), ry = p[4] * (MH / 180.0f);
        for (int r = floori(cy - ry - 2); r <= floori(cy + ry + 2); r++)
            for (int q = floori(cx - rx - 3); q <= floori(cx + rx + 3); q++)
            {
                if (r < 0 || r >= MH || q < 0 || q >= MW)
                    continue;
                float u = ((float)q - cx) / rx, v = ((float)r - cy) / ry, e = 0.25f * nsin((float)q * 0.55f + (float)r) * nsin((float)r * 0.7f + cx);
                uint8_t *m = &map[r][q];
                if (u * u + v * v + e < 1 && *m != C_SEA && *m != C_ICE)
                    *m = (uint8_t)p[0];
            }
    }
    for (int r = 0; r < MH; r++)                // The far north white, frayed; ice on the sea round the pole.
        for (int q = 0; q < MW; q++)
        {
            float la = 90 - ((float)r + 0.5f) * 180.0f / MH + 1.6f * nsin((float)q * 0.18f) + 1.2f * nsin((float)q * 0.4712389f + 1);
            if (la > (map[r][q] == C_SEA ? 81 : 71.5f))
                map[r][q] = C_ICE;
        }
    for (int r = 1; r < MH - 1; r++)            // Shallow water along the coasts.
        for (int q = 0; q < MW; q++)
            if (map[r][q] == C_SEA)
                for (int k = -2; k <= 2; k++)
                {
                    int m = map[r][(q + k) & (MW - 1)], o = k == 2 || k == -2 ? m : map[r + (k > 0) - (k < 0)][q];
                    if ((m != C_SEA && m != C_SHORE) || (o != C_SEA && o != C_SHORE))
                        map[r][q] = C_SHORE;
                }
    for (unsigned i = 0; i < sizeof(towns) / sizeof(towns[0]); i++)
    {
        int q = (int)column(towns[i][0] * 2), r = (int)row(towns[i][1]);
        for (int k = 0; k < 4; k++)
            map[r + (k >> 1)][(q + (k & 1)) & (MW - 1)] |= TOWN;
    }
}

static float turnOf(float y, float x)           // The angle of (x, y), 0 to 1 round.
{
    float ax = fabs1(x), ay = fabs1(y), big = ax > ay ? ax : ay, a = big > 0 ? (ax > ay ? ay : ax) / big : 0, s = a * a;
    float r = ((-0.0464965f * s + 0.1593142f) * s - 0.3276228f) * s * a + a;
    if (ay > ax)
        r = PI / 2 - r;
    if (x < 0)
        r = PI - r;
    if (y < 0)
        r = 2 * PI - r;
    return r / (2 * PI);
}

static void ballMake(void)                      // It leans to the right as a globe on a desk does, and a little to us.
{
    float cr = ncos(0.409f), sr = nsin(0.409f), ct = ncos(0.3f), st = nsin(-0.3f);
    for (int j = 0; j < D; j++)
        for (int i = 0; i < D; i++)
        {
            float x = ((float)i + 0.5f - R) / R, y = ((float)j + 0.5f - R) / R, q = 1 - x * x - y * y;
            nx[i] = (int8_t)(x * 100);
            lon[j][i] = 0xFFFF;
            if (q <= 0)
                continue;
            float z = __builtin_sqrtf(q);
            nz[QUARTER(j)][QUARTER(i)] = (int8_t)(z * 100);
            float x1 = x * cr + y * sr, y1 = y * cr - x * sr;       // Its pole upright,
            float y2 = y1 * ct + z * st, z2 = z * ct - y1 * st;     // then level.
            float a = turnOf(y2, __builtin_sqrtf(x1 * x1 + z2 * z2));               // The latitude, the south as below nothing.
            if (a > 0.5f)
                a -= 1;
            lon[j][i] = (uint16_t)((int)(turnOf(x1, z2) * MW) & (MW - 1));
            lat[j][i] = (uint8_t)clampf((a + 0.25f) * 2 * MH, 0, MH - 1);
        }
}

// The ball into back, at's column in its middle, the sun at (sx, sz) of 128.
static void ballDraw(int at, int sx, int sz)
{
    static const uint8_t night[10] = { 0, 0, 0, N_SEA, N_SEA, N_LAND, N_LAND, N_LAND, N_LAND, N_ICE };
    for (int j = 0; j < D; j++)
    {
        uint8_t       *o = &back[(CY - R + j) * W + CX - R];
        const uint8_t *b = bayer[j & 7];
        const int8_t  *z = nz[QUARTER(j)];
        for (int i = 0; i < D; i++)
        {
            if (lon[j][i] == 0xFFFF)
                continue;
            int     to = z[QUARTER(i)];
            uint8_t m = map[lat[j][i]][(lon[j][i] + at) & (MW - 1)];
            if (m == C_SHORE && to < 40)                      // Three colours in 8 dots at the edge are one too many.
                m = C_SEA;
            int     l = nx[i] * sx + to * sz;                       // Of 12800.
            if (l > b[i & 7] * 36 - 1500)                           // The evening is mixed dots.
                o[i] = m & 15;
            else
                o[i] = m & TOWN ? C_TOWN : !more && ((i | j) & 1) ? N_SEA : night[m];   // A TMS9918A has no colour as dark: few dots.
        }
    }
    for (int r = (CY - R) >> 3; r <= (CY + R - 1) >> 3; r++)
        for (int k = (CX - R) >> 3; k <= (CX + R - 1) >> 3; k++)
            cell[r * 32 + k] |= 1;
}

static void moonDraw(float x, float y, float r, float lx, float lz)
{
    static const float hole[5][3] = { { -0.35f, -0.3f, 0.26f }, { 0.25f, -0.45f, 0.17f }, { 0.3f, 0.3f, 0.3f }, { -0.3f, 0.45f, 0.16f }, { -0.05f, 0.02f, 0.13f } };
    for (int j = floori(y - r); j <= floori(y + r); j++)
        for (int i = floori(x - r); i <= floori(x + r); i++)
        {
            float u = ((float)i + 0.5f - x) / r, v = ((float)j + 0.5f - y) / r, q = 1 - u * u - v * v;
            if (q < 0)
                continue;
            int c = C_MOON;
            for (int k = 0; k < 5; k++)
            {
                float du = u - hole[k][0], dv = v - hole[k][1];
                if (du * du + dv * dv < hole[k][2] * hole[k][2])
                    c = C_MOON2;
            }
            if (u * lx + __builtin_sqrtf(q) * lz < 0)
                c = N_SEA;
            dot(i, j, c);
        }
}

NAPP_MAIN
{
    svInit(api);
    static const uint16_t rgb[16] = { 0x000, 0x000, 0x557, 0x03A, 0x27D, 0x3A3, 0x164, 0xDB6, 0x975, 0xFFF, 0x013, 0x132, 0x568, 0xFD5, 0xDDD, 0x99A };
    static const uint8_t  tms[16] = { 1, 1, 14, 4, 5, 2, 12, 11, 10, 15, 1, 12, 14, 11, 14, 14 };
    sceneColours(rgb, tms);
    mapMake();
    ballMake();
    memset(back, C_BG, sizeof(back));
    for (int i = 0; i < 90; i++)
        back[rnds(H) * W + rnds(W)] = (uint8_t)(rnds(4) ? C_DIM : C_ICE);
    int   at = rnds(MW), n = 1, step = STEP;
    float t = rndf(0, 5000), moon = rndf(0, 6.28f);
    ballDraw(at, 100, 80);
    drawAll();
    while (!svWoken())
    {
        t += (float)n;
        if (t > 200000)
            t -= 200000;
        moon += 0.0042f * (float)n;
        if (moon > 2 * PI)
            moon -= 2 * PI;
        // The sun goes a little to and fro, so that it is now most of a day and now more of a night.
        float s = 1.35f * nsin(t * 0.0011f), sx = nsin(s), sz = ncos(s);
        step -= n;
        if (step <= 0)
        {
            step += STEP;
            if (step <= 0)
                step = STEP;
            at = (at - 1) & (MW - 1);           // East comes to us from the left: it turns to the right.
            ballDraw(at, (int)(sx * 128), (int)(sz * 128));
        }
        drawBegin();
        float mx = nsin(moon), mz = ncos(moon), k = 1 + 0.22f * mz;     // The moon, nearer and larger in front.
        float x = CX + 112 * mx, y = CY + 20 * mz - 26 * mx, r = 8.5f * k;
        float dx = x - CX, dy = y - CY;
        if (mz >= 0 || dx * dx + dy * dy > (R + r) * (R + r))
            moonDraw(x, y, r, sx, sz);
        else                                    // Going behind: only what is outside the ball.
        {
            moonDraw(x, y, r, sx, sz);
            for (int j = floori(y - r); j <= floori(y + r); j++)
                for (int i = floori(x - r); i <= floori(x + r); i++)
                {
                    int p = i - (CX - R), q = j - (CY - R);
                    if (p >= 0 && p < D && q >= 0 && q < D && lon[q][p] != 0xFFFF)
                        dot(i, j, back[j * W + i]);
                }
        }
        drawEnd();
        n = drawShow(1, rgb);
    }
    return svEnd("Spinning Globe");
}
