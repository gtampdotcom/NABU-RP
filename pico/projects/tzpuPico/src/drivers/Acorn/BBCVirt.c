/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCVirt.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     BBC-B driver VIRTUAL mode ("type": "VIRTUAL"). Identical to PHYSICAL except:
//
//                  RAM      $0000-$7FFF is the CPU's own, inside the pico (the SRAM shadow, see the
//                           VIRTUAL RAM WINDOW in M6502CPU.c): no bus cycle for any RAM access.
//                  VIDEO    the one other reader of BBC RAM is the video system (6845 CRTC + video ULA /
//                           SAA5050). The tracker below watches the registers that decide what it
//                           reads and keeps g_vidMap - the 256-byte pages whose writes must also go to
//                           the bus. A page entering the map whose host copy is stale is streamed out
//                           first.
//                  ROMS     at boot, every ROM not already overridden by a virtual socket - the OS and
//                           each physical sideways bank - is read from the bus into its PSRAM socket
//                           slot and that socket is enabled, so ROM code runs bus-free too. Sideways
//                           RAM (a test write sticks) and empty banks (no ROM header) stay physical.
//                  SPEED    "speed": real (paced to the host clock, 100%) or max.
//
//                  Everything else - I/O, the Tube, the 1MHz bus - is read and written on the bus
//                  exactly as in PHYSICAL mode, unless a virtual device already overrides it.
//
//                  Video address translation (B-em VIDEO.C): graphics byte = MA*8 + RA, and an address
//                  past $7FFF has the hardware-scroll screen size subtracted (IC32 C0/C1: 16K, 20K, 8K,
//                  10K); teletext (ULA control bit 1) reads ((MA & $800) << 3) | $3C00 | (MA & $3FF).
//                  The map is a STICKY UNION: it starts as the whole of $3000-$7FFF (boot behaves as
//                  PHYSICAL), grows with every displayed span, always includes the current mode's
//                  screen region [$8000 - size, $8000), and shrinks only at a mode change (ULA mode
//                  bits or the IC32 screen size). Hardware scrolling and double-buffered games
//                  therefore never leave the map.
//
//                  NB: #included insitu by M6502CPU.c after BBCModelB.c, whose statics it uses.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and#or modify
// it under the terms of the GNU General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "drivers/Acorn/BBCVirt.h"

#define BV_CRTC_REGS     18
#define BV_ULA_MODEBITS  0x1E                    // teletext, chars-per-line, CRTC clock (not flash/cursor).

static struct
{
    // Configuration.
    uint8_t  enable;
    uint8_t  paceMul;
    uint8_t  romCapture;
    uint16_t noCapture;                          // banks the user keeps physical.
    // Video tracker (Core 1, from the I/O write snoop).
    uint8_t  crtcAddr;
    uint8_t  crtc[BV_CRTC_REGS];
    uint8_t  ula;
    uint8_t  ic32;
    uint8_t  seenUla, seenCrtc;
    uint8_t  tracking;                           // both programmed at least once: the map is computed.
    uint8_t  resetPending;                       // after a mode change: CRTC spans REPLACE the map...
    uint8_t  pendRegs;                           // ...until the new start address (R12 = 1, R13 = 2) is in.
    uint32_t sticky[4];                          // the union the map is built from.
    uint32_t recomputes, modeResets, failOpens;
    // ROM capture results.
    uint16_t capRom, capRam, capEmpty, capSkip;
    uint8_t  osCaptured;
    uint32_t capUs;
} s_bv = { .paceMul = 1, .romCapture = 1 };
static uint8_t s_bvPhysLock = 1;                // PHYSICAL "timing": 1 locked (default), 0 free.

void BBCVirt_SetConfig(uint8_t enable, uint8_t paceMul, uint8_t romCapture)
{
    s_bv.enable     = enable ? 1u : 0u;
    s_bv.paceMul    = paceMul;
    s_bv.romCapture = romCapture ? 1u : 0u;
    s_bv.noCapture  = 0;
}

void BBCVirt_SetNoCapture(uint8_t bank)
{
    if (bank < 16)
        s_bv.noCapture |= (uint16_t) (1u << bank);
}

