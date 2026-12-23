// spiro.c - curves of a wheel that rolls in a ring, drawn line by line, for the NABU picoZ80 as a native program (.nap), a
// screensaver: put it in the menu's screensavers/ folder and choose it in the Settings. Any key or a joystick moved: back to
// the menu.
// Some curves on a sheet, then it is wiped for the next one.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "savers/draw.inl"

#define RING        92.0f
enum { C_BG = 1, C_RING, C_WHEEL, C_PEN, C_INK };
#define INKS        10

NAPP_MAIN
{
    svInit(api);
    static const uint8_t tms[16] = { 1, 1, 4, 5, 15, 7, 11, 9, 3, 13, 15, 10, 8, 2, 5, 1 };
    static const uint8_t teeth[] = { 24, 30, 32, 36, 40, 42, 45, 48, 52, 56, 60, 63, 64, 72, 75, 80 };  // In a ring of 96 or 105.
    uint16_t rgb[16] = { 0x000, 0x000, 0x224, 0x55A, 0xFFF };
    int      base = rnds(1536), n = 2;
    for (int i = 0; i < INKS; i++)
        rgb[C_INK + i] = hue((base + i * 461) % 1536, 250, 70);
    sceneColours(rgb, tms);
    memset(back, C_BG, sizeof(back));
    drawAll();
    int   curve = 0, curves = 0, ring = 96, wheel = 36, wait = 0, wipe = -1, loops = 0, ink = rnds(INKS);
    float t = 0, end = 0, pen = 0.7f, turn = 0, px = 0, py = 0;
    while (!svWoken())
    {
        if (wipe < 0 && wait <= 0 && t >= end)  // The next curve; or the sheet is full.
        {
            if (curve == curves && curves > 0)
            {
                curves = 0;
                wait   = 260;
            }
            else
            {
                if (curves == 0)
                {
                    curves = 2 + rnds(3);
                    curve  = 0;
                }
                if (curve == 0 || rnds(3) == 0)
                {
                    ring  = rnds(2) ? 96 : 105;
                    do
                    {
                        wheel = teeth[rnds(sizeof(teeth))];
                        int a = ring, b = wheel;
                        while (b)
                        {
                            int q = a % b;
                            a = b;
                            b = q;
                        }
                        loops = wheel / a;
                    } while (loops < 3 || loops > 24);
                    pen = rndf(0.45f, 0.95f);
                }
                else
                    pen = pen > 0.55f ? pen - rndf(0.15f, 0.3f) : pen + rndf(0.2f, 0.4f);
                curve++;
                ink  = (ink + 1 + rnds(3)) % INKS;
                turn = rnds(2) ? turn : rndf(0, 6.28f);
                t    = 0;
                end  = 2 * PI * (float)loops;
                px   = -1;
            }
        }
        float r = RING * (float)wheel / (float)ring, k = (RING - r) / r, d = r * pen, cx = 0, cy = 0;
        bool  drawing = wipe < 0 && wait <= 0 && t < end;
        drawBegin();
        if (drawing)
        {
            float left = 6.5f * (float)n;       // So many dots of line.
            while (left > 0 && t < end)
            {
                float fast = (RING - r) * __builtin_sqrtf(1 + pen * pen + 2 * pen * fabs1(ncos((k + 1) * t))) + 1;
                float dt = 2.2f / fast;
                t = t + dt > end ? end : t + dt;
                float x = 128 + (RING - r) * ncos(t + turn) + d * ncos(k * t - turn), y = 96 + (RING - r) * nsin(t + turn) - d * nsin(k * t - turn);
                if (px >= 0)
                {
                    drawTo = back;
                    line(px, py, x, y, 1, C_INK + ink);
                    drawTo = scene;
                    line(px, py, x, y, 1, C_INK + ink);
                }
                px = x;
                py = y;
                left -= 2.2f;
            }
            cx = 128 + (RING - r) * ncos(t + turn);
            cy = 96 + (RING - r) * nsin(t + turn);
            for (int i = 0; i < 96; i++)        // The wheel's teeth, the ring's, and the pen.
            {
                float a = 2 * PI * (float)i / 96;
                if ((i & 1) == 0 && i < 2 * (int)(r * 0.8f))
                {
                    float b = 2 * PI * (float)i / (float)(2 * (int)(r * 0.8f)) - k * t;
                    dot(floori(cx + (r - 1) * ncos(b)), floori(cy + (r - 1) * nsin(b)), C_WHEEL);
                }
                dot(floori(128 + (RING + 2) * ncos(a)), floori(96 + (RING + 2) * nsin(a)), C_RING);
            }
            dot(floori(cx), floori(cy), C_WHEEL);
            disc(px, py, 2, C_PEN);
        }
        else if (wait > 0 && (wait -= n) <= 0)
            wipe = 0;
        if (wipe >= 0)                          // Clean from the middle.
        {
            wipe += n;
            drawTo = back;
            disc(128, 96, (float)wipe * 1.1f, C_BG);
            drawTo = scene;
            disc(128, 96, (float)wipe * 1.1f, C_BG);
            if (wipe > 110)
            {
                wipe = -1;
                t = end = 0;
                napp->log("Spirograph: a new sheet");
            }
        }
        drawEnd();
        n = drawShow(2, rgb);
    }
    return svEnd("Spirograph");
}
