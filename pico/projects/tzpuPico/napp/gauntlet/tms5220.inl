// license:BSD-3-Clause
// copyright-holders:Frank Palazzolo, Aaron Giles, Jonathan Gevaryahu, Raphael Nabet, Couriersud, Michael Zapf
/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            tms5220.inl
// Description:     The TMS5220C, in Speak External only (a board with no VSM): MAME's tms5220.cpp, as NabuTi.c
//                  has it for the TI's TMS5200, with the 5220's tables (tms5110r.hxx: tms5220_coeff:
//                  TI_028X_LATER_ENERGY, TI_5220_PITCH, TI_5110_5220_LPC, TI_LATER_CHIRP, TI_INTERP) and the
//                  5220C's rate (its command 0x00/0x20, and two bits before a frame if its bit 2 is set).
//
//                  The board defines TMS_HOT. tmsWrite: a byte, when /WS goes low. tmsSample: the next sample.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

static bool            spTalk, spTalkd, spSpen, spDdis;
static uint8_t         spFifo[16], spFHead, spFCount, spFBits, spRate;
static uint8_t         spEIdx, spPIdx, spKIdx[10];
static int32_t         spE, spP, spK[10], spPrevE, spU[11], spX[10];
static uint16_t        spRng, spPitchCount;
static uint8_t         spIP, spPC, spSub;
static bool            spInhibit, spOldE, spOldP, spZpar, spUvZpar, spPitchZero;
static uint32_t        spFrames;
static uint32_t        spStarved;                       // Bits wanted from an empty FIFO while talking (for the log).

static const uint8_t spEnergyTab[16] = { 0, 1, 2, 3, 4, 6, 8, 11, 16, 23, 33, 47, 63, 85, 114, 0 };
static const uint8_t spPitchTab[64] = {
      0,  15,  16,  17,  18,  19,  20,  21,  22,  23,  24,  25,  26,  27,  28,  29,
     30,  31,  32,  33,  34,  35,  36,  37,  38,  39,  40,  41,  42,  44,  46,  48,
     50,  52,  53,  56,  58,  60,  62,  65,  68,  70,  72,  76,  78,  80,  84,  86,
     91,  94,  98, 101, 105, 109, 114, 118, 122, 127, 132, 137, 142, 148, 153, 159 };
static const int16_t spKTab[10][32] = {
    { -501, -498, -497, -495, -493, -491, -488, -482, -478, -474, -469, -464, -459, -452, -445, -437,
      -412, -380, -339, -288, -227, -158,  -81,   -1,   80,  157,  226,  287,  337,  379,  411,  436 },
    { -328, -303, -274, -244, -211, -175, -138,  -99,  -59,  -18,   24,   64,  105,  143,  180,  215,
       248,  278,  306,  331,  354,  374,  392,  408,  422,  435,  445,  455,  463,  470,  476,  506 },
    { -441, -387, -333, -279, -225, -171, -117,  -63,   -9,   45,   98,  152,  206,  260,  314,  368 },
    { -328, -273, -217, -161, -106,  -50,    5,   61,  116,  172,  228,  283,  339,  394,  450,  506 },
    { -328, -282, -235, -189, -142,  -96,  -50,   -3,   43,   90,  136,  182,  229,  275,  322,  368 },
    { -256, -212, -168, -123,  -79,  -35,   10,   54,   98,  143,  187,  232,  276,  320,  365,  409 },
    { -308, -260, -212, -164, -117,  -69,  -21,   27,   75,  122,  170,  218,  266,  314,  361,  409 },
    { -256, -161,  -66,   29,  124,  219,  314,  409 },
    { -256, -176,  -96,  -15,   65,  146,  226,  307 },
    { -205, -132,  -59,   14,   87,  160,  234,  307 } };
static const int8_t  spChirp[52] = {
    0x00, 0x03, 0x0f, 0x28, 0x4c, 0x6c, 0x71, 0x50, 0x25, 0x26, 0x4c, 0x44, 0x1a, 0x32, 0x3b, 0x13,
    0x37, 0x1a, 0x25, 0x1f, 0x1d };
