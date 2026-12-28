// NabuXtVidPic.inl - the picture of the PC's cards (NabuXtVid.inl), from their registers. Included by NabuXt.c.
//
// Text is the F18A's own, 40 or 80 columns, 30 rows of its 8 lines, a colour per position; characters that a program put
// into the VGA are made 6 dots wide and 8 lines high. Of more than 30 rows (43, 50, 60) the 30 that the cursor is in are
// shown; SYM then up or down moves them. More than 60 rows (the 160x100 "mode" of the CGA's) are a picture.
//
// Graphics are NabuPic.inl's picture, 256 x 240, a line of it made as the PC's beam is there. What is up to 360 dots wide
// has a dot left out here and there (of 320 the middle one of five); what is wider, and has 16 colours or fewer, has the
// dots it cannot show as a mix of two colours, so that thin lines and small letters are all there. 400 lines are 200,
// 480 are 240, 350 are 233. A row whose memory was not written (vgaStamp) is not made again.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

static const uint16_t pcRgb[16] = { 0x000, 0x00A, 0x0A0, 0x0AA, 0xA00, 0xA0A, 0xA50, 0xAAA,
                                    0x555, 0x55F, 0x5F5, 0x5FF, 0xF55, 0xF5F, 0xFF5, 0xFFF };
enum { PV_NONE, PV_TEXT, PV_GRAPHICS };
static int      pvKind;                                 // What the VDP is set up for.
static int      pvCols;
#define PV_NAMES(c)     ((c) == 80 ? 0x1000 : 0x1800)
#define PV_ATTRS        0x2000
#define PV_SPRITES      0x3F00
#define PV_ROWS         30
static uint8_t  pvName[80 * PV_ROWS], pvAttr[80 * PV_ROWS];

enum { VP_TEXT, VP_CGA4, VP_CGA2, VP_PLANAR, VP_256, VP_TD160, VP_TD320, VP_TD640, VP_HERC, VP_PL320, VP_PL640, VP_TEXTPIC };
#define PV_WIDE         1024                            // Dots of a row, at most.
#define PV_EDGE         255                             // picRgb's: the border, in 16 colours or fewer.
typedef struct                                          // The picture, as its line 0 begins.
{
    uint8_t  kind, per, pan, top, high, cols, ch, plane, bank, sv;      // per: lines of a row; high: of picBuf's.
    uint16_t w, lines, lc, preset;                      // Lines are the card's, lc the last before the split.
    uint32_t start, pitch, mask;
    bool     splitPan, off;
} t_VidPic;
static t_VidPic vp;
static uint8_t  vpPal[16];                              // 16 colours or fewer: a dot's value to picRgb's.
static uint8_t  vpMix[16][16];                          // Two of those colours: their mix's place in picRgb.
static bool     vpSame;                                 // Planes: some of vpPal's are others'.
static uint16_t vpX[257];                               // The first dot of each of the 256.
static uint16_t vpXw;
static uint8_t  vpLine[2][PV_WIDE + 16];
static uint32_t vpSpread[16];                           // Four bits to four bytes, the left first.
static uint8_t  vgaOffN;                                // Pictures since the VGA's screen went off.

static uint8_t *pvFont;                                 // 256 of 8 lines, bits 7-2: the VDP's.
static uint16_t pvRgb[16], pvRgbHas[16];                // Text's colours; those the VDP has.
static int      pvRows, pvTop, pvPitch;                 // Text's rows, the first shown, a row's characters in memory.
static uint32_t pvCurAt;
static bool     pvFontNew;

static uint16_t pvDac(int i)                            // The DAC's colour as 0RGB.
{
    const uint8_t *d = vgaDac[i & vgaPel];
    return (uint16_t)((((d[0] * 15 + 31) / 63) << 8) | (((d[1] * 15 + 31) / 63) << 4) | ((d[2] * 15 + 31) / 63));
}

static int pvAcDac(int i)                               // The attribute controller's colour i: the DAC's number.
{
    uint8_t v = vgaAc[i & 15] & 0x3F;
    if (vgaAc[0x10] & 0x80)
        v = (uint8_t)((v & 0x0F) | ((vgaAc[0x14] & 3) << 4));
    return v | ((vgaAc[0x14] & 0x0C) << 4);
}

static bool pvIsText(void)
{
    if (pcCard == PC_HERC)
        return !(hgMode & 2);
    return pcVga ? !(vgaGc[6] & 1) : !(cgaMode & 2);
}

static void pvRaw(uint16_t addr, const uint8_t *data, int n, uint8_t fill)
{
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_VDP_CTRL, (uint8_t)addr);
    Z80CPU_writePhysicalIO(pcCpu, NABU_IO_VDP_CTRL, (uint8_t)(0x40 | (addr >> 8)));
    for (int i = 0; i < n; i++)
    {
        uint8_t v = data != NULL ? data[i] : fill;
        Z80CPU_writePhysicalIO(pcCpu, NABU_IO_VDP_DATA, v);
        phys[(addr + i) & 0x3FFF] = v;
    }
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
static void pvFontMake(void)                            // The VGA's characters: the ROM's as xtFont, others made smaller.
{
    static const uint16_t at[8] = { 0x0000, 0x4000, 0x8000, 0xC000, 0x2000, 0x6000, 0xA000, 0xE000 };
    int            h = (vgaCrtc[9] & 0x1F) + 1;
    uint32_t       block = at[((vgaSeq[3] & 3) | ((vgaSeq[3] >> 2) & 4)) & 7];
    const uint8_t *rom = h == 8 ? &pcVrom[VROM_F8] : h == 14 ? &pcVrom[VROM_F14] : h == 16 ? &pcVrom[VROM_F16] : NULL;
    for (int c = 0; c < 256; c++)
    {
        const uint8_t *g = &vgaRam[(block + (uint32_t)c * 32) * 4 + 2];
        bool           same = rom != NULL;
        for (int y = 0; y < h && same; y++)
            same = g[y * 4] == rom[c * h + y];
        for (int y = 0; y < 8; y++)
        {
            if (same)
            {
                pvFont[c * 8 + y] = xtFont[c * 8 + y];
                continue;
            }
            int     a = y * h / 8, b = (y + 1) * h / 8;
            uint8_t v = 0;
            for (int i = a; i < b || i == a; i++)
                v |= g[i * 4];
            // 8 dots to 6: the first two one, the last two one.
            pvFont[c * 8 + y] = (uint8_t)(((v & 0xC0) ? 0x80 : 0) | ((v & 0x3C) << 1) | ((v & 0x03) ? 0x04 : 0));
        }
    }
}

