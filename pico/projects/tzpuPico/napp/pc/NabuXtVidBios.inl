// NabuXtVidBios.inl - the video BIOS (INT 10h) of the PC's cards (NabuXtVid.inl): the CGA's, the Tandy's, the Hercules'
// (an MDA's) and the VGA's with VESA's 640x400 to 800x600. Included by NabuXt.c.
//
// The VGA's is a ROM at C0000h too, as programs look for: its signature, "IBM" where they read it, the table of the
// modes' registers (40:A8h leads to it), three fonts: 8 lines as the CGA's (NabuXtFont.h), 14 and 16 made of those.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define VROM_OEM        0x0040                          // VESA's strings and list.
#define VROM_MODES      0x0060
#define VROM_WINFN      0x0080                          // VESA's window function, called far.
#define VROM_STATIC     0x0090                          // INT 10h AH=1Bh's.
#define VROM_SAVE       0x00A0                          // 40:A8h's table.
#define VROM_NONE9      0x00C0                          // No characters of 9 dots of their own.
#define VROM_PARM       0x0100                          // 29 modes of 64 bytes.
#define VROM_F14        0x1000
#define VROM_F16        0x2000
#define VROM_F8         0x3000
#define PC_VROM_SEG     0xC000

typedef struct                                          // As IBM's table has them.
{
    uint8_t cols, rows1, height, len[2], seq[4], misc, crtc[25], ac[20], gc[9];
} t_VgaParm;
_Static_assert(sizeof(t_VgaParm) == 64, "the VGA's parameters");

#define AC_TEXT  { 0,1,2,3,4,5,0x14,7,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F, 0x0C,0,0x0F,8 }
#define AC_TEXTE { 0,1,2,3,4,5,0x14,7,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F, 0x08,0,0x0F,0 }
#define AC_TEXTC { 0,1,2,3,4,5,6,7,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, 0x08,0,0x0F,0 }
#define AC_MONO  { 0,8,8,8,8,8,8,8,0x10,0x18,0x18,0x18,0x18,0x18,0x18,0x18, 0x0E,0,0x0F,8 }
#define AC_CGA4  { 0,0x13,0x15,0x17,2,4,6,7,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, 0x01,0,0x03,0 }
#define AC_CGA2  { 0,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17,0x17, 0x01,0,0x01,0 }
#define AC_16C   { 0,1,2,3,4,5,6,7,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17, 0x01,0,0x0F,0 }
#define AC_16E   { 0,1,2,3,4,5,0x14,7,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F, 0x01,0,0x0F,0 }
#define AC_0F    { 0,8,0,0,0x18,0x18,0,0,0,8,0,0,0,0x18,0,0, 0x0B,0,0x05,0 }
#define AC_11    { 0,0x3F,0,0x3F,0,0x3F,0,0x3F,0,0x3F,0,0x3F,0,0x3F,0,0x3F, 0x01,0,0x0F,0 }
#define AC_13    { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15, 0x41,0,0x0F,0 }
#define GC_TEXT  { 0,0,0,0,0,0x10,0x0E,0,0xFF }
#define GC_MONO  { 0,0,0,0,0,0x10,0x0A,0,0xFF }
#define GC_CGA4  { 0,0,0,0,0,0x30,0x0F,0,0xFF }
#define GC_CGA2  { 0,0,0,0,0,0x00,0x0D,0,0xFF }
#define GC_16    { 0,0,0,0,0,0x00,0x05,0x0F,0xFF }
#define GC_256   { 0,0,0,0,0,0x40,0x05,0x0F,0xFF }
#define CR40(a,b,c,d,e,f,g,h,i)  { 0x2D,0x27,0x28,0x90,0x2B,a,0xBF,0x1F,0,b,c,d,0,0,0,0,e,f,g,0x14,h,i,0xB9,0xA3,0xFF }
#define CR80(a,b,c,d,e,f,g,h,i)  { 0x5F,0x4F,0x50,0x82,0x55,a,0xBF,0x1F,0,b,c,d,0,0,0,0,e,f,g,0x28,h,i,0xB9,0xA3,0xFF }

static const struct { uint8_t at, at2; t_VgaParm p; } vgaParm[] =       // at, at2: its places in the table.
{
    { 0x00, 0x01, { 40,24, 8,{0x00,0x08},{9,3,0,2},0x63,CR40(0xA0,0xC7,6,7,0x9C,0x8E,0x8F,0x1F,0x96),AC_TEXTC,GC_TEXT } },
    { 0x02, 0x03, { 80,24, 8,{0x00,0x10},{1,3,0,2},0x63,CR80(0x81,0xC7,6,7,0x9C,0x8E,0x8F,0x1F,0x96),AC_TEXTC,GC_TEXT } },
    { 0x04, 0x05, { 40,24, 8,{0x00,0x40},{9,3,0,2},0x63,
        { 0x2D,0x27,0x28,0x90,0x2B,0x80,0xBF,0x1F,0,0xC1,0,0,0,0,0,0,0x9C,0x8E,0x8F,0x14,0x00,0x96,0xB9,0xA2,0xFF },AC_CGA4,GC_CGA4 } },
    { 0x06, 0x06, { 80,24, 8,{0x00,0x40},{1,1,0,6},0x63,
        { 0x5F,0x4F,0x50,0x82,0x54,0x80,0xBF,0x1F,0,0xC1,0,0,0,0,0,0,0x9C,0x8E,0x8F,0x28,0x00,0x96,0xB9,0xC2,0xFF },AC_CGA2,GC_CGA2 } },
    { 0x0D, 0x0D, { 40,24, 8,{0x00,0x20},{9,15,0,6},0x63,
        { 0x2D,0x27,0x28,0x90,0x2B,0x80,0xBF,0x1F,0,0xC0,0,0,0,0,0,0,0x9C,0x8E,0x8F,0x14,0x00,0x96,0xB9,0xE3,0xFF },AC_16C,GC_16 } },
    { 0x0E, 0x0E, { 80,24, 8,{0x00,0x40},{1,15,0,6},0x63,
        { 0x5F,0x4F,0x50,0x82,0x54,0x80,0xBF,0x1F,0,0xC0,0,0,0,0,0,0,0x9C,0x8E,0x8F,0x28,0x00,0x96,0xB9,0xE3,0xFF },AC_16C,GC_16 } },
    { 0x11, 0x0F, { 80,24,14,{0x00,0x80},{1,15,0,6},0xA2,
        { 0x5F,0x4F,0x50,0x82,0x54,0x80,0xBF,0x1F,0,0x40,0,0,0,0,0,0,0x83,0x85,0x5D,0x28,0x0F,0x63,0xBA,0xE3,0xFF },AC_0F,GC_16 } },
    { 0x12, 0x10, { 80,24,14,{0x00,0x80},{1,15,0,6},0xA3,
        { 0x5F,0x4F,0x50,0x82,0x54,0x80,0xBF,0x1F,0,0x40,0,0,0,0,0,0,0x83,0x85,0x5D,0x28,0x0F,0x63,0xBA,0xE3,0xFF },AC_16E,GC_16 } },
    { 0x13, 0x14, { 40,24,14,{0x00,0x08},{9,3,0,2},0xA3,CR40(0xA0,0x4D,11,12,0x83,0x85,0x5D,0x1F,0x63),AC_TEXTE,GC_TEXT } },
    { 0x15, 0x16, { 80,24,14,{0x00,0x10},{1,3,0,2},0xA3,CR80(0x81,0x4D,11,12,0x83,0x85,0x5D,0x1F,0x63),AC_TEXTE,GC_TEXT } },
    { 0x17, 0x17, { 40,24,16,{0x00,0x08},{8,3,0,2},0x67,CR40(0xA0,0x4F,13,14,0x9C,0x8E,0x8F,0x1F,0x96),AC_TEXT,GC_TEXT } },
    { 0x18, 0x18, { 80,24,16,{0x00,0x10},{0,3,0,2},0x67,CR80(0x81,0x4F,13,14,0x9C,0x8E,0x8F,0x1F,0x96),AC_TEXT,GC_TEXT } },
    { 0x19, 0x07, { 80,24,16,{0x00,0x10},{0,3,0,2},0x66,CR80(0x81,0x4F,13,14,0x9C,0x8E,0x8F,0x0F,0x96),AC_MONO,GC_MONO } },
    { 0x1A, 0x1A, { 80,29,16,{0x00,0xA0},{1,15,0,6},0xE3,
        { 0x5F,0x4F,0x50,0x82,0x54,0x80,0x0B,0x3E,0,0x40,0,0,0,0,0,0,0xEA,0x8C,0xDF,0x28,0x00,0xE7,0x04,0xC3,0xFF },AC_11,GC_16 } },
    { 0x1B, 0x1B, { 80,29,16,{0x00,0xA0},{1,15,0,6},0xE3,
        { 0x5F,0x4F,0x50,0x82,0x54,0x80,0x0B,0x3E,0,0x40,0,0,0,0,0,0,0xEA,0x8C,0xDF,0x28,0x00,0xE7,0x04,0xE3,0xFF },AC_16E,GC_16 } },
    { 0x1C, 0x1C, { 40,24, 8,{0x00,0x20},{1,15,0,14},0x63,
        { 0x5F,0x4F,0x50,0x82,0x54,0x80,0xBF,0x1F,0,0x41,0,0,0,0,0,0,0x9C,0x8E,0x8F,0x28,0x40,0x96,0xB9,0xA3,0xFF },AC_13,GC_256 } },
};

