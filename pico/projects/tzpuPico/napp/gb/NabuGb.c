/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuGb.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Game Boy and Game Boy Color cartridges, with an F18A and the AY
//
//                  The SM83, the LCD controller, the timer and the sound are emulated here, the Z80 is
//                  halted. A frame of the Game Boy's (154 lines of 456 clocks) is one of the F18A's, and its
//                  pace is nudged until its vertical blank starts with the F18A's. Each line is drawn as
//                  it starts being sent to the LCD, with the registers as they are then, into a picture
//                  that goes to the F18A with NabuPic.inl. The screen is 160x144 in the middle of 256x240.
//
//                  Key 1: grey instead of green (a Super Game Boy's: instead of its colours).
//
//                  Sound: the two pulse channels and the wave channel are AY channels of the same pitch,
//                  the wave as a square as loud as it swings; the noise takes a silent channel or shares
//                  the quietest.
//
//                  Cartridges up to 4M: none, MBC1, MBC2, MBC3 (its clock counts frames), MBC5, HuC1 as
//                  an MBC1; 32K of their RAM. No link cable (the serial port sends to nobody).
//
//                  Game Boy Color, if the cartridge says it can be one: two banks of VRAM, eight of WRAM, the
//                  tiles' attributes (palette, bank, flips, priority), eight palettes of four colours for the
//                  background and eight for the sprites (as they are at the end of a frame), HDMA (at once, or
//                  16 bytes at each HBlank), double speed, sprites in front by their order in OAM. Its 64
//                  colours are the picture's 0-63. A Game Boy's cartridge runs as on a Game Boy.
//
//                  Saves: a battery's RAM goes to the ROM's name.sav (the menu says where), as other
//                  emulators keep it: the RAM, then an MBC3's clock in 48 bytes with the time it was saved,
//                  so that it has gone on meanwhile. It is written when the game turns its RAM off after
//                  changing it, or when it has changed and then stayed the same for two seconds.
//
//                  Super Game Boy, if the cartridge says it can be one: its packets through P1, the colours
//                  of 8x8 cells (PAL01-PAL12, PAL_SET, PAL_TRN, ATTR_BLK/LIN/DIV/CHR, ATTR_TRN/SET), the
//                  border (CHR_TRN, PCT_TRN), MASK_EN, and two pads (MLT_REQ). Not its sounds, nor code
//                  for the SNES (DATA_SND, DATA_TRN, JUMP). Its own border is Nintendo's: until a game's
//                  arrives, black.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/): napp_fw.h is the firmware.
#include "napp_fw.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuGb.h"
#include "drivers/NABU/NabuMSX.h"
#include "intercore.h"
#include "ESP.h"
#endif
#include <stdio.h>
#include <string.h>
#define PIC_COLOURS     96                  // 0-15: the screen's four palettes. 16-79: the border's. 80: around it.
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"

#define GB_DOTS         456
#define GB_LINES        154
#define GB_FRAME        (GB_DOTS * GB_LINES)
#define GB_X0           48                  // Where the screen is in the picture.
#define GB_Y0           48
#define GB_BORDER       80                  // Its colour: colour 0 of the Super Game Boy's, else black.
#define GB_RAM_MAX      0x8000

enum { MBC_NONE, MBC_1, MBC_2, MBC_3, MBC_5 };

#define FZ              0x80
#define FN              0x40
#define FH              0x20
#define FC              0x10

static bool      gbOn;

// SM83.
static uint8_t   gR[8];                                         // B C D E H L F A, the order of the opcodes' (HL is 6).
static uint16_t  gSP, gPC;
static bool      gIme, gHalt, gHaltBug;
static uint8_t   gEi;                                           // EI: interrupts after the next instruction.
static uint32_t  gClk;                                          // Clocks (4.19 MHz), all along.
#define rA       gR[7]
#define rF       gR[6]

// Memory.
static const uint8_t *gRd[16];                                  // 4K each, NULL = something else.
static uint8_t  *gWr[16];
static uint8_t   vram[0x4000], wram[0x8000], oam[0xA0], hram[0x80], io[0x80];     // A Game Boy's: the first 8K of each.
static uint8_t   gIE;

// Cartridge.
static uint8_t  *rom;
static uint32_t  romBanks;                                      // 16K.
static uint8_t  *cram;
static uint32_t  cramSize;
static int       mbc;
static bool      ramOn, rumble;
static uint8_t   mbcLo, mbcHi, mbcMode, ramBank;
static uint8_t   rtc[5], rtcLatch[5], rtcLatchW;
static int       rtcFrames;

// Timer and serial port.
static uint16_t  div16;
static bool      serialOn;
static uint32_t  serialAt;

// LCD.
static int       ppuLine, ppuStage;
static uint32_t  ppuAt, ppuLineAt;                              // The clock of the next event, and of the line's start.
static bool      statLine;
static int       winLine;
static bool      lineDone[144];

// Sound.
static bool      chOn[4];
static uint16_t  chLen[4];
static uint8_t   chVol[4], chEnvT[4];
static uint16_t  swShadow;
static uint8_t   swT;
static bool      swOn;
static uint8_t   apuSeq, waveAmp;
static bool      apuDirty, waveNew;

// Pace.
static uint32_t  gFrom;                                         // gClk at the F18A's line 240, as it should be.
static int32_t   gBudget;                                       // Clocks of this frame.
static int       gSteps;
static uint8_t   padWas;
static bool      greyKey, grey;

static const uint16_t gbGreen[4] = { 0xBC8, 0x8A6, 0x464, 0x232 };
static const uint16_t gbGrey[4]  = { 0xEEE, 0xAAA, 0x555, 0x111 };

// Super Game Boy.
static bool      sgbOn;                                         // The cartridge says it can be one.
static uint8_t   sgbCmd[7 * 16];                                // A command: up to 7 packets.
static int       sgbBits;
static bool      sgbPulse, sgbReady, sgbStop;
static uint8_t   sgbPlayers, sgbPlayer;                         // MLT_REQ: 1, 2 or 4. Whose pad P1 has.
static uint16_t  sgbCol[4][4];                                  // BGR555. Colour 0 is everyone's.
static uint16_t  sgbBorderCol[4][16];                           // The border's palettes, 4-7.
static uint8_t   sgbAttr[18][20];                               // Which palette, by 8x8 cells of the screen.
static bool      sgbFlat;                                       // One for them all.
static uint8_t   sgbMask;                                       // MASK_EN: 1 frozen, 2 black, 3 colour 0.
static uint8_t   sgbTrn, sgbTrnArg;                             // A transfer from the screen: the command,
static bool      sgbTrnArmed;                                   // at the end of the next whole frame.
static bool      sgbBorder, sgbBorderNew;
static uint16_t  sgbSys[512][4];                                // PAL_TRN.
static uint8_t   sgbFiles[45][90];                              // ATTR_TRN.
static uint8_t   sgbTiles[256][32];                             // CHR_TRN: the SNES's, four planes.
static uint16_t  sgbMap[28][32];                                // PCT_TRN.

// Game Boy Color.
static bool      cgb, dbl;                                      // Its double speed.
static uint8_t   vbk, svbk, key1, bcps, ocps;
static uint8_t   cgbBg[64], cgbOb[64];                          // Its palettes: BGR555, low byte first.
static uint16_t  hdmaSrc, hdmaDst;
static uint8_t   hdmaLeft;                                      // Blocks of 16 bytes to go.
static bool      hdmaOn;                                        // At HBlanks.
static uint32_t  hdmaStall;                                     // The CPU's clocks that it takes.

// Saves.
static char      gbSavePath[NGB_SAVE_LEN];
static bool      gbBattery, gbRtc, gbLoadDue, ramOff;
static uint32_t  saveHash, lastHash, rtcSets;
static int       saveWait;

static void sgbWrite(uint8_t v);
static void sgbTransfer(void);

static void ioWrite(uint16_t a, uint8_t v);
static uint8_t ioRead(uint16_t a);

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static inline uint8_t rd(uint16_t a)
{
    const uint8_t *p = gRd[a >> 12];
    return p != NULL ? p[a & 0xFFF] : ioRead(a);
}

static inline void wr(uint16_t a, uint8_t v)
{
    uint8_t *p = gWr[a >> 12];
    if (p != NULL)
        p[a & 0xFFF] = v;
    else
        ioWrite(a, v);
}

static void __func_in_RAM(gbMap)(void)
{
    uint32_t b0 = 0, bn;

    switch (mbc)
    {
        case MBC_1:
            bn = (uint32_t)(mbcHi << 5) | ((mbcLo & 31) ? (mbcLo & 31) : 1);
            if (mbcMode)
                b0 = (uint32_t)mbcHi << 5;
            break;
        case MBC_2:
            bn = (mbcLo & 15) ? (mbcLo & 15) : 1;
            break;
        case MBC_3:
            bn = (mbcLo & 0x7F) ? (mbcLo & 0x7F) : 1;
            break;
        case MBC_5:
            bn = mbcLo | ((mbcHi & 1u) << 8);
            break;
        default:
            bn = 1;
            break;
    }
    b0 %= romBanks;
    bn %= romBanks;
    for (int i = 0; i < 4; i++)
    {
        gRd[i]     = rom + b0 * 0x4000 + i * 0x1000;
        gRd[4 + i] = rom + bn * 0x4000 + i * 0x1000;
    }

    // The cartridge's RAM, if it is plain and has whole pages.
    uint8_t *r = NULL;
    if (ramOn && cramSize >= 0x2000 && mbc != MBC_2 && !(mbc == MBC_3 && ramBank >= 8))
    {
        uint32_t bank = mbc == MBC_1 ? (mbcMode ? mbcHi : 0) : (mbc == MBC_NONE ? 0 : ramBank);
        r = cram + (bank * 0x2000u) % cramSize;
    }
    gRd[10] = gWr[10] = r;
    gRd[11] = gWr[11] = r != NULL ? r + 0x1000 : NULL;
}

static void __func_in_RAM(mbcWrite)(uint16_t a, uint8_t v)
{
    bool was = ramOn;

    switch (mbc)
    {
        case MBC_1:
            if (a < 0x2000)
                ramOn = (v & 15) == 10;
            else if (a < 0x4000)
                mbcLo = v & 31;
            else if (a < 0x6000)
                mbcHi = v & 3;
            else
                mbcMode = v & 1;
            break;
        case MBC_2:
            if (a < 0x4000)
            {
                if (a & 0x100)
                    mbcLo = v & 15;
                else
                    ramOn = (v & 15) == 10;
            }
            break;
        case MBC_3:
            if (a < 0x2000)
                ramOn = (v & 15) == 10;
            else if (a < 0x4000)
                mbcLo = v & 0x7F;
            else if (a < 0x6000)
                ramBank = v;
            else
            {
                if (rtcLatchW == 0 && v == 1)
                    memcpy(rtcLatch, rtc, sizeof(rtc));
                rtcLatchW = v;
            }
            break;
        case MBC_5:
            if (a < 0x2000)
                ramOn = v == 0x0A;
            else if (a < 0x3000)
                mbcLo = v;
            else if (a < 0x4000)
                mbcHi = v & 1;
            else if (a < 0x6000)
                ramBank = v & (rumble ? 7 : 15);
            break;
        default:
            return;
    }
    if (was && !ramOn)
        ramOff = true;
    gbMap();
}