static void pvFontCheck(void)
{
    if (!pcVga)
    {
        if (pvFontNew)
            memcpy(pvFont, xtFont, 2048);
        return;
    }
    static uint8_t h, sel;
    bool           again = pvFontNew || h != vgaCrtc[9] || sel != vgaSeq[3];
    for (int i = 0; i < 256 && !again; i++)
        again = (uint8_t)(vgaNow - vgaStamp[i]) <= 1;
    h   = vgaCrtc[9];
    sel = vgaSeq[3];
    if (again)
        pvFontMake();
}

static void pvText(int cols)                            // F18A text, 40 or 80 columns, 30 rows, colours by position.
{
    f18Unlock(pcCpu);
    f18RegNow(pcCpu, 1, 0x80);                          // Off while it changes.
    f18RegNow(pcCpu, 0, cols == 80 ? 0x04 : 0x00);
    f18RegNow(pcCpu, 2, cols == 80 ? 0x04 : 0x06);
    f18RegNow(pcCpu, 3, 0x80);
    f18RegNow(pcCpu, 4, 0x01);
    f18RegNow(pcCpu, 7, 0x00);
    f18RegNow(pcCpu, 49, 0x40);                         // 30 rows.
    f18RegNow(pcCpu, 50, 0x02);                         // Attributes by position.
    f18Colour(pcCpu, 0, pvRgb, 16);
    memcpy(pvRgbHas, pvRgb, sizeof(pvRgb));
    pvRaw(0x0800, pvFont, 2048, 0);
    pvRaw((uint16_t)PV_NAMES(cols), NULL, cols * 30, ' ');
    pvRaw(PV_ATTRS, NULL, cols * 30, 0x70);
    pvRaw(PV_SPRITES, NULL, 128, 240);                  // Those the picture had: below the screen.
    f18RegNow(pcCpu, 5, PV_SPRITES >> 7);
    const uint8_t mark[2] = { 'M', (uint8_t)cols };     // For the tests (mame/test.py).
    pvRaw(0x3FFE, mark, 2, 0);
    f18RegNow(pcCpu, 1, 0xD0);
    memset(pvName, ' ', sizeof(pvName));
    memset(pvAttr, 0x70, sizeof(pvAttr));
    pvKind = PV_TEXT;
    pvCols = cols;
}

static uint32_t pvTextStart(void) { return (uint32_t)((cgaReg[12] << 8) | cgaReg[13]) * 2; }
static uint32_t pvTextCur(void)   { return (uint32_t)((cgaReg[14] << 8) | cgaReg[15]) * 2; }

static int pvTextCols(void)                             // 40 or 80, and pvRows and pvPitch.
{
    int cols;
    if (pcVga)
    {
        int per = ((vgaCrtc[9] & 0x1F) + 1) << (vgaCrtc[9] >> 7);
        cols    = vgaCrtc[1] + 1 > 40 ? 80 : 40;
        pvRows  = (int)vgaScans() / per;
        pvPitch = vgaCrtc[0x13] ? vgaCrtc[0x13] * 2 : cols;
    }
    else
    {
        cols    = pcCard == PC_HERC || (cgaMode & 1) ? 80 : 40;
        pvRows  = cgaReg[6] ? cgaReg[6] : 25;
        pvPitch = cgaReg[1] ? cgaReg[1] : cols;
    }
    if (pvRows < 1)
        pvRows = 1;
    return cols;
}

static uint32_t pvMsWas;                                // The mouse's was there.
static uint32_t pvMsCell;                               // The character that the mouse's pointer is on; ~0: none.

// The character at a, as it is now: its name, its colours (the letter's << 4 | the ground's).
static uint8_t pvCell(uint32_t a, bool blink, bool phase, bool curOn, uint32_t cur, uint8_t *name)
{
    uint8_t at = txMem[a + 1], ch = txMem[a];
    if (a == pvMsCell)                                  // The mouse is on it.
    {
        uint16_t w = (uint16_t)(((ch | (at << 8)) & ms.cellAnd) ^ ms.cellXor);
        ch = (uint8_t)w;
        at = (uint8_t)(w >> 8);
    }
    uint8_t fg = at & 15, bg = (at >> 4) & (blink ? 7 : 15);
    *name = ch;
    if (pcCard == PC_HERC)                              // An MDA's: reverse, hidden, bright.
    {
        bg = (at & 0x77) == 0x70 ? 7 : 0;
        fg = (at & 0x77) == 0x70 || (at & 0x77) == 0 ? 0 : (uint8_t)(7 | (at & 8));
    }
    if (blink && (at & 0x80) && phase)
        fg = bg;
    if (curOn && a == cur)
        return (uint8_t)((bg << 4) | fg);
    return (uint8_t)((fg << 4) | bg);
}

