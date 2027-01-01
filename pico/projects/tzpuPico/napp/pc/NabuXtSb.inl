// NabuXtSb.inl - the PC plugin's AdLib and Sound Blaster (XT_SB, napp/pc), on the NABU's AY. Included by NabuXt.c.
//
// The AdLib: an OPL2 at 388h/389h (and the Sound Blaster's 228h/229h): its registers kept, its timers run in the PC's
// time (a program finds an AdLib by them), its status as an OPL2's. It is heard as the MoonSound is on the MSX
// (NabuMSX.c): once a frame its 9 channels' notes and envelopes (roughly: attack at once, decay, sustain, release)
// are worked out, and the loudest played as square waves, a bass first if there is one, on the AY's channels B and
// C, and A while the speaker is quiet. A channel keeps its voice while that is still among the loudest. The rhythm
// mode's drums are not heard.
//
// The Sound Blaster: a 2.0 at 220h, IRQ 7, DMA 1 (BLASTER=A220 I7 D1 T3): its DSP's reset, version, time constant,
// 8-bit DMA single-cycle and auto-init (and high-speed), silence, direct DAC, pause, speaker, IRQ, identification;
// the 8237's channels as far as it goes (address, count, page, mask, mode, status). Its samples, as many as the
// PC's time since the last NABU line gives, the last of them as channel C's volume (its tone and noise off), the
// AdLib's there again after. Every one of their ports takes the ISA bus's microsecond.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define OPL_PICK            6                           // The loudest, for the AY's channels to choose from.
#define OPL_QUIET           45.0f                       // dB of attenuation: not heard.
#define OPL_BASS            220.0f                      // Hz: below, a bass.
#define OPL_DT              (1.0f / 60.0f)
#define OPL_TICK1           382u                        // The timers' steps: 80 and 320 us of the PC's cycles.
#define OPL_TICK2           1527u
#define SB_IRQ              7
#define SB_HZ               4772727u                    // The PC's cycles a second.
#define SB_IDLE             (SB_HZ / 10)                // Direct DAC writes: channel C the AdLib's again after this.
enum { OPL_OFF = 0, OPL_DEC, OPL_REL };

static bool     sbOn = true;                            // The setting.
static uint8_t  oplIdx, opl[256], oplFlags;
static uint64_t oplT1At, oplT2At;
static uint16_t oplKey, oplEdge;                        // Keyed on now; keyed on since the last frame.
static uint8_t  oplPhase[9];
static float    oplEnv[9];                              // dB of attenuation.
static int8_t   oplFollow[3];                           // The voice each AY channel plays, or -1.
static uint16_t oplPer[3];                              // As written: 0xFFFF none.
static uint8_t  oplLvl[3];
static uint8_t  oplOwn, sbMix;                          // The AY's channels that are the AdLib's; the mixer as written.
static const uint8_t oplSlot[9] = { 0, 1, 2, 8, 9, 10, 16, 17, 18 };

static uint8_t  dspQ[16], dspQAt, dspQN;                // What it says, to be read at 22Ah.
static uint8_t  dspCmd, dspNeed, dspArg[2], dspArgN;
static bool     dspResetHi, dspDma, dspAuto, dspPause, dspSilent, dspSpeaker, dspIrq;
static uint8_t  dspTc = 0x83, dspTest, dspBusy;
static uint16_t dspBlock = 0x7FF;
static uint32_t dspLeft;
static uint64_t dspAt, dspFrac, dspDirectAt;
static int      dspLevel = -1;                          // The AY level played on channel C, or -1: C is the AdLib's.

static uint16_t dmaAddr[4], dmaCount[4], dmaBaseA[4], dmaBaseC[4];
static uint8_t  dmaPage[4], dmaMode[4], dmaMask = 0x0F, dmaStat;
static bool     dmaFf;

static int      pulLevel = -1;                          // The speaker's samples (pcPulse), on channel A: its level, or -1.