void BBCVirt_SetPhysTiming(uint8_t lock)
{
    s_bvPhysLock = lock ? 1u : 0u;
}

uint8_t BBCVirt_Enabled(void)
{
    return (s_bv.enable);
}

static uint8_t s_bvIoTiming = 1;                 // dbgsh 'bbc virt iotiming off' = A/B comparison.
static void bvIoAccess(t_M6502CPU *cpu, uint16_t addr, int wdata);

// Arm (or disarm) the pacing + I/O timing for the current mode. VIRTUAL: the speed setting.
// PHYSICAL: locked = paced to the host clock at 1x in short chunks (every wait is internal - the bus
// sees only the CPU's own cycles) and WITHOUT a catch-up debt (g_paceNoDebt: bus time is real time,
// so pico-served code never sprints and its I/O is always placed), free = unpaced. The hook is armed
// in every mode: unpaced (PHYSICAL free, VIRTUAL max) it only guards the sound chip's write pulse
// (see bvIoAccess).
static void bvArmTiming(void)
{
    g_paceMul      = s_bv.enable ? s_bv.paceMul : (s_bvPhysLock ? 1u : 0u);
    g_paceNoDebt   = (!s_bv.enable && s_bvPhysLock) ? 1u : 0u;
    g_paceChunk    = s_bv.enable ? 64u : 32u;
    g_ioAccessHook = s_bvIoTiming ? bvIoAccess : NULL;
}

void BBCVirt_DbgIoTiming(uint8_t on)
{
    s_bvIoTiming = on ? 1 : 0;
    bvArmTiming();
}

void BBCVirt_DbgPhysTiming(uint8_t lock)
{
    s_bvPhysLock = lock ? 1u : 0u;
    bvArmTiming();
}

void BBCVirt_DbgSpeed(uint8_t paceMul)
{
    s_bv.paceMul = paceMul;
    bvArmTiming();
}

//---------------------------------------------------------------------------------------------------
// Video map.
//---------------------------------------------------------------------------------------------------
static inline void bvMark(uint32_t m[4], uint32_t addr)
{
    uint32_t page = (addr & 0x7FFFu) >> 8;
    m[page >> 5] |= (1u << (page & 31u));
}

static void bvMarkRange(uint32_t m[4], uint32_t lo, uint32_t hi)     // [lo,hi), page granular.
{
    for (uint32_t a = lo & ~0xFFu; a < hi; a += 0x100u)
        bvMark(m, a);
}

// Screen size from IC32 C0 (latch bit 4) / C1 (bit 5): B-em's screenlen[] = 16K, 20K, 8K, 10K.
static uint32_t bvScreenLen(void)
{
    static const uint32_t len[4] = { 0x4000, 0x5000, 0x2000, 0x2800 };
    uint32_t idx = ((s_bv.ic32 >> 5) & 1u) | (((s_bv.ic32 >> 4) & 1u) << 1);
    return (len[idx]);
}

// The current mode's whole screen region (where the MOS puts the screen; hardware scrolling stays in it).
static void bvBase(uint32_t m[4])
{
    m[0] = m[1] = m[2] = m[3] = 0;
    if (s_bv.ula & 0x02)
        bvMarkRange(m, 0x7C00, 0x8000);
    else
        bvMarkRange(m, 0x8000u - bvScreenLen(), 0x8000);
}

// The pages the CRTC is displaying now, plus the current mode's screen region.
static bool bvCompute(uint32_t m[4])
{
    bool     ttx   = (s_bv.ula & 0x02) != 0;
    uint32_t chars = (uint32_t) s_bv.crtc[1] * (uint32_t) s_bv.crtc[6];
    uint32_t ma    = (((uint32_t) s_bv.crtc[12] << 8) | s_bv.crtc[13]) & 0x3FFFu;

    bvBase(m);

    if (chars == 0 || chars > 4096u)
        return (false);                          // not a sane display: caller fails open.
    for (uint32_t i = 0; i < chars; i++, ma = (ma + 1u) & 0x3FFFu)
    {
        uint32_t a;
        if (ttx)
            a = ((ma & 0x800u) << 3) | 0x3C00u | (ma & 0x3FFu);
        else
        {
            a = ma << 3;
            if (a & 0x8000u)
                a -= bvScreenLen();
        }
        bvMark(m, a);
    }
    return (true);
}