typedef struct { uint16_t mode, w, h; uint8_t bits, ch; } t_SvMode;
static const t_SvMode svModes[] = { { 0x100, 640, 400, 8, 16 }, { 0x101, 640, 480, 8, 16 }, { 0x102, 800, 600, 4, 16 }, { 0x103, 800, 600, 8, 16 } };
#define SV_MODES ((int)(sizeof(svModes) / sizeof(svModes[0])))

static void poke16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void poke32(uint8_t *p, uint32_t v) { poke16(p, v); poke16(p + 2, v >> 16); }

static uint8_t vidFontLine(const uint8_t *f8, int h, int y) { return f8[h == 8 ? y : y * 8 / h]; }

static void vromBuild(void)
{
    uint8_t *r = pcVrom;
    memset(r, 0, NXT_VROM_SIZE);
    r[0] = 0x55;
    r[1] = 0xAA;
    r[2] = NXT_VROM_SIZE / 512;
    r[3] = 0xCB;                                        // RETF: nothing to start.
    memcpy(&r[0x1E], "IBM COMPATIBLE VGA BIOS", 23);
    memcpy(&r[VROM_OEM], "NABU-RP PC VGA", 15);
    for (int i = 0; i < SV_MODES; i++)
        poke16(&r[VROM_MODES + i * 2], svModes[i].mode);
    poke16(&r[VROM_MODES + SV_MODES * 2], 0xFFFF);
    static const uint8_t win[] = { 0xB8, 0x05, 0x4F, 0xCD, 0x10, 0xCB };
    memcpy(&r[VROM_WINFN], win, sizeof(win));
    // The modes there are (0-7, 0Dh-13h), 200, 350 and 400 lines, 2 fonts of 8, what INT 10h can do.
    static const uint8_t st[16] = { 0xFF, 0xE0, 0x0F, 0, 0, 0, 0, 0x07, 2, 8, 0xFD, 0x08, 0, 0, 0, 0 };
    memcpy(&r[VROM_STATIC], st, sizeof(st));
    poke16(&r[VROM_SAVE], VROM_PARM);
    poke16(&r[VROM_SAVE + 2], PC_VROM_SEG);
    for (unsigned i = 0; i < sizeof(vgaParm) / sizeof(vgaParm[0]); i++)
    {
        memcpy(&r[VROM_PARM + vgaParm[i].at * 64], &vgaParm[i].p, 64);
        memcpy(&r[VROM_PARM + vgaParm[i].at2 * 64], &vgaParm[i].p, 64);
    }
    for (int c = 0; c < 256; c++)
    {
        for (int y = 0; y < 14; y++)
            r[VROM_F14 + c * 14 + y] = vidFontLine(&xtFont[c * 8], 14, y);
        for (int y = 0; y < 16; y++)
            r[VROM_F16 + c * 16 + y] = vidFontLine(&xtFont[c * 8], 16, y);
    }
    memcpy(&r[VROM_F8], xtFont, 2048);
    uint8_t sum = 0;
    for (int i = 0; i < NXT_VROM_SIZE; i++)
        sum = (uint8_t)(sum + r[i]);
    r[NXT_VROM_SIZE - 1] = (uint8_t)(0u - sum);
}

// ---------------------------------------------------------------------------
// What the mode is
// ---------------------------------------------------------------------------
enum { VK_TEXT, VK_CGA4, VK_CGA2, VK_PLANAR, VK_256, VK_TD160, VK_TD320, VK_TD640 };

static int vidKind(void)
{
    uint8_t m = bda8(0x49);
    if (svMode != 0)
        return svMode == 0x102 ? VK_PLANAR : VK_256;
    if (m == 4 || m == 5)
        return VK_CGA4;
    if (m == 6)
        return VK_CGA2;
    if (m == 0x13)
        return VK_256;
    if (m >= 8 && m <= 10)
        return VK_TD160 + m - 8;
    return m >= 0x0D && m <= 0x12 ? VK_PLANAR : VK_TEXT;
}

static bool     vidGraphics(void) { return vidKind() != VK_TEXT; }
static uint16_t vidCols(void)     { return bda16(0x4A); }
static int      vidRows(void)     { return bda8(0x84) + 1; }
static int      vidHigh(void)     { int h = bda16(0x85); return h < 1 || h > 32 ? 8 : h; }

static void vidCursorHw(void)
{
    uint8_t  page = bda8(0x62);
    uint16_t pos  = bda16(0x50 + page * 2);
    uint16_t at   = (uint16_t)(bda16(0x4E) / 2 + (pos >> 8) * vidCols() + (pos & 0xFF));
    if (vidGraphics())
        return;
    cgaReg[14] = (uint8_t)(at >> 8);
    cgaReg[15] = (uint8_t)at;
}

static void vidVector(int n, uint16_t seg, uint16_t off)
{
    poke16(&pcRam[n * 4], off);
    poke16(&pcRam[n * 4 + 2], seg);
}