static void sbMixer(void)                               // Tones on but on a DAC channel C; noise off; A out, B in.
{
    uint8_t mix = (uint8_t)(0x78 | (dspLevel >= 0 ? 4 : 0) | (pulLevel >= 0 ? 1 : 0));
    if (mix != sbMix)
    {
        sbMix = mix;
        pcAy(7, mix);
    }
}

static void sbIsa(void)                                 // A port of theirs: the ISA bus's microsecond.
{
#ifdef XT_386
    cLeft -= (int32_t)((pcRate * 5u) >> 8);
#else
    cLeft -= 5;
#endif
}

// ---------------------------------------------------------------------------
// The AdLib
// ---------------------------------------------------------------------------
static uint8_t oplStatus(void)
{
    uint64_t now = pcNow();
    uint8_t  ctl = opl[4];
    if ((ctl & 0x41) == 0x01 && now - oplT1At >= (uint64_t)(256 - opl[2]) * OPL_TICK1)
        oplFlags |= 0x40;
    if ((ctl & 0x22) == 0x02 && now - oplT2At >= (uint64_t)(256 - opl[3]) * OPL_TICK2)
        oplFlags |= 0x20;
    return (uint8_t)((oplFlags ? oplFlags | 0x80 : 0) | 0x06);
}

static void oplWrite(uint8_t r, uint8_t v)
{
    if (r == 4)                                         // The timers: 80h clears their flags, else masks and starts.
    {
        uint64_t now = pcNow();
        if (v & 0x80)
        {
            oplFlags = 0;
            oplT1At  = oplT2At = now;
            return;
        }
        if ((v & 1) && !(opl[4] & 1))
            oplT1At = now;
        if ((v & 2) && !(opl[4] & 2))
            oplT2At = now;
        oplFlags &= (uint8_t)~(v & 0x60);
    }
    else if (r >= 0xB0 && r <= 0xB8)
    {
        uint16_t bit = (uint16_t)(1u << (r - 0xB0));
        if (v & 0x20)
        {
            if (!(oplKey & bit))
                oplEdge |= bit;
            oplKey |= bit;
        }
        else
            oplKey &= (uint16_t)~bit;
    }
    opl[r] = v;
}

static float oplRate(int r)                             // dB a second: 96 in 39 s at 1, twice as fast each step.
{
    return r == 0 ? 0.0f : 96.0f * (float)(1u << (r - 1)) / 39.28f;
}

// The Tandy's three voices and its noise (an SN76489 at C0h): the AY's tones are the same numbers. The noise is on the
// quietest voice's channel. The speaker has A while it sounds.
static uint16_t tsTone[4];
static uint8_t  tsVol[4] = { 15, 15, 15, 15 }, tsReg;
static bool     tsOn, tsNew;

static void tsOut(uint8_t v)
{
    int c;
    if (v & 0x80)
        tsReg = (v >> 4) & 7;
    c = tsReg >> 1;
    if (tsReg & 1)
        tsVol[c] = v & 15;
    else if (c == 3)
        tsTone[3] = v & 7;
    else if (v & 0x80)
        tsTone[c] = (uint16_t)((tsTone[c] & 0x3F0) | (v & 15));
    else
        tsTone[c] = (uint16_t)((tsTone[c] & 0x00F) | ((v & 0x3F) << 4));
    tsOn = tsNew = true;
}

static void tsOff(void)
{
    memset(tsVol, 15, sizeof(tsVol));
    if (tsOn)
        tsNew = true;
}

