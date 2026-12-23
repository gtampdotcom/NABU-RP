// fireworks.c - fireworks over a town by the water, for the NABU picoZ80 as a native program (.nap), a screensaver: put it in
// the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to the menu.
// Graphics II, the same on every VDP, 30 pictures a second; on an F18A or a PICO9918 each shell has colours of its own.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/saver.inl"
#include "savers/scene.inl"

#define SPARKS      420
#define ROCKETS     6
#define SHORE       164                         // The water starts here.
#define TAIL        4
#define STARS       40
#define FINALE      3000                        // Frames from one to the next.
enum { C_SKY, C_FAR, C_TOWN, C_WINDOW, C_SHELL, C_GOLD = 12, C_EMBER, C_STAR, C_WHITE };   // C_SHELL: 4 of 2, bright and dim.
#define SHELLS      4

typedef struct { float x, y, dx, dy; int16_t life, all; uint8_t bright, dim, kind; int16_t tx[TAIL], ty[TAIL]; } t_Spark;
typedef struct { float x, y, dx, dy; int fuse; } t_Rocket;
static t_Spark  spark[SPARKS];
static t_Rocket rocket[ROCKETS];
static uint8_t  base[BYTES], baseCol[BYTES];
static uint8_t  top[W];                         // Where the town starts, from above.
static uint8_t  starX[STARS], starY[STARS];
static uint16_t rgb[16] = { 0x000, 0x113, 0x224, 0xFC6, 0, 0, 0, 0, 0, 0, 0, 0, 0xFC4, 0x940, 0x99A, 0xFFF };
static uint8_t  tmsShell[SHELLS][2];
static bool     newColours;

enum { K_ROUND, K_RING, K_WILLOW, K_CRACKLE, K_TWO, K_ALL };

static void townMake(void)
{
    for (int far = 1; far >= 0; far--)
        for (int x = -rnds(12); x < W;)
        {
            int w = 12 + rnds(far ? 14 : 22), h = far ? 22 + rnds(26) : 8 + rnds(24), y0 = SHORE - h;
            if (!far && rnds(5) == 0)                               // A gap: what is behind is seen.
            {
                x += w;
                continue;
            }
            for (int y = y0; y < SHORE; y++)
                for (int i = 0; i < w; i++)
                    if (x + i >= 0 && x + i < W)
                        scene[y * W + x + i] = far ? C_FAR : C_TOWN;
            if (far && rnds(3) == 0)                                // A mast.
                for (int y = y0 - 9; y < y0; y++)
                    if (x + w / 2 >= 0 && x + w / 2 < W)
                        scene[y * W + x + w / 2] = C_FAR;
            for (int y = y0 + 3; y < SHORE - 3; y += 4)
                for (int i = 2; i < w - 2; i += 4)
                    if (rnds(far ? 5 : 3) == 0)
                        for (int k = 0; k < 4; k++)
                            if (x + i + (k & 1) >= 0 && x + i + (k & 1) < W)
                                scene[(y + (k >> 1)) * W + x + i + (k & 1)] = C_WINDOW;
            x += w + (far ? 0 : rnds(3));
        }
    for (int x = 0; x < W; x++)
        for (top[x] = 0; top[x] < SHORE && scene[top[x] * W + x] == C_SKY; top[x]++)
            ;
    for (int y = SHORE + 1; y < H; y += 3)                          // The windows' light on the water.
        for (int x = 0; x < W; x++)
            if (scene[(SHORE - 2 - (y - SHORE)) * W + x] == C_WINDOW)
                scene[y * W + x] = C_FAR;
    for (int x = 0; x < W; x++)
        scene[SHORE * W + x] = C_FAR;
    for (int i = 0; i < STARS; i++)
    {
        starX[i] = (uint8_t)rnds(W);
        starY[i] = (uint8_t)rnds(110);
    }
}

// Round the colours, h 0-1535, at v of 256: 0RGB.
static uint16_t hue(int h, int v)
{
    int k = (h >> 8) % 6, f = h & 255, r, g, b;
    switch (k)
    {
        case 0:  r = 255;     g = f;       b = 0;       break;
        case 1:  r = 255 - f; g = 255;     b = 0;       break;
        case 2:  r = 0;       g = 255;     b = f;       break;
        case 3:  r = 0;       g = 255 - f; b = 255;     break;
        case 4:  r = f;       g = 0;       b = 255;     break;
        default: r = 255;     g = 0;       b = 255 - f; break;
    }
    r = 50 + r * 205 / 255;
    g = 50 + g * 205 / 255;
    b = 50 + b * 205 / 255;
    return (uint16_t)((r * v >> 12) << 8 | (g * v >> 12) << 4 | (b * v >> 12));
}