// A font into the VGA's plane 2, a block of it: 32 bytes a character.
static void vidFontIn(const uint8_t *f, uint32_t from, int h, int block, int first, int n)
{
    static const uint16_t at[8] = { 0x0000, 0x4000, 0x8000, 0xC000, 0x2000, 0x6000, 0xA000, 0xE000 };
    for (int c = 0; c < n && first + c < 256; c++)
        for (int y = 0; y < 32; y++)
        {
            uint32_t a = (uint32_t)(c * h + y);
            uint8_t  v = y >= h ? 0 : f != NULL ? f[a] : pcRead8((from + a) & 0xFFFFF);
            vgaRam[((uint32_t)at[block & 7] + (uint32_t)(first + c) * 32 + (uint32_t)y) * 4 + 2] = v;
        }
    memset(vgaStamp, vgaNow, sizeof(vgaStamp));
}

static void vidFontRom(int h, int block)
{
    vidFontIn(&pcVrom[h == 8 ? VROM_F8 : h == 14 ? VROM_F14 : VROM_F16], 0, h, block, 0, 256);
}

static void vidTextRows(int h, int rows)                // Rows of characters of h lines: as many as go in, or rows.
{
    int lines = (int)vgaScans(), dbl = (vgaCrtc[9] & 0x80) ? 2 : 1;
    int most  = lines / dbl / h;
    if (rows <= 0 || rows > most)
        rows = most;
    int last = rows * h * dbl - 1;
    vgaCrtc[9]    = (uint8_t)((vgaCrtc[9] & 0xE0) | (h - 1));
    vgaCrtc[0x12] = (uint8_t)last;
    vgaCrtc[7]    = (uint8_t)((vgaCrtc[7] & ~0x42) | ((last >> 7) & 2) | ((last >> 3) & 0x40));
    vgaCrtc[10]   = (uint8_t)(h > 8 ? h - 3 : h - 2);
    vgaCrtc[11]   = (uint8_t)(h > 8 ? h - 2 : h - 1);
    bdaSet8(0x84, (uint8_t)(rows - 1));
    bdaSet16(0x85, (uint16_t)h);
    bdaSet16(0x4C, (uint16_t)(rows * vidCols() * 2 + 256));
    msRows();
}

static const t_VgaParm *vgaParmOf(int at)
{
    return (const t_VgaParm *)&pcVrom[VROM_PARM + at * 64];
}

static void vgaRegs(const t_VgaParm *p)                 // Its registers, as a mode has them.
{
    vgaSeq[0] = 3;
    memcpy(&vgaSeq[1], p->seq, 4);
    vgaMisc = p->misc;
    memcpy(vgaCrtc, p->crtc, 25);
    memcpy(vgaAc, p->ac, 20);
    vgaAc[0x14] = 0;
    memcpy(vgaGc, p->gc, 9);
    vgaAcI    = 0x20;
    vgaAcData = false;
    vgaPel    = 0xFF;
    svBank    = 0;
    svStartHi = 0;
}

static void vidClear(void)
{
    if (vidGraphics() && (vidKind() == VK_PLANAR || vidKind() == VK_256))
        memset(vgaRam, 0, NXT_VGA_SIZE);
    else if (vidGraphics())
        memset(txMem, 0, txMask + 1);
    else
        for (uint32_t i = 0; i <= txMask; i += 2)
        {
            txMem[i]     = ' ';
            txMem[i + 1] = 7;
        }
}

static void vidBda(uint8_t mode, int cols, int rows, int h, uint16_t len, uint16_t cursor)
{
    bdaSet8(0x49, mode);
    bdaSet16(0x4A, (uint16_t)cols);
    bdaSet16(0x4C, len);
    bdaSet16(0x4E, 0);
    for (int p = 0; p < 8; p++)
        bdaSet16(0x50 + p * 2, 0);
    bdaSet16(0x60, cursor);
    bdaSet8(0x62, 0);
    bdaSet8(0x84, (uint8_t)(rows - 1));
    bdaSet16(0x85, (uint16_t)h);
}

static void vidSetModeVga(uint8_t mode, bool keep)
{
    uint8_t set = bda8(0x89);                           // Bits 7 and 4: text's lines, 200 (10), 350 (00), 400 (01).
    int     lines = (set & 0x80) ? 200 : (set & 0x10) ? 400 : 350;
    int     at = mode;
    if (mode > 0x13 || (mode > 7 && mode < 0x0D))
        mode = at = 3;
    if (mode <= 3)
        at = lines == 200 ? mode : lines == 350 ? 0x13 + mode : mode < 2 ? 0x17 : 0x18;
    else if (mode == 7)
        at = 0x19;
    else if (mode == 0x0F || mode == 0x10)
        at = mode + 2;
    else if (mode >= 0x11)
        at = mode + 9;
    const t_VgaParm *p = vgaParmOf(at);
    vgaRegs(p);
    vgaCrtc[0x11] |= 0x80;
    if (mode == 0x13)
        vgaDac256();
    else if (mode == 7 || mode == 0x0F)
        vgaDacMono();
    else
        vgaDacCube(0, 64, mode <= 6 ? (mode >= 4 || lines == 200) : mode == 0x0D || mode == 0x0E);
    vidBda(mode, p->cols, p->rows1 + 1, p->height, (uint16_t)(p->len[0] | (p->len[1] << 8)),
           (uint16_t)((p->crtc[10] << 8) | p->crtc[11]));
    bdaSet16(0x63, (vgaMisc & 1) ? 0x3D4 : 0x3B4);
    static const uint8_t modeReg[8] = { 0x2C, 0x28, 0x2D, 0x29, 0x2A, 0x2E, 0x1E, 0x29 };
    bdaSet8(0x65, mode <= 7 ? modeReg[mode] : 0x29);
    bdaSet8(0x66, mode == 6 ? 0x3F : 0x30);
    bdaSet8(0x87, (uint8_t)(0x60 | (keep ? 0x80 : 0))); // 256K, a colour monitor.
    bdaSet8(0x88, 0x09);
    bdaSet8(0x8A, 0x08);
    poke16(&pcRam[0x4A8], VROM_SAVE);
    poke16(&pcRam[0x4AA], PC_VROM_SEG);
    vidVector(0x43, PC_VROM_SEG, p->height == 8 ? VROM_F8 : p->height == 14 ? VROM_F14 : VROM_F16);
    vidMap();
    if (!keep)
        vidClear();
    if (mode <= 3 || mode == 7)
        vidFontRom(p->height, 0);
}

