/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809CPU_shadow.inl
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     The pico6809 READ SHADOW (design doc phase 6): a 64K copy of the host's RAM and ROM
//                  that M6809CPU_cycle serves PHYSICAL reads from, so the core never waits for the
//                  socket on them. The cycle still goes out on the bus exactly as the real chip runs it
//                  (same address, R/W, BA/BS, LIC, BUSY) - only the capture is skipped (or, in verify
//                  mode, compared later). Writes go through to the host AND into the shadow.
//
//                  Included in exactly two places, so the routing measured on the timing bench is the
//                  routing that ships:
//                    - src/M6809CPU.c (target and simulators), just above M6809CPU_cycle;
//                    - sim/pio6809/tb_bus.c (the PIO timing bench).
//
//                  Why: a read the core waits for is the bus engine's only synchronisation point, and C
//                  cannot turn a captured byte into the next descriptor within the ~40ns before the
//                  next cycle's address is due - every such read costs one $FFFF late-dummy (phase 5:
//                  32% of all cycles, ~68% of a real Dragon). Served from the shadow, nothing waits:
//                  the core runs ahead of the bus (up to the address FIFO's depth) and the PIO drains
//                  one descriptor per E cycle.
//
//                  COHERENCY. The shadow is only right if nothing but this CPU changes what a host
//                  address reads back. The rules are the Dragon 32/64's (and the CoCo 1/2's, same SAM),
//                  so the shadow is OFF unless the persona turns it on ("shadow": "on" | "verify"):
//                    - shadowable: PHYSICAL and PHYSICAL_VRAM blocks, $0000-$FEFF and the vectors
//                      $FFF0-$FFFF; never PHYSICAL_HW, never $FF00-$FFEF (PIAs, SAM, cartridge I/O);
//                    - lazy fill: the first read of a byte is a real capture, and fills it;
//                    - writes: below $8000 (RAM) the shadow takes the byte; $8000-$FEFF is ROM or a
//                      cartridge unless the SAM is in map type 1 (TY, all RAM), so there a write only
//                      INVALIDATES the byte (the next read captures what the host really holds);
//                      writes to $BFF0-$BFFF also drop the vectors (the SAM maps $FFF0-$FFFF there);
//                    - any access to the SAM's P1 / M0 M1 / TY bits ($FFD4-$FFD5, $FFDA-$FFDF) changes
//                      the memory map: all invalid (TY tracked for the write rule);
//                    - PIA1 port B bit 2 ($FF22, Dragon 64 ROM select) or its DDR/data select ($FF23
//                      bit 2) written with a new value: $8000-$FEFF and the vectors invalid;
//                    - a write to the cartridge I/O area $FF40-$FF5F (bank-switched cartridges):
//                      $C000-$FEFF invalid;
//                    - HALT / bus grant (BA/BS = 11: another master may write RAM), a host reset, a
//                      persona apply: all invalid;
//                    - Core 0's physical writes (dbgsh, memory tasks) go through the same rules.
//                  Video: the VDG only READS RAM (through the SAM), so CPU writes keep it coherent.
//                  Verify mode serves the shadow too, but also captures the byte and compares it later
//                  (target: in the bus layer, without waiting; simulators: at once): a mismatch is
//                  counted and corrected - a coherency rule missing for some host shows up as a count,
//                  not a silent crash (the pico6502's B2a lesson).
//
//                  HOOK POINT for drivers (per-address read substitution / I/O interception): this only
//                  routes PHYSICAL* blocks. A block a driver serves itself (FUNC, PTR, RAM, ROM, VRAM)
//                  never reaches the shadow. A driver that changes the host's mapping by a route these
//                  rules do not see calls M6809CPU_shadowInvalidate(lo, hi).
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write: phase 6 of the pico6809 plan.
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

#include <string.h>

#ifndef M6809SHD_RAM
#define M6809SHD_RAM(fn)           __not_in_flash_func(fn)
#endif

// The shadow and its validity bitmap: on-chip SRAM (every served read touches them; PSRAM through the
// XIP cache would put a cache miss on the hot path).
static uint8_t  s_m6809Shadow[65536];
static uint32_t s_m6809ShadowValid[65536 / 32];
static bool     s_m6809ShadowAny  = false;     // something is valid (makes repeated invalidates free)
static bool     s_m6809ShadowTy   = false;     // SAM map type 1 (all RAM) as last seen on the bus
static int16_t  s_m6809ShadowFF22 = -1;        // last byte written to $FF22 / $FF23 (-1 = none yet)
static int16_t  s_m6809ShadowFF23 = -1;