// Two colours for a shell that no spark in the air has; else one that is there already.
static int shellColours(int not)
{
    bool used[SHELLS] = { false };
    for (int i = 0; i < SPARKS; i++)
        if (spark[i].life > 0 && spark[i].bright >= C_SHELL && spark[i].bright < C_GOLD)
            used[(spark[i].bright - C_SHELL) / 2] = true;
    int first = rnds(SHELLS);
    for (int k = 0; k < SHELLS; k++)
    {
        int s = (first + k) % SHELLS;
        if (used[s] || C_SHELL + s * 2 == not)
            continue;
        int h = rnds(1536);
        rgb[C_SHELL + s * 2]     = hue(h, 256);
        rgb[C_SHELL + s * 2 + 1] = hue(h, 120);
        newColours = true;
        static const uint8_t two[][2] = { { 9, 6 }, { 3, 12 }, { 7, 5 }, { 13, 13 }, { 11, 10 }, { 5, 4 }, { 8, 6 }, { 15, 14 } };
        memcpy(tmsShell[s], two[rnds(8)], 2);
        return C_SHELL + s * 2;
    }
    return C_SHELL + first * 2;
}

static int vdpColour(int c)
{
    if (more)
        return c;
    if (c >= C_SHELL && c < C_GOLD)
        return tmsShell[(c - C_SHELL) / 2][c & 1];
    return sceneMap[c];
}

static void sparkNew(float x, float y, float dx, float dy, int life, int colour, int kind)
{
    for (int i = 0; i < SPARKS; i++)
    {
        t_Spark *s = &spark[i];
        if (s->life > 0)
            continue;
        *s = (t_Spark){ x, y, dx, dy, (int16_t)life, (int16_t)life, (uint8_t)colour, (uint8_t)(colour + 1), (uint8_t)kind, { 0 }, { 0 } };
        for (int k = 0; k < TAIL; k++)
        {
            s->tx[k] = (int16_t)x;
            s->ty[k] = (int16_t)y;
        }
        return;
    }
}

static void burst(float x, float y)
{
    int   kind = rnds(K_ALL), colour = kind == K_WILLOW ? C_GOLD : shellColours(-1), other = kind == K_TWO ? shellColours(colour) : colour;
    int   n = kind == K_RING ? 44 : kind == K_WILLOW ? 64 : kind == K_TWO ? 100 : 84;
    float lean = rndf(0, 3), flat = rndf(0.3f, 0.9f), big = rndf(0.85f, 1.25f), sl = nsin(lean), cl = nsin(lean + PI / 2);
    for (int i = 0; i < n; i++)
    {
        float a = 2 * PI * (float)i / (float)n, dx, dy, v = 1.75f * big;
        if (kind == K_RING)
        {
            float ex = nsin(a) * v, ey = nsin(a + PI / 2) * v * flat;
            dx = ex * cl - ey * sl;
            dy = ex * sl + ey * cl;
        }
        else                                    // On a ball: what flies to us or away is nearer its middle.
        {
            float z = rndf(-1, 1), r = __builtin_sqrtf(1 - z * z);
            if (kind == K_TWO && (i & 1))
                v *= 0.5f;
            if (kind == K_WILLOW)
                v *= rndf(0.55f, 0.85f);
            v *= rndf(0.92f, 1.05f);
            a  = rndf(0, 2 * PI);
            dx = nsin(a) * r * v;
            dy = nsin(a + PI / 2) * r * v;
        }
        sparkNew(x, y, dx, dy, kind == K_WILLOW ? 130 + rnds(50) : 80 + rnds(40), kind == K_TWO && (i & 1) ? other : colour, kind);
    }
}

