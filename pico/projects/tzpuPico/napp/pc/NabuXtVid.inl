// NabuXtVid.inl - the PC's video cards: their registers and their memory. Included by NabuXt.c; the BIOS's part (INT 10h)
// is NabuXtVidBios.inl, the picture NabuXtVidPic.inl.
//
// Five cards, one at a time (pcCard, the plugin's setting):
//   CGA       16K at B8000h, its 6845, 3D8h and 3D9h.
//   VGA       Its sequencer, graphics and attribute controllers, CRTC and DAC. Text at B8000h (B0000h in mode 7) is
//             memory of its own, 32K, that the CPU has directly; the four planes are at A0000h: chained (mode 13h, the
//             VESA modes) directly, else by vgaRd()/vgaWr(). 512K, for the VESA modes.
//   Tandy     A Tandy 1000's: the CGA's, and 160x200 and 320x200 in 16 colours and 640x200 in 4. Its memory is the PC's,
//             the last 32K below 640K; 3DAh/3DEh the palette and the mode, 3DFh the page.
//   Hercules  64K at B0000h, text and 720x348 in one colour, 3B4h-3BFh.
//   Plantronics   The ColorPlus: the CGA's, and 320x200 in 16 colours and 640x200 in 4, a second 16K at BC000h with the
//             other half of each dot. 3DDh: bit 4 the one, 5 the other, 6 the two 16K change places for the CPU.
// The picture is made from the registers, whoever set them, not from the BIOS's mode.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

enum { PC_CGA, PC_VGA, PC_TANDY, PC_HERC, PC_PLANT, PC_CARDS };
static uint8_t  pcCard;
#define pcVga           (pcCard == PC_VGA)

// In the PC's PSRAM. The floppy disk's image ends at 380000h; hdBuf and share's (NabuXtFs.inl) are 400000h-40FFFFh.
#define NXT_VGA_RAM     0x380000
#define NXT_VGA_SIZE    0x80000
#define NXT_VROM        0x410000                        // C0000h: the VGA's BIOS's tables and fonts.
#define NXT_VROM_SIZE   0x6000
#define NXT_PVFONT      0x416000                        // 2K: text's characters as the VDP has them (NabuXtVidPic.inl).
#define NXT_TEXT        0x418000                        // 32K: B8000h's, the CGA's or the VGA's.
#define NXT_END         0x420000

static uint8_t *vgaRam;                                 // The four planes, a byte of each in turn: plane p's byte o at
                                                        // o * 4 + p. Chained, A0000h-AFFFFh is 64K of it. Hercules': 64K.
static uint8_t *pcVrom, *pcTextMem;
static uint8_t *txMem;                                  // What B8000h (B0000h) is: text, the CGA's pictures.
static uint32_t txMask = 0x3FFF;

static uint8_t  cgaIndex, cgaMode = 0x29, cgaColour = 0x30;
static uint8_t  vgaCrtc[32];                            // Every card's: 3D4h/3D5h or 3B4h/3B5h.
#define cgaReg vgaCrtc
static uint8_t  vgaLatch[4];
static uint8_t  vgaDac[256][3];                         // 6 bits each.
static uint8_t  vgaDacW, vgaDacR, vgaDacWc, vgaDacRc;   // The DAC's indexes, and which of R G B is next.
static bool     vgaDacReading;
static uint8_t  vgaPel = 0xFF;
static uint8_t  vgaSeqI, vgaSeq[8], vgaGcI, vgaGc[16], vgaAcI = 0x20, vgaAc[32], vgaMisc = 0x67;
static bool     vgaAcData;                              // 3C0h: the index or the data next.
static uint8_t  svBank;                                 // VESA: which 64K are at A0000h,
static uint32_t svStartHi;                              // and what the CRTC has no bits for of where the picture starts.
static uint16_t svMode;                                 // The VESA mode, 0: none.

static uint8_t  tdReg[32], tdIndex, tdPage = 0x3F;      // Tandy's: 3DAh's, 3DFh.
static uint8_t  plMode;                                 // Plantronics': 3DDh.
static uint8_t  hgMode = 0x28, hgCfg;                   // Hercules': 3B8h, 3BFh.

// Which of the planes' memory was written when: a picture's frame (its low byte) for each 256 addresses. A row of dots
// whose memory was not is not made again.
static uint8_t  vgaStamp[256], vgaNow;
static uint8_t  vidAll = 2;                             // Pictures to make whole.

static uint64_t pcFrameAt;                              // pcNow() as the picture's line 0 began.