static void tsFrame(void)
{
    static bool spk;
    bool        now = pcAyOn || pulLevel >= 0;
    if (!tsNew && spk == now)
        return;
    tsNew = false;
    spk   = now;
    int     nc  = -1;
    uint8_t mix = (uint8_t)(0x78 | (pulLevel >= 0 ? 1 : 0));
    if (tsVol[3] < 15)
    {
        for (int c = spk ? 1 : 0; c < 3; c++)
            if (nc < 0 || tsVol[c] >= tsVol[nc])
                nc = c;
        mix &= (uint8_t)~(8 << nc);
        if (tsVol[nc] == 15)
            mix |= (uint8_t)(1 << nc);
        static const uint8_t per[3] = { 4, 8, 16 };     // 3.58 MHz / 512, 1024, 2048.
        pcAy(6, (tsTone[3] & 3) == 3 ? (uint8_t)(tsTone[2] / 8 > 31 ? 31 : tsTone[2] / 8 < 1 ? 1 : tsTone[2] / 8) : per[tsTone[3] & 3]);
    }
    if (mix != sbMix)
    {
        sbMix = mix;
        pcAy(7, mix);
    }
    for (int c = spk ? 1 : 0; c < 3; c++)
    {
        uint8_t  vol = c == nc && tsVol[3] < tsVol[c] ? tsVol[3] : tsVol[c];
        uint16_t per = tsTone[c] ? tsTone[c] : 0x400;
        pcAy((uint8_t)(c * 2), (uint8_t)per);
        pcAy((uint8_t)(c * 2 + 1), (uint8_t)(per >> 8));
        pcAy((uint8_t)(8 + c), vol == 15 ? 0 : (uint8_t)(15 - vol * 2 / 3));
        if (c == 0)
            pcAyKnown = false;
    }
}

