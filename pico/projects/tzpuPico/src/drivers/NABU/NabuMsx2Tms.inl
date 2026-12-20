/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMsx2Tms.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The MSX2's picture on a TMS9918A
//
//                  Included by NabuMsx2.c when the VDP is not an F18A or a PICO9918. The picture that
//                  m2Show() drew (picBuf, picRgb) is shown in Graphics II: each colour as the nearest of
//                  the TMS9918A's 15, two of them in 8 dots of a line (the two that are least off, if
//                  there are more), 192 lines. If the display has 212 and something is below the 192nd,
//                  as many lines at the top are left out.
//
//                  The bytes that differ are sent all the time, one at a TMS9918A's pace: 8 us while it
//                  shows the picture, 4 us outside it. A picture that changes all over takes a few frames.
//
//                  VRAM: 0000-17FF patterns, 1800-1AFF names (0-255 three times), 1B00 no sprites,
//                  2000-37FF colours.
//
//                  RAM: what the F18A's pictures have, which they do not need now: phys, which is the VDP's
//                  VRAM here too, and picShare.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define TM_BYTES            6144
#define TM_COLOURS          0x2000
#define TM_NAMES            0x1800
#define TM_SAT              0x1B00
#define TM_US_SHOWN         8
#define TM_US_BLANK         4
#define TM_HOST_SHOWN       7                                   // The PC build's, a line: about as many.
#define TM_HOST_BLANK       14
#define TM_RUN              32
#define TM_LOOK             512                                 // Bytes compared at a time, at most.
#define TM_HOLD             30                                  // Pictures before fewer lines are left out.

typedef struct
{
    uint8_t  pat[TM_BYTES], col[TM_BYTES];                      // The picture to be.
    uint32_t rowHash[192];
    uint16_t lutRgb[PIC_COLOURS];
    int16_t  rowFrom[192];
    uint8_t  lut[PIC_COLOURS];
} t_TmWork;
_Static_assert(sizeof(t_TmWork) <= sizeof(picShare), "picShare is too small for the TMS9918A's picture");
#define tmWork              ((t_TmWork *)(void *)&picShare)
#define tmPat               tmWork->pat
#define tmCol               tmWork->col
#define tmRowHash           tmWork->rowHash
#define tmLutRgb            tmWork->lutRgb
#define tmRowFrom           tmWork->rowFrom
#define tmLut               tmWork->lut
#define tmVPat              phys                                // What the VDP has.
#define tmVCol              (phys + TM_COLOURS)

static bool      tmOn;
static bool      tmDirty;
static uint16_t  tmAt, tmRun, tmDone;
static uint8_t   tmPhase;                                       // 0, 1: patterns' address, bytes. 2, 3: colours'.
static int       tmTop, tmLess;
static uint8_t   tmBack;
#ifndef NABU_HOST
static uint64_t  tmNextUs;
static int       tmCyc;
#endif

static uint8_t tmNearest(uint16_t rgb)
{
    int best = 0x7FFFFFFF, at = 1;

    for (int i = 1; i < 16; i++)
    {
        int d = picDist(tmsColours[i], rgb);
        if (d < best)
        {
            best = d;
            at   = i;
        }
    }
    return (uint8_t)at;
}

// The 8 dots of a pattern byte and its colour.
static inline bool tmSame(unsigned i)
{
    uint8_t p = tmPat[i], c = tmCol[i], vp = tmVPat[i], vc = tmVCol[i];

    if (p == vp && c == vc)
        return true;
    for (int k = 0; k < 8; k++)
    {
        uint8_t m = (uint8_t)(0x80 >> k);
        if (((p & m) ? c >> 4 : c & 15) != ((vp & m) ? vc >> 4 : vc & 15))
            return false;
    }
    return true;
}

