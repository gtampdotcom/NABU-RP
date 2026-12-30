// napp_text80.inl - a screen of 80 columns and to 30 rows, of 256 characters of 6x8 dots in two colours each, for a computer's
// emulator. After NabuPic.inl (its work and its VDP's functions).
//   t8Font[c * 8 + line]: the characters, the left dot bit 7. t8Name, t8Attr [row * 80 + column]: what is to be seen; an attribute is the
//   letter's colour << 4 | the ground's, of t8Rgb. t8Rows: how many rows there are.
//   t8Start(cpu): the VDP's set up (again). t8Show(cpu, column): what has changed goes to it; column: where the cursor is, -1 none.
//   An F18A or PICO9918 has all of it, in its own text of 80 columns. A TMS9918A (Graphics II): 40 columns, those that have the most on
//   them, or the left, middle or right ones, or all 80 in letters of 3 dots: t8View, t8ViewIs() and t8ViewDo() for a menu.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define T8_COLS         80
#define T8_MOST         30
#define T8_NAMES        0x1000                          // In an F18A's VRAM; the patterns at 0800.
#define T8_ATTRS        0x2000
#define T8_SPRITES      0x3F00

static uint8_t  t8Font[2048], t8Name[T8_COLS * T8_MOST], t8Attr[T8_COLS * T8_MOST];
static uint16_t t8Rgb[16];
static uint8_t  t8Rows = 25, t8View;                    // t8View: 0 where the text is, 1 left, 2 middle, 3 right, 4 all, small.
static uint8_t  t8X0;
static uint16_t t8RgbHas[16];
#ifdef PIC_TMS
static uint32_t t8RowHas[24];                           // What each row was, hashed.
static bool     t8Again;
#endif

static const char *t8ViewIs(void)
{
    static const char *const is[] = { "Where the text is", "The left 40", "The middle 40", "The right 40", "All 80, small" };
    return is[t8View];
}
static void t8ViewDo(int d) { t8View = (uint8_t)((t8View + (d < 0 ? 4 : 1)) % 5); napp_cfg_set("view", t8View); }

static bool t8Wide(void)                                // All of it is there: no view to choose.
{
#ifdef PIC_TMS
    return !picTms;
#else
    return true;
#endif
}

static void t8Raw(t_Z80CPU *cpu, uint16_t addr, const uint8_t *data, int n, uint8_t fill)
{
    Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_CTRL, (uint8_t)addr);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (addr >> 8)));
    for (int i = 0; i < n; i++)
    {
        uint8_t v = data != NULL ? data[i] : fill;
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, v);
        phys[(addr + i) & 0x3FFF] = v;
    }
}

static void t8Start(t_Z80CPU *cpu)
{
#ifdef PIC_TMS
    if (picTms)
    {
        g2Start(cpu);
        t8Again = true;
        return;
    }
#endif
    f18Unlock(cpu);
    f18RegNow(cpu, 1, 0x80);                            // Off while it changes.
    f18RegNow(cpu, 0, 0x04);
    f18RegNow(cpu, 2, 0x04);
    f18RegNow(cpu, 3, 0x80);
    f18RegNow(cpu, 4, 0x01);
    f18RegNow(cpu, 7, 0x00);
    f18RegNow(cpu, 49, 0x40);                           // 30 rows.
    f18RegNow(cpu, 50, 0x02);                           // Attributes by position.
    f18Colour(cpu, 0, t8Rgb, 16);
    memcpy(t8RgbHas, t8Rgb, sizeof(t8Rgb));
    t8Raw(cpu, 0x0800, t8Font, 2048, 0);
    t8Raw(cpu, T8_NAMES, NULL, sizeof(t8Name), ' ');
    t8Raw(cpu, T8_ATTRS, NULL, sizeof(t8Attr), 0);
    t8Raw(cpu, T8_SPRITES, NULL, 128, 240);             // Below the screen.
    f18RegNow(cpu, 5, T8_SPRITES >> 7);
    const uint8_t mark[2] = { 'M', 80 };                // For the tests (mame/test.py).
    t8Raw(cpu, 0x3FFE, mark, 2, 0);
    f18RegNow(cpu, 1, 0xD0);
    f18Restore = true;
}

