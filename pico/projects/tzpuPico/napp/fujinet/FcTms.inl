// FcTms.inl - the TMS9918A of an MSX and a ColecoVision, which is the NABU's own: its VRAM is kept here too, so that reading
// it costs nothing, and what is written goes to the VDP at the program's pace. From napp/creativision/NabuCrv.c.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
static uint8_t  tvRam[0x4000], tvReg[8], tvSt, tvBuf;
static uint16_t tvAt, tvReal;                           // tvReal: where the VDP is (0xFFFF: not known).
static bool     tvHalf, tvNmi;                          // tvNmi: its interrupt line, as the NMI has seen it.
static int      tvSince;                                // Lines since its picture's end.
#ifndef NABU_HOST
static bool     tvFast;                                 // An F18A: no need to wait.
static uint64_t tvLast, tvBlankAt;
#endif

static void FC_HOT tvIrq(void)
{
    bool on = (tvSt & 0x80) && (tvReg[1] & 0x20);
    if (fcKind == FC_COLECO)
    {
        if (on && !tvNmi)
            z.nmi = true;
        tvNmi = on;
    }
    else
        z.irq = on;
}

static inline void FC_HOT tvWait(uint32_t gap)
{
#ifndef NABU_HOST
    if (tvFast)
        return;
    uint64_t due = fcLineAt + ((uint32_t)z.t * 286u >> 10), now = time_us_64();
    if (gap > 3 && (!(tvReg[1] & 0x40) || now - tvBlankAt < 4000))      // Blank: it takes them quicker.
        gap = 3;
    if (due < tvLast + gap)
        due = tvLast + gap;
    while ((now = time_us_64()) < due)
        tight_loop_contents();
    tvLast = now;
#else
    (void)gap;
#endif
}

static void FC_HOT tvCtl(uint8_t b)
{
    tvWait(2);
    napp->out(NABU_IO_VDP_CTRL, b);
}

static void FC_HOT tvSet(uint8_t r, uint8_t b)          // The VDP is told, but not to interrupt, nor to show another's picture.
{
    tvCtl(r == 1 ? (uint8_t)(b & ~0x20) : r == 0 ? (uint8_t)(b & 2) : b);
    tvCtl((uint8_t)(0x80 | r));
    tvReal = 0xFFFF;
}

static uint8_t FC_HOT tvRead(bool status)
{
    tvHalf = false;
    if (status)
    {
        uint8_t s = tvSt;
        tvSt &= 0x1F;
        tvIrq();
        return s;
    }
    uint8_t v = tvBuf;
    tvBuf = tvRam[tvAt];
    tvAt  = (tvAt + 1) & 0x3FFF;
    return v;
}

static void FC_HOT tvWrite(bool ctl, uint8_t b)
{
    if (!ctl)
    {
        tvHalf = false;
        tvRam[tvAt] = tvBuf = b;
        if (tvReal != tvAt)
        {
            tvCtl((uint8_t)tvAt);
            tvCtl((uint8_t)((tvAt >> 8) | 0x40));
        }
        tvWait(8);
        napp->out(NABU_IO_VDP_DATA, b);
        tvAt = tvReal = (tvAt + 1) & 0x3FFF;
        return;
    }
    if (!tvHalf)
    {
        tvHalf = true;
        tvAt   = (tvAt & 0x3F00) | b;
        return;
    }
    tvHalf = false;
    uint8_t low = (uint8_t)tvAt;
    tvAt = (uint16_t)(((b & 0x3F) << 8) | low);
    if (b & 0x80)                                       // Eight registers, whatever the number.
    {
        tvReg[b & 7] = low;
        tvSet(b & 7, low);
        tvIrq();
    }
    else if (!(b & 0x40))                               // To read: the VDP reads ahead.
    {
        tvBuf = tvRam[tvAt];
        tvAt  = (tvAt + 1) & 0x3FFF;
    }
}

static bool FC_HOT tvLine(void)                         // Its status, once a line: the sprites; true: the picture's end.
{
    uint8_t s = napp->in(NABU_IO_VDP_CTRL);
    if (!(tvSt & 0x40))
        tvSt = (tvSt & 0xE0) | (s & 0x1F);
    tvSt |= s & 0x60;
    tvSince++;
    bool end = ((s & 0x80) && tvSince > 40) || tvSince > 272;           // (It can get lost, if it is read just as it comes.)
    if (end)
    {
        tvSt |= 0x80;
        tvSince = 0;
#ifndef NABU_HOST
        tvBlankAt = time_us_64();
#endif
    }
    tvIrq();
    return end;
}