volatile uint8_t  g_m6809ShadowMode     = M6809_SHADOW_OFF;
volatile uint32_t g_m6809ShadowHits     = 0;   // reads served from the shadow
volatile uint32_t g_m6809ShadowFills    = 0;   // captured reads that filled it
volatile uint32_t g_m6809ShadowMismatch = 0;   // verify mode: a served byte the host disagreed with
volatile uint32_t g_m6809ShadowInvals   = 0;   // invalidations (whole map or a range)

static inline bool m6809ShadowValid(uint16_t a)
{
    return (s_m6809ShadowValid[a >> 5] >> (a & 31u)) & 1u;
}

static inline void m6809ShadowPut(uint16_t a, uint8_t v)
{
    s_m6809Shadow[a] = v;
    s_m6809ShadowValid[a >> 5] |= 1u << (a & 31u);
    s_m6809ShadowAny = true;
}

static inline void m6809ShadowDrop(uint16_t a)
{
    s_m6809ShadowValid[a >> 5] &= ~(1u << (a & 31u));
}

// Invalidate [lo, hi] (inclusive).
void M6809SHD_RAM(M6809CPU_shadowInvalidate)(uint16_t lo, uint16_t hi)
{
    if (!s_m6809ShadowAny || hi < lo)
        return;
    g_m6809ShadowInvals++;
    if (lo == 0 && hi == 0xFFFF)
    {
        memset(s_m6809ShadowValid, 0, sizeof(s_m6809ShadowValid));
        s_m6809ShadowAny = false;
        return;
    }
    uint32_t a = lo, e = (uint32_t) hi + 1u;
    while (a < e && (a & 31u))
        m6809ShadowDrop((uint16_t) a++);
    if (e - a >= 32u)
    {
        memset(&s_m6809ShadowValid[a >> 5], 0, ((e - a) >> 5) * sizeof(uint32_t));
        a += (e - a) & ~31u;
    }
    while (a < e)
        m6809ShadowDrop((uint16_t) a++);
}

// Verify mode: the host returned something other than the shadow's byte. Count it and take the host's
// value (the bus layer calls this for the captures it compares after the fact).
void M6809SHD_RAM(M6809CPU_shadowCorrect)(uint16_t addr, uint8_t hostVal)
{
    g_m6809ShadowMismatch++;
    m6809ShadowPut(addr, hostVal);
}

// Mode switch (persona apply, dbgsh): always starts from an empty shadow and the reset SAM state.
void M6809CPU_shadowSetMode(uint8_t mode)
{
    g_m6809ShadowMode = mode <= M6809_SHADOW_VERIFY ? mode : M6809_SHADOW_OFF;
    s_m6809ShadowAny  = true;
    M6809CPU_shadowInvalidate(0, 0xFFFF);
    s_m6809ShadowTy   = false;
    s_m6809ShadowFF22 = s_m6809ShadowFF23 = -1;
}

// The host was reset: the SAM and PIAs are back at their reset state (map type 0, ROM select default).
void M6809CPU_shadowHostReset(void)
{
    M6809CPU_shadowInvalidate(0, 0xFFFF);
    s_m6809ShadowTy   = false;
    s_m6809ShadowFF22 = s_m6809ShadowFF23 = -1;
}

// An access (any kind: the SAM decodes the address, not R/W) to $FFD4-$FFDF.
static void __attribute__((noinline)) M6809SHD_RAM(m6809ShadowSam)(uint16_t a)
{
    if (a == 0xFFD6 || a == 0xFFD7 || a == 0xFFD8 || a == 0xFFD9)
        return;                                         // R0 / R1: the clock rate only
    if (a == 0xFFDE) s_m6809ShadowTy = false;
    if (a == 0xFFDF) s_m6809ShadowTy = true;
    M6809CPU_shadowInvalidate(0, 0xFFFF);               // P1, M0, M1, TY: the map changed
}

// A write to $FF00-$FFFF (or $BFF0-$BFFF) that reached the host.
static void __attribute__((noinline)) M6809SHD_RAM(m6809ShadowIoWrite)(uint16_t a, uint8_t v)
{
    if ((a & 0xFFF0u) == 0xBFF0u)
    {
        M6809CPU_shadowInvalidate(0xFFF0, 0xFFFF);      // the SAM serves the vectors from here
        return;
    }
    if (a >= 0xFFD4 && a <= 0xFFDF)
        m6809ShadowSam(a);
    else if (a == 0xFF22 || a == 0xFF23)
    {
        int16_t *last = (a == 0xFF22) ? &s_m6809ShadowFF22 : &s_m6809ShadowFF23;
        if (*last < 0 || ((*last ^ v) & 0x04))
        {
            M6809CPU_shadowInvalidate(0x8000, 0xFEFF);  // Dragon 64 ROM select (PB2) may have moved
            M6809CPU_shadowInvalidate(0xFFF0, 0xFFFF);
        }
        *last = v;
    }
    else if (a >= 0xFF40 && a <= 0xFF5F)
        M6809CPU_shadowInvalidate(0xC000, 0xFEFF);      // cartridge I/O: a bank switch is possible
}

