// clock.c - a clock with hands that drifts over the screen, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// The time is the board's, from the network (WiFi): the world's, unless the first line of nabu/screensavers/clock.txt says how
// many hours yours is from it (+10, -5, +9:30; with 24 after it for no AM and PM). Without WiFi there is no time to be had:
// then it is a stopwatch, of how long the screensaver has run.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define R           62
enum { C_BG = 1, C_FACE, C_RIM, C_MARK, C_HAND, C_SECOND, C_TEXT, C_SOFT };

static int  offset;                             // Minutes.
static bool day24, zone;

static void settings(void)
{
    char s[32], *p = s;
    if (!userLine("clock.txt", s, sizeof(s)))
        return;
    int sign = 1, h = 0, m = 0, d = 0;
    while (*p == ' ')
        p++;
    if (*p == '+' || *p == '-')
        sign = *p++ == '-' ? -1 : 1;
    while (*p >= '0' && *p <= '9' && d++ < 2)
        h = h * 10 + *p++ - '0';
    if (*p == ':')
        for (p++, d = 0; *p >= '0' && *p <= '9' && d < 2; d++)
            m = m * 10 + *p++ - '0';
    if (h <= 14 && m < 60)
    {
        offset = sign * (h * 60 + m);
        zone   = true;
    }
    day24 = p[0] == ' ' && p[1] == '2' && p[2] == '4';
}

static void hand(float cx, float cy, float a, float len, float tail, float wide, int c)
{
    float s = nsin(a), k = -ncos(a);
    t_P   p[4] = { { cx - s * tail - k * wide, cy - k * tail + s * wide }, { cx + s * len - k * wide * 0.4f, cy + k * len + s * wide * 0.4f },
                   { cx + s * len + k * wide * 0.4f, cy + k * len - s * wide * 0.4f }, { cx - s * tail + k * wide, cy - k * tail - s * wide } };
    poly(p, 4, c);
    line(p[0].x, p[0].y, p[1].x, p[1].y, 1, c);
}

static void dateOf(uint32_t days, char *s, size_t size)     // Days since 1970: a Thursday.
{
    static const char name[] = "THUFRISATSUNMONTUEWED", month[] = "JANFEBMARAPRMAYJUNJULAUGSEPOCTNOVDEC";
    uint32_t z = days + 719468, era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    snprintf(s, size, "%.3s %u %.3s %u", &name[days % 7 * 3], (unsigned)d, &month[(m - 1) * 3], (unsigned)(yoe + era * 400 + (m <= 2)));
}

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tms[16] = { 1, 1, 1, 5, 15, 15, 9, 7, 14, 1, 1, 1, 1, 1, 1, 1 };
    uint16_t rgb[16] = { 0x000, 0x000, 0x124, 0x59F, 0xCDF, 0xFFF, 0xF64, 0xADF, 0x779 };
    sceneColours(rgb, tms);
    settings();
    memset(back, C_BG, sizeof(back));
    drawAll();
    uint64_t base = 0;
    uint32_t from = napp->millis(), asked = from;
    bool     known = false;
    if (NAPP_HAS(napp, time) && (!napp->time(&base, &known) || !known))
        base = 0, known = false;
    napp->log(known ? "Clock: the network's time" : "Clock: no time, a stopwatch");
    int      n = 2, turn = rnds(1536);
    float    px = rndf(0, 6), py = rndf(0, 6);
    uint32_t last = 0xFFFFFFFF;
    int      lx = -1, ly = -1;
    while (!svWoken())
    {
        px += 0.0011f * (float)n;
        py += 0.0017f * (float)n;
        uint32_t ms = napp->millis();
        if (ms - asked > 600000)                // The board's again: its clock and ours are not the same.
        {
            uint64_t t = 0;
            bool     ok = false;
            asked = ms;
            if (NAPP_HAS(napp, time) && napp->time(&t, &ok) && ok)
            {
                base  = t;
                from  = ms;
                known = true;
            }
        }
        uint64_t t = (known ? (uint64_t)((int64_t)base + offset * 60) : 0) + (ms - from) / 1000;
        int      x = (int)(128 + 56 * nsin(px)), y = (int)(78 + 11 * nsin(py));
        uint32_t s = (uint32_t)(t % 86400);
        if (s != last || x != lx || y != ly)
        {
            char text[32];
            last = s;
            lx   = x;
            ly   = y;
            float cx = (float)x, cy = (float)y;
            drawBegin();
            disc(cx, cy, R + 3, C_RIM);
            disc(cx, cy, R, C_FACE);
            for (int i = 0; i < 60; i++)
            {
                float a = 2 * PI * (float)i / 60, q = nsin(a), k = -ncos(a);
                if (i % 5)
                    dot(floori(cx + q * (R - 4)), floori(cy + k * (R - 4)), C_RIM);
                else
                    line(cx + q * (R - (i % 15 ? 7 : 11)), cy + k * (R - (i % 15 ? 7 : 11)), cx + q * (R - 4), cy + k * (R - 4), 2, C_MARK);
            }
            float h = (float)(s % 43200) / 43200 * 2 * PI, m = (float)(s % 3600) / 3600 * 2 * PI, e = (float)(s % 60) / 60 * 2 * PI;
            hand(cx, cy, h, R * 0.52f, 4, 3.2f, C_HAND);
            hand(cx, cy, m, R * 0.80f, 5, 2.4f, C_HAND);
            line(cx - nsin(e) * 14, cy + ncos(e) * 14, cx + nsin(e) * (R - 8), cy - ncos(e) * (R - 8), 1, C_SECOND);
            disc(cx, cy, 3.5f, C_SECOND);
            int hh = (int)(s / 3600);
            if (!known || day24)
                snprintf(text, sizeof(text), "%02d:%02d:%02d", hh, (int)(s / 60 % 60), (int)(s % 60));
            else
                snprintf(text, sizeof(text), "%d:%02d:%02d %s", hh % 12 ? hh % 12 : 12, (int)(s / 60 % 60), (int)(s % 60), hh < 12 ? "AM" : "PM");
            letters(x - (int)strlen(text) * 6, y + R + 9, text, 2, C_TEXT);
            if (known)
            {
                dateOf((uint32_t)(t / 86400), text, sizeof(text) - 4);
                if (!zone)
                    strcat(text, " UTC");
            }
            else
                snprintf(text, sizeof(text), "SINCE THE SCREENSAVER BEGAN");
            letters(x - (int)strlen(text) * 3, y + R + 28, text, 1, C_SOFT);
            drawEnd();
        }
        n = drawShow(2, rgb);
        if (more)                               // The rim's colour goes round, slowly.
        {
            turn = (turn + (n > 1 ? 1 : 0)) % 1536;
            rgb[C_RIM]  = hue(turn, 230, 60);
            rgb[C_FACE] = hue(turn, 50, 20);
            rgb[C_TEXT] = hue(turn, 250, 120);
            svPalette(0, rgb, 16);
        }
    }
    return svEnd("Clock");
}