static void oplFrame(void)
{
    uint8_t own = (uint8_t)((pcAyOn || pulLevel >= 0 ? 0 : 1) | 2 | (dspLevel >= 0 ? 0 : 4));
    if (tsOn)
    {
        tsFrame();
        return;
    }
    if (!sbOn)
        own = 0;
    for (int c = 0; c < 3; c++)
        if (((own & ~oplOwn) >> c) & 1)                 // Back from the speaker or the samples: written again.
        {
            oplFollow[c] = -1;
            oplPer[c]    = 0xFFFF;
            oplLvl[c]    = 0xFF;
        }
    oplOwn = own;

    float  att[9], freq[9];
    int8_t cand[9];
    int    n = 0;
    for (int v = 0; v < 9; v++)
    {
        uint16_t bit = (uint16_t)(1u << v);
        uint8_t  car = (uint8_t)(oplSlot[v] + 3);
        if ((opl[0xBD] & 0x20) && v >= 6)               // The rhythm mode's drums: not on the AY.
        {
            oplPhase[v] = OPL_OFF;
            continue;
        }
        int      dr   = opl[car + 0x60] & 15, rr = opl[car + 0x80] & 15;
        float    sl   = (opl[car + 0x80] >> 4) == 15 ? 93.0f : (float)((opl[car + 0x80] >> 4) * 3);
        bool     sus  = (opl[car + 0x20] & 0x20) != 0;
        uint32_t fnum = opl[0xA0 + v] | ((opl[0xB0 + v] & 3) << 8);
        int      blk  = (opl[0xB0 + v] >> 2) & 7;
        float    tl   = (float)(opl[car + 0x40] & 0x3F) * 0.75f;
        if (opl[0xC0 + v] & 1)                          // Both operators heard: the louder.
        {
            float tm = (float)(opl[oplSlot[v] + 0x40] & 0x3F) * 0.75f;
            if (tm < tl)
                tl = tm;
        }
        if (oplEdge & bit)
        {
            oplEnv[v]   = 0.0f;
            oplPhase[v] = OPL_DEC;
        }
        if (!(oplKey & bit) && oplPhase[v] == OPL_DEC)
            oplPhase[v] = OPL_REL;
        if (oplPhase[v] == OPL_OFF)
            continue;
        if (oplPhase[v] == OPL_DEC)
        {
            if (oplEnv[v] < sl)
            {
                oplEnv[v] += oplRate(dr) * OPL_DT;
                if (oplEnv[v] > sl)
                    oplEnv[v] = sl;
            }
            else if (!sus)
                oplEnv[v] += oplRate(rr) * OPL_DT;
        }
        else
            oplEnv[v] += oplRate(rr) * OPL_DT;
        if (oplEnv[v] >= 96.0f)
        {
            oplEnv[v] = 96.0f;
            if (!(oplKey & bit))
            {
                oplPhase[v] = OPL_OFF;
                continue;
            }
        }
        att[v]  = oplEnv[v] + tl;
        freq[v] = (float)fnum * 49716.0f / (float)(1u << (20 - blk));
        if (att[v] < OPL_QUIET && freq[v] > 30.0f && freq[v] < 8000.0f)
        {
            int k = n++;                                // By loudness.
            while (k > 0 && att[cand[k - 1]] > att[v])
            {
                cand[k] = cand[k - 1];
                k--;
            }
            cand[k] = (int8_t)v;
        }
    }
    oplEdge = 0;
    if (n > OPL_PICK)
        n = OPL_PICK;

    // The AY's channels: their voices kept while among the loudest, then a bass, then the loudest.
    int8_t pick[3] = { -1, -1, -1 };
    bool   used[OPL_PICK] = { false };
    bool   bass = false;
    for (int c = 0; c < 3; c++)
    {
        if (!((own >> c) & 1) || oplFollow[c] < 0)
            continue;
        for (int k = 0; k < n; k++)
            if (!used[k] && cand[k] == oplFollow[c])
            {
                used[k] = true;
                pick[c] = cand[k];
                bass   |= freq[cand[k]] < OPL_BASS;
            }
    }
    for (int c = 2; c >= 0; c--)                        // C and B first: A is the speaker's when it sounds.
    {
        if (!((own >> c) & 1) || pick[c] >= 0)
            continue;
        int best = -1;
        for (int k = 0; k < n && best < 0; k++)
            if (!used[k] && !bass && freq[cand[k]] < OPL_BASS)
                best = k;
        for (int k = 0; k < n && best < 0; k++)
            if (!used[k])
                best = k;
        if (best >= 0)
        {
            used[best] = true;
            pick[c]    = cand[best];
            bass      |= freq[cand[best]] < OPL_BASS;
        }
    }
    for (int c = 0; c < 3; c++)
    {
        if (!((own >> c) & 1))
            continue;
        oplFollow[c] = pick[c];
        uint16_t per = oplPer[c];
        uint8_t  lvl = 0;
        if (pick[c] >= 0)
        {
            float p = 1789773.0f / 16.0f / freq[pick[c]] + 0.5f;
            per = (uint16_t)(p < 1.0f ? 1 : p > 4095.0f ? 4095 : (int)p);
            float l = 15.0f - att[pick[c]] / 3.0f + 0.5f;
            lvl = (uint8_t)(l < 0.0f ? 0 : l > 15.0f ? 15 : (int)l);
        }
        if (per != oplPer[c])
        {
            oplPer[c] = per;
            pcAy((uint8_t)(c * 2), (uint8_t)per);
            pcAy((uint8_t)(c * 2 + 1), (uint8_t)(per >> 8));
            if (c == 0)
                pcAyKnown = false;                      // The speaker's tone: to be written again.
        }
        if (lvl != oplLvl[c])
        {
            oplLvl[c] = lvl;
            pcAy((uint8_t)(8 + c), lvl);
        }
    }
}

// ---------------------------------------------------------------------------
// The Sound Blaster's DSP, and the 8237
// ---------------------------------------------------------------------------
static void dspPut(uint8_t v)
{
    if (dspQN < sizeof(dspQ))
        dspQ[(dspQAt + dspQN++) & 15] = v;
}

static void dspLevelSet(int lvl)                        // Channel C: a sample's level, or (-1) the AdLib's again.
{
    if (lvl == dspLevel)
        return;
    bool was = dspLevel >= 0;
    dspLevel = lvl;
    sbMixer();
    pcAy(10, (uint8_t)(lvl < 0 ? 0 : lvl));
    if (!was || lvl < 0)
        oplLvl[2] = 0xFF;
}

static int dspAyLevel(uint8_t s)                        // 8 bits, unsigned: the AY's level, halfway between its steps.
{
    static const uint8_t edge[15] = { 0, 3, 4, 5, 7, 10, 14, 19, 27, 39, 54, 77, 109, 154, 218 };
    int vol = 0;
    while (vol < 15 && s >= edge[vol])
        vol++;
    return vol < 1 ? 1 : vol;
}