// 8 dots: their colours as a pattern byte and a colour.
static void __func_in_RAM(tmCell)(const PIC_PIX *src, unsigned i)
{
    uint8_t c[8], a = tmLut[src[0]], b = a, pat = 0, col;
    bool    more = false;

    for (int k = 0; k < 8; k++)
    {
        c[k] = tmLut[src[k]];
        if (c[k] != a)
        {
            if (b == a)
                b = c[k];
            else if (c[k] != b)
                more = true;
        }
    }
    if (more)
    {
        // The two that are least off.
        uint8_t seen[8];
        int     n = 0, best = 0x7FFFFFFF;
        for (int k = 0; k < 8; k++)
        {
            int j = 0;
            while (j < n && seen[j] != c[k])
                j++;
            if (j == n)
                seen[n++] = c[k];
        }
        for (int x = 0; x < n; x++)
        {
            for (int y = x + 1; y < n; y++)
            {
                int err = 0;
                for (int k = 0; k < 8 && err < best; k++)
                {
                    int dx = picDist(tmsColours[seen[x]], picRgb[src[k]]), dy = picDist(tmsColours[seen[y]], picRgb[src[k]]);
                    err += dx < dy ? dx : dy;
                }
                if (err < best)
                {
                    best = err;
                    a    = seen[x];
                    b    = seen[y];
                }
            }
        }
        for (int k = 0; k < 8; k++)
            c[k] = picDist(tmsColours[a], picRgb[src[k]]) <= picDist(tmsColours[b], picRgb[src[k]]) ? a : b;
    }
    if (b == a)
    {
        col = (uint8_t)((tmVCol[i] & 0xF0) | a);                // Without dots any colour will do.
        if (tmVPat[i] == 0xFF && (tmVCol[i] >> 4) == a)
        {
            pat = 0xFF;
            col = tmVCol[i];
        }
    }
    else
    {
        // As the VDP has them, if it does.
        uint8_t fg = (tmVCol[i] >> 4) == a && (tmVCol[i] & 15) == b ? a : b;
        for (int k = 0; k < 8; k++)
        {
            if (c[k] == fg)
                pat |= (uint8_t)(0x80 >> k);
        }
        col = (uint8_t)((fg << 4) | (fg == a ? b : a));
    }
    if (tmPat[i] != pat || tmCol[i] != col)
    {
        tmPat[i] = pat;
        tmCol[i] = col;
        tmDirty  = true;
    }
}

// The picture is there: what the VDP is to have.
static void __func_in_RAM(tmPicture)(void)
{
    bool     lut = false;
    uint16_t back;

    picSprFlatten();
    for (int i = 0; i < PIC_COLOURS; i++)
    {
        if (tmLutRgb[i] != picRgb[i])
        {
            tmLutRgb[i] = picRgb[i];
            tmLut[i]    = tmNearest(picRgb[i]);
            lut         = true;
        }
    }

    // Lines below the 192nd that have something: as many at the top are left out.
    int top = vTop < 0 ? 0 : vTop, need = 0;
    back = picRgb[picBorder];
    for (int y = top + vHeight - 1; y >= top + 192 && y < PIC_LINES && need == 0; y--)
    {
        for (int x = 0; x < 256; x++)
        {
            if (picRgb[picBuf[y][x]] != back)
            {
                need = y - (top + 191);
                break;
            }
        }
    }
    if (need >= tmTop)
    {
        tmTop  = need;
        tmLess = 0;
    }
    else if (++tmLess > TM_HOLD)
    {
        tmTop  = need;
        tmLess = 0;
    }

    tmBack = tmLut[picBorder];
    for (int r = 0; r < 192; r++)
    {
        int y = top + tmTop + r;
        if (y >= PIC_LINES)
            y = PIC_LINES - 1;
        const PIC_PIX *src = picBuf[y];
        uint32_t h = 2166136261u, v;
        for (int x = 0; x < 256 * (int)sizeof(PIC_PIX); x += 4)
        {
            memcpy(&v, (const uint8_t *)src + x, 4);
            h = (h ^ v) * 16777619u;
        }
        if (!lut && tmRowHash[r] == h && tmRowFrom[r] == y)
            continue;
        tmRowHash[r] = h;
        tmRowFrom[r] = (int16_t)y;
        unsigned at = (unsigned)(r >> 3) * 256 + (r & 7);
        for (int cx = 0; cx < 32; cx++)
            tmCell(src + cx * 8, at + (unsigned)cx * 8);
    }
}

// The next bytes that differ, or none for now.
static void __func_in_RAM(tmFind)(void)
{
    unsigned i = tmAt;

    for (int n = 0; n < TM_LOOK; n++, i++)
    {
        if (i >= TM_BYTES)
        {
            i = 0;
            // Round once with nothing found.
            bool any = false;
            for (unsigned k = 0; k < TM_BYTES && !any; k++)
                any = !tmSame(k);
            if (!any)
            {
                tmDirty = false;
                tmAt    = 0;
                return;
            }
        }
        if (!tmSame(i))
        {
            unsigned end = i + 1, gap = 0;
            for (unsigned k = end; k < TM_BYTES && k < i + TM_RUN && gap < 3; k++)
            {
                if (!tmSame(k))
                {
                    end = k + 1;
                    gap = 0;
                }
                else
                {
                    gap++;
                }
            }
            tmAt    = (uint16_t)i;
            tmRun   = (uint16_t)(end - i);
            tmDone  = 0;
            tmPhase = 0;
            return;
        }
    }
    tmAt = (uint16_t)(i >= TM_BYTES ? 0 : i);
}