// The cartridge's RAM that is not mapped: none, an MBC2's nibbles, the clock, or less than 8K.
static uint8_t __func_in_RAM(cramRead)(uint16_t a)
{
    if (!ramOn)
        return 0xFF;
    if (mbc == MBC_2)
        return (uint8_t)(0xF0 | cram[a & 0x1FF]);
    if (mbc == MBC_3 && ramBank >= 8)
        return ramBank <= 12 ? rtcLatch[ramBank - 8] : 0xFF;
    return cramSize != 0 ? cram[(a & 0x1FFF) % cramSize] : 0xFF;
}

static void __func_in_RAM(cramWrite)(uint16_t a, uint8_t v)
{
    static const uint8_t rtcMask[5] = { 0x3F, 0x3F, 0x1F, 0xFF, 0xC1 };

    if (!ramOn)
        return;
    if (mbc == MBC_2)
        cram[a & 0x1FF] = v & 15;
    else if (mbc == MBC_3 && ramBank >= 8)
    {
        if (ramBank <= 12)
        {
            rtc[ramBank - 8] = rtcLatch[ramBank - 8] = v & rtcMask[ramBank - 8];
            rtcSets++;
        }
    }
    else if (cramSize != 0)
        cram[(a & 0x1FFF) % cramSize] = v;
}

// A Game Boy Color's banks: VRAM at 8000h, WRAM at D000h (0 is 1).
static void __func_in_RAM(cgbMap)(void)
{
    gRd[8]  = gWr[8]  = vram + vbk * 0x2000;
    gRd[9]  = gWr[9]  = vram + vbk * 0x2000 + 0x1000;
    gRd[13] = gWr[13] = wram + (svbk ? svbk : 1) * 0x1000;
}

static void __func_in_RAM(hdmaBlock)(void)
{
    for (int i = 0; i < 16; i++)
        vram[vbk * 0x2000 + ((hdmaDst + i) & 0x1FFF)] = rd((uint16_t)(hdmaSrc + i));
    hdmaSrc  = (uint16_t)(hdmaSrc + 16);
    hdmaDst  = (uint16_t)((hdmaDst + 16) & 0x1FF0);
    hdmaLeft--;
    hdmaStall += dbl ? 64 : 32;                         // 8 us, at either speed.
}

static void __func_in_RAM(hdmaWrite)(uint8_t v)
{
    if (hdmaOn && !(v & 0x80))                          // Stopped.
    {
        hdmaOn   = false;
        io[0x55] = (uint8_t)(0x80 | ((hdmaLeft - 1) & 0x7F));
        return;
    }
    hdmaSrc  = (uint16_t)(((io[0x51] << 8) | io[0x52]) & 0xFFF0);
    hdmaDst  = (uint16_t)(((io[0x53] << 8) | io[0x54]) & 0x1FF0);
    hdmaLeft = (uint8_t)((v & 0x7F) + 1);
    if (v & 0x80)
    {
        hdmaOn   = true;
        io[0x55] = (uint8_t)((hdmaLeft - 1) & 0x7F);
        return;
    }
    while (hdmaLeft > 0)
        hdmaBlock();
    io[0x55] = 0xFF;
}

static int __func_in_RAM(cgbIoRead)(int r)
{
    switch (r)
    {
        case 0x4D: return (dbl ? 0x80 : 0) | key1 | 0x7E;
        case 0x4F: return 0xFE | vbk;
        case 0x55: return io[0x55];
        case 0x68: return bcps | 0x40;
        case 0x69: return cgbBg[bcps & 63];
        case 0x6A: return ocps | 0x40;
        case 0x6B: return cgbOb[ocps & 63];
        case 0x70: return 0xF8 | svbk;
        case 0x56: case 0x6C: case 0x72: case 0x73: case 0x74: case 0x75: return io[r];
        default:   return -1;
    }
}

static bool __func_in_RAM(cgbIoWrite)(int r, uint8_t v)
{
    switch (r)
    {
        case 0x4D: key1 = v & 1; return true;
        case 0x4F: vbk = v & 1; cgbMap(); return true;
        case 0x51: case 0x52: case 0x53: case 0x54: io[r] = v; return true;
        case 0x55: hdmaWrite(v); return true;
        case 0x68: bcps = v & 0xBF; return true;
        case 0x69:
            cgbBg[bcps & 63] = v;
            if (bcps & 0x80)
                bcps = (uint8_t)(0x80 | ((bcps + 1) & 63));
            return true;
        case 0x6A: ocps = v & 0xBF; return true;
        case 0x6B:
            cgbOb[ocps & 63] = v;
            if (ocps & 0x80)
                ocps = (uint8_t)(0x80 | ((ocps + 1) & 63));
            return true;
        case 0x70: svbk = v & 7; cgbMap(); return true;
        case 0x56: case 0x6C: case 0x72: case 0x73: case 0x74: case 0x75: io[r] = v; return true;
        default:   return false;
    }
}

// ---------------------------------------------------------------------------
// LCD
// ---------------------------------------------------------------------------
static void __func_in_RAM(statCheck)(void)
{
    uint8_t s = io[0x41], m = s & 3;
    bool    c = io[0x44] == io[0x45];

    s = (uint8_t)((s & ~4) | (c ? 4 : 0));
    io[0x41] = s;
    bool line = (c && (s & 0x40)) || (m == 0 && (s & 0x08)) || (m == 1 && (s & 0x10)) || (m == 2 && (s & 0x20));
    if (line && !statLine)
        io[0x0F] |= 2;
    statLine = line;
}

static inline void setMode(int m)
{
    io[0x41] = (uint8_t)((io[0x41] & ~3) | m);
}

static inline const uint8_t *tileRow(uint8_t lcdc, uint8_t t, int fy)
{
    return &vram[((lcdc & 0x10) ? t * 16 : 0x1000 + (int8_t)t * 16) + fy * 2];
}

// Eight dots of a tile from x on, as far as end.
static inline void put8(uint8_t *raw, int x, const uint8_t *t, int end)
{
    uint8_t lo = t[0], hi = t[1];

    for (int k = 0; k < 8; k++, x++)
    {
        if (x >= 0 && x < end)
            raw[x] = (uint8_t)(((lo >> (7 - k)) & 1) | (((hi >> (7 - k)) & 1) << 1));
    }
}

// A Game Boy Color's eight dots of a tile: its colours and attributes, from x on, as far as end.
static inline void put8c(uint8_t *col, uint8_t *att, int x, const uint8_t *t, uint8_t a, int end)
{
    uint8_t lo = t[0], hi = t[1];

    for (int k = 0; k < 8; k++, x++)
    {
        int bit = (a & 0x20) ? k : 7 - k;
        if (x >= 0 && x < end)
        {
            col[x] = (uint8_t)(((lo >> bit) & 1) | (((hi >> bit) & 1) << 1));
            att[x] = a;
        }
    }
}

// A tile's row with its attributes: its bank, flipped upside down.
static inline const uint8_t *tileRowC(uint8_t lcdc, uint8_t t, uint8_t a, int fy)
{
    if (a & 0x40)
        fy = 7 - fy;
    return &vram[((a & 8) ? 0x2000 : 0) + ((lcdc & 0x10) ? t * 16 : 0x1000 + (int8_t)t * 16) + fy * 2];
}

// The background's colours are 0-31 (palette x 4 + colour), the sprites' 32-63. LCDC bit 0 says whether the
// background may be in front of the sprites at all.
static void __func_in_RAM(drawLineCgb)(int ly)
{
    uint8_t  lcdc = io[0x40], col[160], att[160], out[160], done[160];
    int      scx = io[0x43], scy = io[0x42], wx = io[0x4B] - 7, wy = io[0x4A];
    bool     win = (lcdc & 0x20) && ly >= wy && wx < 160;
    int      bgEnd = win ? (wx < 0 ? 0 : wx) : 160, wl = 0;
    int      y = (scy + ly) & 255, c = scx >> 3;

    memset(col, 0, sizeof(col));
    memset(att, 0, sizeof(att));
    int map = ((lcdc & 8) ? 0x1C00 : 0x1800) + (y >> 3) * 32;
    for (int x = -(scx & 7); x < bgEnd; x += 8, c = (c + 1) & 31)
    {
        uint8_t a = vram[0x2000 + map + c];
        put8c(col, att, x, tileRowC(lcdc, vram[map + c], a, y & 7), a, bgEnd);
    }
    if (win)
    {
        wl  = winLine++;
        map = ((lcdc & 0x40) ? 0x1C00 : 0x1800) + (wl >> 3) * 32;
        for (int x = wx, k = 0; x < 160; x += 8, k++)
        {
            uint8_t a = vram[0x2000 + map + k];
            put8c(col, att, x, tileRowC(lcdc, vram[map + k], a, wl & 7), a, 160);
        }
    }
    for (int x = 0; x < 160; x++)
        out[x] = (uint8_t)((att[x] & 7) * 4 + col[x]);

    if (lcdc & 2)
    {
        int h = (lcdc & 4) ? 16 : 8, n = 0;
        memset(done, 0, sizeof(done));
        for (int i = 0; i < 40 && n < 10; i++)          // By their order in OAM: the first is in front.
        {
            const uint8_t *o = &oam[i * 4];
            int            row = ly - (o[0] - 16), sx = o[1] - 8;
            if (row < 0 || row >= h)
                continue;
            n++;
            if (o[3] & 0x40)
                row = h - 1 - row;
            const uint8_t *t = &vram[((o[3] & 8) ? 0x2000 : 0) + (h == 16 ? (o[2] & 0xFE) : o[2]) * 16 + row * 2];
            for (int px = 0; px < 8; px++)
            {
                int x = sx + px;
                if (x < 0 || x >= 160 || done[x])
                    continue;
                int     bit = (o[3] & 0x20) ? px : 7 - px;
                uint8_t v = (uint8_t)(((t[0] >> bit) & 1) | (((t[1] >> bit) & 1) << 1));
                if (v == 0)
                    continue;
                done[x] = 1;
                if (!((lcdc & 1) && col[x] != 0 && ((att[x] & 0x80) || (o[3] & 0x80))))
                    out[x] = (uint8_t)(32 + (o[3] & 7) * 4 + v);
            }
        }
    }
    memcpy(&picBuf[GB_Y0 + ly][GB_X0], out, 160);

    t_PicLine *l = &picLine[GB_Y0 + ly];
    l->on = true;
    if (win && wx <= 0)
    {
        l->hs = (uint8_t)(-(GB_X0 + wx));
        l->v  = (int16_t)wl;
    }
    else
    {
        l->hs = (uint8_t)(scx - GB_X0);
        l->v  = (int16_t)y;
    }
    lineDone[ly] = true;
}

