/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMsx2V99.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The MSX2's picture by a PICO9918 that is a V9938 (firmware v2.0)
//
//                  Included by NabuMsx2.c. With "V9938L" as the PICO9918's base VDP, it draws the picture: what the
//                  program writes to its VDP goes to the card too. All of it is still emulated here (VRAM,
//                  commands, status, interrupts), only the drawing is not, so that the picture can be ours again at
//                  any time: in the MSX's menu, or when a program scrolls as a V9958 does. Programs are told that it
//                  is a V9958 always: RoboCop scrolls by 8 dots and is slower on a V9938.
//
//                  The NABU has no ports 2 and 3 for it. The palette is written as the F18A's, which has
//                  the same 16 colours: unlocked for that, outside the picture. Its commands go on meanwhile.
//
//                  A command is done when both have done it. SRCH, POINT and LMCM are only ours.
//                  The frame flag comes at the end of the 192 or 212 lines (picFlagY), not at 240.
//                  Not shown: the vertical adjust of register 18.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define CD_NOWHERE      0xFFFFFFFFu

static bool      cdHave, cdOn, cdWant;          // The card is a V9938; it draws; it is to (the menu's choice).
static bool      cdHad;                         // It did until the MSX's menu came up.
static bool      cdPal, cdFall, cdBusy;         // Colours to write; ours from the next frame on; its command may go on.
static uint8_t   cdReg[47];                     // What its registers have, if cdKnown has their bit.
static uint64_t  cdKnown;
static uint16_t  cdPalHas[16];                  // Its colours.
static bool      cdPhased;                      // cdPhase is known.
static uint32_t  cdSplits, cdMissed, cdJumps, cdLate, cdLateMax;
static uint32_t  cdAddr;                        // Where its next byte goes, as the program counts (planar or not).

static void __func_in_RAM(cdW)(t_Z80CPU *cpu, uint8_t r, uint8_t v)
{
    f18Ctl(cpu, v);
    f18Ctl(cpu, 0x80 | r);
}

static void __attribute__((noinline)) cdSet(t_Z80CPU *cpu, uint8_t r, uint8_t v)
{
    if (((cdKnown >> r) & 1) && cdReg[r] == v)
        return;
    cdReg[r] = v;
    cdKnown |= 1ull << r;
    cdW(cpu, r, v);
}

// The status register that is read. A PICO9918 needs a moment to have it there.
static void __attribute__((noinline)) cdSelect(t_Z80CPU *cpu, uint8_t sr)
{
    if (((cdKnown >> 15) & 1) && cdReg[15] == sr)
        return;
    cdSet(cpu, 15, sr);
#ifndef NABU_HOST
    busy_wait_us_32(10);
#endif
}

static bool __attribute__((noinline)) cdWorking(t_Z80CPU *cpu)
{
    if (cdBusy)
    {
        cdSelect(cpu, 2);
        cdBusy = (Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 1) != 0;
    }
    return cdBusy;
}

// A byte that the program writes at a.
static void __func_in_RAM(cdVram)(t_Z80CPU *cpu, uint32_t a, uint8_t data)
{
    if (a != cdAddr)
    {
        cdSet(cpu, 14, (uint8_t)(a >> 14));
        f18Ctl(cpu, (uint8_t)a);
        f18Ctl(cpu, (uint8_t)(0x40 | ((a >> 8) & 0x3F)));
    }
    f18Writes++;
    Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, data);
    cdAddr = (vr[0] & 0x0C) ? (a + 1) & M2_VMASK : (a & 0x1C000) | ((a + 1) & 0x3FFF);
}

// Register 46, before our own command starts.
static void __attribute__((noinline)) cdCommand(t_Z80CPU *cpu, uint8_t data)
{
    int op = data >> 4;

    if (op == 4 || op == 6 || op == 0xA || (op < 4 && !cdBusy))
        return;
    if (op >= 4)
    {
        for (uint8_t r = 32; r < 46; r++)
            cdSet(cpu, r, r == 45 ? vr[r] & 0x0F : vr[r]);      // No expansion RAM.
        cdKnown &= ~((1ull << 34) | (1ull << 35) | (1ull << 38) | (1ull << 39) | (1ull << 42) | (1ull << 43) | (1ull << 44));
    }
    cdW(cpu, 46, data);
    cdBusy = op >= 4 && op != 0xB && op != 0xF;
}