static void vidSetMode(uint8_t mode)
{
    static const uint8_t modeReg[11] = { 0x2C, 0x28, 0x2D, 0x29, 0x2A, 0x2E, 0x1E, 0x29, 0x1A, 0x1B, 0x0B };
    static const uint8_t crtc[4][12] = { { 0x38, 0x28, 0x2D, 0x0A, 0x1F, 6, 0x19, 0x1C, 2, 7, 6, 7 }, { 0x71, 0x50, 0x5A, 0x0A, 0x1F, 6, 0x19, 0x1C, 2, 7, 6, 7 },
                                         { 0x38, 0x28, 0x2D, 0x0A, 0x7F, 6, 0x64, 0x70, 2, 1, 6, 7 }, { 0x61, 0x50, 0x52, 0x0F, 0x19, 6, 0x19, 0x19, 2, 13, 11, 12 } };
    bool keep = mode & 0x80;
    mode  &= 0x7F;
    svMode = 0;
    vidAll = 2;
    if (pcVga)
    {
        vidSetModeVga(mode, keep);
        msNewMode();
        return;
    }
    if (pcCard == PC_HERC)
        mode = 7;
    else if (mode > (pcCard == PC_TANDY ? 10 : 6) || mode == 7)
        mode = 3;                                       // A mode of another card's: the nearest.
    bool text = mode <= 3 || mode == 7, wide = mode == 2 || mode == 3 || mode == 6 || mode == 10;
    int  cols = mode == 7 || wide ? 80 : mode == 8 ? 20 : 40;
    vidBda(mode, cols, 25, 8, mode <= 1 ? 2048 : text ? 4096 : mode >= 9 ? 0x8000 : 16384, mode == 7 ? 0x0B0C : 0x0607);
    bdaSet16(0x63, mode == 7 ? 0x3B4 : 0x3D4);
    bdaSet8(0x65, modeReg[mode]);
    bdaSet8(0x66, mode == 6 ? 0x3F : 0x30);
    cgaMode   = modeReg[mode];
    cgaColour = mode == 6 ? 0x3F : 0x30;
    memset(cgaReg, 0, sizeof(vgaCrtc));
    memcpy(cgaReg, crtc[mode == 7 ? 3 : !text ? 2 : wide ? 1 : 0], 12);
    hgMode = 0x28;
    if (pcCard == PC_TANDY)
    {
        for (int i = 0; i < 16; i++)
            tdReg[0x10 + i] = (uint8_t)i;
        tdReg[1] = 0x0F;
        tdReg[2] = 0;
        tdReg[3] = mode == 10 ? 0x08 : mode >= 8 ? 0x10 : 0;
        if (mode == 10)
        {
            static const uint8_t c4[4] = { 0, 3, 5, 15 };
            for (int i = 0; i < 4; i++)
                tdReg[0x10 + i] = c4[i];
        }
        tdPage = mode >= 9 ? 0xF6 : 0x3F;
        if (mode >= 9)
        {
            cgaReg[1] = 0x50;
            cgaReg[9] = 3;
        }
    }
    vidMap();
    if (!keep)
        vidClear();
    msNewMode();
}

// ---------------------------------------------------------------------------
// Dots and characters
// ---------------------------------------------------------------------------
static uint32_t vidPitch(void)                          // The planes' or VESA's bytes from a row to the next.
{
    return svMode != 0 ? (uint32_t)vgaCrtc[0x13] * (svMode == 0x102 ? 2 : 8) : vidKind() == VK_256 ? 320 : vidCols();
}

// Graphics: where a row's column of characters is, in what is not the VGA's: *n the bytes a character's row has.
static uint8_t *vidRowAt(int y, int col, int *n)
{
    int k = vidKind();
    *n = k == VK_CGA2 ? 1 : k == VK_CGA4 || k == VK_TD640 ? 2 : 4;
    uint32_t a = k == VK_TD320 || k == VK_TD640 ? (uint32_t)((y & 3) * 0x2000 + (y >> 2) * 160) : (uint32_t)((y & 1) * 0x2000 + (y >> 1) * 80);
    return &txMem[(a + (uint32_t)(col * *n)) & txMask];
}

static void vidPlot(int x, int y, uint8_t c, uint8_t page)      // Bit 7: XOR, but in 256 colours.
{
    int kind = vidKind(), n;
    if (x < 0 || y < 0 || x >= vidCols() * 8 || y >= vidRows() * vidHigh() + (svMode == 0x102 || svMode == 0x103 ? 8 : 0))
        return;
    if (kind == VK_256)
    {
        vgaRam[((uint32_t)y * vidPitch() + (uint32_t)x) & (NXT_VGA_SIZE - 1)] = c;
        return;
    }
    if (kind == VK_PLANAR)
    {
        uint32_t a = ((uint32_t)page * bda16(0x4C) + (uint32_t)y * vidPitch() + (uint32_t)(x >> 3)) & 0xFFFF;
        uint8_t *m = &vgaRam[a << 2], bit = (uint8_t)(0x80 >> (x & 7));
        for (int p = 0; p < 4; p++)
        {
            bool on = (c >> p) & 1;
            if (c & 0x80)
                m[p] ^= on ? bit : 0;
            else
                m[p] = (uint8_t)(on ? m[p] | bit : m[p] & ~bit);
        }
        vgaStamp[a >> 8] = vgaNow;
        return;
    }
    uint8_t *d = vidRowAt(y, x >> 3, &n), m;
    int      sh;
    x &= 7;
    if (kind == VK_TD640)                               // A byte of the low bits, one of the high.
    {
        for (int p = 0; p < 2; p++)
        {
            uint8_t bit = (uint8_t)(0x80 >> x), on = (c >> p) & 1 ? bit : 0;
            d[p] = (uint8_t)((c & 0x80) ? d[p] ^ on : (d[p] & ~bit) | on);
        }
        return;
    }
    if (kind == VK_CGA2)
        sh = 7 - x, m = 1;
    else if (kind == VK_CGA4)
        d += x >> 2, sh = (3 - (x & 3)) * 2, m = 3;
    else
        d += x >> 1, sh = (1 - (x & 1)) * 4, m = 15;
    if (c & 0x80)
        *d ^= (uint8_t)((c & m) << sh);
    else
        *d = (uint8_t)((*d & ~(m << sh)) | ((c & m) << sh));
}

static uint8_t vidPoint(int x, int y, uint8_t page)
{
    int kind = vidKind(), n;
    if (x < 0 || y < 0 || x >= vidCols() * 8 || y >= 600)
        return 0;
    if (kind == VK_256)
        return vgaRam[((uint32_t)y * vidPitch() + (uint32_t)x) & (NXT_VGA_SIZE - 1)];
    if (kind == VK_PLANAR)
    {
        const uint8_t *m = &vgaRam[(((uint32_t)page * bda16(0x4C) + (uint32_t)y * vidPitch() + (uint32_t)(x >> 3)) & 0xFFFF) << 2];
        uint8_t        c = 0;
        for (int p = 0; p < 4; p++)
            c |= (uint8_t)(((m[p] >> (7 - (x & 7))) & 1) << p);
        return c;
    }
    const uint8_t *d = vidRowAt(y, x >> 3, &n);
    x &= 7;
    switch (kind)
    {
    case VK_TD640: return (uint8_t)(((d[0] >> (7 - x)) & 1) | (((d[1] >> (7 - x)) & 1) << 1));
    case VK_CGA2:  return (uint8_t)((d[0] >> (7 - x)) & 1);
    case VK_CGA4:  return (uint8_t)((d[x >> 2] >> ((3 - (x & 3)) * 2)) & 3);
    default:       return (uint8_t)((d[x >> 1] >> ((1 - (x & 1)) * 4)) & 15);
    }
}

// A character's lines in graphics: the VGA's by INT 43h, the others' the ROM's and INT 1Fh.
static const uint8_t *vidGlyph(uint8_t ch, int h)
{
    static uint8_t g[32];
    uint32_t       v, a;
    if (pcVga)
    {
        v = 0x43 * 4;
        a = (uint32_t)ch * (uint32_t)h;
    }
    else if (ch < 128)
        return &xtFont[ch * 8];
    else
    {
        v = 0x1F * 4;
        a = (ch - 128) * 8u;
    }
    a += (uint32_t)(pcRam[v] | (pcRam[v + 1] << 8)) + ((uint32_t)(pcRam[v + 2] | (pcRam[v + 3] << 8)) << 4);
    for (int i = 0; i < h; i++)
        g[i] = pcRead8((a + (uint32_t)i) & 0xFFFFF);
    return g;
}