static void __func_in_RAM(drawLine)(int ly)
{
    if (cgb)
    {
        drawLineCgb(ly);
        return;
    }
    uint8_t  lcdc = io[0x40], raw[160], out[160], done[160];
    int      scx = io[0x43], scy = io[0x42], wx = io[0x4B] - 7, wy = io[0x4A];
    bool     win = (lcdc & 0x21) == 0x21 && ly >= wy && wx < 160;
    int      bgEnd = win ? (wx < 0 ? 0 : wx) : 160, wl = 0;

    memset(raw, 0, sizeof(raw));
    if (lcdc & 1)
    {
        int            y = (scy + ly) & 255, col = scx >> 3;
        const uint8_t *map = &vram[((lcdc & 8) ? 0x1C00 : 0x1800) + (y >> 3) * 32];
        for (int x = -(scx & 7); x < bgEnd; x += 8, col = (col + 1) & 31)
            put8(raw, x, tileRow(lcdc, map[col], y & 7), bgEnd);
    }
    if (win)
    {
        wl = winLine++;
        const uint8_t *map = &vram[((lcdc & 0x40) ? 0x1C00 : 0x1800) + (wl >> 3) * 32];
        for (int x = wx, col = 0; x < 160; x += 8, col++)
            put8(raw, x, tileRow(lcdc, map[col], wl & 7), 160);
    }
    uint8_t bgp = io[0x47];
    for (int x = 0; x < 160; x++)
        out[x] = (bgp >> (raw[x] * 2)) & 3;

    if (lcdc & 2)
    {
        int     h = (lcdc & 4) ? 16 : 8, n = 0;
        uint8_t sel[10];
        for (int i = 0; i < 40 && n < 10; i++)
        {
            int y = oam[i * 4] - 16;
            if (ly >= y && ly < y + h)
            {
                int k = n++;                            // By X, then by number: who is in front.
                while (k > 0 && oam[sel[k - 1] * 4 + 1] > oam[i * 4 + 1])
                {
                    sel[k] = sel[k - 1];
                    k--;
                }
                sel[k] = (uint8_t)i;
            }
        }
        memset(done, 0, sizeof(done));
        for (int k = 0; k < n; k++)
        {
            const uint8_t *o = &oam[sel[k] * 4];
            int            row = ly - (o[0] - 16), sx = o[1] - 8;
            if (o[3] & 0x40)
                row = h - 1 - row;
            const uint8_t *t = &vram[(h == 16 ? (o[2] & 0xFE) : o[2]) * 16 + row * 2];
            uint8_t        pal = io[(o[3] & 0x10) ? 0x49 : 0x48];
            for (int px = 0; px < 8; px++)
            {
                int x = sx + px;
                if (x < 0 || x >= 160 || done[x])
                    continue;
                int     bit = (o[3] & 0x20) ? px : 7 - px;
                uint8_t c = (uint8_t)(((t[0] >> bit) & 1) | (((t[1] >> bit) & 1) << 1));
                if (c == 0)
                    continue;
                done[x] = 1;
                if (!(o[3] & 0x80) || raw[x] == 0)
                    out[x] = (pal >> (c * 2)) & 3;
            }
        }
    }
    uint8_t       *dst = &picBuf[GB_Y0 + ly][GB_X0];
    const uint8_t *at  = sgbAttr[ly >> 3];
    for (int x = 0; x < 160; x++)
        dst[x] = (uint8_t)((at[x >> 3] << 2) | out[x]);

    // Where its tiles are: those of the background, or of the window if it is all. Those of the screen if
    // the Super Game Boy's colours differ by cells.
    t_PicLine *l = &picLine[GB_Y0 + ly];
    l->on = sgbFlat;
    if (win && wx <= 0)
    {
        l->hs = (uint8_t)(-(GB_X0 + wx));
        l->v  = (int16_t)wl;
    }
    else
    {
        l->hs = (uint8_t)(scx - GB_X0);
        l->v  = (int16_t)((scy + ly) & 255);
    }
    lineDone[ly] = true;
}

static void __func_in_RAM(ppuEvent)(void)
{
    if (!(io[0x40] & 0x80))
    {
        ppuAt += GB_DOTS;
        return;
    }
    switch (ppuStage)
    {
        case 0:                                         // The line starts.
            ppuLineAt = ppuAt;
            io[0x44]  = (uint8_t)ppuLine;
            if (ppuLine == 0)
            {
                winLine = 0;
                sgbTrnArmed = sgbTrn != 0;
            }
            if (ppuLine < 144)
            {
                setMode(2);
                ppuStage = 1;
                ppuAt   += 80;
            }
            else
            {
                if (ppuLine == 144)
                {
                    setMode(1);
                    io[0x0F] |= 1;
                    if (sgbTrnArmed)
                        sgbTransfer();
                }
                ppuStage = 3;
                ppuAt   += GB_DOTS;
            }
            statCheck();
            break;
        case 1:
            setMode(3);
            drawLine(ppuLine);
            ppuStage = 2;
            ppuAt   += 172;
            break;
        case 2:
            setMode(0);
            statCheck();
            if (hdmaOn)                                 // 16 bytes at each HBlank.
            {
                hdmaBlock();
                hdmaOn   = hdmaLeft > 0;
                io[0x55] = hdmaOn ? (uint8_t)((hdmaLeft - 1) & 0x7F) : 0xFF;
            }
            ppuStage = 3;
            ppuAt   += GB_DOTS - 80 - 172;
            break;
        default:                                        // The line ends, the next starts.
            ppuLine  = ppuLine == GB_LINES - 1 ? 0 : ppuLine + 1;
            ppuStage = 0;
            ppuEvent();
            break;
    }
}

static void __func_in_RAM(lcdcWrite)(uint8_t v)
{
    bool was = (io[0x40] & 0x80) != 0, now = (v & 0x80) != 0;

    io[0x40] = v;
    if (was && !now)
    {
        io[0x44] = 0;
        setMode(0);
        statLine = false;
    }
    else if (!was && now)
    {
        ppuLine  = 0;
        ppuStage = 0;
        ppuAt    = gClk;
    }
}

// ---------------------------------------------------------------------------
// Super Game Boy
// ---------------------------------------------------------------------------
#define BGR(r, g, b)    ((uint16_t)((r) | ((g) << 5) | ((b) << 10)))

static inline uint16_t sgbRgb(uint16_t c)
{
    return (uint16_t)((((c >> 1) & 15) << 8) | (((c >> 6) & 15) << 4) | ((c >> 11) & 15));
}

static void sgbFlatCheck(void)
{
    const uint8_t *a = &sgbAttr[0][0];
    sgbFlat = true;
    for (int i = 1; i < 18 * 20 && sgbFlat; i++)
        sgbFlat = a[i] == a[0];
}

static void sgbFile(int f)
{
    for (int i = 0; i < 360; i++)
        sgbAttr[i / 20][i % 20] = (uint8_t)((sgbFiles[f][i >> 2] >> (6 - (i & 3) * 2)) & 3);
    sgbFlatCheck();
}

// PAL01 and the like: colour 0 for all, 1-3 of two.
static void sgbPalPair(int a, int b, const uint8_t *d)
{
    uint16_t c0 = (uint16_t)(d[0] | (d[1] << 8));
    for (int i = 0; i < 4; i++)
        sgbCol[i][0] = c0;
    for (int k = 1; k < 4; k++)
    {
        sgbCol[a][k] = (uint16_t)(d[k * 2] | (d[k * 2 + 1] << 8));
        sgbCol[b][k] = (uint16_t)(d[6 + k * 2] | (d[6 + k * 2 + 1] << 8));
    }
}

static void sgbDo(void)
{
    const uint8_t *c = sgbCmd;
    int            len = ((c[0] & 7) ? (c[0] & 7) : 1) * 16;

    switch (c[0] >> 3)
    {
        case 0x00: sgbPalPair(0, 1, c + 1); break;
        case 0x01: sgbPalPair(2, 3, c + 1); break;
        case 0x02: sgbPalPair(0, 3, c + 1); break;
        case 0x03: sgbPalPair(1, 2, c + 1); break;
        case 0x04:                                      // ATTR_BLK: inside, the line, outside.
            for (int i = 0; i < c[1] && 2 + i * 6 + 6 <= len; i++)
            {
                const uint8_t *b = c + 2 + i * 6;
                int            on = b[0] & 7, pi = b[1] & 3, pl = (b[1] >> 2) & 3, po = (b[1] >> 4) & 3;
                if (on == 1)
                {
                    on |= 2;
                    pl  = pi;
                }
                else if (on == 4)
                {
                    on |= 2;
                    pl  = po;
                }
                for (int y = 0; y < 18; y++)
                {
                    for (int x = 0; x < 20; x++)
                    {
                        bool in  = x > b[2] && x < b[4] && y > b[3] && y < b[5];
                        bool out = x < b[2] || x > b[4] || y < b[3] || y > b[5];
                        if (in && (on & 1))
                            sgbAttr[y][x] = (uint8_t)pi;
                        else if (out && (on & 4))
                            sgbAttr[y][x] = (uint8_t)po;
                        else if (!in && !out && (on & 2))
                            sgbAttr[y][x] = (uint8_t)pl;
                    }
                }
            }
            sgbFlatCheck();
            break;
        case 0x05:                                      // ATTR_LIN: rows and columns.
            for (int i = 0; i < c[1] && 2 + i < len; i++)
            {
                uint8_t v = c[2 + i], n = v & 31, pal = (v >> 5) & 3;
                for (int k = 0; k < 20; k++)
                {
                    if ((v & 0x80) && n < 18)
                        sgbAttr[n][k] = pal;
                    else if (!(v & 0x80) && n < 20 && k < 18)
                        sgbAttr[k][n] = pal;
                }
            }
            sgbFlatCheck();
            break;
        case 0x06:                                      // ATTR_DIV: before, on and after a row or column.
            for (int y = 0; y < 18; y++)
            {
                for (int x = 0; x < 20; x++)
                {
                    int k = (c[1] & 0x40) ? y : x;
                    sgbAttr[y][x] = (uint8_t)(k < c[2] ? (c[1] >> 2) & 3 : k == c[2] ? (c[1] >> 4) & 3 : c[1] & 3);
                }
            }
            sgbFlatCheck();
            break;
        case 0x07:                                      // ATTR_CHR: cell by cell.
        {
            int x = c[1], y = c[2], n = c[3] | (c[4] << 8);
            for (int i = 0; i < n && 6 + (i >> 2) < len; i++)
            {
                if (x < 20 && y < 18)
                    sgbAttr[y][x] = (uint8_t)((c[6 + (i >> 2)] >> (6 - (i & 3) * 2)) & 3);
                if (c[5] == 0 && ++x >= 20)
                {
                    x = 0;
                    y = y + 1 >= 18 ? 0 : y + 1;
                }
                else if (c[5] != 0 && ++y >= 18)
                {
                    y = 0;
                    x = x + 1 >= 20 ? 0 : x + 1;
                }
            }
            sgbFlatCheck();
            break;
        }
        case 0x0A:                                      // PAL_SET: four of PAL_TRN's.
            for (int i = 0; i < 4; i++)
                memcpy(sgbCol[i], sgbSys[(c[1 + i * 2] | (c[2 + i * 2] << 8)) & 511], sizeof(sgbCol[i]));
            for (int i = 1; i < 4; i++)
                sgbCol[i][0] = sgbCol[0][0];
            if ((c[9] & 0x80) && (c[9] & 63) < 45)
                sgbFile(c[9] & 63);
            if (c[9] & 0x40)
                sgbMask = 0;
            break;
        case 0x0B:                                      // PAL_TRN, CHR_TRN, PCT_TRN, ATTR_TRN.
        case 0x13:
        case 0x14:
        case 0x15:
            sgbTrn      = c[0] >> 3;
            sgbTrnArg   = c[1];
            sgbTrnArmed = false;
            break;
        case 0x11:                                      // MLT_REQ.
            sgbPlayers = (c[1] & 3) == 1 ? 2 : (c[1] & 3) == 3 ? 4 : 1;
            sgbPlayer  = 0;
            break;
        case 0x16:                                      // ATTR_SET.
            if ((c[1] & 63) < 45)
                sgbFile(c[1] & 63);
            if (c[1] & 0x40)
                sgbMask = 0;
            break;
        case 0x17:                                      // MASK_EN.
            sgbMask = c[1] & 3;
            break;
        default:                                        // Sounds, the SNES's code, its own icon.
            break;
    }
}