static void dspReset(void)
{
    dspDma = dspAuto = dspPause = dspSilent = dspSpeaker = dspIrq = false;
    dspQN = dspQAt = 0;
    dspNeed = dspArgN = 0;
    dspCmd  = 0;
    dspPut(0xAA);
    dspLevelSet(-1);
}

static void dspStart(uint32_t n, bool autoInit, bool silent)
{
    dspDma    = true;
    dspAuto   = autoInit;
    dspSilent = silent;
    dspPause  = false;
    dspLeft   = n;
    dspAt     = pcNow();
    dspFrac   = 0;
}

static void dspRun(void)                                // A command and its bytes.
{
    uint16_t w = (uint16_t)(dspArg[0] | (dspArg[1] << 8));
    switch (dspCmd)
    {
    case 0x10:                                          // Direct: the sample, now.
        dspDirectAt = pcNow();
        if (dspSpeaker)
            dspLevelSet(dspAyLevel(dspArg[0]));
        break;
    case 0x14: case 0x16: case 0x17: dspStart(w + 1u, false, false); break;
    case 0x1C: case 0x1F: case 0x90: dspStart(dspBlock + 1u, true, false); break;
    case 0x91: dspStart(dspBlock + 1u, false, false); break;
    case 0x20: dspPut(0x80); break;
    case 0x40: dspTc = dspArg[0]; break;
    case 0x48: dspBlock = w; break;
    case 0x80: dspStart(w + 1u, false, true); break;
    case 0xD0: dspPause = true; break;
    case 0xD4: dspPause = false; break;
    case 0xD1: dspSpeaker = true; break;
    case 0xD3: dspSpeaker = false; dspLevelSet(-1); break;
    case 0xD8: dspPut(dspSpeaker ? 0xFF : 0x00); break;
    case 0xDA: dspAuto = false; break;
    case 0xE0: dspPut((uint8_t)~dspArg[0]); break;
    case 0xE1: dspPut(2); dspPut(1); break;            // A 2.01.
    case 0xE4: dspTest = dspArg[0]; break;
    case 0xE8: dspPut(dspTest); break;
    case 0xF2: dspIrq = true; pic8Raise(SB_IRQ); break;
    default: break;
    }
}

static void dspWrite(uint8_t v)
{
    if (dspNeed > 0)
    {
        dspArg[dspArgN++] = v;
        if (--dspNeed == 0)
            dspRun();
        return;
    }
    dspCmd  = v;
    dspArgN = 0;
    switch (v)
    {
    case 0x10: case 0x40: case 0xE0: case 0xE4: case 0xE2: dspNeed = 1; break;
    case 0x14: case 0x16: case 0x17: case 0x24: case 0x48: case 0x74: case 0x75: case 0x76: case 0x77: case 0x80:
        dspNeed = 2; break;
    default: dspNeed = 0; break;
    }
    if (v == 0xE2)                                      // Its DMA identification: taken, not done.
        dspCmd = 0;
    if (dspNeed == 0)
        dspRun();
}

static bool dmaByte(int ch, uint8_t *v)                 // A byte from memory by the channel: false if it is masked.
{
    if (dmaMask & (1u << ch))
        return false;
    uint32_t a = ((uint32_t)dmaPage[ch] << 16) | dmaAddr[ch];
    *v = pcRead8(a & 0xFFFFF);
    dmaAddr[ch] = (uint16_t)((dmaMode[ch] & 0x20) ? dmaAddr[ch] - 1 : dmaAddr[ch] + 1);
    if (dmaCount[ch] == 0)                              // Its last: terminal count.
    {
        dmaStat |= (uint8_t)(1u << ch);
        if (dmaMode[ch] & 0x10)
        {
            dmaAddr[ch]  = dmaBaseA[ch];
            dmaCount[ch] = dmaBaseC[ch];
        }
        else
            dmaMask |= (uint8_t)(1u << ch);
    }
    else
        dmaCount[ch]--;
    return true;
}