// Install a new map: stream every page that becomes visible while its host copy is stale.
static void bvApply(t_M6502CPU *cpu, const uint32_t newMap[4])
{
    for (uint32_t w = 0; w < 4; w++)
    {
        uint32_t grow = newMap[w] & ~g_vidMap[w] & g_vidStale[w];
        while (grow)
        {
            uint32_t bit = (uint32_t) __builtin_ctz(grow);
            grow &= grow - 1u;
            g_vidMap[w] |= (1u << bit);              // mapped first: the stream's writes are its own.
            M6502CPU_virtStreamPage(cpu, (w << 5) + bit);
        }
        g_vidMap[w] = newMap[w];
    }
}

// Events: a MODE change (ULA mode bits / IC32 screen size) or a CRTC display register write. A mode
// change installs the new mode's screen region at once and opens a REPLACE window: the MOS reprograms
// the CRTC after the mode bits, so spans computed from the old start address must not leak into the
// new map. Once the new start address is in (both R12 and R13 written) spans accumulate again - the
// sticky union that keeps hardware scrolling and double-buffered screens mapped.
static void bvRecompute(t_M6502CPU *cpu, bool modeChange, uint8_t crtcReg)
{
    uint32_t span[4];
    s_bv.recomputes++;
    if (!s_bv.seenUla || !s_bv.seenCrtc)
        return;                                  // until the MOS has programmed both: fail-open map.
    if (!s_bv.tracking)
    {
        s_bv.tracking = 1;                       // first real picture: replace the fail-open map.
        modeChange    = true;
    }
    if (modeChange)
    {
        s_bv.modeResets++;
        s_bv.resetPending = 1;
        s_bv.pendRegs     = 0;
        bvBase(s_bv.sticky);
        bvApply(cpu, s_bv.sticky);
        return;
    }
    if (crtcReg == 12) s_bv.pendRegs |= 1u;
    if (crtcReg == 13) s_bv.pendRegs |= 2u;
    bool sane = bvCompute(span);
    if (!sane)
    {
        s_bv.failOpens++;                        // unknown display: everything a screen can use.
        bvMarkRange(span, 0x3000, 0x8000);
    }
    if (s_bv.resetPending)
    {
        for (uint32_t w = 0; w < 4; w++)
            s_bv.sticky[w] = span[w];            // replace: the new mode's own picture only.
        if (sane && s_bv.pendRegs == 3u)
            s_bv.resetPending = 0;
    }
    else
        for (uint32_t w = 0; w < 4; w++)
            s_bv.sticky[w] |= span[w];
    bvApply(cpu, s_bv.sticky);
}

// I/O ACCESS TIMING (every read/write inside $FC00-$FEFF, before it is made). Two corrections so the
// paced speeds time I/O as a real BBC does:
//   1. 1MHz clock stretch. The 1MHz-bus devices stretch the CPU clock to meet a 1MHz edge - 1 or 2
//      extra 2MHz cycles by phase: FRED/JIM ($FC00-$FDFF) and the SHEILA groups $FE00 (CRTC, ACIA,
//      serial ULA), $FE40/$FE60 (System/User VIA) and $FEC0 (ADC). Video ULA/ROMSEL ($FE20), FDC,
//      Econet and Tube run at 2MHz. Uncharged, I/O-bound code (keyboard scans, sound writes through
//      the System VIA slow bus) ran ahead of the real machine. Mask bit n = group $FE00 + n*$20.
//   2. Real-time placement (M6502CPU_paceSync): the access waits for its cycle's real time, so
//      write-enable pulses and register spacing match the host (the SN76489 needs ~8us per write).
//   3. Sound-chip write pulse: the OS holds the SN76489's /WE low (System VIA latch bit 0 = 0, a
//      $FE40 write) for a fixed number of instructions - 8.25us at 2MHz against the chip's ~8us. A
//      CPU running faster shortens it below that and the chip ignores the byte: the power-on writes
//      that silence its four channels are lost and it buzzes; in play, notes land with the wrong
//      pitch or length. The write releasing /WE is held back, internally, until /WE has been low
//      for long enough in real time (no extra bus cycles). UNPACED modes (PHYSICAL free, VIRTUAL
//      max) rely on this alone, with a margin for the write FIFO's in-flight skew. PACED modes
//      place both writes (2.), which the guard then never trips; it stays armed as the backstop for
//      a write the pacer could not place (the CPU behind real time - a 1us timer tick's worth is
//      enough to lose the chip), and 'bbc virt' counts how often it was needed.
// In PHYSICAL locked the bus stretches the real cycle itself; the charge here keeps the pacer in step.
#define BV_SLOW_GROUPS   0x4Du
#define BV_SND_WE_US     12u             // unpaced: 8us minimum + margin for the write FIFO's in-flight skew.
#define BV_SND_WE_PACED_US 8u            // paced: the chip's minimum - a placed pulse (8.25us) never trips it.
static volatile uint32_t s_bvIoAcc = 0, s_bvIoSlow = 0, s_bvStretch = 0, s_bvSndHeld = 0;
static uint32_t s_bvSndWeAt = 0;         // real time (us) /WE was driven low.
static uint8_t  s_bvSndWeLow = 0;