// P1 written. 00: a packet starts. 20: a 0, 10: a 1, each followed by 30. 128 bits and a 0. As SameBoy has it.
static void sgbWrite(uint8_t v)
{
    int size = ((sgbCmd[0] & 7) ? (sgbCmd[0] & 7) : 1) * 128;

    if ((v & 0x20) && !(io[0] & 0x20) && sgbPlayers > 1)       // P15 back up: the next pad.
        sgbPlayer = (uint8_t)((sgbPlayer + 1) & (sgbPlayers - 1));
    switch ((v >> 4) & 3)
    {
        case 3:
            sgbPulse = true;
            break;
        case 0:
            if (!sgbPulse)
                return;
            sgbReady = true;
            sgbPulse = false;
            if ((sgbBits & 127) != 0 || sgbBits == 0 || sgbStop)
            {
                sgbBits = 0;
                sgbStop = false;
                memset(sgbCmd, 0, sizeof(sgbCmd));
            }
            break;
        case 2:
        case 1:
            if (!sgbPulse || !sgbReady)
                return;
            sgbPulse = false;
            if (sgbStop)
            {
                if (((v >> 4) & 3) == 2 && sgbBits == size)
                {
                    sgbDo();
                    sgbBits = 0;
                    memset(sgbCmd, 0, sizeof(sgbCmd));
                }
                else if (((v >> 4) & 3) == 1)           // Not a stop bit: gone wrong.
                {
                    sgbBits = 0;
                    memset(sgbCmd, 0, sizeof(sgbCmd));
                }
                sgbReady = sgbStop = false;
            }
            else if (sgbBits < (int)sizeof(sgbCmd) * 8)
            {
                if (((v >> 4) & 3) == 1)
                    sgbCmd[sgbBits >> 3] |= (uint8_t)(1 << (sgbBits & 7));
                if ((++sgbBits & 127) == 0)
                    sgbStop = true;
            }
            break;
    }
}

// 4K from the screen, as the Super Game Boy has it: its first 256 tiles, row by row, 20 to a row.
static void sgbGet(uint8_t *dst, int from, int n)
{
    for (int i = from; i < from + n; i++)
    {
        int            tile = i >> 4, row = (i >> 1) & 7, plane = i & 1;
        const uint8_t *src = &picBuf[GB_Y0 + (tile / 20) * 8 + row][GB_X0 + (tile % 20) * 8];
        uint8_t        b = 0;
        for (int k = 0; k < 8; k++)
            b = (uint8_t)((b << 1) | ((src[k] >> plane) & 1));
        *dst++ = b;
    }
}

static void sgbTransfer(void)
{
    switch (sgbTrn)
    {
        case 0x0B:
            sgbGet((uint8_t *)sgbSys, 0, sizeof(sgbSys));
            break;
        case 0x13:
            if (!(sgbTrnArg & 2))                       // Not the sprites'.
                sgbGet(sgbTiles[(sgbTrnArg & 1) * 128], 0, 128 * 32);
            sgbBorderNew = true;
            break;
        case 0x14:
            sgbGet((uint8_t *)sgbMap, 0, sizeof(sgbMap));
            sgbGet((uint8_t *)sgbBorderCol, 0x800, sizeof(sgbBorderCol));
            sgbBorder = sgbBorderNew = true;
            break;
        case 0x15:
            sgbGet(&sgbFiles[0][0], 0, sizeof(sgbFiles));
            break;
    }
    sgbTrn      = 0;
    sgbTrnArmed = false;
}

// The border, 256x224 with the screen at 48,40, into the picture; the eight rows above and below as colour 0.
static void sgbDrawBorder(void)
{
    for (int y = 0; y < PIC_LINES; y++)
    {
        int by = y - (GB_Y0 - 40);
        for (int x = 0; x < 256; x++)
        {
            if (y >= GB_Y0 && y < GB_Y0 + 144 && x >= GB_X0 && x < GB_X0 + 160)
            {
                x = GB_X0 + 159;
                continue;
            }
            uint8_t pix = GB_BORDER;
            if (sgbBorder && by >= 0 && by < 224)
            {
                uint16_t       e = sgbMap[by >> 3][x >> 3];
                const uint8_t *t = sgbTiles[e & 255];
                int            row = (e & 0x8000) ? 7 - (by & 7) : by & 7, bit = (e & 0x4000) ? x & 7 : 7 - (x & 7);
                int            c = ((t[row * 2] >> bit) & 1) | (((t[row * 2 + 1] >> bit) & 1) << 1) |
                                   (((t[16 + row * 2] >> bit) & 1) << 2) | (((t[17 + row * 2] >> bit) & 1) << 3);
                if (c != 0)
                    pix = (uint8_t)(16 + ((e >> 10) & 3) * 16 + c);
            }
            picBuf[y][x] = pix;
        }
    }
}

static void sgbStart(const uint8_t *cart)
{
    static const uint16_t first[4] = { BGR(31, 29, 25), BGR(27, 18, 9), BGR(21, 5, 4), BGR(6, 3, 10) };

    sgbOn = cart[0x146] == 0x03 && cart[0x14B] == 0x33;
    memset(sgbCmd, 0, sizeof(sgbCmd));
    sgbBits    = 0;
    sgbPulse   = true;
    sgbReady   = sgbStop = false;
    sgbPlayers = 1;
    sgbPlayer  = 0;
    for (int i = 0; i < 4; i++)
        memcpy(sgbCol[i], first, sizeof(first));
    memset(sgbBorderCol, 0, sizeof(sgbBorderCol));
    memset(sgbAttr, 0, sizeof(sgbAttr));
    sgbFlat     = true;
    sgbMask     = 0;
    sgbTrn      = 0;
    sgbTrnArmed = false;
    sgbBorder   = sgbBorderNew = false;
    memset(sgbSys, 0, sizeof(sgbSys));
    memset(sgbFiles, 0, sizeof(sgbFiles));
    memset(sgbTiles, 0, sizeof(sgbTiles));
    memset(sgbMap, 0, sizeof(sgbMap));
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
static const uint8_t apuAy[16] = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 14, 14, 14, 14, 15, 15, 15 };     // Its volumes are linear.

static inline uint16_t chFreq(int i)
{
    return (uint16_t)(io[0x13 + i * 5] | ((io[0x14 + i * 5] & 7) << 8));
}

static inline uint8_t chEnvReg(int i)
{
    return io[i == 0 ? 0x12 : i == 1 ? 0x17 : 0x21];
}

static int __func_in_RAM(sweepNext)(void)
{
    int d = swShadow >> (io[0x10] & 7);
    int f = (io[0x10] & 8) ? swShadow - d : swShadow + d;
    if (f > 2047)
        chOn[0] = false;
    return f;
}

static void __func_in_RAM(trigger)(int i)
{
    uint8_t env = i == 2 ? 0 : chEnvReg(i);

    chOn[i] = i == 2 ? (io[0x1A] & 0x80) != 0 : (env & 0xF8) != 0;
    if (chLen[i] == 0)
        chLen[i] = i == 2 ? 256 : 64;
    chVol[i]  = env >> 4;
    chEnvT[i] = env & 7;
    if (i == 0)
    {
        swShadow = chFreq(0);
        swT      = (io[0x10] >> 4) & 7 ? (io[0x10] >> 4) & 7 : 8;
        swOn     = (io[0x10] & 0x77) != 0;
        if (io[0x10] & 7)
            (void)sweepNext();
    }
}

static void __func_in_RAM(apuWrite)(int r, uint8_t v)
{
    if (!(io[0x26] & 0x80) && r != 0x26 && r < 0x30)
        return;
    if (r >= 0x30)
    {
        io[r]   = v;
        waveNew = true;
        return;
    }
    io[r] = v;
    switch (r)
    {
        case 0x11: chLen[0] = (uint16_t)(64 - (v & 63)); break;
        case 0x16: chLen[1] = (uint16_t)(64 - (v & 63)); break;
        case 0x1B: chLen[2] = (uint16_t)(256 - v); break;
        case 0x20: chLen[3] = (uint16_t)(64 - (v & 63)); break;
        case 0x12: if ((v & 0xF8) == 0) chOn[0] = false; break;
        case 0x17: if ((v & 0xF8) == 0) chOn[1] = false; break;
        case 0x21: if ((v & 0xF8) == 0) chOn[3] = false; break;
        case 0x1A: if (!(v & 0x80)) chOn[2] = false; break;
        case 0x14: if (v & 0x80) trigger(0); break;
        case 0x19: if (v & 0x80) trigger(1); break;
        case 0x1E: if (v & 0x80) trigger(2); break;
        case 0x23: if (v & 0x80) trigger(3); break;
        case 0x26:
            if (!(v & 0x80))
            {
                memset(&io[0x10], 0, 0x16);
                memset(chOn, 0, sizeof(chOn));
            }
            io[0x26] = v & 0x80;
            break;
        default:
            break;
    }
    apuDirty = true;
}

// 512 times a second.
static void __func_in_RAM(apuStep)(void)
{
    int step = apuSeq++ & 7;

    if (!(step & 1))
    {
        for (int i = 0; i < 4; i++)
        {
            if ((io[i == 3 ? 0x23 : 0x14 + i * 5] & 0x40) && chLen[i] != 0 && --chLen[i] == 0)
                chOn[i] = false;
        }
    }
    if ((step == 2 || step == 6) && --swT == 0)
    {
        int period = (io[0x10] >> 4) & 7;
        swT = period ? (uint8_t)period : 8;
        if (swOn && period)
        {
            int f = sweepNext();
            if (f <= 2047 && (io[0x10] & 7))
            {
                swShadow = (uint16_t)f;
                io[0x13] = (uint8_t)f;
                io[0x14] = (uint8_t)((io[0x14] & ~7) | (f >> 8));
                (void)sweepNext();
            }
        }
    }
    if (step == 7)
    {
        for (int i = 0; i < 4; i++)
        {
            if (i == 2)
                continue;
            uint8_t env = chEnvReg(i);
            if ((env & 7) && --chEnvT[i] == 0)
            {
                chEnvT[i] = env & 7;
                if ((env & 8) && chVol[i] < 15)
                    chVol[i]++;
                else if (!(env & 8) && chVol[i] > 0)
                    chVol[i]--;
            }
        }
    }
    apuDirty = true;
}

