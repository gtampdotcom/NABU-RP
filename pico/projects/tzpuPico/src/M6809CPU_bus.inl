/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809CPU_bus.inl
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     The pico6809 TARGET BUS LAYER: the bus-layer API of M6809CPU.h implemented on the
//                  M6809.pio engine (design doc phase 5).
//
//                  Included in exactly two places, so that what is verified is what ships:
//                    - src/M6809CPU.c, in its target (#ifndef BUILD_SIM) section;
//                    - sim/pio6809 (the timing bench), compiled on the host against sim/pioemu's
//                      pico-sdk adapter, so these functions drive the REAL M6809.pio programs on a
//                      cycle-accurate PIO emulator. The bench overrides the M6809BUS_* hooks below.
//
//                  C makes no timing decision here: busCycle turns a descriptor into one FIFO word
//                  (one table load, an OR) and the PIO decides when it goes out, inserting a $FFFF
//                  late-dummy whenever the word is not there in time. Reads block on the latch FIFO
//                  (the only synchronisation point); WRITE / DUMMY / DISCARD return at once.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write: phase 5 of the pico6809 plan.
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

#include <hardware/pio.h>
#include <hardware/gpio.h>
#include <hardware/clocks.h>
#include "M6809.pio.h"

// Hooks the host bench overrides (it has no SIO block, no timer and no RAM sections).
#ifndef M6809BUS_GPIO_HI_IN
#include <hardware/structs/sio.h>
#define M6809BUS_GPIO_HI_IN()      (sio_hw->gpio_hi_in)          // GPIO 32-47, one load
#endif
#ifndef M6809BUS_NOW_US
#define M6809BUS_NOW_US()          time_us_32()
#endif
#ifndef M6809BUS_RAM
#define M6809BUS_RAM(fn)           __not_in_flash_func(fn)
#endif

// The PIO file repeats the pin map (pioasm has no #include); keep the two in step.
_Static_assert(M6809_PIO_PIN_A0 == M6809_PIN_A0 && M6809_PIO_PIN_D0 == M6809_PIN_D0, "M6809.pio pin map");
_Static_assert(M6809_PIO_PIN_RW == M6809_PIN_RW && M6809_PIO_PIN_BA == M6809_PIN_BA && M6809_PIO_PIN_BS == M6809_PIN_BS, "M6809.pio pin map");
_Static_assert(M6809_PIO_PIN_LIC == M6809_PIN_LIC && M6809_PIO_PIN_AVMA == M6809_PIN_AVMA && M6809_PIO_PIN_BUSY == M6809_PIN_BUSY, "M6809.pio pin map");
_Static_assert(M6809_PIO_PIN_Q == M6809_PIN_Q && M6809_PIO_PIN_E == M6809_PIN_E && M6809_PIO_PIN_nNMI == M6809_PIN_nNMI, "M6809.pio pin map");
_Static_assert(M6809_DESC_BA == (1u << 22) && M6809_DESC_BS == (1u << 21) && M6809_DESC_LIC == (1u << 19) && M6809_DESC_BUSY == (1u << 20),
               "the status table below indexes (desc >> 16) & 0x7F as kind:3 LIC BUSY BS BA");

// PIO / SM allocation (design doc section 5).
#define M6809BUS_PIO_ADDR          pio0            // GPIO base 0: A, status, E=31, Q=30
#define M6809BUS_SM_ADDR           0
#define M6809BUS_SM_LATCH          1
#define M6809BUS_PIO_LINES         pio1            // GPIO base 16: /NMI (36)
#define M6809BUS_SM_NMI            0
#define M6809BUS_SM_FLOAT          1
#define M6809BUS_PIO_DATA          pio2            // GPIO base 16: owns D0-D7; E/Q in 6809 mode
#define M6809BUS_SM_DATA           0
#define M6809BUS_SM_CLOCK          1
#define M6809BUS_SM_DETECT         2

// Word bits (see the layout in M6809.pio).
#define M6809BUS_W_RW              (1u << (M6809_PIN_RW - M6809_PIN_A0))
#define M6809BUS_W_BA              (1u << M6809_PIN_BA)
#define M6809BUS_W_BS              (1u << M6809_PIN_BS)
#define M6809BUS_W_LIC             (1u << M6809_PIN_LIC)
#define M6809BUS_W_BUSY            (1u << M6809_PIN_BUSY)
#define M6809BUS_W_K               (1u << M6809_PIO_WORD_K_BIT)
#define M6809BUS_W_M               (1u << M6809_PIO_WORD_M_BIT)

// Window defaults (design doc 2 / 3, MC6809E data sheet values - verify against the sheet):
//   HOLD : address and R/W must not change before socket E fall + tAH (20ns, all three speed grades);
//          + 10ns margin.
//   CLOSE: the address must be valid at the socket tAQ before Q rises. The fastest E-fall -> Q-rise on
//          the target host is the Dragon's address-dependent ROM cycle, 2 SAM ticks = 139.7ns; with the
//          1MHz part's tAQ (50ns) and 5ns margin: 85ns. (68B09E at 2MHz: 125 - 15 = 110ns - wider.)
// Board corners used to place the window (design doc 1.1; verify on the bench):
//   E return to GPIO31 through 1K + pin capacitance: 1..6ns.  '244 (U9/U10/U11, U16): 5..8ns.
#define M6809BUS_HOLD_NS_DEFAULT   30
#define M6809BUS_CLOSE_NS_DEFAULT  85
#define M6809BUS_ERET_MIN_NS       1
#define M6809BUS_ERET_MAX_NS       6
#define M6809BUS_T244_MIN_NS       5
#define M6809BUS_T244_MAX_NS       8
// 6809 (crystal) mode: E until a persona key supplies the crystal (phase 8).
#define M6809BUS_XTAL_E_HZ_DEFAULT 1000000u
// A read / flush that sees no progress for this long declares the bus dead (no E clock): reads then
// return $FF at once and a parked Core 1 stays responsive to Core 0, instead of spinning forever.
#define M6809BUS_TIMEOUT_US        20000u
#define M6809BUS_REVIVE_US         50000u

// Late-pattern keys: the BA/BS of the late-dummy. 0 = run (00); 2 = SYNC (BA); 3 = HALT/grant (BA BS).
#define M6809BUS_KEY_RUN           0
#define M6809BUS_KEY_SYNC          2
#define M6809BUS_KEY_HALT          3

// Statistics (dbgsh / bring-up).
volatile uint32_t g_m6809BusTimeouts    = 0;   // reads / flushes / pushes that hit M6809BUS_TIMEOUT_US
volatile uint32_t g_m6809BusLatchSkips  = 0;   // captures whose address was not the read's (dropped)
volatile uint32_t g_m6809BusStateSwitch = 0;   // late-pattern reloads (SYNC / HALT entry and exit)
// Phase 6 (run-ahead) statistics.
volatile uint32_t g_m6809BusSpecHit     = 0;   // speculative next reads the core then performed (absorbed)
volatile uint32_t g_m6809BusSpecMiss    = 0;   // ... it did not (an extra read of RAM/ROM on the bus)
volatile uint32_t g_m6809BusAbsorbed    = 0;   // core DUMMY cycles a late-dummy had already run
volatile uint32_t g_m6809BusVerified    = 0;   // verify-mode captures that agreed with the shadow
volatile uint32_t g_m6809BusCapLost     = 0;   // expected captures that never arrived
volatile uint32_t g_m6809BusPostWaits   = 0;   // POSTLIC samples that had to wait for their drive