static void pulLine(uint64_t now)                       // The speaker's samples: the last one's level.
{
    int lvl = -1;
    if ((pcPort61 & 3) == 3 && now - pcPulseAt < SB_HZ / 200)
        lvl = dspAyLevel((uint8_t)pcPulseLvl);
    else
        pcPulseLvl = -1;
    if (lvl == pulLevel)
        return;
    bool other = (lvl < 0) != (pulLevel < 0);
    pulLevel = lvl;
    if (other)
    {
        sbMixer();
        oplFollow[0] = -1;
        oplPer[0]    = 0xFFFF;
        oplLvl[0]    = 0xFF;
        oplOwn      &= (uint8_t)~1;
        tsNew        = tsOn;
    }
    if (lvl >= 0)
        pcAy(8, (uint8_t)lvl);
    else                                                // The tone's again, or nothing.
    {
        pcAyKnown = false;
        pcSpeaker();
    }
}

// Each NABU line: the samples the PC's time since gives.
static void sbLine(void)
{
    uint64_t now = pcNow(), el = now - dspAt;
    dspAt = now;
    if (pcPulseLvl >= 0 || pulLevel >= 0)
        pulLine(now);
    if (!sbOn)
        return;
    if (!dspDma)
    {
        if (dspLevel >= 0 && now - dspDirectAt > SB_IDLE)
            dspLevelSet(-1);
        return;
    }
    if (dspPause)
        return;
    dspFrac += el * (1000000u / (256u - dspTc));
    uint32_t n = (uint32_t)(dspFrac / SB_HZ);
    dspFrac %= SB_HZ;
    if (n > 256)
        n = 256;
    int     lvl = -2;
    uint8_t v   = 0x80;
    while (n-- > 0 && dspDma)
    {
        if (!dspSilent && !dmaByte(1, &v))
            break;                                      // Masked: it waits.
        lvl = dspSpeaker && !dspSilent ? dspAyLevel(v) : -1;
        if (--dspLeft == 0)
        {
            dspIrq = true;
            pic8Raise(SB_IRQ);
            if (dspAuto)
                dspLeft = dspBlock + 1u;
            else
                dspDma = false;
        }
    }
    if (lvl != -2)
    {
        dspDirectAt = now;
        dspLevelSet(lvl);
    }
}

// Their ports: the value, or -1 if not theirs.
static int sbIn(uint16_t port)
{
    if (port <= 0x0F)
    {
        int ch = (port >> 1) & 3;
        if (port < 8)
        {
            uint16_t w = (port & 1) ? dmaCount[ch] : dmaAddr[ch];
            uint8_t  b = (uint8_t)(dmaFf ? w >> 8 : w);
            dmaFf = !dmaFf;
            return b;
        }
        if (port == 0x08)
        {
            uint8_t s = dmaStat;
            dmaStat &= 0xF0;
            return s;
        }
        return 0xFF;
    }
    switch (port)
    {
    case 0x87: return dmaPage[0];
    case 0x83: return dmaPage[1];
    case 0x81: return dmaPage[2];
    case 0x82: return dmaPage[3];
    case 0x388: case 0x228:
        sbIsa();
        return oplStatus();
    case 0x389: case 0x229:
        sbIsa();
        return 0xFF;
    case 0x22A:
    {
        sbIsa();
        if (dspQN == 0)
            return 0xFF;
        uint8_t v = dspQ[dspQAt];
        dspQAt = (dspQAt + 1) & 15;
        dspQN--;
        return v;
    }
    case 0x22C:
        sbIsa();
        // Ready for a command, but busy now and then while it plays, as the chip is: Creative's driver (CT-VOICE) waits
        // for that before it stops a sound.
        return dspDma && (++dspBusy & 7) == 0 ? 0xFF : 0x7F;
    case 0x22E:
        sbIsa();
        dspIrq = false;                                 // The interrupt seen.
        return dspQN ? 0xFF : 0x7F;
    case 0x220: case 0x221: case 0x222: case 0x223: case 0x226: case 0x224: case 0x225: case 0x227: case 0x22B: case 0x22D: case 0x22F:
        sbIsa();
        return 0xFF;
    default:
        return -1;
    }
}