// A register as the program writes it, vr[] having it already. Our interrupts, not the card's.
static void __attribute__((noinline)) cdRegister(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
    switch (r)
    {
        case 0:
            cdSet(cpu, 0, data & 0x0E);
            if ((data & 0x0C) == 0)
                cdW(cpu, 8, vr[8]);                     // Else it takes the tables' addresses as a TMS9918A does.
            break;
        case 1:
            cdSet(cpu, 1, data & 0x5F);
            break;
        case 25:
        case 26:
        case 27:
            if (r == 25 ? (data & 3) : data)
                cdFall = true;
            break;
        case 44:
            if ((cCmd & 0xF0) == 0xF0 || (cCmd & 0xF0) == 0xB0)
                cdW(cpu, 44, data);
            break;
        case 46:
            cdCommand(cpu, data);
            break;
        default:
            if (r < 14 || r == 18 || r == 23)
                cdSet(cpu, r, data);
            break;
    }
}

// Colours from first on, n of them.
static void __func_in_RAM(cdColour)(t_Z80CPU *cpu, int first, int n)
{
    cdW(cpu, 57, 0x1C);
    cdW(cpu, 57, 0x1C);
    cdW(cpu, 47, (uint8_t)(0xC0 | first));
    for (int i = first; i < first + n; i++)
    {
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, (uint8_t)(vPal[i] >> 8));
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, (uint8_t)vPal[i]);
    }
    cdW(cpu, 47, 0);
    cdW(cpu, 57, 0);
    for (int i = first; i < first + n; i++)
        cdPalHas[i] = vPal[i];
}

static void __attribute__((noinline)) cdColours(t_Z80CPU *cpu)
{
    cdPal = false;
    cdColour(cpu, 0, 16);
}

// The colours that it has not: first on, up to 4 of them. False: it has them all.
static bool __attribute__((noinline)) cdNext(int *first, int *n)
{
    int a = 0, b;
    while (a < 16 && cdPalHas[a] == vPal[a])
        a++;
    if (a == 16)
        return cdPal = false;
    b = a + 3 > 15 ? 15 : a + 3;
    while (cdPalHas[b] == vPal[b])
        b--;
    *first = a;
    *n     = b - a + 1;
    return true;
}

#ifndef NABU_HOST
// Where the card is, by its own clock: its frame flag as it came up (picEdge), a frame each cdFrame us (here * 16), 262.5
// lines of it. Two things go wrong with it unlocked: a line that it draws then is not a V9938's, and at its frame's end it
// takes an F18A's 192 lines for the height, all of the next picture lower by 10. So the colours go out
// - in the border, but not near that end: cdBorder(); or
// - in the picture between two lines, from cdPhase on, which is when it has drawn one (cdMeasure).
// The program waits for neither: what it writes next may be another page for RoboCop's panel, which was late by some lines.
#define CD_LINE256      ((cdFrame * 16 * 2) / 525)      // us * 256.
static uint32_t cdFrame = 16677 * 16;
static uint64_t cdEdgeWas;
static uint32_t cdPhase;                                // us * 256 from the flag, less whole lines.
static uint32_t cdAt, cdColAt, cdJumpAt;                // Its line; when all colours went; that before a picture out of place.
static int      cdOff;                                  // A line is drawn that long after we take it to start, us.
static int      cdPhaseFor, cdTries, cdAge;             // Frames that cdPhase is still good for; lines, frames that they wait.
static bool     cdUses;                                 // The program changes colours in the picture.