static void vgaDacCube(int from, int n, bool cga)       // The EGA's 64 colours, or the CGA's 16 in the same places.
{
    for (int i = from; i < from + n; i++)
    {
        uint8_t *d = vgaDac[i];
        if (cga)
        {
            uint8_t up = (i & 0x10) ? 21 : 0;
            d[0] = (uint8_t)(((i & 4) ? 42 : 0) + up);
            d[1] = (uint8_t)(((i & 2) ? 42 : 0) + up);
            d[2] = (uint8_t)(((i & 1) ? 42 : 0) + up);
            if ((i & 0x17) == 6)
                d[1] = 21;                              // Brown.
        }
        else
        {
            d[0] = (uint8_t)(((i & 4) ? 42 : 0) + ((i & 0x20) ? 21 : 0));
            d[1] = (uint8_t)(((i & 2) ? 42 : 0) + ((i & 0x10) ? 21 : 0));
            d[2] = (uint8_t)(((i & 1) ? 42 : 0) + ((i & 0x08) ? 21 : 0));
        }
    }
}

static void vgaDacMono(void)                            // Modes 7 and 0Fh: bit 3 grey, bit 4 brighter.
{
    for (int i = 0; i < 64; i++)
        vgaDac[i][0] = vgaDac[i][1] = vgaDac[i][2] = (uint8_t)(((i & 8) ? 42 : 0) + ((i & 0x10) ? 21 : 0));
}

static void vgaDac256(void)                             // Mode 13h's: the CGA's 16, greys, then 24 hues x 9.
{
    static const uint8_t grey[16] = { 0, 5, 8, 11, 14, 17, 20, 24, 28, 32, 36, 40, 45, 50, 56, 63 };
    static const uint8_t lv[9][5] = { {0,16,31,47,63}, {31,39,47,55,63}, {45,49,54,58,63},
                                      {0,7,14,21,28}, {14,17,21,24,28}, {20,22,24,26,28},
                                      {0,4,8,12,16}, {8,10,12,14,16}, {11,12,13,15,16} };
    vgaDacCube(16, 8, true);                            // The bright ones, then where they belong.
    memmove(vgaDac[8], vgaDac[16], 8 * 3);
    vgaDacCube(0, 8, true);
    for (int i = 0; i < 16; i++)
        vgaDac[16 + i][0] = vgaDac[16 + i][1] = vgaDac[16 + i][2] = grey[i];
    for (int ring = 0; ring < 9; ring++)
        for (int h = 0; h < 24; h++)
        {
            // Around the wheel: blue, magenta, red, yellow, green, cyan; 4 steps between each.
            int     seg = h / 4, k = h % 4;
            uint8_t lo = lv[ring][0], hi = lv[ring][4], up = lv[ring][k], dn = lv[ring][4 - k];
            uint8_t r, g, b;
            switch (seg)
            {
            case 0:  r = up; g = lo; b = hi; break;     // blue -> magenta
            case 1:  r = hi; g = lo; b = dn; break;     // magenta -> red
            case 2:  r = hi; g = up; b = lo; break;     // red -> yellow
            case 3:  r = dn; g = hi; b = lo; break;     // yellow -> green
            case 4:  r = lo; g = hi; b = up; break;     // green -> cyan
            default: r = lo; g = dn; b = hi; break;     // cyan -> blue
            }
            uint8_t *d = vgaDac[32 + ring * 24 + h];
            d[0] = r;
            d[1] = g;
            d[2] = b;
        }
    memset(vgaDac[248], 0, 8 * 3);
}

static uint8_t *tdMem(int page) { return pcRam + 0x80000 + (page & 7) * 0x4000; }

static bool plOn(void) { return pcCard == PC_PLANT && (plMode & 0x30) && (cgaMode & 2); }      // Its own modes.

static void vidPages(int from, int n, uint8_t *mem)     // Pages of 4K; NULL: nothing there.
{
    for (int i = 0; i < n; i++)
    {
        pcRd[from + i] = mem != NULL ? mem + i * 4096 : pcOpen;
        pcWr[from + i] = mem != NULL ? mem + i * 4096 : pcSink;
    }
}