static int      pvMsCol;                                // Its column.
static bool     pvMsMoved;                              // To another one: that part of the screen is shown.

#ifdef PIC_TMS
// A TMS9918A (NabuPic.inl's Graphics II): text as 40 columns of 6 dots, 24 rows, each in its colours. Of 80 columns or
// more rows, the 40x24 that the cursor is in. Letters, digits and signs (20-7E) are the menu's font, the rest the PC's
// without its dots 1 and 6 (the lines of boxes still meet).
static int      pvX0;
static bool     pvTmsNew;
static uint8_t  pvSix[256];

static void pvTmsText(int cols)
{
    for (int b = 0; b < 256; b++)
        pvSix[b] = (uint8_t)(((b & 0x80) >> 2) | ((b & 0x3C) >> 1) | (b & 0x01));
    g2Start(pcCpu);
    memset(pvName, 0, sizeof(pvName));
    memset(pvAttr, 0, sizeof(pvAttr));
    pvX0 = 0;
    pvTmsNew = true;
    pvKind = PV_TEXT;
    pvCols = cols;
}

static void pvTmsFrame(int cols, uint32_t start, uint32_t cur, bool blink, bool phase, bool curOn, bool off)
{
    int ci = (int)(((cur - start) & txMask) / 2), ccol = ci % pvPitch;
    if (cols == 80 && ci < pvPitch * pvRows)
        pvX0 = ccol < pvX0 ? 0 : ccol >= pvX0 + 40 ? 40 : pvX0;
    else if (cols != 80)
        pvX0 = 0;
    if (cols == 80 && pvMsMoved)
        pvX0 = pvMsCol < pvX0 ? 0 : pvMsCol >= pvX0 + 40 ? 40 : pvX0;
    bool same = !pvTmsNew;
    for (int r = 0; r < 24; r++)
    {
        for (int c = 0; c < 40; c++)
        {
            uint8_t  ch = ' ', col = 0;
            if (!off && pvTop + r < pvRows)
                col = pvCell((start + (uint32_t)((pvTop + r) * pvPitch + pvX0 + c) * 2) & txMask, blink, phase, curOn, cur & txMask, &ch);
            int k = r * 40 + c;
            if (pvName[k] != ch || pvAttr[k] != col)
            {
                pvName[k] = ch;
                pvAttr[k] = col;
                same = false;
            }
        }
    }
    if (memcmp(pvRgbHas, pvRgb, sizeof(pvRgb)) != 0)
    {
        memcpy(pvRgbHas, pvRgb, sizeof(pvRgb));
        same = false;
    }
    if (same)
        return;
    pvTmsNew = false;
    uint8_t tc[16];
    for (int i = 0; i < 16; i++)
        tc[i] = g2Near(pvRgb[i]);
    for (int r = 0; r < 24; r++)
    {
        for (int l = 0; l < 8; l++)
        {
            uint8_t line[256];
            memset(line, 1, sizeof(line));
            for (int c = 0; c < 40; c++)
            {
                int     k = r * 40 + c;
                uint8_t ch = pvName[k], fg = tc[pvAttr[k] >> 4], bg = tc[pvAttr[k] & 15];
                uint8_t bits = ch >= 0x20 && ch < 0x7F ? (uint8_t)(napp->font[ch * 8 + l] >> 2) : pvSix[pvFont[ch * 8 + l]];
                uint8_t *d = &line[8 + c * 6];
                for (int b = 0; b < 6; b++)
                    d[b] = (bits & (0x20 >> b)) ? fg : bg;
            }
            g2Put(r * 8 + l, line);
        }
    }
    g2Shown(pcCpu);
}
#endif

static bool pvPanKey(int dir)                           // SYM then up or down: other rows of a tall text screen.
{
    if (pvKind != PV_TEXT || pvRows <= PV_ROWS)
        return false;
    pvTop += dir * 10;
    return true;
}