// us since the last flag. False: not known.
static bool __attribute__((noinline)) cdBeam(uint32_t *us)
{
    uint64_t now = time_us_64();
    if (picEdge != cdEdgeWas)
    {
        uint32_t d = (uint32_t)(picEdge - cdEdgeWas) * 16;
        if (d > cdFrame - 40 * 16 && d < cdFrame + 40 * 16)
            cdFrame += (int32_t)(d - cdFrame) / 16;
        cdEdgeWas = picEdge;
    }
    if (picEdge == 0 || now - picEdge > 500000)
        return false;
    *us = (uint32_t)(((now - picEdge) * 16) % cdFrame) / 16;
    return true;
}

static uint32_t cdLines(int half)                       // Half lines in us.
{
    return (uint32_t)half * (cdFrame / 16) / 525;
}

// Is it in the border, with time for 16 colours (2 lines)? Not near its line 240, nor near 262.5: its source has the frame's
// end at the second, but firmware 0.297 kept clear of only that one and the pictures jumped: it must be the first.
static bool __attribute__((noinline)) cdBorder(uint32_t us)
{
    uint32_t at = 2 * picFlagY + us * 525 / (cdFrame / 16);     // In half lines from the top border's first.
    cdAt = at / 2;
    return at <= 2 * 232 || (at >= 2 * 245 && at <= 2 * 254) || (at >= 525 + 6 && (int)at <= 525 + 2 * vTop - 10);
}

// When it has drawn a line: once in a while, at the picture's top, the program waiting two lines for it.
static void __attribute__((noinline)) cdMeasure(t_Z80CPU *cpu)
{
    uint32_t us, t0 = time_us_32();
    int      line = vY + 2;
    bool     low = false;
    cdSet(cpu, 19, (uint8_t)(line + vr[23]));
    cdSelect(cpu, 1);
    cdPhaseFor = 30;                                    // Again, if it does not come.
    while (time_us_32() - t0 < 320)
    {
        bool up = (Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL) & 1) != 0;
        if (up && low)
        {
            if (cdBeam(&us))
            {
                // A program's line interrupt is to have the time from this line's drawing to the next one's.
                cdOff      = (int)us - (int)cdLines(525 - 2 * (picFlagY - vTop) + 2 * line);
                picShift   = cdOff > -100 && cdOff < 100 ? cdOff : 0;
                cdPhase    = (us * 256) % CD_LINE256;
                cdPhaseFor = 600;
                cdPhased   = true;
            }
            return;
        }
        low = low || !up;
    }
    cdMissed++;
}

// Colours between two lines, if that is in the next (max) us.
static void __attribute__((noinline)) cdSplit(t_Z80CPU *cpu, uint32_t max)
{
    uint32_t us, wait;
    int      first, n;
    cdUses = true;
    if (!cdPhased || !cdBeam(&us) || us < cdLines(525 - 2 * (picFlagY - vTop) + 2) || us > cdFrame / 16 - cdLines(8) || !cdNext(&first, &n))
        return;
    wait = (cdPhase + 8 * 256 + CD_LINE256 - (us * 256) % CD_LINE256) % CD_LINE256 / 256;
    if (wait > CD_LINE256 / 256 - 10)                   // It is now, if not for long.
        wait = 0;
    if (wait > max)
        return;
    uint32_t t0 = time_us_32();
    while (time_us_32() - t0 < wait)
        tight_loop_contents();
    uint32_t irqs = save_and_disable_interrupts();
    cdColour(cpu, first, n);
    restore_interrupts(irqs);
    cdSplits++;
    cdTries = 0;
}