static uint8_t vidBack;                                 // In 256 colours: the ground's, AH=09h's BH.

static void vidCharAt(int col, int row, uint8_t ch, uint8_t attr, bool setAttr, uint8_t page)
{
    if (vidGraphics())
    {
        int            h = vidHigh();
        const uint8_t *g = vidGlyph(ch, h);
        bool           x256 = vidKind() == VK_256;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < 8; x++)
            {
                bool on = (g[y] >> (7 - x)) & 1;
                if (x256)
                    vidPlot(col * 8 + x, row * h + y, on ? attr : vidBack, 0);
                else if (!(attr & 0x80))
                    vidPlot(col * 8 + x, row * h + y, on ? attr : 0, page);
                else if (on)
                    vidPlot(col * 8 + x, row * h + y, attr, page);
            }
        return;
    }
    uint32_t a = (uint32_t)(page * bda16(0x4C) + (row * vidCols() + col) * 2) & txMask;
    txMem[a] = ch;
    if (setAttr)
        txMem[a + 1] = attr;
}

static uint16_t vidRead(int col, int row, uint8_t page) // AH=08h: the character and its attribute.
{
    if (!vidGraphics())
    {
        uint32_t a = (uint32_t)(page * bda16(0x4C) + (row * vidCols() + col) * 2) & txMask;
        return (uint16_t)(txMem[a] | (txMem[a + 1] << 8));
    }
    int     h = vidHigh();
    uint8_t s[32];
    for (int y = 0; y < h; y++)
    {
        s[y] = 0;
        for (int x = 0; x < 8; x++)
            s[y] = (uint8_t)((s[y] << 1) | (vidPoint(col * 8 + x, row * h + y, page) != 0));
    }
    for (int c = 0; c < 256; c++)
        if (memcmp(vidGlyph((uint8_t)c, h), s, (size_t)h) == 0)
            return (uint16_t)c;
    return 0;
}

static void vidScrollGraphics(int lines, bool up, uint8_t attr, int top, int left, int bottom, int right)
{
    int      kind = vidKind(), h = vidHigh(), n = 0, w = right - left + 1;
    uint32_t page = (uint32_t)bda8(0x62) * bda16(0x4C), pitch = vidPitch(), fill = 0;
    int      from = top * h, to = (bottom + 1) * h, by = lines * h;
    uint8_t  one  = kind == VK_CGA2 ? ((attr & 1) ? 0xFF : 0) : kind == VK_CGA4 ? (uint8_t)((attr & 3) * 0x55) : (uint8_t)((attr & 15) * 0x11);
    for (int p = 0; p < 4; p++)
        fill |= (attr >> p) & 1 ? 0xFFu << (p * 8) : 0;
    for (int i = 0; i < to - from; i++)
    {
        int      y = up ? from + i : to - 1 - i, sy = up ? y + by : y - by;
        bool     gone = up ? sy >= to : sy < from;
        uint8_t *d, *s;
        if (kind == VK_PLANAR || kind == VK_256)
        {
            uint32_t m = kind == VK_256 ? 1 : 4, c = kind == VK_256 ? 8 : 1, lim = kind == VK_256 ? NXT_VGA_SIZE - 1 : 0x3FFFF;
            uint32_t off = kind == VK_256 ? 0 : page;
            d = &vgaRam[((off + (uint32_t)y * pitch + (uint32_t)left * c) * m) & lim];
            s = &vgaRam[((off + (uint32_t)(gone ? y : sy) * pitch + (uint32_t)left * c) * m) & lim];
            n = (int)(c * m);
            if (gone && kind == VK_PLANAR)
            {
                for (int x = 0; x < w; x++)
                    memcpy(d + x * 4, &fill, 4);
                continue;
            }
            if (gone)
                one = attr;
        }
        else
        {
            d = vidRowAt(y, left, &n);
            s = vidRowAt(gone ? y : sy, left, &n);
            if (gone && kind == VK_TD640)
            {
                for (int x = 0; x < w * 2; x++)
                    d[x] = (attr >> (x & 1)) & 1 ? 0xFF : 0;
                continue;
            }
        }
        if (gone)
            memset(d, one, (size_t)(w * n));
        else
            memmove(d, s, (size_t)(w * n));
    }
    vidAll = 2;
}

static void vidScroll(int lines, bool up, uint8_t attr, int top, int left, int bottom, int right)
{
    int cols = vidCols();
    if (right >= cols)
        right = cols - 1;
    if (bottom >= vidRows())
        bottom = vidRows() - 1;
    if (top > bottom || left > right)
        return;
    int h = bottom - top + 1;
    if (lines == 0 || lines > h)
        lines = h;
    if (vidGraphics())
    {
        vidScrollGraphics(lines, up, attr, top, left, bottom, right);
        return;
    }
    uint32_t base = bda16(0x4E);
    for (int r = 0; r < h; r++)
    {
        int dst = up ? top + r : bottom - r;
        int src = up ? dst + lines : dst - lines;
        for (int c = left; c <= right; c++)
        {
            uint32_t d = (base + (uint32_t)(dst * cols + c) * 2) & txMask;
            if (up ? src > bottom : src < top)
            {
                txMem[d]     = ' ';
                txMem[d + 1] = attr;
            }
            else
            {
                uint32_t s = (base + (uint32_t)(src * cols + c) * 2) & txMask;
                txMem[d]     = txMem[s];
                txMem[d + 1] = txMem[s + 1];
            }
        }
    }
}

// The cursor at (col, row), on to the next row past the last column, the screen scrolled past the last row.
static void vidAdvance(uint8_t page, int col, int row)
{
    int cols = vidCols(), last = vidRows() - 1;
    if (col >= cols)
    {
        col = 0;
        row++;
    }
    if (row > last)
    {
        uint8_t attr = 0;
        if (!vidGraphics())
            attr = txMem[(bda16(0x4E) + (uint32_t)(last * cols) * 2 + 1) & txMask];
        vidScroll(1, true, attr, 0, 0, last, cols - 1);
        row = last;
    }
    bdaSet16(0x50 + page * 2, (uint16_t)((row << 8) | col));
    if (page == bda8(0x62))
        vidCursorHw();
}

static void vidTeletype(uint8_t ch, uint8_t colour)
{
    uint8_t  page = bda8(0x62);
    uint16_t pos  = bda16(0x50 + page * 2);
    int      col = pos & 0xFF, row = pos >> 8;
    switch (ch)
    {
    case 7: return;
    case 8: if (col > 0) col--; break;
    case 10: row++; break;
    case 13: col = 0; break;
    default:
        vidCharAt(col, row, ch, colour, vidGraphics(), page);
        col++;
        break;
    }
    vidAdvance(page, col, row);
}

// ---------------------------------------------------------------------------
// VESA (AH=4Fh): 640x400, 640x480 and 800x600 in 256 colours, 800x600 in 16
// ---------------------------------------------------------------------------
static const t_SvMode *svFind(uint16_t mode)
{
    for (int i = 0; i < SV_MODES; i++)
        if (svModes[i].mode == mode)
            return &svModes[i];
    return NULL;
}