// A dot of the sky, w wide and as high: behind the town, and on the water as well if the light is bright.
static void light(int x, int y, int w, uint8_t c, bool water, int wobble)
{
    for (int k = 0; k < w * w; k++)
    {
        int xx = x + k % w, yy = y + k / w;
        if (xx < 0 || xx >= W || yy < 0 || yy >= top[xx])
            continue;
        int a = AT(xx, yy);
        if (base[a])
            continue;
        pat[a] |= (uint8_t)(0x80 >> (xx & 7));
        col[a]  = (uint8_t)(c << 4 | sceneMap[C_SKY]);
    }
    if (!water)
        return;
    int yy = SHORE + 2 + (SHORE - y) / 6, xx = x + ((yy + wobble) & 3) - 1;
    if (y < 0 || xx < 0 || xx >= W || yy >= H || yy <= SHORE)
        return;
    int a = AT(xx, yy);
    if (base[a] == 0)
    {
        pat[a] |= (uint8_t)(0x80 >> (xx & 7));
        col[a]  = (uint8_t)(c << 4 | sceneMap[C_SKY]);
    }
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tms[16] = { 1, 4, 1, 11, 9, 6, 3, 12, 7, 5, 13, 13, 11, 10, 14, 15 };
    sceneColours(rgb, tms);
    townMake();
    sceneBytes(0, W, 0, H, base, baseCol);
    int      n = 2, next = 20, finale = FINALE;
    uint32_t pictures = 0;
    while (!svWoken())
    {
        pictures++;
        // Rockets: one now and then, sometimes two; and every minute or so a lot of them, then a pause.
        finale -= n;
        next   -= n;
        if (finale < -260)
        {
            finale = FINALE + rnds(1200);
            next   = 190;
        }
        if (next <= 0)
            for (int many = finale > 0 && rnds(5) == 0 ? 2 : 1; many > 0; many--)
            {
                for (int i = 0; i < ROCKETS; i++)
                    if (rocket[i].fuse <= 0)
                    {
                        float up = rndf(68, 122);                   // How high: v * v / 2g.
                        rocket[i] = (t_Rocket){ rndf(35, W - 35), SHORE - 12, rndf(-0.25f, 0.25f), -__builtin_sqrtf(2 * 0.03f * up), 0 };
                        rocket[i].fuse = (int)(-rocket[i].dy / 0.03f * 0.93f);
                        break;
                    }
                next = finale > 0 ? 36 + rnds(50) : 13 + rnds(11);
            }
        memcpy(pat, base, BYTES);
        memcpy(col, baseCol, BYTES);
        for (int i = 0; i < ROCKETS; i++)
        {
            t_Rocket *r = &rocket[i];
            if (r->fuse <= 0)
                continue;
            r->fuse -= n;
            r->x    += r->dx * (float)n;
            r->y    += r->dy * (float)n;
            r->dy   += 0.03f * (float)n;
            if (r->fuse <= 0)
            {
                burst(r->x, r->y);
                continue;
            }
            for (int k = 1; k < 6; k++)
                if (rnds(6) >= k)
                    light((int)(r->x - r->dx * (float)(k * 2)) + (k > 2 ? rnds(3) - 1 : 0), (int)(r->y - r->dy * (float)(k * 2)), 1, (uint8_t)vdpColour(C_EMBER), false, 0);
            light((int)r->x, (int)r->y, 1, (uint8_t)vdpColour(C_GOLD), true, (int)pictures / 4);
        }
        // Where the sparks are now; their tails first, so that a head has its colour.
        for (int i = 0; i < SPARKS; i++)
        {
            t_Spark *s = &spark[i];
            if (s->life <= 0)
                continue;
            s->life = (int16_t)(s->life - n);
            for (int k = TAIL - 1; k > 0; k--)
            {
                s->tx[k] = s->tx[k - 1];
                s->ty[k] = s->ty[k - 1];
            }
            s->tx[0] = (int16_t)s->x;
            s->ty[0] = (int16_t)s->y;
            float drag = s->kind == K_WILLOW ? 0.978f : 0.968f;
            for (int k = 0; k < n; k++)
            {
                s->x  += s->dx;
                s->y  += s->dy;
                s->dx *= drag;
                s->dy  = s->dy * drag + (s->kind == K_WILLOW ? 0.013f : 0.010f);
            }
            if (s->x < 1 || s->x > W - 2 || s->y > SHORE)
                s->life = 0;
            if (s->life > 0 && s->life < s->all * 7 / 8)
                for (int k = 0; k < (s->kind == K_WILLOW || s->life > s->all / 2 ? TAIL : 1); k++)
                    light(s->tx[k], s->ty[k], 1, (uint8_t)vdpColour(s->dim), false, 0);
        }
        for (int i = 0; i < SPARKS; i++)
        {
            const t_Spark *s = &spark[i];
            if (s->life <= 0 || s->y < 0)
                continue;
            int age = s->all - s->life, c = age < 10 ? C_WHITE : s->life > s->all * 2 / 5 ? s->bright : s->dim;
            if (s->life < s->all / 4)
            {
                if (s->kind == K_CRACKLE)
                    c = C_WHITE;
                if (rnds(3) == 0)                                   // It goes out.
                    continue;
            }
            light((int)s->x, (int)s->y, age < s->all / 3 ? 2 : 1, (uint8_t)vdpColour(c), (i & 1) != 0, (int)pictures / 4);
        }
        for (int i = 0; i < STARS; i++)
        {
            int a = AT(starX[i], starY[i]);
            if (pat[a] == 0 && starY[i] < top[starX[i]])
            {
                pat[a] = (uint8_t)(0x80 >> (starX[i] & 7));
                col[a] = (uint8_t)(vdpColour(C_STAR) << 4 | sceneMap[C_SKY]);
            }
        }
        n = svSync(2);
        if (more && (newColours || svFrames == 1))
            svPalette(0, rgb, 16);
        newColours = false;
        svSend();
        if (svFrames == 1)
            svShow();
    }
    return svEnd("Fireworks");
}