static void pvTextFrame(void)
{
    int cols = pvTextCols();
    pvFontNew = pvKind != PV_TEXT || pvCols != cols;
    for (int i = 0; i < 16; i++)
        pvRgb[i] = pcVga ? pvDac(pvAcDac(i)) : pcCard == PC_TANDY ? pcRgb[tdReg[0x10 + i] & 15] : pcRgb[i];
    pvFontCheck();
    int shown = PV_ROWS;
#ifdef PIC_TMS
    if (picTms)
    {
        shown = 24;
        if (pvFontNew)
            pvTmsText(cols);
    }
    else
#endif
    if (pvFontNew)
        pvText(cols);
    uint32_t start = pvTextStart(), cur = pvTextCur();
    bool     blink = pcVga ? (vgaAc[0x10] & 8) != 0 : pcCard == PC_HERC ? (hgMode & 0x20) != 0 : (cgaMode & 0x20) != 0;
    bool     phase = (pcFrames >> 4) & 1;
    bool     curOn = (pcVga ? !(cgaReg[10] & 0x20) : (cgaReg[10] & 0x60) != 0x20) && ((pcFrames >> 3) & 1);
    bool     off   = pcVga ? vgaOffN > 1 : pcCard == PC_HERC ? !(hgMode & 8) : !(cgaMode & 8);
    int      crow  = (int)(((cur - start) & txMask) / 2) / pvPitch;
    if (cur != pvCurAt && crow < pvRows)                // It moved: where it is, in sight.
        pvTop = crow < pvTop ? crow : crow >= pvTop + shown ? crow - shown + 1 : pvTop;
    pvCurAt = cur;
    pvMsCell  = ~(uint32_t)0;
    pvMsMoved = false;
    if (msIsShown())                                    // The mouse's pointer: that character, or the cursor there.
    {
        int row = (ms.y >> 8) / 8;
        pvMsCol = (ms.x >> 8) / (cols == 80 ? 8 : 16);
        if (row < pvRows && pvMsCol < pvPitch)
        {
            uint32_t at = (start + (uint32_t)(row * pvPitch + pvMsCol) * 2) & txMask;
            pvMsMoved = at != pvMsWas;
            pvMsWas   = at;
            if (pvMsMoved)
                pvTop = row < pvTop ? row : row >= pvTop + shown ? row - shown + 1 : pvTop;
            if (ms.hard)
            {
                cur   = at;
                curOn = (pcFrames >> 3) & 1;
            }
            else
                pvMsCell = at;
        }
    }
    if (pvTop > pvRows - shown)
        pvTop = pvRows - shown;
    if (pvTop < 0)
        pvTop = 0;
#ifdef PIC_TMS
    if (picTms)
    {
        pvTmsFrame(cols, start, cur, blink, phase, curOn, off);
        return;
    }
#endif
    if (memcmp(pvRgbHas, pvRgb, sizeof(pvRgb)) != 0)
    {
        f18Colour(pcCpu, 0, pvRgb, 16);
        memcpy(pvRgbHas, pvRgb, sizeof(pvRgb));
    }
    f18Put(pcCpu, 0x0800, pvFont, 2048);
    for (int r = 0, i = 0; r < PV_ROWS; r++)
        for (int c = 0; c < cols; c++, i++)
        {
            pvName[i] = ' ';
            pvAttr[i] = 0;
            if (!off && pvTop + r < pvRows && c < pvPitch)
                pvAttr[i] = pvCell((start + (uint32_t)((pvTop + r) * pvPitch + c) * 2) & txMask, blink, phase, curOn, cur & txMask, &pvName[i]);
        }
    f18Put(pcCpu, (uint32_t)PV_NAMES(cols), pvName, (uint32_t)(cols * PV_ROWS));
    f18Put(pcCpu, PV_ATTRS, pvAttr, (uint32_t)(cols * PV_ROWS));
}

// ---------------------------------------------------------------------------
// Graphics
// ---------------------------------------------------------------------------
static void pvGraphics(void)
{
#ifdef NABU_HOST
    pcLog("XTV graphics at frame %u", (unsigned)pcFrames);
#endif
    vidAll = 2;
    pvKind = PV_GRAPHICS;
#ifdef PIC_TMS
    if (picTms)
    {
        picStart(pcCpu);                                // Graphics II, as NabuPic.inl's.
        return;
    }
#endif
    f18Unlock(pcCpu);
    f18RegNow(pcCpu, 1, 0x80);                          // Off while it changes.
    f18RegNow(pcCpu, 49, 0x00);
    f18RegNow(pcCpu, 50, 0x00);
    pvRaw(0, NULL, 0x4000, 0);                          // picStart() takes the VRAM to be clear: text's is not.
    picStart(pcCpu);
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
}