static bool svSet(uint16_t mode)
{
    const t_SvMode *s = svFind(mode & 0x1FF);
    if (s == NULL)
        return false;
    vidSetModeVga(s->bits == 4 ? 0x12 : 0x13, true);
    svMode = s->mode;
    vidAll = 2;
    vgaCrtc[0x01] = (uint8_t)(s->w / 8 - 1);
    vgaCrtc[0x12] = (uint8_t)(s->h - 1);
    vgaCrtc[0x07] = (uint8_t)(0x10 | (((s->h - 1) >> 7) & 2) | (((s->h - 1) >> 3) & 0x40));
    vgaCrtc[0x09] = 0x40;
    vgaCrtc[0x13] = (uint8_t)(s->w / (s->bits == 4 ? 16 : 8));
    vidBda(s->bits == 4 ? 0x6A : (uint8_t)(s->mode & 0x7F), s->w / 8, s->h / s->ch, s->ch, 0, 0);
    vidVector(0x43, PC_VROM_SEG, VROM_F16);
    vidMap();
    if (!(mode & 0x8000))
        memset(vgaRam, 0, NXT_VGA_SIZE);
    msNewMode();
    return true;
}

static void svWrite(uint32_t a, const uint8_t *p, int n)
{
    for (int i = 0; i < n; i++)
        pcWrite8((a + (uint32_t)i) & 0xFFFFF, p[i]);
}

static void int10vesa(void)
{
    uint32_t es = ((uint32_t)cS[S_ES] << 4) + DI;
    uint8_t  b[256], fn = AL, bl = (uint8_t)BX, bh = (uint8_t)(BX >> 8);
    bool     ok = true;
    memset(b, 0, sizeof(b));
    switch (fn)
    {
    case 0x00:
        memcpy(b, "VESA", 4);
        poke16(b + 4, 0x0102);
        poke32(b + 6, ((uint32_t)PC_VROM_SEG << 16) | VROM_OEM);
        poke32(b + 14, ((uint32_t)PC_VROM_SEG << 16) | VROM_MODES);
        poke16(b + 18, NXT_VGA_SIZE / 65536);
        svWrite(es, b, 256);
        break;
    case 0x01:
    {
        const t_SvMode *s = svFind(CX & 0x1FF);
        ok = s != NULL;
        if (!ok)
            break;
        poke16(b, 0x001F);                              // There, its size below, INT 10h's text, colour, graphics.
        b[2] = 7;                                       // Window A: moved, read, written.
        poke16(b + 4, 64);
        poke16(b + 6, 64);
        poke16(b + 8, 0xA000);
        poke32(b + 12, ((uint32_t)PC_VROM_SEG << 16) | VROM_WINFN);
        poke16(b + 16, s->bits == 4 ? s->w / 8 : s->w);
        poke16(b + 18, s->w);
        poke16(b + 20, s->h);
        b[22] = 8;
        b[23] = s->ch;
        b[24] = s->bits == 4 ? 4 : 1;                   // Planes,
        b[25] = s->bits;
        b[26] = 1;
        b[27] = s->bits == 4 ? 3 : 4;                   // and of what kind: the EGA's, or bytes.
        b[30] = 1;
        svWrite(es, b, 256);
        break;
    }
    case 0x02:
        if ((BX & 0x7FFF) < 0x100)
        {
            if (bl == 0x6A)
                ok = svSet(0x102);
            else
                vidSetMode((uint8_t)(bl | ((BX & 0x8000) ? 0x80 : 0)));
        }
        else
            ok = svSet(BX);
        break;
    case 0x03: BX = svMode != 0 ? svMode : bda8(0x49); break;
    case 0x05:
        ok = bl == 0 && svMode != 0;
        if (ok && bh == 1)
            DX = svBank;
        else if (ok && bh == 0)
        {
            svBank = (uint8_t)(DX & 7);
            vidMap();
        }
        else
            ok = false;
        break;
    case 0x06:                                          // A row's length: dots and bytes.
    {
        uint32_t per = svMode == 0x102 ? 16 : 8, n = ((uint32_t)CX + per - 1) / per;
        ok = svMode != 0 && bl <= 1;
        if (!ok)
            break;
        if (bl == 0 && n >= 1 && n <= 255)
            vgaCrtc[0x13] = (uint8_t)n;
        CX = (uint16_t)(vgaCrtc[0x13] * per);
        BX = (uint16_t)(svMode == 0x102 ? CX / 8 : CX);
        DX = (uint16_t)((svMode == 0x102 ? 65536u : NXT_VGA_SIZE) / BX);
        break;
    }
    case 0x07:                                          // Where the picture starts.
        ok = svMode != 0;
        if (ok && (bl & 0x7F) == 0)
        {
            uint32_t a = svMode == 0x102 ? DX * vidPitch() + CX / 8 : (DX * vidPitch() + CX) / 4;
            vgaCrtc[0x0C] = (uint8_t)(a >> 8);
            vgaCrtc[0x0D] = (uint8_t)a;
            svStartHi     = a & ~0xFFFFu;
        }
        else if (ok && bl == 1)
        {
            uint32_t a = svStartHi | ((uint32_t)vgaCrtc[0x0C] << 8) | vgaCrtc[0x0D];
            a *= svMode == 0x102 ? 8 : 4;
            uint32_t dots = vidPitch() * (svMode == 0x102 ? 8 : 1);
            BX &= 0xFF;
            CX = (uint16_t)(a % dots);
            DX = (uint16_t)(a / dots);
        }
        else
            ok = false;
        break;
    default:
        return;                                         // AL is not 4Fh: not known.
    }
    AX = ok ? 0x004F : 0x014F;
}

// ---------------------------------------------------------------------------
// INT 10h
// ---------------------------------------------------------------------------
static void int10fonts(uint8_t al, uint8_t bh, uint8_t bl)      // AH=11h: the VGA's characters.
{
    uint32_t es = ((uint32_t)cS[S_ES] << 4) + BP;
    int      h  = (al & 15) == 1 ? 14 : (al & 15) == 2 ? 8 : 16;
    switch (al)
    {
    case 0x00: case 0x10: vidFontIn(NULL, es, bh, bl, DX, CX); h = bh; break;
    case 0x01: case 0x02: case 0x04: case 0x11: case 0x12: case 0x14: vidFontRom(h, bl); break;
    case 0x03: vgaSeq[3] = bl; return;
    case 0x20: vidVector(0x1F, cS[S_ES], BP); return;
    case 0x21: case 0x22: case 0x23: case 0x24:
    {
        static const uint8_t rows[4] = { 0, 14, 25, 43 };
        if (al == 0x21)
        {
            vidVector(0x43, cS[S_ES], BP);
            h = CX;
        }
        else
        {
            h = al == 0x22 ? 14 : al == 0x23 ? 8 : 16;
            vidVector(0x43, PC_VROM_SEG, h == 14 ? VROM_F14 : h == 8 ? VROM_F8 : VROM_F16);
        }
        bdaSet16(0x85, (uint16_t)h);
        bdaSet8(0x84, (uint8_t)((bl >= 1 && bl <= 3 ? rows[bl] : (uint8_t)DX) - 1));
        return;
    }
    case 0x30:
    {
        static const uint16_t at[8] = { 0, 0, VROM_F14, VROM_F8, VROM_F8 + 1024, VROM_NONE9, VROM_F16, VROM_NONE9 };
        if (bh < 2)
        {
            int v = (bh == 0 ? 0x1F : 0x43) * 4;
            BP = (uint16_t)(pcRam[v] | (pcRam[v + 1] << 8));
            cS[S_ES] = (uint16_t)(pcRam[v + 2] | (pcRam[v + 3] << 8));
        }
        else
        {
            BP = at[bh & 7];
            cS[S_ES] = PC_VROM_SEG;
        }
        CX = (uint16_t)vidHigh();
        DX = (uint16_t)((DX & 0xFF00) | bda8(0x84));
        return;
    }
    default: return;
    }
    if ((al & 0x10) && h >= 1 && h <= 32 && !vidGraphics())     // The screen's rows to go with it.
        vidTextRows(h, 0);
}