static void vidMap(void)                                // A0000h-C7FFFh, as the card has it now.
{
    if (pcVga && (vgaGc[6] & 0x0C) <= 4)                // Often (the VESA modes' banks), so first.
    {
        if (vgaSeq[4] & 8)
            vidPages(0xA0, 16, vgaRam + ((uint32_t)(svBank & 7) << 16));
        else
            for (int i = 0; i < 16; i++)
                pcRd[0xA0 + i] = pcWr[0xA0 + i] = vgaTrapPg;
    }
    else
        vidPages(0xA0, 16, NULL);
    uint8_t *b0 = NULL, *b8 = pcTextMem;
    txMem  = pcTextMem;
    txMask = 0x3FFF;
    switch (pcCard)
    {
    case PC_VGA:
    {
        uint8_t w = (vgaGc[6] >> 2) & 3;                // 0: A0000h 128K; 1: A0000h 64K; 2: B0000h; 3: B8000h.
        b0     = w == 0 || w == 2 ? pcTextMem : NULL;
        b8     = w == 0 || w == 3 ? pcTextMem : NULL;
        txMask = 0x7FFF;
        break;
    }
    case PC_HERC:
        b0     = vgaRam;
        b8     = (hgCfg & 2) ? vgaRam + 0x8000 : NULL;
        txMem  = vgaRam;
        txMask = 0x7FFF;
        break;
    case PC_TANDY:                                      // 3DFh: bits 0-2 the page shown, 3-5 the CPU's, 6 and 7 of 32K.
    {
        bool big = (tdPage >> 6) == 3;
        int  crt = tdPage & 7, cpu = (tdPage >> 3) & 7;
        txMem  = tdMem(big ? crt & 6 : crt);
        txMask = big ? 0x7FFF : 0x3FFF;
        vidPages(0xB0, 8, NULL);
        vidPages(0xB8, 4, tdMem(big ? cpu & 6 : cpu));
        vidPages(0xBC, 4, tdMem(big ? cpu | 1 : cpu));
        vidPages(0xC0, 8, NULL);
        return;
    }
    case PC_PLANT:
        if (plOn())
        {
            uint32_t swap = (plMode & 0x40) ? 0x4000 : 0;
            vidPages(0xB0, 8, NULL);
            vidPages(0xB8, 4, pcTextMem + swap);
            vidPages(0xBC, 4, pcTextMem + (swap ^ 0x4000));
            vidPages(0xC0, 8, NULL);
            return;
        }
        break;
    default:
        break;
    }
    vidPages(0xB0, 8, b0);
    vidPages(0xB8, 8, b8);
    if (pcCard == PC_CGA || pcCard == PC_PLANT)
        vidPages(0xBC, 4, b8);                          // Its 16K again.
    vidPages(0xC0, 8, NULL);
    if (pcVga)
        for (int i = 0; i < NXT_VROM_SIZE / 4096; i++)
            pcRd[0xC0 + i] = pcVrom + i * 4096;
}

static XT_HOT uint8_t vgaRd(uint32_t a)                 // The latches loaded; read mode 0 a plane, 1 the colour compare.
{
    uint8_t pl = vgaGc[4] & 3;
    a &= 0xFFFF;
    if (!(vgaSeq[4] & 4))                               // Odd and even addresses: the odd and the even planes.
    {
        pl = (uint8_t)((pl & 2) | (a & 1));
        a &= 0xFFFE;
    }
    const uint8_t *m = &vgaRam[a << 2];
    memcpy(vgaLatch, m, 4);
    if (!(vgaGc[5] & 8))
        return m[pl];
    uint8_t r = 0xFF;
    for (int p = 0; p < 4; p++)
        if (vgaGc[7] & (1u << p))
            r &= (uint8_t)~(m[p] ^ ((vgaGc[2] >> p) & 1 ? 0xFF : 0));
    return r;
}

static XT_HOT void vgaWr(uint32_t a, uint8_t v)         // Write modes 0-3: the rotate, set/reset, the ALU, the bit mask.
{
    uint8_t  mask = vgaSeq[2] & 15, wm = vgaGc[5] & 3;
    a &= 0xFFFF;
    vgaStamp[a >> 8] = vgaNow;
    if (!(vgaSeq[4] & 4))
    {
        mask &= (a & 1) ? 0x0A : 0x05;
        a &= 0xFFFE;
    }
    uint8_t *m = &vgaRam[a << 2];
    if (wm == 0 && (vgaGc[1] & 15) == 0 && vgaGc[3] == 0 && vgaGc[8] == 0xFF)
    {                                                   // Mode X's: the byte to the planes the map mask has.
        if (mask == 15)
            m[0] = m[1] = m[2] = m[3] = v;
        else
            for (int p = 0; p < 4; p++)
                if (mask & (1u << p))
                    m[p] = v;
        return;
    }
    if (wm == 1)                                        // The latches: copying within its memory.
    {
        for (int p = 0; p < 4; p++)
            if (mask & (1u << p))
                m[p] = vgaLatch[p];
        return;
    }
    int     rot = vgaGc[3] & 7, fn = (vgaGc[3] >> 3) & 3;
    uint8_t bm  = vgaGc[8];
    if (wm != 2 && rot)
        v = (uint8_t)((v >> rot) | (v << (8 - rot)));
    if (wm == 3)
        bm &= v;
    for (int p = 0; p < 4; p++)
    {
        if (!(mask & (1u << p)))
            continue;
        uint8_t sr = (vgaGc[0] >> p) & 1 ? 0xFF : 0, x;
        if (wm == 0)
            x = (vgaGc[1] >> p) & 1 ? sr : v;
        else if (wm == 2)
            x = (v >> p) & 1 ? 0xFF : 0;
        else
            x = sr;
        if (fn == 1)
            x &= vgaLatch[p];
        else if (fn == 2)
            x |= vgaLatch[p];
        else if (fn == 3)
            x ^= vgaLatch[p];
        m[p] = (uint8_t)((x & bm) | (vgaLatch[p] & ~bm));
    }
}