static void __attribute__((noinline)) cdPalLine(t_Z80CPU *cpu)
{
    uint32_t us;
    if (picY == 0)
    {
        cdAge = cdPal ? cdAge + 1 : 0;
        if (cdPhaseFor > 0)
            cdPhaseFor--;
    }
    if ((cdUses || !cdPhased) && cdPhaseFor == 0 && vY == 16 && (vr[1] & 0x40))
        cdMeasure(cpu);
    if (!cdPal)
    {
        cdTries = 0;
        return;
    }
    if (vY > vHeight || vY < 0 || !(vr[1] & 0x40))
    {
        if (cdAge > 20 || (cdBeam(&us) && us < cdFrame / 16 - cdLines(8) &&
                           (cdBorder(us) || (vY >= 0 && vY < vHeight && us > cdLines(525 - 2 * (picFlagY - vTop))))))
        {
            cdColAt = cdAt;
            cdColours(cpu);                             // (cdAge: no clock, then as well as we can.)
        }
    }
    else if (vY >= 0 && vY < vHeight)
        cdSplit(cpu, ++cdTries > 2 ? 64 : 4);
}
#else
static void cdPalLine(t_Z80CPU *cpu)
{
    int first, n;
    if (cdPal && picY < 237 && (vY > vHeight || (picY > 12 && !(vr[1] & 0x40))))
        cdColours(cpu);
    else if (cdPal && vY >= -2 && vY < vHeight - 3 && cdNext(&first, &n))
        cdColour(cpu, first, n);
}
#endif

// Is it one? Locked, as NabuF18A_Present() left it. On another (a TMS9918A too) register 15 is 7: as it was after it.
static bool __attribute__((noinline)) cdFind(t_Z80CPU *cpu)
{
    uint8_t s4, s1, r7 = NabuPC_VDPReg(7);
    cdKnown = 0;
    (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    cdSelect(cpu, 4);
    s4 = Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    cdSelect(cpu, 1);
    s1 = Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    cdSelect(cpu, 0);
    cdW(cpu, 7, r7);
    return (s4 & 0xFE) == 0xFE && ((s1 & 0x3E) == 0 || (s1 & 0x3E) == 4);
}

// It has the picture from now on: the first bytes of VRAM (all that it may not have), registers, colours.
static void __attribute__((noinline)) cdEnter(t_Z80CPU *cpu, uint32_t bytes)
{
    f18V9938 = true;
    (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    cdW(cpu, 57, 0x1C);                                 // What the F18A's pictures or the menu left in registers of its.
    cdW(cpu, 57, 0x1C);
    cdW(cpu, 56, 0);
    cdW(cpu, 50, 0);
    cdW(cpu, 49, 0);
    cdW(cpu, 48, 1);
    cdW(cpu, 51, 32);
    for (uint8_t r = 24; r <= 31; r++)
        cdW(cpu, r, r == 30 ? 31 : 0);
    cdW(cpu, 57, 0);
    cdKnown = 0;
    cdSet(cpu, 8, 0x0A);
    cdSet(cpu, 1, 0);
    cdSet(cpu, 0, 0x06);                                // Not planar: as vram[] has it.
    cdW(cpu, 45, 0);
    cdW(cpu, 15, 0);
    cdAddr = CD_NOWHERE;
    for (uint32_t a = 0; a < bytes; a++)
    {
        if ((a & 0x3FFF) == 0)
        {
            cdW(cpu, 14, (uint8_t)(a >> 14));
            f18Ctl(cpu, 0);
            f18Ctl(cpu, 0x40);
        }
        Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, vram[a]);
    }
    cdKnown = 0;
    cdAddr  = CD_NOWHERE;
    cdColours(cpu);
    cdSet(cpu, 15, 0);
    cdSet(cpu, 19, 0);
    for (uint8_t r = 2; r < 24; r++)
        if (r < 14 || r == 18 || r == 23)
            cdSet(cpu, r, vr[r]);
    cdRegister(cpu, 0, vr[0]);
    cdRegister(cpu, 1, vr[1]);
    cdFall = (vr[25] & 3) != 0 || vr[26] != 0 || vr[27] != 0;
}

// The menu's. Its command may go on first but for (end).
static void __attribute__((noinline)) cdLeave(t_Z80CPU *cpu, bool end)
{
#ifndef NABU_HOST
    for (uint32_t t0 = time_us_32(); !end && time_us_32() - t0 < 600000 && cdWorking(cpu);)
        tight_loop_contents();
#endif
    NabuF18A_NoV9938(cpu);
    cdKnown = 0;
    cdAddr  = CD_NOWHERE;
    cdBusy  = false;
}