static void int10palette(uint8_t al, uint8_t bh, uint8_t bl)    // AH=10h: the attribute controller and the DAC.
{
    uint8_t ch = (uint8_t)(CX >> 8), cl = (uint8_t)CX, dh = (uint8_t)(DX >> 8);
    if (pcCard == PC_TANDY)
    {
        if (al == 0x00)
            tdReg[0x10 + (bl & 15)] = bh & 15;
        else if (al == 0x01)
            tdReg[2] = bh & 15;
        else if (al == 0x02)
            for (int i = 0; i < 17; i++)
                tdReg[i == 16 ? 2 : 0x10 + i] = cRd8(S_ES, (uint16_t)(DX + i)) & 15;
        return;
    }
    if (!pcVga)
        return;
    switch (al)
    {
    case 0x00: if (bl < 0x15) vgaAc[bl] = bh; break;
    case 0x01: vgaAc[0x11] = bh; break;
    case 0x02:
        for (int i = 0; i < 17; i++)
            vgaAc[i == 16 ? 0x11 : i] = cRd8(S_ES, (uint16_t)(DX + i));
        break;
    case 0x03:
        vgaAc[0x10] = (uint8_t)((vgaAc[0x10] & ~8) | ((bl & 1) << 3));
        bdaSet8(0x65, (uint8_t)((bda8(0x65) & ~0x20) | ((bl & 1) << 5)));
        break;
    case 0x07: BX = (uint16_t)((vgaAc[bl & 31] << 8) | bl); break;
    case 0x08: BX = (uint16_t)((vgaAc[0x11] << 8) | bl); break;
    case 0x09:
        for (int i = 0; i < 17; i++)
            cWr8(S_ES, (uint16_t)(DX + i), vgaAc[i == 16 ? 0x11 : i]);
        break;
    case 0x10:
        vgaDac[bl][0] = dh & 63;
        vgaDac[bl][1] = ch & 63;
        vgaDac[bl][2] = cl & 63;
        break;
    case 0x12:
        for (unsigned i = 0; i < CX && BX + i < 256; i++)
            for (int k = 0; k < 3; k++)
                vgaDac[BX + i][k] = cRd8(S_ES, (uint16_t)(DX + i * 3 + k)) & 63;
        break;
    case 0x13:                                          // The DAC in pages, of 64 or of 16.
        if (bl == 0)
            vgaAc[0x10] = (uint8_t)((vgaAc[0x10] & 0x7F) | (bh << 7));
        else if (bl == 1)
            vgaAc[0x14] = (uint8_t)((vgaAc[0x10] & 0x80) ? bh & 15 : (bh & 3) << 2);
        break;
    case 0x15:
        DX = (uint16_t)((vgaDac[bl][0] << 8) | (DX & 0xFF));
        CX = (uint16_t)((vgaDac[bl][1] << 8) | vgaDac[bl][2]);
        break;
    case 0x17:
        for (unsigned i = 0; i < CX && BX + i < 256; i++)
            for (int k = 0; k < 3; k++)
                cWr8(S_ES, (uint16_t)(DX + i * 3 + k), vgaDac[BX + i][k]);
        break;
    case 0x18: vgaPel = bl; break;
    case 0x19: BX = (uint16_t)((BX & 0xFF00) | vgaPel); break;
    case 0x1A:
        BX = (uint16_t)((((vgaAc[0x10] & 0x80) ? vgaAc[0x14] & 15 : (vgaAc[0x14] >> 2) & 3) << 8) | (vgaAc[0x10] >> 7));
        break;
    case 0x1B:                                          // To greys, as the VGA's: 30% red, 59% green, 11% blue.
        for (unsigned i = 0; i < CX && BX + i < 256; i++)
        {
            uint8_t *d = vgaDac[BX + i];
            uint8_t  y = (uint8_t)((d[0] * 77 + d[1] * 151 + d[2] * 28 + 128) >> 8);
            d[0] = d[1] = d[2] = y;
        }
        break;
    default: break;
    }
}

static void int10state(void)                            // AH=1Bh: what the VGA is and does now, 64 bytes at ES:DI.
{
    uint8_t  b[64];
    uint32_t lines = vgaScans();
    int      kind  = vidKind();
    memset(b, 0, sizeof(b));
    poke16(b, VROM_STATIC);
    poke16(b + 2, PC_VROM_SEG);
    memcpy(b + 0x04, &pcRam[0x449], 30);                // The mode, to 40:66h.
    b[0x22] = (uint8_t)vidRows();
    poke16(b + 0x23, (uint32_t)vidHigh());
    b[0x25] = 8;
    poke16(b + 0x27, kind == VK_256 ? 256 : kind == VK_CGA2 || bda8(0x49) == 0x11 ? 2 : kind == VK_CGA4 ? 4 : bda8(0x49) == 7 ? 0 : 16);
    b[0x29] = (uint8_t)(kind == VK_TEXT ? 8 : kind == VK_PLANAR && bda16(0x4C) ? 65536u / bda16(0x4C) > 8 ? 8 : 65536u / bda16(0x4C) : 1);
    b[0x2A] = lines > 400 ? 3 : lines == 350 ? 1 : lines == 400 && !(vgaCrtc[9] & 0x80) ? 2 : 0;
    b[0x2D] = (uint8_t)((vgaAc[0x10] & 8) ? 0x21 : 0x01);
    b[0x31] = 3;                                        // 256K.
    svWrite(((uint32_t)cS[S_ES] << 4) + DI, b, 64);
}