// Phase 6: captures in flight. Every word pushed with K gets an entry, in push order; the latch returns
// the captures in the same order (bits 0-15 = the pads' address, checked). WANT = a read the core is
// waiting for; SKIP = a speculative read nobody asked for (yet); VERIFY = a shadow-served read whose byte
// (bits 24-31) is compared when the capture arrives.
#define M6809BUS_RING              16u             // power of two, > TX FIFO (8) + OSR + 1
#define M6809BUS_RING_OPT          6u              // optional captures (verify) only while fewer than this are in flight
#define M6809BUS_CAP_WANT          0u
#define M6809BUS_CAP_SKIP          1u
#define M6809BUS_CAP_VERIFY        2u
static uint32_t s_m6809BusRing[M6809BUS_RING];
static uint8_t  s_m6809BusRingH = 0, s_m6809BusRingT = 0;
static bool     s_m6809BusWantLost  = false;
// POSTLIC (M6809.h): SAMPLE-flagged words are pushed marked (bit 31 -> PIO0 irq 6 at their drive), and
// the sample the core takes right after is the pins at that drive.
static bool     s_m6809BusPost      = false;
static bool     s_m6809BusMarkOut   = false;   // a marked word is queued, its drive not yet sampled
static bool     s_m6809BusSnapValid = false;   // the lines as of that drive
static uint32_t s_m6809BusSnapHi    = 0;
static bool     s_m6809BusSnapNmi   = false;
// Speculative next read: after a read the core waits for that is an instruction's LAST cycle, the next
// cycle is a read at the core's PC (the opcode fetch, or an interrupt entry's discarded PC read - the
// same pins; src/test/M6809 checks the property). It is queued right behind the read, so it goes out on
// time while C is still waiting for the read's data (it is pushed the moment the read is seen driven).
static bool     s_m6809BusSpecOn    = true;
static bool     s_m6809BusSpecOut   = false;
static uint16_t s_m6809BusSpecAddr  = 0;
static uint8_t  s_m6809BusSpecSlot  = 0;
static int32_t  s_m6809BusSpecPend  = -1;      // address to speculate once the read is driven (-1 = none)
// Dummy absorption: a read the core waited for is usually followed by a $FFFF late-dummy (C too late for
// the next window). If the core's next cycle IS a plain dummy, that late-dummy was it.
static bool     s_m6809BusAbsorbArm = false;
static void     m6809BusPhase6Reset(void);

static uint32_t s_m6809BusTbl[128];            // pin-image status bits per (desc >> 16) & 0x7F
static uint8_t  s_m6809BusKey[128];            // late-pattern key per index
static uint8_t  s_m6809BusLateKey   = M6809BUS_KEY_RUN;
static bool     s_m6809BusAttached  = false;   // SMs configured and running
static bool     s_m6809BusOn        = false;   // busEnable(true) seen
static bool     s_m6809BusDead      = false;   // no progress: bus treated as absent
static bool     s_m6809BusEMode     = true;    // 6809E (host clock) vs 6809 (we generate E/Q)
static bool     s_m6809BusStrict    = false;   // AVMA mode (M6809.pio)
static bool     s_m6809BusLatchFall = false;   // read latch variant: false = pre-fall (default), true = at the fall
static uint16_t s_m6809BusHoldNs    = M6809BUS_HOLD_NS_DEFAULT;
static uint16_t s_m6809BusCloseNs   = M6809BUS_CLOSE_NS_DEFAULT;
static uint32_t s_m6809BusXtalHz    = M6809BUS_XTAL_E_HZ_DEFAULT;
static bool     s_m6809BusXtalExtal = false;
static uint32_t s_m6809BusDeadSince = 0;
static int      s_m6809BusOffAddr = -1, s_m6809BusOffLatch = -1, s_m6809BusOffData = -1, s_m6809BusOffClock = -1;
static int      s_m6809BusOffFloat = -1;
static const pio_program_t *s_m6809BusClockProg = NULL;
static const pio_program_t *s_m6809BusLatchProg = NULL;
static uint16_t s_m6809BusAddrInstr[32];       // the patched copy of m6809_addr
static pio_program_t s_m6809BusAddrProg;
static uint8_t  s_m6809BusLadder[5];           // T1, N, -, -, budget: for the log / the bench

//-------------------------------------------------------------------------------------------------------
// Tables and patterns.
//-------------------------------------------------------------------------------------------------------
static void m6809BusBuildTables(void)
{
    for (uint32_t idx = 0; idx < 128; idx++)
    {
        uint32_t kind = idx & 7u, w = 0;
        bool     lic = idx & 0x08u, busy = idx & 0x10u, bs = idx & 0x20u, ba = idx & 0x40u;
        if (kind != M6809_CYC_WRITE)
            w |= M6809BUS_W_RW;
        if (ba)   w |= M6809BUS_W_BA;
        if (bs)   w |= M6809BUS_W_BS;
        if (lic)  w |= M6809BUS_W_LIC;
        if (busy) w |= M6809BUS_W_BUSY;
        if (kind == M6809_CYC_READ || kind == M6809_CYC_FETCH || kind == M6809_CYC_OPERAND || kind == M6809_CYC_VECTOR)
            w |= M6809BUS_W_K;
        s_m6809BusTbl[idx] = w;
        s_m6809BusKey[idx] = ba ? (bs ? M6809BUS_KEY_HALT : M6809BUS_KEY_SYNC) : M6809BUS_KEY_RUN;
    }
}

// The late-dummy pin image for a run state: $FFFF, R/W high, LIC/AVMA/BUSY low, BA/BS per state.
static inline uint32_t m6809BusLatePattern(uint8_t key)
{
    return (0xFFFFu | M6809BUS_W_RW | ((key & 2u) ? M6809BUS_W_BA : 0u) | ((key & 1u) ? M6809BUS_W_BS : 0u));
}

// Window placement (see the m6809_addr banner). With E pad fall = cycle f:
//   R/W pulse on the pad at f + 4 + T1               -> HOLD bounds T1 (fast board corner)
//   last drive (the late-dummy) on the pad at f + 9 + T1 + 2N -> CLOSE bounds N (slow board corner)
// N is a 5-bit `set x` (<= 31: a window up to ~E fall + 220ns at 300MHz); T1 a 3-bit delay field.
static void m6809BusPlaceWindow(uint32_t sysHz)
{
    int32_t ps = (int32_t) (1000000000000ull / sysHz);              // ps per system cycle
    // The GPIO31 pad lags the socket E by the 1K return in 6809E mode; in 6809 mode it is our own output
    // and the socket E lags IT by U16 (the "return" delay is negative).
    int32_t eretMin = s_m6809BusEMode ? M6809BUS_ERET_MIN_NS : -M6809BUS_T244_MAX_NS;
    int32_t eretMax = s_m6809BusEMode ? M6809BUS_ERET_MAX_NS : -M6809BUS_T244_MIN_NS;
    int t1 = (int) (((((int32_t) s_m6809BusHoldNs - eretMin - M6809BUS_T244_MIN_NS) * 1000) + ps - 1) / ps) - 4;
    if (t1 < 0) t1 = 0;
    if (t1 > 7) t1 = 7;
    int budget = (int) ((((int32_t) s_m6809BusCloseNs - eretMax - M6809BUS_T244_MAX_NS) * 1000) / ps) - 9 - t1;
    int n = budget / 2;
    if (n < 0)  n = 0;
    if (n > 31) n = 31;

    for (uint i = 0; i < m6809_addr_program.length; i++)
        s_m6809BusAddrInstr[i] = m6809_addr_program_instructions[i];
    uint16_t *p = s_m6809BusAddrInstr;
    uint      r0 = m6809_addr_offset_addr_rung0;
    p[m6809_addr_offset_addr_fall] |= (uint16_t) (t1 << 8);
    p[r0 + 1] = (uint16_t) pio_encode_set(pio_x, (uint) n);
    if (s_m6809BusStrict)
    {
        // First poll: jmp pin (AVMA read back) -> have; the loop's poll a nop, so the loop only times the
        // window and the late-dummy lands at the same point in both modes.
        p[r0]     = (uint16_t) ((p[r0] & ~0x00E0u) | (6u << 5));
        p[r0 + 2] = (uint16_t) pio_encode_nop();
    }
    s_m6809BusAddrProg        = m6809_addr_program;
    s_m6809BusAddrProg.instructions = s_m6809BusAddrInstr;
    s_m6809BusLadder[0] = (uint8_t) t1; s_m6809BusLadder[1] = (uint8_t) n; s_m6809BusLadder[2] = 0;
    s_m6809BusLadder[3] = 0;            s_m6809BusLadder[4] = (uint8_t) (budget < 0 ? 0 : budget);
}