static void __func_in_RAM(apuShow)(t_Z80CPU *cpu)
{
    uint16_t period[3];
    uint8_t  level[3], mixer = 0x3F, noise = 0xFF;
    int      master = ((io[0x24] >> 4) & 7) > (io[0x24] & 7) ? (io[0x24] >> 4) & 7 : io[0x24] & 7;
    int      vol[4];

    if (waveNew)
    {
        uint8_t lo = 15, hi = 0;
        for (int i = 0; i < 32; i++)
        {
            uint8_t s = (uint8_t)((io[0x30 + i / 2] >> ((i & 1) ? 0 : 4)) & 15);
            lo = s < lo ? s : lo;
            hi = s > hi ? s : hi;
        }
        waveAmp = (uint8_t)(hi - lo);
        waveNew = false;
    }
    for (int i = 0; i < 4; i++)
    {
        int v = i == 2 ? ((io[0x1C] >> 5) & 3 ? waveAmp >> (((io[0x1C] >> 5) & 3) - 1) : 0) : chVol[i];
        if (!chOn[i] || !(io[0x26] & 0x80) || !((io[0x25] >> i) & 0x11))
            v = 0;
        vol[i] = v * (master + 1) / 8;
    }
    for (int i = 0; i < 3; i++)
    {
        uint32_t p = (2048u - chFreq(i)) * (i == 2 ? 1748u : 874u) / 1024;      // The AY's clock is 1.79 MHz.
        period[i] = p == 0 ? 1 : p > 4095 ? 4095 : (uint16_t)p;
        level[i]  = apuAy[vol[i]];
        if (period[i] < 8)                              // Too high to hear.
            level[i] = 0;
        if (level[i] != 0)
            mixer &= (uint8_t)~(1 << i);
    }
    if (vol[3] != 0)
    {
        int      c = 0, r = io[0x22] & 7, s = io[0x22] >> 4;
        uint32_t n = ((r ? r * 16u : 8u) << s) * 27u / 1024;    // Clocks of the Game Boy's between steps, as the AY's.
        for (int i = 1; i < 3; i++)
        {
            if (level[i] < level[c])
                c = i;
        }
        noise  = n < 1 ? 1 : n > 31 ? 31 : (uint8_t)n;
        mixer &= (uint8_t)~(8 << c);
        if (apuAy[vol[3]] > level[c])
            level[c] = apuAy[vol[3]];
    }
    for (int i = 0; i < 3; i++)
    {
        if (level[i] != 0)
        {
            NabuConsole_Psg(cpu, (uint8_t)(i * 2), (uint8_t)period[i]);
            NabuConsole_Psg(cpu, (uint8_t)(i * 2 + 1), (uint8_t)(period[i] >> 8));
        }
    }
    if (noise != 0xFF)
        NabuConsole_Psg(cpu, 6, noise);
    NabuConsole_Psg(cpu, 7, (uint8_t)(0x40 | mixer));   // The NABU's directions: A out, B in.
    for (int i = 0; i < 3; i++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + i), level[i]);
}

// ---------------------------------------------------------------------------
// I/O
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(padNow)(void)
{
    uint8_t p = sgbPlayer < 2 ? NabuConsole_NesPad(sgbPlayer) : 0, v = 0;     // A B select start up down left right.

    if (!(io[0] & 0x10))
        v |= (uint8_t)(((p >> 7) & 1) | ((p >> 5) & 2) | ((p >> 2) & 4) | ((p >> 2) & 8));     // Right left up down.
    if (!(io[0] & 0x20))
        v |= p & 15;
    return v;
}

