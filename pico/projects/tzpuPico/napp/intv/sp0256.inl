// sp0256.inl - the Intellivoice: a GI SP0256-012 (its 2K ROM, the user's ivoice.bin) and the SPB640's FIFO, at
// 0080h-0081h. Ported to C from MAME's sp0256.cpp (Joseph Zbiciak's, from jzIntv; ported to MAME by Tim Lindner):
//
//   license:BSD-3-Clause
//   copyright-holders:Joseph Zbiciak,Tim Lindner
//
//   Redistribution and use in source and binary forms, with or without modification, are permitted provided that
//   the following conditions are met: (1) Redistributions of source code must retain the above copyright notice,
//   this list of conditions and the following disclaimer. (2) Redistributions in binary form must reproduce the
//   above copyright notice, this list of conditions and the following disclaimer in the documentation and/or other
//   materials provided with the distribution. (3) Neither the name of the copyright holder nor the names of its
//   contributors may be used to endorse or promote products derived from this software without specific prior
//   written permission. THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS
//   OR IMPLIED WARRANTIES ARE DISCLAIMED.
//
// One sample at a time (9286 Hz: its 3.12 MHz / 336), as MAME's stream makes them (HIGH_QUALITY).

#define SP_PER_PAUSE    64
#define SP_PER_NOISE    64
#define SP_FIFO_ADDR    (0x1800 << 3)

typedef struct
{
    int      rpt, cnt;
    int      per, rng;
    int      amp;
    int16_t  f_coef[6], b_coef[6];
    int16_t  z_data[6][2];
    uint8_t  r[16];
    bool     interp;
} t_SpFilt;

// SP_ROM_AT(i): optional, the byte at i of its 64K (the Odyssey 2's Voice).

#ifndef SP_ROM_AT
static const uint8_t *spRomV;                   // 2K at 1000h; NULL: no Intellivoice.
#endif
static t_SpFilt  spF;
static bool      spSilent, spHalted;
static uint16_t  spLrq;
static uint32_t  spAld, spPc, spStack, spPage;
static uint8_t   spMode;
static bool      spFifoSel;
static uint32_t  spFifoHead, spFifoTail;
static int       spFifoBitp;
static uint16_t  spFifo[64];

static const int16_t spQtbl[128] = {
      0,   9,  17,  25,  33,  41,  49,  57,  65,  73,  81,  89,  97, 105, 113, 121,
    129, 137, 145, 153, 161, 169, 177, 185, 193, 201, 209, 217, 225, 233, 241, 249,
    257, 265, 273, 281, 289, 297, 301, 305, 309, 313, 317, 321, 325, 329, 333, 337,
    341, 345, 349, 353, 357, 361, 365, 369, 373, 377, 381, 385, 389, 393, 397, 401,
    405, 409, 413, 417, 421, 425, 427, 429, 431, 433, 435, 437, 439, 441, 443, 445,
    447, 449, 451, 453, 455, 457, 459, 461, 463, 465, 467, 469, 471, 473, 475, 477,
    479, 481, 482, 483, 484, 485, 486, 487, 488, 489, 490, 491, 492, 493, 494, 495,
    496, 497, 498, 499, 500, 501, 502, 503, 504, 505, 506, 507, 508, 509, 510, 511 };

#define CR(l, s, p, d, f, c5, ca)   ((((l) & 15) << 0) | (((s) & 15) << 4) | (((p) & 15) << 8) | (((d) & 1) << 12) | \
                                     (((f) & 1) << 13) | (((c5) & 1) << 14) | (((ca) & 1) << 15))
#define CR_DELTA    CR(0, 0, 0, 1, 0, 0, 0)
#define CR_FIELD    CR(0, 0, 0, 0, 1, 0, 0)
#define CR_CLR5     CR(0, 0, 0, 0, 0, 1, 0)
#define CR_CLRA     CR(0, 0, 0, 0, 0, 0, 1)
enum { AM = 0, PR, B0, F0, B1, F1, B2, F2, B3, F3, B4, F4, B5, F5, IA, IP };