static const uint8_t spKBits[10]  = { 5, 5, 4, 4, 4, 4, 4, 3, 3, 3 };
static const uint8_t spInterp[8]  = { 0, 3, 3, 3, 2, 2, 1, 1 };
static const uint8_t spReload[4]  = { 0, 2, 4, 6 };

static void tmsReset(void)
{
    spTalk = spTalkd = spSpen = spDdis = false;
    spFHead = spFCount = spFBits = 0;
    spRate = 0;
    spEIdx = spPIdx = 0;
    memset(spKIdx, 0, sizeof(spKIdx));
    spE = spP = spPrevE = 0;
    memset(spK, 0, sizeof(spK));
    memset(spU, 0, sizeof(spU));
    memset(spX, 0, sizeof(spX));
    spRng = 0x1FFF;
    spPitchCount = 0;
    spIP = 0;
    spPC = 0;
    spSub = 1;
    spInhibit = spPitchZero = false;
    spOldE = spOldP = spZpar = spUvZpar = true;
}

// Bits from the FIFO, a byte's lowest first; with no VSM, zeros otherwise.
static int TMS_HOT spBits(int n)
{
    int v = 0;
    while (n-- > 0)
    {
        int b = 0;
        if (spDdis && spFCount != 0)
        {
            b = (spFifo[spFHead] >> spFBits) & 1;
            if (++spFBits == 8)
            {
                spFBits = 0;
                spFHead = (spFHead + 1) & 15;
                spFCount--;
            }
        }
        else if (spDdis)
            spStarved++;
        v = (v << 1) | b;
    }
    return v;
}

static void TMS_HOT spParse(void)
{
    spUvZpar = spZpar = false;
    if (spRate & 4)                                     // The 5220C: this frame's length.
        spIP = spReload[spBits(2)];
    else
        spIP = spReload[spRate & 3];
    if (spDdis && spFCount == 0)                        // Nothing more to say.
    {
        spTalk = spSpen = false;
        return;
    }
    spEIdx = (uint8_t)spBits(4);
    if (spEIdx == 0 || spEIdx == 15)
        return;
    int rep = spBits(1);
    spPIdx   = (uint8_t)spBits(6);
    spUvZpar = spPIdx == 0;
    if (rep)
        return;
    for (int i = 0; i < 4; i++)
        spKIdx[i] = (uint8_t)spBits(spKBits[i]);
    if (spPIdx == 0)
        return;
    for (int i = 4; i < 10; i++)
        spKIdx[i] = (uint8_t)spBits(spKBits[i]);
}

static inline int32_t TMS_HOT spMul(int32_t a, int32_t b)
{
    while (a > 511) a -= 1024;
    while (a < -512) a += 1024;
    while (b > 16383) b -= 32768;
    while (b < -16384) b += 32768;
    return (a * b) >> 9;
}

// The sound of a sample, from the parameters as they are: the excitation and the lattice filter.
static int32_t TMS_HOT spSynth(void)
{
    int32_t exc, out;
    if (spOldP)
        exc = (spRng & 1) ? ~0x3F : 0x40;
    else
        exc = spChirp[spPitchCount >= 51 ? 51 : spPitchCount];
    for (int i = 0; i < 20; i++)
        spRng = (uint16_t)((spRng << 1) | (((spRng >> 12) ^ (spRng >> 3) ^ (spRng >> 2) ^ spRng) & 1));
    spU[10] = spMul(spPrevE, exc << 6);
    for (int i = 9; i >= 0; i--)
        spU[i] = spU[i + 1] - spMul(spK[i], spX[i]);
    for (int i = 9; i >= 1; i--)
        spX[i] = spX[i - 1] + spMul(spK[i - 1], spU[i - 1]);
    spX[0]  = spU[0];
    spPrevE = spE;
    out = spU[0];
    while (out > 16383) out -= 32768;
    while (out < -16384) out += 32768;
    return out > 2047 ? 2047 : out < -2048 ? -2048 : out;
}