// Reload the late-dummy pattern (ISR) with the address SM stopped, then restart it at addr_top so it
// re-acquires a whole Q/E sequence - it can never resume mid-cycle and drive late. Called only with the
// TX FIFO and OSR empty (after a flush, or at attach): nothing queued can be disturbed. While it is
// stopped the pads keep the previous late-dummy, i.e. $FFFF.
static void M6809BUS_RAM(m6809BusLoadLate)(uint8_t key)
{
    PIO pio = M6809BUS_PIO_ADDR;
    pio_sm_set_enabled(pio, M6809BUS_SM_ADDR, false);
    pio_sm_put(pio, M6809BUS_SM_ADDR, m6809BusLatePattern(key));
    pio_sm_exec(pio, M6809BUS_SM_ADDR, pio_encode_pull(false, true));
    pio_sm_exec(pio, M6809BUS_SM_ADDR, pio_encode_mov(pio_isr, pio_osr));
    pio_sm_exec(pio, M6809BUS_SM_ADDR, pio_encode_out(pio_null, 32));
    pio_sm_exec(pio, M6809BUS_SM_ADDR, pio_encode_jmp((uint) s_m6809BusOffAddr + m6809_addr_offset_addr_top));
    s_m6809BusLateKey = key;
    pio_sm_set_enabled(pio, M6809BUS_SM_ADDR, true);
}

// BUSFLOAT (GPIO35, active high). Bus off (power-up, busEnable(false)): SIO drives it high. Bus on: the
// m6809_float SM owns it and floats the bus for the BA/BS = 11 cycles only, in step with the address SM.
static void m6809BusApplyFloat(void)
{
    gpio_put(M6809_PIN_BUSFLOAT, 1);
    if (s_m6809BusOn)
        gpio_set_function(M6809_PIN_BUSFLOAT, PIO_FUNCSEL_NUM(M6809BUS_PIO_LINES, M6809_PIN_BUSFLOAT));
    else
    {
        gpio_set_function(M6809_PIN_BUSFLOAT, GPIO_FUNC_SIO);
        gpio_set_dir(M6809_PIN_BUSFLOAT, GPIO_OUT);
    }
}

//-------------------------------------------------------------------------------------------------------
// Progress / timeouts.
//-------------------------------------------------------------------------------------------------------
static void m6809BusDeclareDead(const char *where)
{
    if (!s_m6809BusDead)
        debugf("6809 bus: no progress in %s for %lums - no E clock? Bus treated as absent (reads $FF)\r\n", where,
               (unsigned long) (M6809BUS_TIMEOUT_US / 1000u));
    s_m6809BusDead      = true;
    s_m6809BusDeadSince = M6809BUS_NOW_US();
    g_m6809BusTimeouts++;
}

// Spin helper: true while the caller should keep waiting, false once the timeout has passed. Reads the
// timer only every 4096 spins, so the common case (data within a bus cycle) costs no timer access.
static inline bool m6809BusSpin(uint32_t *spin, uint32_t *t0)
{
    uint32_t s = ++(*spin);
    if ((s & 4095u) == 0)
    {
        uint32_t now = M6809BUS_NOW_US();
        if (s == 4096u)
            *t0 = now;
        else if ((now - *t0) > M6809BUS_TIMEOUT_US)
            return false;
    }
    tight_loop_contents();
    return true;
}

// While dead: every M6809BUS_REVIVE_US see whether the address SM has drained what was stuck (E is
// back); if so drop stale captures and resume.
static bool m6809BusRevive(void)
{
    uint32_t now = M6809BUS_NOW_US();
    if ((now - s_m6809BusDeadSince) < M6809BUS_REVIVE_US)
        return false;
    s_m6809BusDeadSince = now;
    if (!pio_sm_is_tx_fifo_empty(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR))
        return false;
    while (!pio_sm_is_rx_fifo_empty(M6809BUS_PIO_ADDR, M6809BUS_SM_LATCH))
        (void) pio_sm_get(M6809BUS_PIO_ADDR, M6809BUS_SM_LATCH);
    m6809BusPhase6Reset();
    s_m6809BusDead = false;
    debugf("6809 bus: E clock back - bus resumed\r\n");
    return true;
}

//-------------------------------------------------------------------------------------------------------
// Phase 6: captures in flight, POSTLIC snapshots.
//-------------------------------------------------------------------------------------------------------
static void m6809BusPhase6Reset(void)
{
    s_m6809BusRingH = s_m6809BusRingT = 0;
    s_m6809BusWantLost = s_m6809BusMarkOut = s_m6809BusSnapValid = s_m6809BusSpecOut = s_m6809BusAbsorbArm = false;
    s_m6809BusSpecPend = -1;
}

static inline unsigned m6809BusRingDepth(void)
{
    return (uint8_t) (s_m6809BusRingT - s_m6809BusRingH);
}

static inline void m6809BusRingPush(uint16_t addr, uint32_t type, uint8_t val)
{
    s_m6809BusRing[s_m6809BusRingT++ & (M6809BUS_RING - 1u)] = (uint32_t) addr | (type << 16) | ((uint32_t) val << 24);
}

// One capture from the latch, matched against the ring. Returns true (byte in *out) if it is the WANT.
// A capture whose address is not in the ring is stale (dropped); entries passed over on the way to the
// matching one never got their capture (counted lost - and if that was the WANT, the caller gives up).
static bool M6809BUS_RAM(m6809BusTake)(uint32_t v, uint8_t *out)
{
    uint16_t ca = (uint16_t) v;
    uint8_t  h  = s_m6809BusRingH;
    while (h != s_m6809BusRingT && (uint16_t) s_m6809BusRing[h & (M6809BUS_RING - 1u)] != ca)
        h++;
    if (h == s_m6809BusRingT)
    {
        g_m6809BusLatchSkips++;
        return (false);
    }
    while (s_m6809BusRingH != h)
    {
        if (((s_m6809BusRing[s_m6809BusRingH & (M6809BUS_RING - 1u)] >> 16) & 0xFFu) == M6809BUS_CAP_WANT)
            s_m6809BusWantLost = true;
        g_m6809BusCapLost++;
        s_m6809BusRingH++;
    }
    uint32_t e = s_m6809BusRing[s_m6809BusRingH++ & (M6809BUS_RING - 1u)];
    uint8_t  d = (uint8_t) (v >> M6809_PIN_D0);
    switch ((e >> 16) & 0xFFu)
    {
    case M6809BUS_CAP_WANT:
        *out = d;
        return (true);
    case M6809BUS_CAP_VERIFY:
        if (d == (uint8_t) (e >> 24))
            g_m6809BusVerified++;
        else
            M6809CPU_shadowCorrect(ca, d);
        break;
    default:
        break;
    }
    return (false);
}