static void pvSetup(t_VidPic *v, bool textPic)          // What the registers say, for the picture that begins.
{
    memset(v, 0, sizeof(*v));
    uint32_t reg = ((uint32_t)cgaReg[12] << 8) | cgaReg[13];
    v->per   = 1;
    v->lines = 200;
    v->lc    = 0xFFFF;
    v->start = reg * 2;
    v->pitch = cgaReg[1] ? cgaReg[1] * 2u : 80;
    v->mask  = txMask;
    v->w     = 320;
    if (pcVga)
    {
        uint8_t m = vgaCrtc[9];
        v->lines    = (uint16_t)vgaScans();
        v->per      = (uint8_t)(((m & 0x1F) + 1u) << (m >> 7));
        v->lc       = (uint16_t)(vgaCrtc[0x18] | ((vgaCrtc[7] & 0x10u) << 4) | ((m & 0x40u) << 3));
        v->splitPan = !(vgaAc[0x10] & 0x20);
        v->off      = vgaOffN > 1;
        v->pan      = vgaAc[0x13] & 7;
        v->preset   = vgaCrtc[8] & 0x1F;
        v->plane    = vgaAc[0x12] & 15;
        v->bank     = 0;
        v->sv       = svMode != 0;
        v->pitch    = vgaCrtc[0x13] * 2u;
        v->w        = (uint16_t)((vgaCrtc[1] + 1u) * 8u);
        v->start    = reg + ((vgaCrtc[8] >> 5) & 3);
        if (vgaGc[5] & 0x40)
        {
            v->kind  = VP_256;
            v->start = (v->start | svStartHi) * 4;
            v->pitch *= 4;
            v->pan >>= 1;
            v->mask  = v->sv ? NXT_VGA_SIZE - 1 : 0x3FFFF;
            if (!v->sv)
                v->w /= 2;
        }
        else if (((vgaGc[6] >> 2) & 3) == 3)            // The CGA's, at B8000h.
        {
            v->kind  = (vgaGc[5] & 0x20) ? VP_CGA4 : VP_CGA2;
            v->start = reg * (v->kind == VP_CGA4 ? 2 : 1);
            v->pitch *= v->kind == VP_CGA4 ? 2 : 1;       // Words there.
            v->mask  = 0x3FFF;
            v->pan   = 0;
            if (v->per > 1)                             // A row of the CRTC's is one of each half.
                v->per >>= 1;
        }
        else
        {
            v->kind = VP_PLANAR;
            v->mask = 0xFFFF;
        }
        if (textPic)
        {
            v->kind  = VP_TEXTPIC;
            v->start = reg * 2;
            v->mask  = txMask;
            v->pan   = 0;
        }
    }
    else if (pcCard == PC_HERC)
    {
        v->off   = !(hgMode & 8);
        v->kind  = VP_HERC;
        v->w     = 720;
        v->lines = 348;
        v->pitch = cgaReg[1] ? cgaReg[1] * 2u : 90;
        v->w     = (uint16_t)(v->pitch * 8);
        v->start = reg * 2 + ((hgMode & 0x80) ? 0x8000 : 0);
        v->mask  = 0xFFFF;
        if (textPic)
        {
            v->kind  = VP_TEXTPIC;
            v->w     = 640;
            v->start = reg * 2;
        }
    }
    else
    {
        v->off = !(cgaMode & 8);
        if (textPic)
        {
            v->kind = VP_TEXTPIC;
            v->w    = (cgaMode & 1) ? 640 : 320;
            v->per  = (uint8_t)((cgaReg[9] & 0x1F) + 1);
        }
        else if (pcCard == PC_TANDY && (tdReg[3] & 0x10))
        {
            v->kind = (cgaMode & 1) ? VP_TD320 : VP_TD160;
            v->w    = (cgaMode & 1) ? 320 : 160;
            v->mask = v->kind == VP_TD320 ? 0x7FFF : txMask;
        }
        else if (pcCard == PC_TANDY && (tdReg[3] & 8))
            v->kind = VP_TD640, v->w = 640, v->mask = 0x7FFF;
        else if (plOn())
        {
            v->kind = (plMode & 0x10) ? VP_PL320 : VP_PL640;
            v->w    = v->kind == VP_PL320 ? 320 : 640;
        }
        else
        {
            v->kind = (cgaMode & 0x10) ? VP_CGA2 : VP_CGA4;
            v->w    = (cgaMode & 0x10) ? 640 : 320;
            v->mask = 0x3FFF;
        }
    }
    if (v->kind == VP_TEXTPIC)
    {
        if (pcVga)
            v->w = (uint16_t)(v->w > 320 ? 640 : 320);
        v->pitch = (uint32_t)pvPitch * 2;
        v->ch    = v->per;
    }
    if (v->w < 8)
        v->w = 8;
    if (v->w > PV_WIDE)
        v->w = PV_WIDE;
    uint32_t h = v->lines <= 240 ? v->lines : v->lines <= 350 ? v->lines * 2u / 3u : v->lines / 2u;
    v->high = (uint8_t)(h > 240 ? 240 : h < 1 ? 1 : h);
    v->top  = (uint8_t)((240 - v->high) / 2);
}

static uint16_t pvMixRgb(uint16_t a, uint16_t b)
{
    return (uint16_t)(((((a >> 8) & 15) + ((b >> 8) & 15) + 1) >> 1) << 8 | ((((a >> 4) & 15) + ((b >> 4) & 15) + 1) >> 1) << 4 | ((a & 15) + (b & 15) + 1) >> 1);
}

static void pvPalette(void)                             // picRgb, and vpPal.
{
    uint16_t want[256];
    int      n = 256;
    if (vp.kind == VP_256)
    {
        for (int i = 0; i < 256; i++)
            want[i] = vp.off ? 0 : pvDac(i);
        picBorder = vgaAc[0x11];
    }
    else
    {
        memset(want, 0, sizeof(want));
        for (int i = 0; i < 16; i++)
            vpPal[i] = (uint8_t)i;
        if (pcVga)
        {
            vpSame = false;
            for (int i = 0; i < 16; i++)
            {
                want[i] = pvDac(pvAcDac(i & (vp.kind == VP_PLANAR ? vp.plane : 15)));
                int j = 0;
                while (want[j] != want[i])              // The same colour, the same number: pvLine() mixes others.
                    j++;
                vpPal[i] = (uint8_t)j;
                vpSame   = vpSame || i != j;
            }
            want[PV_EDGE] = pvDac(vgaAc[0x11]);
        }
        else if (pcCard == PC_HERC)
        {
            memcpy(want, pcRgb, sizeof(pcRgb));
            vpPal[1] = 15;
        }
        else
        {
            const uint8_t *td = &tdReg[0x10];
            bool           t  = pcCard == PC_TANDY;
            memcpy(want, pcRgb, sizeof(pcRgb));
            if (vp.kind == VP_CGA2)
            {
                vpPal[0] = t ? td[0] & 15 : 0;
                vpPal[1] = t ? td[cgaColour & 15] & 15 : cgaColour & 15;
            }
            else if (vp.kind == VP_CGA4 || vp.kind == VP_PL640)
            {
                static const uint8_t p0[3] = { 2, 4, 6 }, p1[3] = { 3, 5, 7 }, bw[3] = { 3, 4, 7 };
                const uint8_t *p = (cgaMode & 4) ? bw : (cgaColour & 0x20) ? p1 : p0;
                vpPal[0] = cgaColour & 15;
                for (int i = 0; i < 3; i++)
                    vpPal[i + 1] = (uint8_t)(p[i] | ((cgaColour & 0x10) ? 8 : 0));
                for (int i = 0; i < 4 && t; i++)
                    vpPal[i] = td[vpPal[i]] & 15;
            }
            else if (t)
                for (int i = 0; i < 16; i++)
                    vpPal[i] = td[i] & 15;
            want[PV_EDGE] = vp.kind == VP_CGA2 ? 0 : t && vp.kind != VP_CGA4 ? pcRgb[tdReg[2] & 15] : pcRgb[cgaColour & 15];
        }
        if (vp.off)
            memset(want, 0, sizeof(want));
        for (int a = 0; a < 16; a++)
            for (int b = 0; b < a; b++)
            {
                uint16_t m = pvMixRgb(want[a], want[b]);
#ifdef PIC_TMS
                if (picTms && m == (m & 15) * 0x111 && m > 0x444 && m < 0xBBB)
                    m = 0xBBB;                          // Its one grey, or the nearest to it is a magenta.
#endif
                want[vpMix[a][b]] = m;
            }
        picBorder = PV_EDGE;
    }
    for (int i = 0; i < n; i++)
        if (picRgb[i] != want[i])
        {
            picRgb[i] = want[i];
            picRgbNew = true;
        }
}