static bool sbOut(uint16_t port, uint8_t v)
{
    if (port <= 0x0F)
    {
        int ch = (port >> 1) & 3;
        if (port < 8)
        {
            uint16_t *w = (port & 1) ? &dmaCount[ch] : &dmaAddr[ch];
            uint16_t *b = (port & 1) ? &dmaBaseC[ch] : &dmaBaseA[ch];
            *w = dmaFf ? (uint16_t)((*w & 0xFF) | (v << 8)) : (uint16_t)((*w & 0xFF00) | v);
            *b = *w;
            dmaFf = !dmaFf;
            return true;
        }
        switch (port)
        {
        case 0x0A: dmaMask = (uint8_t)((v & 4) ? dmaMask | (1u << (v & 3)) : dmaMask & ~(1u << (v & 3))); break;
        case 0x0B: dmaMode[v & 3] = v; break;
        case 0x0C: dmaFf = false; break;
        case 0x0D: dmaFf = false; dmaMask = 0x0F; dmaStat = 0; break;
        case 0x0E: dmaMask = 0; break;
        case 0x0F: dmaMask = v & 15; break;
        default: break;
        }
        return true;
    }
    switch (port)
    {
    case 0x87: dmaPage[0] = v; return true;
    case 0x83: dmaPage[1] = v; return true;
    case 0x81: dmaPage[2] = v; return true;
    case 0x82: dmaPage[3] = v; return true;
    case 0x388: case 0x228:
        sbIsa();
        oplIdx = v;
        return true;
    case 0x389: case 0x229:
        sbIsa();
        oplWrite(oplIdx, v);
        return true;
    case 0x226:
        sbIsa();
        if (dspResetHi && !(v & 1))
            dspReset();
        dspResetHi = (v & 1) != 0;
        return true;
    case 0x22C:
        sbIsa();
        dspWrite(v);
        return true;
    case 0x220: case 0x221: case 0x222: case 0x223: case 0x224: case 0x225: case 0x227: case 0x22A: case 0x22B: case 0x22D: case 0x22E: case 0x22F:
        sbIsa();
        return true;
    default:
        return false;
    }
}

static void sbStart(void)
{
    tsOn = tsNew = false;
    memset(tsVol, 15, sizeof(tsVol));
    memset(opl, 0, sizeof(opl));
    oplKey = oplEdge = 0;
    oplFlags = 0;
    memset(oplPhase, 0, sizeof(oplPhase));
    for (int c = 0; c < 3; c++)
    {
        oplFollow[c] = -1;
        oplPer[c]    = 0xFFFF;
        oplLvl[c]    = 0xFF;
    }
    oplOwn = 0;
    dspLevel = -1;
    pulLevel = -1;
    dspReset();
    dspQN = 0;                                          // Not reset by a program: nothing to say.
    dmaMask = 0x0F;
    dmaStat = 0;
    dmaFf   = false;
    sbMix   = 0xFF;
    sbMixer();
    pcAy(9, 0);
    pcAy(10, 0);
}

static void sbAgain(void)                               // After the plugin's menu, which silenced the AY.
{
    sbMix = 0xFF;
    sbMixer();
    for (int c = 0; c < 3; c++)
    {
        oplPer[c] = 0xFFFF;
        oplLvl[c] = 0xFF;
    }
    if (dspLevel >= 0)
        pcAy(10, (uint8_t)dspLevel);
    pcAyKnown = false;
    pcSpeaker();
}

static void sbSet(bool on)                              // The setting: at once.
{
    sbOn = on;
    if (!on)
    {
        dspDma = false;
        dspLevelSet(-1);
        if (oplOwn & 1)
            pcAy(8, 0);
        pcAy(9, 0);
        pcAy(10, 0);
        oplOwn = 0;
    }
}