// A sample more of the sound as it is, the chip's time not on (no interpolation, no frame, no FIFO): to stretch
// speech when the emulation is slower than the board. Its pitch goes on, so it is the same voice, slower.
static int32_t TMS_HOT __attribute__((unused)) tmsHold(void)
{
    int32_t out = spTalkd ? spSynth() : 0;
    spPitchCount++;
    if (spPitchCount >= spP || spPitchZero)
        spPitchCount = 0;
    spPitchCount &= 0x1FF;
    return out;
}

// -2048 to 2047.
static int32_t TMS_HOT tmsSample(void)
{
    int32_t out = 0;

    if (spTalkd)
    {
        if (spIP == 0 && spPC == 12 && spSub == 1)      // A new frame.
        {
            spParse();
            bool sil = spEIdx == 0, uv = spPIdx == 0;
            if (spEIdx == 15)
                spTalk = spSpen = false;
            spInhibit = (!spOldP && uv) || (spOldP && !uv) || (spOldE && !sil) || (spOldP && sil);
            spFrames++;
        }
        else if (spSub == 2)                            // Towards it.
        {
            int32_t keep = (spInhibit && spIP != 0) ? 0 : 1;
            int     sh = spInterp[spIP];
            if (spPC == 0)
            {
                if (spIP == 0)
                    spPitchZero = false;
                spE = (spE + (((spEnergyTab[spEIdx] - spE) * keep) >> sh)) * !spZpar;
            }
            else if (spPC == 1)
                spP = (spP + (((spPitchTab[spPIdx] - spP) * keep) >> sh)) * !spZpar;
            else if (spPC <= 11)
            {
                int k = spPC - 2;
                spK[k] = (spK[k] + (((spKTab[k][spKIdx[k]] - spK[k]) * keep) >> sh)) * !(k < 4 ? spZpar : spUvZpar);
            }
        }
        out = spSynth();
    }
    spSub++;
    if (spSub == 2 && spPC == 12)
    {
        if (spIP == 7 && spInhibit)
            spPitchZero = true;
        if (spIP == 7)
        {
            spOldE  = spEIdx == 0;
            spOldP  = spPIdx == 0;
            spTalkd = spTalk;
            if (!spTalk && spSpen)
                spTalk = true;
            if (!spTalkd && !spSpen)
                spDdis = false;                         // Done: a byte is a command again.
        }
        spSub = 1;
        spPC  = 0;
        spIP  = (spIP + 1) & 7;
    }
    else if (spSub == 3)
    {
        spSub = 1;
        spPC++;
    }
    spPitchCount++;
    if (spPitchCount >= spP || spPitchZero)
        spPitchCount = 0;
    spPitchCount &= 0x1FF;
    return out;
}

static bool TMS_HOT tmsBusy(void)
{
    return spSpen || spTalkd || spTalk;
}

// False: the FIFO is full, try again.
static bool TMS_HOT tmsWrite(uint8_t b)
{
    if (spDdis)                                         // Speak External: the FIFO's.
    {
        if (spFCount >= 16)
            return false;
        spFifo[(spFHead + spFCount) & 15] = b;
        spFCount++;
        if (!spSpen && spFCount > 8)                    // Enough to start.
        {
            spZpar = spUvZpar = true;
            spOldE = spOldP = true;
            spEIdx = spPIdx = 0;
            for (int i = 0; i < 10; i++)
                spKIdx[i] = (uint8_t)(i < 4 ? 0 : i < 7 ? 0xF : 0x7);
            spSpen = true;
        }
        return true;
    }
    switch (b & 0x70)
    {
        case 0x00:
        case 0x20:                                      // Set rate (the 5220C)
            spRate = (uint8_t)(b & 0x0F);
            break;
        case 0x60:                                      // Speak External: even while talking; the FIFO is cleared.
            spDdis  = true;
            spFHead = spFCount = spFBits = 0;
            spZpar  = spUvZpar = true;
            spOldE  = spOldP = true;
            spEIdx  = spPIdx = 0;
            for (int i = 0; i < 10; i++)
                spKIdx[i] = (uint8_t)(i < 4 ? 0 : i < 7 ? 0xF : 0x7);
            break;
        case 0x70:                                      // Reset
            tmsReset();
            break;
        default:                                        // Read Byte, Read and Branch, Load Address, Speak: no VSM.
            break;
    }
    return true;
}