static void pvGraphicsFrame(bool textPic)               // Its line 0: what the picture will be.
{
    t_VidPic v;
    if (pvKind != PV_GRAPHICS)
        pvGraphics();
    if (vpMix[1][1] == 0)                               // The tables, once.
    {
        int at = 16;
        for (int a = 0; a < 16; a++)
        {
            vpMix[a][a] = (uint8_t)a;
            for (int b = 0; b < a; b++)
                vpMix[a][b] = vpMix[b][a] = (uint8_t)at++;
            vpSpread[a] = (uint32_t)((a >> 3) & 1) | (uint32_t)((a >> 2) & 1) << 8 | (uint32_t)((a >> 1) & 1) << 16 | (uint32_t)(a & 1) << 24;
        }
    }
    uint8_t was[16];
    memcpy(was, vpPal, 16);
    pvSetup(&v, textPic);
    if (memcmp(&v, &vp, sizeof(v)) != 0)
    {
        vidAll = vidAll > 1 ? vidAll : 1;
        memcpy(&vp, &v, sizeof(v));
    }
    if (vpXw != vp.w)
    {
        vpXw = vp.w;
        for (int g = 0; g <= 256; g++)
            vpX[g] = (uint16_t)(((uint32_t)g * vp.w + (vp.w <= 360 ? 128 : 0)) >> 8);
    }
    pvPalette();
    if (memcmp(was, vpPal, 16) != 0 && vidAll < 1)
        vidAll = 1;
#ifdef PIC_TMS
    picTmsTop = vp.top;
    picTmsH   = vp.high;
#endif
}

// The memory's row that line s is from (the card's lines, the split past): where it starts, its line in the row's.
static uint32_t pvRowOf(uint32_t s, uint32_t *line, uint32_t *pan)
{
    uint32_t r;
    *pan = vp.pan;
    if (s > vp.lc)
    {
        r     = s - vp.lc - 1;
        *line = r % vp.per;
        if (!vp.splitPan)
            *pan = 0;
        return (r / vp.per) * vp.pitch;
    }
    r     = s + vp.preset;
    *line = r % vp.per;
    return vp.start + (r / vp.per) * vp.pitch;
}