#ifdef PIC_TMS
// The 40 columns that have the most on them, and the cursor if there is one: a page in the middle of 80 is to be seen whole. It
// moves only for a good reason.
static void t8Follow(int cursor)
{
    int in[T8_COLS] = { 0 }, best = -1, most = -1, now = -1;
    for (int i = 0; i < t8Rows * T8_COLS; i++)
        in[i % T8_COLS] += t8Name[i] != ' ' || (t8Attr[i] & 15) != 0;
    if (cursor >= 0)
        in[cursor] += 40;
    for (int x = 0, sum = 0; x < T8_COLS; x++)
    {
        sum += in[x] - (x >= 40 ? in[x - 40] : 0);
        int first = x - 39;
        if (first < 0 || (first & 3) != 0)
            continue;
        if (first == t8X0)
            now = sum;
        if (sum > most)
            most = sum, best = first;
    }
    if (most > now + now / 8 + 4)
    {
        int last = best;                                // As much room at both sides, if it is all in.
        while (last + 4 <= T8_COLS - 40)
        {
            int sum = 0;
            for (int x = last + 4; x < last + 44; x++)
                sum += in[x];
            if (sum < most)
                break;
            last += 4;
        }
        t8X0 = (uint8_t)(best == 0 ? 0 : (best + last) / 2);
    }
}

static void t8Tms(t_Z80CPU *cpu, int cur)
{
    int  top = t8Rows > 24 && cur >= 0 && cur / T8_COLS >= 24 ? 1 : 0, col = cur >= 0 ? cur % T8_COLS : t8X0;
    bool small = t8View == 4;
    if (t8View == 0)
        t8Follow(cur >= 0 ? col : -1);
    else
        t8X0 = t8View == 2 ? 20 : t8View == 3 ? 40 : 0;
    int first = small ? 0 : t8X0, wide = small ? 80 : 40;
    if (memcmp(t8RgbHas, t8Rgb, sizeof(t8Rgb)) != 0)
    {
        memcpy(t8RgbHas, t8Rgb, sizeof(t8Rgb));
        t8Again = true;
    }
    uint8_t tc[16];
    bool    any = false;
    for (int i = 0; i < 16; i++)
        tc[i] = g2Near(t8Rgb[i]);
    for (int r = 0; r < 24; r++)
    {
        uint32_t       h = (uint32_t)(first + wide * 256);
        const uint8_t *n = &t8Name[(top + r) * T8_COLS + first], *a = &t8Attr[(top + r) * T8_COLS + first];
        for (int c = 0; c < wide; c++)
            h = (h ^ n[c] ^ (uint32_t)a[c] << 8 ^ (n[c] >= 0x80 ? (uint32_t)t8Font[n[c] * 8 + 7] << 16 : 0)) * 0x01000193u;
        if (h == t8RowHas[r] && !t8Again)
            continue;
        t8RowHas[r] = h;
        any = true;
        for (int l = 0; l < 8; l++)
        {
            uint8_t line[256];
            memset(line, tc[0], sizeof(line));
            uint8_t *d = &line[8];
            for (int c = 0; c < wide; c++)
            {
                uint8_t bits = t8Font[n[c] * 8 + l], fg = tc[a[c] >> 4], bg = tc[a[c] & 15];
                if (small)                              // Two dots one.
                    for (int b = 0; b < 3; b++, bits = (uint8_t)(bits << 2))
                        *d++ = bits & 0xC0 ? fg : bg;
                else
                    for (int b = 0; b < 6; b++, bits = (uint8_t)(bits << 1))
                        *d++ = bits & 0x80 ? fg : bg;
            }
            g2Put(r * 8 + l, line);
        }
    }
    t8Again = false;
    if (any)
        g2Shown(cpu);
}
#endif

static void t8Show(t_Z80CPU *cpu, int cur)
{
#ifdef PIC_TMS
    if (picTms)
    {
        t8Tms(cpu, cur);
        return;
    }
#endif
    (void)cur;
    if (memcmp(t8RgbHas, t8Rgb, sizeof(t8Rgb)) != 0)
    {
        f18Colour(cpu, 0, t8Rgb, 16);
        memcpy(t8RgbHas, t8Rgb, sizeof(t8Rgb));
    }
    f18Put(cpu, 0x0800, t8Font, sizeof(t8Font));
    f18Put(cpu, T8_NAMES, t8Name, sizeof(t8Name));
    f18Put(cpu, T8_ATTRS, t8Attr, sizeof(t8Attr));
}

// A screenshot: 480 dots across, each line twice.
static void t8Line(int y, uint16_t *rgb)
{
    y >>= 1;
    for (int x = 0; x < T8_COLS * 6; x++)
    {
        int at = (y >> 3) * T8_COLS + x / 6;
        rgb[x] = t8Rgb[(t8Font[t8Name[at] * 8 + (y & 7)] >> (7 - x % 6)) & 1 ? t8Attr[at] >> 4 : t8Attr[at] & 15];
    }
}