static const uint16_t spDatafmt[] = {
    CR(0, 0, 0, 0, 0, 0, 1),                                                                    // 0 PAUSE
    CR(8, 0, AM, 0, 0, 0, 1), CR(8, 0, PR, 0, 0, 0, 0), CR(8, 0, B0, 0, 0, 0, 0), CR(8, 0, F0, 0, 0, 0, 0),   // 1 LOADALL
    CR(8, 0, B1, 0, 0, 0, 0), CR(8, 0, F1, 0, 0, 0, 0), CR(8, 0, B2, 0, 0, 0, 0), CR(8, 0, F2, 0, 0, 0, 0),
    CR(8, 0, B3, 0, 0, 0, 0), CR(8, 0, F3, 0, 0, 0, 0), CR(8, 0, B4, 0, 0, 0, 0), CR(8, 0, F4, 0, 0, 0, 0),
    CR(8, 0, B5, 0, 0, 0, 0), CR(8, 0, F5, 0, 0, 0, 0), CR(8, 0, IA, 0, 0, 0, 0), CR(8, 0, IP, 0, 0, 0, 0),
    CR(6, 2, AM, 0, 0, 0, 1), CR(8, 0, PR, 0, 0, 0, 0), CR(4, 3, B3, 0, 0, 0, 0), CR(6, 2, F3, 0, 0, 0, 0),  // 17 LOAD_4
    CR(7, 1, B4, 0, 0, 0, 0), CR(6, 2, F4, 0, 0, 0, 0), CR(8, 0, B5, 0, 0, 0, 0), CR(8, 0, F5, 0, 0, 0, 0),
    CR(6, 2, AM, 0, 0, 0, 1), CR(8, 0, PR, 0, 0, 0, 0), CR(6, 1, B3, 0, 0, 0, 0), CR(7, 1, F3, 0, 0, 0, 0),  // 25
    CR(8, 0, B4, 0, 0, 0, 0), CR(8, 0, F4, 0, 0, 0, 0), CR(8, 0, B5, 0, 0, 0, 0), CR(8, 0, F5, 0, 0, 0, 0),
    CR(0, 0, 0, 0, 0, 1, 0), CR(6, 2, AM, 0, 0, 0, 0), CR(6, 2, F3, 0, 1, 0, 0), CR(6, 2, F4, 0, 1, 0, 0),   // 33 SETMSB_6
    CR(8, 0, F5, 0, 1, 0, 0),
    CR(0, 0, 0, 0, 0, 1, 0), CR(6, 2, AM, 0, 0, 0, 0), CR(7, 1, F3, 0, 1, 0, 0), CR(8, 0, F4, 0, 1, 0, 0),   // 38
    CR(8, 0, F5, 0, 1, 0, 0),
    0, 0,                                                                                       // 43, 44
    CR(4, 2, AM, 1, 0, 0, 0), CR(5, 0, PR, 1, 0, 0, 0), CR(3, 4, B0, 1, 0, 0, 0), CR(3, 3, F0, 1, 0, 0, 0),  // 45 DELTA_9
    CR(3, 4, B1, 1, 0, 0, 0), CR(3, 3, F1, 1, 0, 0, 0), CR(3, 4, B2, 1, 0, 0, 0), CR(3, 3, F2, 1, 0, 0, 0),
    CR(3, 3, B3, 1, 0, 0, 0), CR(4, 2, F3, 1, 0, 0, 0), CR(4, 1, B4, 1, 0, 0, 0), CR(4, 2, F4, 1, 0, 0, 0),
    CR(5, 0, B5, 1, 0, 0, 0), CR(5, 0, F5, 1, 0, 0, 0),
    CR(4, 2, AM, 1, 0, 0, 0), CR(5, 0, PR, 1, 0, 0, 0), CR(4, 1, B0, 1, 0, 0, 0), CR(4, 2, F0, 1, 0, 0, 0),  // 59
    CR(4, 1, B1, 1, 0, 0, 0), CR(4, 2, F1, 1, 0, 0, 0), CR(4, 1, B2, 1, 0, 0, 0), CR(4, 2, F2, 1, 0, 0, 0),
    CR(4, 1, B3, 1, 0, 0, 0), CR(5, 1, F3, 1, 0, 0, 0), CR(5, 0, B4, 1, 0, 0, 0), CR(5, 0, F4, 1, 0, 0, 0),
    CR(5, 0, B5, 1, 0, 0, 0), CR(5, 0, F5, 1, 0, 0, 0),
    CR(0, 0, 0, 0, 0, 1, 0), CR(6, 2, AM, 0, 0, 0, 0), CR(5, 3, F0, 0, 1, 0, 0), CR(5, 3, F1, 0, 1, 0, 0),   // 73 SETMSB_A
    CR(5, 3, F2, 0, 1, 0, 0),
    CR(0, 0, 0, 0, 0, 1, 0), CR(6, 2, AM, 0, 0, 0, 0), CR(6, 2, F0, 0, 1, 0, 0), CR(6, 2, F1, 0, 1, 0, 0),   // 78
    CR(6, 2, F2, 0, 1, 0, 0),
    CR(6, 2, AM, 0, 0, 0, 1), CR(8, 0, PR, 0, 0, 0, 0), CR(3, 4, B0, 0, 0, 0, 0), CR(5, 3, F0, 0, 0, 0, 0),  // 83 LOAD_2/C 00
    CR(3, 4, B1, 0, 0, 0, 0), CR(5, 3, F1, 0, 0, 0, 0), CR(3, 4, B2, 0, 0, 0, 0), CR(5, 3, F2, 0, 0, 0, 0),
    CR(4, 3, B3, 0, 0, 0, 0), CR(6, 2, F3, 0, 0, 0, 0), CR(7, 1, B4, 0, 0, 0, 0), CR(6, 2, F4, 0, 0, 0, 0),
    CR(5, 0, IA, 0, 0, 0, 0), CR(5, 0, IP, 0, 0, 0, 0),
    CR(6, 2, AM, 0, 0, 0, 1), CR(8, 0, PR, 0, 0, 0, 0), CR(6, 1, B0, 0, 0, 0, 0), CR(6, 2, F0, 0, 0, 0, 0),  // 97 mode 10
    CR(6, 1, B1, 0, 0, 0, 0), CR(6, 2, F1, 0, 0, 0, 0), CR(6, 1, B2, 0, 0, 0, 0), CR(6, 2, F2, 0, 0, 0, 0),
    CR(6, 1, B3, 0, 0, 0, 0), CR(7, 1, F3, 0, 0, 0, 0), CR(8, 0, B4, 0, 0, 0, 0), CR(8, 0, F4, 0, 0, 0, 0),
    CR(5, 0, IA, 0, 0, 0, 0), CR(5, 0, IP, 0, 0, 0, 0),
    CR(4, 2, AM, 1, 0, 0, 0), CR(5, 0, PR, 1, 0, 0, 0), CR(3, 3, B3, 1, 0, 0, 0), CR(4, 2, F3, 1, 0, 0, 0),  // 111 DELTA_D
    CR(4, 1, B4, 1, 0, 0, 0), CR(4, 2, F4, 1, 0, 0, 0), CR(5, 0, B5, 1, 0, 0, 0), CR(5, 0, F5, 1, 0, 0, 0),
    CR(4, 2, AM, 1, 0, 0, 0), CR(5, 0, PR, 1, 0, 0, 0), CR(4, 1, B3, 1, 0, 0, 0), CR(5, 1, F3, 1, 0, 0, 0),  // 119
    CR(5, 0, B4, 1, 0, 0, 0), CR(5, 0, F4, 1, 0, 0, 0), CR(5, 0, B5, 1, 0, 0, 0), CR(5, 0, F5, 1, 0, 0, 0),
    CR(6, 2, AM, 0, 0, 0, 0), CR(8, 0, PR, 0, 0, 0, 0),                                         // 127 LOAD_E
    CR(6, 2, AM, 0, 0, 0, 1), CR(8, 0, PR, 0, 0, 0, 0), CR(3, 4, B0, 0, 0, 0, 0), CR(5, 3, F0, 0, 0, 0, 0),  // 129 LOAD_2/C 01
    CR(3, 4, B1, 0, 0, 0, 0), CR(5, 3, F1, 0, 0, 0, 0), CR(3, 4, B2, 0, 0, 0, 0), CR(5, 3, F2, 0, 0, 0, 0),
    CR(4, 3, B3, 0, 0, 0, 0), CR(6, 2, F3, 0, 0, 0, 0), CR(7, 1, B4, 0, 0, 0, 0), CR(6, 2, F4, 0, 0, 0, 0),
    CR(8, 0, B5, 0, 0, 0, 0), CR(8, 0, F5, 0, 0, 0, 0), CR(5, 0, IA, 0, 0, 0, 0), CR(5, 0, IP, 0, 0, 0, 0),
    CR(6, 2, AM, 0, 0, 0, 1), CR(8, 0, PR, 0, 0, 0, 0), CR(6, 1, B0, 0, 0, 0, 0), CR(6, 2, F0, 0, 0, 0, 0),  // 145 mode 11
    CR(6, 1, B1, 0, 0, 0, 0), CR(6, 2, F1, 0, 0, 0, 0), CR(6, 1, B2, 0, 0, 0, 0), CR(6, 2, F2, 0, 0, 0, 0),
    CR(6, 1, B3, 0, 0, 0, 0), CR(7, 1, F3, 0, 0, 0, 0), CR(8, 0, B4, 0, 0, 0, 0), CR(8, 0, F4, 0, 0, 0, 0),
    CR(8, 0, B5, 0, 0, 0, 0), CR(8, 0, F5, 0, 0, 0, 0), CR(5, 0, IA, 0, 0, 0, 0), CR(5, 0, IP, 0, 0, 0, 0),
    CR(0, 0, 0, 0, 0, 1, 0), CR(6, 2, AM, 0, 0, 0, 0), CR(8, 0, PR, 0, 0, 0, 0), CR(5, 3, F0, 0, 1, 0, 0),   // 161 SETMSB_3/5
    CR(5, 3, F1, 0, 1, 0, 0), CR(5, 3, F2, 0, 1, 0, 0), CR(5, 0, IA, 0, 0, 0, 0), CR(5, 0, IP, 0, 0, 0, 0),
    CR(0, 0, 0, 0, 0, 1, 0), CR(6, 2, AM, 0, 0, 0, 0), CR(8, 0, PR, 0, 0, 0, 0), CR(6, 2, F0, 0, 1, 0, 0),   // 169
    CR(6, 2, F1, 0, 1, 0, 0), CR(6, 2, F2, 0, 1, 0, 0), CR(5, 0, IA, 0, 0, 0, 0), CR(5, 0, IP, 0, 0, 0, 0),
};
_Static_assert(sizeof(spDatafmt) / sizeof(spDatafmt[0]) == 177, "the SP0256's data formats");