static void tvShow(void)                                // The VDP again after something else had it (the menu), or at the start.
{
    (void)napp->in(NABU_IO_VDP_CTRL);
    napp->out(NABU_IO_VDP_CTRL, 0x80);                  // Blank meanwhile.
    napp->out(NABU_IO_VDP_CTRL, 0x81);
    napp->out(NABU_IO_VDP_CTRL, 0x00);
    napp->out(NABU_IO_VDP_CTRL, 0x40);
    for (int i = 0; i < 0x4000; i++)
        napp->out(NABU_IO_VDP_DATA, tvRam[i]);
    for (uint8_t r = 0; r < 8; r++)
        tvSet(r, tvReg[r]);
}

static void tvStart(void)
{
    memset(tvRam, 0, sizeof(tvRam));
    memset(tvReg, 0, sizeof(tvReg));
    tvSt   = tvBuf = 0;
    tvAt   = 0;
    tvHalf = tvNmi = false;
    tvSince = 0;
#ifndef NABU_HOST
    tvFast = napp->vdp != NAPP_VDP_TMS;
#endif
    tvShow();
}
// The TMS9918A's line as its VRAM and registers are now: its four modes, its sprites (four a line). From napp/creativision.
static void __attribute__((optimize("Os"))) tvPicture(int y, uint16_t *rgb)
{
    const uint8_t *r = tvReg, *v = tvRam;
    uint8_t  dot[256], back = r[7] & 15;
    unsigned names = (r[2] & 15) * 0x400u, pats = (r[4] & 7) * 0x800u, cols = r[3] * 0x40u;
    bool     text = (r[1] & 0x10) != 0, multi = (r[1] & 0x08) != 0, two = (r[0] & 0x02) != 0;

    memset(dot, back, sizeof(dot));
    if ((r[1] & 0x40) && text)
    {
        for (int x = 0; x < 240; x++)
        {
            uint8_t b = v[(pats + v[(names + (unsigned)((y >> 3) * 40 + x / 6)) & 0x3FFF] * 8u + (y & 7)) & 0x3FFF];
            dot[8 + x] = (b >> (7 - x % 6)) & 1 ? r[7] >> 4 : 0;
        }
    }
    else if (r[1] & 0x40)
    {
        for (int cx = 0; cx < 32; cx++)
        {
            unsigned n = v[(names + (unsigned)((y >> 3) * 32 + cx)) & 0x3FFF], b, c;
            if (multi)
            {
                c = v[(pats + n * 8 + ((y >> 2) & 7)) & 0x3FFF];
                b = 0xF0;
            }
            else if (two)
            {
                unsigned i = ((unsigned)(y >> 6) * 256 + n) * 8 + (y & 7);
                b = v[((r[4] & 4) * 0x800u + (i & (((r[4] & 3u) << 11) | 0x7FF))) & 0x3FFF];
                c = v[((r[3] & 0x80) * 0x40u + (i & (((r[3] & 0x7Fu) << 6) | 0x3F))) & 0x3FFF];
            }
            else
            {
                b = v[(pats + n * 8 + (y & 7)) & 0x3FFF];
                c = v[(cols + (n >> 3)) & 0x3FFF];
            }
            for (int k = 0; k < 8; k++)
                dot[cx * 8 + k] = (b >> (7 - k)) & 1 ? c >> 4 : c & 15;
        }
    }
    for (int x = 0; x < 256; x++)
        if (dot[x] == 0)                                // See through.
            dot[x] = back;
    if ((r[1] & 0x40) && !text)
    {
        const uint8_t *sat = &v[(r[5] & 0x7F) * 0x80u];
        uint8_t        done[256] = { 0 };
        int            size = r[1] & 2 ? 16 : 8, big = r[1] & 1, shown = 0;
        for (int i = 0; i < 32 && sat[i * 4] != 0xD0; i++)
        {
            const uint8_t *s = &sat[i * 4];
            int at = y - ((s[0] > 0xE0 ? s[0] - 256 : s[0]) + 1);
            if (at < 0 || at >= size << big)
                continue;
            if (++shown > 4)
                break;
            at >>= big;
            unsigned p = (r[6] & 7) * 0x800u + (size == 16 ? s[2] & 0xFC : s[2]) * 8u + (unsigned)at;
            unsigned b = (unsigned)(v[p & 0x3FFF] << 8) | (size == 16 ? v[(p + 16) & 0x3FFF] : 0);
            for (int k = 0; k < size << big; k++)
            {
                int x = s[1] - ((s[3] & 0x80) ? 32 : 0) + k;
                if (x < 0 || x > 255 || done[x] || !((b >> (15 - (k >> big))) & 1) || (s[3] & 15) == 0)
                    continue;
                done[x] = 1;
                dot[x]  = s[3] & 15;
            }
        }
    }
    for (int x = 0; x < 256; x++)
        rgb[x] = tmsColours[dot[x]];
}