// What a VGA's registers have: programs tell other makers' chips by more of them.
static const uint8_t seqBits[8] = { 0x03, 0x3D, 0x0F, 0x3F, 0x0E };
static const uint8_t gcBits[16] = { 0x0F, 0x0F, 0x0F, 0x1F, 0x03, 0x7B, 0x0F, 0x0F, 0xFF };
static void vgaOut(uint16_t port, uint8_t v)            // 3C0h-3CFh.
{
    switch (port)
    {
    case 0x3C0:
        if (vgaAcData)
            vgaAc[vgaAcI & 31] = v;
        else
            vgaAcI = v;
        vgaAcData = !vgaAcData;
        break;
    case 0x3C2: vgaMisc = v; break;
    case 0x3C4: vgaSeqI = v & 7; break;
    case 0x3C5:
        v &= seqBits[vgaSeqI];
        if (vgaSeqI == 4 && vgaSeq[4] != v)
        {
            vgaSeq[4] = v;
            vidMap();
        }
        vgaSeq[vgaSeqI] = v;
        break;
    case 0x3C6: vgaPel = v; break;
    case 0x3C7: vgaDacR = v; vgaDacRc = 0; vgaDacReading = true; break;
    case 0x3C8: vgaDacW = v; vgaDacWc = 0; vgaDacReading = false; break;
    case 0x3C9:
        vgaDac[vgaDacW][vgaDacWc] = v & 63;
        if (++vgaDacWc == 3)
        {
            vgaDacWc = 0;
            vgaDacW++;
        }
        break;
    case 0x3CE: vgaGcI = v & 15; break;
    case 0x3CF:
        v &= gcBits[vgaGcI];
        if (vgaGcI == 6 && ((vgaGc[6] ^ v) & 0x0C))
        {
            vgaGc[6] = v;
            vidMap();
        }
        vgaGc[vgaGcI] = v;
        break;
    default: break;
    }
}

static uint8_t vgaIn(uint16_t port)
{
    switch (port)
    {
    case 0x3C0: return vgaAcI;
    case 0x3C1: return vgaAc[vgaAcI & 31];
    case 0x3C2: return 0x10;                            // The monitor's sense: there is one.
    case 0x3C4: return vgaSeqI;
    case 0x3C5: return vgaSeq[vgaSeqI];
    case 0x3C6: return vgaPel;
    case 0x3C7: return vgaDacReading ? 3 : 0;
    case 0x3C8: return vgaDacW;
    case 0x3C9:
    {
        uint8_t v = vgaDac[vgaDacR][vgaDacRc];
        if (++vgaDacRc == 3)
        {
            vgaDacRc = 0;
            vgaDacR++;
        }
        return v;
    }
    case 0x3CC: return vgaMisc;
    case 0x3CE: return vgaGcI;
    case 0x3CF: return vgaGc[vgaGcI];
    default: return 0xFF;
    }
}

static uint32_t vgaScans(void)                          // The lines it shows.
{
    return (vgaCrtc[0x12] | ((vgaCrtc[0x07] & 2u) << 7) | ((vgaCrtc[0x07] & 0x40u) << 3)) + 1u;
}