static void int10(void)
{
    uint8_t ah = AH, al = AL;
    uint8_t bh = (uint8_t)(BX >> 8), bl = (uint8_t)BX;
    uint8_t ch = (uint8_t)(CX >> 8), cl = (uint8_t)CX, dh = (uint8_t)(DX >> 8), dl = (uint8_t)DX;
    switch (ah)
    {
    case 0x00:
        vidSetMode(al);
        AL = (al & 0x7F) > 7 ? 0x20 : (al & 0x7F) == 6 ? 0x3F : 0x30;   // As a PC's BIOS leaves it.
        break;
    case 0x01:
        bdaSet16(0x60, CX);
        if (pcVga && !(bda8(0x87) & 1) && vidHigh() > 8 && cl < 8 && ch < 0x20)     // The CGA's lines, for a taller letter.
        {
            int h = vidHigh();
            ch = (uint8_t)(cl != ch + 1 ? (ch + 1) * h / 8 - 1 : (cl + 1) * h / 8 - 2);
            cl = (uint8_t)((cl + 1) * h / 8 - 1);
        }
        cgaReg[10] = ch;
        cgaReg[11] = cl;
        break;
    case 0x02:
        bdaSet16(0x50 + (bh & 7) * 2, DX);
        if ((bh & 7) == bda8(0x62))
            vidCursorHw();
        break;
    case 0x03:
        DX = bda16(0x50 + (bh & 7) * 2);
        CX = bda16(0x60);
        break;
    case 0x04:
        AH = 0;
        break;
    case 0x05:
        if (pcCard == PC_TANDY && al >= 0x80)           // Its pages: read, or the CPU's, the one shown, both.
        {
            if (al & 1)
                tdPage = (uint8_t)((tdPage & 0xC7) | ((bl & 7) << 3));
            if (al & 2)
                tdPage = (uint8_t)((tdPage & 0xF8) | (bh & 7));
            vidMap();
            BX = (uint16_t)(((tdPage & 7) << 8) | ((tdPage >> 3) & 7));
        }
        else if (svMode == 0 && (vidKind() == VK_TEXT || vidKind() == VK_PLANAR))
        {
            bdaSet8(0x62, al & 7);
            bdaSet16(0x4E, (uint16_t)((al & 7) * bda16(0x4C)));
            uint16_t s = vidGraphics() ? bda16(0x4E) : bda16(0x4E) / 2;
            cgaReg[12] = (uint8_t)(s >> 8);
            cgaReg[13] = (uint8_t)s;
            vidCursorHw();
        }
        break;
    case 0x06:
    case 0x07:
        vidScroll(al, ah == 6, bh, ch, cl, dh, dl);
        break;
    case 0x08:
    {
        uint16_t pos = bda16(0x50 + (bh & 7) * 2);
        AX = vidRead(pos & 0xFF, pos >> 8, bh & 7);
        break;
    }
    case 0x09:
    case 0x0A:
    {
        bool     g256 = vidKind() == VK_256;
        uint8_t  page = g256 ? 0 : bh & 7;
        uint16_t pos  = bda16(0x50 + page * 2);
        int      col = pos & 0xFF, row = pos >> 8;
        vidBack = g256 ? bh : 0;
        for (unsigned n = 0; n < CX && row < vidRows(); n++)
        {
            vidCharAt(col, row, al, bl, ah == 9 || vidGraphics(), page);
            if (++col >= vidCols())
            {
                col = 0;
                row++;
            }
        }
        vidBack = 0;
        break;
    }
    case 0x0B:
        if (bh == 0)
            cgaColour = (uint8_t)((cgaColour & 0x20) | (bl & 0x1F));
        else
            cgaColour = (uint8_t)((cgaColour & 0x1F) | ((bl & 1) ? 0x20 : 0));
        bdaSet8(0x66, cgaColour);
        if (pcVga)                                      // The same with its palette.
        {
            uint8_t up = (cgaColour & 0x10), two = (cgaColour & 0x20) ? 1 : 0;
            uint8_t c  = (uint8_t)((cgaColour & 7) | ((cgaColour & 8) << 1));
            if (bh == 0)
                vgaAc[0x11] = c;
            if (vidKind() == VK_CGA4)
            {
                vgaAc[0] = c;
                for (int i = 1; i < 4; i++)
                    vgaAc[i] = (uint8_t)(i * 2 + two) | up;
            }
        }
        break;
    case 0x0C:
        vidPlot(CX, DX, al, bh & 7);
        break;
    case 0x0D:
        AL = vidPoint(CX, DX, bh & 7);
        break;
    case 0x0E:
        vidTeletype(al, bl);
        break;
    case 0x0F:
        AL = (uint8_t)(bda8(0x49) | (pcVga ? bda8(0x87) & 0x80 : 0));
        AH = (uint8_t)vidCols();
        BX = (uint16_t)((bda8(0x62) << 8) | bl);
        break;
    case 0x10: int10palette(al, bh, bl); break;
    case 0x11:
        if (pcVga)
            int10fonts(al, bh, bl);
        break;
    case 0x12:                                          // The EGA's and the VGA's.
        if (!pcVga)
            break;
        if (bl == 0x10)
        {
            BX = (uint16_t)(((vgaMisc & 1) ? 0 : 0x0100) | 3);  // Colour, 256K.
            CX = 0x0009;
        }
        else if (bl == 0x30 && al <= 2)                 // Text's lines from the next mode on.
        {
            bdaSet8(0x89, (uint8_t)((bda8(0x89) & ~0x90) | (al == 0 ? 0x80 : al == 2 ? 0x10 : 0)));
            AL = 0x12;
        }
        else if (bl == 0x34)
        {
            bdaSet8(0x87, (uint8_t)((bda8(0x87) & ~1) | (al & 1)));
            AL = 0x12;
        }
        else if (bl == 0x36)
        {
            vgaSeq[1] = (uint8_t)((vgaSeq[1] & ~0x20) | ((al & 1) << 5));
            AL = 0x12;
        }
        else if (bl >= 0x30 && bl <= 0x35)
            AL = 0x12;                                  // Taken.
        break;
    case 0x13:
    {
        uint8_t  page = bh & 7;
        uint16_t save = bda16(0x50 + page * 2);
        bdaSet16(0x50 + page * 2, DX);
        uint16_t at = BP;
        for (unsigned n = 0; n < CX; n++)
        {
            uint8_t c = cRd8(S_ES, at++), a = bl;
            if (al & 2)
                a = cRd8(S_ES, at++);
            if (c == 7 || c == 8 || c == 10 || c == 13)
                vidTeletype(c, a);
            else
            {
                uint16_t pos = bda16(0x50 + page * 2);
                vidCharAt(pos & 0xFF, pos >> 8, c, a, true, page);
                vidAdvance(page, (pos & 0xFF) + 1, pos >> 8);
            }
        }
        if (!(al & 1))
            bdaSet16(0x50 + page * 2, save);
        vidCursorHw();
        break;
    }
    case 0x1A:                                          // What there is: a VGA, colour.
        if (!pcVga)
            break;
        if (al == 0)
            BX = 0x0008;
        AL = 0x1A;
        break;
    case 0x1B:
        if (!pcVga || BX != 0)
            break;
        int10state();
        AL = 0x1B;
        break;
    case 0x4F:
        if (pcVga)
            int10vesa();
        break;
    default:
        break;
    }
}

// The card, as the PC starts or the setting changes: its memory, text again.
static void vidStart(uint8_t card)
{
    pcCard = card;
    svMode = 0;
    svBank = 0;
    svStartHi = 0;
    hgCfg  = 0;
    plMode = 0;
    tdPage = 0x3F;
    bdaSet8(0x89, 0x11);                                // 400 lines, a VGA.
    if (!pcVga)
        for (int a = 0x84; a <= 0x8A; a++)
            bdaSet8((uint16_t)a, 0);
    bdaSet16(0x10, (uint16_t)((bda16(0x10) & ~0x30) | (card == PC_HERC ? 0x30 : 0x20)));
    bdaSet16(0x13, card == PC_TANDY ? 640 - 32 : 640);  // The Tandy's screen is in it.
    vidSetMode(card == PC_HERC ? 7 : 3);
}