static inline uint32_t bvNowUs(void)
{
    #ifndef BUILD_SIM
    return (timer_hw->timerawl);
    #else
    return (time_us_32());
    #endif
}

static void __not_in_flash_func(bvIoAccess)(t_M6502CPU *cpu, uint16_t addr, int wdata)
{
    // Latch writes: bits 0-2 = latch address, bit 3 = the value. Bit 0 is the sound chip's /WE.
    uint8_t sndWe = (wdata >= 0 && (addr & 0xFFEFu) == 0xFE40u && (wdata & 7) == 0) ? (uint8_t) (1u + ((wdata >> 3) & 1u)) : 0u;   // 1 = low, 2 = high.

    if (s_bv.enable || s_bvPhysLock)     // paced modes: the 1MHz charge and the real-time placement.
    {
        s_bvIoAcc++;
        if (addr < 0xFE00u || ((BV_SLOW_GROUPS >> ((addr >> 5) & 7u)) & 1u))
        {
            uint32_t st = 1u + (cpu->_M6502.cycles & 1u);
            cpu->_M6502.cycles += st;
            s_bvIoSlow++;
            s_bvStretch += st;
        }
        M6502CPU_paceSync(cpu);
    }

    // Sound /WE guard, after the placement so it measures the pulse as it will reach the bus.
    if (sndWe == 1u)
    {
        s_bvSndWeAt  = bvNowUs();        // /WE low: the chip starts taking the byte on port A.
        s_bvSndWeLow = 1;
    }
    else if (sndWe == 2u && s_bvSndWeLow)
    {
        uint32_t need = g_paceMul ? BV_SND_WE_PACED_US : BV_SND_WE_US;
        s_bvSndWeLow = 0;
        if ((uint32_t) (bvNowUs() - s_bvSndWeAt) < need)
        {
            s_bvSndHeld++;
            while ((uint32_t) (bvNowUs() - s_bvSndWeAt) < need)
                SIM_PACE_IDLE();
        }
    }
}

// I/O write snoop (every bus write inside $FC00-$FEFF, after it has gone to the bus).
static void bvSnoop(t_M6502CPU *cpu, uint16_t addr, uint8_t data)
{
    if (addr >= 0xFE00 && addr <= 0xFE07)        // 6845 CRTC (partially decoded).
    {
        if (!(addr & 1))
            s_bv.crtcAddr = (uint8_t) (data & 0x1F);
        else if (s_bv.crtcAddr < BV_CRTC_REGS)
        {
            uint8_t r = s_bv.crtcAddr;
            if (s_bv.crtc[r] == data && s_bv.seenCrtc)
                return;
            s_bv.crtc[r] = data;
            if (r == 1 || r == 6 || r == 12 || r == 13)
            {
                s_bv.seenCrtc = 1;
                bvRecompute(cpu, false, r);
            }
        }
    }
    else if (addr == 0xFE20 || addr == 0xFE22)   // video ULA control (A0 = 0). $FE24+ is left alone:
    {                                            // the Master 1770 board decodes there.
        bool modeChange = !s_bv.seenUla || ((s_bv.ula ^ data) & BV_ULA_MODEBITS);
        s_bv.ula     = data;
        s_bv.seenUla = 1;
        if (modeChange)
            bvRecompute(cpu, true, 0xFF);
    }
    else if ((addr & 0xFFEF) == 0xFE40)          // System VIA ORB ($FE40 / $FE50): addressable latch.
    {
        uint8_t old = s_bv.ic32;
        if (data & 0x08)
            s_bv.ic32 |= (uint8_t) (1u << (data & 7u));
        else
            s_bv.ic32 &= (uint8_t) ~(1u << (data & 7u));
        if ((old ^ s_bv.ic32) & 0x30)            // C0/C1: the screen size changed = a mode change.
            bvRecompute(cpu, true, 0xFF);
    }
}