// Line s of the card's (0 to vp.lines - 1), every dot of it, as picRgb's numbers. False: not written since the last.
static bool XT_HOT pvDecode(uint32_t s, uint8_t *o, bool always)
{
    uint32_t       line, pan, a = pvRowOf(s, &line, &pan), w = vp.w, row = s / vp.per;
    const uint8_t *m = txMem;
    switch (vp.kind)
    {
    case VP_256:
        a = (a + pan) & vp.mask;
        if (a + w <= vp.mask + 1)
            memcpy(o, &vgaRam[a], w);
        else
            for (uint32_t x = 0; x < w; x++)
                o[x] = vgaRam[(a + x) & vp.mask];
        return true;
    case VP_PLANAR:
    {
        uint32_t n = (w + pan + 7) / 8, b0 = (a >> 8) & 255, b1 = ((a + n) >> 8) & 255;
        if (!always && (uint8_t)(vgaNow - vgaStamp[b0]) > 1 && (uint8_t)(vgaNow - vgaStamp[b1]) > 1)
            return false;
        uint8_t  t[PV_WIDE + 16] __attribute__((aligned(4)));
        uint32_t *d = (uint32_t *)t;
        if (n > (PV_WIDE + 8) / 8)
            n = (PV_WIDE + 8) / 8;
        for (uint32_t i = 0; i < n; i++)
        {
            const uint8_t *q = &vgaRam[((a + i) & 0xFFFF) << 2];
            uint32_t p0 = q[0], p1 = q[1], p2 = q[2], p3 = q[3];
            *d++ = vpSpread[p0 >> 4] | vpSpread[p1 >> 4] << 1 | vpSpread[p2 >> 4] << 2 | vpSpread[p3 >> 4] << 3;
            *d++ = vpSpread[p0 & 15] | vpSpread[p1 & 15] << 1 | vpSpread[p2 & 15] << 2 | vpSpread[p3 & 15] << 3;
        }
        if (!vpSame)
            memcpy(o, t + pan, w);
        else
            for (uint32_t x = 0; x < w; x++)
                o[x] = vpPal[t[pan + x]];
        return true;
    }
    case VP_CGA4:
        a = (vp.start + (row >> 1) * vp.pitch) & 0x1FFF;
        m += (row & 1) * 0x2000;
        for (uint32_t x = 0; x < w; x += 4)
        {
            uint8_t v = m[(a + (x >> 2)) & 0x1FFF];
            o[x]     = vpPal[v >> 6];
            o[x + 1] = vpPal[(v >> 4) & 3];
            o[x + 2] = vpPal[(v >> 2) & 3];
            o[x + 3] = vpPal[v & 3];
        }
        return true;
    case VP_CGA2:
        a = (vp.start + (row >> 1) * vp.pitch) & 0x1FFF;
        m += (row & 1) * 0x2000;
        for (uint32_t x = 0; x < w; x++)
            o[x] = vpPal[(m[(a + (x >> 3)) & 0x1FFF] >> (7 - (x & 7))) & 1];
        return true;
    case VP_PL320:                                      // Red and green in the first 16K, brightness (bit 0) and blue in the other.
        a = (vp.start + (row >> 1) * vp.pitch) & 0x1FFF;
        m += (row & 1) * 0x2000;
        for (uint32_t x = 0; x < w; x += 4)
        {
            uint32_t b = (a + (x >> 2)) & 0x1FFF, p = m[b], q = m[b + 0x4000];
            for (uint32_t i = 0; i < 4; i++, p <<= 2, q <<= 2)
                o[x + i] = (uint8_t)(((p >> 5) & 6) | ((q >> 7) & 1) | ((q >> 3) & 8));
        }
        return true;
    case VP_PL640:
        a = (vp.start + (row >> 1) * vp.pitch) & 0x1FFF;
        m += (row & 1) * 0x2000;
        for (uint32_t x = 0; x < w; x++)
        {
            uint32_t b = (a + (x >> 3)) & 0x1FFF, k = 7 - (x & 7);
            o[x] = vpPal[((m[b] >> k) & 1) | (((m[b + 0x4000] >> k) & 1) << 1)];
        }
        return true;
    case VP_HERC:
        a = (s >> 2) * vp.pitch + (vp.start & 0x1FFF);
        m = vgaRam + (vp.start & 0x8000) + (s & 3) * 0x2000;
        for (uint32_t x = 0; x < w; x++)
            o[x] = vpPal[(m[(a + (x >> 3)) & 0x1FFF] >> (7 - (x & 7))) & 1];
        return true;
    case VP_TD160:
    case VP_TD320:
    {
        uint32_t sh = vp.kind == VP_TD320 ? 2 : 1, bank = row & ((1u << sh) - 1);
        a = (vp.start + (row >> sh) * vp.pitch) & 0x1FFF;
        m += (bank * 0x2000) & vp.mask;
        for (uint32_t x = 0; x < w; x += 2)
        {
            uint8_t v = m[(a + (x >> 1)) & 0x1FFF];
            o[x]     = vpPal[v >> 4];
            o[x + 1] = vpPal[v & 15];
        }
        return true;
    }
    case VP_TD640:
        a = (vp.start + (row >> 2) * vp.pitch) & 0x1FFE;
        m += (row & 3) * 0x2000;
        for (uint32_t x = 0; x < w; x++)
        {
            uint32_t b = (a + (x >> 3) * 2) & 0x1FFE, k = 7 - (x & 7);
            o[x] = vpPal[((m[b] >> k) & 1) | (((m[b + 1] >> k) & 1) << 1)];
        }
        return true;
    default:                                            // VP_TEXTPIC
    {
        bool blink = pcVga ? (vgaAc[0x10] & 8) != 0 : (cgaMode & 0x20) != 0;
        if (pcVga && (vgaCrtc[9] & 0x80))
            line >>= 1;
        for (uint32_t x = 0; x < w; x += 8)
        {
            uint32_t c = (a + (x >> 3) * 2) & vp.mask;
            uint8_t  at = m[c + 1], fg = at & 15, bg = (at >> 4) & (blink ? 7 : 15), g;
            uint8_t  ch = m[c];
            // The halves and the shades are what it is for: those as a PC's, xtFont's are 6 dots wide.
            g = ch == 0xDE ? 0x0F : ch == 0xDD ? 0xF0 : ch == 0xB0 ? 0x22 << (line & 1) : ch == 0xB1 ? 0x55 << (line & 1) : ch == 0xB2 ? 0xDD >> (line & 1) : xtFont[ch * 8 + (line & 7)];
            for (uint32_t i = 0; i < 8; i++)
                o[x + i] = vpPal[(g >> (7 - i)) & 1 ? fg : bg];
        }
        return true;
    }
    }
}

// ---------------------------------------------------------------------------
// The mouse's pointer, over the picture: its lines are made again when it changes.
// ---------------------------------------------------------------------------
typedef struct { bool on; int16_t x, y; uint16_t pic[32]; } t_PvMouse;     // Of the card's dots: its left, its top.
static t_PvMouse pvMs;
static int       pvMsTop, pvMsEnd;                      // Rows of the card's to make again, in this picture.

static void pvMouseFrame(void)
{
    t_PvMouse m;
    memset(&m, 0, sizeof(m));
    m.on = msIsShown() && vp.kind != VP_TEXTPIC;
    if (m.on)
    {
        m.x = (int16_t)((ms.x >> 8) * vp.w / ms.w - ms.hotX);
        m.y = (int16_t)((ms.y >> 8) * (vp.lines / vp.per) / ms.h - ms.hotY);
        memcpy(m.pic, ms.pic, sizeof(m.pic));
    }
    pvMsTop = pvMsEnd = 0;
    if (memcmp(&m, &pvMs, sizeof(m)) == 0)
        return;
    pvMsTop = !pvMs.on ? m.y : !m.on || pvMs.y < m.y ? pvMs.y : m.y;
    pvMsEnd = (!pvMs.on ? m.y : !m.on || pvMs.y > m.y ? pvMs.y : m.y) + 16;
    pvMs    = m;
}