static const uint8_t ioOr[0x30] = {
    0xC0, 0x00, 0x7E, 0xFF, 0x00, 0x00, 0x00, 0xF8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xE0,
    0x80, 0x3F, 0x00, 0xFF, 0xBF, 0xFF, 0x3F, 0x00, 0xFF, 0xBF, 0x7F, 0xFF, 0x9F, 0xFF, 0xBF, 0xFF,
    0xFF, 0x00, 0x00, 0xBF, 0x00, 0x00, 0x70, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

static uint8_t __func_in_RAM(ioRead)(uint16_t a)
{
    if (a < 0xC000)
        return a >= 0xA000 ? cramRead(a) : 0xFF;
    if (a < 0xFE00)
        return (a & 0x1000) ? gRd[13][a & 0xFFF] : wram[a & 0xFFF];
    if (a < 0xFEA0)
        return oam[a - 0xFE00];
    if (a < 0xFF00)
        return 0;
    if (a == 0xFFFF)
        return gIE;
    if (a >= 0xFF80)
        return hram[a & 0x7F];

    int r = a & 0x7F;
    if (cgb && r >= 0x4D)
    {
        int v = cgbIoRead(r);
        if (v >= 0)
            return (uint8_t)v;
    }
    switch (r)
    {
        case 0x00:
            if ((io[0] & 0x30) == 0x30 && sgbPlayers > 1)  // Which pad it is.
                return (uint8_t)(0xFF - sgbPlayer);
            return (uint8_t)(0xC0 | (io[0] & 0x30) | (~padNow() & 15));
        case 0x04:
            return (uint8_t)(div16 >> 8);
        case 0x26:
        {
            uint8_t v = (uint8_t)(io[0x26] | 0x70);
            for (int i = 0; i < 4; i++)
                v |= (uint8_t)(chOn[i] << i);
            return v;
        }
        case 0x41:
            return (uint8_t)(io[0x41] | 0x80);
        case 0x46:
        case 0x47:
        case 0x48:
        case 0x49:
        case 0x4A:
        case 0x4B:
        case 0x40:
        case 0x42:
        case 0x43:
        case 0x44:
        case 0x45:
            return io[r];
        default:
            if (r < 0x30)
                return (uint8_t)(io[r] | ioOr[r]);
            if (r < 0x40)
                return io[r];
            return 0xFF;
    }
}

static void __func_in_RAM(ioWrite)(uint16_t a, uint8_t v)
{
    if (a < 0x8000)
    {
        mbcWrite(a, v);
        return;
    }
    if (a < 0xC000)
    {
        if (a >= 0xA000)
            cramWrite(a, v);
        return;
    }
    if (a < 0xFE00)
    {
        if (a & 0x1000)
            gWr[13][a & 0xFFF] = v;
        else
            wram[a & 0xFFF] = v;
        return;
    }
    if (a < 0xFEA0)
    {
        oam[a - 0xFE00] = v;
        return;
    }
    if (a < 0xFF00)
        return;
    if (a == 0xFFFF)
    {
        gIE = v;
        return;
    }
    if (a >= 0xFF80)
    {
        hram[a & 0x7F] = v;
        return;
    }

    int r = a & 0x7F;
    if (cgb && r >= 0x4D && cgbIoWrite(r, v))
        return;
    switch (r)
    {
        case 0x00:
            if (sgbOn)
                sgbWrite(v);
            io[0] = v & 0x30;
            break;
        case 0x02:
            io[2] = v;
            if ((v & 0x81) == 0x81)                     // 8 bits at 8 kHz, to nobody.
            {
                serialOn = true;
                serialAt = gClk + 8 * 512;
            }
            break;
        case 0x04:
            div16 = 0;
            break;
        case 0x0F:
            io[0x0F] = v & 0x1F;
            break;
        case 0x40:
            lcdcWrite(v);
            break;
        case 0x41:
            io[0x41] = (uint8_t)((io[0x41] & 7) | (v & 0x78));
            if (io[0x40] & 0x80)
                statCheck();
            break;
        case 0x44:
            break;
        case 0x45:
            io[0x45] = v;
            if (io[0x40] & 0x80)
                statCheck();
            break;
        case 0x46:
            io[0x46] = v;
            for (int i = 0; i < 0xA0; i++)
                oam[i] = rd((uint16_t)((v << 8) | i));
            break;
        default:
            if (r >= 0x10 && r < 0x40)
                apuWrite(r, v);
            else
                io[r] = v;
            break;
    }
}

// ---------------------------------------------------------------------------
// Time: the timer, the sound's steps
// ---------------------------------------------------------------------------
static const uint8_t timerShift[4] = { 10, 4, 6, 8 };

static inline void tick(uint32_t n)
{
    uint32_t old = div16, now = old + n;

    gClk += dbl ? n >> 1 : n;                           // The CPU's clocks; in double speed, two to the LCD's one.
    div16 = (uint16_t)now;
    if (io[7] & 4)
    {
        int      s = timerShift[io[7] & 3];
        uint32_t c = (now >> s) - (old >> s);
        while (c-- > 0)
        {
            if (++io[5] == 0)
            {
                io[5]     = io[6];
                io[0x0F] |= 4;
            }
        }
    }
    int sh = dbl ? 14 : 13;
    for (uint32_t f = (now >> sh) - (old >> sh); f > 0; f--)
        apuStep();
}

// Clocks until the timer interrupts, at most limit.
static uint32_t __func_in_RAM(timerDue)(uint32_t limit)
{
    if (!(io[7] & 4))
        return limit;
    int      s = timerShift[io[7] & 3];
    uint32_t period = 1u << s, n = (period - (div16 & (period - 1))) + (255u - io[5]) * period;
    return n < limit ? n : limit;
}

// ---------------------------------------------------------------------------
// SM83
// ---------------------------------------------------------------------------
static inline uint16_t hl(void)
{
    return (uint16_t)((gR[4] << 8) | gR[5]);
}

static inline void setHl(uint16_t v)
{
    gR[4] = (uint8_t)(v >> 8);
    gR[5] = (uint8_t)v;
}

static inline uint8_t getR(int i)
{
    return i == 6 ? rd(hl()) : gR[i];
}

static inline void setR(int i, uint8_t v)
{
    if (i == 6)
        wr(hl(), v);
    else
        gR[i] = v;
}

// BC DE HL SP.
static inline uint16_t getRR(int i)
{
    return i == 3 ? gSP : (uint16_t)((gR[i * 2] << 8) | gR[i * 2 + 1]);
}

static inline void setRR(int i, uint16_t v)
{
    if (i == 3)
        gSP = v;
    else
    {
        gR[i * 2]     = (uint8_t)(v >> 8);
        gR[i * 2 + 1] = (uint8_t)v;
    }
}

static inline uint8_t fetch(void)
{
    return rd(gPC++);
}

static inline uint16_t fetch16(void)
{
    uint8_t l = fetch();
    return (uint16_t)(l | (fetch() << 8));
}

static inline void push(uint16_t v)
{
    gSP -= 2;
    wr(gSP, (uint8_t)v);
    wr((uint16_t)(gSP + 1), (uint8_t)(v >> 8));
}

static inline uint16_t pop(void)
{
    uint16_t v = (uint16_t)(rd(gSP) | (rd((uint16_t)(gSP + 1)) << 8));
    gSP += 2;
    return v;
}

static inline bool cond(int c)
{
    switch (c)
    {
        case 0:  return !(rF & FZ);
        case 1:  return (rF & FZ) != 0;
        case 2:  return !(rF & FC);
        default: return (rF & FC) != 0;
    }
}

static void __func_in_RAM(alu)(int op, uint8_t v)
{
    uint8_t  a = rA, c = (rF & FC) ? 1 : 0;
    unsigned r;

    switch (op)
    {
        case 0:
            r  = a + v;
            rF = (uint8_t)(((r & 0xFF) ? 0 : FZ) | (((a & 15) + (v & 15)) > 15 ? FH : 0) | (r > 0xFF ? FC : 0));
            rA = (uint8_t)r;
            break;
        case 1:
            r  = a + v + c;
            rF = (uint8_t)(((r & 0xFF) ? 0 : FZ) | (((a & 15) + (v & 15) + c) > 15 ? FH : 0) | (r > 0xFF ? FC : 0));
            rA = (uint8_t)r;
            break;
        case 2:
        case 7:
            r  = (unsigned)(a - v);
            rF = (uint8_t)(FN | ((r & 0xFF) ? 0 : FZ) | ((a & 15) < (v & 15) ? FH : 0) | (a < v ? FC : 0));
            if (op == 2)
                rA = (uint8_t)r;
            break;
        case 3:
            r  = (unsigned)(a - v - c);
            rF = (uint8_t)(FN | ((r & 0xFF) ? 0 : FZ) | ((a & 15) < (v & 15) + c ? FH : 0) | ((int)a - v - c < 0 ? FC : 0));
            rA = (uint8_t)r;
            break;
        case 4:
            rA &= v;
            rF  = (uint8_t)((rA ? 0 : FZ) | FH);
            break;
        case 5:
            rA ^= v;
            rF  = rA ? 0 : FZ;
            break;
        default:
            rA |= v;
            rF  = rA ? 0 : FZ;
            break;
    }
}

static int __func_in_RAM(cbOp)(void)
{
    uint8_t op = fetch(), v, c = 0;
    int     r = op & 7, b = (op >> 3) & 7;

    v = getR(r);
    switch (op >> 6)
    {
        case 0:
            switch (b)
            {
                case 0: c = v >> 7; v = (uint8_t)((v << 1) | c); break;
                case 1: c = v & 1; v = (uint8_t)((v >> 1) | (c << 7)); break;
                case 2: c = v >> 7; v = (uint8_t)((v << 1) | ((rF & FC) ? 1 : 0)); break;
                case 3: c = v & 1; v = (uint8_t)((v >> 1) | ((rF & FC) ? 0x80 : 0)); break;
                case 4: c = v >> 7; v = (uint8_t)(v << 1); break;
                case 5: c = v & 1; v = (uint8_t)((v & 0x80) | (v >> 1)); break;
                case 6: v = (uint8_t)((v << 4) | (v >> 4)); break;
                default: c = v & 1; v >>= 1; break;
            }
            rF = (uint8_t)((v ? 0 : FZ) | (c ? FC : 0));
            setR(r, v);
            return r == 6 ? 16 : 8;
        case 1:
            rF = (uint8_t)((rF & FC) | FH | (((v >> b) & 1) ? 0 : FZ));
            return r == 6 ? 12 : 8;
        case 2:
            setR(r, (uint8_t)(v & ~(1 << b)));
            return r == 6 ? 16 : 8;
        default:
            setR(r, (uint8_t)(v | (1 << b)));
            return r == 6 ? 16 : 8;
    }
}

// SP plus a signed byte, and the flags that ADD SP and LD HL,SP+ make of it.
static inline uint16_t spPlus(void)
{
    uint8_t e = fetch();

    rF = (uint8_t)((((gSP & 15) + (e & 15)) > 15 ? FH : 0) | (((gSP & 0xFF) + e) > 0xFF ? FC : 0));
    return (uint16_t)(gSP + (int8_t)e);
}

// One instruction. Its clocks.
static int __func_in_RAM(gbStep)(void)
{
    uint8_t op = rd(gPC);

    if (gHaltBug)
        gHaltBug = false;
    else
        gPC++;

    if ((op & 0xC0) == 0x40)
    {
        if (op == 0x76)                                 // HALT
        {
            if (gIme || gEi || !(gIE & io[0x0F] & 0x1F))
                gHalt = true;
            else
                gHaltBug = true;
            return 4;
        }
        int d = (op >> 3) & 7, s = op & 7;
        setR(d, getR(s));
        return d == 6 || s == 6 ? 8 : 4;
    }
    if ((op & 0xC0) == 0x80)
    {
        alu((op >> 3) & 7, getR(op & 7));
        return (op & 7) == 6 ? 8 : 4;
    }
    if (op < 0x40)
    {
        int r = (op >> 3) & 7, p = (op >> 4) & 3;
        switch (op & 7)
        {
            case 4:                                     // INC r
            {
                uint8_t v = (uint8_t)(getR(r) + 1);
                rF = (uint8_t)((rF & FC) | (v ? 0 : FZ) | ((v & 15) == 0 ? FH : 0));
                setR(r, v);
                return r == 6 ? 12 : 4;
            }
            case 5:                                     // DEC r
            {
                uint8_t v = (uint8_t)(getR(r) - 1);
                rF = (uint8_t)((rF & FC) | FN | (v ? 0 : FZ) | ((v & 15) == 15 ? FH : 0));
                setR(r, v);
                return r == 6 ? 12 : 4;
            }
            case 6:                                     // LD r,n
                setR(r, fetch());
                return r == 6 ? 12 : 8;
            case 3:                                     // INC rr, DEC rr
                setRR(p, (uint16_t)(getRR(p) + ((op & 8) ? -1 : 1)));
                return 8;
            case 1:
                if (op & 8)                             // ADD HL,rr
                {
                    uint32_t h = hl(), v = getRR(p), s = h + v;
                    rF = (uint8_t)((rF & FZ) | (((h & 0xFFF) + (v & 0xFFF)) > 0xFFF ? FH : 0) | (s > 0xFFFF ? FC : 0));
                    setHl((uint16_t)s);
                    return 8;
                }
                setRR(p, fetch16());                    // LD rr,nn
                return 12;
            case 2:
            {
                uint16_t a = p == 0 ? getRR(0) : p == 1 ? getRR(1) : hl();
                if (op & 8)
                    rA = rd(a);
                else
                    wr(a, rA);
                if (p == 2)
                    setHl((uint16_t)(a + 1));
                else if (p == 3)
                    setHl((uint16_t)(a - 1));
                return 8;
            }
            default:
                break;
        }
        switch (op)
        {
            case 0x00:
                return 4;
            case 0x07:
            {
                uint8_t c = rA >> 7;
                rA = (uint8_t)((rA << 1) | c);
                rF = c ? FC : 0;
                return 4;
            }
            case 0x0F:
            {
                uint8_t c = rA & 1;
                rA = (uint8_t)((rA >> 1) | (c << 7));
                rF = c ? FC : 0;
                return 4;
            }
            case 0x17:
            {
                uint8_t c = rA >> 7;
                rA = (uint8_t)((rA << 1) | ((rF & FC) ? 1 : 0));
                rF = c ? FC : 0;
                return 4;
            }
            case 0x1F:
            {
                uint8_t c = rA & 1;
                rA = (uint8_t)((rA >> 1) | ((rF & FC) ? 0x80 : 0));
                rF = c ? FC : 0;
                return 4;
            }
            case 0x08:
            {
                uint16_t a = fetch16();
                wr(a, (uint8_t)gSP);
                wr((uint16_t)(a + 1), (uint8_t)(gSP >> 8));
                return 20;
            }
            case 0x10:                                  // STOP: as NOP, but a Game Boy Color's change of speed.
                gPC++;
                if (cgb && (key1 & 1))
                {
                    dbl   = !dbl;
                    key1  = 0;
                    div16 = 0;
                }
                return 4;
            case 0x18:
            {
                int8_t e = (int8_t)fetch();
                gPC = (uint16_t)(gPC + e);
                return 12;
            }
            case 0x20:
            case 0x28:
            case 0x30:
            case 0x38:
            {
                int8_t e = (int8_t)fetch();
                if (!cond((op >> 3) & 3))
                    return 8;
                gPC = (uint16_t)(gPC + e);
                return 12;
            }
            case 0x27:                                  // DAA
            {
                int  a = rA;
                bool c = (rF & FC) != 0;
                if (!(rF & FN))
                {
                    if (c || a > 0x99)
                    {
                        a += 0x60;
                        c  = true;
                    }
                    if ((rF & FH) || (a & 15) > 9)
                        a += 6;
                }
                else
                {
                    if (c)
                        a -= 0x60;
                    if (rF & FH)
                        a -= 6;
                }
                rA = (uint8_t)a;
                rF = (uint8_t)((rF & FN) | (rA ? 0 : FZ) | (c ? FC : 0));
                return 4;
            }
            case 0x2F:
                rA  = (uint8_t)~rA;
                rF |= FN | FH;
                return 4;
            case 0x37:
                rF = (uint8_t)((rF & FZ) | FC);
                return 4;
            default:                                    // 0x3F CCF
                rF = (uint8_t)((rF & FZ) | ((rF & FC) ^ FC));
                return 4;
        }
    }

    // C0-FF
    switch (op & 7)
    {
        case 7:                                         // RST
            push(gPC);
            gPC = op & 0x38;
            return 16;
        case 6:                                         // ALU n
            alu((op >> 3) & 7, fetch());
            return 8;
        case 5:
            if (op & 8)
                break;
            push((op >> 4) == 0xF ? (uint16_t)((rA << 8) | rF) : getRR((op >> 4) & 3));
            return 16;
        case 1:
            if (op & 8)
                break;
            if ((op >> 4) == 0xF)
            {
                uint16_t v = pop();
                rA = (uint8_t)(v >> 8);
                rF = v & 0xF0;
            }
            else
                setRR((op >> 4) & 3, pop());
            return 12;
        default:
            break;
    }
    if (op < 0xE0)
    {
        switch (op & 7)
        {
            case 0:                                     // RET cc
                if (!cond((op >> 3) & 3))
                    return 8;
                gPC = pop();
                return 20;
            case 2:                                     // JP cc
            {
                uint16_t a = fetch16();
                if (!cond((op >> 3) & 3))
                    return 12;
                gPC = a;
                return 16;
            }
            case 4:                                     // CALL cc
            {
                if (op == 0xDC || op == 0xD4 || op == 0xCC || op == 0xC4)
                {
                    uint16_t a = fetch16();
                    if (!cond((op >> 3) & 3))
                        return 12;
                    push(gPC);
                    gPC = a;
                    return 24;
                }
                break;
            }
            default:
                break;
        }
    }
    switch (op)
    {
        case 0xC3:
            gPC = fetch16();
            return 16;
        case 0xC9:
            gPC = pop();
            return 16;
        case 0xD9:
            gPC  = pop();
            gIme = true;
            return 16;
        case 0xCB:
            return cbOp();
        case 0xCD:
        {
            uint16_t a = fetch16();
            push(gPC);
            gPC = a;
            return 24;
        }
        case 0xE0:
            wr((uint16_t)(0xFF00 | fetch()), rA);
            return 12;
        case 0xF0:
            rA = rd((uint16_t)(0xFF00 | fetch()));
            return 12;
        case 0xE2:
            wr((uint16_t)(0xFF00 | gR[1]), rA);
            return 8;
        case 0xF2:
            rA = rd((uint16_t)(0xFF00 | gR[1]));
            return 8;
        case 0xE8:
            gSP = spPlus();
            return 16;
        case 0xF8:
            setHl(spPlus());
            return 12;
        case 0xE9:
            gPC = hl();
            return 4;
        case 0xF9:
            gSP = hl();
            return 8;
        case 0xEA:
            wr(fetch16(), rA);
            return 16;
        case 0xFA:
            rA = rd(fetch16());
            return 16;
        case 0xF3:
            gIme = false;
            gEi  = 0;
            return 4;
        case 0xFB:
            gEi = 2;
            return 4;
        default:                                        // Not an instruction: the SM83 locks up.
            gPC--;
            return 4;
    }
}

// Up to that clock.
static void __func_in_RAM(gbRun)(uint32_t to)
{
    while ((int32_t)(gClk - to) < 0)
    {
        while ((int32_t)(gClk - ppuAt) >= 0)
            ppuEvent();
        if (serialOn && (int32_t)(gClk - serialAt) >= 0)
        {
            serialOn  = false;
            io[1]     = 0xFF;
            io[2]    &= 0x7F;
            io[0x0F] |= 8;
        }
        uint32_t lim = (int32_t)(ppuAt - to) < 0 ? ppuAt : to;
        if (serialOn && (int32_t)(serialAt - lim) < 0)
            lim = serialAt;
        while ((int32_t)(gClk - lim) < 0 && (int32_t)(gClk - ppuAt) < 0)     // The LCD may be turned on.
        {
            if (gEi && --gEi == 0)
                gIme = true;
            uint8_t pend = gIE & io[0x0F] & 0x1F;
            if (pend)
            {
                gHalt = false;
                if (gIme)
                {
                    int i = 0;
                    while (!((pend >> i) & 1))
                        i++;
                    io[0x0F] &= (uint8_t)~(1 << i);
                    gIme = false;
                    push(gPC);
                    gPC = (uint16_t)(0x40 + i * 8);
                    tick(20);
                    continue;
                }
            }
            if (gHalt)
            {
                uint32_t n = timerDue((lim - gClk) << (dbl ? 1 : 0));
                tick((n + 3) & ~3u);
                continue;
            }
            tick((uint32_t)gbStep() + hdmaStall);
            hdmaStall = 0;
        }
    }
}

// ---------------------------------------------------------------------------
// Saves: on the SD card. Only Core 0 may use it: a job for it, and wait.
// ---------------------------------------------------------------------------
typedef struct
{
    bool      write, ok, synced;
    uint8_t  *buf, *stamp;                                      // stamp: where the time goes, before it is written.
    uint32_t  len, id;
    int       got;
    uint64_t  now;
} t_GbJob;
static t_GbJob gbJob;

static void gbJobRun(void *ctx)
{
    t_GbJob *j = ctx;

    j->synced = false;
    if (gbRtc && !ESP_getTime(&j->now, &j->synced))
        j->synced = false;
    if (j->write)
    {
        if (j->stamp != NULL)
        {
            uint64_t t = j->synced ? j->now : 0;
            for (int i = 0; i < 8; i++)
                j->stamp[i] = (uint8_t)(t >> (i * 8));
        }
        j->ok = ESP_writeFile(gbSavePath, j->buf, (int)j->len);
    }
    else
    {
        j->got = ESP_readFileAt(gbSavePath, 0, j->buf, j->len);
        j->ok  = j->got > 0;
    }
    __dmb();
}

static bool gbJobDo(t_Z80CPU *cpu)
{
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &gbJob;
        msg.requestId = ++gbJob.id;
        msg.jobOp.fn  = gbJobRun;
        msg.jobOp.ctx = &gbJob;
        gbJob.ok      = false;
        __dmb();
        if (!queue_try_add(&cpu->requestQueue, &msg))
            continue;
        uint64_t until = time_us_64() + 4000000;
        while (time_us_64() < until)
        {
#ifdef NABU_HOST
            NabuHost_Core0();
#endif
            if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE)
            {
#ifndef NABU_HOST
                tight_loop_contents();
#endif
                continue;
            }
            queue_try_remove(&cpu->responseQueue, &msg);
            if (msg.context == &gbJob && msg.requestId == gbJob.id)
            {
                __dmb();
                return gbJob.ok;
            }
        }
    }
    return false;
}