//---------------------------------------------------------------------------------------------------
// ROM capture (one-shot, before the first instruction).
//---------------------------------------------------------------------------------------------------
static bool bvRomHeader(const uint8_t *img)
{
    uint32_t c = img[7];                         // the copyright offset the MOS itself checks.
    return (c + 3u < BBC_SW_SIZE && img[c] == 0x00 && img[c + 1] == '(' && img[c + 2] == 'C' && img[c + 3] == ')');
}

static void bvRomCapture(t_M6502CPU *cpu)
{
    uint32_t t0 = time_us_32();

    // OS ROM: $C000-$FBFF and the $FF00-$FFFF vectors (never the I/O window).
    if (!s_osSocket.enable)
    {
        uint8_t *slot = &cpu->_PSRAM->RAM[BBC_OS_SLOT];
        memset(slot, 0xFF, BBC_SW_SIZE);
        for (uint32_t a = 0xC000; a < 0x10000; a++)
            if (a < 0xFC00 || a >= 0xFF00)
                slot[a - 0xC000] = M6502CPU_readPhysicalMem(cpu, (uint16_t) a);
        if (slot[0x3FFD] >= 0xC0 && slot[0x3FFF] >= 0xC0)        // RESET + IRQ vectors in OS space.
        {
            s_osSocket.enable = 1;
            s_osSocket.ram    = 0;
            strcpy(s_osSocket.file, "(captured from the bus)");
            bbcMapOsSocket(cpu);
            bbcRestoreFeTaps(cpu);
            memcpy(&cpu->_PSRAM->RAM[BBC_OSREF_SLOT], slot, BBC_SW_SIZE);
            s_osWatch = 1;
            s_bv.osCaptured = 1;
        }
        else
            debugf("BBC VIRTUAL: OS ROM read back with no valid vectors (RESET=$%02X%02X) - left physical\n",
                   slot[0x3FFD], slot[0x3FFC]);
    }

    // Sideways banks: select each on the bus, read it, classify.
    for (uint32_t bank = 0; bank < BBC_SW_SOCKETS; bank++)
    {
        if (s_swSocket[bank].enable || (s_bv.noCapture & (1u << bank)) ||
            (s_masterMode && s_aliasMaskEn && bank < 12))     // Master mode shows 0-11 as empty.
        {
            s_bv.capSkip |= (uint16_t) (1u << bank);
            continue;
        }
        M6502CPU_writePhysicalMem(cpu, 0xFE30, (uint8_t) bank);
        uint8_t *slot = &cpu->_PSRAM->RAM[BBC_SW_POOL_BASE + bank * BBC_SW_SIZE];
        for (uint32_t a = 0; a < BBC_SW_SIZE; a++)
            slot[a] = M6502CPU_readPhysicalMem(cpu, (uint16_t) (0x8000 + a));
        if (!bvRomHeader(slot))
        {
            s_bv.capEmpty |= (uint16_t) (1u << bank);
            continue;
        }
        // Sideways RAM test: a write that sticks is RAM (restored at once) - it must stay physical
        // or the image would freeze it.
        const uint16_t ta = 0xBFFF;
        uint8_t orig = slot[ta - 0x8000];
        M6502CPU_writePhysicalMem(cpu, ta, (uint8_t) ~orig);
        uint8_t back = M6502CPU_readPhysicalMem(cpu, ta);
        if (back != orig)
        {
            M6502CPU_writePhysicalMem(cpu, ta, orig);
            s_bv.capRam |= (uint16_t) (1u << bank);
            continue;
        }
        s_swSocket[bank].enable  = 1;
        s_swSocket[bank].ram     = 0;
        s_swSocket[bank].fileofs = 0;
        s_swSocket[bank].persist = BBC_PERSIST_INHERIT;
        strcpy(s_swSocket[bank].file, "(captured from the bus)");
        s_swAny = 1;
        s_bv.capRom |= (uint16_t) (1u << bank);
    }
    if (s_bv.capRom)
        g_pageWriteHook = BBCModelB_PageWrite;
    s_swCurBank = 0xFE;                          // force a remap at the MOS's first ROMSEL write.
    s_bv.capUs  = time_us_32() - t0;
}

