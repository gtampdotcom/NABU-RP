/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuGal.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart), the Parrot Cart
//                  contributors, MAME's contributors (galaga/THIRD-PARTY.md)
// Description:     NABU PC - Galaga, the arcade game, with an F18A and the AY
//
//                  The board is the Parrot Cart's Galaga plugin's, which is MAME's (galaga/): three Z80s, the custom
//                  chips, the picture. The program, graphics and PROMs come from the user's own MAME set, galaga.zip,
//                  with 51xx.bin and 54xx.bin.
//                  The monitor is upright, 224 by 288. The scores and the row of ships are shown as they are, the
//                  256 lines between in 208: of two lines that become one, pixels win over black. The 224 columns
//                  are shown as they are, which makes it wide, or (key 3) as 168, as narrow as the monitor was.
//                  Sound: the WSG's three voices are the AY's tones, at their waveform's loudest pitch. The 54XX's
//                  explosions are its noise.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0, what is in galaga/ BSD 3-Clause
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/galaga): napp_fw.h is the firmware.
#include "napp_fw.h"
#else
#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <strings.h>
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuGal.h"
#endif

#define PIC_COLOURS     128
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuZip.inl"

#define GZ80_NO_TRACE    1
#define GZ80_COMPACT     1
#include "galaga/resnet/resnet.c"
#include "galaga/gg.c"
#include "galaga/ggvid.c"

#define GAL_PLAY_Y      16
#define GAL_PLAY_LINES  208
#define GAL_LINE_Q8     50077           // The main CPU's cycles in a line: 3.072 MHz, 15704 lines a second.

static bool       galOn, galNarrow, galKey;
static uint64_t   galCycles;                            // << 8.
static uint8_t    galChunk[GGVID_CHUNK][GGVID_PLAY_W];
static uint8_t    galCol[GGVID_PLAY_W];                 // Where a column goes.
static int        galLeft, galRight;

// Sound.
wsg_t             ggsnd_wsg;
uint8_t           ggsnd_last_in[3];
static uint8_t    galDiv[16];                           // A waveform's repeats.
static bool       galFlat[16];
static uint16_t   galChange[3];                         // The 54XX's outputs, since the last frame.
static uint8_t    galLoud[3];
static int        galNoise;                             // The noise's volume, dies away.

static const struct { const char *name; uint32_t crc; uint16_t at, size; } galSet[] =
{
    { "gg1_1b.3p",  0xab036c9f, 0x0000, 0x1000 }, { "gg1_2b.3m",  0xd9232240, 0x1000, 0x1000 },
    { "gg1_3.2m",   0x753ce503, 0x2000, 0x1000 }, { "gg1_4b.2l",  0x499fcc76, 0x3000, 0x1000 },
    { "gg1_5b.3f",  0xbb5caae3, 0x4000, 0x1000 }, { "gg1_7b.2c",  0xd016686b, 0x5000, 0x1000 },
    { "gg1_9.4l",   0x58b2f47c, 0x6000, 0x1000 }, { "gg1_11.4d",  0xad447c80, 0x7000, 0x1000 },
    { "gg1_10.4f",  0xdd6f1afc, 0x8000, 0x1000 }, { "prom-5.5n",  0x54603c6b, 0x9000, 0x0020 },
    { "prom-4.2n",  0x59b6edab, 0x9020, 0x0100 }, { "prom-3.1c",  0x4a04bb6b, 0x9120, 0x0100 },
    { "prom-1.1d",  0x7a2815b4, 0x9220, 0x0100 }, { "51xx.bin",   0xc2f57ef8, 0x9320, 0x0400 },
    { "54xx.bin",   0xee7357e0, 0x9720, 0x0400 },
};
#define GAL_FILES   (sizeof(galSet) / sizeof(galSet[0]))

// ---------------------------------------------------------------------------
// The set. This is in flash and uses no variables.
// ---------------------------------------------------------------------------
bool NabuGal_Supported(const uint8_t *zip, uint32_t size)
{
    int files;
    return size > 22 && memcmp(zip, "PK", 2) == 0 && zipDir(zip, size, &files) != NULL;
}