// One access to the VDP, if there is one to make. An address is two, at once.
static void __func_in_RAM(tmSend)(t_Z80CPU *cpu)
{
    if (tmBack != (NabuPC_VDPReg(7) & 15) && (tmRun == 0 || tmPhase == 0 || tmPhase == 2))     // Not between an address and its bytes.
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, tmBack);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x87);
        return;
    }
    if (tmRun == 0)
    {
        if (!tmDirty)
            return;
        tmFind();
        if (tmRun == 0)
            return;
    }
    if (tmPhase == 0 || tmPhase == 2)
    {
        unsigned a = (tmPhase == 2 ? TM_COLOURS : 0) + tmAt;
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_CTRL, (uint8_t)a);
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_CTRL, (uint8_t)((a >> 8) | 0x40));
        tmPhase++;
        return;
    }
    unsigned i = tmAt + tmDone;
    if (tmPhase == 1)
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, tmVPat[i] = tmPat[i]);
    else
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, tmVCol[i] = tmCol[i]);
    if (++tmDone < tmRun)
        return;
    tmDone = 0;
    if (tmPhase == 1)
    {
        tmPhase = 2;
        return;
    }
    tmAt  = (uint16_t)(tmAt + tmRun);
    tmRun = 0;
    if (tmAt >= TM_BYTES)
        tmAt = 0;
}

// Outside the TMS9918A's picture: from line 192 of its 262, which is picY 240.
static inline bool tmBlank(void)
{
    return picY >= 240 || picY < 48;
}

#ifdef NABU_HOST
static void __func_in_RAM(tmLine)(t_Z80CPU *cpu)
{
    if (!tmOn)
        return;
    for (int n = tmBlank() ? TM_HOST_BLANK : TM_HOST_SHOWN; n > 0; n--)
        tmSend(cpu);
}
#else
// When it is time for the next access.
static inline void tmTick(t_Z80CPU *cpu)
{
    uint64_t now = time_us_64();

    if (now < tmNextUs)
        return;
    tmSend(cpu);
    tmNextUs = now + (tmBlank() ? TM_US_BLANK : TM_US_SHOWN);
}

// As picPace(), sending while it waits.
static void __func_in_RAM(tmPace)(t_Z80CPU *cpu)
{
    int      from  = picY - 240;
    uint64_t due   = picBase + (uint32_t)((from < 0 ? from + PIC_TV_LINES : from) * PIC_FRAME_US / PIC_TV_LINES);
    uint64_t limit = time_us_64() + 200;
    uint64_t now;
    while ((now = time_us_64()) < due && now < limit)
        tmTick(cpu);
}
#endif

// Graphics II, the names 0-255 three times, no sprites: on VRAM that is empty.
static void tmScreen(t_Z80CPU *cpu)
{
    static const uint8_t regs[8] = { 0x02, 0x80, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };

    for (int r = 0; r < 8; r++)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, regs[r]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | r));
    }
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)TM_NAMES);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (TM_NAMES >> 8)));
    for (int i = 0; i < 768; i++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, (uint8_t)i);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)TM_SAT);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (TM_SAT >> 8)));
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, 0xD0);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0xC0);   // The display on.
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x81);
}

// The VDP again after the menu had it (its VRAM cleared since): what it is to have is sent whole.
static void __attribute__((noinline)) tmRedraw(t_Z80CPU *cpu)
{
    tmScreen(cpu);
    memset(phys, 0, sizeof(phys));
    tmDirty = true;
    tmAt = tmRun = tmDone = 0;
    tmPhase = 0;
}

// Graphics II with nothing in it; the display was off and VRAM empty (NabuMSX_Start).
static void tmStart(t_Z80CPU *cpu)
{
    tmScreen(cpu);
    memset(tmWork, 0, sizeof(t_TmWork));
    memset(phys, 0, sizeof(phys));
    memset(tmLutRgb, 0xFF, sizeof(tmLutRgb));
    memset(tmRowFrom, 0xFF, sizeof(tmRowFrom));
    memset(picBuf, 0, sizeof(picBuf));
    memset(picLine, 0, sizeof(picLine));
    picSprClear();
    tmDirty = false;
    tmAt = tmRun = tmDone = 0;
    tmPhase = 0;
    tmTop = tmLess = 0;
    tmBack = 1;
#ifndef NABU_HOST
    tmNextUs = 0;
    tmCyc    = 0;
#endif
}