static uint32_t gbHash(void)
{
    uint32_t h = 2166136261u ^ rtcSets;
    for (uint32_t i = 0; i < cramSize; i++)
        h = (h ^ cram[i]) * 16777619u;
    return h;
}

static inline uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// The clock, on by so many seconds.
static void rtcAdd(uint64_t secs)
{
    if (rtc[4] & 0x40)
        return;
    uint64_t days = (uint64_t)(rtc[3] | ((rtc[4] & 1) << 8));
    uint64_t t    = rtc[0] + rtc[1] * 60ull + rtc[2] * 3600ull + days * 86400ull + secs;
    rtc[0] = (uint8_t)(t % 60);
    rtc[1] = (uint8_t)(t / 60 % 60);
    rtc[2] = (uint8_t)(t / 3600 % 24);
    days   = t / 86400;
    if (days > 511)
        rtc[4] |= 0x80;
    rtc[3] = (uint8_t)days;
    rtc[4] = (uint8_t)((rtc[4] & 0xFE) | ((days >> 8) & 1));
}

// The RAM, then the clock: five registers, five latched, four bytes each, and when (BGB's and VBA's).
static void gbLoad(t_Z80CPU *cpu)
{
    gbJob.write = false;
    gbJob.buf   = cram;
    gbJob.stamp = NULL;
    gbJob.len   = cramSize + (gbRtc ? 48 : 0);
    if (!gbJobDo(cpu))
    {
        debugf("NabuGb: no %s\r\n", gbSavePath);
        return;
    }
    uint8_t *f = cram + cramSize;
    if (gbRtc && gbJob.got >= (int)cramSize + 44)
    {
        for (int i = 0; i < 5; i++)
        {
            rtc[i]      = (uint8_t)le32(f + i * 4);
            rtcLatch[i] = (uint8_t)le32(f + 20 + i * 4);
        }
        uint64_t then = le32(f + 40) | (gbJob.got >= (int)cramSize + 48 ? (uint64_t)le32(f + 44) << 32 : 0);
        if (gbJob.synced && then != 0 && gbJob.now > then)
            rtcAdd(gbJob.now - then);
    }
    memset(f, 0, 48);
    debugf("NabuGb: %s, %d bytes\r\n", gbSavePath, gbJob.got);
}

static bool gbSave(t_Z80CPU *cpu)
{
    uint8_t *f = cram + cramSize;

    if (gbRtc)
    {
        for (int i = 0; i < 5; i++)
        {
            for (int k = 0; k < 4; k++)
            {
                f[i * 4 + k]      = (uint8_t)(k == 0 ? rtc[i] : 0);
                f[20 + i * 4 + k] = (uint8_t)(k == 0 ? rtcLatch[i] : 0);
            }
        }
    }
    gbJob.write = true;
    gbJob.buf   = cram;
    gbJob.stamp = gbRtc ? f + 40 : NULL;
    gbJob.len   = cramSize + (gbRtc ? 48 : 0);
    bool ok = gbJobDo(cpu);
    debugf("NabuGb: %s %s\r\n", ok ? "saved" : "could not save", gbSavePath);
    return ok;
}

// Once a frame: written if the game has turned its RAM off since it changed, or if it changed and then did not.
static void gbSaveCheck(t_Z80CPU *cpu)
{
    if (!gbBattery || gbSavePath[0] == 0 || (!ramOff && ++saveWait < 120))
        return;
    saveWait = 0;
    uint32_t h = gbHash();
    if (h != saveHash && (ramOff || h == lastHash))
    {
        (void)gbSave(cpu);
        saveHash = h;                                   // Not again and again if the card will not have it.
    }
    lastHash = h;
    ramOff   = false;
}

// ---------------------------------------------------------------------------
// The F18A's lines
// ---------------------------------------------------------------------------
static void __func_in_RAM(gbFrame)(t_Z80CPU *cpu)
{
    const uint16_t *pal = grey ? gbGrey : gbGreen;
    uint16_t        want[PIC_COLOURS];

    if (cgb)                                            // Its palettes, as they are now.
    {
        for (int i = 0; i < 32; i++)
        {
            want[i]      = sgbRgb((uint16_t)(cgbBg[i * 2] | (cgbBg[i * 2 + 1] << 8)));
            want[32 + i] = sgbRgb((uint16_t)(cgbOb[i * 2] | (cgbOb[i * 2 + 1] << 8)));
        }
        for (int i = 64; i < GB_BORDER; i++)
            want[i] = 0;
        want[GB_BORDER] = 0;
    }
    else
    {
        for (int i = 0; i < 16; i++)
        {
            want[i] = pal[i & 3];
            if (sgbOn && !grey)
                want[i] = sgbMask == 2 ? 0 : sgbRgb(sgbMask == 3 || (i & 3) == 0 ? sgbCol[0][0] : sgbCol[i >> 2][i & 3]);
        }
        for (int i = 0; i < 64; i++)
            want[16 + i] = sgbRgb(sgbBorderCol[i >> 4][i & 15]);
        want[GB_BORDER] = sgbBorder ? sgbRgb(sgbCol[0][0]) : 0;
    }
    for (int i = 0; i <= GB_BORDER; i++)
    {
        if (picRgb[i] != want[i])
        {
            picRgb[i] = want[i];
            picRgbNew = true;
        }
    }
    if (sgbBorderNew)
    {
        sgbBorderNew = false;
        sgbDrawBorder();
    }
    // Lines that were not drawn: the LCD is off.
    for (int y = 0; y < 144; y++)
    {
        if (!lineDone[y])
        {
            memset(&picBuf[GB_Y0 + y][GB_X0], 0, 160);
            picLine[GB_Y0 + y].on = false;
            picLine[GB_Y0 + y].hs = 0;
            picLine[GB_Y0 + y].v  = (int16_t)(GB_Y0 + y);
        }
        lineDone[y] = false;
    }
    // The border goes with the first and last lines, so that they scroll together. A Super Game Boy's stays.
    for (int y = 0; y < GB_Y0; y++)
    {
        if (sgbBorder)
        {
            picLine[y].on = picLine[GB_Y0 + 144 + y].on = false;
            picLine[y].hs = picLine[GB_Y0 + 144 + y].hs = 0;
            picLine[y].v  = (int16_t)y;
            picLine[GB_Y0 + 144 + y].v = (int16_t)(GB_Y0 + 144 + y);
            continue;
        }
        picLine[y]    = picLine[GB_Y0];
        picLine[y].v -= (int16_t)(GB_Y0 - y);
        picLine[GB_Y0 + 144 + y]    = picLine[GB_Y0 + 143];
        picLine[GB_Y0 + 144 + y].v += (int16_t)(y + 1);
    }
    picBorder = GB_BORDER;
    if (PIC_DUE() && sgbMask != 1)                       // Frozen: the F18A keeps what it has.
        PIC_SHOW(cpu);
}