const char *NabuGal_Load(const uint8_t *zip, uint32_t size, uint8_t *out)
{
    const char *missing = NULL;
    unsigned    found = 0;

    for (unsigned i = 0; i < GAL_FILES; i++)
    {
        if (zipRead(zip, size, galSet[i].name, galSet[i].crc, out + galSet[i].at, galSet[i].size))
            found++;
        else if (missing == NULL)
            missing = galSet[i].name;
    }
    return found == 0 ? "" : missing;
}

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
void ggsnd_init(const uint8_t *prom)
{
    memset(&ggsnd_wsg, 0, sizeof(ggsnd_wsg));
    ggsnd_wsg.rate = 96000;
    memset(ggsnd_last_in, 0, sizeof(ggsnd_last_in));
    memset(galChange, 0, sizeof(galChange));
    memset(galLoud, 0, sizeof(galLoud));
    galNoise = 0;
    for (int w = 0; w < 8; w++)
    {
        const uint8_t *p = prom + w * 32;
        int low = 15, high = 0;
        for (int i = 0; i < 32; i++)
        {
            int v = p[i] & 15;
            if (v < low) low = v;
            if (v > high) high = v;
        }
        galFlat[w] = galFlat[w + 8] = high - low < 2;
        galDiv[w] = 1;
        for (int d = 2; d <= 8; d *= 2)
        {
            int n = 32 / d, off = 0;
            for (int i = n; i < 32; i++)
            {
                int e = (p[i] & 15) - (p[i - n] & 15);
                off += e < 0 ? -e : e;
            }
            if (off > 2 * (high - low))
                break;
            galDiv[w] = (uint8_t)d;
        }
        galDiv[w + 8] = galDiv[w];
    }
}

GG_HOT void ggsnd_54xx(int ch, uint8_t v, uint64_t now)
{
    (void)now;
    ggsnd_last_in[ch] = v;
    if (galChange[ch] < 0xFFFF)
        galChange[ch]++;
    if (v > galLoud[ch])
        galLoud[ch] = v;
}