// Pop whatever has arrived (keeps the RX FIFO short; nothing waits here).
static inline void m6809BusDrain(void)
{
    uint8_t d;
    while (!pio_sm_is_rx_fifo_empty(M6809BUS_PIO_ADDR, M6809BUS_SM_LATCH))
        (void) m6809BusTake(pio_sm_get(M6809BUS_PIO_ADDR, M6809BUS_SM_LATCH), &d);
}

// The lines at the moment the marked word went out.
static inline void m6809BusSnap(void)
{
    s_m6809BusSnapHi  = M6809BUS_GPIO_HI_IN();
    s_m6809BusSnapNmi = pio_interrupt_get(M6809BUS_PIO_LINES, M6809_PIO_IRQ_NMI);
    if (s_m6809BusSnapNmi)
        pio_interrupt_clear(M6809BUS_PIO_LINES, M6809_PIO_IRQ_NMI);
    s_m6809BusSnapValid = true;
}

static void m6809BusDeclareDead(const char *where);
static inline bool m6809BusSpin(uint32_t *spin, uint32_t *t0);

// Wait for the WANT capture (the newest read the core is waiting for). While waiting, a marked word
// that goes out is sampled at once (a LIC read's POSTLIC sample is the pins at its drive, not at its
// capture a whole cycle later).
static uint8_t M6809BUS_RAM(m6809BusCollect)(void)
{
    uint32_t spin = 0, t0 = 0;
    uint8_t  d;
    for (;;)
    {
        while (pio_sm_is_rx_fifo_empty(M6809BUS_PIO_ADDR, M6809BUS_SM_LATCH))
        {
            if (s_m6809BusMarkOut && !s_m6809BusSnapValid && pio_interrupt_get(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_MARK))
            {
                m6809BusSnap();
                // The read is on the pads now: queue the speculative next read behind it. Pushed here,
                // not with the read, it can never land late in a window with AVMA announced late after
                // it - and it still has a whole E period before its own window.
                if (s_m6809BusSpecPend >= 0 && !pio_sm_is_tx_fifo_full(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR))
                {
                    uint16_t p = (uint16_t) s_m6809BusSpecPend;
                    pio_sm_put(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR, s_m6809BusTbl[M6809_CYC_FETCH] | p);
                    s_m6809BusSpecSlot = s_m6809BusRingT;
                    m6809BusRingPush(p, M6809BUS_CAP_SKIP, 0);
                    s_m6809BusSpecAddr = p;
                    s_m6809BusSpecOut  = true;
                }
                s_m6809BusSpecPend = -1;
            }
            if (!m6809BusSpin(&spin, &t0))
            {
                m6809BusDeclareDead("read");
                m6809BusPhase6Reset();
                return (0xFF);
            }
        }
        if (m6809BusTake(pio_sm_get(M6809BUS_PIO_ADDR, M6809BUS_SM_LATCH), &d))
            return (d);
        if (s_m6809BusWantLost)
        {
            s_m6809BusWantLost = false;
            return (0xFF);
        }
    }
}

// May the cycle after a blocking LIC read be speculated as a read at p? Only in PHYSICAL mode (every
// core cycle reaches the bus), not with HALT already asserted (the next cycle would be a halt), and only
// for code memory: p below the I/O page in a block that is RAM/ROM (host or ours) - never PHYSICAL_HW or
// a virtual device, so even a miss is a harmless read.
static inline bool m6809BusSpecOk(t_M6809CPU *cpu, uint16_t p)
{
    if (cpu->virtualMode || p >= 0xFF00 || !(M6809BUS_GPIO_HI_IN() & (1u << (M6809_PIN_nHALT - 32))))
        return (false);
    uint32_t type = cpu->_SRAM.membankPtr[p / MEMORY_BLOCK_SIZE] >> 24;
    if (type == MEMBANK_TYPE_PTR)
        type = cpu->_PSRAM->memPtr[p] >> 24;
    return ((type & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_RAM | MEMBANK_TYPE_ROM | MEMBANK_TYPE_VRAM)) != 0 &&
            !(type & (MEMBANK_TYPE_PHYSICAL_HW | MEMBANK_TYPE_FUNC)));
}

//-------------------------------------------------------------------------------------------------------
// The bus-layer API (M6809CPU.h).
//-------------------------------------------------------------------------------------------------------
void M6809BUS_RAM(M6809CPU_busFlush)(t_M6809CPU *cpu)
{
    (void) cpu;
    if (!s_m6809BusAttached || s_m6809BusDead)
        return;
    uint32_t spin = 0, t0 = 0;
    // 1. every word has left the FIFO (the last may still be in the OSR)...
    while (!pio_sm_is_tx_fifo_empty(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR))
        if (!m6809BusSpin(&spin, &t0))
        {
            m6809BusDeclareDead("flush");
            return;
        }
    // 2. ...then a late-dummy has been driven with NOTHING queued: that window opened after the E fall
    //    that ended the last real cycle, so every cycle is complete (and the data SM has released D0-7
    //    on that cycle's R/W pulse). The flag is cleared first so a stale one cannot satisfy the wait.
    pio_interrupt_clear(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_IDLE);
    spin = 0;
    while (!pio_interrupt_get(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_IDLE))
        if (!m6809BusSpin(&spin, &t0))
        {
            m6809BusDeclareDead("flush");
            return;
        }
    // 3. every capture is in: settle them. A speculative read still outstanding has run for nothing.
    m6809BusDrain();
    g_m6809BusCapLost += m6809BusRingDepth();
    s_m6809BusRingH = s_m6809BusRingT;
    if (s_m6809BusSpecOut)
    {
        s_m6809BusSpecOut = false;
        g_m6809BusSpecMiss++;
    }
    s_m6809BusAbsorbArm = false;
}

// SYNC / HALT entry or exit: the late-dummy must carry the run state's BA/BS (a HALT that flickered to
// BA=0 in a late cycle would also un-float the bus under a DMA host). Flushed first, so every earlier
// cycle ran with the old pattern and the new one only ever follows them. The address SM restarts at
// addr_top and needs a whole Q/E sequence before its next window, so the descriptor the caller pushes
// next is already queued there and goes out at the earliest drive point; the float follower then moves
// BUSFLOAT behind it.
static void __attribute__((noinline)) M6809BUS_RAM(m6809BusRunState)(t_M6809CPU *cpu, uint8_t key)
{
    if (!s_m6809BusAttached)
        return;
    M6809CPU_busFlush(cpu);
    m6809BusLoadLate(key);
    g_m6809BusStateSwitch++;
}