void __func_in_RAM(NabuGb_Line)(t_Z80CPU *cpu)
{
    if (!gbOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (gbLoadDue)                                      // Before the game looks at its RAM.
    {
        gbLoadDue = false;
        gbLoad(cpu);
        saveHash = lastHash = gbHash();
    }
    if (picY == 240)
    {
        gbRun(gFrom + (uint32_t)gBudget);
        gFrom  += (uint32_t)gBudget;
        gSteps  = 0;
        // Its vertical blank should start now: a frame is a little longer or shorter until it does.
        int32_t err = (int32_t)(ppuLine * GB_DOTS + (gClk - ppuLineAt)) - 144 * GB_DOTS;
        if (err >= GB_FRAME / 2)
            err -= GB_FRAME;
        if (err < -GB_FRAME / 2)
            err += GB_FRAME;
        if (!(io[0x40] & 0x80))
            err = 0;
        gBudget = GB_FRAME - (err > 2000 ? 2000 : err < -2000 ? -2000 : err);
        gbFrame(cpu);
        if (++rtcFrames >= 60)
        {
            rtcFrames = 0;
            if (!(rtc[4] & 0x40) && ++rtc[0] >= 60)
            {
                rtc[0] = 0;
                if (++rtc[1] >= 60)
                {
                    rtc[1] = 0;
                    if (++rtc[2] >= 24)
                    {
                        rtc[2] = 0;
                        if (++rtc[3] == 0)
                        {
                            if (rtc[4] & 1)
                                rtc[4] |= 0x80;
                            rtc[4] ^= 1;
                        }
                    }
                }
            }
        }
        uint8_t pad = NabuConsole_NesPad(0);
        if (pad & ~padWas)
            io[0x0F] |= 0x10;
        padWas = pad;
        gbSaveCheck(cpu);
#ifdef NABU_HOST
        char text[120];
        snprintf(text, sizeof(text), "pc %04X lcdc %02X ly %d bank %d sgb %d%d%d%d ram %02X%02X%02X%02X%02X%02X%02X%02X", gPC, io[0x40], ppuLine,
                 mbcLo, sgbOn, sgbPlayers, sgbBorder, sgbFlat, wram[0], wram[1], wram[2], wram[3], wram[4], wram[5], wram[6], wram[7]);
        NabuHost_GbFrame(text);
#endif
    }
    gSteps++;
    gbRun(gFrom + (uint32_t)((int64_t)gBudget * (gSteps > PIC_TV_LINES ? PIC_TV_LINES : gSteps) / PIC_TV_LINES));
    if (apuDirty && (picY & 7) == 0)
    {
        apuDirty = false;
        apuShow(cpu);
    }
    if (picY == 0 && NabuConsole_Digit(1) != greyKey)
    {
        greyKey = !greyKey;
        grey   ^= greyKey;
    }
}

#ifndef NABU_HOST
void __func_in_RAM(NabuGb_Run)(t_Z80CPU *cpu)
{
    NabuGb_Line(cpu);
    picPace();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
static int gbMbc(uint8_t type)
{
    switch (type)
    {
        case 0x00: case 0x08: case 0x09:                    return MBC_NONE;
        case 0x01: case 0x02: case 0x03: case 0xFF:         return MBC_1;
        case 0x05: case 0x06:                               return MBC_2;
        case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: return MBC_3;
        case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: return MBC_5;
        default:                                            return -1;
    }
}

const char *NabuGb_Why(const uint8_t *rom, uint32_t size)
{
    static char text[32];

    if (size < 0x8000 || size > NGB_CART_MAX)
        return size > NGB_CART_MAX ? "File too big (4M limit)" : "Not a Game Boy cartridge";
    if (gbMbc(rom[0x147]) < 0)
    {
        snprintf(text, sizeof(text), "Cartridge type %02X unsupported", rom[0x147]);
        return text;
    }
    return NULL;
}

bool NabuGb_Supported(const uint8_t *rom, uint32_t size)
{
    return NabuGb_Why(rom, size) == NULL;
}

void NabuGb_Start(t_Z80CPU *cpu, uint8_t *romIn, uint32_t size, uint8_t *work)
{
    static const uint32_t ramSizes[6] = { 0, 0x800, 0x2000, 0x8000, 0x20000, 0x10000 };
    static const uint8_t  ioStart[0x30] = {
        0x00, 0x00, 0x7E, 0xFF, 0x00, 0x00, 0x00, 0xF8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01,
        0x80, 0xBF, 0xF3, 0xFF, 0xBF, 0xFF, 0x3F, 0x00, 0xFF, 0xBF, 0x7F, 0xFF, 0x9F, 0xFF, 0xBF, 0xFF,
        0xFF, 0x00, 0x00, 0xBF, 0x77, 0xF3, 0xF1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    rom      = romIn;
    romBanks = (size + 0x3FFF) / 0x4000;
    memset(rom + size, 0xFF, romBanks * 0x4000 - size);
    mbc      = gbMbc(rom[0x147]);
    rumble   = rom[0x147] >= 0x1C && rom[0x147] <= 0x1E;
    cram     = work;
    cramSize = mbc == MBC_2 ? 0x200 : rom[0x149] < 6 ? ramSizes[rom[0x149]] : 0;
    if (cramSize > GB_RAM_MAX)
        cramSize = GB_RAM_MAX;
    memset(work, 0, GB_RAM_MAX);

    memset(vram, 0, sizeof(vram));
    memset(wram, 0, sizeof(wram));
    memset(oam, 0, sizeof(oam));
    memset(hram, 0, sizeof(hram));
    memset(io, 0, sizeof(io));
    memcpy(io, ioStart, sizeof(ioStart));
    io[0x55] = 0xFF;
    io[0x40] = 0x91;
    io[0x41] = 0x85;
    io[0x47] = 0xFC;
    io[0x48] = io[0x49] = 0xFF;
    gIE = 0;
    ramOn   = mbc == MBC_NONE;
    mbcLo   = 1;
    mbcHi   = mbcMode = ramBank = 0;
    memset(rtc, 0, sizeof(rtc));
    memset(rtcLatch, 0, sizeof(rtcLatch));
    rtcLatchW = 0xFF;
    rtcFrames = 0;
    rtcSets   = 0;

    // Its save: where the menu said, read before the game starts.
    switch (rom[0x147])
    {
        case 0x03: case 0x06: case 0x09: case 0x0D: case 0x0F: case 0x10: case 0x13: case 0x1B: case 0x1E: case 0xFF:
            gbBattery = true;
            break;
        default:
            gbBattery = false;
            break;
    }
    gbRtc = rom[0x147] == 0x0F || rom[0x147] == 0x10;
    memcpy(gbSavePath, NMSX_BIOS(cpu), NGB_SAVE_LEN);
    gbSavePath[NGB_SAVE_LEN - 1] = 0;
    NMSX_BIOS(cpu)[0] = 0;
    gbLoadDue = gbBattery && gbSavePath[0] != 0;
    ramOff    = false;
    saveWait  = 0;
    saveHash  = lastHash = 0;
    sgbStart(rom);
    cgb = (rom[0x143] & 0x80) != 0;
    if (cgb)
        sgbOn = false;                                  // A Game Boy Color is not in a Super Game Boy.
    dbl  = false;
    vbk  = key1 = bcps = ocps = 0;
    svbk = 1;
    memset(cgbBg, 0xFF, sizeof(cgbBg));                 // White, as its boot ROM leaves them.
    memset(cgbOb, 0xFF, sizeof(cgbOb));
    hdmaOn    = false;
    hdmaLeft  = 0;
    hdmaStall = 0;
    for (int i = 0; i < 16; i++)
        gRd[i] = gWr[i] = NULL;
    gRd[8]  = gWr[8]  = vram;
    gRd[9]  = gWr[9]  = vram + 0x1000;
    gRd[12] = gWr[12] = wram;
    gRd[13] = gWr[13] = wram + 0x1000;
    gRd[14] = gWr[14] = wram;
    if (cgb)
        cgbMap();
    gbMap();

    div16    = 0xABCC;
    serialOn = false;
    memset(chOn, 0, sizeof(chOn));
    chOn[0]  = true;
    memset(chLen, 0, sizeof(chLen));
    memset(chVol, 0, sizeof(chVol));
    memset(chEnvT, 0, sizeof(chEnvT));
    swShadow = 0;
    swT      = 8;
    swOn     = false;
    apuSeq   = 0;
    apuDirty = waveNew = true;
    statLine = false;
    winLine  = 0;
    memset(lineDone, 0, sizeof(lineDone));

    // As the boot ROM leaves it.
    static const uint8_t regs[8] = { 0x00, 0x13, 0x00, 0xD8, 0x01, 0x4D, 0xB0, 0x01 };
    static const uint8_t sgbRegs[8] = { 0x00, 0x14, 0x00, 0x00, 0xC0, 0x60, 0x00, 0x01 };
    static const uint8_t cgbRegs[8] = { 0x00, 0x00, 0xFF, 0x56, 0x00, 0x0D, 0x80, 0x11 };    // A = 11h: a Game Boy Color.
    memcpy(gR, cgb ? cgbRegs : sgbOn ? sgbRegs : regs, sizeof(regs));
    gSP  = 0xFFFE;
    gPC  = 0x0100;
    gIme = gHalt = gHaltBug = false;
    gEi  = 0;
    gClk = 0;
    ppuLine   = 0;
    ppuStage  = 0;
    ppuAt     = ppuLineAt = 0;

    PIC_BEGIN();

    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = GB_Y0 - 24;                                    // A TMS9918A's 192 lines.
    picTmsH   = 192;
#endif
    memset(picBuf, GB_BORDER, sizeof(picBuf));
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = false;
        picLine[y].hs = 0;
        picLine[y].v  = (int16_t)y;
    }
    gBudget = GB_FRAME;
    gSteps  = PIC_TV_LINES - 240;                       // The F18A starts at its line 0.
    gFrom   = gClk - (uint32_t)(GB_FRAME * gSteps / PIC_TV_LINES);
    padWas  = 0;
    greyKey = grey = false;
    gbOn       = true;
    f18Restore = true;
    debugf("NabuGb: type %02X, %lu banks, RAM %luK%s%s%s\r\n", rom[0x147], (unsigned long)romBanks, (unsigned long)(cramSize / 1024),
           gbBattery ? ", battery" : "", sgbOn ? ", Super Game Boy" : "", cgb ? ", Game Boy Color" : "");
}

void NabuGb_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    gbOn = false;
}