static const int16_t spDfIdx[16 * 8] = {
    -1, -1,   -1, -1,   -1, -1,   -1, -1,           // 0000
    -1, -1,   -1, -1,   -1, -1,   -1, -1,           // 1000
    17, 22,   17, 24,   25, 30,   25, 32,           // 0100
    83, 94,  129, 142,  97, 108, 145, 158,          // 1100
    83, 96,  129, 144,  97, 110, 145, 160,          // 0010
    73, 77,   74, 77,   78, 82,   79, 82,           // 1010
    33, 36,   34, 37,   38, 41,   39, 42,           // 0110
   127, 128, 127, 128, 127, 128, 127, 128,          // 1110
     1, 14,    1, 16,    1, 14,    1, 16,           // 0001
    45, 56,   45, 58,   59, 70,   59, 72,           // 1001
   161, 166, 162, 166, 169, 174, 170, 174,          // 0101
   111, 116, 111, 118, 119, 124, 119, 126,          // 1101
   161, 168, 162, 168, 169, 176, 170, 176,          // 0011
    -1, -1,   -1, -1,   -1, -1,   -1, -1,           // 1011
    -1, -1,   -1, -1,   -1, -1,   -1, -1,           // 0111
     0, 0,     0, 0,     0, 0,     0, 0 };          // 1111