// A host write the shadow must follow (Core 1 routing below, or Core 0's single cycles).
static inline void m6809ShadowNoteWrite(uint16_t a, uint8_t v, bool shadowable)
{
    if (shadowable)
    {
        if (a < 0x8000 || (s_m6809ShadowTy && a < 0xFF00))
            m6809ShadowPut(a, v);                       // RAM
        else
            m6809ShadowDrop(a);                         // ROM / cartridge / vector: the host decides
    }
    if (a >= 0xFF00 || (a & 0xFFF0u) == 0xBFF0u)
        m6809ShadowIoWrite(a, v);
}

static inline bool m6809ShadowAble(uint16_t a, uint32_t type)
{
    return (type & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM)) && (a < 0xFF00 || a >= 0xFFF0);
}

// Core 0 single cycles (M6809CPU_read/write/fetchPhysicalMem): keep the shadow in step.
static void __attribute__((unused)) m6809ShadowCore0(t_M6809CPU *cpu, uint16_t a, bool write, uint8_t v)
{
    if (g_m6809ShadowMode == M6809_SHADOW_OFF)
        return;
    uint32_t mbp = cpu->_SRAM.membankPtr[a / MEMORY_BLOCK_SIZE];
    if ((mbp >> 24) == MEMBANK_TYPE_PTR)
        mbp = cpu->_PSRAM->memPtr[a];
    if (write)
        m6809ShadowNoteWrite(a, v, m6809ShadowAble(a, mbp >> 24));
    else if (a >= 0xFFD4 && a <= 0xFFDF)
        m6809ShadowSam(a);
}

//-------------------------------------------------------------------------------------------------------
// The PHYSICAL-block route of M6809CPU_cycle: one host bus cycle, the read served from the shadow when it
// can be. type = the block's MEMBANK_TYPE_* (one of the PHYSICAL ones). Returns the byte for the core.
//-------------------------------------------------------------------------------------------------------
static inline __attribute__((always_inline)) uint8_t m6809PhysCycle(t_M6809CPU *cpu, uint32_t desc, uint8_t data, uint32_t type)
{
    const uint8_t mode = g_m6809ShadowMode;
    if (__builtin_expect(mode == M6809_SHADOW_OFF, 0))
        return (M6809CPU_busCycle(cpu, desc, data));

    const uint32_t kind = M6809_DESC_KIND(desc);
    const uint16_t a    = M6809_DESC_ADDR(desc);
    const bool     able = m6809ShadowAble(a, type);

    if (kind == M6809_CYC_WRITE)
    {
        uint8_t r = M6809CPU_busCycle(cpu, desc, data);
        m6809ShadowNoteWrite(a, data, able);
        return (r);
    }
    if (!able || kind == M6809_CYC_DISCARD || kind == M6809_CYC_DUMMY)
    {
        if (a >= 0xFFD4 && a <= 0xFFDF)
            m6809ShadowSam(a);                          // a SAM bit toggled by a read
        return (M6809CPU_busCycle(cpu, desc, data));
    }
    if (m6809ShadowValid(a))
    {
        uint8_t v = s_m6809Shadow[a];
        g_m6809ShadowHits++;
        if (mode == M6809_SHADOW_VERIFY)
        {
            // The bus layer runs the read as it is (it may capture and compare later, returning v now);
            // a simulator's bus returns the host's byte at once and it is compared here.
            uint8_t r = M6809CPU_busCycle(cpu, desc | M6809_DESC_SHADOW, v);
            if (r != v)
            {
                M6809CPU_shadowCorrect(a, r);
                v = r;
            }
            return (v);
        }
        (void) M6809CPU_busCycle(cpu, M6809_DESC_REKIND(desc, M6809_CYC_DISCARD), 0);   // same pins, no capture
        return (v);
    }
    uint8_t r = M6809CPU_busCycle(cpu, desc, data);      // a real capture: fills the shadow
    m6809ShadowPut(a, r);
    g_m6809ShadowFills++;
    return (r);
}