static void XT_HOT pvMouse(uint32_t s, uint8_t *o)      // On line s of the card's, as pvDecode() made it.
{
    int l = (int)(s / vp.per) - pvMs.y;
    if (!pvMs.on || l < 0 || l > 15)
        return;
    uint16_t a = pvMs.pic[l], x = pvMs.pic[l + 16];
    uint8_t  top = vp.kind == VP_CGA2 || vp.kind == VP_HERC ? 1 : vp.kind == VP_CGA4 || vp.kind == VP_TD640 || vp.kind == VP_PL640 ? 3 : 15;
    for (int i = 0; i < 16; i++, a <<= 1, x <<= 1)
    {
        int  g = pvMs.x + i;
        bool keep = a & 0x8000, turn = x & 0x8000;
        if (g < 0 || g >= vp.w || (keep && !turn))
            continue;
        uint8_t v = 0;
        if (keep)                                       // Which of the card's colours it is.
        {
            v = o[g];
            for (int k = 0; vp.kind != VP_256 && k <= top; k++)
                if (vpPal[k] == o[g])
                {
                    v = (uint8_t)k;
                    break;
                }
        }
        if (turn)
            v ^= top;
        o[g] = vp.kind == VP_256 ? v : vpPal[v];
    }
}

static void XT_HOT pvLine(int y)                        // The picture's line y, 0-239.
{
    uint8_t *d = picBuf[y];
    if (y < vp.top || y >= vp.top + vp.high)
    {
        if (vidAll)
            memset(d, vp.kind == VP_256 ? vgaAc[0x11] : PV_EDGE, 256);
        return;
    }
    uint32_t k = (uint32_t)(y - vp.top), s0 = k * vp.lines / vp.high, s1 = (k + 1) * vp.lines / vp.high - 1;
    bool     all = vidAll != 0 || ((int)(s1 / vp.per) >= pvMsTop && (int)(s0 / vp.per) < pvMsEnd);
    if (vp.w <= 360 || vp.kind == VP_256)
    {
        if (!pvDecode(s0, vpLine[0], all))
            return;
        pvMouse(s0, vpLine[0]);
        for (int g = 0; g < 256; g++)
            d[g] = vpLine[0][vpX[g]];
        return;
    }
    // Wide, 16 colours or fewer: each of the 256 the first dot it stands for, mixed with the first that is another.
    bool           two = vp.kind == VP_HERC ? s1 != s0 : s1 / vp.per != s0 / vp.per || (vp.kind == VP_TEXTPIC && s1 != s0);
    const uint8_t *a = vpLine[0], *b = two ? vpLine[1] : a;
    bool           now = pvDecode(s0, vpLine[0], all);
    if (two)
    {
        bool also = pvDecode(s1, vpLine[1], now || all);
        if (also && !now)
            pvDecode(s0, vpLine[0], true);
        now = now || also;
    }
    if (!now)
        return;
    pvMouse(s0, vpLine[0]);
    if (two)
        pvMouse(s1, vpLine[1]);
    for (int g = 0; g < 256; g++)
    {
        uint32_t x = vpX[g], e = vpX[g + 1];
        uint8_t  c = a[x], v = b[x];
        while (v == c && ++x < e)
            v = a[x] != c ? a[x] : b[x];
        d[g] = vpMix[c][v];
    }
}

static void pcFrame(void)                               // Line 0.
{
    pcFrames++;
    pcFrameAt = pcNow();
    vgaNow    = (uint8_t)pcFrames;
    if (vidAll != 0)
        vidAll--;
#ifdef NABU_HOST
    static long dumpF = -2;                             // XT_MEMDUMPF=<frame>: then the memory and the CGA's, to SEGAREF.
    if (dumpF == -2)
        dumpF = getenv("XT_MEMDUMPF") != NULL ? atol(getenv("XT_MEMDUMPF")) : -1;
    if (dumpF >= 0 && pcFrames == (uint32_t)dumpF && getenv("SEGAREF") != NULL)
    {
        char path[300];
        snprintf(path, sizeof(path), "%s/memf.bin", getenv("SEGAREF"));
        FILE *f = fopen(path, "wb");
        for (uint32_t a = 0; f != NULL && a < 0x100000; a++)
            fputc(pcRead8(a), f);
        if (f != NULL)
            fclose(f);
        pcLog("XTF mode %02X colour %02X regs %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", cgaMode, cgaColour,
              cgaReg[0], cgaReg[1], cgaReg[2], cgaReg[3], cgaReg[4], cgaReg[5], cgaReg[6], cgaReg[7], cgaReg[8], cgaReg[9], cgaReg[10], cgaReg[11], cgaReg[12], cgaReg[13]);
    }
#endif
    pcKeys();
    if (!pcOn)
        return;
    msFrame();
#ifdef XT_SB
    oplFrame();
#endif
    bool off = pcVga && (!(vgaAcI & 0x20) || (vgaSeq[1] & 0x20));       // One picture's is a palette being set.
    vgaOffN  = off ? (vgaOffN < 3 ? vgaOffN + 1 : 3) : 0;
    bool text = pvIsText();
    if (text)
        (void)pvTextCols();
    if (text && pvRows <= 60)
        pvTextFrame();
    else
    {
        pvGraphicsFrame(text);
        pvMouseFrame();
    }
    msShown = false;
}