uint8_t M6809BUS_RAM(M6809CPU_busCycle)(t_M6809CPU *cpu, uint32_t desc, uint8_t data)
{
    uint32_t idx  = (desc >> 16) & 0x7Fu;
    uint32_t kind = idx & 7u;

    // Phase 6: a speculative read went out behind the last blocking LIC read. If this is the cycle it
    // predicted (a read at that address, no status bits), the bus has already run it.
    if (__builtin_expect(s_m6809BusSpecOut, 0))
    {
        s_m6809BusSpecOut = false;
        if ((uint16_t) desc == s_m6809BusSpecAddr && kind != M6809_CYC_WRITE && kind != M6809_CYC_DUMMY &&
            !(desc & (M6809_DESC_LIC | M6809_DESC_BUSY | M6809_DESC_BABS_MASK | M6809_DESC_SAMPLE)))
        {
            g_m6809BusSpecHit++;
            uint32_t *e = &s_m6809BusRing[s_m6809BusSpecSlot & (M6809BUS_RING - 1u)];
            bool     inRing = (uint8_t) (s_m6809BusSpecSlot - s_m6809BusRingH) < m6809BusRingDepth();
            if (desc & M6809_DESC_SHADOW)
            {
                if (inRing)
                    *e = (uint32_t) s_m6809BusSpecAddr | (M6809BUS_CAP_VERIFY << 16) | ((uint32_t) data << 24);
                return (data);
            }
            if (s_m6809BusTbl[idx] & M6809BUS_W_K)
            {
                if (!inRing)
                    return (0xFF);
                *e = (uint32_t) s_m6809BusSpecAddr | (M6809BUS_CAP_WANT << 16);
                return (m6809BusCollect());
            }
            return (0xFF);                                              // DISCARD: nothing to collect
        }
        g_m6809BusSpecMiss++;
    }
    // ... or a plain dummy right after a waited-for read, which a late-dummy has already run.
    if (__builtin_expect(s_m6809BusAbsorbArm, 0))
    {
        s_m6809BusAbsorbArm = false;
        if (kind == M6809_CYC_DUMMY && !(desc & (M6809_DESC_LIC | M6809_DESC_BUSY | M6809_DESC_SAMPLE)) &&
            s_m6809BusKey[idx] == s_m6809BusLateKey && pio_interrupt_get(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_IDLE))
        {
            g_m6809BusAbsorbed++;
            return (0xFF);
        }
    }

    if (__builtin_expect(s_m6809BusKey[idx] != s_m6809BusLateKey, 0))
        m6809BusRunState(cpu, s_m6809BusKey[idx]);
    if (__builtin_expect(s_m6809BusDead || !s_m6809BusAttached, 0))
        if (!s_m6809BusAttached || !m6809BusRevive())
            return (desc & M6809_DESC_SHADOW) ? data : 0xFF;

    uint32_t w = s_m6809BusTbl[idx] | (desc & 0xFFFFu);
    if ((desc & M6809_DESC_SAMPLE) && s_m6809BusPost)
        w |= M6809BUS_W_M;
    if (__builtin_expect((desc & M6809_DESC_SHADOW) != 0, 0) && m6809BusRingDepth() >= M6809BUS_RING_OPT)
        w &= ~M6809BUS_W_K;                                             // verify only while the latch keeps up
    if (s_m6809BusRingH != s_m6809BusRingT)
        m6809BusDrain();

    // Space in BOTH FIFOs first, then the data byte and its write word go in together: a timeout can
    // never leave an orphan byte that would shift every later write by one. The data FIFO CAN be full
    // while the address FIFO has room - for the few cycles between the address SM dispatching a write
    // (which frees an address slot) and the data SM pulling that write's byte - and a put into a full
    // FIFO is silently dropped (found on the bench: the 10th byte of a PSHS was lost).
    bool wr = kind == M6809_CYC_WRITE;
    if (__builtin_expect(pio_sm_is_tx_fifo_full(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR) ||
                         (wr && pio_sm_is_tx_fifo_full(M6809BUS_PIO_DATA, M6809BUS_SM_DATA)), 0))
    {
        uint32_t spin = 0, t0 = 0;
        while (pio_sm_is_tx_fifo_full(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR) ||
               (wr && pio_sm_is_tx_fifo_full(M6809BUS_PIO_DATA, M6809BUS_SM_DATA)))
            if (!m6809BusSpin(&spin, &t0))
            {
                m6809BusDeclareDead("push");
                return (desc & M6809_DESC_SHADOW) ? data : 0xFF;
            }
    }
    if (w & M6809BUS_W_M)
    {
        pio_interrupt_clear(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_MARK);    // only this word can set it now
        s_m6809BusMarkOut   = true;
        s_m6809BusSnapValid = false;
    }
    if (wr)
        pio_sm_put(M6809BUS_PIO_DATA, M6809BUS_SM_DATA, data);
    pio_sm_put(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR, w);
    if (!(w & M6809BUS_W_K))
        return (desc & M6809_DESC_SHADOW) ? data : 0xFF;               // WRITE / DUMMY / DISCARD / served: fire and forget
    if (desc & M6809_DESC_SHADOW)
    {
        m6809BusRingPush((uint16_t) desc, M6809BUS_CAP_VERIFY, data);   // compared when it arrives
        return (data);
    }

    // A read the core waits for: block for this cycle's capture (pushed at its E fall). The cycle after
    // an instruction's last read is the next opcode fetch at PC (or an interrupt entry's read of PC):
    // queue it right behind the read (once that is driven), so it is on time whatever C's turnaround.
    m6809BusRingPush((uint16_t) desc, M6809BUS_CAP_WANT, 0);
    // (Marked = LIC in PHYSICAL mode; the word goes out when m6809BusCollect sees the read driven.)
    if (s_m6809BusSpecOn && (w & M6809BUS_W_M) && kind == M6809_CYC_READ && !s_m6809BusStrict && m6809BusSpecOk(cpu, cpu->_M6809.pc))
        s_m6809BusSpecPend = cpu->_M6809.pc;
    uint8_t d = m6809BusCollect();
    s_m6809BusSpecPend = -1;                                            // read and drive seen together: no time to speculate
    if (!s_m6809BusSpecOut)
    {
        // From here a late-dummy (nothing queued after this read) sets IDLE: see the absorption above.
        pio_interrupt_clear(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_IDLE);
        s_m6809BusAbsorbArm = true;
    }
    return (d);
}

// Live line sampler: /IRQ /FIRQ /NMI /HALT from GPIO 32-36 in one load, plus a /NMI falling edge the PIO
// caught since the last sample (a pulse shorter than the gap between two samples would otherwise be lost;
// reporting it active once is exactly one edge to the core's detector).
uint8_t M6809BUS_RAM(M6809CPU_busLines)(t_M6809CPU *cpu)
{
    (void) cpu;
    uint32_t hi;
    bool     edge;
    if (__builtin_expect(s_m6809BusMarkOut, 0))
    {
        // POSTLIC: the core's sample for the marked (SAMPLE) cycle - the pins as that cycle went out.
        // Wait for its drive if it has not happened yet (C is ahead of the bus); the next cycle then
        // still has a whole E period to be queued.
        if (!s_m6809BusSnapValid)
        {
            uint32_t spin = 0, t0 = 0;
            bool     waited = false;
            while (!s_m6809BusDead && !pio_interrupt_get(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_MARK))
            {
                waited = true;
                if (!m6809BusSpin(&spin, &t0))
                {
                    m6809BusDeclareDead("line sample");
                    break;
                }
            }
            if (waited)
                g_m6809BusPostWaits++;
            m6809BusSnap();
        }
        s_m6809BusMarkOut = false;
    }
    if (s_m6809BusSnapValid)
    {
        s_m6809BusSnapValid = false;
        hi   = s_m6809BusSnapHi;
        edge = s_m6809BusSnapNmi;
    }
    else
    {
        hi   = M6809BUS_GPIO_HI_IN();
        edge = pio_interrupt_get(M6809BUS_PIO_LINES, M6809_PIO_IRQ_NMI);
        if (edge)
            pio_interrupt_clear(M6809BUS_PIO_LINES, M6809_PIO_IRQ_NMI);
    }
    t_Mc8 ln = 0;
    if (!(hi & (1u << (M6809_PIN_nIRQ  - 32)))) ln |= M6809_LINE_IRQ;
    if (!(hi & (1u << (M6809_PIN_nFIRQ - 32)))) ln |= M6809_LINE_FIRQ;
    if (!(hi & (1u << (M6809_PIN_nNMI  - 32)))) ln |= M6809_LINE_NMI;
    if (!(hi & (1u << (M6809_PIN_nHALT - 32)))) ln |= M6809_LINE_HALT;
    if (edge)
        ln |= M6809_LINE_NMIEDGE;                       // the PIO caught a falling edge: one edge, once
    return (ln);
}