//---------------------------------------------------------------------------------------------------
// Init.
//---------------------------------------------------------------------------------------------------
void BBCVirt_Init(t_M6502CPU *cpu)
{
    static const char *speedName[2] = { "max", "real" };
    uint32_t full[4] = { 0, 0, 0, 0 };

    if (!s_bv.enable)
    {
        g_virtRamHi    = 0;
        g_ioWriteSnoop = NULL;
        bvArmTiming();                           // PHYSICAL: locked or free.
        debugf("BBC PHYSICAL: timing %s\n", s_bvPhysLock
               ? "locked to the machine's clock (waits internal, no extra bus cycles)" : "free (unpaced)");
        return;
    }
    memset(s_bv.crtc, 0, sizeof(s_bv.crtc));
    s_bv.seenUla = s_bv.seenCrtc = s_bv.tracking = s_bv.resetPending = s_bv.pendRegs = 0;
    s_bv.ula = s_bv.ic32 = s_bv.crtcAddr = 0;
    s_bv.capRom = s_bv.capRam = s_bv.capEmpty = s_bv.capSkip = 0;
    s_bv.osCaptured = 0;
    bvMarkRange(full, 0x3000, 0x8000);           // fail-open until the MOS programs the video.
    for (uint32_t w = 0; w < 4; w++)
        s_bv.sticky[w] = full[w];
    M6502CPU_virtArm(cpu, 0x8000, full);
    g_ioWriteSnoop = bvSnoop;
    bvArmTiming();
    if (s_bv.romCapture)
        g_preRunHook = bvRomCapture;
    debugf("BBC VIRTUAL: RAM $0000-$7FFF in the pico (no bus cycles), video RAM written through, speed %s%s\n",
           speedName[s_bv.paceMul ? 1 : 0],
           s_bv.romCapture ? ", physical ROMs captured at boot" : "");
}

//---------------------------------------------------------------------------------------------------
// dbgsh.
//---------------------------------------------------------------------------------------------------
static void bvRanges(void (*out)(const char *fmt, ...), const char *label, volatile uint32_t *m)
{
    out("  %s:", label);
    int n = 0;
    for (int p = 0; p < 128; )
    {
        if (!((m[p >> 5] >> (p & 31)) & 1u)) { p++; continue; }
        int q = p;
        while (q < 128 && ((m[q >> 5] >> (q & 31)) & 1u))
            q++;
        out(" $%04X-$%04X", p << 8, (q << 8) - 1);
        n += q - p;
        p = q;
    }
    out("%s (%d pages)\r\n", n ? "" : " none", n);
}

static void bvBanks(void (*out)(const char *fmt, ...), const char *label, uint16_t m)
{
    out("  %-10s", label);
    for (int b = 0; b < 16; b++)
        if (m & (1u << b))
            out(" %d", b);
    out("%s\r\n", m ? "" : " -");
}