// 3DAh, 3BAh: where the beam is, counted from when the picture's line 0 began. A frame of any card's is the NABU's.
static XT_HOT uint8_t vidStatus(void)
{
    uint32_t at = (uint32_t)(pcNow() - pcFrameAt);
    if (at >= PC_FRAME_CYCLES)
        at %= PC_FRAME_CYCLES;
    if (pcVga)
    {
        uint32_t show = vgaScans(), all = show > 400 ? show + 45 : 449;
        uint32_t pos  = at * all, line = pos / PC_FRAME_CYCLES, x = pos - line * PC_FRAME_CYCLES;
        uint32_t vs   = vgaCrtc[0x10] | ((vgaCrtc[0x07] & 4u) << 6) | ((vgaCrtc[0x07] & 0x80u) << 2);
        if (vs < show || vs >= all)
            vs = show + 12;
        bool v = line >= vs && line < vs + 2;
        return (uint8_t)((v ? 0x08 : 0) | (line >= show || x >= PC_FRAME_CYCLES / 5 * 4 ? 0x01 : 0));
    }
    uint32_t line = at / PC_LINE_CYCLES, x = at % PC_LINE_CYCLES;
    bool     v    = line >= 224 && line < 240;
    if (pcCard == PC_HERC)
        return (uint8_t)((v ? 0 : 0x80) | (x >= 240 ? 0x01 : 0) | (line < 224 && x < 240 && (x & 8) ? 0x08 : 0));
    return (uint8_t)((v ? 0x08 : 0) | (v || line >= 200 || x >= 240 ? 0x01 : 0));
}

static void crtcOut(uint8_t v)
{
    if (pcVga && (vgaCrtc[0x11] & 0x80) && cgaIndex < 8)       // 0-7 kept, but the line compare's bit.
    {
        if (cgaIndex == 7)
            vgaCrtc[7] = (uint8_t)((vgaCrtc[7] & ~0x10) | (v & 0x10));
        return;
    }
    if (cgaIndex <= 0x18)
        vgaCrtc[cgaIndex] = v;
}

// 3B0h-3DFh. -1: there is nothing.
static XT_HOT int vidIn(uint16_t port)
{
    if (pcCard == PC_HERC)
    {
        switch (port)
        {
        case 0x3B1: case 0x3B3: case 0x3B5: case 0x3B7: return cgaIndex < 18 ? cgaReg[cgaIndex] : 0xFF;
        case 0x3BA: return vidStatus();
        default: return -1;
        }
    }
    if (pcVga)
    {
        if ((port & 0x3F0) == 0x3C0)
            return vgaIn(port);
        if ((port & 0x3F0) != ((vgaMisc & 1) ? 0x3D0 : 0x3B0))
            return -1;
        switch (port & 15)
        {
        case 4: return cgaIndex;
        case 5: return vgaCrtc[cgaIndex];
        case 10:
            vgaAcData = false;                          // The attribute controller's index next.
            return vidStatus();
        default: return -1;
        }
    }
    switch (port)
    {
    case 0x3D1: case 0x3D3: case 0x3D5: case 0x3D7: return cgaIndex < 18 ? cgaReg[cgaIndex] : 0xFF;
    case 0x3DA: return vidStatus();
    default: return -1;
    }
}

static XT_HOT bool vidOut(uint16_t port, uint8_t v)
{
    if (pcCard == PC_HERC)
    {
        switch (port)
        {
        case 0x3B0: case 0x3B2: case 0x3B4: case 0x3B6: cgaIndex = v & 31; return true;
        case 0x3B1: case 0x3B3: case 0x3B5: case 0x3B7: crtcOut(v); return true;
        case 0x3B8:
            hgMode = v;
            return true;
        case 0x3BF:
            hgCfg = v;
            vidMap();
            return true;
        default: return false;
        }
    }
    if (pcVga)
    {
        if ((port & 0x3F0) == 0x3C0)
            vgaOut(port, v);
        else if ((port & 0x3F0) != ((vgaMisc & 1) ? 0x3D0 : 0x3B0))
            return false;
        else if ((port & 15) == 4)
            cgaIndex = v & 31;
        else if ((port & 15) == 5)
            crtcOut(v);
        return true;
    }
    switch (port)
    {
    case 0x3D0: case 0x3D2: case 0x3D4: case 0x3D6: cgaIndex = v & 31; return true;
    case 0x3D1: case 0x3D3: case 0x3D5: case 0x3D7: crtcOut(v); return true;
    case 0x3D8:
        cgaMode = v;
        if (pcCard == PC_PLANT)
            vidMap();
        return true;
    case 0x3DD:
        if (pcCard == PC_PLANT)
        {
            plMode = v;
            vidMap();
        }
        return true;
    case 0x3D9: cgaColour = v; return true;
    case 0x3DA:
        if (pcCard == PC_TANDY)
            tdIndex = v & 31;
        return true;
    case 0x3DE:
        if (pcCard == PC_TANDY)
            tdReg[tdIndex] = v;
        return true;
    case 0x3DF:
        if (pcCard == PC_TANDY)
        {
            tdPage = v;
            vidMap();
        }
        return true;
    default: return false;
    }
}