static inline uint32_t spBitrev32(uint32_t v)
{
    v = ((v & 0xFFFF0000u) >> 16) | ((v & 0x0000FFFFu) << 16);
    v = ((v & 0xFF00FF00u) >> 8) | ((v & 0x00FF00FFu) << 8);
    v = ((v & 0xF0F0F0F0u) >> 4) | ((v & 0x0F0F0F0Fu) << 4);
    v = ((v & 0xCCCCCCCCu) >> 2) | ((v & 0x33333333u) << 2);
    v = ((v & 0xAAAAAAAAu) >> 1) | ((v & 0x55555555u) << 1);
    return v;
}

static inline uint32_t spRomAt(uint32_t i)
{
#ifdef SP_ROM_AT
    return SP_ROM_AT(i);
#else
    i &= 0xFFFF;
    return i >= 0x1000 && i < 0x1800 ? spRomV[i - 0x1000] : 0;
#endif
}

static inline int16_t spIq(uint8_t x)
{
    return (x & 0x80) ? spQtbl[0x7F & (uint8_t)-x] : (int16_t)-spQtbl[x];
}

static void spRegdec(void)
{
    spF.amp = (spF.r[0] & 0x1F) << ((spF.r[0] & 0xE0) >> 5);
    spF.cnt = 0;
    spF.per = spF.r[1];
    for (int i = 0; i < 6; i++)
    {
        spF.b_coef[i] = spIq(spF.r[2 + 2 * i]);
        spF.f_coef[i] = spIq(spF.r[3 + 2 * i]);
    }
    spF.interp = spF.r[14] || spF.r[15];
}