// Once a frame.
static GG_HOT void galSound(t_Z80CPU *cpu)
{
    static const uint8_t level[16] = { 0, 7, 9, 10, 11, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15 };
    uint8_t vol[3], mixer = 0x78;
    int     quiet = 0, noise = 0, period = 31;

    for (int v = 0; v < 3; v++)
    {
        const uint8_t *r = &ggsnd_wsg.regs[0x10 + v * 5];
        uint32_t f = ((uint32_t)r[1] << 4) | ((uint32_t)r[2] << 8) | ((uint32_t)r[3] << 12) | ((uint32_t)r[4] << 16);
        int      w = ggsnd_wsg.regs[0x05 + v * 5] & 7;
        if (v == 0)
            f |= r[0];
        f *= galDiv[w];
        vol[v] = galFlat[w] || f < 298 ? 0 : level[r[5] & 15];
        uint32_t p = f < 298 ? 4095 : 1221841 / f;
        if (p == 0)
            p = 1;
        if (vol[v] > 0)
        {
            mixer &= (uint8_t)~(1 << v);
            NabuConsole_Psg(cpu, (uint8_t)(v * 2), (uint8_t)p);
            NabuConsole_Psg(cpu, (uint8_t)(v * 2 + 1), (uint8_t)(p >> 8));
        }
        if (vol[v] < vol[quiet])
            quiet = v;
    }
    for (int c = 0; c < 3; c++)
    {
        if (galChange[c] > 2 && level[galLoud[c]] > noise)
        {
            noise  = level[galLoud[c]];
            period = 1864 / galChange[c];
            if (period > 31) period = 31;
            if (period < 4) period = 4;
        }
        galChange[c] = 0;
        galLoud[c]   = 0;
    }
    galNoise = noise > galNoise - 1 ? noise : galNoise - 1;
    if (galNoise > 5 && galNoise >= vol[quiet])
    {
        mixer      = (uint8_t)((mixer & ~(8 << quiet)) | (1 << quiet));
        vol[quiet] = (uint8_t)galNoise;
        if (noise > 0)
            NabuConsole_Psg(cpu, 6, (uint8_t)period);
    }
    NabuConsole_Psg(cpu, 7, mixer);
    for (int v = 0; v < 3; v++)
        NabuConsole_Psg(cpu, (uint8_t)(8 + v), vol[v]);
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static void galWidth(void)
{
    galLeft = galNarrow ? 44 : 16;
    for (int x = 0; x < GGVID_PLAY_W; x++)
        galCol[x] = (uint8_t)(galLeft + (galNarrow ? x * 3 / 4 : x));
    galRight = 255 - galLeft;
}

static GG_HOT void galPut(uint8_t *to, const uint8_t *from)
{
    for (int x = 0; x < GGVID_PLAY_W; x++)
    {
        if (from[x] != 0)
            to[galCol[x]] = from[x];
    }
}

static GG_HOT void galPicture(void)
{
    memset(picBuf, 0, sizeof(picBuf));
    for (int c = 0; c < GGVID_PLAY_H / GGVID_CHUNK; c++)
    {
        ggvid_chunk(&pic, c, &galChunk[0][0]);
        for (int l = 0; l < GGVID_CHUNK; l++)
            galPut(picBuf[GAL_PLAY_Y + (c * GGVID_CHUNK + l) * GAL_PLAY_LINES / GGVID_PLAY_H], galChunk[l]);
    }
    // The scores, and the ships.
    for (int r = 0; r < 4; r++)
    {
        memset(galChunk, 0, 8 * GGVID_PLAY_W);
        for (int col = 0; col < 28; col++)
        {
            uint16_t cell = ggvid_hud_cell(&pic, r < 2 ? r : 32 + r, col);
            uint8_t  px[64];
            ggvid_char(cell & 0x7F, cell >> 8, px);
            for (int l = 0; l < 8; l++)
                memcpy(&galChunk[l][col * 8], &px[l * 8], 8);
        }
        for (int l = 0; l < 8; l++)
            galPut(picBuf[(r < 2 ? r * 8 : 208 + r * 8) + l], galChunk[l]);
    }
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static GG_HOT void galPads(void)
{
    uint8_t p = NabuConsole_NesPad(0) | NabuConsole_NesPad(1);
    bool    fire = p & 0x03;

    gg_in0 = (uint8_t)~(((p & 0x80) ? 0x02 : 0) | ((p & 0x40) ? 0x08 : 0));
    gg_in1 = (uint8_t)~((fire ? 0x01 : 0) | ((p & 0x08) || NabuConsole_Digit(1) ? 0x04 : 0) | (NabuConsole_Digit(2) ? 0x08 : 0) |
                        ((p & 0x04) || NabuConsole_Digit(5) ? 0x10 : 0));
    if (NabuConsole_Digit(3) != galKey)
    {
        galKey = !galKey;
        if (galKey)
        {
            galNarrow = !galNarrow;
            galWidth();
        }
    }
}

void GG_HOT NabuGal_Line(t_Z80CPU *cpu)
{
    if (!galOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    galCycles += GAL_LINE_Q8;
    gg_run_to(galCycles >> 8);
    if (picY == 0)
        galPads();
    if (picY == 232)
        galSound(cpu);
    if (picY == 240)
    {
        if (PIC_DUE())
        {
            galPicture();
            PIC_SHOW(cpu);
        }
#ifdef NABU_HOST
        NabuHost_GalFrame();
#endif
    }
}

#ifndef NABU_HOST
void GG_HOT NabuGal_Run(t_Z80CPU *cpu)
{
    NabuGal_Line(cpu);
    picPace();
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
void NabuGal_Start(t_Z80CPU *cpu, const uint8_t *set)
{
    memcpy(gg_rom.main,  set + 0x0000, 0x4000);
    memcpy(gg_rom.sub,   set + 0x4000, 0x1000);
    memcpy(gg_rom.sub2,  set + 0x5000, 0x1000);
    memcpy(gg_rom.gfx1,  set + 0x6000, 0x1000);
    memcpy(gg_rom.gfx2,  set + 0x7000, 0x2000);
    memcpy(gg_rom.proms, set + 0x9000, 0x0220);
    memcpy(gg_rom.snd,   set + 0x9220, 0x0100);
    memcpy(gg_rom.mcu51, set + 0x9320, 0x0400);
    memcpy(gg_rom.mcu54, set + 0x9720, 0x0400);
    // Both halves of gfx1 are swapped by gg_init once, and here its data is always fresh.
    for (int i = 0; galCycles != 0 && i < 0x1000; i++)
    {
        if ((i & 0x0808) == 0x0800)
        {
            uint8_t t = gg_rom.gfx1[i];
            gg_rom.gfx1[i]     = gg_rom.gfx1[i + 8];
            gg_rom.gfx1[i + 8] = t;
        }
    }
    gg_in0 = gg_in1 = 0xFF;
    gg_init();
    ggvid_init();
    memset(picRgb, 0, sizeof(picRgb));
    for (int i = 0; i < GGVID_PENS; i++)
        picRgb[i] = (uint16_t)(((ggvid_rgb[i] >> 12) & 0xF00) | ((ggvid_rgb[i] >> 8) & 0x0F0) | ((ggvid_rgb[i] >> 4) & 0x00F));
    galNarrow = galKey = false;
    galCycles = 256;
    galWidth();
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder  = 0;
    galOn      = true;
    f18Restore = true;
}

void NabuGal_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    galOn = false;
}