void BBCVirt_DbgReport(void (*out)(const char *fmt, ...))
{
    static const char *speedName[2] = { "max", "real" };
    out("BBC VIRTUAL mode: %s\r\n", s_bv.enable ? "ON" : "off (PHYSICAL)");
    if (!s_bv.enable)
    {
        out("  PHYSICAL timing %s (paced waits %lu ms total)\r\n",
            s_bvPhysLock ? "locked to the machine's clock, bus time never caught up" : "free", (unsigned long) (g_paceWaitUs / 1000u));
        out("  I/O timing %s: %lu accesses, %lu at 1MHz, %lu stretch cycles charged, %lu sound /WE pulses held\r\n",
            g_ioAccessHook ? "on" : "off", (unsigned long) s_bvIoAcc, (unsigned long) s_bvIoSlow,
            (unsigned long) s_bvStretch, (unsigned long) s_bvSndHeld);
        return;
    }
    out("  speed %s (paced waits %lu ms total); RAM window $0000-$%04X\r\n",
        speedName[g_paceMul ? 1 : 0], (unsigned long) (g_paceWaitUs / 1000u),
        (unsigned) (g_virtRamHi ? g_virtRamHi - 1u : 0u));
    out("  RAM writes %lu, written through %lu (counters need 'buspipe stats on'), streamed %lu bytes\r\n",
        (unsigned long) g_virtWrites, (unsigned long) g_virtWrThru, (unsigned long) g_virtStreamed);
    out("  I/O timing %s: %lu accesses, %lu at 1MHz, %lu stretch cycles charged (paced: each placed in real time), %lu sound /WE pulses held\r\n",
        s_bvIoTiming ? "on" : "OFF", (unsigned long) s_bvIoAcc, (unsigned long) s_bvIoSlow, (unsigned long) s_bvStretch,
        (unsigned long) s_bvSndHeld);
    out("  ROM page image: %lu page fills (virtual ROM served from on-chip RAM)\r\n", (unsigned long) g_romFills);
    out("  video: ULA %02X, IC32 %02X (screen %luK), CRTC R1=%u R6=%u R9=%u start=$%04X%s\r\n",
        s_bv.ula, s_bv.ic32, (unsigned long) (bvScreenLen() / 1024u),
        s_bv.crtc[1], s_bv.crtc[6], s_bv.crtc[9],
        (unsigned) ((((unsigned) s_bv.crtc[12] << 8) | s_bv.crtc[13]) & 0x3FFF),
        (s_bv.seenUla && s_bv.seenCrtc) ? "" : " (not yet programmed - map fail-open)");
    out("  map recomputes %lu, mode resets %lu, fail-opens %lu\r\n",
        (unsigned long) s_bv.recomputes, (unsigned long) s_bv.modeResets, (unsigned long) s_bv.failOpens);
    bvRanges(out, "written through", g_vidMap);
    bvRanges(out, "host copy stale ", g_vidStale);
    out("  ROM capture: %s, OS %s, %lu ms\r\n", s_bv.romCapture ? "on" : "off",
        s_bv.osCaptured ? "captured" : (s_osSocket.enable ? "virtual socket" : "physical"),
        (unsigned long) (s_bv.capUs / 1000u));
    bvBanks(out, "captured", s_bv.capRom);
    bvBanks(out, "SWRAM", s_bv.capRam);
    bvBanks(out, "empty", s_bv.capEmpty);
    bvBanks(out, "skipped", s_bv.capSkip);
}

// Compare the image with the host's RAM for every page the video reads. Run with the CPU held.
int BBCVirt_DbgVerify(t_M6502CPU *cpu, void (*out)(const char *fmt, ...))
{
    int bad = 0, pages = 0;
    for (uint32_t p = 0; p < 128; p++)
    {
        if (!((g_vidMap[p >> 5] >> (p & 31)) & 1u))
            continue;
        pages++;
        uint32_t diff = 0, first = 0;
        for (uint32_t i = 0; i < 256; i++)
        {
            uint16_t a = (uint16_t) ((p << 8) + i);
            if (M6502CPU_readPhysicalMem(cpu, a) != M6502CPU_virtRead(a))
            {
                if (!diff)
                    first = a;
                diff++;
            }
        }
        if (diff)
        {
            bad++;
            if (bad <= 16)
                out("  page $%04X: %lu bytes differ (first $%04X)\r\n",
                    (unsigned) (p << 8), (unsigned long) diff, (unsigned) first);
        }
    }
    out("verify: %d of %d video pages differ from the image\r\n", bad, pages);
    return (bad);
}