static uint32_t spGetb(int len)
{
    uint32_t data;
    if (spFifoSel)
    {
        uint32_t d0 = spFifo[spFifoTail & 63], d1 = spFifo[(spFifoTail + 1) & 63];
        data = ((d1 << 10) | d0) >> spFifoBitp;
        spFifoBitp += len;
        if (spFifoBitp >= 10)
        {
            spFifoTail++;
            spFifoBitp -= 10;
        }
    }
    else
    {
        uint32_t d0 = spRomAt(spPc >> 3), d1 = spRomAt((spPc + 8) >> 3);
        data = ((d1 << 8) | d0) >> (spPc & 7);
        spPc += (uint32_t)len;
    }
    return data & ((1u << len) - 1);
}

static void spReset(void)
{
    spFifoHead = spFifoTail = 0;
    spFifoBitp = 0;
    memset(&spF, 0, sizeof(spF));
    spHalted  = true;
    spF.rpt   = -1;
    spF.rng   = 1;
    spLrq     = 0x8000;                         // MAME: after 50 of its clocks (16 us).
    spAld     = 0;
    spPc      = 0;
    spStack   = 0;
    spFifoSel = false;
    spMode    = 0;
    spPage    = 0x1000 << 3;
    spSilent  = true;
}

// The microsequencer: until the filter has a repeat count, or it halts.
static void spMicro(void)
{
    while (spF.rpt <= 0)
    {
        if (spHalted && !spLrq)
        {
            spPc      = spAld | (0x1000 << 3);
            spFifoSel = false;
            spHalted  = false;
            spLrq     = 0x8000;
            spAld     = 0;
            memset(spF.r, 0, sizeof(spF.r));
        }
        if (spHalted)
        {
            spF.rpt = 1;
            spLrq   = 0x8000;
            spAld   = 0;
            memset(spF.r, 0, sizeof(spF.r));
            return;
        }
        uint8_t immed4 = (uint8_t)spGetb(4), opcode = (uint8_t)spGetb(4);
        int     repeat = 0;
        bool    xfer = false;
        switch (opcode)
        {
            case 0x0:                                   // RTS / SETPAGE
                if (immed4)
                    spPage = spBitrev32(immed4) >> 13;
                else
                {
                    uint32_t btrg = spStack;
                    spStack = 0;
                    if (!btrg)
                    {
                        spHalted = true;
                        spPc = 0;
                    }
                    else
                        spPc = btrg;
                    xfer = true;
                }
                break;
            case 0xE:                                   // JMP
            case 0xD:                                   // JSR
            {
                uint32_t btrg = spPage | (spBitrev32(immed4) >> 17);
                btrg |= spBitrev32(spGetb(8)) >> 21;
                xfer = true;
                if (opcode == 0xD)
                    spStack = (spPc + 7) & ~7u;
                spPc = btrg;
                break;
            }
            case 0x1:                                   // SETMODE
                spMode = (uint8_t)(((immed4 & 8) >> 2) | (immed4 & 4) | ((immed4 & 3) << 4));
                break;
            default:
                repeat = immed4 | (spMode & 0x30);
                break;
        }
        if (opcode != 1)
            spMode &= 0xF;
        if (xfer)
        {
            spFifoSel = spPc == SP_FIFO_ADDR;
            if (spFifoSel && spFifoBitp)
            {
                if (spFifoTail < spFifoHead)
                    spFifoTail++;
                spFifoBitp = 0;
            }
            continue;
        }
        if (!repeat)
            continue;
        spF.rpt = repeat + 1;
        int i = (opcode << 3) | (spMode & 6);
        int idx0 = spDfIdx[i], idx1 = spDfIdx[i + 1];
        if (idx0 < 0 || idx1 < idx0)
            continue;
        for (i = idx0; i <= idx1; i++)
        {
            uint16_t cr = spDatafmt[i];
            int      len = cr & 15, shf = (cr >> 4) & 15, prm = (cr >> 8) & 15;
            int8_t   value;
            if (cr & CR_CLRA)
            {
                memset(spF.r, 0, sizeof(spF.r));
                spSilent = true;
            }
            if (cr & CR_CLR5)
                spF.r[B5] = spF.r[F5] = 0;
            if (!len)
                continue;
            value = (int8_t)spGetb(len);
            if ((cr & CR_DELTA) && (value & (1 << (len - 1))))
                value = (int8_t)(value | (int)(~0u << len));
            if (shf)
                value = (int8_t)(value << shf);
            spSilent = false;
            if (cr & CR_FIELD)
            {
                spF.r[prm] &= (uint8_t)~(~0u << shf);
                spF.r[prm] |= (uint8_t)value;
                continue;
            }
            if (cr & CR_DELTA)
            {
                spF.r[prm] = (uint8_t)(spF.r[prm] + value);
                continue;
            }
            spF.r[prm] = (uint8_t)value;
        }
        if (opcode == 0xF)
        {
            spSilent = true;
            spF.r[1] = SP_PER_PAUSE;
        }
        spRegdec();
        break;
    }
}