// The same lines for a Core 0 display: no edge consumed, no POSTLIC sample disturbed, no waiting.
uint8_t M6809CPU_busLinesPeek(t_M6809CPU *cpu)
{
    (void) cpu;
    uint32_t hi = M6809BUS_GPIO_HI_IN();
    t_Mc8    ln = 0;
    if (!(hi & (1u << (M6809_PIN_nIRQ  - 32)))) ln |= M6809_LINE_IRQ;
    if (!(hi & (1u << (M6809_PIN_nFIRQ - 32)))) ln |= M6809_LINE_FIRQ;
    if (!(hi & (1u << (M6809_PIN_nNMI  - 32)))) ln |= M6809_LINE_NMI;
    if (!(hi & (1u << (M6809_PIN_nHALT - 32)))) ln |= M6809_LINE_HALT;
    if (pio_interrupt_get(M6809BUS_PIO_LINES, M6809_PIO_IRQ_NMI))
        ln |= M6809_LINE_NMIEDGE;
    return (ln);
}

bool M6809BUS_RAM(M6809CPU_busResetAsserted)(t_M6809CPU *cpu)
{
    (void) cpu;
    return (((M6809BUS_GPIO_HI_IN() >> (M6809_PIN_nRESET - 32)) & 1u) == 0);
}

void M6809CPU_busHostReset(t_M6809CPU *cpu, bool assert)
{
    (void) cpu;
    if (assert)
    {
        gpio_init(M6809_PIN_nRESET);
        gpio_put(M6809_PIN_nRESET, 0);
        gpio_set_dir(M6809_PIN_nRESET, GPIO_OUT);
    }
    else
    {
        gpio_set_dir(M6809_PIN_nRESET, GPIO_IN);  // hand the line back, pulled up.
        gpio_pull_up(M6809_PIN_nRESET);
    }
}

// BUSFLOAT release order: the bus goes on only once the SMs are running (busAttach), so the first thing
// the host sees is the address SM's $FFFF late-dummies, and the first descriptors flow behind them.
void M6809CPU_busEnable(t_M6809CPU *cpu, bool on)
{
    if (on && !s_m6809BusAttached)
    {
        debugf("6809 bus: BUSFLOAT stays high - the bus engine is not running\r\n");
        on = false;
    }
    if (on != s_m6809BusOn && s_m6809BusAttached && !s_m6809BusDead)
    {
        // Change the float at a cycle boundary, not mid-cycle: wait for the address SM's next idle
        // late-dummy (it has just driven $FFFF in quarter 1) and switch right behind it.
        M6809CPU_busFlush(cpu);
        pio_interrupt_clear(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_IDLE);
        uint32_t spin = 0, t0 = 0;
        while (!pio_interrupt_get(M6809BUS_PIO_ADDR, M6809_PIO_IRQ_IDLE))
            if (!m6809BusSpin(&spin, &t0))
            {
                m6809BusDeclareDead("enable");
                break;
            }
    }
    s_m6809BusOn = on;
    m6809BusApplyFloat();
    debugf("6809 bus: BUSFLOAT %s\r\n", on ? "low - bus driven" : "high - bus floated");
}

//-------------------------------------------------------------------------------------------------------
// Board bring-up.
//-------------------------------------------------------------------------------------------------------
static void m6809BusPinOut(uint pin, uint func)
{
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_set_function(pin, func);
    gpio_set_drive_strength(pin, GPIO_DRIVE_STRENGTH_4MA);
    gpio_set_slew_rate(pin, GPIO_SLEW_RATE_SLOW);     // less ground bounce on E/Q (see m6809_addr's lockout)
}

int M6809CPU_init_pio(void)
{
    // BUSFLOAT first: keep the bus floated (high) while everything else comes up.
    gpio_init(M6809_PIN_BUSFLOAT);
    gpio_put(M6809_PIN_BUSFLOAT, 1);
    gpio_set_dir(M6809_PIN_BUSFLOAT, GPIO_OUT);

    // Control inputs, pulled up (they are active low and the host may leave them undriven).
    const uint inPins[] = { M6809_PIN_nFIRQ, M6809_PIN_nIRQ, M6809_PIN_nHALT, M6809_PIN_nNMI, M6809_PIN_nRESET };
    for (size_t i = 0; i < sizeof(inPins) / sizeof(inPins[0]); i++)
    {
        gpio_init(inPins[i]);
        gpio_set_dir(inPins[i], GPIO_IN);
        gpio_pull_up(inPins[i]);
    }
    // E and Q, and GPIO27-29 (status outputs in 6809E mode, EXTAL/MRDY/DMA inputs in 6809 mode): plain
    // inputs until busAttach knows the clocking mode. E/Q have the board's 10K pull-downs.
    const uint modePins[] = { M6809_PIN_LIC, M6809_PIN_AVMA, M6809_PIN_BUSY, M6809_PIN_Q, M6809_PIN_E };
    for (size_t i = 0; i < sizeof(modePins) / sizeof(modePins[0]); i++)
    {
        gpio_init(modePins[i]);
        gpio_set_dir(modePins[i], GPIO_IN);
        gpio_disable_pulls(modePins[i]);
    }

    // PIO0 sees GPIO0-31 (A, D, status, Q, E); PIO1/PIO2 GPIO16-47 (D, status, Q, E, the control lines).
    pio_set_gpio_base(pio0, 0);
    pio_set_gpio_base(pio1, 16);
    pio_set_gpio_base(pio2, 16);
    pio_clear_instruction_memory(pio0);
    pio_clear_instruction_memory(pio1);
    pio_clear_instruction_memory(pio2);

    // Address and R/W BA BS: PIO0, inputs until busAttach sets the directions (the buffers are floated
    // by BUSFLOAT anyway). D0-D7: PIO2's data SM, inputs.
    for (uint i = M6809_PIN_A0; i <= M6809_PIN_A15; i++)
        m6809BusPinOut(i, GPIO_FUNC_PIO0);
    for (uint i = M6809_PIN_RW; i <= M6809_PIN_BS; i++)
        m6809BusPinOut(i, GPIO_FUNC_PIO0);
    for (uint i = M6809_PIN_D0; i <= M6809_PIN_D7; i++)
        m6809BusPinOut(i, GPIO_FUNC_PIO2);

    // /NMI edge catcher (PIO1) - runs from now on; busLines consumes its flag.
    int off = pio_add_program(pio1, &m6809_nmi_program);
    if (off < 0)
        return (-1);
    pio_sm_config c = m6809_nmi_program_get_default_config((uint) off);
    pio_sm_init(pio1, M6809BUS_SM_NMI, (uint) off, &c);
    pio_interrupt_clear(pio1, M6809_PIO_IRQ_NMI);
    pio_sm_set_enabled(pio1, M6809BUS_SM_NMI, true);
    return (0);
}

// Boot self-detect: count E falls on GPIO31 for 2ms with the PIO (edge counting, not a period: the SAM
// changes the period cycle to cycle). Runs before the bus engine exists; the program is removed after.
uint8_t M6809CPU_detectClock(void)
{
    PIO  pio = M6809BUS_PIO_DATA;
    uint sm  = M6809BUS_SM_DETECT;
    int  off = pio_add_program(pio, &m6809_detect_program);
    if (off < 0)
        return (M6809_CLKDET_NONE);
    pio_sm_config c = m6809_detect_program_get_default_config((uint) off);
    pio_sm_init(pio, sm, (uint) off, &c);
    pio_sm_exec(pio, sm, pio_encode_mov_not(pio_x, pio_null));        // X = ~0
    pio_sm_set_enabled(pio, sm, true);
    uint32_t start = M6809BUS_NOW_US();
    while ((M6809BUS_NOW_US() - start) < 2000u)
        tight_loop_contents();
    pio_sm_set_enabled(pio, sm, false);
    pio_sm_exec(pio, sm, pio_encode_mov(pio_isr, pio_x));
    pio_sm_exec(pio, sm, pio_encode_push(false, false));
    uint32_t falls = pio_sm_is_rx_fifo_empty(pio, sm) ? 0u : ~pio_sm_get(pio, sm);
    pio_remove_program(pio, &m6809_detect_program, (uint) off);
    debugf("6809 clock detect: %lu E falls on GPIO%d in 2ms -> %s\r\n", (unsigned long) falls, M6809_PIN_E,
           falls > 50u ? "6809E host (external E/Q)" : "no E clock (no host, or a 6809-mode host)");
    return (falls > 50u ? M6809_CLKDET_6809E : M6809_CLKDET_NONE);
}

// Bus-engine tuning, before (or instead of) the defaults - takes effect at the next busAttach.
void M6809CPU_busSetTiming(uint16_t holdNs, uint16_t closeNs, bool avmaStrict, bool latchAtFall)
{
    s_m6809BusHoldNs    = holdNs ? holdNs : M6809BUS_HOLD_NS_DEFAULT;
    s_m6809BusCloseNs   = closeNs > s_m6809BusHoldNs ? closeNs : M6809BUS_CLOSE_NS_DEFAULT;
    s_m6809BusStrict    = avmaStrict;
    s_m6809BusLatchFall = latchAtFall;
}

void M6809CPU_busSetCrystal(uint32_t eHz, bool lockExtal)
{
    s_m6809BusXtalHz    = eHz ? eHz : M6809BUS_XTAL_E_HZ_DEFAULT;
    s_m6809BusXtalExtal = lockExtal;
}

static void m6809BusStop(void)
{
    s_m6809BusOn = false;
    m6809BusApplyFloat();                         // SIO, high: floated
    pio_sm_set_enabled(M6809BUS_PIO_ADDR, M6809BUS_SM_ADDR, false);
    pio_sm_set_enabled(M6809BUS_PIO_ADDR, M6809BUS_SM_LATCH, false);
    pio_sm_set_enabled(M6809BUS_PIO_DATA, M6809BUS_SM_DATA, false);
    pio_sm_set_enabled(M6809BUS_PIO_DATA, M6809BUS_SM_CLOCK, false);
    pio_sm_set_enabled(M6809BUS_PIO_LINES, M6809BUS_SM_FLOAT, false);
    if (s_m6809BusOffFloat >= 0) pio_remove_program(M6809BUS_PIO_LINES, &m6809_float_program, (uint) s_m6809BusOffFloat);
    if (s_m6809BusOffAddr >= 0)  pio_remove_program(M6809BUS_PIO_ADDR, &s_m6809BusAddrProg, (uint) s_m6809BusOffAddr);
    if (s_m6809BusOffLatch >= 0) pio_remove_program(M6809BUS_PIO_ADDR, s_m6809BusLatchProg, (uint) s_m6809BusOffLatch);
    if (s_m6809BusOffData >= 0)  pio_remove_program(M6809BUS_PIO_DATA, &m6809_data_program, (uint) s_m6809BusOffData);
    if (s_m6809BusOffClock >= 0) pio_remove_program(M6809BUS_PIO_DATA, s_m6809BusClockProg, (uint) s_m6809BusOffClock);
    s_m6809BusOffAddr = s_m6809BusOffLatch = s_m6809BusOffData = s_m6809BusOffClock = s_m6809BusOffFloat = -1;
    s_m6809BusAttached = false;
}