// One sample of the 12-pole filter (MAME's lpc12_t::update for one); false: the repeat count ran out first.
static bool spFilter(int16_t *out)
{
    bool     doInt = false;
    int16_t  samp = 0;
    if (spF.per)
    {
        if (spF.cnt <= 0)
        {
            spF.cnt += spF.per;
            samp = (int16_t)spF.amp;
            spF.rpt--;
            doInt = spF.interp;
            memset(spF.z_data, 0, sizeof(spF.z_data));
        }
        else
            spF.cnt--;
    }
    else
    {
        if (--spF.cnt <= 0)
        {
            doInt = spF.interp;
            spF.cnt = SP_PER_NOISE;
            spF.rpt--;
            memset(spF.z_data, 0, sizeof(spF.z_data));
        }
        bool bit = spF.rng & 1;
        spF.rng = (spF.rng >> 1) ^ (bit ? 0x4001 : 0);
        samp = (int16_t)(bit ? spF.amp : -spF.amp);
    }
    if (doInt)
    {
        spF.r[0] = (uint8_t)(spF.r[0] + spF.r[14]);
        spF.r[1] = (uint8_t)(spF.r[1] + spF.r[15]);
        spF.amp = (spF.r[0] & 0x1F) << ((spF.r[0] & 0xE0) >> 5);
        spF.per = spF.r[1];
    }
    if (spF.rpt <= 0)
        return false;
    for (int j = 0; j < 6; j++)
    {
        samp = (int16_t)(samp + ((spF.b_coef[j] * spF.z_data[j][1]) >> 9));
        samp = (int16_t)(samp + ((spF.f_coef[j] * spF.z_data[j][0]) >> 8));
        spF.z_data[j][1] = spF.z_data[j][0];
        spF.z_data[j][0] = samp;
    }
    *out = (int16_t)((samp > 8191 ? 8191 : samp < -8192 ? -8192 : samp) << 2);
    return true;
}

// The next sample at 10 kHz, as MAME's stream: a silent one while it is halted or pausing.
static int16_t spSample(void)
{
    for (int tries = 0; tries < 4; tries++)
    {
        if (spF.rpt <= 0)
            spMicro();
        if (spSilent && spF.rpt <= 0)
            return 0;
        int16_t s;
        if (spFilter(&s))
            return s;
    }
    return 0;
}

// Is it saying something (not halted, nor waiting with nothing to say)?
static inline bool spBusy(void)
{
    return !spHalted || !spLrq;
}

static uint16_t spRd(uint16_t a)
{
    if (a == 0x80)
        return spLrq;
    if (a == 0x81)
        return (spFifoHead - spFifoTail) >= 64 ? 0x8000 : 0;
    return 0x00FF;
}

static void spWr(uint16_t a, uint16_t v)
{
    if (a == 0x80)
    {
        if (!spLrq)
            return;                                 // Busy: dropped.
        spLrq = 0;
        spAld = (uint32_t)(v & 0xFF) << 4;
        return;
    }
    if (a == 0x81)
    {
        if (v & 0x400)
        {
            spReset();
            return;
        }
        if ((spFifoHead - spFifoTail) >= 64)
            return;
        spFifo[spFifoHead++ & 63] = v & 0x3FF;
    }
}