// Core 1 init (from M6809CPU_applyCpuModel, cputype known): configure and start the bus engine. The bus
// stays floated until busEnable(true).
void M6809CPU_busAttach(t_M6809CPU *cpu)
{
    bool eMode = (cpu->cpuType == M6809_CPUTYPE_6809E || cpu->cpuType == M6809_CPUTYPE_6309E);
    if (!eMode && cpu->clockDetect == M6809_CLKDET_6809E)
    {
        // A host is driving E (JP1 in 6809E position): generating E/Q would fight it through the 1K/22R
        // returns. Run as 6809E instead and say so.
        debugf("6809 bus: cputype is a crystal part but a host E clock is present - NOT driving E/Q (check JP1 / cputype)\r\n");
        eMode = true;
    }
    m6809BusStop();
    s_m6809BusEMode = eMode;
    s_m6809BusDead  = false;
    m6809BusPhase6Reset();
    // Line contract (M6809.h): the PIO latches /NMI edges, so the core samples only the latch-critical
    // cycles; in PHYSICAL mode (the core runs ahead of the socket) it samples them after the cycle and
    // this layer reports the pins as that cycle went out (POSTLIC).
    s_m6809BusPost = !cpu->virtualMode;
    cpu->_M6809.linesCaps = (t_Mc8) (M6809_LINECAP_NMIEDGE | (s_m6809BusPost ? M6809_LINECAP_POSTLIC : 0));
    if (!eMode)
        s_m6809BusStrict = false;                 // GPIO28 is MRDY: no AVMA to read back.
    m6809BusBuildTables();
    PIO pa = M6809BUS_PIO_ADDR, pd = M6809BUS_PIO_DATA;
    uint32_t sysHz = clock_get_hz(clk_sys);

    // Status pins: R/W BA BS always ours; LIC AVMA BUSY only in 6809E mode (6809 mode: EXTAL, MRDY,
    // DMA/BREQ inputs - MRDY pulled up so an unconnected one does not stretch E).
    for (uint i = M6809_PIN_LIC; i <= M6809_PIN_BUSY; i++)
    {
        if (eMode)
            m6809BusPinOut(i, GPIO_FUNC_PIO0);
        else
        {
            gpio_init(i);
            gpio_set_dir(i, GPIO_IN);
            if (i == M6809_PIN_MRDY) gpio_pull_up(i);
            else                     gpio_disable_pulls(i);
        }
    }

    // m6809_addr: PIO0 SM0.
    m6809BusPlaceWindow(sysHz);
    s_m6809BusOffAddr = pio_add_program(pa, &s_m6809BusAddrProg);
    pio_sm_config ca = m6809_addr_program_get_default_config((uint) s_m6809BusOffAddr);
    sm_config_set_out_pins(&ca, M6809_PIN_A0, 30);
    sm_config_set_set_pins(&ca, M6809_PIN_RW, 1);
    sm_config_set_sideset_pins(&ca, M6809_PIN_AVMA);
    sm_config_set_jmp_pin(&ca, M6809_PIN_AVMA);
    sm_config_set_out_shift(&ca, true, true, 32);
    sm_config_set_fifo_join(&ca, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&ca, 1.0f);
    pio_sm_init(pa, M6809BUS_SM_ADDR, (uint) s_m6809BusOffAddr, &ca);
    // Values BEFORE directions: a pin turned to output first would show the output register's 0 - and
    // an R/W-low glitch is a write envelope to the data SM, which would then pair the first real write
    // byte with it and every later write with its predecessor's byte (found on the bench).
    pio_sm_set_pins_with_mask(pa, M6809BUS_SM_ADDR, m6809BusLatePattern(M6809BUS_KEY_RUN), 0x3FFFFFFFu & ~(0xFFu << M6809_PIN_D0));
    pio_sm_set_consecutive_pindirs(pa, M6809BUS_SM_ADDR, M6809_PIN_A0, 16, true);
    pio_sm_set_consecutive_pindirs(pa, M6809BUS_SM_ADDR, M6809_PIN_RW, eMode ? 6 : 3, true);
    pio_interrupt_clear(pa, M6809_PIO_IRQ_CAPTURE);
    pio_interrupt_clear(pa, M6809_PIO_IRQ_IDLE);
    pio_interrupt_clear(pa, M6809_PIO_IRQ_MARK);

    // m6809_latch (pre-fall, default) or m6809_latch_fall: PIO0 SM1.
    s_m6809BusLatchProg = s_m6809BusLatchFall ? &m6809_latch_fall_program : &m6809_latch_program;
    s_m6809BusOffLatch  = pio_add_program(pa, s_m6809BusLatchProg);
    pio_sm_config cl = s_m6809BusLatchFall ? m6809_latch_fall_program_get_default_config((uint) s_m6809BusOffLatch)
                                           : m6809_latch_program_get_default_config((uint) s_m6809BusOffLatch);
    sm_config_set_in_pins(&cl, 0);
    sm_config_set_jmp_pin(&cl, M6809_PIN_E);
    sm_config_set_fifo_join(&cl, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv(&cl, 1.0f);
    pio_sm_init(pa, M6809BUS_SM_LATCH, (uint) s_m6809BusOffLatch, &cl);

    // m6809_data: PIO2 SM0.
    s_m6809BusOffData = pio_add_program(pd, &m6809_data_program);
    pio_sm_config cd = m6809_data_program_get_default_config((uint) s_m6809BusOffData);
    sm_config_set_out_pins(&cd, M6809_PIN_D0, 8);
    sm_config_set_out_shift(&cd, true, true, 8);
    sm_config_set_fifo_join(&cd, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&cd, 1.0f);
    pio_sm_set_consecutive_pindirs(pd, M6809BUS_SM_DATA, M6809_PIN_D0, 8, false);
    // Start at the RELEASE point (wait for R/W high), not at the top: the SM can then only arm on an R/W
    // fall it has seen after a genuine high - a just-enabled SM whose synchroniser still holds an old low
    // (R/W pulled down before PIO0 drove it) would otherwise take that as a write envelope and pair the
    // first real write byte with it (found on the bench).
    pio_sm_init(pd, M6809BUS_SM_DATA, (uint) s_m6809BusOffData + m6809_data_offset_data_release, &cd);

    // m6809_float: PIO1 SM1 - GPIO35 = BA AND BS while the bus is on (it takes the pin in busEnable).
    s_m6809BusOffFloat = pio_add_program(M6809BUS_PIO_LINES, &m6809_float_program);
    pio_sm_config cf = m6809_float_program_get_default_config((uint) s_m6809BusOffFloat);
    sm_config_set_in_pins(&cf, M6809_PIN_BA);
    sm_config_set_in_pin_count(&cf, 2);
    sm_config_set_set_pins(&cf, M6809_PIN_BUSFLOAT, 1);
    sm_config_set_clkdiv(&cf, 1.0f);
    pio_sm_init(M6809BUS_PIO_LINES, M6809BUS_SM_FLOAT, (uint) s_m6809BusOffFloat, &cf);
    pio_sm_set_pins_with_mask64(M6809BUS_PIO_LINES, M6809BUS_SM_FLOAT, 1ull << M6809_PIN_BUSFLOAT, 1ull << M6809_PIN_BUSFLOAT);
    pio_sm_set_pindirs_with_mask64(M6809BUS_PIO_LINES, M6809BUS_SM_FLOAT, 1ull << M6809_PIN_BUSFLOAT, 1ull << M6809_PIN_BUSFLOAT);
    pio_sm_exec(M6809BUS_PIO_LINES, M6809BUS_SM_FLOAT, pio_encode_set(pio_y, 3));
    pio_sm_set_enabled(M6809BUS_PIO_LINES, M6809BUS_SM_FLOAT, true);

    // 6809 mode: E/Q from PIO2 SM1 (crystal/4, or locked to the host's EXTAL).
    if (!eMode)
    {
        s_m6809BusClockProg = s_m6809BusXtalExtal ? &m6809_clock_extal_program : &m6809_clock_program;
        s_m6809BusOffClock  = pio_add_program(pd, s_m6809BusClockProg);
        pio_sm_config cc = s_m6809BusXtalExtal ? m6809_clock_extal_program_get_default_config((uint) s_m6809BusOffClock)
                                               : m6809_clock_program_get_default_config((uint) s_m6809BusOffClock);
        sm_config_set_set_pins(&cc, M6809_PIN_Q, 2);
        sm_config_set_clkdiv(&cc, s_m6809BusXtalExtal ? 1.0f : (float) sysHz / (8.0f * (float) s_m6809BusXtalHz));
        pio_gpio_init(pd, M6809_PIN_Q);
        pio_gpio_init(pd, M6809_PIN_E);
        pio_sm_set_pins_with_mask(pd, M6809BUS_SM_CLOCK, 0, (1u << (M6809_PIN_Q - 16)) | (1u << (M6809_PIN_E - 16)));
        pio_sm_set_consecutive_pindirs(pd, M6809BUS_SM_CLOCK, M6809_PIN_Q, 2, true);
        pio_sm_init(pd, M6809BUS_SM_CLOCK, (uint) s_m6809BusOffClock, &cc);
    }

    // Start: data and latch, then the address SM with the late pattern in its ISR (and the clock last, so
    // every bus SM is already waiting on the first edges it makes).
    pio_sm_set_enabled(pd, M6809BUS_SM_DATA, true);
    pio_sm_set_enabled(pa, M6809BUS_SM_LATCH, true);
    m6809BusLoadLate(M6809BUS_KEY_RUN);           // enables the address SM
    if (!eMode)
        pio_sm_set_enabled(pd, M6809BUS_SM_CLOCK, true);
    s_m6809BusAttached = true;
    debugf("6809 bus: %s, sysclk %lu MHz, window hold %uns close %uns (T1=%u N=%u), AVMA %s, latch %s, lines %s, next-read speculation %s\r\n",
           eMode ? "6809E (host E/Q)" : (s_m6809BusXtalExtal ? "6809 (E/Q locked to EXTAL)" : "6809 (E/Q generated)"),
           (unsigned long) (sysHz / 1000000u), s_m6809BusHoldNs, s_m6809BusCloseNs, s_m6809BusLadder[0],
           s_m6809BusLadder[1], s_m6809BusStrict ? "strict" : "relaxed",
           s_m6809BusLatchFall ? "at the fall" : "pre-fall", s_m6809BusPost ? "at the drive (POSTLIC)" : "at the call",
           s_m6809BusSpecOn ? "on" : "off");
}
