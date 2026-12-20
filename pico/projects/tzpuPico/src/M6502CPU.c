/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6502CPU.c
// Created:         July 2025
// Author(s):       Philip Smart
// Description:     M6502 CPU
//                  This file contains the struct and functions used in creating a virtual 6502 which is
//                  realised in physical hardware.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         July 2025 v1.0 - Initial write of the M6502 struct.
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

#include "M6502CPU.h"
#include "M6502Features.h"   // hot-path feature gates (PHYSICAL speed measurement).
// Gate helpers (see M6502Features.h): an OFF gate turns its test into a constant the compiler drops.
#if M6502_FEAT_PAGEIMG
#define M6502_PAGE_HIT(a, mbp)    (g_pageMbp[(a) >> 8] == (mbp))
#else
#define M6502_PAGE_HIT(a, mbp)    ((void) (a), (void) (mbp), false)
#endif
#if M6502_FEAT_SOFTIRQ
#define M6502_SOFTIRQ()           (M6502_SOFTIRQ_ANY())
#else
#define M6502_SOFTIRQ()           (0u)
#endif
#if M6502_FEAT_IOHOOK
#define M6502_IOHOOK()            (g_ioAccessHook)
#define M6502_IOSNOOP()           (g_ioWriteSnoop)
#else
#define M6502_IOHOOK()            ((void (*)(t_M6502CPU *, uint16_t)) 0)
#define M6502_IOSNOOP()           ((void (*)(t_M6502CPU *, uint16_t, uint8_t)) 0)
#endif
#if M6502_FEAT_SERVEGATE
#define M6502_SERVE_IOGATE()      m6502IoKnown()
#else
#define M6502_SERVE_IOGATE()      (true)
#endif
#include "ESP.h"     // ESP_readFile and friends — the ROM loader calls into the ESP32 file service.
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include <pico/multicore.h>
#include <hardware/pio.h>
#include <hardware/dma.h>     // DMA-drained PIO samplers for the dbgsh clkcap / bustrace diagnostics.
#include <hardware/clocks.h>  // clock_get_hz(clk_sys) for M6502CPU_applyReadTiming (clock-scaled read-settle).
#include <hardware/watchdog.h>  // watchdog_update() during the chunked flash-config clear/store.
#include <unistd.h>             // sbrk() for the pre-alloc heap check in the flash-config store.
#include "usb_bridge.h"         // updateFlashBytes() — commit the app-config header to flash.
#include <hardware/vreg.h>      // enum vreg_voltage — per-partition voltage override in the config store.

// Core-voltage lookup for the per-partition config store (mirrors the map in Base6502/main.c and the
// Z80CPU.c copy — each translation unit keeps its own, matching the Z80 layout).
typedef struct { double constant; enum vreg_voltage value; } t_M6502VoltPair;
static const t_M6502VoltPair m6502VoltageMap[] = {
    {0.85, VREG_VOLTAGE_0_85}, {0.90, VREG_VOLTAGE_0_90}, {0.95, VREG_VOLTAGE_0_95},
    {1.00, VREG_VOLTAGE_1_00}, {1.05, VREG_VOLTAGE_1_05}, {1.10, VREG_VOLTAGE_1_10},
    {1.15, VREG_VOLTAGE_1_15}, {1.20, VREG_VOLTAGE_1_20}, {1.25, VREG_VOLTAGE_1_25},
    {1.30, VREG_VOLTAGE_1_30},
    // Overclock levels (vreg_disable_voltage_limit() is called at boot).
    {1.35, VREG_VOLTAGE_1_35}, {1.40, VREG_VOLTAGE_1_40}, {1.50, VREG_VOLTAGE_1_50},
};
static const size_t m6502VoltageMapSize = sizeof(m6502VoltageMap) / sizeof(m6502VoltageMap[0]);
#include "cJSON.h"
#include "intercore.h"  // t_CoreMsg / MAX_INTERCORE_QUEUE_SIZE — shared with the Z80 side.
#include "flash_ram.h"  // Flash config store (t_FlashAppConfigHeader / partition table) — config now lives in flash, as on the Z80.
#include "M6502.pio.h"  // File is generated from M6502.pio during make.
#include "devices.h"    // Virtual device framework (shared with the Z80 build).

#ifndef BUILD_SIM
t_Mc8 m6502IrqLinePoll(void *context);        // live /IRQ sampler (defined with the bus methods below).
// PIPELINED BUS ISSUE (dbgsh `buspipe on|off`, default ON). A real 6502 puts the NEXT address on the
// bus during the current cycle's PHI1 - one bus operation per cycle. The serialized discipline
// (fresh-fall address, sample one fall later) costs ~2 host cycles per op, halving effective speed
// (measured in Elite: 310k vs 631k fetches/s) and doubling interrupt-service jitter (the split-line
// shimmer). Fast path: THE LADDER (see m6502_addr in M6502.pio) - C arms the latch and just
// pushes; the free-running addr SM polls its FIFO at rungs spanning only the SAFE early-low zone
// (where a real 6502 changes its address) and drives there for a true 1-cycle op, or at the next
// genuine fall when the push missed the window. NO timing decision anywhere in C (every C
// classifier, and even an in-SM phase test at the drive instant, failed: safety depends on
// time-WITHIN-phase, which only the ladder's structure encodes). Writes and I/O reads always use
// the gated classic handshake (addr_gated).
static uint32_t  g_pipePeriodCyc  = 0;   // one host clock period in systick cycles.
static uint32_t  g_pipeLowSafeCyc = 0;   // safe portion of the low phase (issue here -> 1-cycle op).
static uint32_t  g_pipePopOfsCyc  = 0;   // pop-loop exit offset after the actual sample fall.
static uint32_t  g_lastSampleCvr  = 0;   // systick CVR (down-counter) captured at the last data pop.
static uint32_t  g_lastSampleUs   = 0;   // timerawl at the last pop - coarse guard against CVR wrap.
#endif

// The buspipe knob and counters are unconditional so the debug shell links in every build (the sim
// simply never takes the fast path - its bus methods are the BUILD_SIM stubs).
// DEFAULT OFF. The pipeline's fast path is memory-correct (classifier: 0/16384 memtest, clean
// busverify at 87% fast) but a three-SM sync bug (addr/latch/cycle fast-entry interaction, invisible
// to memtest's regular access pattern) hangs Core 1 ~13ms into a real boot. The serialized path
// (buspipe off) is the proven, shipping behaviour - both machines, Aviator, Elite. Left ON only for
// deliberate experimentation until the fast path is redesigned/validated in the sim. See 14r notes.
volatile uint8_t  g_dbgBusPipe    = 1;   // DEFAULT ON (v2.113): pipeline stable + release-grade.
// ENGINE SWITCHES as one aligned word (see M6502CPU.h): [0] g_dbgServe (shadow-serve, default 1),
// [1] g_dbgPipeFetch (fast path for opcode FETCHES too, default 1 - v2.113; 0 = fetches slow),
// [2] g_dbgReadPhase (2 = transparent LATCH, the 6502-faithful default; 0 = post-fall sample,
// 1 = in-high sample - diagnostics). Every writer still stores its own byte; the branch-target serve
// tests all three with ONE 32-bit load (M6502_ENGSW_BRSERVE) instead of three volatile loads.
volatile uint8_t  g_engSw[4] __attribute__((aligned(4))) = { 1, 1, 2, 0 };
volatile uint32_t g_pipeFastCount = 0;   // fast-path ops taken (diagnostics via `buspipe`).
volatile uint32_t g_pipeSlowCount = 0;   // slow-path ops taken.
volatile uint32_t g_ladderRungs   = 4;   // active ladder rungs 1-4 (dbgsh `buspipe rungs` bisect knob).
volatile uint32_t g_addrSetupCyc  = 15;  // PIO cycles from the detected PHI2 fall to the earliest address drive
                                         // (the addr SM's `wait 0 gpio CLK2_IN [N]`); dbgsh `addrsetup` knob.
volatile uint32_t g_pipeHist[4]   = {0, 0, 0, 0};
volatile uint32_t g_pushHist[4]   = {0, 0, 0, 0};  // pop-to-PUSH turnaround: <=200ns (the ladder
                                                   // window), <=300, <=500, more - the direct
                                                   // measurement of the 1-cycle feasibility gap.
volatile uint32_t g_pushMinCyc    = 0xFFFFFF;      // best turnaround seen (systick cycles).
volatile uint32_t g_clsFetch = 0;   // op-class census (Phase 6 scoping): opcode/operand fetches
volatile uint32_t g_clsRead  = 0;   // that hit the bus, data reads that hit the bus, writes, and
volatile uint32_t g_clsWrite = 0;   // STREAMED fetch bytes served with ZERO bus op (consume +
volatile uint32_t g_clsStream = 0;  // harvest). Ceiling: speed multiple ~= (fetch+read+write) /
                                    // (fetch+read+write+stream) ... = bus-ops / total-ops.
volatile uint32_t g_missBranch = 0; // OPCODE bus-fetch miss reasons (why not served free): the
volatile uint32_t g_missEmpty  = 0; // opcode addr != g_burstNext (control-flow target/jump), or
volatile uint32_t g_missIo     = 0; // nothing in flight (stream broke + nothing prefetched), or
                                    // the addr is I/O/non-physical. Aims Stage A prefetch work.
// STREAM-ECONOMY KNOBS (Phase 2 tuning, docs/PHYSICAL_SPEED_PLAN.md). The debug image makes them live
// (dbgsh 'buspipe cap|brburst|topup') for A/B on the board; the normal image compiles the defaults as
// constants (zero cost). Defaults reproduce the pre-knob arithmetic exactly.
//   cap     - outstanding-capture ceiling (RX is 8 deep via FJOIN; >7 can merge two burst strobes and
//             lose a capture = permanent debt over-count) - 2..7, default 7. Sites that budgeted '6'
//             budget cap-1, the stream top-up budgets cap.
//   brburst - branch-target serve refill depth in bytes, 0 = follow g_burstSpec.
//   topup   - stream top-up when <= this many in-flight bytes remain (0 = never), default 1.
#ifdef INCLUDE_DBGSH
volatile uint8_t  g_rxCap = 7, g_brBurst = 0, g_topupAt = 1;
#define M6502_RXCAP     ((uint32_t) g_rxCap)
#define M6502_BRSPEC    (g_brBurst ? (uint32_t) g_brBurst : (uint32_t) (g_burstSpec ? g_burstSpec : 1u))
#define M6502_TOPUPAT   ((uint32_t) g_topupAt)
#else
#define M6502_RXCAP     7u
#define M6502_BRSPEC    ((uint32_t) (g_burstSpec ? g_burstSpec : 1u))
#define M6502_TOPUPAT   1u
#endif
#define M6502_RXB       (M6502_RXCAP - 1u)    // the budget the '6' sites used.
volatile uint8_t  g_burstSpec = 6;  // DEFAULT 6 (v2.113, MMFS-safe via the map barrier). speculative opcode-burst length in BYTES (dbgsh `buspipe
                                    // burst <n>`, 1-6). Deeper = the NEXT instruction's opcode is
                                    // already in flight = more opcodes stream instead of paying a
                                    // 2-cycle bus fetch; costs wasted fetches at taken branches.
// HOST I/O WINDOW [lo,hi): the ONE piece of host-board knowledge the speed optimiser needs -
// where reads have side effects / writes may remap memory (paged ROM). The vanilla CPU core is
// identical on every host; only these guards consult the window. PRESET to BBC Model B
// SHEILA/FRED/JIM ($FC00-$FEFF) for testing; a per-host PERSONA/driver sets it (Apple I =
// $D010-$D013 etc). DISABLED (lo>=hi) = vanilla-conservative: NO deep speculation, EVERY write is
// a map barrier - correct on any unknown board, just slower. See memory note 2026-09-19g.
// I/O WINDOW. lo>=hi = UNKNOWN map (the vanilla product default): every speculation feature
// (bursts, branch-serve, data-serve) gates on m6502IoKnown(), so an unconfigured pico6502 runs
// every op as a genuine serialized bus cycle - correct on ANY host, just slower. Declaring the
// window (persona define, config.json "ioregionlo/hi", or dbgsh `iorange`) IS the speed enable.
volatile uint16_t g_ioRegionLo = 0x0000;   // vanilla: unknown - never guess a host's registers.
volatile uint16_t g_ioRegionHi = 0x0000;   // Machine values come from the DRIVER (tuningMap) or
                                           // config keys - never from build-time presets.
static inline bool m6502IoKnown(void) { return (g_ioRegionHi > g_ioRegionLo); }
static inline bool m6502InIo(uint16_t a) { return m6502IoKnown() && a >= g_ioRegionLo && a < g_ioRegionHi; }
static inline bool m6502SpanHitsIo(uint16_t a, uint16_t last)
    { return m6502IoKnown() && !(last < g_ioRegionLo || a >= g_ioRegionHi); }

// SHADOW MEMORY (Stage B2a - PASSIVE). Write-through 64K shadow of the host address space +
// validity bitmap. Purpose now: prove on real hardware that C-side shadow coherency holds
// (0 mismatches over long soaks) BEFORE Stage B2b starts decoding instructions from it.
// Coherency argument: we are the only bus master that WRITES (BBC video reads DRAM directly);
// ROM is immutable so it fills lazily from the fall-sample stream; the I/O window is never
// shadowed; a paging-register write invalidates the paged region (persona: BBC ROMSEL $FE30 ->
// $8000-$BFFF), or the WHOLE shadow when no persona map is set (conservative-correct).
// SLOW-BLOCK AUTO-QUARANTINE. The shadow verifier proved some regions settle too close to the
// PHI2 fall for the fast fall-sample (sideways-socket silicon: bits captured still low, ~5ppm,
// rate only HALVED by sampling +9-12ns later - the PHI2-gated 245 caps going later). The GATED
// path is immune by construction (address held across full extra host cycles, sampled at a later
// genuine fall). So: any 256-byte block that EVER produces a verify mismatch is quarantined -
// all its subsequent reads AND fetches use the gated path (correct, 2-cycle) and speculative
// bursts refuse to span it. Self-healing on any host, no persona map needed; the verifier keeps
// auditing gated traffic so a mis-quarantine would still show. Sticky until reset/`buspipe
// slowclr`.
volatile uint32_t g_slowBlkMap[8];         // 256 x 256-byte blocks.
volatile uint32_t g_slowBlkCount = 0;
// WRITE-VERIFY (diagnostic, default OFF: `buspipe wrverify <lo> <hi>` / `off`). The quarantine
// data showed mismatches CONTINUING via the gated read path with STABLE wrong values across
// repeated reads = the DEVICE stores a different value than we wrote (lost/partial write to the
// sideways board, bits that were being OR'd in missing) - not a read-sampling error. This reads
// BACK every physical write inside [lo,hi) immediately and counts disagreements, nailing
// write-loss directly. Costs an extra read per write in-range - diagnostic only.
volatile uint16_t g_wrvLo = 0, g_wrvHi = 0;         // [lo,hi); lo>=hi = off.
// WRITE DATA HOLD past the PHI2 fall, in PIO cycles (x2.94ns @340MHz). A real 6502 holds write
// data 30-60ns after the fall (tHW); our envelope released R/W (and the slaved data drive) only
// ~12-20ns after it - SHORTER than real silicon. Motherboard DRAM tolerated it; the sideways
// board's buffers see the fall 10-20ns later, by which time the data was gone -> intermittent
// lost/partial writes (wrverify-proven: FAIL==MISMATCH exactly, single-bit B5->B4 patterns and
// ignored clear-runs). Default 15 cyc (~44ns) = real-6502 hold. `buspipe wrhold <0-31>`.
volatile uint8_t  g_wrHold = 15;
// SHADOW WRITE-THROUGH WINDOW [lo,hi): writes inside update the shadow (guaranteed-writable RAM
// - we are the only writer); writes OUTSIDE only INVALIDATE the shadow byte. Root cause of the
// entire Galaxians mismatch saga: the sideways region on this host IGNORES writes (ROM /
// write-protected SWRAM - wrverify: ok=97 vs FAIL=2035, readback = stable ROM content, wr-hold
// no effect; a real 6502 gets identical behaviour). Write-through there poisoned the shadow with
// INTENT while the bus held REALITY. Shadow must only ever hold bus-observed truth outside
// known-writable RAM.
// VANILLA RULE (user directive 2026-09-21): an UNCONFIGURED pico6502 assumes NOTHING writable -
// lo>=hi disables write-through entirely (every write invalidates; maximally conservative and
// correct on any host - an Oric has RAM to $C000, a BBC to $8000; never guess). The values below
// are a TEMPORARY BBC MODEL B TESTING PRESET (RAM $0000-$7FFF; BBC map: paged ROMs $8000-$BFFF,
// OS ROM $C000-$FBFF, I/O $FC00-$FEFF, window $FF00-$FFFF) until the per-host persona/driver
// supplies the map. `buspipe wrregion <lo> <hi>` overrides live.
volatile uint16_t g_shadowWrLo = 0x0000;   // vanilla: NO assumed writable region (lo>=hi) -
volatile uint16_t g_shadowWrHi = 0x0000;   // writes only invalidate; driver/config declares.
volatile uint16_t g_shadowWr2Lo = 0x0000;  // a second write-through range (a steered window's RAM phase).
volatile uint16_t g_shadowWr2Hi = 0x0000;
// Bus-traffic census by 4K region (dbgsh `buspipe`, with stats on): captures presented for filling
// (reads + stream fetches) and writes - says WHERE the ops that still reach the bus live.
volatile uint32_t g_busRegionRd[16], g_busRegionWr[16];
// Recent-write fill guard (M6502_FEAT_WRGUARD): the last 8 written addresses; a capture of one of
// them is not filed (the read may have sampled the pre-write byte).
static uint16_t   s_recentWr[8];
static uint8_t    s_recentWrIdx = 0;
volatile uint32_t g_fillGuarded = 0;
volatile uint32_t g_wrvOk = 0, g_wrvFail = 0;
volatile uint16_t g_wrvAddr[8];
volatile uint8_t  g_wrvWrote[8], g_wrvGot[8], g_wrvIdx = 0;
static inline bool m6502SlowBlk(uint16_t a)
    { return (g_slowBlkMap[(a >> 13) & 7u] >> ((a >> 8) & 31u)) & 1u; }
static inline bool m6502SpanHitsSlow(uint16_t a, uint16_t last)
{
    for (uint32_t b = a >> 8; b <= (uint32_t)(last >> 8); b++)
        if ((g_slowBlkMap[(b >> 5) & 7u] >> (b & 31u)) & 1u)
            return true;
    return false;
}

static uint8_t  m6502Shadow[65536];
static uint32_t m6502ShadowValid[65536/32];
volatile uint32_t g_shadowVerify   = 0;    // popped bytes compared against a valid shadow byte.
volatile uint32_t g_shadowMismatch = 0;    // compares that differed = a coherency hole. MUST be 0.
volatile uint32_t g_shadowFills    = 0;    // lazy fills from the bus stream.
// Mismatch forensics: ring of the last 16 mismatches {addr, shadow byte, bus byte, source class}.
// Class: 0=fast fetch, 1=gated fetch, 2=fast read, 3=gated read, 4=prefetch collect.
volatile uint16_t g_shadowMmAddr[16];
volatile uint8_t  g_shadowMmShadow[16], g_shadowMmBus[16], g_shadowMmCls[16];
volatile uint8_t  g_shadowMmIdx = 0;
static uint8_t    s_shadowFillCls = 0;     // set by each fill site before the call.

// NB the paging-register match is MASKED, not exact: the BBC's ROMSEL is PARTIALLY DECODED, so
// the whole $FE30-$FE3F range aliases the latch; an exact match missed alias writes and left
// stale sideways-bank bytes shadow-valid (the Galaxians ship-hit mismatch bursts, B2a-proven).
// Driver tuning supplies the mask alongside the address.
volatile uint16_t g_pageRegAddr    = 0x0000;  // vanilla: no paging knowledge (I/O writes
volatile uint16_t g_pageRegMask    = 0x0000;  // invalidate the whole shadow instead -
volatile uint16_t g_pageRegionLo   = 0x0000;  // conservative-correct; see writePhysicalMem).
volatile uint16_t g_pageRegionHi   = 0x0000;
volatile uint32_t g_pageWrites     = 0;       // paging-register writes seen (diagnostic).
// Driver hook, called AT a paging-register write with the written value (the physical write
// still proceeds - vanilla bus). A machine driver uses it to follow bank selects and remap
// virtual overlays (BBC sideways sockets). NULL = no driver interest.
void (*g_pageWriteHook)(t_M6502CPU *cpu, uint16_t addr, uint8_t data) = NULL;   // every write in the page-register window.
volatile uint16_t g_fetchSyncBits = 0;        // see M6502_ADDR_FETCH: 0x1800 = side-set SYNC high on opcode-fetch words.
// FETCH ECHO: an opcode fetch served from the pico (a ROM socket, the OS socket) makes no bus cycle,
// so a host that learns "where code executes" from SYNC cycles (the Master's memory controller, for
// its VDU/shadow-RAM steering) would be left with a stale answer. While set, every pico-served opcode
// fetch is echoed on the bus as a no-capture read with SYNC high. The driver sets it only while the
// host is actually steering on it (ACCCON E), so normal modes keep the full serve speed.
volatile uint8_t g_fetchEcho = 0;
volatile uint8_t g_fetchEchoMode = 2;         // dbgsh `fetchecho`: 0 = never, 1 = always, 2 = automatic (ACCCON.E).
volatile uint32_t g_fetchEchoCount = 0;       // echoes pushed (dbgsh `fetchecho`).
volatile uint32_t g_fetchOpCalls = 0, g_fetchOpNonBus = 0, g_fetchOpPhys = 0, g_fetchOpReadMem = 0, g_fetchOpFast = 0;   // where opcodes come from
// Shadow EXCLUSION ranges [lo,hi): never filled, never served. For a host that remaps a region by
// hardware the engine cannot see (the Master's LYNNE 3000-7FFF by ACCCON E/X, HAZEL C000-DFFF by
// ACCCON Y) a capture taken under one mapping would be served under the other. lo >= hi = none.
volatile uint16_t g_shadowExclLo[2] = {0, 0}, g_shadowExclHi[2] = {0, 0};
static inline bool m6502ShadowExcluded(uint16_t a)
{
    return ((a >= g_shadowExclLo[0] && a < g_shadowExclHi[0]) || (a >= g_shadowExclLo[1] && a < g_shadowExclHi[1]));
}

// VIRTUAL /IRQ line: OR-ed with the physical line at the core's per-instruction sample. Virtual
// devices that must interrupt the CPU (the BBC cassette ACIA) drive this; it defaults released
// so every existing persona is untouched.
volatile uint8_t g_m6502SoftIrq[4] __attribute__((aligned(4))) = { 0, 0, 0, 0 };   // see M6502CPU.h: [0] virtual
                                         // /IRQ line, [1] cpu.IRQ of the device netlist (devices.c).

// Fast tick: called from the Core 1 emulation loop EVERY slice iteration (sub-millisecond) -
// for virtual devices needing pacing finer than the ~250ms driver poll (the cassette byte clock).
void (*g_fastTickHook)(t_M6502CPU *cpu) = NULL;
// Physical /NMI mask: a virtual device that OWNS the host's NMI (the BBC's virtual 8271 - the real
// chip is still fitted, idle, and its INT line follows power-up/reset) sets this so stray physical
// edges cannot be injected into a transfer the virtual device is driving (a bogus byte consumed by
// the DFS's NMI handler shifts the whole load by one - the 2026-10-02 CH."!MENU" halt). Edges are
// counted rather than delivered.
volatile uint8_t  g_m6502NmiPhysMask = 0;
volatile uint32_t g_m6502NmiMasked   = 0;
// Host reset hook: called once per /RES assertion (or software reset) so virtual devices wired to
// the host's reset line (the 8271 is) follow it like the real chips do. NULL = no driver interest.
void (*g_hostResetHook)(t_M6502CPU *cpu) = NULL;
// Core 0 service hook: called from the Core 0 main loop every iteration for virtual devices that need
// a Core 0 side faster than the ~250ms driver poll (the virtual Econet's UDP socket). NULL = none.
void (*g_core0ServiceHook)(void) = NULL;

// "a.b.c.d[:port]" -> ip (network byte order) + port (0 when absent). Used by the network interfaces.
bool M6502CPU_parseIpPort(const char *s, uint32_t *ipOut, uint16_t *portOut)
{
    unsigned a = 0, b = 0, c = 0, d = 0, p = 0;
    int n = sscanf(s, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &p);
    if (n < 4 || a > 255 || b > 255 || c > 255 || d > 255 || p > 65535)
        return (false);
    uint8_t q[4] = {(uint8_t) a, (uint8_t) b, (uint8_t) c, (uint8_t) d};
    memcpy(ipOut, q, 4);
    *portOut = (uint16_t) p;
    return (true);
}

// Interrupt-edge counters (bodies with the callbacks below; used by the loop's summary report).
extern volatile uint32_t g_m6502NmiEdges, g_m6502IrqEdges, g_m6502HaltHits;
volatile uint8_t g_port6510 = 0;               // 1 = MOS 6510 model: $0000/$0001 are the on-chip I/O port
                                               // (see MOS 6510 ON-CHIP I/O PORT) - never shadowed then.
static inline void m6502ShadowWrite(uint16_t a, uint8_t d)
{
    if (M6502_FEAT_PORT6510 && a < 2u && g_port6510)
        return;
    m6502Shadow[a] = d;
    m6502ShadowValid[a >> 5] |= (1u << (a & 31u));
}
extern volatile uint8_t g_dbgStats;           // declared with STAT_INC below.
static inline void m6502ShadowFill(uint16_t a, uint8_t d)
{
    if (g_dbgStats) g_busRegionRd[a >> 12]++;    // bus-traffic census (STAT_INC is defined further down).
    if (!m6502IoKnown())
        return;      // unknown map: no shadow at all - serving is gated off anyway, and filling
                     // would shadow live registers (a VIA counter fills then mismatches forever,
                     // spamming the MISMATCH net and quarantining I/O blocks; vanilla-at-21%).
    if (m6502InIo(a))
        return;                                        // never shadow the I/O window.
    if (M6502_FEAT_PORT6510 && a < 2u && g_port6510)
        return;                                        // 6510 port registers: answered by the port.
    if (m6502ShadowExcluded(a))
        return;                                        // hardware-remapped region: never shadowed.
    #if M6502_FEAT_WRGUARD
    {
        // Written in the last few ops: the capture may be the pre-write byte - do not file it.
        uint32_t w0 = ((uint32_t) s_recentWr[0] << 16) | s_recentWr[1], w1 = ((uint32_t) s_recentWr[2] << 16) | s_recentWr[3];
        uint32_t w2 = ((uint32_t) s_recentWr[4] << 16) | s_recentWr[5], w3 = ((uint32_t) s_recentWr[6] << 16) | s_recentWr[7];
        uint32_t aa = ((uint32_t) a << 16) | a;
        uint32_t x0 = w0 ^ aa, x1 = w1 ^ aa, x2 = w2 ^ aa, x3 = w3 ^ aa;
        // a halfword is zero iff the address matched: the classic haszero test per halfword.
        if (!((x0 & 0xFFFF0000u) && (x0 & 0x0000FFFFu) && (x1 & 0xFFFF0000u) && (x1 & 0x0000FFFFu) &&
              (x2 & 0xFFFF0000u) && (x2 & 0x0000FFFFu) && (x3 & 0xFFFF0000u) && (x3 & 0x0000FFFFu)))
        {
            g_fillGuarded++;
            return;
        }
    }
    #endif
    if (m6502ShadowValid[a >> 5] & (1u << (a & 31u)))
    {
        g_shadowVerify++;
        if (m6502Shadow[a] != d)
        {
            uint8_t i = (uint8_t) (g_shadowMmIdx & 15u);
            g_shadowMmAddr[i]   = a;                   // forensics: who/where/what differed.
            g_shadowMmShadow[i] = m6502Shadow[a];
            g_shadowMmBus[i]    = d;
            g_shadowMmCls[i]    = s_shadowFillCls;
            g_shadowMmIdx++;
            g_shadowMismatch++;                        // coherency hole - heal and count.
            m6502Shadow[a] = d;
            if (!((g_slowBlkMap[(a >> 13) & 7u] >> ((a >> 8) & 31u)) & 1u))
            {
                g_slowBlkMap[(a >> 13) & 7u] |= (1u << ((a >> 8) & 31u));
                g_slowBlkCount++;          // block now gated-only (slow-settle quarantine).
            }
        }
    }
    else
    {
        m6502Shadow[a] = d;
        m6502ShadowValid[a >> 5] |= (1u << (a & 31u));
        g_shadowFills++;
    }
}
// B2b SHADOW-SERVE (runtime switch g_dbgServe, DEFAULT OFF - enable with `buspipe serve on`):
// when the target byte is shadow-valid, serve C IMMEDIATELY and let the bus op run anyway (bus
// schedule stays byte-for-byte vanilla); the capture becomes ordinary g_latchDebt. First attempt
// (v2.130) JAMmed at boot: m6502BurstFlush harvested RX with NO debt drain, so a serve's debt
// word at the RX head was consumed as the first burst byte - one-slot shift, garbage opcodes.
// Fixed: BurstFlush drains debt first; invariant 'debt words always precede burst words in RX'
// holds at every consumer (serves convert only in-order head words; bursts push only after the
// previous stream is consumed or flushed).
// (g_dbgServe lives in g_engSw[0] - see the ENGINE SWITCHES word above.)
// STATS GATE: the census/profiler counters are ~10 volatile RMWs per instruction (~40-60 CPU
// cycles) - invaluable for tuning, a pure tax in normal running. `buspipe stats on|off`.
// The retire counters (cpustat scoreboard) and the shadow-verify MISMATCH net stay UNGATED.
volatile uint8_t  g_dbgStats = 0;   // DEFAULT OFF (user directive): +3-5% measured; `buspipe
                                    // stats on` re-enables the census/profiler for tuning.
// Round 7: the fast-path wrappers force-inline into m6502_run under LTO (target). The SIM
// takes their addresses as callbacks, so there they must stay ordinary emitted functions.
#ifdef BUILD_SIM
#define M6502_FASTWRAP
#else
#define M6502_FASTWRAP __attribute__((always_inline))
#endif
#ifndef BUILD_SIM
// The attribute-without-inline-keyword form is deliberate (C99 inline linkage would suppress
// the emitted bodies the SIM takes addresses of); GCC's "might not be inlinable" caution is
// disproven by the objdump call census (all wrapper sites folded into m6502_run).
#pragma GCC diagnostic ignored "-Wattributes"
#endif

#ifdef INCLUDE_DBGSH
#define STAT_INC(x)   do { if (g_dbgStats) (x)++; } while (0)
// STALL ACCOUNTING ('buspipe stats on'): Core-1 time spent waiting at each kind of bus wait, in
// systick (CPU) cycles - says where PHYSICAL speed goes. 0 = bus full (C ahead of the bus: the
// TX FIFO backpressure spins), 1 = data wait (a read whose byte C needs now), 2 = gated (I/O and
// serialised ops: fences, fresh-edge syncs, RDY loop), 3 = drain/fence (debt drain, write settle,
// write-pending fence, burst harvest). One systick load per site; compiled out without dbgsh.
volatile uint32_t g_stallCyc[4] = { 0, 0, 0, 0 };
    #ifndef BUILD_SIM
#define STALLED(k, stmt) do { if (__builtin_expect(g_dbgStats, 0)) {                                   \
                                  uint32_t _st0 = systick_hw->cvr; stmt;                                 \
                                  g_stallCyc[k] += (_st0 - systick_hw->cvr) & 0x00FFFFFFu; }             \
                              else { stmt; } } while (0)   // stats off: the bare wait, nothing added after it.
    #else
#define STALLED(k, stmt) do { stmt; } while (0)   // the simulator has no bus waits to account.
    #endif
#else
// Round 6: without the debug shell the stats are UNREADABLE - compile the counters out entirely.
// Each site was a volatile load + branch; the hot paths hit 4-8 of them per instruction.
#define STAT_INC(x)   do { } while (0)
#define STALLED(k, stmt) do { stmt; } while (0)
#endif
volatile uint8_t  g_dbgNatWr = 1;   // native write envelope - DEFAULT ON (v2.146): oracle-clean
                                    // (pipetest 0 mismatches) + full gates at 67-74%; the
                                    // write-pending fence provides the ordering the legacy
                                    // C-blocked feeding gave by accident. `buspipe natwr off`
                                    // reverts live (also the lower-jitter/less-shimmer option).
volatile uint32_t g_irqFlagsCache = 0;      // see SERVICE_REQUESTS - per-instruction irq snapshot.
// PER-INSTRUCTION TIME PROFILER (dbgsh `cpuprof`). Instruction boundary = each OPCODE
// serve/fetch event; delta between consecutive boundaries = instruction time, attributed by
// what the instruction did on the bus: PURE (RAM/serve only), WR (issued a write envelope),
// GATED (any gated op: I/O, slow-block, serialized). Decides whether the 864-cyc/instr mean
// is uniform C compute or a slow-op tail - i.e. what the interpreter campaign should attack.
volatile uint32_t g_profHist[3][5];        // [class][bucket] cycles: <425,<680,<1360,<2720,more
volatile uint64_t g_profSum[3];            // per-class cycle sums (64-bit - 32 wrapped on big windows).
volatile uint32_t g_profCnt[3];
static uint32_t   s_profLastCvr = 0;
static uint8_t    s_profWr = 0, s_profGated = 0;
static inline void m6502ProfOpcode(void)
{
    #ifdef BUILD_SIM
    return;                                             // no systick in the simulator.
    #else
    if (!g_dbgStats)
        return;
    uint32_t cvr = systick_hw->cvr;
    uint32_t d = (s_profLastCvr - cvr) & 0x00FFFFFFu;   // down-counter.
    s_profLastCvr = cvr;
    uint32_t cls = s_profGated ? 2u : (s_profWr ? 1u : 0u);
    s_profWr = 0; s_profGated = 0;
    if (d > 0x7FFFFFu) return;                          // wrapped/idle gap - skip.
    g_profHist[cls][(d < 425u) ? 0 : (d < 680u) ? 1 : (d < 1360u) ? 2 : (d < 2720u) ? 3 : 4]++;
    g_profSum[cls] += d;
    g_profCnt[cls]++;
    #endif
}   // DEFAULT ON (v2.133): 1.38 BILLION served bytes at
                                    // MISMATCH=0, long-soak + pipetest + games all clean;
                                    // +10-12 speed points. `buspipe serve off` reverts live.
volatile uint32_t g_shadowServe = 0;
static inline bool m6502ShadowGet(uint16_t a, uint8_t *v)
{
    if (!(m6502ShadowValid[a >> 5] & (1u << (a & 31u))))
        return false;
    *v = m6502Shadow[a];
    return true;
}

static inline void m6502ShadowInvalidate(uint16_t lo, uint32_t hi)   // [lo,hi)
{
    for (uint32_t w = lo >> 5; w < ((hi + 31u) >> 5); w++)
        m6502ShadowValid[w] = 0;
}

// STEERED SHADOW WINDOWS (the BBC Master host). A window of the address space that the host maps
// to one of TWO RAMs by its own state: $3000-$7FFF is main RAM or LYNNE (ACCCON X, or E while the
// code executing is in $C000-$DFFF - the MEMC latches that from SYNC, the pico knows it from every
// opcode address), $C000-$DFFF is the MOS ROM or HAZEL (ACCCON Y). Excluding such a window from the
// shadow costs every access in it a bus op (Master Elite: code in main RAM above $3000, 54% of
// real). Instead the flat shadow holds the PRIMARY RAM's bytes; while the host steers the window to
// the ALTERNATE RAM its valid bits are parked and the alternate fills the same bytes; on the way
// back the primary's bits return minus whatever the alternate overwrote. No data copying, at most
// 640 words per switch, and nothing on the hot path: the switch is driven from the ACCCON observer
// and from the opcode fetch's existing fetch-echo branch (Master only - the flag is 0 elsewhere).
static volatile uint8_t g_qBufLen;    // tentative: the harvest buffer is defined further down.
typedef struct
{
    uint16_t lo, hi;                 // [lo,hi), 32-byte aligned; hi == 0 = window unused.
    uint8_t  alt;                    // 1 = steered to the alternate RAM now.
    uint8_t  altExcl;                // 1 = the alternate phase is EXCLUDED (no fill, no serve): only the
                                     //     primary RAM is ever shadowed. The default: a RAM that is only
                                     //     ever filled from the bus (no write-through) is exposed to the
                                     //     fetch stream's prefetch-versus-write ordering, which showed as
                                     //     stale HAZEL bytes under MMFS2 (Oct 14 2026). 0 = shadow both.
    uint32_t parked[0x5000 >> 5];    // the primary's valid bits while the alternate is in.
} t_SteerWin;
static t_SteerWin s_steerWin[2];
volatile uint8_t g_mosExec = 0;      // the last opcode was fetched from $C000-$DFFF (the MEMC's SYNC latch).
volatile uint8_t g_accXBit = 0, g_accEBit = 0;   // ACCCON X / E as last observed.

void M6502CPU_shadowInvalidateRange(uint16_t lo, uint32_t hi)
{
    m6502ShadowInvalidate(lo, hi);
}

void M6502CPU_steerWindowSet(uint8_t idx, uint16_t lo, uint16_t hi, bool altExcl)
{
    if (idx >= 2) return;
    s_steerWin[idx].lo = lo; s_steerWin[idx].hi = hi; s_steerWin[idx].alt = 0;
    s_steerWin[idx].altExcl = altExcl ? 1u : 0u;
    memset(s_steerWin[idx].parked, 0, sizeof(s_steerWin[idx].parked));
}

void __not_in_flash_func(M6502CPU_steerWindow)(uint8_t idx, bool alt)
{
    t_SteerWin *w = &s_steerWin[idx];
    if (w->hi == 0 || (alt ? 1u : 0u) == w->alt)
        return;
    uint32_t w0 = w->lo >> 5, n = (uint32_t) (w->hi - w->lo) >> 5;
    if (n > sizeof(w->parked) / sizeof(w->parked[0])) n = sizeof(w->parked) / sizeof(w->parked[0]);
    if (alt)
    {
        for (uint32_t i = 0; i < n; i++) { w->parked[i] = m6502ShadowValid[w0 + i]; m6502ShadowValid[w0 + i] = 0; }
        if (w->altExcl) { g_shadowExclLo[idx] = w->lo; g_shadowExclHi[idx] = w->hi; }   // the alternate RAM: bus only.
        else if (idx == 1) { g_shadowWr2Lo = w->lo; g_shadowWr2Hi = w->hi; }           // HAZEL shadowed: write-through
    }                                                                                   // (window 0 is inside the main range).
    else
    {
        if (w->altExcl) { g_shadowExclLo[idx] = 0; g_shadowExclHi[idx] = 0; }
        else if (idx == 1) { g_shadowWr2Lo = 0; g_shadowWr2Hi = 0; }                    // the MOS ROM: writes invalidate only.
        // Back to the primary: its bits return minus whatever the alternate phase touched (write-
        // through into the window, or fills when the alternate is shadowed too).
        for (uint32_t i = 0; i < n; i++) { m6502ShadowValid[w0 + i] = w->parked[i] & ~m6502ShadowValid[w0 + i]; }
    }
    w->alt = alt ? 1u : 0u;
    g_qBufLen = 0;                   // the prefetch buffer may hold the other RAM's bytes.
}

  // fast-op latency histogram: <=1.25T, <=2.25T,
                                         // <=3.25T, more (T = host cycle; via `buspipe`). Measures
                                         // the ladder WINDOW HIT RATE - the remaining speed lever.

#ifdef INCLUDE_DBGSH
// Bytes of the instruction currently being executed, filled in by the fetch callbacks and read back
// by the debug shell. Same contract (and same names) as the Z80 side so dbgsh.c needs no per-CPU
// case. Written on Core 1, read on Core 0 while Core 1 is held.
volatile uint8_t  g_dbgInstrBytes[4];
volatile uint8_t  g_dbgInstrLen;
// Address actually presented on the bus for the last opcode fetch. Compared against the PC by the
// real-time trace to catch the address lines lying — the symptom of a bus-contention fault.
volatile uint16_t g_dbgBusFetchAddr;
#endif

// ---------------------------------------------------------------------------------------------------
// VIRTUAL RAM WINDOW [0, g_virtRamHi) - a machine driver's VIRTUAL mode (the BBC-B driver's "type":
// "VIRTUAL"). The CPU's RAM lives in the SRAM shadow above (m6502Shadow, made fully valid when the
// window is armed) and every access to it - data, stack, zero page, opcode and operand fetches - is
// served with NO bus cycle. That is the speed: PHYSICAL mode's shadow-serve still runs every bus
// cycle, which is what holds a BBC at 67-89% of a real 6502.
//
// The one RAM reader besides the CPU is the host's video circuit, so writes into the pages it reads
// (g_vidMap, 256-byte pages, maintained by the driver from the CRTC/ULA registers) ALSO go to the bus.
// A write elsewhere lands only in the image and marks its page STALE on the host; the driver streams a
// stale page out (M6502CPU_virtStreamPage) before it becomes visible.
//
// Only blocks the memory map leaves PHYSICAL take part: a driver overlay (Master LYNNE FUNC, a RAM
// slot) keeps its own routing. The window is never inside the I/O window, so every speculation path
// stays bus-only by excluding it: the opcode-fetch burst/prefetch branch and the branch-target serve
// check it; bursts cannot start inside it, and a stream starting above it never runs down into it.
// 0 = off (every model except a driver in VIRTUAL mode).
// ---------------------------------------------------------------------------------------------------
static volatile uint8_t g_qBufLen;    // tentative: defined with the harvest buffer below.
volatile uint16_t g_virtRamHi = 0;
volatile uint32_t g_vidMap[4]   = {0, 0, 0, 0};   // 128 x 256-byte pages of $0000-$7FFF: written through.
volatile uint32_t g_vidStale[4] = {0, 0, 0, 0};   // pages whose host copy is behind the image.
volatile uint32_t g_virtReads = 0, g_virtWrites = 0, g_virtWrThru = 0, g_virtStreamed = 0;
// I/O-window write snoop: called after every bus write inside the I/O window (the BBC driver's video
// tracker watches the CRTC, video ULA and System VIA addressable latch through it). NULL = none.
void (*g_ioWriteSnoop)(t_M6502CPU *cpu, uint16_t addr, uint8_t data) = NULL;
// I/O-window ACCESS hook: called BEFORE every read or write inside the I/O window, bus or virtual
// device (the BBC driver's VIRTUAL mode: 1MHz clock-stretch cycles + real-time placement of the
// access through M6502CPU_paceSync). NULL = none - PHYSICAL timing is the bus's own.
void (*g_ioAccessHook)(t_M6502CPU *cpu, uint16_t addr, int wdata) = NULL;
// One-shot hook run on Core 1 after the power-on reset hold and BEFORE the first instruction - the
// host is out of reset and idle (the BBC driver captures the physical ROMs here). The core reloads its
// reset vector afterwards so a captured OS supplies it. NULL = none.
void (*g_preRunHook)(t_M6502CPU *cpu) = NULL;

static inline bool m6502Virt(uint16_t a)
{
    #if M6502_FEAT_VIRTUAL
    return (a < g_virtRamHi);
    #else
    (void) a;
    return (false);                              // gate off: every VIRTUAL-window test folds away.
    #endif
}
static inline bool m6502VidPage(uint16_t a)
{
    return ((g_vidMap[a >> 13] >> ((a >> 8) & 31u)) & 1u) != 0;
}
#ifdef BUILD_SIM
void sim6502_chargeVirtualAccess(void);    // the simulated host's clock runs off access time.
#define SIM_CHARGE_ACCESS()  sim6502_chargeVirtualAccess()
#else
#define SIM_CHARGE_ACCESS()  do { } while (0)
#endif
// A paced wait: the board spins on its timer; the simulator's clock advances only through work, so the
// wait is spent as idle host cycles instead (the machine runs on while the CPU waits - as on hardware).
#ifdef BUILD_SIM
#define SIM_PACE_IDLE()      sim6502_chargeVirtualAccess()
#else
#define SIM_PACE_IDLE()      tight_loop_contents()
#endif
// The read is INLINED at every access site of m6502_run (LTO) - so it is a bare array load: no
// counter, nothing else (each extra instruction is multiplied by ~380 sites; the first cut cost 47K).
static inline uint8_t m6502VirtRead(uint16_t a)
{
    SIM_CHARGE_ACCESS();
    return (m6502Shadow[a]);
}
bool M6502CPU_writePhysicalMem(t_M6502CPU *cpu, uint16_t addr, uint8_t data);
// Inlined at every write site like the read (RAM-resident speed duplicates, by design).
static inline void m6502VirtWrite(t_M6502CPU *cpu, uint16_t a, uint8_t d)
{
    m6502Shadow[a] = d;                                          // the image is the truth.
    STAT_INC(g_virtWrites);
    SIM_CHARGE_ACCESS();
    if (m6502VidPage(a))
    {
        STAT_INC(g_virtWrThru);
        M6502CPU_writePhysicalMem(cpu, a, d);                    // the video circuit reads it.
    }
    else
        g_vidStale[a >> 13] |= (1u << ((a >> 8) & 31u));
}
// Public form for drivers (the BBC Master's LYNNE handler routes its display bank here).
void __not_in_flash_func(M6502CPU_virtWrite)(t_M6502CPU *cpu, uint16_t a, uint8_t d)
{
    m6502VirtWrite(cpu, a, d);
}
uint8_t __not_in_flash_func(M6502CPU_virtRead)(uint16_t a)
{
    return (m6502VirtRead(a));
}
// ---------------------------------------------------------------------------------------------------
// ACCESS-HANDLER BITMAP (see M6502_SET_MEMIO in M6502CPU.h): on-chip copy of "memioPtr[a] != NULL".
// ---------------------------------------------------------------------------------------------------
uint8_t g_m6502MemioMap[65536 / 8];

// ---------------------------------------------------------------------------------------------------
// ON-CHIP PAGE IMAGE. Memory that is not on the bus is served from the SRAM shadow above, one 256-byte
// page at a time, by ONE compare in the inlined access paths:
//   - VIRTUAL-mode RAM: a PHYSICAL block inside the RAM window (the shadow IS that RAM);
//   - a virtual ROM (membank type ROM, held in PSRAM - an OS socket, a sideways ROM socket, a persona's
//     driver ROM): the page is copied in on first use, so code and tables run without PSRAM reads or the
//     generic dispatch.
// g_pageMbp[page] holds the membank entry the page was validated under (0xFFFFFFFF = none). A hit needs
// the CURRENT entry for that block to be identical, so any remap (bank switch, overlay, LYNNE/HAZEL,
// TST) misses by construction and the out-of-line m6502PageMiss revalidates. Physical fills share the
// shadow array for physical regions, so the paged region's tags are also dropped at every
// paging-register write - the only way a physical bank can sit where a virtual one was and come back
// with the same entry. ROM is never written (writeMem drops ROM writes). A page holding an access
// handler is never imaged: its accesses keep the generic path.
// The inlined part is kept to a load and a compare deliberately - it is copied into every access site
// of m6502_run (a fuller test there cost ~65K of RAM).
// ---------------------------------------------------------------------------------------------------
uint32_t g_pageMbp[256];
volatile uint32_t g_romFills = 0;

void M6502CPU_romImageInvalidate(uint32_t lo, uint32_t hi)    // [lo,hi), any granularity.
{
    for (uint32_t pg = lo >> 8; pg < ((hi + 255u) >> 8) && pg < 256u; pg++)
        g_pageMbp[pg] = 0xFFFFFFFFu;
}

uint8_t M6502CPU_readMem(t_M6502CPU *cpu, uint16_t addr, uint32_t membankptr);
// Out of line: a page's first use after a remap. Validates (and for ROM copies in) the page, returns
// the byte. Only called for ROM-type blocks or PHYSICAL blocks inside the RAM window.
static uint8_t __attribute__((noinline)) __not_in_flash_func(m6502PageMiss)(t_M6502CPU *cpu, uint16_t a, uint32_t mbp)
{
    uint32_t pg = (uint32_t) a >> 8;
    if ((mbp >> 24) != MEMBANK_TYPE_ROM)
    {
        g_pageMbp[pg] = mbp;                                    // VIRTUAL RAM: the shadow is the RAM.
        return (m6502Shadow[a]);
    }
    const uint8_t *bm = &g_m6502MemioMap[pg << 5];             // 32 bytes = this page's 256 bits.
    for (uint32_t i = 0; i < 32u; i++)
        if (bm[i])
            return (M6502CPU_readMem(cpu, a, mbp));             // handlers here: never imaged.
    memcpy(&m6502Shadow[pg << 8], &cpu->_PSRAM->RAM[(mbp & 0x7FFFFFu) + ((uint32_t) a & 0x100u)], 256u);
    g_pageMbp[pg] = mbp;
    g_romFills++;
    return (m6502Shadow[a]);
}

// The inline test every fetch/read site uses. False = take the normal path.
static inline bool m6502NonBusByte(t_M6502CPU *cpu, uint16_t a, uint32_t mbp, uint8_t *out)
{
    if (M6502_PAGE_HIT(a, mbp))
    {
        SIM_CHARGE_ACCESS();
        *out = m6502Shadow[a];
        return (true);
    }
    if ((M6502_FEAT_PAGEIMG && (mbp >> 24) == MEMBANK_TYPE_ROM) ||
        (m6502Virt(a) && ((mbp >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))))
    {
        SIM_CHARGE_ACCESS();
        *out = m6502PageMiss(cpu, a, mbp);
        return (true);
    }
    return (false);
}

// The MISS half alone, for a caller that has already failed the page-image hit test (the opcode slow
// path: its only caller is the fused wrapper, which tests the hit inline) - saves re-testing it on
// every PHYSICAL fetch.
static inline bool m6502NonBusMiss(t_M6502CPU *cpu, uint16_t a, uint32_t mbp, uint8_t *out)
{
    if ((M6502_FEAT_PAGEIMG && (mbp >> 24) == MEMBANK_TYPE_ROM) ||
        (m6502Virt(a) && ((mbp >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))))
    {
        SIM_CHARGE_ACCESS();
        *out = m6502PageMiss(cpu, a, mbp);
        return (true);
    }
    return (false);
}

// Copy one 256-byte page image -> host RAM (it is about to be displayed). Clears its stale bit.
void M6502CPU_virtStreamPage(t_M6502CPU *cpu, uint32_t page)
{
    uint16_t base = (uint16_t) (page << 8);
    for (uint32_t i = 0; i < 256u; i++)
        M6502CPU_writePhysicalMem(cpu, (uint16_t) (base + i), m6502Shadow[base + i]);
    g_vidStale[page >> 5] &= ~(1u << (page & 31u));
    g_virtStreamed += 256u;
}
// Arm / disarm the window. Arming makes the image authoritative: [0,hi) marked valid with the given
// content (the MOS clears RAM itself at power-on), every page stale except the initial video map.
// The window tag (MEMBANK_FLAG_VIRT) for one block's entry: set on a PHYSICAL-type block inside the armed
// window, clear otherwise. Any code remapping a block below the window top builds its entry through this.
uint32_t __not_in_flash_func(M6502CPU_virtTag)(uint32_t blk, uint32_t entry)
{
    entry &= ~MEMBANK_FLAG_VIRT;
    if ((blk * MEMORY_BLOCK_SIZE) < g_virtRamHi &&
        ((entry >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)))
        entry |= MEMBANK_FLAG_VIRT;
    return (entry);
}

static void m6502VirtRetag(t_M6502CPU *cpu)
{
    for (uint32_t blk = 0; blk < (0x10000u / MEMORY_BLOCK_SIZE); blk++)
        cpu->_SRAM.membankPtr[blk] = M6502CPU_virtTag(blk, cpu->_SRAM.membankPtr[blk]);
}

void M6502CPU_virtArm(t_M6502CPU *cpu, uint16_t hi, const uint32_t initialVidMap[4])
{
    if (hi == 0)
    {
        g_virtRamHi = 0;
        if (cpu)
            m6502VirtRetag(cpu);                                 // window off: clear every tag.
        return;
    }
    memset(m6502Shadow, 0, hi);
    for (uint32_t w = 0; w < ((uint32_t) hi >> 5); w++)
        m6502ShadowValid[w] = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < 4; i++)
    {
        g_vidMap[i]   = initialVidMap[i];
        g_vidStale[i] = ~initialVidMap[i];
    }
    g_qBufLen   = 0;
    g_virtRamHi = hi;                                            // the window goes live...
    m6502VirtRetag(cpu);                                         // ...and its blocks are tagged.
}

// ---------------------------------------------------------------------------------------------------
// PACING ("speed"). Once RAM costs no bus cycle the CPU can outrun the host's clock; some software
// (games without frame locking) is unplayable that way, so the user chooses. g_paceMul = 0: max
// (unthrottled); 1 = real (the host clock) - the only two settings. The slice runs in short chunks and
// waits between them until real time has caught up - but never while an interrupt is waiting (an
// IRQ the CPU would take, or a new NMI edge): those end the wait at once, so pacing adds no latency.
// ---------------------------------------------------------------------------------------------------
volatile uint8_t  g_paceMul      = 0;
static bool       s_phi2Wired     = false;        // config "phi2wired": a 6512 host with PHI2 jumpered to the pin-39
                                                  // return - no repeater (see configFromJSON / M6502CPU_applyCpuModel).
static uint32_t   s_hostPeriodNs  = 500;          // host clock period (from hostClkHz), for the copy's rise placement.
static bool       s_dbeDriveCfg   = false;        // config "dbedrive": 6512 - the RP2350 drives the DBE node high (see M6502CPU_setDbeDrive).
static uint32_t   s_clkFly        = 1;            // config "clkfly": 1 = the 6512 flywheel copy (predictive, glitch-immune), 0 = the
                                                   // edge follower selected by phi2rise (0 repeater / >0 early rise). dbgsh `clkfly`.
static uint32_t   s_flyLowNs      = 254;          // config "flylow": the copy's low width, ns (the Master's PHI2 low measures 254-260).
static uint32_t   s_flyWinNs      = 60;           // config "flywin": resync window around the predicted fall, ns (centred).
static uint32_t   s_gclkFallNs    = 9;            // config "gclkfall": the RDY-gated clock's fall, ns after the HOST's fall (counted
                                                   // from the copy's rise): sets when the address SM dispatches and the latch samples.
static uint32_t   s_flyFallNs     = 35;           // config "flyfall": the copy's fall trails the host's by this, ns (0-90): a
                                                   // 65SC12's PHI2 OUT lag (tD02 35ns max), which is what gives write data its hold.
volatile uint8_t  g_stickyRw      = 0;            // (retired Oct 12 2026: the RDY-gated clock made sticky R/W unnecessary; kept 0.)
extern volatile uint8_t g_dbgIoPark;             // defined with the park helper below; set for the 6512.
static uint       s_syncPin       = M6502_PIN_CLK2_IN;   // the line the address SM and read latch synchronise to: the PHI2 copy,
                                                   // or on a 6512 the RDY-gated clock on CLK1_IN (see m6502_rdyclk / m6502RdyClockLoad).
volatile uint8_t  g_rdyClk        = 0;            // 6512: the RDY-gated clock is running (reads that would go gated use the ladder).
static uint32_t   s_clkLockNs     = 190;          // config "clklock": ns after each host PHI2 edge during which the 6512-mode
                                                   // clock follower ignores pin 37 (glitch lockout, dbgsh `clklock`; 0 = none).
static uint32_t   s_phi2RiseNs    = 30;           // config "phi2rise": ns after the host's FALL at which the 6512-mode
                                                  // PHI2 copy rises (m6502_clock_6512_early); its fall follows the host's.
                                                  // The '245 opens with the copy, so write data is on the bus during PHI1
                                                  // as a CMOS part's is - the Master captures it ~85-145ns after the fall
                                                  // (Oct 12 2026). 0 = plain level repeater. dbgsh `phi2rise`.
static const pio_program_t *s_clockProg = NULL;   // the clock program currently loaded on pio_2 (for live reload).
volatile uint32_t g_phi2ReturnHz = 0;             // main.c: the clock measured on the pin-39 return at boot.
// Raw opcodes the engine pushes into the cycle SM (pio_1, GPIOBASE 16). A WAIT GPIO index is relative to
// the block's base and, unlike a program loaded through pio_add_program, nothing rewrites it. The 6502
// encodings wait on CLK2 (GPIO32 = index 16): the phase we generate, which the Model B is tuned on and
// which must not change. A 6512-type host (MASTER) has no generated phase - CLK2 is an undriven input
// there - so M6502CPU_applyCpuModel points these at CLK2_IN (GPIO29 = index 13), the host's PHI2 as
// repeated or wired onto the pin-39 return. Waiting on the dead pin was the Master's FROZEN/lock-up:
// every gated op (quarantined block, I/O read, readphase lo/hi) stalled for ever.
static uint16_t   s_cycWaitHi     = 0x2090;       // wait 1 gpio <phi2>
static uint16_t   s_cycWaitLo     = 0x2010;       // wait 0 gpio <phi2>
static uint16_t   s_cycWaitLoD4   = 0x2410;       // wait 0 gpio <phi2> [4]
// Cycles per paced chunk: the burst length between real-time checks. VIRTUAL 64; a bus-locked
// PHYSICAL persona sets it smaller (tighter lock - RAM traffic at most a chunk early).
volatile uint8_t  g_paceChunk    = 64;
volatile uint32_t g_paceWaitUs   = 0;      // total time spent waiting (diagnostic).
// NO DEBT (a bus-locked PHYSICAL persona): time lost to the bus is never owed back. A chunk of
// bus-bound code runs slower than real time (every cycle is a real bus cycle plus the engine's
// overhead), and with the default 20ms allowance the pacer treats that as a debt the pico-served
// code that follows (a virtual OS ROM) may sprint to repay - and while behind, M6502CPU_paceSync
// places nothing, so I/O made from that code is compressed: a BBC's sound-chip /WE pulse (16.5
// cycles of OS code between two VIA writes) falls from 8.25us to ~3us and the SN76489 drops the
// byte. With this set, falling behind moves the time base up instead: pico-served code still
// runs at 1x and every I/O access is placed. The bus cycles ARE real time; there is nothing to catch up.
volatile uint8_t  g_paceNoDebt   = 0;

// Include Device drivers. These are included 'insitu', as on the Z80 side.
// (Driver #includes moved below the bus-engine globals they reference - see before the
// virtualFuncMap table.)

//-----------------------------------------
//               .----._.----.
//     Vss --01--|1         o|<-40-- nRES
//     RDY --02->|           |--39-> CLK2
//    CLK1 <-03--|           |<-38-- S.O.
//    nIRQ --04->|           |<-37-- CLK0
//      NC --05--|           |--36-- NC
//    nNMI --06->|           |--35-- NC
//    SYNC <-07--|           |--34-> R/nW
//     Vcc --08--|.---------.|<-33-> D0
//      A0 <-09--||  MOS    ||<-32-> D1
//      A1 <-10--||  6502   ||<-31-> D2
//      A2 <-11--||  CPU    ||<-30-> D3
//      A3 <-12--||         ||<-29-> D4
//      A4 <-13--|'---------'|<-28-> D5
//      A5 <-14--|           |<-27-> D6
//      A6 <-15--|           |<-26-> D7
//      A7 <-16--|           |--25-> A15
//      A8 <-17--|           |--24-> A14
//      A9 <-18--|           |--23-> A13
//     A10 <-19--|           |--22-> A12
//     A11 <-20--|           |--21-- Vss
//               '-----------'
//-----------------------------------------

//#define DUMP_PSRAM 1
//#define TEST_PSRAM 1
//#define DEBUG_PIO  1                    // Enable PIO debug logging

// PIO setup
static PIO pio_0 = pio0, pio_1 = pio1, pio_2 = pio2_hw;

// PIO 0 state machines.
static uint smAddr = PIO_SM_0, offsetAddr = 0;
static volatile uint8_t g_latchDebt = 0;       // undrained words in the free-running latch's RX
                                               // FIFO. EVERY drive produces exactly ONE capture
                                               // word (v4 single-push): fast/gated reads pop their
                                               // own; writes/park leave one for the successor.
static volatile uint8_t  g_burstLeft = 0;      // speculative-burst bytes still in flight beyond
static volatile uint16_t g_burstNext = 0;      // the consumed ones; next byte's address. Streamed
                                               // operands consume them with ZERO MMIO; any other
                                               // bus activity must FLUSH them into g_latchDebt
                                               // first so RX word order stays paired.
static volatile uint8_t  g_qBuf[8];            // HARVEST buffer: queue bytes rescued when a bus
static volatile uint16_t g_qBufAddr = 0;       // op breaks the stream - already 1-cycle-fetched,
static volatile uint8_t  g_qBufIdx  = 0;       // served to later fetches with ZERO bus ops.
static volatile uint8_t  g_qBufLen  = 0;       // Invalidated by writes into range, stream jumps
                                               // and resets (self-modifying-code safety).
static uint32_t g_ladderRungDelay = 1;   // 0 = safe-mode (all-zero delays); 1 = table active.
static const uint8_t g_ladderRungDelays[4] = {12, 12, 24, 0};  // asymmetric: see the loader note.
static uint smData = PIO_SM_1, offsetData = 0;   // R1: hosted on pio_2 (SM1; clock is SM0).
static uint smLatch = PIO_SM_2, offsetLatch = 0;   // transparent read latch (m6502_latch, pio_0).

// PIO 1 state machines.
static uint smCycle = PIO_SM_0, offsetCycle = 0;
static uint16_t g_wrJmpInstr = 0;   // R2v2: 'jmp wdrive' instr embedded in write words.
static uint16_t g_rdJmpInstr = 0;   // R8: 'jmp rdrive' - no-capture read drive (shadow-serve).
// R8 EPILOGUE (2026-09-23): rdrive + this word were A/B-measured on hardware and LOST - no-
// capture data serves cost Elite 4 points (87->83, decisive same-session flips). The capture/
// debt pipeline is LOAD-BEARING FLOW CONTROL: debt pressure sizes the branch-serve bursts,
// refills the qBuf stream and forces the real reads that keep shadow verification alive.
// rdrive stays in the PIO (inert, 32/32) and this macro remains for future personas to re-run
// the experiment; the serve paths are back to the proven capturing+gated form.
// A no-capture serve word: the ladder drives the address (vanilla bus), the latch never wakes.
#define M6502_ADDR_RDNC(naddr)  (((uint32_t) g_rdJmpInstr << 16) | (uint16_t)(naddr))
// I/O CHASE (the PiCoPro/Tube fix, 2026-09-26). We hold the last driven address across idle
// host cycles; every held PHI2 high keeps that address DECODED. Harmless on all level-read
// registers (VIA/FDC status - the BBC ran for weeks like this) but DESTRUCTIVE on the Tube
// ULA's FIFO registers: each extra decoded high pops another byte (the 1-in-5-characters
// PiCoPro banner, then protocol desync and a dead keyboard). A real 6502 never re-decodes -
// its next cycle is always some other bus op. Fix: CHASE every I/O-window access with a
// no-capture park drive (the R8 rdrive path) queued right behind it, so the register is
// decoded for exactly its own cycle. The park read itself (default $FFFC, persona-settable
// "ioparkaddr") is a side-effect-free ROM read, once per I/O access - real-6502-like cost.
volatile uint8_t g_dbgIoChase = 1;

// WRITE-PENDING FENCE: after a NATIVE write dispatch the envelope SM is still mid-sequence; the
// very next address push must wait for it to re-park (start_cycle raises irq0 right after the
// strobe fall) or the ladder replaces the write's address BEFORE the strobe - the misdirected-
// write corruption pipetest caught (legacy's C-blocked word-feeding provided this ordering by
// accident). C keeps all its compute overlap; only the next push synchronises.
volatile uint8_t g_wrPending = 0;
volatile uint8_t g_wrInFlight = 0;  // R2v3: a fire-and-forget write word may still be queued or
                                    // mid-dispatch in the addr SM. Writes produce NO capture, so
                                    // m6502LatchDrain can no longer prove the SM idle - the fence
                                    // v2.162 relied on implicitly before every gated exec (the
                                    // M1_2 A0-A2-thrash corruption: an exec between a word's two
                                    // 'out' halves skews the OSR 16 bits FOREVER).
// Every PHYSICAL bus op pushes through here. As a plain 'static inline' LTO emitted it out of line
// in FLASH (all images) - each push ran from XIP, stalling on Core 0's flash traffic. Now: the
// common case (no fence pending, FIFO has room) is inline - two tests and the store; the waits are
// one RAM-resident out-of-line routine (keeps the ~430 inlined access sites small).
static void __attribute__((noinline)) __not_in_flash_func(m6502PushAddrWait)(void)
{
    if (g_wrPending)
    {
        STALLED(3, WAIT_IRQ_SET(pio_1, 0));
        g_wrPending = 0;
    }
    // R2v3c UNIVERSAL BACKPRESSURE: PUSH_FIFO is a raw txf write - it DROPS when full. v2.162
    // never filled the FIFO because every write's LatchDrain was a hard sync point; with fire-
    // and-forget writes C outruns the 2MHz bus on serve-fed copy loops (~5 pushes/us vs 2
    // dispatches/us), the FIFO fills within ~10 ops, and ONE dropped serve word = its capture
    // never arrives = debt over-count = LatchDrain blocks forever (the Elite-load freeze at
    // t=1.7535s, LA-proven: bus parks after a write burst, no gated drive ever emerges). The
    // spin IS the correct backpressure and can never deadlock: the ladder free-runs, and every
    // gated exec is preceded by the WriteSettle echo which proves the FIFO empty.
    STALLED(0, while (pio_sm_is_tx_fifo_full(pio_0, smAddr)) tight_loop_contents());
}
static inline __attribute__((always_inline)) void m6502PushAddr(uint32_t w)
{
    if (g_wrPending || pio_sm_is_tx_fifo_full(pio_0, smAddr))
        m6502PushAddrWait();
    PUSH_FIFO(pio_0, smAddr, w);
}

// FETCH ECHO, per transition. The MEMC latches "code in $C000-$DFFF" from the SYNC cycles it sees;
// pico-served opcodes show it nothing. Echoing every served opcode (the first version) cost ~3% of
// Core 1 in Elite with the pico MOS (a push per MOS instruction, all of it interrupt code). The
// latch only changes at an entry to or exit from the region, so one RDNC|SYNC word at each
// transition keeps it exact: between transitions either the region is unchanged or a bus-fetched
// opcode (RAM code, BRSERVE's fetch word) carries its own SYNC. g_mosExec is forced to an impossible
// value when E rises and at reset so the first tracked opcode always echoes.
static inline void m6502MosExecTrack(uint16_t address)
{
    uint8_t mos = ((uint16_t) (address - 0xC000u) < 0x2000u) ? 1u : 0u;
    if (mos != g_mosExec)
    {
        g_mosExec = mos;
        m6502PushAddr((((uint32_t) (g_rdJmpInstr | g_fetchSyncBits)) << 16) | (uint16_t) ~address);
        g_fetchEchoCount++;
        M6502CPU_steerWindow(0, g_accXBit || (g_accEBit && mos));
    }
}

static uint smSo = PIO_SM_1, offsetSo = 0;
static uint smIrq = PIO_SM_2, offsetIrq = 0;
static uint smNmi = PIO_SM_3, offsetNmi = 0;

// PIO 2 state machines.
static uint smClock = PIO_SM_0, offsetClock = 0;

//-------------------------------------------------------------------------------------------------
// JSON configration helper tables.
//-------------------------------------------------------------------------------------------------

// Lookup table for memory types.
// This table defines the types of memory an external JSON config can configure.
// Other memory types exist, such as PTR but these are currently left for internal use by drivers or
// virtual persona's.
static const t_StringValuePair memoryTypeMap[] = {
    {"PHYSICAL", MEMBANK_TYPE_PHYSICAL},
    {"PHYSICALVRAM", MEMBANK_TYPE_PHYSICAL_VRAM},
    {"PHYSICALHW", MEMBANK_TYPE_PHYSICAL_HW},
    {"RAM", MEMBANK_TYPE_RAM},
    {"VRAM", MEMBANK_TYPE_VRAM},
    {"ROM", MEMBANK_TYPE_ROM},
    {"FUNC", MEMBANK_TYPE_FUNC},
};
static const size_t memoryTypeMapSize = sizeof(memoryTypeMap) / sizeof(memoryTypeMap[0]);

// Lookup table for function mappings.
// Functions are used as replacement to memory/IO blocks or single addresses for read/write, ie. inbyte = func(addr, outbyte),
// OR as additions which are executed in tandem to an internal memory access (not IO) but any returned inbyte is discarded.
// This table allows JSON configuration to specify a function by giving a text name which is then mapped to the actual
// internal function.
static const t_FuncMap funcMap[] = {
    //    {"DRAMREFRESH",         M6502CPU_refreshDRAM},                        // This function is intended to perform dummy M1 Fetch cycles in order
    // to refresh host DRAM during internal RAM access.
};
static const size_t funcMapSize = sizeof(funcMap) / sizeof(funcMap[0]);

// Lookup table for task mappings.
// This table defines a set of selectable tasks to perform post memory block configuration. They are specified
// in the JSON setup of 'memory' address space and executed after the internal configuration has been set according
// to the JSON properties.
// ie. Copy host motherboard ROM to internal RAM based ROM (CPPTORAM).
static const t_TaskMap taskMap[] = {
    // Cast as per Z80CPU.c: the tasks return void, t_MemoryTask is declared returning uint8_t *
    // so that the same slot can also hold a value-returning handler. The return is never read here.
    {"COPYTOPHYSICAL", (t_MemoryTask) M6502CPU_taskMirrorInternalRAMToPhysical},  // This task copies internal RAM to host motherboard memory.
    {"COPYTORAM", (t_MemoryTask) M6502CPU_taskMirrorPhysicalToInternalRAM},       // This task copies host motherboard memory into internal RAM.
};
static const size_t taskMapSize = sizeof(taskMap) / sizeof(taskMap[0]);

// Lookup table for Device driver or Persona function mappings.
// This table defines a set of functions which implements a virtual device driver, ie. a RAM disk
// or installs a complete persona, such as an MZ700, where memory banking, virtual devices such as cassette (from SD image),
// Ramdisk etc are configured.
//
// In the JSON configuration, the virtual device driver or persona is referenced by a text name, many such entries can
// exist according to requirements.
#ifdef INCLUDE_OPEN6502_DRIVERS
#include "drivers/Other/Open6502.c"  // Generic/experimenter 6502 persona.
#include "psramArena.h"
#include "psramArena.c"             // PSRAM arena: the driver buffers above the personas' slots (unity build, like the drivers).
#include "drivers/Acorn/AcornDisc.h" // blank DFS/ADFS discs and the "ram:" spec: the floppy engine's RAM discs (every 6502 model) and the Winchester's.
#include "drivers/Acorn/BBCFDC.h"   // floppy controller engine: the BBC-FDC interface AND the WD1770/I8271 catalogue devices.
#include "drivers/Acorn/BBCNet.h"   // Econet/AUN engine: the BBC-NET interface AND the MC6854 catalogue device.
    #ifdef INCLUDE_ACORN_DRIVERS
#include "drivers/Acorn/BBCCMT.h"   // prototypes for the persona below; body included after it.
#include "drivers/Acorn/BBCMMC.h"   // virtual MMFS card - same arrangement.
#include "drivers/Acorn/BBCSCSI.h"  // virtual SCSI host adapter (1 MHz bus Winchester) - same arrangement.
#include "drivers/Acorn/BBCJim.h"   // JIM paged RAM on the 1 MHz bus (Pi1MHz convention) - same arrangement.
#include "drivers/Acorn/BBCPrinter.h" // virtual parallel printer on the User VIA - same arrangement.
#include "drivers/Acorn/BBCRS423.h" // virtual RS423 serial port over the cassette's ACIA/ULA model - same arrangement.
#include "drivers/Acorn/BBCTeletext.h" // virtual Acorn Teletext adapter on the 1 MHz bus - same arrangement.
#include "drivers/Acorn/BBCModelB.c" // Acorn BBC Model B persona (shares Open6502's ROM loader,
                                     // hence nested under it; sits below the bus-engine globals
                                     // its Master mode references).
#include "drivers/Acorn/BBCCMT.c"    // Virtual UEF cassette deck (ACIA/SERPROC) - owned by the
                                     // BBC persona, hence included after it.
#include "drivers/Acorn/BBCMMC.c"    // Virtual MMFS card (SD card behind the User VIA).
#include "drivers/Acorn/BBCSCSI.c"   // Virtual Acorn SCSI host adapter: ADFS Winchester images on the 1 MHz bus.
#include "drivers/Acorn/BBCJim.c"     // JIM paged RAM ($FCFD-$FCFF page registers, $FD00-$FDFF window).
#include "drivers/Acorn/BBCPrinter.c" // Virtual parallel printer (User VIA port A, spooled to the SD card) - layered over the MMFS card's overlay.
#include "drivers/Acorn/BBCRS423.c"   // Virtual RS423 serial port (USB CDC 2 / TCP) - layered over the cassette's ACIA/ULA model.
#include "drivers/Acorn/BBCTeletext.c" // Virtual Acorn Teletext adapter ($FC10-$FC13): capture files or a packet server, one source per channel.
#include "drivers/Acorn/BBCVirt.c"   // BBC-B VIRTUAL mode (RAM in the pico, video write-through,
                                     // ROM capture, pacing) - uses BBCModelB.c's statics.
    #endif
    #ifdef INCLUDE_APPLE_DRIVERS
#include "drivers/Apple/AppleACI.c"  // Virtual ACI cassette card - owned by the Apple I persona.
#include "drivers/Apple/AppleI.c"    // Apple I persona (shares Open6502's ROM loader, hence nested under it).
    #endif
// The two engines below serve the BBC persona's interfaces when INCLUDE_ACORN_DRIVERS is set and the
// catalogue devices (devices.c) on every 6502 model, so they are compiled for every 6502 build.
#include "drivers/Acorn/AcornDisc.c"  // Blank disc images + the RAM disc spec parser (the floppy engine's RAM discs need it on every model).
#include "drivers/Acorn/BBCFDC.c"    // Virtual 8271/1770 floppy controller (chip models in drivers/I8271.c, WD177x.c).
#include "drivers/Acorn/BBCNet.c"    // Virtual Econet (chip model in drivers/MC6854.c).
#endif

static const t_VirtualFuncMap virtualFuncMap[] = {
    #ifdef INCLUDE_OPEN6502_DRIVERS
    // Generic/experimenter persona: a vanilla 6502 with no machine-specific hardware - the persona of
    // the Open6502 target, and of any machine without a driver of its own.
    {"Open6502", (t_VirtualFunc) Open6502_Init},
        #ifdef INCLUDE_ACORN_DRIVERS
    {"BBC-B",    (t_VirtualFunc) BBCModelB_Init},
    {"BBC-Master", (t_VirtualFunc) BBCModelB_Init},   // the same driver in Master-HOST mode (BBCModelB_SetHostMaster).
        #endif
        #ifdef INCLUDE_APPLE_DRIVERS
    {"AppleI",   (t_VirtualFunc) AppleI_Init},
        #endif
    #endif
};

// MACHINE-TUNING dispatch: a driver may carry the machine knowledge the bus engine speculates
// by (I/O window, shadow-write window, paging register - see the g_* tuning globals). Applied
// at CONFIG PARSE time when the driver is selected, BEFORE the driver object's own JSON keys,
// so every driver default is config-overridable. Siblings with different silicon or maps (BBC
// Master/65C12) get drivers - and rows - of their own.
typedef struct { const char *name; void (*tuning)(t_M6502CPU *cpu); } t_TuningMap;
static const t_TuningMap tuningMap[] = {
    #if defined(INCLUDE_OPEN6502_DRIVERS) && defined(INCLUDE_ACORN_DRIVERS)
    {"BBC-B", BBCModelB_Tuning},
    {"BBC-Master", BBCMaster_Tuning},
    #endif
    #if defined(INCLUDE_OPEN6502_DRIVERS) && defined(INCLUDE_APPLE_DRIVERS)
    {"AppleI", AppleI_Tuning},
    #endif
};
static const size_t tuningMapSize = sizeof(tuningMap) / sizeof(tuningMap[0]);
static const size_t virtualFuncMapSize = sizeof(virtualFuncMap) / sizeof(virtualFuncMap[0]);

// Function to compare a string to an array of constants (case-insensitive) and return a value
uint8_t M6502CPU_getMemoryType(const char *input)
{
    // Locals.

    if (!input)
    {
        return (MEMBANK_TYPE_UNKNOWN);
    }

    // Iterate through the lookup table
    for (size_t i = 0; i < memoryTypeMapSize; i++)
    {
        const char *constant = memoryTypeMap[i].constant;
        size_t constantLen = strlen(constant);
        // Compare case-insensitively and ensure exact match
        if (strncasecmp(input, constant, constantLen) == 0 && strlen(input) == constantLen)
        {
            return (memoryTypeMap[i].value);
        }
    }

    return (MEMBANK_TYPE_UNKNOWN);
}

// Function to map a function name to a function pointer (case-insensitive)
t_MemoryFunc M6502CPU_getMemoryFunc(const char *funcName)
{
    // Locals.

    if (!funcName)
    {
        return NULL;
    }

    // Loop through looking for a function name match and if found return the address of the internal function.
    for (size_t i = 0; i < funcMapSize; i++)
    {
        const char *constant = funcMap[i].funcName;
        size_t constantLen = strlen(constant);
        if (strncasecmp(funcName, constant, constantLen) == 0 && strlen(funcName) == constantLen)
        {
            return funcMap[i].funcPtr;
        }
    }

    return NULL;
}

// Function to map a task name to a function pointer (case-insensitive)
t_MemoryTask M6502CPU_getMemoryTask(const char *taskName)
{
    // Locals.

    // Exit if no name provided!
    if (!taskName)
    {
        return NULL;
    }

    // Loop through looking for a function name match and if found return the address of the internal function.
    for (size_t i = 0; i < taskMapSize; i++)
    {
        const char *constant = taskMap[i].taskName;
        size_t constantLen = strlen(constant);
        if (strncasecmp(taskName, constant, constantLen) == 0 && strlen(taskName) == constantLen)
        {
            return taskMap[i].taskPtr;
        }
    }

    return NULL;
}

// Function to map a virtual function name to a function pointer (case-insensitive)
t_VirtualFunc M6502CPU_getVirtualFunc(const char *funcName)
{
    // Locals.

    if (!funcName)
    {
        return NULL;
    }

    // Loop through looking for a function name match and if found return the address of the internal function.
    for (size_t i = 0; i < virtualFuncMapSize; i++)
    {
        const char *constant = virtualFuncMap[i].virtualFuncName;
        size_t constantLen = strlen(constant);
        if (strncasecmp(funcName, constant, constantLen) == 0 && strlen(funcName) == constantLen)
        {
            return virtualFuncMap[i].virtualFuncPtr;
        }
    }

    return NULL;
}

// Helper function for parsing the JSON configuration and setting up the memory configuration.
bool M6502CPU_configMemoryFromJSON(t_M6502CPU *cpu, cJSON *memorymap, size_t items)
{
    // Locals.
    bool result = true;

    // Iterate over memory array
    size_t validMemConfigs = 0;
    for (size_t i = 0; i < items; i++)
    {
        cJSON *memoryItem = cJSON_GetArrayItem(memorymap, i);
        if (!cJSON_IsObject(memoryItem))
        {
            debugf("Warning: Memory item %zu is not an object, skipping\n", i);
            continue;
        }

        // Extract fields
        cJSON *enable = cJSON_GetObjectItem(memoryItem, "enable");
        cJSON *addr = cJSON_GetObjectItem(memoryItem, "addr");
        cJSON *size = cJSON_GetObjectItem(memoryItem, "size");
        cJSON *type = cJSON_GetObjectItem(memoryItem, "type");
        cJSON *func = cJSON_GetObjectItem(memoryItem, "func");
        cJSON *bank = cJSON_GetObjectItem(memoryItem, "bank");
        cJSON *task = cJSON_GetObjectItem(memoryItem, "task");
        cJSON *file = cJSON_GetObjectItem(memoryItem, "file");

        // Skip entries which arent enabled.
        if (cJSON_IsNumber(enable) && enable->valueint != 1)
        {
            debugf("Warning: Memory item %zu is not enabled, skipping\n", i);
            continue;
        }

        // Validate fields
        if (!cJSON_IsNumber(addr) || !cJSON_IsNumber(size) || !cJSON_IsString(type) || !cJSON_IsString(func) || !cJSON_IsNumber(bank) ||
            !cJSON_IsString(task) || !cJSON_IsString(file) || (int32_t) addr->valuedouble < 0 || (uint32_t) addr->valuedouble >= 0x10000 ||
            (int32_t) size->valuedouble < MEMORY_BLOCK_SIZE || (uint32_t) size->valuedouble >= 0x10000 || (int16_t) bank->valueint < 0 ||
            (uint16_t) bank->valueint >= MEMORY_PAGE_BANKS)
        {
            debugf("Warning: Invalid or missing fields in memory item %zu, skipping\n", i);
            debugf("addr=%x,size=%x,type=%s,func=%s,bank=%d,task=%s,file=%s\r\n",
                   (uint32_t) addr->valuedouble,
                   (uint32_t) size->valuedouble,
                   type->valuestring,
                   func->valuestring,
                   (uint32_t) bank->valuedouble,
                   task->valuestring,
                   file->valuestring);
            continue;
        }

        // Setup the primary memory pointer according to the parameters provided. JSON currently only configures
        // per memory block, any finer granularity is done via a virtual driver function setup in the 'virtual' array.
        uint16_t block = (uint32_t) addr->valuedouble / MEMORY_BLOCK_SIZE;
        uint16_t blockAddr = (block * MEMORY_BLOCK_SIZE);
        uint16_t blockBankAddr = blockAddr + ((uint16_t) bank->valuedouble * MEMORY_PAGE_SIZE);
        uint16_t blockSize =
            (uint16_t) size->valuedouble < MEMORY_BLOCK_SIZE ? MEMORY_BLOCK_SIZE : ((uint16_t) size->valuedouble / MEMORY_BLOCK_SIZE) * MEMORY_BLOCK_SIZE;
        uint8_t memType = M6502CPU_getMemoryType(type->valuestring);
        t_MemoryFunc thisFunc = M6502CPU_getMemoryFunc(func->valuestring);
        debugf("block=%0x,blockAddr=%0x,blockBankAddr=%0x,blockSize=%0x, memType=%0x\r\n", block, blockAddr, blockBankAddr, blockSize, memType);

        if (thisFunc == NULL && strlen(func->valuestring) > 0)
        {
            debugf("Warning: Unknown function '%s' in config file item %zu, memory range %04x->%04x will not be serviced.\r\n",
                   func->valuestring,
                   i,
                   addr->valuedouble,
                   (uint16_t) (addr->valuedouble + size->valuedouble));
        }

        // Setup an associated function or NULL if none (or PHYSICAL) for all regions in the block.
        // PHYSICAL_VRAM can have a function associated as it may be prudent to render in internal RAM and then copy to
        // physical VRAM and vis-a-viz.
        for (uint16_t idx = 0; idx < blockSize; idx++)
        {
            M6502_SET_MEMIO(cpu, blockAddr + idx, ((memType == MEMBANK_TYPE_PHYSICAL || memType == MEMBANK_TYPE_PHYSICAL_HW) ? NULL : thisFunc));
        }
        switch (memType)
        {
        case MEMBANK_TYPE_PHYSICAL:
        case MEMBANK_TYPE_PHYSICAL_VRAM:
        case MEMBANK_TYPE_PHYSICAL_HW:
        case MEMBANK_TYPE_RAM:
        case MEMBANK_TYPE_VRAM:
        case MEMBANK_TYPE_ROM:
            for (uint16_t idx = 0; idx < blockSize / MEMORY_BLOCK_SIZE; idx++)
            {
                cpu->_SRAM.membankPtr[block + idx] = (memType << 24) | (blockBankAddr + (idx * MEMORY_BLOCK_SIZE));
            }
            break;
        case MEMBANK_TYPE_FUNC:
            for (uint16_t idx = 0; idx < blockSize / MEMORY_BLOCK_SIZE; idx++)
            {
                cpu->_SRAM.membankPtr[block + idx] = (memType << 24) | (blockBankAddr + (idx * MEMORY_BLOCK_SIZE));
            }
            break;
        case MEMBANK_TYPE_UNKNOWN:
        default:
            debugf("Warning: Unknown memory type in memory item %zu\r\n", i);
            break;
        }

        debugf("Reading file:%s\r\n", file->valuestring);

        // If a filename is provided then we need to read a file and load it into internal RAM addressed by the given
        // address + Bank offset for size bytes (regardless of ROM size). This allows the loading of RAM Banks if needed.
        if (file->valuestring != NULL && file->valuestring[0] != 0x00)
        {
            // Read the file from ESP32. memLocation is a uint8_t ** (ESP_readFile advances the
            // caller's pointer as it streams), so the destination must be taken into a local
            // first rather than passing the address of an array element.
            uint8_t *dest = &cpu->_PSRAM->RAM[blockBankAddr];
            result = (bool) ESP_readFile(file->valuestring, NULL, NULL, NULL, &dest, blockSize, false, blockBankAddr);
            if (!result)
            {
                debugf("Error: Failed to read file %s\r\n", file->valuestring);
            }
        }

        // Execute any requested task, ie. Mirror hardware ROM to internal RAM.
        // Task is run last in case reverse loading of a file to physical memory is required.
        t_MemoryTask thisTask = M6502CPU_getMemoryTask(task->valuestring);
        if (thisTask != NULL)
        {
            // Only run on block boundaries.
            thisTask(cpu, blockBankAddr, blockAddr, blockSize);
        }

        validMemConfigs++;
    }

    return (result);
}

// Helper function for parsing the JSON configuration and setting up the Driver configuration struct used by drivers to
// initialise.
bool M6502CPU_configDriversFromJSON(t_M6502CPU *cpu, cJSON *driversmap, size_t driversCount)
{
    // Locals.
    bool result = true;

    // Allocate memory for the array of driver configurations.
    if (!cpu->_drivers.driver)
        cpu->_drivers.driver = (t_drvConfig *) calloc(driversCount, sizeof(t_drvConfig));
    if (!cpu->_drivers.driver)
    {
        debugf("Warning: Cannot allocate memory to store the drivers configurations, driver count:%zu, aborting driver config\r\n", driversCount);
        return (false);
    }

    // Iterate over Drivers array and extract devices and drivers.
    int validDrivers = 0;
    for (size_t driverconfig = 0; driverconfig < driversCount; driverconfig++)
    {
        cJSON *driver = cJSON_GetArrayItem(driversmap, driverconfig);
        if (!cJSON_IsObject(driver))
        {
            debugf("Warning:Virtual driver %zu is not an object, skipping\r\n", driverconfig);
            continue;
        }

        // Skip drivers which arent enabled.
        cJSON *enableDriver = cJSON_GetObjectItem(driver, "enable");
        if (cJSON_IsNumber(enableDriver) && enableDriver->valueint != 1)
        {
            debugf("Warning:Virtual driver %zu is not enabled, skipping\r\n", driverconfig);
            continue;
        }

        // Extract fields. name=name of driver, rom=roms to load and locations for this driver.
        // Name of driver, must also have an associated function mapped to it.
        cJSON *driverName = cJSON_GetObjectItem(driver, "name");
        if (!cJSON_IsString(driverName))
        {
            debugf("Error: 'driver ROM' %zu is missing name\r\n", driverconfig);
            continue;
        }
        if (M6502CPU_getVirtualFunc(driverName->valuestring) == NULL)
        {
            debugf("Error: 'driver ROM' name %zu is not recognised.\r\n", driverconfig);
            continue;
        }

        // MACHINE TUNING - the driver is the home of machine knowledge (a BBC Master/65C12
        // differs from a Model B, so these belong per-driver, never per-build). Order: the
        // driver's compiled-in defaults (tuningMap), then the driver object's own JSON keys
        // as overrides. All remain live-tunable from the debug shell.
        for (size_t t = 0; t < tuningMapSize; t++)
        {
            if (strcasecmp(driverName->valuestring, tuningMap[t].name) == 0)
            {
                tuningMap[t].tuning(cpu);
                break;
            }
        }
        {
            struct { const char *key; volatile uint16_t *v16; volatile uint8_t *v8; uint32_t max; } tune[] = {
                {"ioregionlo",   &g_ioRegionLo,   NULL, 0xFFFF},  // I/O window (speculation guard).
                {"ioregionhi",   &g_ioRegionHi,   NULL, 0xFFFF},
                {"shadowwrlo",   &g_shadowWrLo,   NULL, 0xFFFF},  // write-through RAM window.
                {"shadowwrhi",   &g_shadowWrHi,   NULL, 0xFFFF},
                {"pageregaddr",  &g_pageRegAddr,  NULL, 0xFFFF},  // paging register + decode mask.
                {"pageregmask",  &g_pageRegMask,  NULL, 0xFFFF},
                {"pageregionlo", &g_pageRegionLo, NULL, 0xFFFF},  // region the register remaps.
                {"pageregionhi", &g_pageRegionHi, NULL, 0xFFFF},
                {"burstspec",    NULL, &g_burstSpec,    6},       // speculative fetch depth 1-6.
                {"busserve",     NULL, &g_dbgServe,     1},       // shadow-serve reads.
                {"buspipe",      NULL, &g_dbgBusPipe,   1},       // 1-cycle pipelined ops.
                {"fastfetch",    NULL, &g_dbgPipeFetch, 1},       // fetches use the fast path.
            };
            for (uint32_t t = 0; t < sizeof(tune) / sizeof(tune[0]); t++)
            {
                cJSON *it = cJSON_GetObjectItem(driver, tune[t].key);
                uint32_t v;
                if (cJSON_IsNumber(it))
                    v = (uint32_t) it->valuedouble;
                else if (cJSON_IsBool(it))
                    v = cJSON_IsTrue(it) ? 1u : 0u;
                else
                    continue;
                if (v > tune[t].max)
                    v = tune[t].max;
                if (tune[t].v16) *tune[t].v16 = (uint16_t) v;
                else             *tune[t].v8  = (uint8_t) v;
                debugf("Bus tuning (%s): %s = 0x%04X\n", driverName->valuestring, tune[t].key, (unsigned) v);
            }
        }
        #ifdef INCLUDE_ACORN_DRIVERS
        // BBC-B driver-specific: "modelaram" overlays $4000-$7FFF with virtual 16K for a Model A
        // host (same machine, half the RAM) - see BBCModelB.c for the how and the video caveat.
        if (strcasecmp(driverName->valuestring, "BBC-B") == 0 || strcasecmp(driverName->valuestring, "BBC-Master") == 0)
        {
            // BBC-Master: a REAL Master 128 host (65SC12 socket). The B driver's code with the Master
            // model's emulation left to the hardware - see BBCModelB_SetHostMaster.
            if (strcasecmp(driverName->valuestring, "BBC-Master") == 0)
                BBCModelB_SetHostMaster(1u);
            // Master mode keeps its own socket set so flipping "mastermode" does not mean re-entering
            // the ROMs: with it on, "mastersockets" / "masterossocket" replace "sockets" / "ossocket"
            // once the set holds something (a socket entry, or an enabled OS socket - Master mode
            // needs a MOS 3.x image there anyway). An empty or absent Master set means the Model B
            // set serves both modes, as it always did (older configs, hand-edited ones).
            cJSON *bbcSockets  = cJSON_GetObjectItem(driver, "sockets");
            cJSON *bbcOsSocket = cJSON_GetObjectItem(driver, "ossocket");
            {
                cJSON *mmk = cJSON_GetObjectItem(driver, "mastermode");
                if (cJSON_IsBool(mmk) && cJSON_IsTrue(mmk))
                {
                    cJSON *ms  = cJSON_GetObjectItem(driver, "mastersockets");
                    cJSON *mo  = cJSON_GetObjectItem(driver, "masterossocket");
                    cJSON *moe = cJSON_IsObject(mo) ? cJSON_GetObjectItem(mo, "enable") : NULL;
                    bool   osOn = (cJSON_IsNumber(moe) && moe->valueint == 1) || cJSON_IsTrue(moe);
                    if ((cJSON_IsArray(ms) && cJSON_GetArraySize(ms) > 0) || osOn)
                    {
                        bbcSockets  = cJSON_IsArray(ms) ? ms : NULL;
                        bbcOsSocket = cJSON_IsObject(mo) ? mo : NULL;
                        debugf("BBC Master: Master-mode socket set in use (%d socket%s, OS socket %s)\n",
                               bbcSockets ? cJSON_GetArraySize(bbcSockets) : 0, (bbcSockets && cJSON_GetArraySize(bbcSockets) == 1) ? "" : "s",
                               osOn ? "set" : "none");
                    }
                    else
                        debugf("BBC Master: no Master-mode socket set (\"mastersockets\") - the Model B sockets apply\n");
                }
            }
            // Driver mode, as on the picoZ80 hosts: "type": "PHYSICAL" (default - every RAM cycle on
            // the bus) or "VIRTUAL" (RAM in the pico, video RAM written through, physical ROMs
            // captured at boot - BBCVirt.c). "speed" paces VIRTUAL mode: real (100%) or max.
            // Parsed FIRST: "modelaram" below depends on it.
            {
                cJSON *dty = cJSON_GetObjectItem(driver, "type");
                cJSON *spd = cJSON_GetObjectItem(driver, "speed");
                cJSON *rcp = cJSON_GetObjectItem(driver, "romcapture");
                uint8_t virt = (cJSON_IsString(dty) && strcasecmp(dty->valuestring, "VIRTUAL") == 0) ? 1u : 0u;
                uint8_t pace = 1u;
                if (cJSON_IsString(spd))
                {
                    if (strcasecmp(spd->valuestring, "max") == 0)       pace = 0u;
                    else if (strcasecmp(spd->valuestring, "real") != 0)
                        debugf("BBC-B: unknown speed '%s' (real/max), using real\n", spd->valuestring);
                }
                BBCVirt_SetConfig(virt, pace, cJSON_IsBool(rcp) ? (cJSON_IsTrue(rcp) ? 1u : 0u) : 1u);
                // PHYSICAL timing: "locked" (default) holds the CPU to the machine's own clock - it
                // waits internally, the bus never sees an extra cycle; "free" lets it run as fast as
                // the engine goes (virtual ROMs and served RAM reads cost no bus time).
                cJSON *tmg = cJSON_GetObjectItem(driver, "timing");
                uint8_t lock = 1u;
                if (cJSON_IsString(tmg))
                {
                    if (strcasecmp(tmg->valuestring, "free") == 0)        lock = 0u;
                    else if (strcasecmp(tmg->valuestring, "locked") != 0)
                        debugf("BBC-B: unknown timing '%s' (locked/free), using locked\n", tmg->valuestring);
                }
                BBCVirt_SetPhysTiming(lock);
                // Per-socket opt-out from ROM capture: { "socket": n, "capture": false } (the entry
                // need not be enabled) - for ROM boards that page themselves with writes.
                cJSON *skc = bbcSockets;                 // the set the mode selects (see above).
                for (int sk = 0; cJSON_IsArray(skc) && sk < cJSON_GetArraySize(skc); sk++)
                {
                    cJSON *sj  = cJSON_GetArrayItem(skc, sk);
                    cJSON *cap = cJSON_IsObject(sj) ? cJSON_GetObjectItem(sj, "capture") : NULL;
                    cJSON *no  = cJSON_IsObject(sj) ? cJSON_GetObjectItem(sj, "socket") : NULL;
                    if (cJSON_IsBool(cap) && !cJSON_IsTrue(cap) && cJSON_IsNumber(no))
                        BBCVirt_SetNoCapture((uint8_t) no->valuedouble);
                }
            }
            cJSON *mA = cJSON_GetObjectItem(driver, "modelaram");
            if (cJSON_IsBool(mA))
                BBCModelB_SetModelARam(cpu, cJSON_IsTrue(mA) ? 1u : 0u);
            // Sideways sockets: [{"socket":0-15, "enable":1, "ram":bool, "file":"..."}] - an
            // enabled socket overrides the physical bank (virtual ROM from file, or sideways
            // RAM). Loading + the ROMSEL-follow hook happen in BBCModelB_Init.
            // OS socket: {"enable":1, "file":"..."} - 16K OS ROM over $C000-$FFFF with the
            // I/O window passed through (see BBCModelB.c).
            cJSON *osj = bbcOsSocket;                    // "ossocket", or "masterossocket" in Master mode.
            if (cJSON_IsObject(osj))
            {
                cJSON *oen = cJSON_GetObjectItem(osj, "enable");
                cJSON *ofl = cJSON_GetObjectItem(osj, "file");
                cJSON *oof = cJSON_GetObjectItem(osj, "fileoffset");
                if (((cJSON_IsNumber(oen) && oen->valueint == 1) || cJSON_IsTrue(oen)) &&
                    cJSON_IsString(ofl))
                    BBCModelB_SetOsSocket(ofl->valuestring);
                if (cJSON_IsNumber(oof))
                    BBCModelB_SetOsFileOfs((uint32_t) oof->valuedouble);
            }
            // Persistence backend for the virtual CMOS and sideways-RAM sockets:
            // "sd" (default), "flash" (RP2350 NV region - instant restore, no reboot), "off".
            cJSON *pst = cJSON_GetObjectItem(driver, "persist");
            if (cJSON_IsString(pst))
            {
                if (strcasecmp(pst->valuestring, "flash") == 0)
                    BBCModelB_SetPersistMode(1u);
                else if (strcasecmp(pst->valuestring, "off") == 0)
                    BBCModelB_SetPersistMode(2u);
                else
                    BBCModelB_SetPersistMode(0u);
            }
            // CMOS/RTC on a Master: "host" (the machine's own HD146818 - the real Master's
            // default) or "virtual" (the System VIA tap in its place: persisted as above, clock
            // from the ESP32 - the dead-battery fix). A Model B in Master mode is always virtual.
            cJSON *cmo = cJSON_GetObjectItem(driver, "cmos");
            if (cJSON_IsString(cmo))
                BBCModelB_SetCmosMode(strcasecmp(cmo->valuestring, "virtual") == 0 ? 1u : 0u);
            // Interface cards ("if" array). Only the UEF cassette deck exists on the 6502 side
            // so far; entries are captured here and initialised by the persona's Init.
            cJSON *ifArr = cJSON_GetObjectItem(driver, "if");
            int ifN = cJSON_IsArray(ifArr) ? cJSON_GetArraySize(ifArr) : 0;
            uint8_t fdcChip = 0xFF, fdcBoard = 0xFF;       // BBC-FDC "chip"/"board" (resolved after "mastermode").
            bool    fdcOn = false;                         // a BBC-FDC entry was enabled (defaults then apply).
            for (int ifi = 0; ifi < ifN; ifi++)
            {
                cJSON *ife = cJSON_GetArrayItem(ifArr, ifi);
                if (!cJSON_IsObject(ife))
                    continue;
                cJSON *ifn = cJSON_GetObjectItem(ife, "name");
                cJSON *ien = cJSON_GetObjectItem(ife, "enable");
                bool   ion = (cJSON_IsNumber(ien) && ien->valueint == 1) || cJSON_IsTrue(ien);
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "CMT-UEF") == 0 && ion)
                {
                    cJSON *spd = cJSON_GetObjectItem(ife, "speed");
                    BBCCMT_SetConfig(1u, NULL,
                                     cJSON_IsNumber(spd) ? (uint32_t) spd->valuedouble : 1u);
                    // The param list is the tape carousel (up to 6 slots).
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    int    pn  = cJSON_IsArray(prm) ? cJSON_GetArraySize(prm) : 0;
                    for (int pi = 0, slot = 0; pi < pn && slot < 6; pi++)
                    {
                        cJSON *pe = cJSON_GetArrayItem(prm, pi);
                        cJSON *pf = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                        if (cJSON_IsString(pf) && pf->valuestring[0])
                            BBCCMT_SetConfigSlot((uint8_t) slot++, pf->valuestring);
                    }
                }
                // Virtual MMFS card: param[0].file is the MMB image (default mmb/BEEB.MMB) or a
                // DIRECTORY of .ssd/.dsd images (MMFS2); "format": "mmb" | "dir" overrides the
                // extension-based choice.
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-MMC") == 0 && ion)
                {
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    cJSON *pe  = cJSON_IsArray(prm) && cJSON_GetArraySize(prm) > 0 ? cJSON_GetArrayItem(prm, 0) : NULL;
                    cJSON *pf  = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                    cJSON *fm  = cJSON_GetObjectItem(ife, "format");
                    uint8_t fmt = 0;
                    if (cJSON_IsString(fm) && strcasecmp(fm->valuestring, "mmb") == 0) fmt = 1;
                    if (cJSON_IsString(fm) && strcasecmp(fm->valuestring, "dir") == 0) fmt = 2;
                    BBCMMC_SetConfig(1u, cJSON_IsString(pf) ? pf->valuestring : NULL, fmt);
                }
                // Virtual 8271 floppy interface: param[0..3].file = drive 0 side A, drive 0 side B,
                // drive 1 side A, drive 1 side B (SSD/DSD/MMB:n; side B optional); "speed": 1 asks
                // for mechanical seek/rotation timing (default unthrottled).
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-FDC") == 0 && ion)
                {
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    const char *f[4] = {NULL, NULL, NULL, NULL};
                    uint8_t     k[4] = {0, 0, 0, 0};
                    for (int di = 0; di < 4; di++)
                    {
                        cJSON *pe = cJSON_IsArray(prm) && cJSON_GetArraySize(prm) > di ? cJSON_GetArrayItem(prm, di) : NULL;
                        cJSON *pf = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                        cJSON *pn = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "enable") : NULL;
                        cJSON *pt = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "type") : NULL;
                        bool   on = pn == NULL || (cJSON_IsNumber(pn) && pn->valueint == 1) || cJSON_IsTrue(pn);
                        f[di] = (on && cJSON_IsString(pf)) ? pf->valuestring : NULL;
                        // "type": "ssd" | "dsd" (both sides in one file) | "mmb" | "auto" (by extension).
                        if (cJSON_IsString(pt))
                        {
                            if      (strcasecmp(pt->valuestring, "ssd") == 0) k[di] = BBCFDC_KIND_SSD;
                            else if (strcasecmp(pt->valuestring, "dsd") == 0) k[di] = BBCFDC_KIND_DSD;
                            else if (strcasecmp(pt->valuestring, "mmb") == 0) k[di] = BBCFDC_KIND_MMB;
                            else if (strcasecmp(pt->valuestring, "adf") == 0) k[di] = BBCFDC_KIND_ADF;
                            else if (strcasecmp(pt->valuestring, "adl") == 0) k[di] = BBCFDC_KIND_ADL;
                            else if (strcasecmp(pt->valuestring, "dds") == 0) k[di] = BBCFDC_KIND_DDS;
                            else if (strcasecmp(pt->valuestring, "ddd") == 0) k[di] = BBCFDC_KIND_DDD;
                        }
                    }
                    BBCFDC_SetConfig(1u, f[0], f[1], f[2], f[3]);
                    BBCFDC_SetConfigKinds(k);
                    fdcOn = true;
                    cJSON *spd = cJSON_GetObjectItem(ife, "speed");
                    BBCFDC_SetSpeed((cJSON_IsNumber(spd) && spd->valueint != 0) ? 1u : 0u);
                    // "chip": "8271" (default) | "1770"; "board": "acorn" (Model B 1770 upgrade, $FE80/$FE84)
                    // | "master" ($FE24/$FE28) - default follows "mastermode".
                    cJSON *chp = cJSON_GetObjectItem(ife, "chip");
                    cJSON *brd = cJSON_GetObjectItem(ife, "board");
                    fdcChip = (cJSON_IsString(chp) && strcmp(chp->valuestring, "1770") == 0) ? BBCFDC_CHIP_1770 : BBCFDC_CHIP_8271;
                    if (cJSON_IsString(brd))
                        fdcBoard = (strcasecmp(brd->valuestring, "master") == 0) ? BBCFDC_BOARD_MASTER :
                                   (strcasecmp(brd->valuestring, "watford") == 0) ? BBCFDC_BOARD_WATFORD : BBCFDC_BOARD_ACORN;
                }
                // Virtual Econet (68B54 ADLC at $FEA0, station links $FE18) over AUN/UDP via the ESP32:
                // "station" (0 = low byte of our IP), "net", "aunport" (32768), "clock" (1), "server"
                // = "ip[:port]" of the fileserver (station 254 unless "serverstation"), "hosts":
                // [{"station","net","ip","port"}] for stations off the AUN address convention.
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-NET") == 0 && ion)
                {
                    cJSON *js = cJSON_GetObjectItem(ife, "station"), *jn = cJSON_GetObjectItem(ife, "net");
                    cJSON *jp = cJSON_GetObjectItem(ife, "aunport"), *jc = cJSON_GetObjectItem(ife, "clock");
                    BBCNet_SetConfig(1u, cJSON_IsNumber(js) ? (uint8_t) js->valueint : 0u, cJSON_IsNumber(jn) ? (uint8_t) jn->valueint : 0u,
                                     cJSON_IsNumber(jp) ? (uint16_t) jp->valueint : 0u,
                                     (cJSON_IsNumber(jc) && jc->valueint == 0) ? 0u : 1u);
                    cJSON *sv = cJSON_GetObjectItem(ife, "server");
                    cJSON *ss = cJSON_GetObjectItem(ife, "serverstation"), *sn = cJSON_GetObjectItem(ife, "servernet");
                    if (cJSON_IsString(sv) && sv->valuestring[0])
                    {
                        uint32_t ip = 0; uint16_t port = 0;
                        if (M6502CPU_parseIpPort(sv->valuestring, &ip, &port))
                            BBCNet_SetServer(cJSON_IsNumber(ss) ? (uint8_t) ss->valueint : 254u, cJSON_IsNumber(sn) ? (uint8_t) sn->valueint : 0u, ip, port);
                    }
                    else if (cJSON_IsNumber(ss))
                        BBCNet_SetServer((uint8_t) ss->valueint, cJSON_IsNumber(sn) ? (uint8_t) sn->valueint : 0u, 0u, 0u);
                    cJSON *hs = cJSON_GetObjectItem(ife, "hosts");
                    int hn = cJSON_IsArray(hs) ? cJSON_GetArraySize(hs) : 0;
                    for (int hi = 0; hi < hn; hi++)
                    {
                        cJSON *he = cJSON_GetArrayItem(hs, hi);
                        if (!cJSON_IsObject(he)) continue;
                        cJSON *hst = cJSON_GetObjectItem(he, "station"), *hnt = cJSON_GetObjectItem(he, "net");
                        cJSON *hip = cJSON_GetObjectItem(he, "ip"), *hpt = cJSON_GetObjectItem(he, "port");
                        uint32_t ip = 0; uint16_t port = 0;
                        if (cJSON_IsNumber(hst) && cJSON_IsString(hip) && M6502CPU_parseIpPort(hip->valuestring, &ip, &port))
                            BBCNet_AddHost((uint8_t) hst->valueint, cJSON_IsNumber(hnt) ? (uint8_t) hnt->valueint : 0u, ip,
                                           cJSON_IsNumber(hpt) ? (uint16_t) hpt->valueint : port);
                    }
                }
                // Virtual Acorn SCSI host adapter ($FC40-$FC43, 1 MHz bus): param[0..3] = ADFS drives :0-:3,
                // each {"file": "hd/BBC/scsi0.dat", "enable", "readonly"} - raw 256-byte-sector images
                // (BeebEm scsiN.dat, the archives' NNMbHDD.adl) with an optional .dsc beside them;
                // "cache" = block cache size in KB (default 128, from what the PSRAM arena has left).
                // Virtual RS423 serial port: param[0].file = transport ("usb" = the pico's third USB serial
                // port, "tcp://:port" = listen for a terminal, "tcp://a.b.c.d:port" = connect out), "pace": 1
                // (default) delivers bytes at the selected baud, 0 as fast as the ACIA is read.
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-RS423") == 0 && ion)
                {
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    cJSON *pc  = cJSON_GetObjectItem(ife, "pace");
                    cJSON *pe  = cJSON_IsArray(prm) && cJSON_GetArraySize(prm) > 0 ? cJSON_GetArrayItem(prm, 0) : NULL;
                    cJSON *pf  = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                    BBCRS423_SetConfig(1u, cJSON_IsString(pf) ? pf->valuestring : NULL,
                                       (pc == NULL || (cJSON_IsNumber(pc) && pc->valueint != 0) || cJSON_IsTrue(pc)) ? 1u : 0u);
                }
                // Virtual parallel printer on the User VIA: param[0].file = spool folder on the SD card
                // (default prn/BBC), "idle" = seconds without a byte that end a job (3), "splitff": 1 =
                // a form feed ends the job too, "forward" = "raw://a.b.c.d:9100" streams each job to a
                // network printer's raw port as well.
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-PRN") == 0 && ion)
                {
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    cJSON *idl = cJSON_GetObjectItem(ife, "idle");
                    cJSON *sff = cJSON_GetObjectItem(ife, "splitff");
                    cJSON *fwd = cJSON_GetObjectItem(ife, "forward");
                    cJSON *pe  = cJSON_IsArray(prm) && cJSON_GetArraySize(prm) > 0 ? cJSON_GetArrayItem(prm, 0) : NULL;
                    cJSON *pf  = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                    BBCPrinter_SetConfig(1u, cJSON_IsString(pf) ? pf->valuestring : NULL,
                                         cJSON_IsNumber(idl) ? (uint16_t) idl->valueint : 3u,
                                         ((cJSON_IsNumber(sff) && sff->valueint == 1) || cJSON_IsTrue(sff)) ? 1u : 0u,
                                         cJSON_IsString(fwd) ? fwd->valuestring : NULL);
                }
                // JIM paged expansion RAM on the 1 MHz bus (Pi1MHz convention): "size" in KB (64-2048,
                // default 512), param[0].file = optional image loaded into it at boot (JIM_Init.bin),
                // "bytemode": 1 also decodes $FC00-$FC03 (off by default: that block is the "test
                // hardware" allocation other boards use).
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-JIMRAM") == 0 && ion)
                {
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    cJSON *sz  = cJSON_GetObjectItem(ife, "size");
                    cJSON *bm  = cJSON_GetObjectItem(ife, "bytemode");
                    cJSON *pe  = cJSON_IsArray(prm) && cJSON_GetArraySize(prm) > 0 ? cJSON_GetArrayItem(prm, 0) : NULL;
                    cJSON *pf  = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                    cJSON *pn  = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "enable") : NULL;
                    bool   pon = pn == NULL || (cJSON_IsNumber(pn) && pn->valueint == 1) || cJSON_IsTrue(pn);
                    BBCJim_SetConfig(1u, cJSON_IsNumber(sz) ? (uint32_t) sz->valueint : 512u,
                                     (pon && cJSON_IsString(pf)) ? pf->valuestring : NULL,
                                     ((cJSON_IsNumber(bm) && bm->valueint == 1) || cJSON_IsTrue(bm)) ? 1u : 0u);
                }
                // Virtual Acorn Teletext adapter at $FC10-$FC13: param[0..3].file = the source of each channel
                // (an SD capture file - .t42 raw packets or BeebEm 860-byte fields - or tcp://a.b.c.d:port, a
                // teletext packet server); an empty or disabled slot is a channel with no signal.
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-TTX") == 0 && ion)
                {
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    BBCTeletext_SetConfig(1u);
                    for (int ci = 0; ci < BBCTTX_CHANNELS; ci++)
                    {
                        cJSON *pe = cJSON_IsArray(prm) && cJSON_GetArraySize(prm) > ci ? cJSON_GetArrayItem(prm, ci) : NULL;
                        cJSON *pf = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                        cJSON *pn = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "enable") : NULL;
                        bool   on = pn == NULL || (cJSON_IsNumber(pn) && pn->valueint == 1) || cJSON_IsTrue(pn);
                        BBCTeletext_SetChannel((uint8_t) ci, (on && cJSON_IsString(pf)) ? pf->valuestring : NULL);
                    }
                }
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "BBC-SCSI") == 0 && ion)
                {
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    cJSON *cch = cJSON_GetObjectItem(ife, "cache");
                    BBCSCSI_SetConfig(1u, cJSON_IsNumber(cch) ? (uint32_t) cch->valueint : 0u);
                    // "chip": "scsi" (default) or "ide" - the 8-bit IDE / CompactFlash task file at $FC40-$FC47
                    // (J.G. Harston, RetroClinic) for ADFS 1.33/1.53 IDE; the same images either way.
                    cJSON *chp = cJSON_GetObjectItem(ife, "chip");
                    BBCSCSI_SetChip((cJSON_IsString(chp) && strcasecmp(chp->valuestring, "ide") == 0) ? 1u : 0u);
                    for (int di = 0; di < BBCSCSI_DRIVES; di++)
                    {
                        cJSON *pe = cJSON_IsArray(prm) && cJSON_GetArraySize(prm) > di ? cJSON_GetArrayItem(prm, di) : NULL;
                        cJSON *pf = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                        cJSON *pn = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "enable") : NULL;
                        cJSON *pr = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "readonly") : NULL;
                        bool   on = pn == NULL || (cJSON_IsNumber(pn) && pn->valueint == 1) || cJSON_IsTrue(pn);
                        bool   ro = (cJSON_IsNumber(pr) && pr->valueint == 1) || cJSON_IsTrue(pr);
                        BBCSCSI_SetDrive((uint8_t) di, (on && cJSON_IsString(pf)) ? pf->valuestring : NULL, ro ? 1u : 0u);
                    }
                }
            }
            // MegaROM preset: include the DFS/ADFS banks (default off - no Master FDC here).
            cJSON *pdr = cJSON_GetObjectItem(driver, "presetdiscroms");
            if ((cJSON_IsBool(pdr) && cJSON_IsTrue(pdr)) ||
                (cJSON_IsNumber(pdr) && pdr->valueint == 1))
                BBCModelB_SetPresetDiscRoms(1u);
            // Master mode: LYNNE/HAZEL/ANDY + ACCCON paging on a Model B host (see BBCModelB.c).
            cJSON *mm = cJSON_GetObjectItem(driver, "mastermode");
            {
                // A Master - the virtual Master on a Model B ("mastermode") or the real one (the
                // BBC-Master host persona) - has the 1770 at $FE24/$FE28 and no 8271: an FDC entry
                // without "chip"/"board" takes that there, the Model B's 8271 at $FE80 elsewhere.
                bool master = (cJSON_IsBool(mm) && cJSON_IsTrue(mm)) || BBCModelB_HostMaster();
                if (fdcOn && fdcChip == 0xFF && master)
                    fdcChip = BBCFDC_CHIP_1770;
                if (fdcChip != 0xFF)
                    BBCFDC_SetChip(fdcChip, fdcBoard != 0xFF ? fdcBoard : (master ? BBCFDC_BOARD_MASTER : BBCFDC_BOARD_ACORN));
            }
            if (cJSON_IsBool(mm) && cJSON_IsTrue(mm))
            {
                BBCModelB_SetMasterMode(1u);
                // MOS 3.x is CMOS code - on an NMOS core its (zp) column jams the CPU (the
                // 2026-09-26 HALT). Promote rather than fail: clocking bit kept as configured.
                if (!(cpu->_M6502.options & M6502_MODEL_CMOS))
                {
                    cpu->_M6502.options |= M6502_MODEL_CMOS;
                    cpu->_M6502.cmos = 1u;
                    debugf("BBC Master: cputype promoted to CMOS (65C02/65C12) - MOS 3.x requires it\n");
                }
            }
            cJSON *skts = bbcSockets;                    // "sockets", or "mastersockets" in Master mode.
            if (cJSON_IsArray(skts))
            {
                for (int sk = 0; sk < cJSON_GetArraySize(skts); sk++)
                {
                    cJSON *sj = cJSON_GetArrayItem(skts, sk);
                    if (!cJSON_IsObject(sj))
                        continue;
                    cJSON *en = cJSON_GetObjectItem(sj, "enable");
                    cJSON *no = cJSON_GetObjectItem(sj, "socket");
                    if (!cJSON_IsNumber(no) ||
                        !((cJSON_IsNumber(en) && en->valueint == 1) || cJSON_IsTrue(en)))
                        continue;
                    cJSON *ram  = cJSON_GetObjectItem(sj, "ram");
                    cJSON *file = cJSON_GetObjectItem(sj, "file");
                    cJSON *sof  = cJSON_GetObjectItem(sj, "fileoffset");
                    // Per-socket persistence override for RAM sockets ("persist": "flash"/"sd"/
                    // "off"); absent = inherit the driver-level default.
                    cJSON *sps  = cJSON_GetObjectItem(sj, "persist");
                    uint8_t sPersist = 0xFFu;
                    if (cJSON_IsString(sps))
                    {
                        if (strcasecmp(sps->valuestring, "flash") == 0)     sPersist = 1u;
                        else if (strcasecmp(sps->valuestring, "off") == 0)  sPersist = 2u;
                        else if (strcasecmp(sps->valuestring, "sd") == 0)   sPersist = 0u;
                    }
                    BBCModelB_SetSocket((uint8_t) no->valuedouble,
                                        (cJSON_IsBool(ram) && cJSON_IsTrue(ram)) ? 1u : 0u,
                                        cJSON_IsString(file) ? file->valuestring : NULL,
                                        cJSON_IsNumber(sof) ? (uint32_t) sof->valuedouble : 0u,
                                        sPersist);
                }
            }
        }
        #endif
        #ifdef INCLUDE_APPLE_DRIVERS
        // AppleI driver-specific: "terminal" = physical (default) / virtual / mirror, "usb" = the USB
        // serial port (2-4) the virtual terminal uses. Reset to the defaults first so a re-applied
        // config without the keys does not inherit the previous values.
        if (strcasecmp(driverName->valuestring, "AppleI") == 0)
        {
            AppleI_SetTerminal(APPLEI_TERM_PHYSICAL);
            AppleI_SetUsb(APPLEI_USB_DEFAULT);
            cJSON *tm = cJSON_GetObjectItem(driver, "terminal");
            if (cJSON_IsString(tm))
            {
                if (strcasecmp(tm->valuestring, "virtual") == 0)
                    AppleI_SetTerminal(APPLEI_TERM_VIRTUAL);
                else if (strcasecmp(tm->valuestring, "mirror") == 0)
                    AppleI_SetTerminal(APPLEI_TERM_MIRROR);
                else if (strcasecmp(tm->valuestring, "physical") != 0)
                    debugf("AppleI: unknown terminal '%s' (physical/virtual/mirror), using physical\n", tm->valuestring);
            }
            cJSON *us = cJSON_GetObjectItem(driver, "usb");
            if (cJSON_IsNumber(us))
                AppleI_SetUsb(us->valueint);

            // Interface cards ("if" array): CMT-ACI = the virtual cassette interface. "leader" = the
            // minimum leader in seconds; the param list is the tape carousel (up to 6 slots).
            AppleACI_SetConfig(0u, APPLEACI_LEADER_DEF);
            cJSON *ifArr = cJSON_GetObjectItem(driver, "if");
            int    ifN   = cJSON_IsArray(ifArr) ? cJSON_GetArraySize(ifArr) : 0;
            for (int ifi = 0; ifi < ifN; ifi++)
            {
                cJSON *ife = cJSON_GetArrayItem(ifArr, ifi);
                cJSON *ifn = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "name") : NULL;
                cJSON *ien = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "enable") : NULL;
                bool   ion = (cJSON_IsNumber(ien) && ien->valueint == 1) || cJSON_IsTrue(ien);
                if (cJSON_IsString(ifn) && strcasecmp(ifn->valuestring, "CMT-ACI") == 0 && ion)
                {
                    cJSON *ldr = cJSON_GetObjectItem(ife, "leader");
                    AppleACI_SetConfig(1u, cJSON_IsNumber(ldr) ? (float) ldr->valuedouble : APPLEACI_LEADER_DEF);
                    // The card's PROM: the first enabled "rom" entry (captured to flash with the config).
                    cJSON *rarr = cJSON_GetObjectItem(ife, "rom");
                    int    rn   = cJSON_IsArray(rarr) ? cJSON_GetArraySize(rarr) : 0;
                    for (int ri = 0; ri < rn; ri++)
                    {
                        cJSON *re  = cJSON_GetArrayItem(rarr, ri);
                        cJSON *ren = cJSON_IsObject(re) ? cJSON_GetObjectItem(re, "enable") : NULL;
                        cJSON *rf  = cJSON_IsObject(re) ? cJSON_GetObjectItem(re, "file") : NULL;
                        if (((cJSON_IsNumber(ren) && ren->valueint == 1) || cJSON_IsTrue(ren)) &&
                            cJSON_IsString(rf) && rf->valuestring[0])
                        {
                            AppleACI_SetProm(rf->valuestring);
                            break;
                        }
                    }
                    cJSON *prm = cJSON_GetObjectItem(ife, "param");
                    int    pn  = cJSON_IsArray(prm) ? cJSON_GetArraySize(prm) : 0;
                    for (int pi = 0, slot = 0; pi < pn && slot < APPLEACI_QUEUE_MAX; pi++)
                    {
                        cJSON *pe = cJSON_GetArrayItem(prm, pi);
                        cJSON *pf = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
                        if (cJSON_IsString(pf) && pf->valuestring[0])
                            AppleACI_SetConfigSlot((uint8_t) slot++, pf->valuestring);
                    }
                }
            }
        }
        #endif

        // Array of ROM parameters. One Binary ROM File can be split into many locations within the internal RAM.
        // A driver need not have any ROMs. The Open/experimenter persona on a physical-passthrough
        // board loads nothing at all, so a missing or empty "rom" array is normal rather than an
        // error — it used to skip the driver entirely, which meant such a persona silently never
        // loaded and the machine came up with no driver at all.
        cJSON *driverROM = cJSON_GetObjectItem(driver, "rom");
        size_t driverROMCount = 0;

        if (driverROM != NULL && !cJSON_IsArray(driverROM))
        {
            debugf("Error: 'driver ROM' %zu is present but not an array, skipping\r\n", driverconfig);
            continue;
        }
        if (cJSON_IsArray(driverROM))
        {
            driverROMCount = cJSON_GetArraySize(driverROM);
        }

        // Allocate memory for the rom configurations.
        if (driverROMCount > 0 && !cpu->_drivers.driver[validDrivers].romConfig)
            cpu->_drivers.driver[validDrivers].romConfig = (t_drvROMConfig *) calloc(driverROMCount, sizeof(t_drvROMConfig));
        if (driverROMCount > 0 && !cpu->_drivers.driver[validDrivers].romConfig)
        {
            debugf("Warning: Cannot allocate memory to store the driver ROM configurations, driver:%zu, aborting driver config\r\n", driverconfig);
            continue;
        }

        // Iterate over the list of ROMs for this driver, gather details and load.
        int validROMConfigs = 0;
        for (size_t i3 = 0; i3 < driverROMCount; i3++)
        {
            cJSON *ROMitem = cJSON_GetArrayItem(driverROM, i3);
            if (!cJSON_IsObject(ROMitem))
            {
                debugf("Error: 'driver ROM' item %zu, driver %zu is not valid, skipping\r\n", i3, driverconfig);
                continue;
            }

            // Skip ROMs which arent enabled.
            cJSON *enableROM = cJSON_GetObjectItem(ROMitem, "enable");
            if (cJSON_IsNumber(enableROM) && enableROM->valueint != 1)
            {
                debugf("Error: 'driver ROM' item %zu is not enabled, skipping\r\n", i3);
                continue;
            }

            // Get file name of ROM file.
            cJSON *driverROMFile = cJSON_GetObjectItem(ROMitem, "file");
            if (!cJSON_IsString(driverROMFile) || strlen(driverROMFile->valuestring) == 0)
            {
                debugf("Error: 'driver ROM File' item %zu, driver %zu is not valid (%s), skipping\r\n",
                       i3,
                       driverconfig,
                       driverROMFile == NULL ? "" : driverROMFile->valuestring);
                continue;
            }

            cJSON *driverROMLoadAddr = cJSON_GetObjectItem(ROMitem, "loadaddr");
            if (driverROMLoadAddr != NULL && !cJSON_IsArray(driverROMLoadAddr))
            {
                debugf("Error: 'driver ROM LoadAddr' item %zu, driver %zu is not an array, skipping\r\n", i3, driverconfig);
                continue;
            }

            // The ROM can be loaded into a single location or split across addresses/banks. With no
            // "loadaddr" (the web GUI's plain file+enable row) the DRIVER's default layout applies: the
            // shared 6502 loader places the image so it ends at $FFFF, where a 6502's vectors live.
            size_t driverROMLoadAddrCount = cJSON_IsArray(driverROMLoadAddr) ? cJSON_GetArraySize(driverROMLoadAddr) : 0;
            if (driverROMLoadAddrCount == 0)
            {
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romFile      = strdup(driverROMFile->valuestring);
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddrCount = 0;
                validROMConfigs++;
                continue;
            }

            // Allocate memory for the set of positions and load address records.
            if (!cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddr)
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddr =
                    (t_drvROMLoadAddr *) calloc(driverROMLoadAddrCount, sizeof(t_drvROMLoadAddr));
            if (!cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddr)
            {
                debugf("Warning: Cannot allocate memory for file load array, item %zu, driver %zu, skipping\r\n", i3, driverconfig);
                continue;
            }

            // Go through list of addresses where this ROM file should be loaded. It can be split into chunks, each
            // chunk at a different BANK:Addr. Build a structure of postion->bank:addr@size and then read the file
            // from the ESP32 SD Card, procesing in the callback which will correctly allocate data to address.
            int validLoadAddrConfigs = 0;
            for (size_t i4 = 0; i4 < driverROMLoadAddrCount; i4++)
            {
                cJSON *loadAddrItem = cJSON_GetArrayItem(driverROMLoadAddr, i4);
                if (!cJSON_IsObject(loadAddrItem))
                {
                    debugf("Error: 'driver ROM Load Addr' item %zu, driver %zu is not valid, skipping\r\n", i4, driverconfig);
                    continue;
                }

                // Extract fields
                cJSON *loadEnable = cJSON_GetObjectItem(loadAddrItem, "enable");
                cJSON *loadPosition = cJSON_GetObjectItem(loadAddrItem, "position");
                cJSON *loadAddr = cJSON_GetObjectItem(loadAddrItem, "addr");
                cJSON *loadBank = cJSON_GetObjectItem(loadAddrItem, "bank");
                cJSON *loadSize = cJSON_GetObjectItem(loadAddrItem, "size");

                // Skip load entries which arent enabled.
                if (cJSON_IsNumber(loadEnable) && loadEnable->valueint != 1)
                {
                    debugf("Warning: 'rom' item %zu of rom array %zu, driver %zu is not enabled, skipping\r\n", i4, i3, driverconfig);
                    continue;
                }

                if (!cJSON_IsNumber(loadPosition) || !cJSON_IsNumber(loadAddr) || !cJSON_IsNumber(loadBank) || !cJSON_IsNumber(loadSize))
                {
                    debugf("Error: 'rom' item %zu of rom array %zu, driver %zu invalid, skipping\r\n", i4, i3, driverconfig);
                    continue;
                }
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].position = loadPosition->valueint;
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].addr = loadAddr->valueint;
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].bank = loadBank->valueint;
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].size = loadSize->valueint;
                validLoadAddrConfigs++;
            }

            // Only setup an entry if there are valid load address configurations.
            if (validLoadAddrConfigs > 0)
            {
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romFile = strdup(driverROMFile->valuestring);
                cpu->_drivers.driver[validDrivers].romConfig[validROMConfigs].romAddrCount = validLoadAddrConfigs;
                validROMConfigs++;
            }
        }

        // Start saving data into our struct. The driver is registered whether or not it has ROMs;
        // romCount is what a persona reads to walk its own romConfig array, and was never set.
        cpu->_drivers.driver[validDrivers].name = strdup(driverName->valuestring);
        cpu->_drivers.driver[validDrivers].romCount = validROMConfigs;
        validDrivers++;
    }
    cpu->_drivers.drvCount = validDrivers;

    return (result);
}

// Configure the emulation module from an already-parsed rp2350 JSON tree. `configRoot` is the rp2350
// object; `cfgAppNo` selects the entry in the "6502" array. Kept as the shared parser body; the flash
// and (apply-time) SD paths both feed it. Does NOT own/free configRoot.
bool M6502CPU_configFromParsedRoot(t_M6502CPU *cpu, cJSON *configRoot, int cfgAppNo)
{
    // Locals.
    bool result = true;

    // Get the M6502 configuration for this flash partition.
    //
    // The layout mirrors the Z80's "z80" array exactly: "6502" is an array indexed by the active
    // app partition, so each partition holds a complete, independent machine definition — its own
    // CPU variant, memory map and drivers. Index 0 is the bootloader slot and is unused, as on the
    // Z80 side, so partitions are 1 and 2.
    //
    // An OBJECT rather than an array is still accepted: that was the shape before partitions were
    // introduced, and treating it as "the configuration for whichever partition is running" keeps
    // an older card working instead of failing to boot with a message about the wrong JSON type.
    cJSON *m6502Root = cJSON_GetObjectItem(configRoot, "6502");
    cJSON *m6502Obj = NULL;

    if (cJSON_IsArray(m6502Root))
    {
        int entries = (int) cJSON_GetArraySize(m6502Root);
        if (cfgAppNo < 0 || cfgAppNo >= entries)
        {
            debugf("Error: '6502' has %d entries, no configuration for partition %d\n", entries, cfgAppNo);
            return (false);
        }
        m6502Obj = cJSON_GetArrayItem(m6502Root, cfgAppNo);
        debugf("Using 6502 configuration for partition %d\n", cfgAppNo);
    }
    else if (cJSON_IsObject(m6502Root))
    {
        m6502Obj = m6502Root;
        debugf("Using legacy single '6502' object (no partitions) for partition %d\n", cfgAppNo);
    }

    if (!cJSON_IsObject(m6502Obj))
    {
        debugf("Error: no '6502' configuration object for partition %d\n", cfgAppNo);
        return false;
    }

    // Optional "cputype" key selects the CPU variant: "6502" (default) or "6512". The two differ
    // only in who drives PHI1/PHI2 — see M6502CPU_applyCpuModel, which main() calls once the
    // configuration has been read. Anything unrecognised falls back to 6502 with a warning
    // rather than leaving the clock domain unconfigured.
    cpu->_M6502.options = M6502_MODEL_MOS_6502;
    cJSON *cpuType = cJSON_GetObjectItem(m6502Obj, "cputype");
    if (cJSON_IsString(cpuType) && cpuType->valuestring != NULL)
    {
        if (strcmp(cpuType->valuestring, "6512") == 0)
        {
            cpu->_M6502.options = M6502_MODEL_MOS_6512;
        }
        else if (strcasecmp(cpuType->valuestring, "65C02") == 0)
        {
            cpu->_M6502.options = M6502_MODEL_MOS_6502 | M6502_MODEL_CMOS;
        }
        else if (strcasecmp(cpuType->valuestring, "65C12") == 0)
        {
            cpu->_M6502.options = M6502_MODEL_MOS_6512 | M6502_MODEL_CMOS;
        }
        else if (strcmp(cpuType->valuestring, "6510") == 0)
        {
            // MOS 6510 (PICO6510 board, C64): NMOS core, 6502 clocking, on-chip port at $0000/$0001.
            cpu->_M6502.options = M6502_MODEL_MOS_6510;
        }
        else if (strcmp(cpuType->valuestring, "6502") != 0)
        {
            debugf("Warning: unknown 'cputype' \"%s\", defaulting to 6502.\n", cpuType->valuestring);
        }
        cpu->_M6502.cmos = (cpu->_M6502.options & M6502_MODEL_CMOS) ? 1u : 0u;
    }

    // DBE override. A 6502 host has no DBE pin, so it defaults on; a 6512 defaults off so the host
    // owns the bus. A persona can force it either way with "dbeoverride" — needed for a 6512 whose
    // DBE is driven from PHI2 in the datasheet's "normal operation", where leaving DBE in charge
    // would tri-state the address bus every PHI1. The ESP32 reads the same key to drive the pin.
    // A 6510 defaults OFF too: on the PICO6510 board the ESP32's override pin is AEC_OVR, and AEC is how
    // the C64's VIC-II takes the address bus (every PHI1, and PHI2 during badlines/sprites) - forcing
    // the buffers on would fight it. There is no AEC GPIO, so the RP2350 relies on RDY (BA) instead.
    cpu->dbeOverride = (cpu->_M6502.options & (M6502_MODEL_MOS_6512 | M6502_MODEL_MOS_6510)) ? false : true;
    // "phi2wired": true = a 6512-type host whose PHI2 (socket pin 37) has been jumpered to pin 39, so
    // the pin-39 return (CLK2_IN) carries the real PHI2 and the repeater must not drive it. Only
    // meaningful with a 6512 cputype; the jumper must never be fitted in a 6502 machine (pin 39 is
    // our PHI2 output there).
    cJSON *wired = cJSON_GetObjectItem(m6502Obj, "phi2wired");
    s_phi2Wired = cJSON_IsBool(wired) && cJSON_IsTrue(wired);
    // "phi2rise": ns after the host's fall at which the firmware's PHI2 copy rises (the no-wire
    // alternative to phi2wired - see m6502_clock_6512_early). Default 50; 0 = level repeater.
    cJSON *rise = cJSON_GetObjectItem(m6502Obj, "phi2rise");
    if (cJSON_IsNumber(rise) && rise->valuedouble >= 0 && rise->valuedouble <= 240)
        s_phi2RiseNs = (uint32_t) rise->valuedouble;
    // "clklock": edge lockout of the 6512-mode clock follower, ns (0 = none, max 230: the host's shortest
    // half is ~242ns).
    cJSON *dbeDrv = cJSON_GetObjectItem(m6502Obj, "dbedrive");
    if (cJSON_IsBool(dbeDrv))
        s_dbeDriveCfg = cJSON_IsTrue(dbeDrv);
    cJSON *fly = cJSON_GetObjectItem(m6502Obj, "clkfly");
    if (cJSON_IsBool(fly))
        s_clkFly = cJSON_IsTrue(fly) ? 1u : 0u;
    cJSON *flyLow = cJSON_GetObjectItem(m6502Obj, "flylow");
    if (cJSON_IsNumber(flyLow) && flyLow->valuedouble >= 100 && flyLow->valuedouble <= 400)
        s_flyLowNs = (uint32_t) flyLow->valuedouble;
    cJSON *gclkFall = cJSON_GetObjectItem(m6502Obj, "gclkfall");
    if (cJSON_IsNumber(gclkFall) && gclkFall->valuedouble >= 0 && gclkFall->valuedouble <= 90)
        s_gclkFallNs = (uint32_t) gclkFall->valuedouble;
    cJSON *flyFall = cJSON_GetObjectItem(m6502Obj, "flyfall");
    if (cJSON_IsNumber(flyFall) && flyFall->valuedouble >= 0 && flyFall->valuedouble <= 90)
        s_flyFallNs = (uint32_t) flyFall->valuedouble;
    cJSON *flyWin = cJSON_GetObjectItem(m6502Obj, "flywin");
    if (cJSON_IsNumber(flyWin) && flyWin->valuedouble >= 12 && flyWin->valuedouble <= 200)
        s_flyWinNs = (uint32_t) flyWin->valuedouble;
    cJSON *lock = cJSON_GetObjectItem(m6502Obj, "clklock");
    if (cJSON_IsNumber(lock) && lock->valuedouble >= 0 && lock->valuedouble <= 230)
        s_clkLockNs = (uint32_t) lock->valuedouble;
    cJSON *dbeOvr = cJSON_GetObjectItem(m6502Obj, "dbeoverride");
    if (cJSON_IsBool(dbeOvr))
    {
        cpu->dbeOverride = cJSON_IsTrue(dbeOvr);
        if (cpu->dbeOverride && (cpu->_M6502.options & M6502_MODEL_MOS_6510))
            debugf("Warning: 'dbeoverride' true with a 6510 - on the PICO6510 board that forces AEC_OVR, so the address "
                   "buffers drive while the VIC-II owns the bus. Leave it false for a C64.\n");
    }
    debugf("DBE override: %s\n", cpu->dbeOverride ? "on (DBE ignored)" : "off (host owns the bus)");
    #ifndef BUILD_SIM
    // A 6512-type host wired as the datasheet recommends drives DBE from PHI2. The board gates EVERY
    // buffer on DBE, so with the override off the address bus drops every PHI1: reads still work
    // (the ROM settles inside PHI2 high) but writes land at the previous address and the Core-1
    // loop stalls in the bus-released hold each half cycle - the Master 128 bring-up, Oct 2026. The
    // RP2350 cannot drive the override pin (the ESP32 does, from the config), so say so plainly.
    // GPIO28 sits on PWM channel A, which cannot count edges, hence the sampled transition count.
    // Not on a 6510: GPIO28 is the port's P2 (CHAREN) there, not DBE.
    if (!(cpu->_M6502.options & M6502_MODEL_MOS_6510))
    {
        uint32_t edges = 0;
        bool     last  = gpio_get(M6502_PIN_DBE);
        for (uint32_t i = 0; i < 40000u; i++)                   // ~0.3ms at 340MHz: ~600 PHI2 periods.
        {
            bool now = gpio_get(M6502_PIN_DBE);
            edges += (now != last);
            last = now;
        }
        if (edges > 50u)
            debugf("DBE: toggling at the bus clock (a PHI2-driven DBE, the 6512 datasheet hookup)%s\n",
                   cpu->dbeOverride ? " - override on, as it must be for this host."
                                    : " - WARNING: with the override OFF the address buffers drop every PHI1 and WRITES LAND AT THE PREVIOUS"
                                      " ADDRESS. Set dbeoverride TRUE.");
        else
            debugf("DBE: static %s\n", last ? "high" : "LOW (the bus is released - the override must be on to run)");
    }
    #endif

    // Get the memory array
    cJSON *memorymap = cJSON_GetObjectItem(m6502Obj, "memory");
    if (!cJSON_IsArray(memorymap))
    {
        debugf("Error: 'memory' is not an array\n");
        return false;
    }

    // Get the virtual driver array
    cJSON *driversmap = cJSON_GetObjectItem(m6502Obj, "drivers");
    if (!cJSON_IsArray(driversmap))
    {
        debugf("Error: 'drivers' is not an array\n");
        return false;
    }

    // Get the number of memory configurations
    size_t memCount = cJSON_GetArraySize(memorymap);
    if (memCount == 0)
    {
        debugf("Warning: 'memory' array is empty\n");
    }

    // Get the number of virtual driver configurations
    size_t driversCount = cJSON_GetArraySize(driversmap);
    if (driversCount == 0)
    {
        debugf("Warning: 'drivers' array is empty\n");
    }

    // Configure memory setup.
    result |= M6502CPU_configMemoryFromJSON(cpu, memorymap, memCount);

    // Configure Drivers setup.
    result |= M6502CPU_configDriversFromJSON(cpu, driversmap, driversCount);

    // Virtual devices and the interlink netlist (shared framework, devices.c). Applied after the memory
    // map and the persona so a device's decode is authoritative over a blanket region.
    devicesConfigFromJSON(cpu, m6502Obj);

    // I/O parking, config-driven: if the persona's memory map declared any PHYSICALHW region, park
    // by membank type from now on (the compiled-in transitional range is only for config-less
    // operation). Default park target = $FFFC, the reset vector - mapped ROM on any bootable 6502
    // system - overridable per persona with "ioparkaddr" (must be a side-effect-free address).
    {
        bool anyHw = false;
        for (uint32_t idx = 0; idx < (MEMORY_PAGE_SIZE / MEMORY_BLOCK_SIZE); idx++)
        {
            if ((cpu->_SRAM.membankPtr[idx] >> 24) & MEMBANK_TYPE_PHYSICAL_HW)
            {
                anyHw = true;
                break;
            }
        }
        if (anyHw)
        {
            cpu->ioParkFromConfig = true;
            cpu->ioParkAddr       = 0xFFFC;
        }
        cJSON *parkAddr = cJSON_GetObjectItem(m6502Obj, "ioparkaddr");
        if (cJSON_IsNumber(parkAddr) && (uint32_t) parkAddr->valuedouble < 0x10000)
        {
            cpu->ioParkAddr = (uint16_t) parkAddr->valuedouble;
        }
        if (anyHw)
            debugf("I/O parking: config-driven (PHYSICALHW regions), park at $%04X\n", cpu->ioParkAddr);
    }

    // Bus-engine tuning now lives with the DRIVER (machine knowledge - see tuningMap and
    // M6502CPU_configDriversFromJSON): driver defaults first, then the driver object's JSON
    // keys as overrides. Only the derived core flag is computed here, AFTER driver parsing.
    {
        // Unknown map -> the core overlaps each next opcode fetch with the instruction tail
        // (real-6502 fetch overlap; see t_M6502.pipelineFetch). A declared map uses the
        // serve/stream engine instead and must NOT change that proven path.
        cpu->_M6502.pipelineFetch = (uint8_t) !m6502IoKnown();
        debugf("Fetch overlap (unknown-map serial mode): %s\n",
               cpu->_M6502.pipelineFetch ? "ON" : "off (map declared - serve/stream engine)");
    }

    return (result);
}

// The flash-store contract is shared with the simulator: flash.img is mapped at FLASH_RAM_BASE, the
// CFG apply writes it through updateFlashBytes (usb_sim.c), and cpu_init below re-reads it on the
// post-apply reboot - so a persona (BBC-B + its cassette deck) runs in the sim exactly as on the board.
// Only cpu_init itself differs (no PIO/systick bus timing in the sim).
// Configure the emulation from the config stored in FLASH (mirrors Z80CPU_configFromJSON). The minified
// config.json blob written by the apply path lives in the per-partition app-config flash region; parse
// it straight from XIP — NO ESP/SD access, so this runs on Core 1 during cpu_init. If the partition is
// unconfigured (fresh board / cleared config) this returns false and the caller runs the vanilla drop-in
// 6502 with the whole address space physical — which is exactly the BBC passthrough persona.
// Read a ROM image out of the per-partition FlashRAM store (captured there at config-apply
// time by parseJSONStore, which runs on Core 0 with the ESP link LIVE). This is the ONLY way a
// driver may source a file during Core 1 init: ESP_readFile there deadlocks by construction -
// Core 0 only brings the ESP link up AFTER Core 1 signals started, which is after InitDrivers
// (the sideways-socket no-boot, 2026-09-23). Mirrors the Z80's flash ROM reader. Returns bytes
// copied, or -1 when the filename is not in the store.
int M6502CPU_flashRomReadOfs(t_M6502CPU *cpu, const char *fileName, uint8_t *dest, int maxLen, uint32_t ofs)
{
    if (cpu->appConfig == NULL || fileName == NULL)
        return (-1);
    for (int idx = 0; idx < cpu->appConfig->s.romCount; idx++)
    {
        if (strcmp(fileName, cpu->appConfig->s.ROMS[idx].filename) == 0)
        {
            if (ofs >= cpu->appConfig->s.ROMS[idx].size)
                return (-1);
            int len = ((int) (cpu->appConfig->s.ROMS[idx].size - ofs) < maxLen)
                      ? (int) (cpu->appConfig->s.ROMS[idx].size - ofs) : maxLen;
            memcpy(dest, (uint8_t *) (FLASH_RAM_BASE + cpu->appConfig->s.ROMS[idx].addr + ofs), len);
            return (len);
        }
    }
    return (-1);
}
int M6502CPU_flashRomRead(t_M6502CPU *cpu, const char *fileName, uint8_t *dest, int maxLen)
{
    return (M6502CPU_flashRomReadOfs(cpu, fileName, dest, maxLen, 0));
}

bool M6502CPU_configFromJSON(t_M6502CPU *cpu, int cfgAppNo)
{
    t_FlashAppConfigHeader *appConfig =
        (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR + ((cfgAppNo - 1) * FLASH_APP_CONFIG_SIZE));

    cpu->appConfig = appConfig;    // drivers read their ROM images from the flash store via
                                   // M6502CPU_flashRomRead - never from the ESP at init.

    if (appConfig->s.configured != FLASH_APP_CONFIGURED_FLAG)
    {
        debugf("CFG: partition %d not configured in flash — using defaults (whole address space physical)\r\n", cfgAppNo);
        return (false);
    }

    cJSON *jsonRoot = cJSON_Parse(appConfig->s.configJSON);
    if (!jsonRoot)
    {
        debugf("CFG: flash configJSON did not parse — using defaults\r\n");
        return (false);
    }

    cJSON *rp2350 = cJSON_GetObjectItem(jsonRoot, "rp2350");
    bool   result = false;
    if (cJSON_IsObject(rp2350))
        result = M6502CPU_configFromParsedRoot(cpu, rp2350, cfgAppNo);
    else
        debugf("CFG: flash config has no 'rp2350' object — using defaults\r\n");

    cJSON_Delete(jsonRoot);
    return (result);
}

// Store a machine configuration to FLASH so the next boot reads it (mirrors Z80CPU_parseJSONStore, minus
// the ROM download/store machinery — the 6502 personas so far are physical passthrough with no virtual
// ROMs, so romCount stays 0). The minified config.json text is copied verbatim into the per-partition
// app-config flash region; M6502CPU_configFromJSON re-parses it from XIP on the next Core 1 init. Core
// cpufreq/psramfreq/voltage are stored SEPARATELY by the core header (parseJSONStore(core) in main), so
// the app-level copies here stay 0 = "defer to the global core header". Runs on Core 0 with Core 1 held.
bool M6502CPU_parseJSONStore(t_M6502CPU *cpu, cJSON *configRoot, uint8_t cfgApp, char *json)
{
    (void) cpu;
    t_FlashAppConfigHeader *appConfig = NULL;

    debugf("CFG: store entry, app %d, header %u bytes\r\n", cfgApp, (unsigned) sizeof(t_FlashAppConfigHeader));

    // Check the heap FIRST: calloc()/malloc() PANIC rather than returning NULL under the SDK default
    // PICO_MALLOC_PANIC=1, so an out-of-memory apply would present as a silent hang + watchdog reset with
    // the config never committed. Say it plainly instead (mirrors the Z80 store).
    {
        extern char  __HeapLimit;
        char        *heapBrk  = (char *) sbrk(0);
        size_t       freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;

        if (freeHeap < sizeof(t_FlashAppConfigHeader) + (8u * 1024u))
        {
            debugf("Error: %uKB heap free, the config header needs %uKB - config NOT stored.\r\n",
                   (unsigned) (freeHeap / 1024u), (unsigned) (sizeof(t_FlashAppConfigHeader) / 1024u));
            return (false);
        }
    }

    appConfig = (t_FlashAppConfigHeader *) malloc(sizeof(t_FlashAppConfigHeader));
    if (appConfig == NULL)
    {
        debugf("Failed to allocate %u bytes for the appConfig struct.\r\n", (unsigned) sizeof(t_FlashAppConfigHeader));
        return (false);
    }
    // Clear in chunks, kicking the watchdog — a plain memset of ~100KB can trip the 30s watchdog if the
    // other core is held and the write is slow (matches the Z80 store's defensive clearing).
    {
        const size_t chunk = 16u * 1024u;
        uint8_t     *p     = (uint8_t *) appConfig;
        for (size_t done = 0; done < sizeof(t_FlashAppConfigHeader); done += chunk)
        {
            size_t n = sizeof(t_FlashAppConfigHeader) - done;
            if (n > chunk)
                n = chunk;
            memset(p + done, 0, n);
            watchdog_update();
        }
    }

    // Store the minified JSON blob — this is what configFromJSON re-parses on the next boot.
    if (strlen(json) >= FLASH_APP_MAX_JSON_SIZE)
    {
        debugf("Error: JSON is > %d bytes, reduce size.\r\n", FLASH_APP_MAX_JSON_SIZE);
        free(appConfig);
        return (false);
    }
    strcpy(appConfig->s.configJSON, json);
    debugf("CFG: app %d JSON accepted, %u bytes minified\r\n", cfgApp, (unsigned) strlen(json));

    // Validate the same shape configFromParsedRoot expects: rp2350->"6502" is an array (or a legacy
    // single object) with an entry for this partition. Reject a config that would not boot rather than
    // committing it and bricking the partition.
    cJSON *m6502Root = cJSON_GetObjectItem(configRoot, "6502");
    if (cJSON_IsArray(m6502Root))
    {
        cJSON *m6502Obj = cJSON_GetArrayItem(m6502Root, cfgApp);
        if (!cJSON_IsObject(m6502Obj))
        {
            debugf("Error: '6502' array has no valid object at index %d\r\n", cfgApp);
            free(appConfig);
            return (false);
        }
    }
    else if (!cJSON_IsObject(m6502Root))
    {
        debugf("Error: '6502' is neither an array nor an object\r\n");
        free(appConfig);
        return (false);
    }

    // Per-partition core overrides (mirrors Z80CPU_parseJSONStore). The web GUI stores each
    // partition's clock/voltage in "6502"[n].core - the GLOBAL rp2350.core is only the fallback -
    // and early boot applies these app-header values over the global ones when non-zero. The first
    // version left them at 0 ("defer to global"), so a GUI frequency change never took effect.
    appConfig->s.configured = FLASH_APP_CONFIGURED_FLAG;
    appConfig->s.cpufreq    = 0;
    appConfig->s.psramfreq  = 0;
    appConfig->s.voltage    = 0;
    appConfig->s.romCount   = 0;
    {
        // Resolve the partition object again (array or legacy single-object form, as validated above).
        cJSON *pmRoot = cJSON_GetObjectItem(configRoot, "6502");
        cJSON *pmObj  = cJSON_IsArray(pmRoot) ? cJSON_GetArrayItem(pmRoot, cfgApp) : pmRoot;
        cJSON *core   = cJSON_IsObject(pmObj) ? cJSON_GetObjectItem(pmObj, "core") : NULL;
        if (cJSON_IsObject(core))
        {
            cJSON *voltage   = cJSON_GetObjectItem(core, "voltage");
            cJSON *cpufreq   = cJSON_GetObjectItem(core, "cpufreq");
            cJSON *psramfreq = cJSON_GetObjectItem(core, "psramfreq");

            if (cJSON_IsNumber(voltage))
            {
                size_t i;
                for (i = 0; i < m6502VoltageMapSize; i++)
                {
                    if (voltage->valuedouble == m6502VoltageMap[i].constant)
                    {
                        appConfig->s.voltage = m6502VoltageMap[i].value;
                        break;
                    }
                }
                if (i == m6502VoltageMapSize)
                    debugf("Warning: partition 'voltage' (%f) not an allowed value, skipping\r\n", voltage->valuedouble);
            }
            if (cJSON_IsNumber(cpufreq) && (uint32_t) cpufreq->valueint >= 50000000 && (uint32_t) cpufreq->valueint <= 600000000)
                appConfig->s.cpufreq = cpufreq->valueint;
            if (cJSON_IsNumber(psramfreq) && (uint32_t) psramfreq->valueint >= 50000000 && (uint32_t) psramfreq->valueint <= 200000000)
                appConfig->s.psramfreq = psramfreq->valueint;
        }
        debugf("CFG: partition %d core: cpufreq=%lu psramfreq=%lu voltage=%u (0 = use global)\r\n",
               cfgApp, (unsigned long) appConfig->s.cpufreq, (unsigned long) appConfig->s.psramfreq,
               (unsigned) appConfig->s.voltage);
    }

    // ROM CAPTURE (mirrors the Z80 store): every file a driver will need at init - driver "rom"
    // entries and BBC sideways-socket images - is read from the ESP NOW, on Core 0 with the link
    // live, and stored in this partition's FlashRAM region. Core 1's InitDrivers then reads them
    // from flash (M6502CPU_flashRomRead): an ESP read there deadlocks by construction (Core 0
    // waits on Core 1's start before it brings the ESP link up - the sideways no-boot).
    {
        uint32_t romNextPos = FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE)
                              + FLASH_APP_CONFIG_HEADER_SIZE;
        uint8_t *romBuffer  = NULL;
        cJSON *pmRoot2 = cJSON_GetObjectItem(configRoot, "6502");
        cJSON *pmObj2  = cJSON_IsArray(pmRoot2) ? cJSON_GetArrayItem(pmRoot2, cfgApp) : pmRoot2;
        cJSON *drvArr  = cJSON_IsObject(pmObj2) ? cJSON_GetObjectItem(pmObj2, "drivers") : NULL;
        int drvN = cJSON_IsArray(drvArr) ? cJSON_GetArraySize(drvArr) : 0;
        for (int d = 0; d < drvN; d++)
        {
            cJSON *drv = cJSON_GetArrayItem(drvArr, d);
            if (!cJSON_IsObject(drv))
                continue;
            cJSON *en = cJSON_GetObjectItem(drv, "enable");
            if (cJSON_IsNumber(en) && en->valueint != 1)
                continue;
            // Gather this driver's file references: "rom"[].file + "sockets"[].file (enabled,
            // non-RAM sockets only) + "ossocket", then each enabled interface's "rom"[].file (the
            // Apple I ACI card's PROM).
            cJSON *ifArr = cJSON_GetObjectItem(drv, "if");
            int    ifN   = cJSON_IsArray(ifArr) ? cJSON_GetArraySize(ifArr) : 0;
            // BBC-B in Master mode: the Master-mode socket set replaces the Model B one once it
            // holds something (the same rule as the driver parse above) - capture those images.
            const char *sockKey = "sockets", *osKey = "ossocket";
            {
                cJSON *mmk = cJSON_GetObjectItem(drv, "mastermode");
                cJSON *ms  = cJSON_GetObjectItem(drv, "mastersockets");
                cJSON *mo  = cJSON_GetObjectItem(drv, "masterossocket");
                cJSON *moe = cJSON_IsObject(mo) ? cJSON_GetObjectItem(mo, "enable") : NULL;
                bool   osOn = (cJSON_IsNumber(moe) && moe->valueint == 1) || cJSON_IsTrue(moe);
                if (cJSON_IsBool(mmk) && cJSON_IsTrue(mmk) && ((cJSON_IsArray(ms) && cJSON_GetArraySize(ms) > 0) || osOn))
                {
                    sockKey = "mastersockets";
                    osKey   = "masterossocket";
                }
            }
            for (int src = 0; src < 3 + ifN; src++)
            {
                cJSON *arr;
                if (src < 3)
                    arr = cJSON_GetObjectItem(drv, src == 0 ? "rom" : (src == 1 ? sockKey : osKey));
                else
                {
                    cJSON *ife = cJSON_GetArrayItem(ifArr, src - 3);
                    cJSON *ien = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "enable") : NULL;
                    if (!((cJSON_IsNumber(ien) && ien->valueint == 1) || cJSON_IsTrue(ien)))
                        continue;
                    arr = cJSON_GetObjectItem(ife, "rom");
                }
                // "ossocket" is a single object - treat it as a one-element array.
                int n = cJSON_IsArray(arr) ? cJSON_GetArraySize(arr)
                                           : ((src == 2 && cJSON_IsObject(arr)) ? 1 : 0);
                for (int i = 0; i < n; i++)
                {
                    cJSON *it = cJSON_IsArray(arr) ? cJSON_GetArrayItem(arr, i) : arr;
                    if (!cJSON_IsObject(it))
                        continue;
                    cJSON *ien = cJSON_GetObjectItem(it, "enable");
                    if (!((cJSON_IsNumber(ien) && ien->valueint == 1) || cJSON_IsTrue(ien)))
                        continue;
                    if (src == 1)
                    {
                        cJSON *ram = cJSON_GetObjectItem(it, "ram");
                        if (cJSON_IsBool(ram) && cJSON_IsTrue(ram))
                            continue;                        // RAM socket: no file.
                    }
                    cJSON *file = cJSON_GetObjectItem(it, "file");
                    if (!cJSON_IsString(file) || strlen(file->valuestring) == 0)
                        continue;
                    // Dedupe against already-captured images.
                    int found = -1;
                    for (int idx = 0; idx < appConfig->s.romCount; idx++)
                        if (strcmp(appConfig->s.ROMS[idx].filename, file->valuestring) == 0)
                            found = idx;
                    if (found >= 0)
                        continue;
                    if (appConfig->s.romCount >= (FLASH_MAX_ROM_IMAGES - 1))
                    {
                        debugf("Error: no free ROM slots for %s\r\n", file->valuestring);
                        continue;
                    }
                    if (romBuffer == NULL)
                    {
                        romBuffer = (uint8_t *) calloc(1, FLASH_MAX_ROM_IMAGE_SIZE);
                        if (romBuffer == NULL)
                        {
                            debugf("Error: no heap for the ROM staging buffer\r\n");
                            break;
                        }
                    }
                    memset(romBuffer, 0, FLASH_MAX_ROM_IMAGE_SIZE);
                    watchdog_update();
                    debugf("CFG: reading ROM file %s\r\n", file->valuestring);
                    // NB: ESP_readFile transfers the WHOLE file internally in chunks (the Z80
                    // store loads 360K floppy images through it) and returns the file's total
                    // size as the ESP reports it - a short figure here means the file ON THE
                    // SD CARD really is that size (the 2026-09-26 Master image case: the SD
                    // copy was not the 64K original).
                    int fileSize = ESP_readFile(file->valuestring, NULL, NULL, NULL, &romBuffer,
                                                FLASH_MAX_ROM_IMAGE_SIZE, false, 0);
                    watchdog_update();
                    if (fileSize <= 0)
                    {
                        debugf("Error: failed to read %s - it will be missing at boot\r\n", file->valuestring);
                        continue;
                    }
                    uint32_t flashSize = ((fileSize % FLASH_SECTOR_SIZE) == 0)
                                         ? (uint32_t) fileSize
                                         : (((uint32_t) fileSize / FLASH_SECTOR_SIZE) + 1) * FLASH_SECTOR_SIZE;
                    if ((romNextPos + flashSize) >
                        (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE))
                    {
                        debugf("Error: %s (%d bytes) exceeds the partition's FlashRAM store\r\n",
                               file->valuestring, fileSize);
                        continue;
                    }
                    updateFlashBytes(romNextPos, romBuffer, flashSize);
                    appConfig->s.ROMS[appConfig->s.romCount].size = (uint32_t) fileSize;
                    appConfig->s.ROMS[appConfig->s.romCount].addr = romNextPos;
                    strcpy(appConfig->s.ROMS[appConfig->s.romCount].filename, file->valuestring);
                    romNextPos += flashSize;
                    appConfig->s.romCount++;
                    debugf("CFG: ROM %s stored (%d bytes)\r\n", file->valuestring, fileSize);
                }
            }
        }
        if (romBuffer)
            free(romBuffer);
    }

    watchdog_update();
    updateFlashBytes(FLASH_APP_START_CONFIG_POS + (FLASH_APP_CONFIG_SIZE * (cfgApp - 1)),
                     (uint8_t *) appConfig, sizeof(t_FlashAppConfigHeader));
    debugf("CFG: app %d COMMITTED to flash - %u bytes of JSON, %d ROM(s)\r\n", cfgApp,
           (unsigned) strlen(appConfig->s.configJSON), appConfig->s.romCount);

    free(appConfig);
    return (true);
}

#ifndef BUILD_SIM
// Core 1 initialisation, run once before the emulation loop. Mirrors Z80CPU_cpu_init: read the machine
// config from FLASH (no ESP), select the 6502/6512 clock domain, init drivers, then reset the host.
// Runs on Core 1 so it must NOT touch FSPI/ESP — driver ROMs come from flash, config comes from flash.
void M6502CPU_cpu_init(t_M6502CPU *cpu)
{
    t_FlashPartitionHeader *flashPart = (t_FlashPartitionHeader *) (FLASH_START_PARTITION_TABLE_ADDR);

    M6502CPU_configFromJSON(cpu, flashPart->activeApp);  // false = unconfigured -> defaults (physical passthrough)
    // Pipelined bus issue: free-run this core's systick as a cycle counter and compute the fast-issue
    // window from the measured host clock: an address driven within (hostPeriod - 280ns) of the sample
    // fall still gets >=280ns of setup before the next fall; also stay inside the low itself.
    systick_hw->rvr = 0x00FFFFFF;
    systick_hw->cvr = 0;
    systick_hw->csr = 0x5;                               // enable, processor clock.
    if (cpu->hostClkHz > 100000)
    {
        uint32_t fsys     = clock_get_hz(clk_sys);
        uint32_t periodNs = (uint32_t) (1000000000ull / cpu->hostClkHz);
        g_pipePeriodCyc   = (uint32_t) (((uint64_t) fsys * periodNs) / 1000000000ull);
        // Safe low-issue portion: the low is ~53% of the period; leave ~100ns guard before the rise
        // so even a 7-line address transition settles >=~330ns before the sample fall.
        uint32_t safeNs   = (periodNs * 53u) / 100u;
        safeNs            = safeNs > 100u ? (safeNs - 100u) : 0u;
        g_pipeLowSafeCyc  = (uint32_t) (((uint64_t) fsys * safeNs) / 1000000000ull);
        g_pipePopOfsCyc   = (uint32_t) (((uint64_t) fsys * 45u) / 1000000000ull);   // pop-exit lag after the fall.
        debugf("Bus pipeline: period %luns, low-safe %luns - phase-classified 1-cycle ops\r\n",
               (unsigned long) periodNs, (unsigned long) safeNs);
    }
    M6502CPU_applyReadTiming();                          // scale the bus read-settle to the LIVE clock. The old
                                                         // call site was configCoreFromJSON — dead since the
                                                         // clock moved to early boot — so a stored 330MHz ran
                                                         // with the 150MHz-tuned 4-cycle settle (12ns instead of
                                                         // 27ns) and reads showed the stale-previous-byte
                                                         // duplication again (SBC $083F fetched as $3F3F).
    M6502CPU_applyCpuModel(cpu);                         // 6502 vs 6512 PHI1/PHI2 generation
    M6502CPU_InitDrivers(cpu);                           // driver ROMs sourced from flash (none for the BBC)
    M6502CPU_ForceHostResetActive(cpu, true);            // physical host reset before emulation starts
}
#else
// Sim Core 1 init: the board's sequence minus the PIO/systick bus timing. The config comes from the
// mapped flash image like the board (unconfigured = vanilla passthrough), so the CFG apply + reboot
// round trip puts a persona's drivers in the socket.
void M6502CPU_cpu_init(t_M6502CPU *cpu)
{
    t_FlashPartitionHeader *flashPart = (t_FlashPartitionHeader *) (FLASH_START_PARTITION_TABLE_ADDR);
    uint8_t app = flashPart->activeApp;
    if (app < 1 || app >= FLASH_APP_MAX_INSTANCES)
        app = 1;
    M6502CPU_configFromJSON(cpu, app);               // false = unconfigured -> defaults (physical passthrough)
    M6502CPU_applyCpuModel(cpu);
    M6502CPU_InitDrivers(cpu);
    M6502CPU_ForceHostResetActive(cpu, true);
}
uint32_t m6502DbgSmState(uint32_t which) { (void) which; return (0); }   // no PIO in the sim.
void M6502CPU_setLadderRungs(uint32_t n) { g_ladderRungs = (n < 1) ? 1 : (n > 4 ? 4 : n); }
void M6502CPU_setAddrSetup(uint32_t cyc) { g_addrSetupCyc = (cyc > 31) ? 31 : cyc; }
bool M6502CPU_setPhi2Rise(uint32_t ns) { s_phi2RiseNs = ns; return (true); }
uint32_t M6502CPU_getPhi2Rise(void) { return (s_phi2RiseNs); }
bool M6502CPU_setClockLock(uint32_t ns) { s_clkLockNs = ns; return (true); }
uint32_t M6502CPU_getClockLock(void) { return (s_clkLockNs); }
volatile uint8_t g_wrAddrFirst = 0;
void M6502CPU_setWriteOrder(bool addrFirst) { g_wrAddrFirst = addrFirst ? 1 : 0; }
volatile uint32_t g_rung1Delay = 12;
void M6502CPU_setRung1Delay(uint32_t d) { g_rung1Delay = (d > 31) ? 31 : d; }
volatile uint8_t g_latchBelt = 1;
void M6502CPU_setLatchBelt(bool on) { g_latchBelt = on ? 1 : 0; }
volatile uint8_t  g_latch6512 = 0;
volatile uint32_t g_latchAgeCyc = 8;
void M6502CPU_setLatchAge(uint32_t d) { g_latchAgeCyc = (d > 31) ? 31 : d; }
void M6502CPU_setLatch6512(bool on) { g_latch6512 = on ? 1 : 0; }
uint32_t M6502CPU_clockCapture(uint32_t *buf, uint32_t words, uint32_t src, uint32_t load) { (void) buf; (void) words; (void) src; (void) load; return (0); }
bool M6502CPU_setClockDrive(uint32_t mA, bool fast) { (void) mA; (void) fast; return (false); }
bool M6502CPU_setClockFly(bool on) { s_clkFly = on ? 1u : 0u; return (true); }
bool M6502CPU_getClockFly(void) { return (s_clkFly != 0); }
bool M6502CPU_setFlyFall(uint32_t ns) { s_flyFallNs = ns; return (true); }
uint32_t M6502CPU_getFlyFall(void) { return (s_flyFallNs); }
volatile uint32_t g_ioRdTimeouts = 0;
static bool s_dbeDrive = false;
bool M6502CPU_setDbeDrive(bool on) { s_dbeDrive = on; return (true); }
bool M6502CPU_getDbeDrive(void) { return (s_dbeDrive); }
void M6502CPU_getClockDrive(uint32_t *mA, bool *fast) { *mA = 4; *fast = false; }
bool M6502CPU_traceStalled(void) { return (false); }
int32_t M6502CPU_traceStallAt(void) { return (-1); }
bool M6502CPU_clockCopyPark(void) { return (false); }
void M6502CPU_clockCopyResume(void) { }
void M6502CPU_pin39Probe(uint32_t *onesDown, uint32_t *onesUp, uint32_t *onesNone) { (void) onesDown; (void) onesUp; (void) onesNone; }
uint32_t M6502CPU_busTrace(t_M6502CPU *cpu, uint16_t addr, int wrByte, uint pinB, uint32_t *bufA, uint32_t *bufB, uint32_t words, uint32_t *posW, uint32_t *posR, uint8_t *rd, uint pinA)
{ (void) cpu; (void) addr; (void) wrByte; (void) pinB; (void) pinA; (void) bufA; (void) bufB; (void) words; *posW = *posR = 0; *rd = 0; return (0); }
#endif

//-------------------------------------------------------------------------------------------------
// Functions, Tasks and Virtual Functions.
//-------------------------------------------------------------------------------------------------

// Method to copy a block of Physical memory (accessed via the M6502/Motherboard) into internal RAM.
// This method is used to mirror a ROM on the host motherboard into RAM and allow execution from RAM rather than
// the slower physical motherboard ROM execution.
void M6502CPU_taskMirrorPhysicalToInternalRAM(t_M6502CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size)
{
    // Locals.
    uint8_t data;

    // Loop through for size bytes copying from an address on the motherboard into internal RAM.
    for (uint32_t idx = 0; idx < size; idx++)
    {
        // Read a byte from the motherboard which hosts the M6502.
        data = M6502CPU_readPhysicalMem(cpu, extAddr + idx);
        // Write it into internal RAM.
        cpu->_PSRAM->RAM[intAddr + idx] = data;
    }
    return;
}

// Method to copy a block of internal RAM into Physical memory on the host motherboard.
// This method is used when loading a ROM or application binary image from a file into internal RAM
// with a final destination in RAM on the host motherboard.
void M6502CPU_taskMirrorInternalRAMToPhysical(t_M6502CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size)
{
    // Locals.
    uint8_t data;

    // Loop through for size bytes copying from internal RAM into an address on the motherboard.
    for (uint32_t idx = 0; idx < size; idx++)
    {
        // Read a byte from internal RAM.
        data = cpu->_PSRAM->RAM[intAddr + idx];
        // Write the byte into an address on the motherboard which hosts the M6502.
        M6502CPU_writePhysicalMem(cpu, extAddr + idx, data);
    }
    return;
}

//-------------------------------------------------------------------------------------------------

//-------------------------------------------------------------------------------------------------
// Initialisation.
//-------------------------------------------------------------------------------------------------

// Method used to initialise GPIO's used in the M6502 hardware and create/setup PIO's and state machines
// to run programs which will interact with the GPIO's to reproduce the M6502 hardware signals cycles.
// All PIO's are syncronised to the M6502 Clock.
// BUILD_SIM: pico6502sim has no PIO block - the equivalent bus transactions are issued against
// the simulated host in sim/src/bus6502_sim.c, which supplies the replacements below. This is a
// preprocessor-only split: with BUILD_SIM undefined the compiler sees byte-identical text, so the
// RP2350 firmware image is unaffected.
#ifndef BUILD_SIM
// Load a read-latch program onto pio_0's latch SM (m6502_latch for a 6502 host, m6502_latch_6512 for
// a 6512 one - see M6502.pio). Both are 6 slots with the same SM configuration. Returns pio_sm_init's
// result; the caller enables the SM.
// Rewrite every `wait <pol> gpio <from> [d]` of a loaded program to wait on <to> instead (PIO 0 window:
// absolute GPIO = index). Used to move the address SM and read latch from the PHI2 copy onto the 6512
// RDY-gated clock. Polarity and delay are kept.
static void m6502RetargetWaits(PIO pio, uint offset, const pio_program_t *prog, uint from, uint to)
{
    for (uint32_t i = 0; i < prog->length; i++)
    {
        uint16_t ins = prog->instructions[i];
        if ((ins & 0xE060u) == 0x2000u && (ins & 0x001Fu) == from)      // wait, src gpio, this index
            pio->instr_mem[offset + i] = (uint16_t) ((ins & 0xFFE0u) | (to & 0x1Fu));
    }
}
static const pio_program_t *s_latchProg = NULL;
static int m6502LatchLoad(const pio_program_t *prog)
{
    offsetLatch = pio_add_program(pio_0, prog);
    s_latchProg = prog;
    pio_sm_config cLatch = pio_get_default_sm_config();
    sm_config_set_wrap(&cLatch, offsetLatch, offsetLatch + prog->length - 1);
    sm_config_set_in_pins(&cLatch, M6502_DATA_PIN_0);       // mov x/isr, pins -> D0-D7 in bits 0-7.
    sm_config_set_jmp_pin(&cLatch, s_syncPin);              // loop-while-high pin (the copy, or the 6512 gated clock).
    sm_config_set_fifo_join(&cLatch, PIO_FIFO_JOIN_RX);     // latch only PUSHes - donate its unused
                                                            // TX to make RX 8 DEEP, so speculative
                                                            // bursts can run up to ~7 bytes ahead
                                                            // of C without a full-RX strobe-merge.
    sm_config_set_clkdiv(&cLatch, 1.0f);
    pio_sm_clear_fifos(pio_0, smLatch);
    pio_sm_restart(pio_0, smLatch);
    int rc = pio_sm_init(pio_0, smLatch, offsetLatch, &cLatch);
    if (s_syncPin != M6502_PIN_CLK2_IN)
        m6502RetargetWaits(pio_0, offsetLatch, prog, M6502_PIN_CLK2_IN, s_syncPin);
    return (rc);
}

// Diagnostic PIO samplers (dbgsh `clkcap`, `bustrace`). A spare SM runs a one-instruction `in pins`
// loop with autopush and a DMA channel drains its RX FIFO into SRAM, so the capture cannot stall:
// the first clkcap drained the FIFO from Core 0 and its stalls (RXSTALL, samples lost while the SM
// waited for room) looked exactly like clock glitches (Master 128, Oct 12 2026). FDEBUG's RXSTALL
// bit is checked after every capture and reported through M6502CPU_traceStalled().
typedef struct
{
    PIO                  pio;
    uint                 sm;
    uint                 ofs;
    int                  ch;
    const pio_program_t *prog;
    uint32_t             words;
} t_PioTrace;
static bool    s_traceStalled = false;
static int32_t s_traceStallAt = -1;              // DMA word index at which RXSTALL was first seen (-1 = never).
bool M6502CPU_traceStalled(void) { return (s_traceStalled); }
int32_t M6502CPU_traceStallAt(void) { return (s_traceStallAt); }

static bool m6502TraceArm(t_PioTrace *t, PIO pio, uint sm, const pio_program_t *prog, uint inPin, uint bits, float clkdiv, uint32_t *buf, uint32_t words, bool enable)
{
    if (!pio_can_add_program(pio, prog))
        return (false);
    t->pio = pio; t->sm = sm; t->prog = prog; t->words = words;
    t->ofs = pio_add_program(pio, prog);
    t->ch  = dma_claim_unused_channel(false);
    if (t->ch < 0)
    {
        pio_remove_program(pio, prog, t->ofs);
        return (false);
    }
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, t->ofs, t->ofs);
    sm_config_set_in_pins(&c, inPin);
    sm_config_set_in_shift(&c, true, true, bits);        // shift right, autopush every `bits` bits.
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv(&c, clkdiv);
    pio_sm_set_enabled(pio, sm, false);
    pio_sm_clear_fifos(pio, sm);
    pio_sm_restart(pio, sm);
    pio_sm_init(pio, sm, t->ofs, &c);
    pio->fdebug = (1u << sm);                             // clear this SM's RXSTALL flag.
    dma_channel_config dc = dma_channel_get_default_config((uint) t->ch);
    channel_config_set_transfer_data_size(&dc, DMA_SIZE_32);
    channel_config_set_read_increment(&dc, false);
    channel_config_set_write_increment(&dc, true);
    channel_config_set_dreq(&dc, pio_get_dreq(pio, sm, false));
    dma_channel_configure((uint) t->ch, &dc, buf, &pio->rxf[sm], words, true);
    if (enable)
        pio_sm_set_enabled(pio, sm, true);
    return (true);
}
// Samples captured so far (the DMA's progress): a time marker for events Core 0 causes mid-capture.
static inline uint32_t m6502TracePos(const t_PioTrace *t)
{
    return (t->words - dma_channel_hw_addr((uint) t->ch)->transfer_count);
}
static void m6502TraceFinish(t_PioTrace *t)
{
    // The SM keeps sampling after the DMA's last word, so the FIFO fills and RXSTALL sets within a few
    // hundred ns regardless - read the flag while the last 16 words are still in flight instead (a
    // stall there would mean the DMA lagged by 8 words, which is what we are checking for anyway).
    int32_t at = -1;
    while (dma_channel_hw_addr((uint) t->ch)->transfer_count > 16u)
    {
        if (at < 0 && (t->pio->fdebug & (1u << t->sm)))
            at = (int32_t) (t->words - dma_channel_hw_addr((uint) t->ch)->transfer_count);
        busy_wait_us(2);                                  // polling the PIO/DMA registers flat out starves the DMA's FIFO reads.
    }
    if (at < 0 && (t->pio->fdebug & (1u << t->sm)))
        at = (int32_t) (t->words - 16);
    s_traceStalled = (at >= 0);
    s_traceStallAt = at;
    dma_channel_wait_for_finish_blocking((uint) t->ch);
    pio_sm_set_enabled(t->pio, t->sm, false);
    pio_remove_program(t->pio, t->prog, t->ofs);
    dma_channel_unclaim((uint) t->ch);
}

// Clock capture (dbgsh `clkcap`): CLK0 (the host's PHI2 on a 6512 host) or the CLK2_IN copy, 1 bit per
// sample at sysclk/2 into `buf` (32 samples per word, LSB first). PIO 2's SM 2 is free (clock = SM0,
// data = SM1). Returns the sample period in picoseconds, or 0 if it could not be armed.
// `load`: 0 = Core 0 idles; 1 = Core 0 streams reads from PSRAM (QSPI CS1 at 133MHz) for the whole
// capture; 2 = from flash through the uncached XIP alias (QSPI CS0). A noise-source test: if the pin-37
// chatter tracks the pico's own QSPI traffic, that is where it comes from.
volatile uint32_t g_clkcapSink = 0;
uint32_t M6502CPU_clockCapture(uint32_t *buf, uint32_t words, uint32_t src, uint32_t load)
{
    t_PioTrace t;
    uint pin = (src == 1u) ? M6502_PIN_CLK2_IN : (src == 2u) ? M6502_PIN_CLK1_IN : M6502_PIN_CLK0;   // copy / pin-3 sense / pin 37
    if (!m6502TraceArm(&t, pio_2, PIO_SM_2, &m6502_clkcap_program, pin, 32, 2.0f, buf, words, true))
        return (0);
    if (load)
    {
        const volatile uint32_t *base = (const volatile uint32_t *) ((load == 1u) ? 0x11000000u : 0x14000000u);   // PSRAM | XIP no-cache alias
        uint32_t span = (load == 1u) ? (1u << 20) : (1u << 18);     // 4MB of PSRAM, 1MB of flash, as words
        uint32_t i = 0, acc = 0;
        while (dma_channel_hw_addr((uint) t.ch)->transfer_count > 16u)
        {
            acc += base[i];
            i = (i + 8u) & (span - 1u);                             // stride 32 bytes: a new QSPI burst every read
        }
        g_clkcapSink = acc;
    }
    m6502TraceFinish(&t);
    return ((uint32_t) (2000000000000ull / clock_get_hz(clk_sys)));
}

// Park / resume the 6512-mode clock copy (dbgsh `clkcap quiet`, `pin39probe`): disable the follower SM
// and make the CLK2_IN pad a plain input (hi-Z, no pull) so nothing of ours drives the pin-39 node.
// Only with the emulation held (Core 1 parked): every bus SM waits on this line and would stall.
// Returns false if there is no 6512 clock copy to park. Resume restores the PIO function, output
// direction and the SM from where it stopped (its loops re-synchronise to the host within a cycle).
bool M6502CPU_clockCopyPark(void)
{
    if (s_clockProg == NULL || s_phi2Wired)
        return (false);
    pio_sm_set_enabled(pio_2, smClock, false);
    gpio_set_function(M6502_PIN_CLK2_IN, GPIO_FUNC_SIO);
    gpio_set_dir(M6502_PIN_CLK2_IN, GPIO_IN);
    gpio_disable_pulls(M6502_PIN_CLK2_IN);
    gpio_set_input_enabled(M6502_PIN_CLK2_IN, true);
    return (true);
}
void M6502CPU_clockCopyResume(void)
{
    if (s_clockProg == NULL || s_phi2Wired)
        return;
    gpio_disable_pulls(M6502_PIN_CLK2_IN);
    pio_gpio_init(pio_2, M6502_PIN_CLK2_IN);
    gpio_set_function(M6502_PIN_CLK2_IN, PIO_FUNCSEL_NUM(pio_2, GPIO_FUNC_PIO2));
    gpio_set_input_enabled(M6502_PIN_CLK2_IN, true);
    pio_sm_set_consecutive_pindirs(pio_2, smClock, M6502_PIN_CLK2_IN, 1, true);
    pio_sm_set_enabled(pio_2, smClock, true);
}
// Copy pad drive (dbgsh `clkdrive <2|4|8|12> [slow|fast]`): the GPIO29 pad that drives the pin-39
// node in 6512 mode. Pad reset default is 4mA / slow. A lower drive and slow slew take energy out of the
// copy's edge pair (the 12-18ns low) if that is what couples into pin 37. 6512 mode only.
static uint32_t s_clkDriveMa = 4; static bool s_clkDriveFast = false;
bool M6502CPU_setClockDrive(uint32_t mA, bool fast)
{
    if (s_clockProg == NULL || s_phi2Wired)
        return (false);
    enum gpio_drive_strength d = (mA >= 12u) ? GPIO_DRIVE_STRENGTH_12MA : (mA >= 8u) ? GPIO_DRIVE_STRENGTH_8MA : (mA >= 4u) ? GPIO_DRIVE_STRENGTH_4MA : GPIO_DRIVE_STRENGTH_2MA;
    gpio_set_drive_strength(M6502_PIN_CLK2_IN, d);
    gpio_set_slew_rate(M6502_PIN_CLK2_IN, fast ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
    s_clkDriveMa = (mA >= 12u) ? 12u : (mA >= 8u) ? 8u : (mA >= 4u) ? 4u : 2u;
    s_clkDriveFast = fast;
    return (true);
}
void M6502CPU_getClockDrive(uint32_t *mA, bool *fast) { *mA = s_clkDriveMa; *fast = s_clkDriveFast; }

// Pin-39 node probe (dbgsh `pin39probe`): with the copy parked, read the pad with the pico's weak
// pull-down, pull-up and no pull (a few us settle each; 64 reads, counts of 1s returned). A truly
// unconnected socket pin follows the pull both ways; a node with the host's own pull-up or a TTL
// input reads 1 under our pull-down too; a grounded node reads 0 under our pull-up.
void M6502CPU_pin39Probe(uint32_t *onesDown, uint32_t *onesUp, uint32_t *onesNone)
{
    uint32_t c;
    gpio_pull_down(M6502_PIN_CLK2_IN); busy_wait_us(20);
    for (c = 0; c < 64; c++) *onesDown += gpio_get(M6502_PIN_CLK2_IN) ? 1u : 0u;
    gpio_pull_up(M6502_PIN_CLK2_IN);   busy_wait_us(20);
    for (c = 0; c < 64; c++) *onesUp   += gpio_get(M6502_PIN_CLK2_IN) ? 1u : 0u;
    gpio_disable_pulls(M6502_PIN_CLK2_IN); busy_wait_us(20);
    for (c = 0; c < 64; c++) *onesNone += gpio_get(M6502_PIN_CLK2_IN) ? 1u : 0u;
}

// Bus trace (dbgsh `bustrace`): two 1-bit samplers in lock-step at sysclk/2 (~6ns) - channel A is
// always the host clock on CLK0 (pin 37), channel B the caller's pin (the PHI2 copy, R/W, DBE, a data
// bit) - around a physical write (wrByte >= 0) and read of `addr` issued from Core 0 with the emulation
// held. 1-bit at this rate is the only form the DMA has been shown to drain without loss (a 32-bit
// word per 12ns was decimated ~3:1 and produced nonsense strips, Oct 12 2026). PIO 2's SM 2 and SM 3
// are free; both are released by pio_enable_sm_mask_in_sync so their samples align to one sysclk.
// *posW / *posR receive the sample index (32-sample resolution) at which each access was issued, *rd
// the byte read. Returns ps per sample, or 0 if the samplers could not be armed.
uint32_t M6502CPU_busTrace(t_M6502CPU *cpu, uint16_t addr, int wrByte, uint pinB, uint32_t *bufA, uint32_t *bufB, uint32_t words,
                           uint32_t *posW, uint32_t *posR, uint8_t *rd, uint pinA)
{
    if (pinA == 0u) pinA = M6502_PIN_CLK0;
    t_PioTrace a, b;
    // Pre-warm: run the same access once before arming so the Core-0 code path is in the XIP cache. The
    // pico's own QSPI traffic (flash fetches, PSRAM) is what chatters pin 37 (clkcap psram/flash, Oct 12
    // 2026), and a cold first pass through this path put that chatter right on the cycle being traced.
    if (wrByte >= 0)
        M6502CPU_writePhysicalMem(cpu, addr, (uint8_t) wrByte);
    (void) M6502CPU_readPhysicalMem(cpu, addr);
    if (!m6502TraceArm(&a, pio_2, PIO_SM_2, &m6502_clkcap_program, pinA, 32, 2.0f, bufA, words, false))
        return (0);
    if (!m6502TraceArm(&b, pio_2, PIO_SM_3, &m6502_clkcap_program, pinB, 32, 2.0f, bufB, words, false))
    {
        pio_remove_program(pio_2, a.prog, a.ofs);
        dma_channel_abort((uint) a.ch);
        dma_channel_unclaim((uint) a.ch);
        return (0);
    }
    pio_enable_sm_mask_in_sync(pio_2, (1u << PIO_SM_2) | (1u << PIO_SM_3));
    *posW = m6502TracePos(&a) * 32u;
    if (wrByte >= 0)
        M6502CPU_writePhysicalMem(cpu, addr, (uint8_t) wrByte);
    *posR = m6502TracePos(&a) * 32u;
    *rd   = M6502CPU_readPhysicalMem(cpu, addr);
    m6502TraceFinish(&a);
    bool stalledA = s_traceStalled; int32_t atA = s_traceStallAt;
    m6502TraceFinish(&b);
    if (stalledA) { s_traceStalled = true; if (s_traceStallAt < 0 || (atA >= 0 && atA < s_traceStallAt)) s_traceStallAt = atA; }
    return ((uint32_t) (2000000000000ull / clock_get_hz(clk_sys)));
}

// 6512 host: swap the read latch for the pre-fall variant. Called from M6502CPU_applyCpuModel with the
// emulation stopped (Core 1 not yet launched).
volatile uint8_t  g_latch6512  = 0;
volatile uint32_t g_latchAgeCyc = 8;     // m6502_latch_6512 slot 3 delay (dbgsh `latchage`).
void M6502CPU_setLatchAge(uint32_t d)
{
    if (d > 31) d = 31;
    if (g_latch6512)
        pio_0->instr_mem[offsetLatch + 3u] = (uint16_t) ((m6502_latch_6512_program_instructions[3] & ~0x1F00u) | (d << 8));
    g_latchAgeCyc = d;
}
// Select the read latch program: on = m6502_latch_6512 (pre-fall sample, one pass back), off = the
// standard m6502_latch (the one the BBC B runs; on the Master it booted the MOS to the "*" prompt with
// the belt on, Oct 12 2026, while the pre-fall latch regressed it - so the 6512 default is OFF and the
// pre-fall latch is a live experiment: dbgsh `latch6512`). Call with the emulation held or not started.
void M6502CPU_setLatch6512(bool on)
{
    extern volatile uint8_t g_latchBelt;
    pio_sm_set_enabled(pio_0, smLatch, false);
    pio_remove_program(pio_0, s_latchProg, offsetLatch);
    if (m6502LatchLoad(on ? &m6502_latch_6512_program : &m6502_latch_program) != 0)
        debugf("CPU model: FAILED to load the %s read latch\r\n", on ? "6512" : "standard");
    g_latch6512 = on ? 1 : 0;
    if (on)
        M6502CPU_setLatchAge(g_latchAgeCyc);
    else
        M6502CPU_setLatchBelt(g_latchBelt);
    pio_sm_set_enabled(pio_0, smLatch, true);
    if (on)
        debugf("CPU model: 6512 read latch - pre-fall sample, one pass back (latchage %lu cyc).\r\n", (unsigned long) g_latchAgeCyc);
    else
        debugf("CPU model: standard read latch (belt %s).\r\n", g_latchBelt ? "on" : "off");
}

int M6502CPU_init_pio(void)
{
    int initResult = 0;
    debugf("PIO:1\r\n");
    // Set GPIO base. Each PIO can view a max of 32 pins. As the tzpuPico uses the RP2350B which has 48 GPIO's, the range
    // of the pins per PIO has to be specified. The design orders the address pins 0-15 to GPIO 0-15, and data pins GPIO 16-23,
    // which sees PIO 0 controlling address and data functions. The remaining 2 PIO's are set in range 16-47 in order to use
    // the control pins.
    pio_set_gpio_base(pio_0, 0);   // GPIO 0-31
    pio_set_gpio_base(pio_1, 16);  // GPIO16-47
    pio_set_gpio_base(pio_2, 16);  // GPIO16-47

    debugf("PIO:2\r\n");
    // Setup address pins. Normally these pins are outputs.
    for (uint i = M6502_ADDR_PIN_0; i <= M6502_ADDR_PIN_15; i++)
    {
        gpio_init(i);
        gpio_set_dir(i, GPIO_OUT);
        gpio_set_function(i, GPIO_FUNC_PIO0);
    }

    debugf("PIO:3\r\n");
    // Setup data pins. Normally these pins are input but switched to output under PIO control as needed.
    for (uint i = M6502_DATA_PIN_0; i <= M6502_DATA_PIN_7; i++)
    {
        gpio_init(i);
        gpio_set_dir(i, GPIO_IN);
        //gpio_pull_up(i);
        gpio_set_function(i, GPIO_FUNC_PIO2);   // R1: the data SM lives on pio_2 (frees pio_0
                                                //     program space for the Phase-7 addr rework).
        // Data-pin drive: keep the low-EMI default of 2mA + SLOW slew. A brief experiment with 12mA/fast
        // slew did NOT improve writes (the real fix was the 2-clock PHI2-synced write), and fast/high-drive
        // edges add crosstalk that can destabilise the shared clock net (PHI0 was seen breaking up into
        // runt pulses when the pico drives the bus). Tightening timing via a higher CPU clock (330MHz =
        // finer PIO grid) is the clean way to sharpen edges. A future applyGpioConfig (mirroring the Z80's
        // addrDrive/dataDrive/slew/schmitt/pull) will let a persona OVERRIDE this from config if needed.
        gpio_set_drive_strength(i, GPIO_DRIVE_STRENGTH_2MA);
        gpio_set_slew_rate(i, GPIO_SLEW_RATE_SLOW);
    }

    debugf("PIO:4\r\n");
    // RNW output.
    gpio_init(M6502_PIN_RNW);
    gpio_set_dir(M6502_PIN_RNW, GPIO_OUT);
    pio_gpio_init(pio_0, M6502_PIN_RNW);    // R2v2: R/W is the addr SM's SET group (pio_0).
    gpio_set_function(M6502_PIN_RNW, PIO_FUNCSEL_NUM(pio_0, GPIO_FUNC_PIO0));

    debugf("PIO:5\r\n");
    // SYNC output. NOT handed to PIO 0 here: this runs at power-on, before the persona says which
    // board we are on, and on a PICO6510 GPIO25 is the 6510 port's P0 (LORAM). Until
    // M6502CPU_applyCpuModel gives it to the address SM (6502/6512) or the port (6510) it is an
    // input held low by its pull-down - the level the address SM would drive (SYNC low), and the
    // pad's own power-on state. The SM's SET group still includes it; with the pin on SIO the SM's
    // drive goes nowhere.
    gpio_init(M6502_PIN_SYNC);
    gpio_set_dir(M6502_PIN_SYNC, GPIO_IN);
    gpio_pull_down(M6502_PIN_SYNC);

    debugf("PIO:6\r\n");
    // M6502 CLK input.
    gpio_init(M6502_PIN_CLK0);
    gpio_set_dir(M6502_PIN_CLK0, GPIO_IN);
    gpio_pull_up(M6502_PIN_CLK0);
    pio_gpio_init(pio_2, M6502_PIN_CLK0);
    gpio_set_function(M6502_PIN_CLK0, PIO_FUNCSEL_NUM(pio_2, GPIO_FUNC_PIO2));

    debugf("PIO:7, %d\r\n", M6502_PIN_CLK1);
    // CLK1/CLK2 outputs. As SYNC above, they stay pulled-down inputs until M6502CPU_applyCpuModel
    // knows the board: on a PICO6510 GPIO31/32 are the port's P5 (cassette motor) and P3 (cassette
    // write), which the clock program would otherwise run at the bus clock for the whole boot. On a
    // 6502 board nothing changes outside: U7's clock half is tri-stated by ~OE_CLK (held high below)
    // until applyCpuModel, which is also where the 6502 branch connects these pins to PIO 2.
    gpio_init(M6502_PIN_CLK1);
    gpio_set_dir(M6502_PIN_CLK1, GPIO_IN);
    gpio_pull_down(M6502_PIN_CLK1);

    debugf("PIO:8,%d\r\n", M6502_PIN_CLK2);
    gpio_init(M6502_PIN_CLK2);
    gpio_set_dir(M6502_PIN_CLK2, GPIO_IN);
    gpio_pull_down(M6502_PIN_CLK2);

    // PICO6502 v2.3 buffered interface.
    //
    // Tri-stating the buffers is the host's business, not ours: U13A gates every buffered output
    // with ~EN = NOR(DBE, DBE_OVR), so a 6512 host releasing DBE releases the bus, exactly as
    // /BUSACK does on picoZ80.
    //
    // DBE_OVR is not driven from here. It is a per-persona setting rather than a runtime signal,
    // so it lives on ESP32 GPIO38 and is set from the configuration at ESP32 startup; R66 pulls it
    // down meanwhile, which is the safe state (DBE rules). That freed this GPIO for the PHI1
    // return. All we keep locally is the same intent, so the stall below matches the hardware.

    gpio_init(M6502_PIN_OE_CLK);
    gpio_put(M6502_PIN_OE_CLK, 1);
    gpio_set_dir(M6502_PIN_OE_CLK, GPIO_OUT);

    // DBE as seen at the socket, so the emulation can stall while the bus belongs to someone else.
    gpio_init(M6502_PIN_DBE);
    gpio_set_dir(M6502_PIN_DBE, GPIO_IN);

    // Clock returns. These come back from the socket pins through 0R links, so they carry the real
    // phases whether we generated them (6502) or the host did (6512) — which is why no PIO program
    // needs a mode variant. Only CLK2_IN is synced on; the bus cycle is defined entirely by PHI2.
    gpio_init(M6502_PIN_CLK1_IN);
    gpio_set_dir(M6502_PIN_CLK1_IN, GPIO_IN);
    gpio_init(M6502_PIN_CLK2_IN);
    gpio_set_dir(M6502_PIN_CLK2_IN, GPIO_IN);

    debugf("PIO:9\r\n");

    // nSO input.
    gpio_init(M6502_PIN_nSO);
    gpio_set_dir(M6502_PIN_nSO, GPIO_IN);
    gpio_pull_up(M6502_PIN_nSO);

    debugf("PIO:10\r\n");
    // nNMI input.
    gpio_init(M6502_PIN_nNMI);
    gpio_set_dir(M6502_PIN_nNMI, GPIO_IN);
    gpio_pull_up(M6502_PIN_nNMI);

    debugf("PIO:11\r\n");
    // nIRQ input.
    gpio_init(M6502_PIN_nIRQ);
    gpio_set_dir(M6502_PIN_nIRQ, GPIO_IN);
    gpio_pull_up(M6502_PIN_nIRQ);

    debugf("PIO:12\r\n");
    // RES input.
    gpio_init(M6502_PIN_nRES);
    gpio_set_dir(M6502_PIN_nRES, GPIO_IN);
    gpio_pull_up(M6502_PIN_nRES);

    debugf("PIO:13\r\n");
    // RDY input.
    gpio_init(M6502_PIN_RDY);
    gpio_set_dir(M6502_PIN_RDY, GPIO_IN);
    gpio_pull_up(M6502_PIN_RDY);
    pio_gpio_init(pio_1, M6502_PIN_RDY);
    gpio_set_function(M6502_PIN_RDY, GPIO_FUNC_PIO1);

    debugf("PIO:14\r\n");
    // Clear PIO state machines
    pio_clear_instruction_memory(pio_0);
    pio_clear_instruction_memory(pio_1);
    pio_clear_instruction_memory(pio_2);

    debugf("PIO:15\r\n");

    // Configure state machines
    // Address Bus - Setup address on the bus, tri-state on BUSACK. The ladder rung delays are
    // patched at load time so the polling span covers only the SAFE early-low zone at THIS sysclk:
    // rungs poll from fall+tADS out to ~fall+170ns at >=250MHz ([12] delays: polls at ~48/85/124/
    // 162ns @340MHz, all inside the real 6502's measured 110-225ns address-change envelope and
    // ~80ns clear of the poisonous tail of the 250ns low). Below 250MHz (the 150MHz watchdog
    // fallback) each SM cycle is so long the delays are zeroed - the rungs then poll back-to-back
    // right after tADS, degenerating to the proven fresh-fall timing.
    {
        static uint16_t addrProgInstr[32];
        struct pio_program addrProg = m6502_addr_program;
        // v3 engine: the asymmetric poll delays live in the .pio source (polls ~17/30/43/68
        // cycles, worst drive ~206-215ns - inside the real 6502's 225ns envelope). Below 250MHz
        // (watchdog safe-mode) zero them = fresh-fall-equivalent polling.
        g_ladderRungDelay = (clock_get_hz(clk_sys) >= 250000000u) ? 1u : 0u;  // 1 = table active.
        for (uint i = 0; i < addrProg.length; i++)
            addrProgInstr[i] = m6502_addr_program_instructions[i];
        if (!g_ladderRungDelay)
            for (uint i = 3; i <= 6; i++)    // R2v2: polls 0-3 now at instrs 3-6 (set-pins@2).
                addrProgInstr[i] = (uint16_t) (addrProgInstr[i] & ~0x1F00u);
        addrProg.instructions = addrProgInstr;
        offsetAddr = pio_add_program(pio_0, &addrProg);
    }
    pio_sm_config cAddr = m6502_addr_program_get_default_config(offsetAddr);
    sm_config_set_out_pins(&cAddr, M6502_ADDR_PIN_0, 16);
    sm_config_set_set_pins(&cAddr, M6502_PIN_RNW, 2);   // R2v2: R/W + SYNC = the addr SM's SET
                                                        // group (every fall restores R/W high;
                                                        // wdrive lowers it for a write's cycle).
    sm_config_set_out_shift(&cAddr, true, true, 32);  // Shift right, auto pull 16 bits direction, 16bits address.
    pio_sm_set_consecutive_pindirs(pio_0, smAddr, M6502_ADDR_PIN_0, 16, true);
    pio_sm_set_consecutive_pindirs(pio_0, smAddr, M6502_PIN_RNW, 2, true);
    sm_config_set_clkdiv(&cAddr, 1.0f);
    pio_sm_clear_fifos(pio_0, smAddr);
    pio_sm_restart(pio_0, smAddr);
    initResult = pio_sm_init(pio_0, smAddr, offsetAddr, &cAddr);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_addr: error: %d\r\n", initResult);
        return (initResult);
    }
    // Park R/W high (SYNC low) BEFORE the SM runs - pindirs made them outputs at power-on LOW
    // (the 2026-09-20 parked-write saga; the fix moves here with the pins).
    pio_sm_exec(pio_0, smAddr, pio_encode_set(pio_pins, 0x1));
    g_wrJmpInstr = (uint16_t) (0x0000 + offsetAddr + m6502_addr_offset_wdrive);
    g_rdJmpInstr = (uint16_t) (0x0000 + offsetAddr + m6502_addr_offset_rdrive);
    pio_sm_set_enabled(pio_0, smAddr, true);

    debugf("PIO:16\r\n");
    // Data Bus - Setup data on the bus, tri-state when not reading.
    offsetData = pio_add_program(pio_2, &m6502_data_program);
    pio_sm_config cData = m6502_data_program_get_default_config(offsetData);
    sm_config_set_out_pins(&cData, M6502_DATA_PIN_0, 8);
    sm_config_set_out_shift(&cData, true, true, 24);  // Shift right, auto pull 24 bits (8 final direction, 8 data, 8 start direction).
    pio_sm_set_consecutive_pindirs(pio_2, smData, M6502_DATA_PIN_0, 8, false);  // Set as input initially.
    sm_config_set_clkdiv(&cData, 1.0f);
    pio_sm_clear_fifos(pio_2, smData);
    pio_sm_restart(pio_2, smData);
    initResult = pio_sm_init(pio_2, smData, offsetData, &cData);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_data: error: %d\r\n", initResult);
        return (initResult);
    }
    pio_sm_set_enabled(pio_2, smData, true);

    debugf("PIO:16L\r\n");
    // Transparent read latch - continuously samples the data bus during PHI2 high and delivers the
    // last pre-fall value, one word per armed read (see m6502_latch in M6502.pio). jmp pin = CLK2_IN.
    // Loaded through the helper so a 6512 host can swap in its pre-fall variant (m6502_latch_6512)
    // once the configuration is known - same slots, same config.
    initResult = m6502LatchLoad(&m6502_latch_program);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_latch: error: %d\r\n", initResult);
        return (initResult);
    }
    pio_sm_set_enabled(pio_0, smLatch, true);

    debugf("PIO:17\r\n");
    // nIRQ - Process maskable Interrupt requests.
    offsetIrq = pio_add_program(pio_1, &m6502_irq_program);
    pio_sm_config cIrq = m6502_irq_program_get_default_config(offsetIrq);
    sm_config_set_jmp_pin(&cIrq, M6502_PIN_nIRQ);  // for JMP
    pio_sm_set_consecutive_pindirs(pio_1, smIrq, M6502_PIN_nIRQ, 1, false);
    sm_config_set_clkdiv(&cIrq, 1.0f);
    pio_sm_clear_fifos(pio_1, smIrq);
    pio_sm_restart(pio_1, smIrq);
    initResult = pio_sm_init(pio_1, smIrq, offsetIrq, &cIrq);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_irq: error: %d\r\n", initResult);
        return (initResult);
    }
    pio_sm_set_enabled(pio_1, smIrq, true);

    debugf("PIO:18\r\n");
    // nNMI - Process non-maskable NMI interrupt requests.
    offsetNmi = pio_add_program(pio_1, &m6502_nmi_program);
    pio_sm_config cNmi = m6502_nmi_program_get_default_config(offsetNmi);
    sm_config_set_jmp_pin(&cNmi, M6502_PIN_nNMI);  // for JMP
    pio_sm_set_consecutive_pindirs(pio_1, smNmi, M6502_PIN_nNMI, 1, false);
    sm_config_set_clkdiv(&cNmi, 1.0f);
    pio_sm_clear_fifos(pio_1, smNmi);
    pio_sm_restart(pio_1, smNmi);
    initResult = pio_sm_init(pio_1, smNmi, offsetNmi, &cNmi);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_nmi: error: %d\r\n", initResult);
        return (initResult);
    }
    pio_sm_set_enabled(pio_1, smNmi, true);

    debugf("PIO:19\r\n");
    // nSO - Process set-overflow requests.
    offsetSo = pio_add_program(pio_1, &m6502_so_program);
    pio_sm_config cSo = m6502_so_program_get_default_config(offsetSo);
    sm_config_set_jmp_pin(&cSo, M6502_PIN_nSO);  // for JMP
    pio_sm_set_consecutive_pindirs(pio_1, smSo, M6502_PIN_nSO, 1, false);
    sm_config_set_clkdiv(&cSo, 1.0f);
    pio_sm_clear_fifos(pio_1, smSo);
    pio_sm_restart(pio_1, smSo);
    initResult = pio_sm_init(pio_1, smSo, offsetSo, &cSo);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_so: error: %d\r\n", initResult);
        return (initResult);
    }
    pio_sm_set_enabled(pio_1, smSo, true);

    debugf("PIO:20\r\n");
    // Bus Cycle State Machine. Performs M6502 Bus cycles (ie. fetch, read/write Memory etc).
    offsetCycle = pio_add_program(pio_1, &m6502_cycle_program);
    // Native write envelope: load alongside and PATCH its final jmp to the cycle program's
    // start (park protocol - start_cycle re-raises irq 0). 23+8=31 of pio_1's 32 instructions.
    pio_sm_config cCycle = m6502_cycle_program_get_default_config(offsetCycle);
    sm_config_set_in_pins(&cCycle, M6502_DATA_PIN_0);
    sm_config_set_jmp_pin(&cCycle, M6502_PIN_RDY);      // for JMP
                                                        //    sm_config_set_sideset_pins(&cCycle, M6502_PIN_RNW);                             // R/WR, SYNC
    sm_config_set_set_pins(&cCycle, M6502_PIN_RNW, 2);  // R/WR, SYNC
    sm_config_set_out_shift(&cCycle, true, true, 32);   // Shift right, auto pull 32 bits.
    sm_config_set_in_shift(&cCycle, false, true, 8);    // Shift left, auto push 8 bits.
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, M6502_PIN_RNW, 2, true);
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, M6502_DATA_PIN_0, 8, false);
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, M6502_PIN_RDY, 1, false);
    sm_config_set_clkdiv(&cCycle, 1.0f);
    pio_sm_clear_fifos(pio_1, smCycle);
    pio_sm_restart(pio_1, smCycle);
    initResult = pio_sm_init(pio_1, smCycle, offsetCycle, &cCycle);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_cycle: error %d\r\n", initResult);
        return (initResult);
    }
    // Park the bus in the REAL-6502 idle state before the SM runs: R/W HIGH (read), SYNC low.
    // The pindirs call above made R/W an output while its GPIO still held the power-on default
    // LOW - so from init until the first bus envelope we drove an ACTIVE WRITE (R/W low = 245 in
    // drive direction) onto the host bus for the entire ~2s init/reset window (LA-proven: A=0
    // R/W=0 D=0 every cycle). That poisons the floating-bus charge that absent-hardware I/O
    // reads rely on: at cold power the BBC MOS probes SHEILA for optional devices (Tube $FEE0,
    // Econet $FE18) and instead of the capacitive ~$FE ("absent") read our driven $00, took a
    // device-present branch and parked in an infinite poll loop = no banner until BREAK (warm
    // resets never re-run init, so the poison never recurred). A real 6502 holds R/W HIGH
    // through reset and never drives the data bus - this exec restores exactly that.
    pio_sm_exec(pio_1, smCycle, pio_encode_set(pio_pins, 0x1));
    pio_sm_set_enabled(pio_1, smCycle, true);

    debugf("PIO:21\r\n");
    // CLK - Process Clock outputs based on Clock input.
    // Clock for a 6502 Processor, where an external input generates Phi1/Phi2
    offsetClock = pio_add_program(pio_2, &m6502_clock_6502_program);
    pio_sm_config cClock = m6502_clock_6502_program_get_default_config(offsetClock);
    sm_config_set_set_pins(&cClock, M6502_PIN_CLK1, 2);  // CLK1, CLK2
    sm_config_set_jmp_pin(&cClock, M6502_PIN_CLK0);      // for JMP
    //sm_config_set_out_shift(&cClock, true, true, 32);                               // Shift right, auto pull 32 bits as delay in pio clock cycles.
    pio_sm_set_consecutive_pindirs(pio_2, smClock, M6502_PIN_CLK1, 2, true);  // CLK1, CLK2 set to output.
    sm_config_set_clkdiv(&cClock, 1.0f);
    pio_sm_clear_fifos(pio_2, smClock);
    pio_sm_restart(pio_2, smClock);
    initResult = pio_sm_init(pio_2, smClock, offsetClock, &cClock);
    if (initResult != 0)
    {
        debugf("Failed to init m6502_clock_6502: error: %d\r\n", initResult);
        return (initResult);
    }
    pio_sm_set_enabled(pio_2, smClock, true);
    //PUSH_FIFO(pio_2, smClock, M6502_PHI1_DELAY);                                    // Preload Fifo with PHI1 delay.

    debugf("PIO:22\r\n");
    return (initResult);
}
#endif  // !BUILD_SIM

// For completeness, destructor.
void M6502CPU_deinit(t_M6502CPU *cpu)
{
    if (cpu)
    {
        if (cpu->_PSRAM)
        {
            free(cpu->_PSRAM);
            cpu->_PSRAM = NULL;
        }
        // cpu itself is a static SRAM object (see M6502CPU_init) - not heap, never freed.
    }
}

// Method to initialise the M6502 CPU module. This involves allocating ram within the PSRAM and internal FAST RAM,
// setup and register of callbacks in the M6502 Emulation, optionally perform RAM tests.
t_M6502CPU *M6502CPU_init(void)
{
    // Locals.
    bool psramOK = true;
    uint8_t loBank, hiBank;

    // The control structure lives in FAST SRAM (.bss), NOT the PSRAM-backed heap (calloc here
    // would put the CPU registers + the membankPtr address-map into PSRAM, reachable only through
    // the shared XIP cache - a per-access hazard). Mirrors Z80CPU_init's 'static t_Z80CPU cpu'.
    // membankPtr (the map, read on EVERY fetch/read/write) and _M6502 (the registers) are now
    // guaranteed SRAM; only the bulk RAM/pointer arrays (_PSRAM) stay in PSRAM.
    static t_M6502CPU s_cpu;
    t_M6502CPU *cpu = &s_cpu;
    memset(cpu, 0, sizeof(*cpu));   // calloc zeroed the struct; replicate for a clean init.

    // Initialise the control structure of the 6502 emulation, register all callbacks.
    m6502_power(&cpu->_M6502, false);
    cpu->_M6502.context = cpu;
    cpu->_M6502.options = M6502_MODEL_MOS_6502;
    cpu->_M6502.read = M6502CPU_readByte;
    cpu->_M6502.fetch = M6502CPU_fetchByte;
    cpu->_M6502.fetchOpcode = M6502CPU_fetchOpcodeByte;
    #ifndef BUILD_SIM
    cpu->_M6502.fetchIssue   = m6502FetchIssueCb;    // pipelined opcode fetch (real-6502 overlap):
    cpu->_M6502.fetchCollect = m6502FetchCollectCb;  // issue after execute, collect next iteration.
    #endif
    cpu->_M6502.write = M6502CPU_writeByte;
    cpu->_M6502.nmi = M6502CPU_nmi;
    cpu->_M6502.irq = M6502CPU_irq;
    #ifndef BUILD_SIM
    cpu->_M6502.irqLine = m6502IrqLinePoll;   // live per-instruction /IRQ sampling (see M6502.h).
    #endif
    cpu->_M6502.halt = M6502CPU_halt;

    cpu->_PSRAM = NULL;
    cpu->_drivers.driver = NULL;
    cpu->nmi = false;
    cpu->interrupt = false;
    cpu->halt = false;

    // Core 0 <-> Core 1 command channel. Core 1 runs the emulation and cannot block on SD/SPI, so it
    // posts requests here and Core 0 services them asynchronously. Both queues must exist before
    // Core 1 is launched — Z80CPU_init() does the same for the Z80 side.
    queue_init(&cpu->requestQueue, sizeof(t_CoreMsg), MAX_INTERCORE_QUEUE_SIZE);
    queue_init(&cpu->responseQueue, sizeof(t_CoreMsg), MAX_INTERCORE_QUEUE_SIZE);

    // Run-state control, shared with Core 0. calloc already zeroed these; set them explicitly so the
    // contract with the support layer (see cpu.h) is visible at the point of initialisation.
    cpu->hold = false;
    cpu->holdAck = false;
    cpu->forceReset = false;
    cpu->emulLoopCount = 0;
    cpu->hostClkHz = 0;
    cpu->emulSpeedHz = 0;
    cpu->floppyDriveCount = 0;
    cpu->quickDiskDriveCount = 0;
    cpu->cmtActive = false;
    cpu->floppyReal = false;
    cpu->qdReal = false;

    // Reset CPU emulation.
    M6502CPU_reset(cpu);

    // Allocate memory to be used as the M6502 RAM.
    cpu->_PSRAM = (t_PSRAM *) calloc(1, sizeof(t_PSRAM));
    if (!cpu->_PSRAM)
    {
        return (NULL);
    }
    memset(g_m6502MemioMap, 0, sizeof(g_m6502MemioMap));     // the table is zeroed: so is its bitmap.
    memset(g_pageMbp, 0xFF, sizeof(g_pageMbp));

    for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        //cpu->_SRAM.membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) + (idx * MEMORY_BLOCK_SIZE);
        cpu->_SRAM.membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL << 24) | (idx * MEMORY_BLOCK_SIZE);
    }
    // I/O parking defaults: transitional compiled-in behaviour until a persona config declares
    // PHYSICALHW regions (see m6502ParkAddressAfterIO / configFromParsedRoot).
    cpu->ioParkFromConfig = false;
    cpu->ioParkAddr       = 0xC000;

    for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
    {
        cpu->_PSRAM->memPtr[idx] = 0x00000000;
        M6502_SET_MEMIO(cpu, idx, 0x00000000);
    }
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        cpu->_PSRAM->ioPtr[idx] = 0x00000000;
    }

    #ifdef TEST_PSRAM
    for (int testLoop = 0; testLoop < 8; testLoop++)
    #else
    for (int testLoop = 7; testLoop < 8; testLoop++)
    #endif
    {
        switch (testLoop)
        {
        case 0:
            loBank = 0xAA;
            hiBank = 0x55;
            break;
        case 1:
            loBank = 0x55;
            hiBank = 0xAA;
            break;
        case 2:
            loBank = 0x10;
            hiBank = 0x01;
            break;
        case 3:
            loBank = 0x01;
            hiBank = 0x10;
            break;
        case 4:
            loBank = 0x81;
            hiBank = 0x18;
            break;
        case 5:
            loBank = 0x18;
            hiBank = 0x81;
            break;
        case 6:
            loBank = 0xFF;
            hiBank = 0x00;
            break;
        case 7:
        default:
            loBank = 0x00;
            hiBank = 0xFF;
            break;
        }

        for (int idx = 0; idx < (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE); idx++)
        {
            cpu->_PSRAM->RAM[idx] = ((idx % 32 < 16) ? loBank : hiBank);
            if (cpu->_PSRAM->RAM[idx] != ((idx % 32 < 16) ? loBank : hiBank))
            {
                psramOK = false;
            }
        }
        #ifdef TEST_PSRAM
        for (int idx = 0; idx < (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE); idx++)
        {
            if (cpu->_PSRAM->RAM[idx] != ((idx % 32 < 16) ? loBank : hiBank))
            {
                debugf("PSRAM Error[%08lx]=%02x->%02x\r\n", cpu->_PSRAM->RAM + idx, cpu->_PSRAM->RAM[idx], ((idx % 32 < 16) ? loBank : hiBank));
            }
        }
        #endif
    }
    if (!psramOK)
    {
        debugf("PSRAM test failed.\r\n");
    }

    #ifdef DUMP_PSRAM
    for (int idx = 0; idx < (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE); idx++)
    {
        if ((idx) % 32 == 0)
        {
            sleep_ms(5);
            debugf("\r\n%04lx ", cpu->_PSRAM->RAM + idx);
        }
        debugf("%02x ", cpu->_PSRAM->RAM[idx]);

        if ((idx) % 32 == 31)
        {
            debugf("    ");
            for (int idx2 = idx - 31; idx2 <= idx; idx2++)
            {
                debugf("%c", cpu->_PSRAM->RAM[idx2] < 0x20 ? '.' : cpu->_PSRAM->RAM[idx2] >= 0x7f ? ' ' : cpu->_PSRAM->RAM[idx2]);
            }
        }
    }
    debugf("\r\n");
    #endif

    // Return struct to be used in future calls.
    return (cpu);
}

// Method to initialise required drivers which have been defined in the JSON configuration file.
void M6502CPU_InitDrivers(t_M6502CPU *cpu)
{
    // Locals.

    // A driver arms these for its own mode; start clean (the simulator re-applies a config with
    // statics retained, and a persona without the driver must not inherit an armed window).
    M6502CPU_virtArm(cpu, 0, NULL);              // window off + every block tag cleared.
    g_ioWriteSnoop = NULL;
    g_ioAccessHook = NULL;
    g_preRunHook   = NULL;
    g_paceMul      = 0;
    g_paceChunk    = 64;
    g_paceNoDebt   = 0;
    memset(g_pageMbp, 0xFF, sizeof(g_pageMbp));   // slots are (re)loaded below: nothing imaged yet.

    // Every persona gets a PSRAM arena, not only the BBC (whose driver re-resets it for its own
    // buffers, which simply starts a new generation). The debug shell takes its state from the arena
    // and stays dormant while the generation is 0 - without this the shell never answered on an
    // Apple I, Base6502, Open6502 or 6510 persona (since the Oct 21 move of the shell to the arena).
    PsramArena_Reset(PSRAM_ARENA_BASE, PSRAM_ARENA_LIMIT);

    // Verify the drivers have been loaded and execute in the order presented in the config file.
    if (cpu->_drivers.drvCount)
    {
        // If driver configurations were loaded, instantiate them.
        for (int driverNo = 0; driverNo < cpu->_drivers.drvCount; driverNo++)
        {
            // Virtual functions basically run a function which sets up the memory, io and virtual drivers to
            // provide features, virtually, to the host in which the p6502 is running.
            t_VirtualFunc thisFunc = M6502CPU_getVirtualFunc(cpu->_drivers.driver[driverNo].name);

            // A name with no matching persona is a configuration error, not a reason to jump through
            // a null pointer — which is what this did before, so a typo in config.json took the
            // firmware down before it could report the typo.
            if (thisFunc == NULL)
            {
                debugf("Warning: no persona named \"%s\" — skipping it\n",
                       cpu->_drivers.driver[driverNo].name ? cpu->_drivers.driver[driverNo].name : "(null)");
                continue;
            }

            // Run the function to setup and configure memory, IO, virtual devices etc.
            // Pass in the config array which the driver may use at anytime to re-initialise.
            thisFunc(cpu, cpu->_drivers.driver[driverNo].romConfig);
        }
    }

    return;
}

// ---------------------------------------------------------------------------------------------------
// 6502 execution stall monitor.  Ported field-for-field from BaseZ80/Z80CPU.c; see t_M6502CPU.stallMon.
//
// Runs entirely on Core 0 from a repeating timer, sampling the emulLoopCount that Core 1 already
// maintains, so the emulation hot path is untouched - no timing calls, no markers, nothing.  A gap
// between counter increments is a window in which the 6502 issued no bus cycles: a slow slice, or (if
// it never closes) a frozen emulation.  That single fact splits the two explanations for a dead
// machine - if execution has stopped the fault is ours; if it is still running the host is executing
// corrupted code and the fault is on the board side.
// ---------------------------------------------------------------------------------------------------
#define M6502_STALL_SAMPLE_US  250       // Sampling period.  Fine enough to time a 4ms threshold.

// True while the host is asserting /RES (pin 40, active low). GPIO 38 lives in the upper bank, so
// it is read from gpio_hi_in with the 32-pin bias applied.
#define M6502_RESET_ASSERTED() (!(sio_hw->gpio_hi_in & (1u << (M6502_PIN_nRES - 32))))

static struct repeating_timer m6502StallTimer;
extern volatile uint8_t g_servicesReady;    // defined with the cpu loop below (POR supervisor).

static bool __not_in_flash_func(m6502StallMonSample)(struct repeating_timer *t)
{
    t_M6502CPU *cpu = (t_M6502CPU *) t->user_data;
    uint32_t    now;
    uint32_t    loop;
    uint32_t    gap;

    if (cpu == NULL || !cpu->stallMon.enabled)
        return (true);

    // Services gate (see g_servicesReady): Core 1 deliberately holds the CPU before its first
    // slice until Core 0 init completes. Not a stall - skip sampling and keep the baseline
    // fresh so the release doesn't report a bogus multi-second FROZEN/SLOW SLICE.
    if (!g_servicesReady)
    {
        cpu->stallMon.lastChangeUs = time_us_32();
        cpu->stallMon.lastLoop     = cpu->emulLoopCount;
        return (true);
    }

    now  = time_us_32();
    loop = cpu->emulLoopCount;              // Written by Core 1; 32-bit load is atomic on ARM.

    if (loop == cpu->stallMon.lastLoop)
    {
        // Still inside the same slice - the gap is not closed yet. Note a host-held /RES while it
        // lasts: the main loop's report may come seconds late (blocked in an SPI handshake while
        // the ESP32 reboots, say), by which time the line has been released again.
        if (M6502_RESET_ASSERTED())
            cpu->stallMon.resetHeldSamples++;
        return (true);
    }

    gap = now - cpu->stallMon.lastChangeUs; // Wraps correctly at 2^32 us (~71 min).
    cpu->stallMon.lastLoop     = loop;
    cpu->stallMon.lastChangeUs = now;
    cpu->stallMon.gapCount++;

    if (gap > cpu->stallMon.maxGapUs)
    {
        cpu->stallMon.maxGapUs   = gap;
        cpu->stallMon.maxGapAtMs = to_ms_since_boot(get_absolute_time());
    }
    if (gap < cpu->stallMon.minGapUs || cpu->stallMon.minGapUs == 0)
        cpu->stallMon.minGapUs = gap;

    if (gap > 50000)      cpu->stallMon.gapsOver50ms++;
    else if (gap > 10000) cpu->stallMon.gapsOver10ms++;
    else if (gap >  4000) cpu->stallMon.gapsOver4ms++;

    // Per-window tallies.  Reporting ONLY new maxima misses the common case: once an early outlier
    // sets the bar, every later stall below it goes unseen - yet a run of smaller stalls is its own
    // problem.  The window summary reports what actually happened, not just record-breakers.
    cpu->stallMon.windowSlices++;
    if (gap > cpu->stallMon.windowMaxUs)
        cpu->stallMon.windowMaxUs = gap;
    if (gap > 4000)
        cpu->stallMon.windowOver4ms++;

    // A new all-time worst is still worth an immediate call-out.  Nothing is logged from here: this is
    // a timer IRQ and debugf takes a mutex the main loop may be holding.
    if (gap > 4000 && gap >= cpu->stallMon.maxGapUs)
        cpu->stallMon.reportGapUs = gap;

    return (true);
}

void M6502CPU_stallMonReset(t_M6502CPU *cpu)
{
    if (cpu == NULL)
        return;

    bool wasEnabled = cpu->stallMon.enabled;
    memset(&cpu->stallMon, 0, sizeof(cpu->stallMon));
    cpu->stallMon.enabled      = wasEnabled;
    cpu->stallMon.lastLoop     = cpu->emulLoopCount;
    cpu->stallMon.lastChangeUs = time_us_32();
    cpu->stallMon.startMs      = to_ms_since_boot(get_absolute_time());
}

// Core 0 main loop.  Announces what the sampler found, and - the important one for a hang - whether
// the emulated 6502 has stopped executing ALTOGETHER.
void M6502CPU_stallMonPoll(t_M6502CPU *cpu)
{
    uint32_t openGap;

    if (cpu == NULL || !cpu->stallMon.enabled)
        return;

    if (cpu->stallMon.reportGapUs != 0)
    {
        uint32_t gap = cpu->stallMon.reportGapUs;
        cpu->stallMon.reportGapUs = 0;
        // emulLoopCount advances once per m6502_run() call - one INSTRUCTION in the debug-shell build
        // but M6502_CYCLES_PER_LOOP (~ms of machine time) in the release build.  A gap here means "this
        // slice took longer than usual", NOT "the 6502 stopped" - bus cycles continue throughout a slow
        // slice.  Quote the baseline so the number can be read correctly.
        debugf("6502 SLOW SLICE: %lu us (baseline %lu us) - execution slower than usual, not halted\r\n",
               (unsigned long) gap, (unsigned long) cpu->stallMon.minGapUs);
    }

    // Window summary.  Emitted only when something happened, so a healthy machine stays silent.
    {
        uint32_t nowMs = to_ms_since_boot(get_absolute_time());

        if (cpu->stallMon.windowStartMs == 0)
            cpu->stallMon.windowStartMs = nowMs;

        if ((nowMs - cpu->stallMon.windowStartMs) >= 30000)
        {
            uint32_t elapsedMs = nowMs - cpu->stallMon.windowStartMs;

            if (cpu->stallMon.windowOver4ms != 0)
                debugf("6502 SLOW SLICE: %lu over 4ms in %lus, worst %lu us (baseline %lu us)\r\n",
                       (unsigned long) cpu->stallMon.windowOver4ms,
                       (unsigned long) (elapsedMs / 1000),
                       (unsigned long) cpu->stallMon.windowMaxUs,
                       (unsigned long) cpu->stallMon.minGapUs);

            cpu->stallMon.windowOver4ms = 0;
            cpu->stallMon.windowMaxUs   = 0;
            cpu->stallMon.windowSlices  = 0;
            cpu->stallMon.windowStartMs = nowMs;
        }
    }

    // Load the baseline BEFORE reading the clock: the sampling timer can advance lastChangeUs between
    // the two reads, and now - (a later stamp) wraps to ~4294967 ms - a bogus FROZEN (seen constantly in
    // the simulator, where the timer is another thread; possible on the board when the IRQ lands there).
    {
        uint32_t lastUs = cpu->stallMon.lastChangeUs;
        openGap = time_us_32() - lastUs;
        if ((int32_t) openGap < 0)
            openGap = 0;
    }
    if (openGap > 1000000 && !cpu->stallMon.frozenReported)
    {
        cpu->stallMon.frozenReported = true;
        // Core 1 parks in the reset path for as long as the host holds /RES low - a BREAK held down,
        // or the machine switched off while the pico stays up on USB (a Master off for a power cycle
        // reported "FROZEN 25288 ms" during a config apply). That is the host's doing, not a hang.
        uint32_t heldMs = (uint32_t) (((uint64_t) cpu->stallMon.resetHeldSamples * M6502_STALL_SAMPLE_US) / 1000u);
        if (M6502_RESET_ASSERTED() || heldMs != 0)
            debugf("6502 HELD IN RESET: /RES low for %lu of the last %lu ms (BREAK held, or the host powered off) - not a freeze\r\n",
                   (unsigned long) (M6502_RESET_ASSERTED() ? openGap / 1000 : heldMs), (unsigned long) (openGap / 1000));
        else
            debugf("6502 FROZEN: no execution for %lu ms - emulation has stopped, the machine has not\r\n",
                   (unsigned long) (openGap / 1000));
    }
    else if (openGap < 100000)
    {
        cpu->stallMon.frozenReported   = false;   // Running again; re-arm for the next freeze.
        cpu->stallMon.resetHeldSamples = 0;
    }
}

void M6502CPU_stallMonStart(t_M6502CPU *cpu)
{
    if (cpu == NULL || cpu->stallMon.enabled)
        return;

    M6502CPU_stallMonReset(cpu);
    cpu->stallMon.enabled = true;
    add_repeating_timer_us(-M6502_STALL_SAMPLE_US, m6502StallMonSample, cpu, &m6502StallTimer);
    debugf("6502 Core: execution stall monitor sampling every %dus\r\n", M6502_STALL_SAMPLE_US);
}

//-------------------------------------------------------------------------------------------------
// M6502 Emulator methods/callbacks.
//-------------------------------------------------------------------------------------------------

// Apply the configured CPU variant (t_M6502.options) to the clock domain.
//
// This is the whole of the 6502-vs-6512 difference — the emulation core is identical for both
// parts. On the PICO6502 v2.3 buffered board the two phases have separate outward and return
// paths, which makes the switch a matter of enables rather than pin directions:
//
//   6502 — the m6502_clock_6502 program generates PHI1/PHI2 from the host's PHI0 on CLK0 and
//          drives them out through U7's first half. ~OE_CLK is asserted to enable that half.
//   6512 — the host supplies both phases: PHI2 IN on pin 37 (= CLK0, GPIO35), PHI1 IN on pin 3,
//          pin 39 unconnected. ~OE_CLK is released so U7's clock half stays tri-stated and we never
//          contend with the host, and the m6502_clock_6512 program repeats the host's PHI2 from
//          CLK0 onto CLK2_IN (GPIO29) - the bus SMs on PIO0/1 cannot see GPIO35 (their GPIO window
//          is 0-31). Pin 39's node has no other driver in this mode, so the return line can be driven.
//
// In both cases the bus-timing state machines wait on CLK2_IN, so they follow the real PHI2 either
// way and need no mode variant.
//
// Safe to call while the emulation is stopped. main() calls it after the persona configuration
// has been read and before Core 1 is launched.
#ifndef BUILD_SIM
// Load the 6512-mode clock copy onto pio_2's clock SM: the EARLY-RISE copy (m6502_clock_6512_early,
// s_phi2RiseNs > 0) or the plain level repeater (m6502_clock_6512). Either way CLK0 (the host's PHI2,
// jmp pin) is the source and CLK2_IN (set pin, the pin-39 return) the copy; the return line becomes a
// PIO output while its pad input stays enabled for the bus SMs on PIO0/1. The input synchronisers are
// bypassed on both hops (CLK0 into this block, CLK2_IN into every consumer): ~12ns less lag, and a
// 2MHz clock through a bypassed synchroniser is not a metastability concern. The early copy's fall
// follows the host's (stretch-proof); its rise is N1 cycles after the detected fall:
//   rise = detected fall + (N1+4) cycles -> placed at real fall + s_phi2RiseNs
// with M6502_EARLY_IO_NS allowed for the pad-in + pad-out path. Called with the clock SM disabled and
// its previous program already removed. Safe only while the emulation is stopped or held.
#define M6502_EARLY_IO_NS    8u     // pad in (CLK0) + pad out (CLK2_IN) allowance.
static void m6502Clock6512Load(void)
{
    bool fly   = (s_clkFly != 0);
    bool early = !fly && (s_phi2RiseNs > 0);
    const pio_program_t *prog = fly ? &m6502_clock_6512_fly_program : early ? &m6502_clock_6512_early_program : &m6502_clock_6512_program;
    offsetClock = pio_add_program(pio_2, prog);
    s_clockProg = prog;
    pio_sm_config cClock = fly   ? m6502_clock_6512_fly_program_get_default_config(offsetClock)
                         : early ? m6502_clock_6512_early_program_get_default_config(offsetClock)
                                 : m6502_clock_6512_program_get_default_config(offsetClock);
    sm_config_set_set_pins(&cClock, M6502_PIN_CLK2_IN, 1);
    sm_config_set_jmp_pin(&cClock, M6502_PIN_CLK0);
    sm_config_set_out_shift(&cClock, true, false, 32);
    sm_config_set_clkdiv(&cClock, 1.0f);
    pio_gpio_init(pio_2, M6502_PIN_CLK2_IN);
    gpio_set_function(M6502_PIN_CLK2_IN, PIO_FUNCSEL_NUM(pio_2, GPIO_FUNC_PIO2));
    gpio_set_input_enabled(M6502_PIN_CLK2_IN, true);
    pio_sm_set_consecutive_pindirs(pio_2, smClock, M6502_PIN_CLK2_IN, 1, true);
    pio_sm_clear_fifos(pio_2, smClock);
    pio_sm_restart(pio_2, smClock);
    pio_sm_init(pio_2, smClock, offsetClock, &cClock);
    hw_set_bits(&pio_2->input_sync_bypass, 1u << (M6502_PIN_CLK0 - pio_get_gpio_base(pio_2)));
    hw_set_bits(&pio_0->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_0)));
    hw_set_bits(&pio_1->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_1)));
    hw_set_bits(&pio_2->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_2)));
    if (fly)
    {
        // Flywheel timing from the host period (see M6502.pio): low = 2 + (L+1)*4 cycles; the window
        // opens at 2 + (L+1)*4 + 2 + (G+1)*4 cycles after the copy's fall and lasts (W+1)*2 cycles.
        uint32_t fsys    = clock_get_hz(clk_sys);
        uint32_t tcPs    = (uint32_t) (1000000000000ull / fsys);
        uint32_t perCyc  = (s_hostPeriodNs * 1000u) / tcPs;             // 165 at 330MHz / 2MHz
        uint32_t lowCyc  = (s_flyLowNs * 1000u) / tcPs;
        uint32_t winCyc  = (s_flyWinNs * 1000u) / tcPs;
        int32_t  D = (int32_t) ((s_flyFallNs * 1000u) / tcPs) - 1;      // nop [D] = D+1 cycles after the detected fall
        int32_t  L = ((int32_t) lowCyc - 2) / 4 - 1;
        int32_t  W = (int32_t) winCyc / 2 - 1;
        if (D < 0) D = 0; if (D > 31) D = 31;
        if (L < 0) L = 0; if (L > 31) L = 31;
        if (W < 0) W = 0; if (W > 31) W = 31;
        // Window centred on the next HOST fall, which is perCyc after the detected one: from the copy's
        // fall (D+1 cycles later) that is perCyc - (D+1) cycles; open (W+1) cycles before it (+2 detect/set).
        int32_t  openCyc = (int32_t) perCyc - (D + 1) - (int32_t) (W + 1) - 2;
        int32_t  G = (openCyc - (2 + (L + 1) * 4) - 2) / 4 - 1;
        if (G < 0) G = 0; if (G > 31) G = 31;
        const uint16_t *fi = m6502_clock_6512_fly_program_instructions;
        if ((fi[3] & 0xE0FFu) == 0xA042u && (fi[5] & 0xFFE0u) == 0xE020u && (fi[8] & 0xFFE0u) == 0xE020u && (fi[10] & 0xFFE0u) == 0xE020u)
        {
            pio_2->instr_mem[offsetClock + 3u]  = (uint16_t) (0xA042u | ((uint32_t) D << 8));   // nop [D]
            pio_2->instr_mem[offsetClock + 5u]  = (uint16_t) (0xE020u | (uint32_t) L);
            pio_2->instr_mem[offsetClock + 8u]  = (uint16_t) (0xE020u | (uint32_t) G);
            pio_2->instr_mem[offsetClock + 10u] = (uint16_t) (0xE020u | (uint32_t) W);
        }
        else
            debugf("CPU model: m6502_clock_6512_fly layout changed - slots not patched!\r\n");
        uint32_t fallReal = (uint32_t) (D + 1 + 2);
        uint32_t lowReal  = (uint32_t) (2 + (L + 1) * 4);
        uint32_t openReal = fallReal + lowReal + 2u + (uint32_t) ((G + 1) * 4);
        uint32_t winReal  = (uint32_t) ((W + 1) * 2);
        debugf("CPU model: 6512 FLYWHEEL PHI2 copy - falls %lu ns after the host, low %lu ns; resync window %lu..%lu ns after the host fall, free-run period %lu ns\r\n",
               (unsigned long) ((fallReal * tcPs) / 1000u), (unsigned long) ((lowReal * tcPs) / 1000u),
               (unsigned long) ((openReal * tcPs) / 1000u), (unsigned long) (((openReal + winReal) * tcPs) / 1000u),
               (unsigned long) (((openReal + winReal + 1u) * tcPs) / 1000u));
    }
    else if (early)
    {
        // Locals.
        uint32_t fsys   = clock_get_hz(clk_sys);
        uint32_t tcPs   = (uint32_t) (1000000000000ull / fsys);         // ps per PIO cycle.
        int32_t  riseNs = (int32_t) s_phi2RiseNs - (int32_t) M6502_EARLY_IO_NS;   // detected fall -> copy rise
        if (riseNs < 12) riseNs = 12;
        int32_t  n1     = (int32_t) (((uint32_t) riseNs * 1000u) / tcPs) - 4;
        if (n1 < 1) n1 = 1;
        if (n1 > 65535) n1 = 65535;
        pio_sm_put_blocking(pio_2, smClock, (uint32_t) n1);
        // Edge lockout: LOCK1 runs from the copy's rise (fall + N1+5 cycles) to s_clkLockNs after the
        // fall; LOCK2 from the detected rise for s_clkLockNs. Each `set x,N` loop is (N+1)*4 cycles.
        uint32_t lockCyc = (s_clkLockNs * 1000u) / tcPs;
        int32_t  l1 = ((int32_t) lockCyc - (n1 + 6)) / 4 - 1;
        int32_t  l2 = (int32_t) lockCyc / 4 - 1;
        if (l1 < 0) l1 = 0; if (l1 > 31) l1 = 31;
        if (l2 < 0) l2 = 0; if (l2 > 31) l2 = 31;
        if ((m6502_clock_6512_early_program_instructions[9] & 0xFFE0u) == 0xE020u && (m6502_clock_6512_early_program_instructions[13] & 0xFFE0u) == 0xE020u)
        {
            pio_2->instr_mem[offsetClock + 9u]  = (uint16_t) (0xE020u | (uint32_t) l1);
            pio_2->instr_mem[offsetClock + 13u] = (uint16_t) (0xE020u | (uint32_t) l2);
        }
        else
            debugf("CPU model: m6502_clock_6512_early layout changed - lockout slots not patched!\r\n");
        debugf("CPU model: PHI2 copy follows the host fall, rises %lu ns after it (write data in PHI1): period %lu ns, %lu ps/cyc, N1=%ld, edge lockout %lu ns (L1=%ld L2=%ld)\r\n",
               (unsigned long) s_phi2RiseNs, (unsigned long) s_hostPeriodNs, (unsigned long) tcPs, (long) n1,
               (unsigned long) (((uint32_t) (l2 + 1) * 4u * tcPs) / 1000u), (long) l1, (long) l2);
    }
    else
        debugf("CPU model: PHI2 level repeater (phi2rise 0) - copy lags the host by the repeater delay.\r\n");
    pio_sm_set_enabled(pio_2, smClock, true);
}

// Live change of the rise placement (dbgsh `phi2rise <ns>`): reload the clock copy. Only in 6512 mode
// without the wire; the caller holds the emulation (the bus SMs idle at their waits and tolerate the
// swap).
bool M6502CPU_setPhi2Rise(uint32_t ns)
{
    if (s_clockProg == NULL || s_phi2Wired)
        return (false);
    if (ns > 240) ns = 240;
    pio_sm_set_enabled(pio_2, smClock, false);
    pio_remove_program(pio_2, s_clockProg, offsetClock);
    s_phi2RiseNs = ns;
    m6502Clock6512Load();
    return (true);
}
uint32_t M6502CPU_getPhi2Rise(void) { return (s_phi2RiseNs); }
// Live change of the edge lockout (dbgsh `clklock <ns>`): same reload path.
bool M6502CPU_setClockLock(uint32_t ns)
{
    if (s_clockProg == NULL || s_phi2Wired)
        return (false);
    if (ns > 230) ns = 230;
    pio_sm_set_enabled(pio_2, smClock, false);
    pio_remove_program(pio_2, s_clockProg, offsetClock);
    s_clkLockNs = ns;
    m6502Clock6512Load();
    return (true);
}
uint32_t M6502CPU_getClockLock(void) { return (s_clkLockNs); }
// Live select of the flywheel copy (dbgsh `clkfly on|off`): same reload path.
bool M6502CPU_setClockFly(bool on)
{
    if (s_clockProg == NULL || s_phi2Wired)
        return (false);
    pio_sm_set_enabled(pio_2, smClock, false);
    pio_remove_program(pio_2, s_clockProg, offsetClock);
    s_clkFly = on ? 1u : 0u;
    m6502Clock6512Load();
    return (true);
}
bool M6502CPU_getClockFly(void) { return (s_clkFly != 0); }
bool M6502CPU_setFlyFall(uint32_t ns)
{
    if (s_clockProg == NULL || s_phi2Wired || !s_clkFly)
        return (false);
    if (ns > 90) ns = 90;
    pio_sm_set_enabled(pio_2, smClock, false);
    pio_remove_program(pio_2, s_clockProg, offsetClock);
    s_flyFallNs = ns;
    m6502Clock6512Load();
    return (true);
}
uint32_t M6502CPU_getFlyFall(void) { return (s_flyFallNs); }

// DBE drive (dbgsh `dbedrive on|off`, config "dbedrive"): the RP2350 drives the socket's DBE node
// (GPIO28, normally the DBE sense input) HIGH. On the Master DBE (pin 36) is the CPU's own PHI2 OUT
// through R43 1K + C19 10pF, and the board's U13A tri-states EVERY buffered output while DBE is low -
// with a real 250/250 copy on pin 39 that is the address bus off for every PHI1. The ESP32's DBE_OVR
// (GPIO38) is the designed override but is not yet config-driven, so this forces the node from our
// side instead: 3.3V through at most R43's 1K against the copy's low (3.3mA). 6512 mode only, and only
// where GPIO28 reaches pin 36 directly (0R), never through a buffer output.
static bool s_dbeDrive = false;
bool M6502CPU_setDbeDrive(bool on)
{
    if (s_clockProg == NULL)
        return (false);
    if (on)
    {
        gpio_set_function(M6502_PIN_DBE, GPIO_FUNC_SIO);
        gpio_set_drive_strength(M6502_PIN_DBE, GPIO_DRIVE_STRENGTH_12MA);
        gpio_put(M6502_PIN_DBE, 1);
        gpio_set_dir(M6502_PIN_DBE, GPIO_OUT);
    }
    else
    {
        gpio_set_dir(M6502_PIN_DBE, GPIO_IN);
    }
    s_dbeDrive = on;
    return (true);
}
bool M6502CPU_getDbeDrive(void) { return (s_dbeDrive); }

// 6512 STICKY R/W (type-selected PIO, applied once at applyCpuModel). The Master synchronises its 1MHz
// bus with RDY (I/O ULA IC15 pin 17 -> CPU pin 2; the clock is never stretched): a 1MHz access must be
// HELD - address, R/W and data unchanged - until RDY is high in the cycle (RDY toggles at 1MHz, changing
// ~40ns after a PHI2 rise). m6502_addr restores R/W high at EVERY fall (slot 2), which ends a write after
// one cycle whatever RDY says. Here slot 2 becomes a nop and the restore moves to the READ drive (slot 18,
// the burst step - bursts are forced to one byte) and to rdrive (slots 24-25: set R/W high, drive the
// park address). (Historical note - superseded by the RDY-gated clock below.) Core 1 once watched
// RDY and dispatches the park read when the cycle is accepted. The 6502 program bytes are untouched.
// 6512: optional SYNC side-set on the address SM. Opcode-fetch words (M6502_ADDR_FETCH) then carry
// SYNC high for their cycle (slot 2's `set pins, 0b01` drops it at the next fall); reads and writes
// leave it alone. The side-set takes two bits of the delay field, leaving 3 - every delay in the
// 6512-mode address program is 0 (addrsetup 0, rung delay 0, one rung), and the live knobs are
// clamped to 7 while this is on. Called with the emulation not yet running.
static void m6502AddrSyncSideset(void)
{
    pio_sm_set_enabled(pio_0, smAddr, false);
    pio_sm_config c = m6502_addr_program_get_default_config(offsetAddr);
    sm_config_set_out_pins(&c, M6502_ADDR_PIN_0, 16);
    sm_config_set_set_pins(&c, M6502_PIN_RNW, 2);
    sm_config_set_out_shift(&c, true, true, 32);
    sm_config_set_clkdiv(&c, 1.0f);
    sm_config_set_sideset(&c, 2, true, false);              // 1 pin + the optional-enable bit
    sm_config_set_sideset_pins(&c, M6502_PIN_SYNC);
    pio_sm_clear_fifos(pio_0, smAddr);
    pio_sm_restart(pio_0, smAddr);
    pio_sm_init(pio_0, smAddr, offsetAddr, &c);
    pio_sm_exec(pio_0, smAddr, pio_encode_set(pio_pins, 0x1));   // R/W high, SYNC low
    g_fetchSyncBits = 0x1800u;
    pio_sm_set_enabled(pio_0, smAddr, true);
    debugf("CPU model: 6512 SYNC side-set - opcode fetches raise SYNC for their cycle (Master shadow-RAM steering).\r\n");
}

// 6512 RDY-GATED CLOCK (see m6502_rdyclk in M6502.pio). Takes PIO 1's cycle SM (the gated-op engine,
// unused on a 6512: reads that would go gated use the ladder instead, m6502LadderRead6512) and drives
// CLK1_IN (GPIO26, the N/C pin-3 return) with the copy's edges for accepted cycles only. The address
// SM and the read latch are then re-synchronised onto that line. Called from applyCpuModel with the
// emulation not yet running, after the copy is up.
static void m6502RdyClockLoad(void)
{
    extern volatile uint8_t g_latchBelt;
    pio_sm_set_enabled(pio_1, smCycle, false);
    if (!pio_can_add_program(pio_1, &m6502_rdyclk_program))
    {
        debugf("CPU model: no PIO 1 room for the RDY-gated clock - 6512 I/O will NOT honour RDY!\r\n");
        return;
    }
    uint ofs = pio_add_program(pio_1, &m6502_rdyclk_program);
    pio_sm_config c = m6502_rdyclk_program_get_default_config(ofs);
    sm_config_set_set_pins(&c, M6502_PIN_CLK1_IN, 1);
    sm_config_set_jmp_pin(&c, M6502_PIN_RDY);
    sm_config_set_clkdiv(&c, 1.0f);
    pio_gpio_init(pio_1, M6502_PIN_CLK1_IN);
    gpio_set_function(M6502_PIN_CLK1_IN, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
    gpio_set_input_enabled(M6502_PIN_CLK1_IN, true);
    gpio_set_drive_strength(M6502_PIN_CLK1_IN, GPIO_DRIVE_STRENGTH_4MA);
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, M6502_PIN_CLK1_IN, 1, true);
    pio_sm_clear_fifos(pio_1, smCycle);
    pio_sm_restart(pio_1, smCycle);
    pio_sm_init(pio_1, smCycle, ofs, &c);
    // The gated fall is counted from the copy's rise: 69 cycles of program before `set pins, 0` plus the
    // nop's delay D (slot 5). Target = host high (~245ns) - the copy's fall lag + s_gclkFallNs.
    {
        uint32_t tcPs  = (uint32_t) (1000000000000ull / clock_get_hz(clk_sys));
        int32_t  want  = (int32_t) ((245u - s_flyFallNs + s_gclkFallNs) * 1000u / tcPs);
        int32_t  D     = want - 69;
        if (D < 0) D = 0; if (D > 31) D = 31;
        if ((m6502_rdyclk_program_instructions[5] & 0xE0FFu) == 0xA042u)
            pio_1->instr_mem[ofs + 5u] = (uint16_t) (0xA042u | ((uint32_t) D << 8));
        else
            debugf("CPU model: m6502_rdyclk layout changed - fall delay not patched!\r\n");
        debugf("CPU model: gated clock falls ~%ld ns after the host's fall (copy rise + %lu cycles)\r\n",
               (long) (((69 + D) * (int32_t) tcPs) / 1000 - (245 - (int32_t) s_flyFallNs)), (unsigned long) (69 + D));
    }
    hw_set_bits(&pio_0->input_sync_bypass, 1u << (M6502_PIN_CLK1_IN - pio_get_gpio_base(pio_0)));
    hw_set_bits(&pio_1->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_1)));
    pio_sm_set_enabled(pio_1, smCycle, true);
    // The cycle SM's "parked" flag (pio_1 irq 0) is waited on by the push-wait, the I/O park and the
    // gated paths; with the cycle SM gone it would never be set. Force it set, permanently: nothing on
    // a 6512 clears it (the gated exec paths that do are never taken - see m6502LadderRead6512).
    pio_1->irq_force = (1u << 0);
    // Move the address SM and the read latch onto the gated clock.
    s_syncPin = M6502_PIN_CLK1_IN;
    m6502RetargetWaits(pio_0, offsetAddr, &m6502_addr_program, M6502_PIN_CLK2_IN, s_syncPin);
    M6502CPU_setAddrSetup(g_addrSetupCyc);                   // re-compose the delayed waits on the new pin
    pio_sm_set_enabled(pio_0, smLatch, false);
    pio_remove_program(pio_0, s_latchProg, offsetLatch);
    if (m6502LatchLoad(s_latchProg) != 0)
        debugf("CPU model: FAILED to reload the read latch on the gated clock\r\n");
    if (g_latch6512) M6502CPU_setLatchAge(g_latchAgeCyc); else M6502CPU_setLatchBelt(g_latchBelt);
    pio_sm_set_enabled(pio_0, smLatch, true);
    g_rdyClk = 1;
    debugf("CPU model: 6512 RDY-gated clock on CLK1_IN (GPIO%d): address SM + read latch sync to accepted cycles only (held cycles have no edge).\r\n", M6502_PIN_CLK1_IN);
}

// Write-drive order (dbgsh `wrorder rw|addr`): m6502_addr's wdrive is `set pins,0` (R/W low) THEN
// `mov pins,!x` (the write address), so for one PIO cycle the bus shows the PREVIOUS address with R/W
// low. A real 6502 changes both together. The Model B never minded (its order stays); a 6512 host
// whose I/O decode qualifies the write on the R/W edge would register a write to the old address and
// drop the real one - the Master's "a SHEILA write lands only when the cycle before it was at the same
// address" (Oct 11 2026). `addr` swaps the pair live: address first, R/W low one cycle later. The two
// slots are found by content in the assembled program; each only ever holds one of the two encodings.
volatile uint8_t g_wrAddrFirst = 0;
void M6502CPU_setWriteOrder(bool addrFirst)
{
    for (uint32_t i = 0; i + 1 < m6502_addr_program.length; i++)
        if (m6502_addr_program_instructions[i] == 0xE000u && m6502_addr_program_instructions[i + 1] == 0xA009u)
        {
            pio_0->instr_mem[offsetAddr + i]     = addrFirst ? 0xA009u : 0xE000u;
            pio_0->instr_mem[offsetAddr + i + 1] = addrFirst ? 0xE000u : 0xA009u;
        }
    g_wrAddrFirst = addrFirst ? 1 : 0;
}

// First-rung poll delay (dbgsh `rungdelay <0-31>`): m6502_addr's first `jmp !osre, dispatch [12]`. The
// delay applies even when the jump is taken, so a word already waiting is driven ~17 cycles (~50ns)
// after the copy's fall - the 6502's proven drive point, kept. A 6512 host (MASTER) wants the address,
// R/W and write data as early in the low as a CMOS part puts them: with [0] the drive lands ~5 cycles
// after the fall, R/W a cycle later, and the data SM has the next write's byte on the pins by ~+45ns -
// which is what made the SECOND of two back-to-back writes (JSR's PCL push) land correctly on the Master
// (Oct 12 2026: PCL bytes captured mid-slew with the late drive). Only slot 3 is touched; the ladder
// width patch (setLadderRungs) owns slots 4-6.
volatile uint32_t g_rung1Delay = 12;
void M6502CPU_setRung1Delay(uint32_t d)
{
    if (d > 31) d = 31;
    if (g_fetchSyncBits && d > 7) d = 7;                 // side-set leaves a 3-bit delay field
    pio_0->instr_mem[offsetAddr + 3u] = (uint16_t) (0x00E0u | (d << 8) | ((offsetAddr + m6502_addr_offset_dispatch) & 0x1Fu));
    g_rung1Delay = d;
}

// Read-latch "belt" (dbgsh `latchbelt on|off`): m6502_latch's slot 1, `wait 0 gpio CLK2_IN` between the
// irq-4 arm and `wait 1 gpio` - "settle to the drive's own low", a 6502-mode safeguard. In 6512 mode
// the copy's rise is placed early in the low (phi2rise) and the drive lands ~27-33ns after the fall:
// if the belt executes after the copy has already risen it blocks until the NEXT fall and the capture
// becomes the following cycle's data (Master, Oct 12 2026: VIA reads returning FF/impossible values,
// m6502LatchDrain the top pcprof bin at 33%). Off = slot 1 is a nop: `wait 1 gpio` then passes whether
// the copy has risen or not and the spin still samples at THIS cycle's fall. 6502 keeps the belt.
volatile uint8_t g_latchBelt = 1;
void M6502CPU_setLatchBelt(bool on)
{
    if (g_latch6512)
        return;                                                     // the 6512 latch has no belt slot.
    pio_0->instr_mem[offsetLatch + 1u] = on ? (uint16_t) (0x2000u | s_syncPin) : 0xA042u;   // wait 0 gpio,<sync>  |  mov y,y (nop)
    g_latchBelt = on ? 1 : 0;
}

// MOS 6510 (PICO6510 board, Commodore 64). The bus engine is the 6502's, unchanged; what differs is
// the pins around it:
//   - PHI2 is generated from PHI0 like a 6502, but on ONE pin, GPIO29 (m6502_clock_6510). The bus SMs
//     already synchronise on GPIO29 (CLK2_IN), so on this board they see the phase we generate before
//     the buffer instead of its return from the socket - no program changes.
//   - No PHI1, SYNC or S.O.: the address and cycle SMs' SET group shrinks to R/W alone (count 1), so the
//     `set pins` words that carry SYNC (the engine's 0xE003 included) can only ever move R/W; m6502_so
//     is unloaded and its flag cleared (GPIO30 is the cassette-sense input P4 here).
//   - The cycle SM's raw waits move from CLK2 (GPIO32, P3 on this board) to GPIO29, as on a 6512.
//   - GPIO25/26/28/30/31/32 become the on-chip I/O port (M6502CPU_port6510Init), and GPIO28 is never
//     read as DBE (M6502CPU_busReleased).
// None of the 6512 programs (rdyclk, latch_6512, fly, early, park) are loaded.
static void m6502Apply6510(t_M6502CPU *cpu)
{
    debugf("CPU model: MOS 6510 (NMOS core) - PHI2 generated from PHI0 on GPIO%d, on-chip I/O port P0-P5 at $0000/$0001.\r\n",
           M6502_PIN_CLK2_IN);

    // PHI2-only generator in place of the 6502's two-phase program (7 of the 9 slots it frees).
    pio_remove_program(pio_2, &m6502_clock_6502_program, offsetClock);
    if (!pio_can_add_program(pio_2, &m6502_clock_6510_program))
    {
        debugf("CPU model: no PIO 2 room for m6502_clock_6510 - PHI2 will NOT run!\r\n");
        return;
    }
    offsetClock = pio_add_program(pio_2, &m6502_clock_6510_program);
    pio_sm_config cClock = m6502_clock_6510_program_get_default_config(offsetClock);
    sm_config_set_set_pins(&cClock, M6502_PIN_CLK2_IN, 1);  // GPIO29 = PHI2 out on this board.
    sm_config_set_jmp_pin(&cClock, M6502_PIN_CLK0);         // PHI0 in.
    sm_config_set_clkdiv(&cClock, 1.0f);
    pio_gpio_init(pio_2, M6502_PIN_CLK2_IN);
    gpio_set_function(M6502_PIN_CLK2_IN, PIO_FUNCSEL_NUM(pio_2, GPIO_FUNC_PIO2));
    gpio_set_input_enabled(M6502_PIN_CLK2_IN, true);        // the bus SMs on PIO 0/1 read it back.
    pio_sm_set_consecutive_pindirs(pio_2, smClock, M6502_PIN_CLK2_IN, 1, true);
    pio_sm_clear_fifos(pio_2, smClock);
    pio_sm_restart(pio_2, smClock);
    pio_sm_init(pio_2, smClock, offsetClock, &cClock);
    // Input synchronisers as in 6502 mode (not bypassed): the bus SMs keep the Model B's timing
    // relationship to the phase we generate.
    hw_clear_bits(&pio_2->input_sync_bypass, 1u << (M6502_PIN_CLK0 - pio_get_gpio_base(pio_2)));
    hw_clear_bits(&pio_0->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_0)));
    hw_clear_bits(&pio_1->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_1)));
    hw_clear_bits(&pio_2->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_2)));
    pio_sm_set_enabled(pio_2, smClock, true);

    // The cycle SM's raw waits on GPIO29 (index 13 in pio_1's window) - GPIO32 is P3 here.
    s_cycWaitHi   = 0x208D;                          // wait 1 gpio, 29
    s_cycWaitLo   = 0x200D;                          // wait 0 gpio, 29
    s_cycWaitLoD4 = 0x240D;                          // wait 0 gpio, 29 [4]

    // R/W alone in the SET group of both SMs that drive it (no SYNC pin on a 6510).
    pio_sm_set_enabled(pio_0, smAddr, false);
    pio_sm_set_set_pins(pio_0, smAddr, M6502_PIN_RNW, 1);
    pio_sm_set_enabled(pio_0, smAddr, true);
    pio_sm_set_enabled(pio_1, smCycle, false);
    pio_sm_set_set_pins(pio_1, smCycle, M6502_PIN_RNW, 1);
    pio_sm_set_enabled(pio_1, smCycle, true);

    // No S.O. pin: GPIO30 is P4 (cassette sense). Unload the SM so a pressed PLAY key is not an overflow.
    pio_sm_set_enabled(pio_1, smSo, false);
    pio_remove_program(pio_1, &m6502_so_program, offsetSo);
    pio_interrupt_clear(pio_1, 6);

    // Let PHI2 out onto the socket (~OE_CLK is still the PHI2 buffer enable on this board).
    gpio_put(M6502_PIN_OE_CLK, 0);
}

void M6502CPU_applyCpuModel(t_M6502CPU *cpu)
{
    bool is6512 = (cpu->_M6502.options & M6502_MODEL_MOS_6512) != 0;
    bool is6510 = (cpu->_M6502.options & M6502_MODEL_MOS_6510) != 0;
    {
        extern uint8_t g_m6502DisCmos;           // disassembler decodes the CMOS set too.
        g_m6502DisCmos = cpu->_M6502.cmos;
    }

    // Tri-state the PHI1/PHI2 output buffer before changing anything, so a mode switch can never
    // drive against a host that is already clocking the bus.
    gpio_put(M6502_PIN_OE_CLK, 1);
    pio_sm_set_enabled(pio_2, smClock, false);

    // SYNC (GPIO25) goes to the address SM's SET group now that the board is known (init_pio leaves it
    // a pulled-down input: on a PICO6510 it is P0). The SM parked it low at init.
    if (!is6510)
    {
        gpio_set_dir(M6502_PIN_SYNC, GPIO_OUT);
        pio_gpio_init(pio_0, M6502_PIN_SYNC);
        gpio_set_function(M6502_PIN_SYNC, PIO_FUNCSEL_NUM(pio_0, GPIO_FUNC_PIO0));
    }

    if (is6510)
    {
        m6502Apply6510(cpu);
    }
    else if (is6512)
    {
        debugf("CPU model: %s - PHI1/PHI2 supplied by the host (PHI2 in on pin 37); repeating PHI2 onto CLK2_IN.\r\n",
               cpu->_M6502.cmos ? "65C12 / 65SC12 (CMOS core)" : "MOS 6512 (NMOS core)");

        // CLK0 is the host's PHI2 input here (socket pin 37). The generator's CLK1/CLK2 outputs
        // go nowhere (U7 tri-stated), so make them inputs too.
        gpio_set_dir(M6502_PIN_CLK1, GPIO_IN);
        gpio_set_dir(M6502_PIN_CLK2, GPIO_IN);
        gpio_set_input_hysteresis_enabled(M6502_PIN_CLK0, true);   // pin 37 is a noisy input here (see clklock).
        // The cycle SM's raw waits must follow the host's PHI2 on CLK2_IN (index 13 in pio_1's window):
        // CLK2 is a dead input in this mode (see s_cycWaitHi).
        s_cycWaitHi   = 0x208D;                          // wait 1 gpio, 29 (CLK2_IN)
        s_cycWaitLo   = 0x200D;                          // wait 0 gpio, 29
        s_cycWaitLoD4 = 0x240D;                          // wait 0 gpio, 29 [4]
        // MASTER address timing (measured Oct 11 2026, Master 128 / 65SC12): the host captures the CPU
        // address ~35-45ns after its real PHI2 fall, so only an address driven within ~10ns of the
        // repeated fall is seen whole - a drive 4 PIO cycles later already loses the slower-falling
        // A3-A7 (memtest: 0x20 read 0x30's byte, SHEILA writes missed). addrsetup 0 gave 0/4096 and
        // ACCCON read back; the later ladder rungs (fall+50..200ns) would all lose the same race, so the
        // ladder is one rung here. Both are live knobs (dbgsh `addrsetup`, `buspipe rungs`); the 6502
        // path keeps its .pio values untouched.
        // The copy's fall follows the host's by ~12ns, so addrsetup 0 puts the address ~18ns after the
        // real fall; the Master captures it at ~35-45ns (memtest: 0/4096 at that point, errors from 4
        // PIO cycles later). Write order: the Master qualifies an I/O write off the R/W edge, so R/W
        // must not drop before the address changes (`wrorder addr`, Oct 11 2026).
        M6502CPU_setAddrSetup(0);
        M6502CPU_setLadderRungs(1);
        M6502CPU_setRung1Delay(0);
        M6502CPU_setWriteOrder(true);
        // Read latch: the standard one, belt ON - the only combination that has booted the Master's MOS to
        // its prompt (Oct 12 2026). Belt off regressed it (MOS died before the banner, VIA reads FF) and so
        // did the pre-fall m6502_latch_6512 (banner never written, VIA readbacks random at every latchage).
        // Both stay as live A/B knobs: dbgsh `latchbelt`, `latch6512`, `latchage`.
        // Read latch: the PRE-FALL variant. A 6522 holds its data only ~10ns after the PHI2 fall and the
        // standard latch samples ~20ns after the host's fall (copy lag + detect), so VIA reads caught the
        // bus decaying (FF, F2 with bits dropped - Oct 12 2026). The pre-fall latch pushes the sample taken
        // one pass back: latchage 6 = 16 cycles = ~48ns before the copy's fall = ~40ns before the host's.
        // RAM/ROM data is valid long before the fall, so nothing else moves. Knobs: `latch6512`, `latchage`.
        g_latchAgeCyc = 5;                                   // sample ~14 cycles (42ns) before the gated fall = ~33ns before the host's.
        M6502CPU_setLatch6512(true);
        g_dbgIoPark = 1;                                     // never leave the bus on a 1MHz register (when the I/O window is known).
        debugf("CPU model: 6512 bus timing - addrsetup 0, ladder 1 rung with no poll delay, write order ADDRESS then R/W.\r\n");

        pio_remove_program(pio_2, &m6502_clock_6502_program, offsetClock);
        if (cpu->hostClkHz > 100000u)
            s_hostPeriodNs = (uint32_t) (1000000000ull / cpu->hostClkHz);
        // phi2wired without the wire would park the clock SM on a silent line and freeze every bus SM
        // (a GUI tick with nothing fitted, Oct 11 2026). The boot measured the pin-39 return: if no
        // clock was there, ignore the setting and run the firmware copy instead.
        if (s_phi2Wired && g_phi2ReturnHz < 100000u)
        {
            debugf("CPU model: phi2wired is set but the pin-39 return carries no clock (%lu Hz) - no link fitted; "
                   "IGNORING phi2wired and using the firmware PHI2 copy. Clear the setting.\r\n",
                   (unsigned long) g_phi2ReturnHz);
            s_phi2Wired = false;
        }
        if (s_phi2Wired)
        {
            // PHI2 is wired to the pin-39 return: CLK2_IN already carries the host's PHI2 with the
            // Model B's timing. Park the clock SM and leave the return line a plain input.
            debugf("CPU model: PHI2 wired to the pin-39 return (phi2wired) - no repeater, Model B timing.\r\n");
            gpio_set_function(M6502_PIN_CLK2_IN, GPIO_FUNC_SIO);
            gpio_set_dir(M6502_PIN_CLK2_IN, GPIO_IN);
            offsetClock = pio_add_program(pio_2, &m6502_clock_6512_park_program);
            pio_sm_config cClock = m6502_clock_6512_park_program_get_default_config(offsetClock);
            sm_config_set_clkdiv(&cClock, 1.0f);
            pio_sm_clear_fifos(pio_2, smClock);
            pio_sm_restart(pio_2, smClock);
            pio_sm_init(pio_2, smClock, offsetClock, &cClock);
        }
        else
        {
            // The firmware's copy of the host's PHI2 on the pin-39 return: the EARLY-RISE copy (default)
            // or the plain level repeater - see m6502Clock6512Load and M6502.pio.
            m6502Clock6512Load();
        if (s_dbeDriveCfg)
        {
            M6502CPU_setDbeDrive(true);
            debugf("CPU model: 6512 DBE node driven HIGH by the RP2350 (config dbedrive) - buffers stay enabled through PHI1.\r\n");
        }
        m6502RdyClockLoad();                                 // RDY-held cycles become edge-less for the bus SMs.
        m6502AddrSyncSideset();                              // SYNC high on opcode-fetch words (the Master's VDU/shadow steering).
        }

        // ~OE_CLK stays high — U7's clock half remains tri-stated for as long as we are a 6512.
    }
    else
    {
        debugf("CPU model: %s - PHI1/PHI2 generated from PHI0.\r\n", cpu->_M6502.cmos ? "65C02 (CMOS core)" : "MOS 6502 (NMOS core)");

        // Restore the generator's ownership of CLK1/CLK2 in case this is a re-selection away
        // from 6512, and give the PHI2 return line back to the socket pin (plain input).
        s_cycWaitHi   = 0x2090;                          // cycle SM waits back on CLK2 (6502 defaults).
        s_cycWaitLo   = 0x2010;
        s_cycWaitLoD4 = 0x2410;
        gpio_set_function(M6502_PIN_CLK2_IN, GPIO_FUNC_SIO);
        gpio_set_dir(M6502_PIN_CLK2_IN, GPIO_IN);
        hw_clear_bits(&pio_2->input_sync_bypass, 1u << (M6502_PIN_CLK0 - pio_get_gpio_base(pio_2)));
        hw_clear_bits(&pio_0->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_0)));
        hw_clear_bits(&pio_1->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_1)));
        hw_clear_bits(&pio_2->input_sync_bypass, 1u << (M6502_PIN_CLK2_IN - pio_get_gpio_base(pio_2)));
        gpio_set_dir(M6502_PIN_CLK1, GPIO_OUT);
        pio_gpio_init(pio_2, M6502_PIN_CLK1);
        gpio_set_function(M6502_PIN_CLK1, PIO_FUNCSEL_NUM(pio_2, GPIO_FUNC_PIO2));
        gpio_set_dir(M6502_PIN_CLK2, GPIO_OUT);
        pio_gpio_init(pio_2, M6502_PIN_CLK2);
        gpio_set_function(M6502_PIN_CLK2, PIO_FUNCSEL_NUM(pio_2, GPIO_FUNC_PIO2));
        pio_sm_set_consecutive_pindirs(pio_2, smClock, M6502_PIN_CLK1, 2, true);
        pio_sm_set_enabled(pio_2, smClock, true);

        // Let the generated phases out onto the socket.
        gpio_put(M6502_PIN_OE_CLK, 0);

        // A 6502 host has no DBE pin — socket pin 36 is unconnected there — so the drivers drive
        // all the time. R26's pull-up already leaves DBE high; record the same intent locally so
        // the bus-released stall never trips. The ESP32 asserts the matching override pin.
        cpu->dbeOverride = true;
    }

    // Arms (6510) or disarms the on-chip I/O port and its pins.
    M6502CPU_port6510Init(cpu);
}
#endif  // !BUILD_SIM

// True while the host has taken the bus: DBE low, and this persona is not overriding it. The
// buffers are already tri-stated in hardware at that point — this only tells the emulation to hold
// off, so it resumes in step with the host rather than part way through a transfer.
//
// cpu->dbeOverride mirrors what the ESP32 drives onto DBE_OVR; the RP2350 cannot read that pin, so
// the two are kept consistent by both being derived from the same persona configuration.
#ifndef BUILD_SIM
bool M6502CPU_busReleased(t_M6502CPU *cpu)
{
    // A 6510 has no DBE: GPIO28 is the port's P2 (CHAREN), and AEC (the C64's bus release) reaches no
    // GPIO - the VIC-II stops the CPU with RDY (BA) before it takes the bus, so the bus is always ours.
    if (cpu->_M6502.options & M6502_MODEL_MOS_6510)
        return (false);
    return !cpu->dbeOverride && !gpio_get(M6502_PIN_DBE);
}
#endif  // !BUILD_SIM

#ifdef INCLUDE_DBGSH
// Report the PIO state machine assignment to the debug shell. The offsets are only known once
// init_pio has loaded the programs, so the table is filled on each call rather than being static
// data — that also means a dump taken before init_pio shows offset 0 across the board, which is
// itself a useful signal during bring-up.
int M6502CPU_getPioMap(const t_M6502PioSm **map)
{
    static t_M6502PioSm pioMap[7];

    pioMap[0] = (t_M6502PioSm){"addr",  "drives A0-A15 onto the bus",              0, (uint8_t) smAddr,  (uint16_t) offsetAddr};
    pioMap[1] = (t_M6502PioSm){"data",  "drives/reads D0-D7",                      2, (uint8_t) smData,  (uint16_t) offsetData};
    pioMap[2] = (t_M6502PioSm){"cycle", "sequences a bus cycle, sets R/W + SYNC",  1, (uint8_t) smCycle, (uint16_t) offsetCycle};
    pioMap[3] = (t_M6502PioSm){"so",    "set-overflow (S.O.) input",               1, (uint8_t) smSo,    (uint16_t) offsetSo};
    pioMap[4] = (t_M6502PioSm){"irq",   "/IRQ detect",                             1, (uint8_t) smIrq,   (uint16_t) offsetIrq};
    pioMap[5] = (t_M6502PioSm){"nmi",   "/NMI detect",                             1, (uint8_t) smNmi,   (uint16_t) offsetNmi};
    pioMap[6] = (t_M6502PioSm){"clock", "generates PHI1/PHI2 from PHI0 (6502 only)", 2, (uint8_t) smClock, (uint16_t) offsetClock};

    *map = pioMap;
    return ((int) (sizeof(pioMap) / sizeof(pioMap[0])));
}
#endif

// Method to reset the M6502 CPU.
// This method is directly invoked to reset the M6502 Emulation or invoked via the hardware reset
// line going active low.
static void m6502PortReset(void);                       // MOS 6510 port (see MOS 6510 ON-CHIP I/O PORT below).

void M6502CPU_reset(t_M6502CPU *cpu)
{
    #ifdef DEBUG_PIO
    debugf("Resetting M6502\n");
    #endif
    m6502_reset(&cpu->_M6502);
    if (g_port6510)
        m6502PortReset();                                // 6510: /RES clears the port's DDR.
    #ifdef INCLUDE_DBGSH
    // Reset re-reads the vector and sets PC directly (e.g. to $D9CD on a BBC). Clear any armed
    // resume-skip so a breakpoint ON the reset-vector target is honoured rather than skipped.
    cpu->dbgBpSkipAddr = DBG_BP_NONE;
    #endif
}

// Give every configured driver its periodic slot. Called from the Core 1 emulation loop, so a poll
// handler must not block — it runs on the same core as the emulation.
void M6502CPU_pollDrivers(t_M6502CPU *cpu)
{
    for (int idx = 0; idx < cpu->_drivers.drvCount; idx++)
    {
        if (cpu->_drivers.driver[idx].pollPtr != NULL)
        {
            cpu->_drivers.driver[idx].pollPtr(cpu);
        }
    }
}

// Reset the host machine.
//
// resetHardware = true  : drive /RES low here and now. Only safe from the core that owns the bus.
// resetHardware = false : set forceReset so the Core 1 emulation loop performs the reset at its
//                         next slice boundary. This is the form Core 0 must use — it lets a web-GUI
//                         or debug-shell reset request reach the host without two cores driving the
//                         same pin.
//
// Unlike the Z80 side there is no PIO state machine watching /RES on the 6502 (the emulation loop
// polls the GPIO directly), so no state machine has to be disabled to stop it seeing our own pulse.
#ifndef BUILD_SIM
void M6502CPU_ForceHostResetActive(t_M6502CPU *cpu, bool resetHardware)
{
    if (!resetHardware)
    {
        cpu->forceReset = true;
        return;
    }

    // Drive /RES low. 250ms comfortably exceeds the 2-clock minimum any 6502-era machine's reset
    // circuitry expects, and matches the dwell used on the Z80 side.
    gpio_init(M6502_PIN_nRES);
    gpio_set_dir(M6502_PIN_nRES, GPIO_OUT);
    gpio_put(M6502_PIN_nRES, 0);
    sleep_ms(250);

    // Contention check: on some hosts /RES at the CPU socket is the OUTPUT of the machine's own reset
    // buffer/generator (power-on + reset-key circuit), which drives CPU *and* peripherals. If so, our
    // drive-low fights that buffer and loses — the socket line stays HIGH, so the motherboard (CRTC,
    // video, VIAs) never resets even though the emulated core does (M6502CPU_reset below sets PC from
    // the vector in software regardless). Read the pad input back while we hold it low: 1 == the line
    // did NOT go low == a reset driver is winning == we cannot reset this host from the CPU socket.
    {
        bool low = ((sio_hw->gpio_hi_in & (1u << (M6502_PIN_nRES - 32))) == 0);
        debugf("Reset: drove /RES low, socket reads %s%s\r\n",
               low ? "LOW (ok, host sees reset)" : "HIGH",
               low ? "" : " — a host reset buffer is overriding us; the motherboard will NOT reset from the CPU socket "
                          "(power-cycle or the host's own reset/BREAK is required).");
    }

    // Hand the pin back as a pulled-up input so the host, and the emulation loop's reset poll, own
    // it again.
    gpio_init(M6502_PIN_nRES);
    gpio_set_dir(M6502_PIN_nRES, GPIO_IN);
    gpio_pull_up(M6502_PIN_nRES);

    // The bus cycle in flight when reset was asserted was abandoned — drop anything left in the
    // FIFOs so the next cycle starts clean. (An earlier attempt to fully restart/re-park the bus SMs
    // here regressed the power-on banner — this runs at boot via cpu_init too — so keep it minimal.)
    for (uint sm = 0; sm < 4; sm++)
    {
        pio_sm_clear_fifos(pio_0, sm);
        pio_sm_clear_fifos(pio_1, sm);
    }
    g_latchDebt = 0;      // the latch RX was just cleared - forget any capture debt with it,
    g_burstLeft = 0;      // and any in-flight speculative burst bytes, or the next op's drain
    g_qBufLen   = 0;      // would block on words that no longer exist; harvested bytes too.

    M6502CPU_reset(cpu);
    cpu->forceReset = false;
}
#endif  // !BUILD_SIM

#ifndef BUILD_SIM
// Phase-0 pipeline harness (PIPELINE_REDESIGN.md). Runs ON CORE 1 at emulation pacing - the access
// rhythm that exposes pipeline corruption which memtest's uniform Core-0 loop provably cannot.
// Mixes the known killer patterns: sequential fetches across carry boundaries ($1FFF->$2000, 7
// address lines slewing), far-address read alternation, write->read interleave, and a real-code
// fetch/fetch/read/write/read rhythm. All in host RAM $1E00-$21FF + $3E00-$3EFF (the machine's OS
// state is trashed - reset the host after testing).
#define PT_PAT(a) ((uint8_t) ((((a) >> 8) ^ (a) ^ 0x5A) & 0xFF))
static uint8_t s_ptPat = 0;   // pattern id of the block currently executing (failure forensics).
static inline void m6502PipeTestCheck(t_M6502CPU *cpu, int *failIdx, uint32_t *errs,
                                      uint16_t a, uint8_t expect, uint8_t got)
{
    if (got != expect)
    {
        (*errs)++;
        if (*failIdx < 8)
        {
            // Transient-vs-persistent probe: re-read once VIA THE SERIALIZED PATH (ground truth,
            // independent of the fast path under test). A matching re-read (bit7 set) means the
            // failing read was a one-off bus capture fault with RAM intact; a mismatch means the
            // location itself holds wrong data (a corrupted WRITE, or a device/grid-level issue).
            uint8_t pw = g_dbgBusPipe; g_dbgBusPipe = 0;
            uint8_t rr = M6502CPU_readPhysicalMem(cpu, a);
            g_dbgBusPipe = pw;
            cpu->pipeTestFailPat[*failIdx] = (uint8_t) (s_ptPat | ((rr == expect) ? 0x80u : 0x00u));
            cpu->pipeTestFail[(*failIdx)++] = ((uint32_t) a << 16) | ((uint32_t) expect << 8) | got;
        }
    }
}

static void m6502PipeTest(t_M6502CPU *cpu)
{
    uint32_t iters = cpu->pipeTestReq;
    uint32_t errs = 0, ops = 0;
    int      failIdx = 0;
    uint8_t  d;
    uint8_t  pipeWas = g_dbgBusPipe;   // pattern 8 toggles the knob for slow-vs-fast compares.
    uint8_t  serveWas = g_dbgServe;    // pipetest verifies the BUS - shadow-serve would answer
    g_dbgServe = 0;                    // its readbacks from the shadow and mask real faults, and
                                       // its harness interleaving is not serve-audited. Bypass.

    cpu->pipeTestReq     = 0;
    cpu->pipeTestDone    = 0;
    cpu->pipeTestRunning = 1;
    uint16_t ptMask = cpu->pipeTestMask ? cpu->pipeTestMask : 0xFFFFu;  // bit n = run pattern n
    cpu->pipeTestMask = 0;                // (delta-debugging the failing ingredient combination).
    for (int k = 0; k < 8; k++)
    {
        cpu->pipeTestFail[k]    = 0;
        cpu->pipeTestFailPat[k] = 0;
    }

    // Seed the regions with an address-derived pattern (through the real write path).
    for (uint32_t a = 0x1E00; a < 0x2200; a++) { M6502CPU_writePhysicalMem(cpu, (uint16_t) a, PT_PAT(a)); ops++; }
    for (uint32_t a = 0x3E00; a < 0x3F00; a++) { M6502CPU_writePhysicalMem(cpu, (uint16_t) a, PT_PAT(a)); ops++; }

    for (uint32_t i = 0; i < iters; i++)
    {
        if (ptMask & (1u << 1))
        {
            // 1: sequential fetches across the $1FFF->$2000 carry boundary (the proven killer).
            s_ptPat = 1;
            for (uint16_t a = 0x1FF0; a < 0x2010; a++)
            {
                d = M6502CPU_fetchPhysicalMem(cpu, a); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, a, PT_PAT(a), d);
            }
        }
        if (ptMask & (1u << 2))
        {
            // 2: far-address read alternation (max simultaneous address-line slew).
            s_ptPat = 2;
            for (int k = 0; k < 16; k++)
            {
                uint16_t a = (k & 1) ? (uint16_t) (0x3E00 + k) : (uint16_t) (0x1E10 + k);
                d = M6502CPU_readPhysicalMem(cpu, a); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, a, PT_PAT(a), d);
            }
        }  // pattern 2
        if (ptMask & (1u << 3))
        {
            // 3: write->read interleave (stack-push rhythm, fire-and-forget write then immediate read).
            s_ptPat = 3;
            for (int k = 0; k < 8; k++)
            {
                // IN-THE-ACT forensics: snapshot the bus-engine state right after each write returns
                // (stream queued, SM mid-write) plus the write's C-side duration. On a lost write the
                // failing snapshot vs the previous GOOD one shows what the engine was doing
                // differently (SM PCs, irq flags, cycle TX depth, XIP-stall-stretched duration).
                static uint32_t okSnapA = 0, okSnapB = 0;
                uint16_t a = (uint16_t) (0x2100 + ((i + (uint32_t) k) & 0x3F));
                uint8_t  v = (uint8_t) (i ^ (uint32_t) k ^ 0xC3);
                uint32_t t0 = timer_hw->timerawl;
                M6502CPU_writePhysicalMem(cpu, a, v); ops++;
                uint32_t snapA = (pio_0->irq & 0xFFu) | ((pio_1->irq & 0xFFu) << 8) |
                                 ((pio_sm_get_pc(pio_1, smCycle) & 0xFFu) << 16) |
                                 ((pio_sm_get_pc(pio_0, smAddr) & 0xFFu) << 24);
                uint32_t snapB = ((pio_1->flevel >> (smCycle * 8)) & 0x0Fu) |
                                 (((pio_0->flevel >> (smAddr * 8)) & 0x0Fu) << 4) |
                                 (((pio_2->flevel >> (smData * 8)) & 0x0Fu) << 8) |
                                 (((timer_hw->timerawl - t0) & 0xFFFFu) << 16);
                d = M6502CPU_readPhysicalMem(cpu, a); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, a, v, d);
                if (d != v)
                    debugf("PT3 snap FAIL: addrPC=%lu cycPC=%lu irq0=%02lX irq1=%02lX cycTX=%lu aTX=%lu dTX=%lu wUs=%lu\r\n"
                           "PT3 snap GOOD: addrPC=%lu cycPC=%lu irq0=%02lX irq1=%02lX cycTX=%lu aTX=%lu dTX=%lu wUs=%lu\r\n",
                           (unsigned long) (snapA >> 24), (unsigned long) ((snapA >> 16) & 0xFF),
                           (unsigned long) (snapA & 0xFF), (unsigned long) ((snapA >> 8) & 0xFF),
                           (unsigned long) (snapB & 0x0F), (unsigned long) ((snapB >> 4) & 0x0F),
                           (unsigned long) ((snapB >> 8) & 0x0F), (unsigned long) (snapB >> 16),
                           (unsigned long) (okSnapA >> 24), (unsigned long) ((okSnapA >> 16) & 0xFF),
                           (unsigned long) (okSnapA & 0xFF), (unsigned long) ((okSnapA >> 8) & 0xFF),
                           (unsigned long) (okSnapB & 0x0F), (unsigned long) ((okSnapB >> 4) & 0x0F),
                           (unsigned long) ((okSnapB >> 8) & 0x0F), (unsigned long) (okSnapB >> 16));
                else
                {
                    okSnapA = snapA;
                    okSnapB = snapB;
                }
                if (d != v)
                {
                    // LOST-WRITE forensics (the failures hold the untouched SEED = the write never
                    // landed at its target). Hunt for WHERE it landed: slow-scan the whole working set
                    // (pattern 3's block + patterns 1/2's read regions - the single-bit scan found
                    // nothing, so the thief address is multi-bit away). A hit = an address whose
                    // content deviates from its expected value AND equals v (~1/256 coincidence per
                    // deviating address only, since conforming addresses are excluded).
                    uint8_t pw2 = g_dbgBusPipe; g_dbgBusPipe = 0;
                    debugf("PT3: write $%02X->$%04X lost (loc now $%02X); hunt:", v, a,
                           M6502CPU_readPhysicalMem(cpu, a));
                    static const uint16_t rgn[][2] = { {0x1E10, 0x1E30}, {0x1FF0, 0x2010},
                                                       {0x2100, 0x2140}, {0x3E00, 0x3E20} };
                    for (int r = 0; r < 4; r++)
                        for (uint16_t na = rgn[r][0]; na < rgn[r][1]; na++)
                        {
                            if (na == a)
                                continue;
                            uint8_t nv  = M6502CPU_readPhysicalMem(cpu, na);
                            uint8_t exp = PT_PAT(na);   // outside $2100-$213F the seed IS the expected
                            if (nv != exp && nv == v)   // content; inside, stale v's from earlier k's
                                debugf(" $%04X", na);   // are already filtered by the nv!=exp test.
                        }
                    debugf(" done\r\n");
                    g_dbgBusPipe = pw2;
                    if (cpu->pipeTestStop)
                    {
                        // LA-correlation mode: STOP DEAD. The failing write stays the LAST write to $a
                        // in the capture (no restore, no further traffic) - find it at the end of the
                        // rolling capture and compare its strobe/edges with an earlier good write.
                        debugf("PT3 STOP-ON-FAIL: $%02X->$%04X preserved as the final write - stop the LA now.\r\n", v, a);
                        goto ptDone;
                    }
                }
                M6502CPU_writePhysicalMem(cpu, a, PT_PAT(a)); ops++;      // restore the seed
            }
        }  // pattern 3
        if (ptMask & (1u << 4))
        {
            // 4: real-code rhythm: fetch, fetch, read, write, read - with carry-boundary data addresses.
            s_ptPat = 4;
            for (int k = 0; k < 8; k++)
            {
                uint16_t a = (uint16_t) (0x1E80 + k * 3);
                (void) M6502CPU_fetchPhysicalMem(cpu, a);
                uint8_t d1 = M6502CPU_fetchPhysicalMem(cpu, (uint16_t) (a + 1));
                uint8_t d2 = M6502CPU_readPhysicalMem(cpu, 0x205F);
                M6502CPU_writePhysicalMem(cpu, (uint16_t) (0x2180 + k), (uint8_t) (d1 ^ d2));
                uint8_t d3 = M6502CPU_readPhysicalMem(cpu, 0x2060);
                ops += 5;
                m6502PipeTestCheck(cpu, &failIdx, &errs, (uint16_t) (a + 1), PT_PAT(a + 1), d1);
                m6502PipeTestCheck(cpu, &failIdx, &errs, 0x205F, PT_PAT(0x205F), d2);
                m6502PipeTestCheck(cpu, &failIdx, &errs, 0x2060, PT_PAT(0x2060), d3);
            }
        }
        if (ptMask & (1u << 5))
        {
            // 5: stretched-I/O interleave. A 1MHz SHEILA read (T1C-L - slow path by the FC00-FEFF
            //    exclusion) STRETCHES the host clock, shifting the PHI2 grid the fast path rides;
            //    immediately-following fast RAM reads exercise the post-stretch grid. Real execution
            //    does this constantly (100Hz VIA polling) - the fixed-rhythm patterns above never do.
            s_ptPat = 5;
            for (int k = 0; k < 4; k++)
            {
                (void) M6502CPU_readPhysicalMem(cpu, 0xFE44);
                d = M6502CPU_readPhysicalMem(cpu, (uint16_t) (0x1EA0 + k)); ops += 2;
                m6502PipeTestCheck(cpu, &failIdx, &errs, (uint16_t) (0x1EA0 + k), PT_PAT(0x1EA0 + k), d);
                d = M6502CPU_readPhysicalMem(cpu, (uint16_t) (0x3EA0 + k)); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, (uint16_t) (0x3EA0 + k), PT_PAT(0x3EA0 + k), d);
            }
        }
        if (ptMask & (1u << 7))
        {
            // 7: stretched I/O WRITE then immediate fast reads - the FE30/FE4x write rhythm real OS
            //    code performs constantly (pattern 5 covered stretched READS only). $FE46 = T1 latch
            //    low: side-effect-free write target.
            s_ptPat = 7;
            for (int k = 0; k < 4; k++)
            {
                M6502CPU_writePhysicalMem(cpu, 0xFE46, (uint8_t) (0x30 + k));
                d = M6502CPU_readPhysicalMem(cpu, (uint16_t) (0x1EC0 + k)); ops += 2;
                m6502PipeTestCheck(cpu, &failIdx, &errs, (uint16_t) (0x1EC0 + k), PT_PAT(0x1EC0 + k), d);
                d = M6502CPU_readPhysicalMem(cpu, (uint16_t) (0x3EC0 + k)); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, (uint16_t) (0x3EC0 + k), PT_PAT(0x3EC0 + k), d);
            }
        }
        if (ptMask & (1u << 8))
        {
            // 8: slow-vs-fast CONSISTENCY sweep - the serialized path is ground truth, so ANY address
            //    (OS ROM and the vector page included) must read identically both ways; no seed region
            //    needed. Prefixed by 3 consecutive stack-page writes = the IRQ-entry push burst.
            s_ptPat = 8;
            if (pipeWas)
            {
                static uint32_t l2 = 0xBEE1u;
                for (int k = 0; k < 8; k++)
                {
                    l2 = (l2 >> 1) ^ ((0u - (l2 & 1u)) & 0xB400u);
                    M6502CPU_writePhysicalMem(cpu, (uint16_t) (0x0100 | (l2 & 0xFF)), (uint8_t) l2);
                    M6502CPU_writePhysicalMem(cpu, (uint16_t) (0x0100 | ((l2 >> 3) & 0xFF)), (uint8_t) (l2 >> 8));
                    M6502CPU_writePhysicalMem(cpu, (uint16_t) (0x0100 | ((l2 >> 6) & 0xFF)), (uint8_t) (l2 >> 4));
                    uint16_t a = (uint16_t) (0xC000 + (l2 & 0x3FFF));
                    if (a >= 0xFC00 && a < 0xFF00)
                        a = (uint16_t) (0xFF00 | (a & 0xFF));            // fold I/O into the vector page.
                    g_dbgBusPipe = 0;
                    uint8_t dslow = M6502CPU_readPhysicalMem(cpu, a);
                    g_dbgBusPipe = 1;
                    uint8_t dfast = M6502CPU_readPhysicalMem(cpu, a);
                    ops += 5;
                    m6502PipeTestCheck(cpu, &failIdx, &errs, a, dslow, dfast);
                }
                g_dbgBusPipe = pipeWas;
            }
        }
        if (ptMask & (1u << 9))
        {
            // 9: REAL-CORE interleave - the final authenticity ingredient. Seed a genuine 6502 program
            //    into test RAM and run the ACTUAL core on it: its own fetch/read/write dispatch,
            //    membank routing, SERVICE_REQUESTS, true emulation pacing. Then verify its work.
            //    Program at $2190:  LDA $1E20 / STA $21F0 / LDA $3E20 / STA $21F1 / JMP $2190
            s_ptPat = 9;
            {
                static const uint8_t prog[] = { 0xAD,0x20,0x1E, 0x8D,0xF0,0x21,
                                                0xAD,0x20,0x3E, 0x8D,0xF1,0x21, 0x4C,0x90,0x21 };
                for (uint32_t k = 0; k < sizeof(prog); k++)
                    M6502CPU_writePhysicalMem(cpu, (uint16_t) (0x2190 + k), prog[k]);

                t_M6502 saved = cpu->_M6502;            // run the core in a sandboxed register state.
                t_Mc8 (*savedLine)(void *) = cpu->_M6502.irqLine;
                cpu->_M6502.pc       = 0x2190;
                cpu->_M6502.halted   = 0;
                cpu->_M6502.f       |= 0x04;            // I set - no interrupt entries mid-test.
                cpu->_M6502.irqLevel = 0;
                cpu->_M6502.nmiEdge  = 0;
                cpu->_M6502.irqLine  = NULL;
                m6502_run(&cpu->_M6502, 600);           // ~35 loop passes of core-paced bus traffic.
                ops += 200;
                if (cpu->_M6502.halted)                 // a JAM here = the core fetched corrupt code.
                {
                    errs++;
                    if (failIdx < 8)
                    {
                        cpu->pipeTestFailPat[failIdx] = 9;
                        cpu->pipeTestFail[failIdx++] = ((uint32_t) cpu->_M6502.pc << 16) | 0x0202u;
                    }
                }
                d = M6502CPU_readPhysicalMem(cpu, 0x21F0); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, 0x21F0, PT_PAT(0x1E20), d);
                d = M6502CPU_readPhysicalMem(cpu, 0x21F1); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, 0x21F1, PT_PAT(0x3E20), d);
                cpu->_M6502 = saved;                    // restore core + sampler.
                cpu->_M6502.irqLine = savedLine;
                for (uint32_t k = 0; k < sizeof(prog); k++)     // reseed the program bytes + outputs.
                    M6502CPU_writePhysicalMem(cpu, (uint16_t) (0x2190 + k), PT_PAT(0x2190 + k));
                M6502CPU_writePhysicalMem(cpu, 0x21F0, PT_PAT(0x21F0));
                M6502CPU_writePhysicalMem(cpu, 0x21F1, PT_PAT(0x21F1));
                ops += (uint32_t) sizeof(prog) + 2;
            }
            // 6: phase-diverse spacing. LFSR-jittered busy delays sweep the issue point across the whole
            //    PHI2 cycle - a fixed test rhythm can idle in a lucky phase groove that real, varied
            //    instruction timing does not.
        }
        if (ptMask & (1u << 6))
        {
            s_ptPat = 6;
            {
                static uint32_t lfsr = 0xACE1u;
                for (int k = 0; k < 12; k++)
                {
                    lfsr = (lfsr >> 1) ^ ((0u - (lfsr & 1u)) & 0xB400u);
                    for (uint32_t w = lfsr & 0x7Fu; w; w--)
                        __asm volatile ("nop");
                    uint16_t a = (uint16_t) (0x1F00 + (lfsr & 0xFFu));
                    d = M6502CPU_readPhysicalMem(cpu, a); ops++;
                    m6502PipeTestCheck(cpu, &failIdx, &errs, a, PT_PAT(a), d);
                }
            }
        }  // pattern 6
        if (ptMask & (1u << 10))
        {
            // 10: STRETCHED-I/O READ interleave - the biggest remaining delta to live operation. The
            //     BBC clock-stretches every 1MHz-device access, displacing the PHI2 grid the ladder
            //     anchors to; the OS does this constantly (VIA polling) between RAM reads. FRED
            //     ($FC00, external 1MHz bus, unpopulated) gives a genuine stretched gated-path read
            //     with NO device side effects - the returned value is bus noise and is discarded.
            s_ptPat = 10;
            for (int k = 0; k < 6; k++)
            {
                d = M6502CPU_readPhysicalMem(cpu, (uint16_t) (0x1F40 + k)); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, (uint16_t) (0x1F40 + k), PT_PAT(0x1F40 + k), d);
                (void) M6502CPU_readPhysicalMem(cpu, 0xFC00); ops++;   // gated + clock-stretched.
                d = M6502CPU_readPhysicalMem(cpu, (uint16_t) (0x3E40 + k)); ops++;
                m6502PipeTestCheck(cpu, &failIdx, &errs, (uint16_t) (0x3E40 + k), PT_PAT(0x3E40 + k), d);
            }
        }  // pattern 10
    }

ptDone:
    cpu->pipeTestErrors  = errs;
    cpu->pipeTestOps     = ops;
    g_dbgServe = serveWas;
    cpu->pipeTestRunning = 0;
    cpu->pipeTestDone    = 1;
}
#endif  // !BUILD_SIM

// CPU entry point. Runs on Core 1 for the lifetime of the firmware: execute a fixed slice of 6502
// cycles, then service the external signals (Core 0 hold requests, hardware/software reset, driver
// polling). The slice length trades emulation throughput against how quickly those signals are
// noticed — it mirrors the Z80 side's T_STATES_PER_LOOP.
#ifdef BUILD_SIM
// Supplied by the simulator (sim/src/simcore.c). Declared here rather than by including a simulator
// header so the target build sees nothing at all.
extern bool simCore1ExitRequested(void);
#endif

// Set by Core 0 when service init (FSPI/ESP/OOB) completes; Core 1 holds the host in reset until
// then so the first OS boot cannot race Core 0's bring-up (cold power-on no-banner fix).
volatile uint8_t g_servicesReady = 0;

// /NMI edge-detector memory. Seeded from the live line at core start and re-seeded at every
// reset so a pre-existing LOW level never counts as an edge (see the delivery block in the loop).
static bool s_nmiPrev = false;

// PC-sampling profiler (dbgsh 'pcprof'): shared with the Z80 engine - pcprof.c; PCPROF_POLL() below.
#include "pcprof.h"

// PACED SLICE (see g_paceMul). The 1024-cycle slice runs as short chunks (g_paceChunk); after each,
// wait until real time reaches the moment those cycles are due at the chosen rate. TIMEBASE: the
// core's own DWT cycle counter (clk_sys ticks, ~3ns at 340MHz) - the 1us timer was too coarse for
// I/O placement: the MOS sound write holds the SN76489 /WE low for 16.5 cycles (8.25us) against the
// chip's 8us latch time, and 1us placement delivered 7-8us pulses (garbled tones on the Master
// persona, whose MOS runs from a virtual ROM so only the placement sets the pulse). The simulator
// keeps its 1us time. Arithmetic: 32-bit ticks (signed-difference compares) and a Q32 ticks-per-
// cycle factor; the cycle count since the base is renormalised every 2^20 cycles so the 64-bit
// product cannot overflow (170 ticks/cycle * 2^32 * 2^20 < 2^63). Falling more than 20ms behind
// (bus-bound code, a hold) rebases instead of sprinting to catch up. An interrupt the CPU would take
// ends the wait immediately, and the slice returns so the loop top delivers it.
#ifndef BUILD_SIM
#include <hardware/structs/m33.h>
#define PACE_NOW()   (m33_hw->dwt_cyccnt)
#else
#define PACE_NOW()   time_us_32()
#endif
extern volatile uint32_t g_m6502CycleCount;   // M6502.c retire counter (flushed per m6502_run).
static uint32_t s_paceT32   = 0;           // time base (ticks, wraps - compared by signed difference).
static uint32_t s_paceCyc32 = 0;           // cycles run since the base.
static uint64_t s_paceQ32   = 0;           // ticks per cycle, Q32.
static uint8_t  s_paceMulAt = 0;           // the multiplier s_paceQ32 was computed for.
static uint32_t s_paceChunkBase = 0;       // cpu->_M6502.cycles at the start of the running chunk.
static volatile uint8_t s_paceLive = 0;    // inside a paced chunk (paceSync is meaningful).
static uint32_t s_paceHzAt  = 0;
static uint32_t s_paceTpu   = 1;           // ticks per microsecond (wait accounting).
static uint32_t s_paceLate  = 20000;       // 20ms in ticks: behind by more = rebase.

static void m6502PaceRebase(t_M6502CPU *cpu)
{
    uint32_t hz = cpu->hostClkHz ? cpu->hostClkHz : 2000000u;
    #ifndef BUILD_SIM
    uint32_t tps = clock_get_hz(clk_sys);
    m33_hw->demcr    |= M33_DEMCR_TRCENA_BITS;           // this core's DWT (Core 1 runs the 6502).
    m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS;
    #else
    uint32_t tps = 1000000u;
    #endif
    if (g_paceMul != s_paceMulAt || hz != s_paceHzAt)
    {
        s_paceMulAt = g_paceMul;
        s_paceHzAt  = hz;
        s_paceQ32   = g_paceMul ? (((uint64_t) tps << 32) / ((uint64_t) hz * g_paceMul)) : 0;
        s_paceTpu   = (tps >= 1000000u) ? tps / 1000000u : 1u;
        s_paceLate  = tps / 50u;
    }
    s_paceT32   = PACE_NOW();
    s_paceCyc32 = 0;
}

static inline bool m6502PaceInterruptWaiting(t_M6502CPU *cpu)
{
    if (cpu->_M6502.nmiEdge)
        return (true);
    #ifndef BUILD_SIM
    uint32_t f = pio_1->irq;
    if (((f >> 4) & 1u) != (uint32_t) s_nmiPrev)
        return (true);                                       // a new /NMI edge (either way).
    if (!(cpu->_M6502.f & FLAG_I) && (((f >> 5) & 1u) || M6502_SOFTIRQ()))
        return (true);                                       // an IRQ the CPU would take now.
    #else
    if (!(cpu->_M6502.f & FLAG_I) && M6502_SOFTIRQ())
        return (true);
    #endif
    return (false);
}

// I/O PLACEMENT (paced modes): a chunk runs in a burst, so without this the accesses inside it reach
// the host compressed in time - a sound-chip write-enable pulse the OS times as ~8us lands in ~1us,
// timed I/O loops run fast. Waits until real time reaches the CURRENT emulated cycle position, so
// every I/O access happens when it would on the real machine (resolution: the instruction start -
// both /WE writes of a sound-chip write are the same instruction, so their spacing is exact).
// Bursting between I/O accesses is unchanged. No-op outside a paced chunk (max, PHYSICAL, boot-time
// captures, dbgsh).
void __not_in_flash_func(M6502CPU_paceSync)(t_M6502CPU *cpu)
{
    if (!s_paceLive)
        return;
    uint32_t pos = s_paceCyc32 + (uint32_t) (cpu->_M6502.cycles - s_paceChunkBase);
    uint32_t tck = (uint32_t) (((uint64_t) pos * s_paceQ32) >> 32);
    uint32_t due = s_paceT32 + tck;
    int32_t  ahead = (int32_t) (due - PACE_NOW());
    if (ahead <= 0)
    {
        // Behind real time: nothing to wait for. With a debt allowed the chunk end decides whether
        // to rebase; without one (g_paceNoDebt) this access IS the present - move the base up so it
        // and everything after it is placed from here (the chunk's cycle accounting is untouched).
        if (g_paceNoDebt)
            s_paceT32 = PACE_NOW() - tck;
        return;
    }
    if (ahead > (int32_t) s_paceLate)
        return;                                  // a stale base (the chunk end rebases).
    while ((int32_t) (due - PACE_NOW()) > 0)
        SIM_PACE_IDLE();
}

// noinline: LTO inlined it into M6502CPU_cpu (a FLASH function) - the paced wait then spun from XIP.
static void __attribute__((noinline)) __not_in_flash_func(m6502PacedSlice)(t_M6502CPU *cpu)
{
    if (g_paceMul != s_paceMulAt || s_paceQ32 == 0)
        m6502PaceRebase(cpu);
    for (uint32_t done = 0; done < M6502_CYCLES_PER_LOOP; )
    {
        uint32_t c0 = g_m6502CycleCount;
        s_paceChunkBase = (uint32_t) cpu->_M6502.cycles;
        s_paceLive      = 1;
        m6502_run(&cpu->_M6502, g_paceChunk);
        s_paceLive      = 0;
        uint32_t ran = g_m6502CycleCount - c0;
        if (ran == 0)
            ran = g_paceChunk;
        done        += ran;
        s_paceCyc32 += ran;
        uint32_t due = s_paceT32 + (uint32_t) (((uint64_t) s_paceCyc32 * s_paceQ32) >> 32);
        uint32_t now = PACE_NOW();
        int32_t  ahead = (int32_t) (due - now);
        if (ahead < -(int32_t) s_paceLate || (ahead < 0 && g_paceNoDebt))
        {
            s_paceT32   = now;                               // far behind (or no debt allowed): rebase, no sprint.
            s_paceCyc32 = 0;
            continue;
        }
        if (s_paceCyc32 > (1u << 20))
        {
            s_paceT32   = due;                               // keep the product small; same schedule.
            s_paceCyc32 = 0;
        }
        if (ahead > 0)
        {
            while ((int32_t) (due - PACE_NOW()) > 0)
            {
                if (m6502PaceInterruptWaiting(cpu))
                {
                    g_paceWaitUs += (uint32_t) (PACE_NOW() - now) / s_paceTpu;
                    return;                                  // the loop top delivers it.
                }
                tight_loop_contents();
            }
            g_paceWaitUs += (uint32_t) (PACE_NOW() - now) / s_paceTpu;
        }
    }
}

// LA WRITE-TEST: deterministic back-to-back write cadence for logic-analyser capture of the
// write envelope (address drive / R/W-low / strobe / data / R/W-restore / cadence). Runs on
// Core 1 (owns the bus). `wrtest [seconds] [mode]`: mode 0 = pure back-to-back writes to
// g_wrTestAddr, data alternating $55/$AA; mode 1 = write/read alternation (the 1-cycle-spacing
// coalescing case). Deterministic + identical across builds so legacy-vs-R2 traces compare
// directly. Serve is forced OFF during the test so every write drives the real bus.
volatile uint32_t g_wrTestReq  = 0;    // seconds to run (0 = idle)
volatile uint32_t g_wrTestMode = 0;
volatile uint16_t g_wrTestAddr = 0x2000;
static void m6502WriteTest(t_M6502CPU *cpu)
{
    uint32_t secs = g_wrTestReq; g_wrTestReq = 0;
    uint32_t mode = g_wrTestMode;
    uint8_t  saveServe = g_dbgServe; g_dbgServe = 0;   // force real bus writes/reads.
    uint64_t endUs = time_us_64() + (uint64_t) secs * 1000000ull;
    uint32_t i = 0;
    debugf("wrtest: %lus mode=%lu addr=$%04X - back-to-back %s\r\n",
           (unsigned long) secs, (unsigned long) mode, (unsigned) g_wrTestAddr,
           mode ? "write/read" : "writes");
    while (time_us_64() < endUs)
    {
        for (uint32_t k = 0; k < 20000u; k++)          // batch between time checks.
        {
            M6502CPU_writePhysicalMem(cpu, g_wrTestAddr, (i & 1) ? 0xAAu : 0x55u);
            if (mode)
                (void) M6502CPU_readPhysicalMem(cpu, g_wrTestAddr);
            i++;
        }
        watchdog_update();
    }
    g_dbgServe = saveServe;
    debugf("wrtest: done (%lu ops)\r\n", (unsigned long) i);
}

#ifndef BUILD_SIM
// RAM-resident hold park - see the hold block in M6502CPU_cpu. MUST stay free of any call that
// could fault back into flash while Core 0 has the XIP exited for a flash erase/program.
static void __not_in_flash_func(m6502HoldPark)(t_M6502CPU *cpu)
{
    __dsb();
    cpu->holdAck = true;
    while (cpu->hold == true)
        tight_loop_contents();
    cpu->holdAck = false;
}
#endif

void M6502CPU_cpu(t_M6502CPU *cpu)
{
    // Locals.
    int pollCnt = 0;
    int pollLimit = (int) ((0.250 * (double) (cpu->hostClkHz ? cpu->hostClkHz : 1000000)) / M6502_CYCLES_PER_LOOP);
    if (pollLimit < 1)
        pollLimit = 1;

    // Tell Core 0 the emulation core is configured and running. Core 0 waits on this FIFO word with
    // a timeout before it brings the ESP32 link up, so it must be pushed exactly once, and before
    // entering the loop below.
    multicore_fifo_push_blocking(1);

    // POWER-ON-RESET SUPERVISOR (see main.c g_servicesReady): hold the host in reset until Core 0
    // finishes its service init, so the FIRST OS boot never races ESP/FSPI bring-up (cold-boot
    // no-banner fix). /RES is already driven low by cpu_init above; the BBC just sees a longer,
    // clean power-on reset. 15s ceiling so a wedged Core 0 still lets the CPU start for debug.
    for (uint32_t waitMs = 0; !g_servicesReady && waitMs < 15000u; waitMs++)
        sleep_ms(1);

    debugf("6502 Core: running%s\r\n", g_servicesReady ? "" : " (services NOT ready - 15s ceiling hit)");

    // One-shot pre-run work (the BBC driver's ROM capture): the host is out of reset and idle. The
    // reset vector is fetched again afterwards so a captured OS image supplies it.
    if (g_preRunHook)
    {
        void (*hook)(t_M6502CPU *) = g_preRunHook;
        g_preRunHook = NULL;
        hook(cpu);
        M6502CPU_reset(cpu);
    }
    m6502PaceRebase(cpu);

    #ifndef BUILD_SIM
    s_nmiPrev = (GET_IRQ_STATE(pio_1, 4) != 0);   // pre-existing /NMI level is NOT an edge.
    #endif

    #ifdef INCLUDE_DBGSH
    cpu->dbgBpSkipAddr = DBG_BP_NONE;   // No resume-skip armed until a breakpoint is actually hit.
    #endif

    while (1)
    {
        #ifdef BUILD_SIM
        // A firmware reboot (watchdog_reboot()) restarts the core on silicon. In the simulator both
        // cores are ordinary threads, so this one has to be told to leave — see sim_rebootFirmware().
        // This is the only condition under which this function ever returns, and it exists solely to
        // end the Core 1 thread before the firmware main() is re-entered and launches a new one.
        if (simCore1ExitRequested())
            return;
        #endif

        // Core 0 wants exclusive use of the bus (physical memory access, debug shell, config
        // change). Acknowledge and idle until it releases us. The barrier flushes Core 1's write
        // buffer so everything the emulation has written is visible to Core 0 before holdAck is
        // seen — without it Core 0 can read stale emulation state.
        if (cpu->hold == true)
        {
            #ifdef BUILD_SIM
            __dsb();
            cpu->holdAck = true;
            while (cpu->hold == true)
            {
                // The reboot paths assert hold and wait for holdAck before resetting, so Core 1 is
                // normally parked HERE when the reboot arrives. Without this check it would spin on
                // hold for ever and the reboot would time out.
                if (simCore1ExitRequested())
                {
                    cpu->holdAck = false;
                    return;
                }
                tight_loop_contents();
            }
            cpu->holdAck = false;
            #else
            // Target: park in a RAM-RESIDENT spin (m6502HoldPark). Core 0 erases/programs flash
            // while Core 1 is held (config store, the BBC NV region) - during flash_range_* the
            // XIP is exited, so a flash-resident spin here would fetch-fault. The dedicated
            // __not_in_flash_func parker makes the hold guaranteed-safe rather than cache-lucky.
            m6502HoldPark(cpu);
            #endif
            m6502PaceRebase(cpu);                     // a hold is not time the CPU owes.
        }

        // Reset, either from the host (/RES low) or requested asynchronously by Core 0. A real 6502
        // is held in reset for as long as /RES is low and only then runs its 7-cycle reset sequence,
        // so reset the emulation once and spin until the pin releases. The previous implementation
        // re-reset (and logged) on every pass while the pin was low, which flooded the debug buffer
        // and made a held reset line indistinguishable from a hang.
        if (M6502_RESET_ASSERTED() || cpu->forceReset)
        {
            bool physicalReset = M6502_RESET_ASSERTED();

            debugf("6502 Core: %s reset (PC=%04X A=%02X X=%02X Y=%02X S=%02X)\r\n",
                   physicalReset ? "physical" : "software",
                   cpu->_M6502.pc, cpu->_M6502.a, cpu->_M6502.x, cpu->_M6502.y, cpu->_M6502.s);
            cpu->forceReset = false;
            if (g_hostResetHook)
                g_hostResetHook(cpu);                 // virtual devices on the reset line.
            devicesReset(cpu);                        // and the device netlist's chips.

            // Wait for /RES release with DEBOUNCE: the BREAK key bounces on BOTH edges (LA: v^v on
            // press, ^v^v^ on release). The old code reset the core at ASSERT time - vector-fetching
            // while the line still bounced and the motherboard reset chain was mid-flight - and then
            // re-entered on every release bounce, re-resetting the core just as the MOS began to run.
            // Result: the reboot after the FIRST BREAK press died (KIL) and only a second press, on a
            // settled machine, booted ("first BREAK ignored, second works"). Treat the line as
            // released only after 5ms continuously high, like the hardware reset chain does.
            {
                uint32_t stableSince = time_us_32();
                while (true)
                {
                    if (M6502_RESET_ASSERTED())
                        stableSince = time_us_32();
                    else if ((time_us_32() - stableSince) > 5000u)
                        break;
                    tight_loop_contents();
                }
            }

            // Real-6502 order: the reset sequence (vector fetch) runs AFTER /RES releases, on a
            // settled bus with the host's reset state (ROM-select latch etc.) established.
            M6502CPU_reset(cpu);
            s_nmiPrev = (GET_IRQ_STATE(pio_1, 4) != 0);   // reset clears pending NMI (real 6502);
                                                          // a still-low line needs a NEW edge.
            // The slice that spanned this reset covered the whole time /RES was held (a human
            // BREAK press is ~200ms) - re-arm the stall monitor so it is not scored as a SLOW
            // SLICE; those reports must mean real execution stalls only.
            M6502CPU_stallMonReset(cpu);
            m6502PaceRebase(cpu);
        }

        // Hold while the host has taken the bus: DBE low with the override off. U13A has already
        // tri-stated every buffered output in hardware, so this only stops the emulation running
        // cycles it could not drive — it resumes in step with the host rather than part way
        // through a transfer. On a 6502 persona the override is asserted and this never trips.
        while (M6502CPU_busReleased(cpu))
            tight_loop_contents();

        // Sub-millisecond virtual-device tick (cassette byte pacing etc.).
        if (g_fastTickHook)
            g_fastTickHook(cpu);
        if (devicesPresent())
            devicesPoll(cpu);                         // virtual devices with asynchronous work (serial, printer).

        // Give each driver its periodic poll slot (approximately every 250ms of host time).
        if (pollCnt++ > pollLimit)
        {
            pollCnt = 0;
            M6502CPU_pollDrivers(cpu);
            // Interrupt-edge summary - the per-edge callbacks only count (see M6502CPU_nmi).
            {
                static uint32_t nmiLast = 0, irqLast = 0, haltLast = 0;
                static uint64_t edgeRptUs = 0;
                uint64_t nowUs = time_us_64();
                if ((g_m6502NmiEdges != nmiLast || g_m6502HaltHits != haltLast) &&
                    (nowUs - edgeRptUs) >= 5000000ull)
                {
                    edgeRptUs = nowUs;
                    debugf("6502 edges: NMI +%lu (total %lu), IRQ +%lu, HALT +%lu\r\n",
                           (unsigned long) (g_m6502NmiEdges - nmiLast), (unsigned long) g_m6502NmiEdges,
                           (unsigned long) (g_m6502IrqEdges - irqLast),
                           (unsigned long) (g_m6502HaltHits - haltLast));
                    nmiLast = g_m6502NmiEdges; irqLast = g_m6502IrqEdges; haltLast = g_m6502HaltHits;
                }
            }
        }

        #ifndef BUILD_SIM
        // Phase-0 pipeline harness request from the debug shell (see m6502PipeTest above).
        if (cpu->pipeTestReq)
            m6502PipeTest(cpu);
        if (g_wrTestReq)
            m6502WriteTest(cpu);

        // Deliver the physical interrupt lines to the core — the missing link that left the BBC's
        // VIA holding /IRQ low forever while the emulation never noticed (dead keyboard and clock,
        // TIME frozen, OS derails waiting on interrupt side-effects). The m6502_irq/nmi PIO SMs
        // have watched the pins since init; nothing ever read their flags.
        //   /IRQ: LEVEL-triggered. Flag 5 is held while the line is low; refresh the core's level
        //   every pass — the core clears irqLevel when it takes the interrupt, and the VIA keeps
        //   the line asserted until serviced, so re-sampling implements the level semantics.
        // (IRQ is now sampled live per instruction via _M6502.irqLine — no latched copy to go stale.
        // The register display's irqLevel is refreshed here purely for visibility.)
        cpu->_M6502.irqLevel = (GET_IRQ_STATE(pio_1, 5) != 0) ? 1 : 0;
        //   /NMI: EDGE-triggered. Flag 4 is held while the line is low; fire one edge per
        //   assertion. s_nmiPrev is SEEDED from the real line at core start and on every reset:
        //   a line ALREADY LOW when we begin is a LEVEL, not an edge - a real 6502 fires only on
        //   a genuine high->low transition and clears pending NMI on reset. The old
        //   'static bool nmiPrev = false' fabricated an edge from the pre-existing level, so a
        //   cold power-on (FDC holds /NMI asserted from power-up, LA-proven) NMI'd into $0D00
        //   uninitialised RAM as the FIRST post-reset action = garbage = JAM = no-banner-until-
        //   BREAK. Warm BREAK never saw it because the OS has /NMI high by then.
        {
            bool nmiNow = (GET_IRQ_STATE(pio_1, 4) != 0);
            if (nmiNow && !s_nmiPrev)
            {
                if (g_m6502NmiPhysMask) g_m6502NmiMasked++;   // virtual device owns /NMI.
                else                    m6502_nmi(&cpu->_M6502);
            }
            s_nmiPrev = nmiNow;
        }
        #endif

        // Step the CPU, giving a break to check signals.
        #ifdef INCLUDE_DBGSH
        // When single-stepping, breakpoints are set, or trace recording is on, execute one
        // instruction at a time so the PC can be checked precisely and the trace entries are
        // accurate. When all three are inactive the flag test is the only overhead.
        if (cpu->dbgStepCount > 0 || cpu->dbgBpActive || cpu->dbgTraceEnabled)
        {
            // Breakpoint check BEFORE executing, so a breakpoint on the address PC was set to
            // DIRECTLY is honoured - the reset-vector target ($D9CD on a BBC), a 'set pc', or the
            // first instruction after a hold release - not only addresses arrived at by an executed
            // branch/jump. (The old check ran AFTER m6502_run and compared the post-execution PC, so
            // the instruction PC landed on was executed before the breakpoint could be seen.) The
            // one-shot dbgBpSkipAddr lets 'go' resume off a breakpoint: the instruction AT the
            // breakpoint runs once without re-triggering, then the skip clears so a later loop back to
            // the same address breaks again. Not done while single-stepping - the step counter parks.
            if (cpu->dbgBpActive && cpu->dbgStepCount == 0)
            {
                uint16_t bpPc = cpu->_M6502.pc;
                bool atBp = false;
                for (int bp = 0; bp < DBG_MAX_BP; bp++)
                {
                    if (cpu->dbgBpUsed[bp] && cpu->dbgBpAddr[bp] == bpPc)
                    {
                        atBp = true;
                        break;
                    }
                }
                if (atBp && cpu->dbgBpSkipAddr != bpPc)
                {
                    cpu->dbgBpHit      = true;
                    cpu->dbgBpHitAddr  = bpPc;
                    cpu->dbgBpSkipAddr = bpPc;       // Arm: the following 'go' executes past it once.
                    cpu->hold          = true;
                    continue;                        // Park WITHOUT executing the breakpoint instruction.
                }
                if (cpu->dbgBpSkipAddr == bpPc)
                    cpu->dbgBpSkipAddr = DBG_BP_NONE; // Consume the one-shot: we are resuming off it.
            }

            // Capture PC BEFORE execution — that is the address of the instruction being traced.
            uint16_t prePc = cpu->_M6502.pc;

            if (cpu->dbgStepCount > 0)
            {
                // Single-step: suppress interrupt processing so each step is exactly one
                // instruction and not an interrupt entry sequence. The 6502 has a level-sensitive
                // IRQ and an edge-latched NMI, so both have to be parked and restored.
                t_Mc8 savedIrq = cpu->_M6502.irqLevel;
                t_Mc8 savedNmi = cpu->_M6502.nmiEdge;
                t_Mc8 (*savedLine)(void *) = cpu->_M6502.irqLine;
                cpu->_M6502.irqLevel = 0;
                cpu->_M6502.nmiEdge = 0;
                cpu->_M6502.irqLine = NULL;      // park the live sampler too, or steps take IRQs.
                m6502_run(&cpu->_M6502, 1);
                cpu->_M6502.irqLevel = savedIrq;
                cpu->_M6502.nmiEdge = savedNmi;
                cpu->_M6502.irqLine = savedLine;
            }
            else
            {
                // Breakpoint/trace mode runs normally so interrupts still fire during 'go'.
                m6502_run(&cpu->_M6502, 1);
            }
            cpu->emulLoopCount++;
            PCPROF_POLL();

            // Trace: record the instruction that was just executed. prePc is its address,
            // g_dbgInstrBytes[0] the opcode captured by the fetch callback, and P the flags.
            if (cpu->dbgTraceEnabled)
            {
                uint8_t op = g_dbgInstrBytes[0];
                uint8_t f = cpu->_M6502.f;
                cpu->dbgTrace[cpu->dbgTraceHead] = ((uint32_t) prePc << 16) | ((uint32_t) op << 8) | f;
                cpu->dbgTraceHead = (cpu->dbgTraceHead + 1) % DBG_TRACE_SZ;
                cpu->dbgTraceCount++;

                // Corruption detection: re-read the opcode from physical memory and compare.
                // dbgVerifyEnabled checks every opcode (doubling bus traffic); otherwise only the
                // all-zeros and all-ones patterns, which are what a floating or stuck bus reads as.
                if (cpu->dbgVerifyEnabled || op == 0x00 || op == 0xFF)
                {
                    uint32_t mbp = cpu->_SRAM.membankPtr[prePc / MEMORY_BLOCK_SIZE];
                    if ((mbp >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
                    {
                        uint8_t verified = M6502CPU_readPhysicalMem(cpu, prePc);
                        if (verified != op)
                        {
                            cpu->dbgCorrupt[cpu->dbgCorruptHead] = ((uint32_t) prePc << 16) | ((uint32_t) op << 8) | verified;
                            cpu->dbgCorruptHead = (cpu->dbgCorruptHead + 1) % DBG_CORRUPT_SZ;
                            cpu->dbgCorruptCount++;
                        }
                    }
                }
            }

            // Single-step: decrement the counter and auto-hold when the run is complete.
            if (cpu->dbgStepCount > 0)
            {
                cpu->dbgStepCount--;
                if (cpu->dbgStepCount == 0)
                    cpu->hold = true;
            }
            // (Breakpoints are now checked BEFORE execution, at the top of this block.)
        }
        else
        #endif  // INCLUDE_DBGSH
        {
            // Run a slice of 6502 cycles. emulLoopCount is a plain 32-bit counter read by Core 0 to
            // derive the effective emulation speed for the INF payload — an aligned 32-bit read is
            // atomic on ARM, so no locking is needed.
            if (g_paceMul)
                m6502PacedSlice(cpu);                // paced: VIRTUAL real, or PHYSICAL locked.
            else
                m6502_run(&cpu->_M6502, M6502_CYCLES_PER_LOOP);
            cpu->emulLoopCount++;
            PCPROF_POLL();
        }
    }

    __builtin_unreachable();
}

// ---------------------------------------------------------------------------------------------------
// MOS 6510 ON-CHIP I/O PORT (cputype "6510", PICO6510 board / Commodore 64).
//
// $0000 is the data-direction register (1 = output), $0001 the data register. Six bits have pins,
// P0-P5 (C64: LORAM, HIRAM, CHAREN, cassette write, cassette sense, cassette motor); bits 6-7 exist
// in both registers but reach no pin. Core 1 drives the GPIOs directly - output values with
// gpio_put_masked, directions with gpio_set_dir_masked, DDR change last on a write so a pin never
// shows the old latch value as it turns round. Reads of $0001 return the latch for output bits, the
// pin for input bits P0-P5, and the latch for bits 6-7 (a real part lets an input P6/P7 fade towards
// 0 over a few hundred ms; nothing on a C64 depends on it). /RES clears the DDR (all inputs, the
// host's pull-ups then select the ROMs); the data latch keeps its value, as on silicon.
//
// The external bus cycle still runs, as on the real part: a read of $0000/$0001 drives the address with
// R/W high through the normal path (the value read is discarded), a write drives the address with R/W
// low. A real 6510 does NOT enable its data drivers for $0000/$0001, so the RAM underneath latches
// whatever the VIC-II left floating on the bus; the PIO write envelope always drives data, so here it
// carries the value written. The only visible difference is the RAM byte at $0000/$0001 as seen
// through the VIC (the "$00/$01 bleed" a few demos use) - noted in PICO6510_ANALYSIS.md.
//
// Where it hooks in: NOT in the inlined data-read/-write wrappers (they are expanded at ~135 sites
// inside m6502_run, and on-chip RAM has no room for a test at each). The port is tested in the
// out-of-line bus functions instead - M6502CPU_readPhysicalMem / writePhysicalMem (block 0 PHYSICAL,
// the normal case) and M6502CPU_readMem / writeMem (block 0 mapped to PSRAM RAM/ROM) - one compare of
// the address per call there, next to a bus cycle costing hundreds. The only inline route that could
// bypass them is the shadow serve, so $0000/$0001 are never filed in the shadow while the port is
// armed (m6502ShadowFill / m6502ShadowWrite). Not covered: VIRTUAL mode RAM (no 6510 persona arms it)
// and opcode/operand FETCHES from $0000/$0001 (code executing from the port registers). A membank tag
// was not used: block 0 is rebuilt by ~240 remap sites across the drivers and the tag would silently
// vanish on any of them (the VIRTUAL window needs M6502CPU_virtTag discipline for that reason).
// ---------------------------------------------------------------------------------------------------
static uint8_t       s_portDdr    = 0;          // DDR, 1 = output. Reset = 0.
static uint8_t       s_portData   = 0;          // data latch (8 bits; P6/P7 have no pins).
static const uint8_t s_portGpio[6] = { M6502_PIN_P0, M6502_PIN_P1, M6502_PIN_P2,
                                       M6502_PIN_P3, M6502_PIN_P4, M6502_PIN_P5 };

// Put the latch on the output bits and the DDR on the pin directions (values first).
static void m6502PortDrive(void)
{
    uint32_t mask = 0, val = 0, dir = 0;
    for (uint32_t i = 0; i < 6u; i++)
    {
        uint32_t pin = s_portGpio[i];
        if (pin < 32u)
        {
            mask |= 1u << pin;
            if (s_portData & (1u << i)) val |= 1u << pin;
            if (s_portDdr  & (1u << i)) dir |= 1u << pin;
        }
        else
            gpio_put(pin, (s_portData >> i) & 1u);
    }
    gpio_put_masked(mask, val);
    gpio_set_dir_masked(mask, dir);
    for (uint32_t i = 0; i < 6u; i++)
        if (s_portGpio[i] >= 32u)
            gpio_set_dir(s_portGpio[i], ((s_portDdr >> i) & 1u) != 0);
}

// The pin levels of P0-P5 as port bits 0-5.
static uint8_t m6502PortPins(void)
{
    uint32_t lo = gpio_get_all();
    uint8_t  p  = 0;
    for (uint32_t i = 0; i < 6u; i++)
    {
        uint32_t pin = s_portGpio[i];
        if ((pin < 32u) ? ((lo >> pin) & 1u) : gpio_get(pin))
            p |= (uint8_t) (1u << i);
    }
    return (p);
}

static inline uint8_t m6502PortValue(uint16_t address)
{
    if (address == 0)
        return (s_portDdr);
    return ((uint8_t) ((s_portData & s_portDdr) | (m6502PortPins() & ~s_portDdr & 0x3Fu) | (s_portData & ~s_portDdr & 0xC0u)));
}

// Data read of $0000/$0001 on a 6510, from M6502CPU_readPhysicalMem's entry (the board's, and the
// simulator's in bus6502_sim.c): run the bus cycle (the same function, re-entered with the guard set -
// address + R/W high on the bus as the real part does, the captured byte discarded), then answer from
// the port. Out of line: it is the rare branch.
uint8_t g_portBusCycle = 0;                     // 1 while the port's own bus cycle is in flight.
uint8_t __attribute__((noinline)) M6502CPU_port6510Read(t_M6502CPU *cpu, uint16_t address)
{
    g_portBusCycle = 1;
    (void) M6502CPU_readPhysicalMem(cpu, address);
    g_portBusCycle = 0;
    return (m6502PortValue(address));
}

// Data write of $0000/$0001 on a 6510, after the write's bus cycle has been issued: latch and drive.
void __attribute__((noinline)) M6502CPU_port6510Write(uint16_t address, uint8_t value)
{
    if (address == 0)
        s_portDdr = value;
    else
        s_portData = value;
    m6502PortDrive();
}

// /RES: the DDR clears, every port pin becomes an input.
static void m6502PortReset(void)
{
    s_portDdr = 0;
    m6502PortDrive();
}

// Arm or disarm the port from the configured model. Called by M6502CPU_applyCpuModel (the board's and
// the simulator's). Takes P0-P5 as plain SIO inputs with no pull: the host's pull-ups (C64: P0-P2, P4)
// and the level shifter define them, as they do for a real 6510 with its DDR clear.
void M6502CPU_port6510Init(t_M6502CPU *cpu)
{
    bool is6510 = (cpu->_M6502.options & M6502_MODEL_MOS_6510) != 0;
    if (is6510)
    {
        for (uint32_t i = 0; i < 6u; i++)
        {
            gpio_init(s_portGpio[i]);
            gpio_disable_pulls(s_portGpio[i]);
        }
        s_portDdr  = 0;
        s_portData = 0;
        m6502PortDrive();
    }
    g_port6510 = is6510 ? 1u : 0u;
}

// Debug-shell view: false when the model is not a 6510.
bool M6502CPU_port6510State(uint8_t *ddr, uint8_t *data, uint8_t *pins)
{
    if (!g_port6510)
        return (false);
    *ddr  = s_portDdr;
    *data = s_portData;
    *pins = m6502PortPins();
    return (true);
}

// Method to read a single byte from physical, internal or virtual memory/device.
// Please read the comments in M6502CPU.h to understand the concept of mapping 64K M6502 address and I/O space into
// 4MB PSRAM, Physical hardware on the motherboard and virtual device drivers.
// __noinline: the generic (non-physical) dispatch is the slow fallback - LTO must not copy its whole
// switch into every inlined access site of m6502_run (that cost ~50K of RAM when it happened).
uint8_t __attribute__((noinline)) __not_in_flash_func(M6502CPU_readMem)(t_M6502CPU *cpu, uint16_t addr, uint32_t membankptr)
{
    // Locals.
    uint16_t blockaddr = (addr & (MEMORY_BLOCK_SIZE - 1));
    uint32_t RAMaddr;
    uint8_t data = 0x00;

    RAMaddr = (membankptr & 0x7fffff);  // Isolate the RAM address.
    // The memioPtr/memPtr tables are keyed DIRECTLY by the 16-bit 6502 address. Deriving the key
    // from the entry's low bits (block|blockaddr) only worked for identity-mapped blocks: a
    // PSRAM-slot entry's low bits are a POOL OFFSET, and masking that produced spurious handler
    // hits (the BBC Master no-boot: every virtual MOS ROM read invoked the LYNNE handler = a
    // nested physical bus cycle per byte).
    switch (membankptr >> 24)           // Top 8 bits stores the memory type.
    {
    // Underlying is a physical device on the motherboard, probably RAM/ROM.
    case MEMBANK_TYPE_PHYSICAL:
    case MEMBANK_TYPE_PHYSICAL_VRAM:
    case MEMBANK_TYPE_PHYSICAL_HW:
        data = m6502Virt(addr) ? m6502VirtRead(addr) : M6502CPU_readPhysicalMem(cpu, addr);
        break;
    // Underlying is a space within the PSRAM allocated area (4MB).
    case MEMBANK_TYPE_ROM:
        // Virtual ROM: the on-chip page image (see ON-CHIP PAGE IMAGE) for a block-level entry. A
        // per-byte entry (a PTR block's - the OS vectors) differs byte to byte, so it reads PSRAM.
        #if M6502_FEAT_PAGEIMG
        if (cpu->_SRAM.membankPtr[addr / MEMORY_BLOCK_SIZE] == membankptr)
        {
            SIM_CHARGE_ACCESS();
            if (g_pageMbp[addr >> 8] == membankptr)
                return (m6502Shadow[addr]);
            return (m6502PageMiss(cpu, addr, membankptr));
        }
        #endif
        /* fall through */
    case MEMBANK_TYPE_RAM:
    case MEMBANK_TYPE_VRAM:
        data = cpu->_PSRAM->RAM[RAMaddr + blockaddr];
        SIM_CHARGE_ACCESS();

        // Execute any associated function with this location. The on-chip bitmap first: the table
        // is in PSRAM and nearly always empty here. Ignore returned data as it doesnt have meaning here.
        // INDEX BY THE 6502 ADDRESS - block|blockaddr equals addr only for identity-mapped blocks;
        // a PSRAM-slot entry's low bits are a POOL OFFSET, and masking that spuriously hit other
        // handlers (the Master no-boot: every virtual MOS read in $F000+ invoked the LYNNE handler
        // = a nested physical bus cycle per byte - the 680ms slow slices).
        if (M6502_MEMIO_TEST(addr) && cpu->_PSRAM->memioPtr[addr])
        {
            cpu->_PSRAM->memioPtr[addr](cpu, true, addr, 0);
        }
        break;
    // Underlying is provided by execution of a function which returns a byte.
    case MEMBANK_TYPE_FUNC:
        if (M6502_IOHOOK() && m6502InIo(addr))
        {
            // A virtual device in the I/O window times as the real one. The hook is muted for the
            // handler: one that forwards to the bus (BBC MMC's User VIA) must not charge it twice.
            void (*hook)(t_M6502CPU *, uint16_t, int) = g_ioAccessHook;
            hook(cpu, addr, -1);
            g_ioAccessHook = NULL;
            if (cpu->_PSRAM->memioPtr[addr])
                data = (uint8_t)(uintptr_t) cpu->_PSRAM->memioPtr[addr](cpu, true, addr, 0);
            g_ioAccessHook = hook;
        }
        else if (cpu->_PSRAM->memioPtr[addr])
        {
            // Handlers return the byte in the pointer value — same convention as Z80CPU.c.
            data = (uint8_t)(uintptr_t) cpu->_PSRAM->memioPtr[addr](cpu, true, addr, 0);
        }
        break;
    // Underlying is a pointer which re-indexes back into this function ultimately ending up in a Physical, internal RAM or virtual device.
    case MEMBANK_TYPE_PTR:
        // Recursion to follow the pointer to the actual RAM bank.
        data = M6502CPU_readMem(cpu, addr, cpu->_PSRAM->memPtr[addr]);
        break;
    }

    // MOS 6510 port with block 0 in PSRAM (a PHYSICAL block 0 is answered inside readPhysicalMem).
    if (M6502_FEAT_PORT6510 && M6502_PORT6510_WR(addr) &&
        !((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)))
        data = m6502PortValue(addr);

    // Return the byte deduced from resolution of the <Memory Type>.
    return (data);
}

// Method to write a single byte to physical, internal or virtual memory/device.
// The address is looked up in the membankPtr array and according to the <Memory type>, a write is performed
// to Physical, Internal RAM or a Virtual Function.
bool __attribute__((noinline)) __not_in_flash_func(M6502CPU_writeMem)(t_M6502CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t data)
{
    // Locals.
    const uint8_t wrData = data;                 // the CPU's byte (a FUNC handler may overwrite data).
    uint16_t blockaddr = (addr & (MEMORY_BLOCK_SIZE - 1));
    uint32_t RAMaddr;
    bool result = true;

    RAMaddr = (membankptr & 0x7fffff);  // Isolate the RAM address.
    // The memioPtr/memPtr tables are keyed DIRECTLY by the 16-bit 6502 address. Deriving the key
    // from the entry's low bits (block|blockaddr) only worked for identity-mapped blocks: a
    // PSRAM-slot entry's low bits are a POOL OFFSET, and masking that produced spurious handler
    // hits (the BBC Master no-boot: every virtual MOS ROM read invoked the LYNNE handler = a
    // nested physical bus cycle per byte).
    switch (membankptr >> 24)           // Top 8 bits stores the memory type.
    {
    // Underlying is a physical device on the motherboard, probably RAM/ROM.
    case MEMBANK_TYPE_PHYSICAL:
    case MEMBANK_TYPE_PHYSICAL_VRAM:
    case MEMBANK_TYPE_PHYSICAL_HW:
        if (m6502Virt(addr))
            m6502VirtWrite(cpu, addr, data);
        else
            result = M6502CPU_writePhysicalMem(cpu, addr, data);
        break;
    // Underlying is a space within the PSRAM allocated area (4MB).
    case MEMBANK_TYPE_RAM:
    case MEMBANK_TYPE_VRAM:
        cpu->_PSRAM->RAM[RAMaddr + blockaddr] = data;
        SIM_CHARGE_ACCESS();
        break;
    // Underlying resolves to ROM which isnt writable so take no action.
    case MEMBANK_TYPE_ROM:
        result = false;
        break;
    // Underlying is provided by execution of a function which returns a byte.
    case MEMBANK_TYPE_FUNC:
        void (*hook)(t_M6502CPU *, uint16_t, int) = (M6502_IOHOOK() && m6502InIo(addr)) ? M6502_IOHOOK() : NULL;
        if (hook)
        {
            hook(cpu, addr, data);      // see the read case: muted for the handler.
            g_ioAccessHook = NULL;
        }
        // Check if a handler function has been installed, call if exists otherwise do nothing.
        if (cpu->_PSRAM->memioPtr[addr])
        {
            // Handlers return the byte in the pointer value — same convention as Z80CPU.c.
            data = (uint8_t)(uintptr_t) cpu->_PSRAM->memioPtr[addr](cpu, false, addr, data);
        }
        else
        {
            result = false;
        }
        if (hook)
            g_ioAccessHook = hook;
        break;
    // Underlying is a pointer which re-indexes back into this function ultimately ending up in a Physical, internal RAM or virtual device.
    case MEMBANK_TYPE_PTR:
        // Recursion to follow the pointer to the actual RAM bank.
        result = M6502CPU_writeMem(cpu, addr, cpu->_PSRAM->memPtr[addr], data);
        break;
    }

    // MOS 6510 port with block 0 in PSRAM (a PHYSICAL block 0 latches inside writePhysicalMem).
    if (M6502_FEAT_PORT6510 && M6502_PORT6510_WR(addr) &&
        !((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW | MEMBANK_TYPE_PTR)))
        M6502CPU_port6510Write(addr, wrData);

    // Return success code.
    return (result);
}

// Callback from the M6502 Emulator to fetch an opcode from memory. If config indicates use hardware then call directly
// otherwise call the generic read method to decide where the opcode should be read from.
uint8_t __not_in_flash_func(M6502CPU_fetchOpcodeByte)(void *context, uint16_t address)
{
    // Locals.
    t_M6502CPU *cpu = (t_M6502CPU *) context;
    uint8_t data;

    // Check membank type, call physical reads direct. This is the ONLY path that runs the
    // SYNC-asserting bus cycle — see the note on M6502CPU_fetchByte below.
    uint32_t membankptr = cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE];
    g_fetchOpCalls++;
    #ifndef BUILD_SIM
    if (g_fetchEcho)
        m6502MosExecTrack(address);
    #endif
    if (m6502NonBusByte(cpu, address, membankptr, &data))
    {
        // VIRTUAL-mode RAM or an imaged ROM page: on-chip.
        g_fetchOpNonBus++;                               // (the fetch echo is per region transition: m6502MosExecTrack above)
    }
    else if ((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
    {
        g_fetchOpPhys++;
        data = M6502CPU_fetchPhysicalMem(cpu, address);
    }
    else
    {
        g_fetchOpReadMem++;
        data = M6502CPU_readMem(cpu, address, membankptr);
    }

    #ifdef INCLUDE_DBGSH
    g_dbgBusFetchAddr = (uint16_t) (sio_hw->gpio_in & 0xFFFF);

    // Start a new instruction capture — the debug shell reads these bytes back to show the
    // instruction that was just executed without re-running a bus cycle to fetch it.
    g_dbgInstrBytes[0] = data;
    g_dbgInstrLen = 1;
    #endif

    // BUSRQ/BUSACK State, INT, NMI? Inline single test for speed expanding if any IRQ is set.
    SERVICE_REQUESTS();

    return (data);
}

// Callback from the M6502 Emulator to fetch an operand byte belonging to the instruction currently
// being executed.
//
// NB: this deliberately uses the ordinary read cycle, NOT the SYNC-asserting fetch cycle. A real
// 6502 raises SYNC (pin 7) for exactly one cycle per instruction — the opcode fetch — and leaves it
// low for every operand byte. Both callbacks used to point at the SYNC-asserting path, so a 2- or
// 3-byte instruction pulsed SYNC two or three times. Anything on the host that decodes SYNC to
// identify instruction boundaries (single-step hardware, freezer cartridges, bus analysers) would
// have been misled by that.
uint8_t __not_in_flash_func(M6502CPU_fetchByte)(void *context, uint16_t address)
{
    // Locals.
    t_M6502CPU *cpu = (t_M6502CPU *) context;
    uint8_t data;

    // Check membank type, call physical reads direct.
    uint32_t membankptr = cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE];
    if (m6502NonBusByte(cpu, address, membankptr, &data))
    {
        // VIRTUAL-mode RAM or an imaged ROM page: on-chip.
    }
    else if ((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
    {
        data = M6502CPU_readPhysicalMem(cpu, address);
    }
    else
    {
        data = M6502CPU_readMem(cpu, address, membankptr);
    }

    #ifdef INCLUDE_DBGSH
    if (g_dbgInstrLen < 4)
        g_dbgInstrBytes[g_dbgInstrLen++] = data;
    #endif

    // B1b: request servicing runs ONCE PER INSTRUCTION at the opcode fetch (real 6502 samples
    // interrupts per instruction). Operand fetches skip the pio irq MMIO read + branch.

    return (data);
}

// Callback from the M6502 Emulator to read a byte from memory. If config indicates use hardware then call directly
// otherwise call the generic read method to decide where the byte should be read from.
// Interrupt-edge counters. These callbacks fire INSIDE the per-instruction service path - the
// deepest point of Core 1's stack - where a debugf (dbgCore1Push: 256-byte line buffer + printf
// frames) overflows the stack under a storm (the 2026-09-30 CMT crash). Count here; the Core 1
// loop reports changes from top-level stack depth.
volatile uint32_t g_m6502NmiEdges  = 0;
volatile uint32_t g_m6502IrqEdges  = 0;
volatile uint32_t g_m6502HaltHits  = 0;

void M6502CPU_nmi(void *context)
{
    (void) context;
    g_m6502NmiEdges++;
}

void M6502CPU_irq(void *context)
{
    (void) context;
    g_m6502IrqEdges++;
}

// HALT - CPU executes an undocumented HALT instruction.
void M6502CPU_halt(void *context, t_Mc8 state)
{
    (void) context; (void) state;
    g_m6502HaltHits++;
}

//-------------------------------------------------------------------------------------------------

//--------------------------------------------------------------------------------------------------------------------
// PHYSICAL (HARDWARE) Methods.
//
// These methods utilise GPIO's and PIO's to physically recreate the M6502 hardware cycles, reproducing the signals
// within the hardware.
//--------------------------------------------------------------------------------------------------------------------
//
// IRQ Usage
// ---------
//
// PIO 0
// 0 - PIO Set    -->     Func       = PIO indicates at beginning of cycle, clear to commence new address cycle.
//   - PIO        <--     Func Clear = Start new cycle. Push 16 bit direction, 16 bit address before clear.
// 1 - PIO Set    -->     Func       = PIO indicates at beginning of cycle, clear to commence new data write cycle.
//   - PIO        <--     Func Clear = Start new cycle. Push 8 bit direction, 8 bit data.
//                                     Wait for IRQ 0 to clear, push 8 bit direction. ie. Write 24bits to FIFO prior to clearing IRQ 1.
// 2 - PIO Set    -->     Func       = PIO data sm indicates waiting for RDY clear.
//   - PIO        <--     Func Clear = RDY loop cleared.
// 3 -
// 4 -
// 5 -
// 6 -
// 7 -
//
// PIO 1
// 0 - PIO Set    -->     Func       = PIO indicates at start of sequence just after PHI2 going low.
//   - PIO        <--     Func Clear = Start new cycle.
// 1 -
// 2 -
// 3 -
// 4 - PIO Clear  -->     Func       = PIO indicates no NMI interrupt or interrupt now cleared.
//   - PIO Set    -->     Func       = PIO indicates NMI interrupt occurred.
// 5 - PIO Clear  -->     Func       = PIO indicates no IRQ interrupt or interrupt now cleared.
//   - PIO Set    -->     Func       = PIO indicates IRQ interrupt occurred.
// 6 - PIO Clear  -->     Func       = PIO indicates S.O. (Set Overflow) is cleared.
//   - PIO Set    -->     Func       = PIO indicates S.O. set.
// 7 - PIO Set    -->     Func       = Indicate exit from exec loop.
//
// PIO 2
// 0 -
// 1 -
// 2 -
// 3 -
// 4 -
// 5 -
// 6 -
// 7 -

// Method to request the PIO state machine program to perform an M6502 Fetch Cycle
// and return a byte at the given 'addr' address.
// BUILD_SIM: pico6502sim has no PIO block - the equivalent bus transactions are issued against
// the simulated host in sim/src/bus6502_sim.c, which supplies the replacements below. This is a
// preprocessor-only split: with BUILD_SIM undefined the compiler sees byte-identical text, so the
// RP2350 firmware image is unaffected.
// Diagnostic tunable: extra PIO cycles inserted AFTER CLK2 falls and BEFORE the data bus is sampled
// (`in pins, 8`). 0 = the original behaviour - sample right at the falling edge, with no settle time.
// Raising it gives the '245 buffer, the level shifters and the motherboard bus capacitance time to
// settle before the latch, which is the fix for high-data-bit read corruption (e.g. $FFFC reading 0D
// instead of CD because D6/D7 have not finished rising when the edge-aligned sample fires). Kept live
// so the threshold can be swept from the debug shell on the real board. Each unit is one cycle of the
// cycle state machine's PIO clock. Defined for all builds (the debug shell references it); only the
// hardware bus read path below actually inserts the delay.
// DEFAULT 4 (was 0): on the physical BBC bus, sampling the data lines with ZERO settle after the cycle
// gate read a stale/half-settled bus on ~34% of accesses (busverify: neighbour-byte swaps across all 8
// lines). Adding settle cycles collapsed it ~99% at settle=1-2 and fully clean on ROM at settle>=2 in
// BOTH sample phases; 4 gives margin for board-to-board level-shifter/bus-capacitance variation. Each
// unit is one cycle SM PIO clock (~6.7ns @150MHz). Live sweepable via `readsettle`; residual busverify
// hits after this are the live SHEILA I/O registers ($FExx), not read corruption.
volatile uint8_t g_dbgReadSettle = 4;

// Read sample PHASE (diagnostic, live from the debug shell). 0 = LOW/default: sample after PHI2 falls
// (the original edge-aligned behaviour). 1 = HIGH: sample DURING PHI2 high, `g_dbgReadSettle` PIO cycles
// after the rising edge the cycle SM's wait-state loop already synced to. The neighbour-byte-swap read
// corruption on the physical BBC bus points to sampling a RELEASED bus after the falling edge; HIGH phase
// lets the settle sweep walk the sample point across the active phase to find the window where the
// addressed device is actually driving. Defined for all builds (the debug shell references it); only the
// hardware bus read path below acts on it.
// WRITE strobe count. A real 6502 write is ONE cycle: R/W low across a single PHI2 high, the device
// latching at its fall (consecutive-looking long R/W-lows on a real trace are back-to-back write
// cycles, e.g. interrupt pushes). The 2-strobe envelope predates the address/phase fixes and double-
// writes I/O registers - kept selectable (`writestrobes 2`) for A/B until 1-strobe is proven on hw.
volatile uint8_t g_dbgWriteStrobes = 1;

// I/O address parking master switch (dbgsh `iopark on|off`). DEFAULT OFF: the necessity A/B on the
// BBC (2026-09-14) showed NO difference with parking off - TIME accuracy identical over 60s runs,
// and long Aviator + Elite sessions ran clean. Parking was introduced before the IRQ-delivery fixes
// and its original symptoms (dead keyboard, 16K banner) were fully explained by those. A real 6502
// does not park; the mechanism and this knob are retained purely as a diagnostic should a future
// host show side-effect-register disturbance from the bus holding its last address between ops.
volatile uint8_t g_dbgIoPark = 0;

// (g_dbgReadPhase lives in g_engSw[2]: 2 = transparent LATCH (default, 6502-faithful);
//  0 = post-fall sample; 1 = in-high sample (diagnostics) - see the ENGINE SWITCHES word.)

// Bus read-settle is a FIXED ~ns skew compensation (CLK2-sense vs incoming data through the '245 +
// level shifters), so its correct value in PIO CYCLES scales with the system clock. Recompute
// g_dbgReadSettle from the LIVE clock whenever it changes (config.json can raise the RP2350 core to
// 330MHz; at clkdiv=1.0 the bus SMs run at f_sys). The WRITE path needs no scaling: it is paced by
// PHI2 edges alone (2-clock PHI2-synced drive, release at the 2nd fall), so its timing is set by the
// host clock, not f_sys. See t_M6502CPU / g_dbgReadSettle.
#define M6502_READ_SETTLE_CYC 1u    // FIXED PIO cycles, NOT ns-scaled. Hardware sweep @330MHz (WITH the
                                    // address-setup fix in): settle 0-1 -> 2/4096 RAM errors, settle 4 ->
                                    // 16/4096. Sample as close to the PHI2 fall as the input sync allows:
                                    // on the BBC the video system takes the RAM bus AT the fall (a late
                                    // sample reads the CRTC's fetch - $20 MODE7 spaces were captured), and
                                    // ROM (not video-shared) is clean at every settle. The old "too early =
                                    // stale previous byte" hazard was the address-setup race, now fixed, so
                                    // tight-against-the-fall is safe. Tune live with 'readsettle'.
void M6502CPU_applyReadTiming(void)
{
    #ifndef BUILD_SIM
    g_dbgReadSettle = (uint8_t) M6502_READ_SETTLE_CYC;
    debugf("Bus read-settle: %u PIO cyc (fixed; tune live with 'readsettle')\r\n",
           (unsigned) M6502_READ_SETTLE_CYC);
    #endif
}

#ifndef BUILD_SIM
// Push `g_dbgReadSettle` PIO nops (mov y,y = 0xa042) into the cycle SM's exec stream as a settle delay.
// MUST use the blocking PUSH_INSTR_W: the cycle SM's TX FIFO is only 4 deep, and the sample tail
// (wait + nops + in) already pushes 3 entries at settle=0. A non-blocking push overflowed the FIFO for
// any settle >= 2, silently dropping the `in pins,8` so the RX FIFO never filled and readPhysicalMem
// spun forever (watchdog reset at ML:POLL_USB). Blocking waits for the SM to drain as CLK2 toggles;
// the per-nop timing is still set by the SM consuming them at the PIO clock, so the settle is unchanged.
// The delay field cannot carry this instead — the cycle program is `.side_set 2 opt`, leaving only 2
// delay bits (max 3), far short of the 0-31 range.
static inline void m6502PushReadSettle(void)
{
    for (uint8_t s = 0; s < g_dbgReadSettle; s++)
        PUSH_INSTR_W(pio_1, smCycle, 0xa042);
}

// Push the read sample gate for the current phase, then the settle nops. LOW phase (default): wait for
// PHI2 to fall (waitLowOpcode) — the original edge-aligned sample. HIGH phase: no wait — the cycle SM's
// wait-state loop has just synced on PHI2 high (its `wait 1 gpio` + `jmp pin`), so we are already early
// in the active phase; the settle nops then walk the sample point across PHI2-high toward the fall. All
// pushes are blocking (PUSH_INSTR_W) so the 4-deep cycle-SM TX FIFO cannot overflow.
static inline void m6502PushSampleGate(uint16_t waitLowOpcode)
{
    if (!g_dbgReadPhase)
        PUSH_INSTR_W(pio_1, smCycle, waitLowOpcode);
    m6502PushReadSettle();
}

    #ifndef BUILD_SIM
// Live /IRQ line sampler for the core (t_M6502.irqLine): the m6502_irq PIO SM holds pio_1 flag 5
// while the physical line is LOW. Called by m6502_run at every interrupt check, so the core sees
// the CURRENT line - not a slice-latched copy that can go stale (phantom-IRQ-through-invalid-vector
// on BREAK, see M6502.h).
t_Mc8 __not_in_flash_func(m6502IrqLinePoll)(void *context)
{
    // No MMIO: the fused opcode fetch's SERVICE_REQUESTS snapshotted pio_1->irq for this very
    // instruction - per-instruction /IRQ level sampling, exactly real-6502 semantics, for free.
    (void) context;
    return (uint8_t) (((g_irqFlagsCache >> 5) & 1u) | M6502_SOFTIRQ());
}
    #endif

// Pipelined-issue window check: true when we are still early enough in the PHI2 low following the
// previous sample fall that an immediately-driven address gets >=~280ns of setup before the next
// fall's sample. The systick down-counter gives cycle resolution; timerawl (1us) guards against the
// 24-bit counter aliasing across long gaps. Any doubt = slow path.
static inline bool m6502FastIssueOk(void)
{
    // NO C-side timing AT ALL (P1). The failure ladder that led here, each step instrument-condemned
    // by the non-blocking pipetest (Core 0 active): (1) C spin-to-high classifier - XIP/flash-
    // contention stalls between check and exec put the drive in the tail of the low = rare single-
    // stale-bit reads (~1/400k, $21F0 D5); (2) in-SM jmp-pin at the drive instant - phase ALONE is
    // insufficient, drives landing mid/late in the HIGH corrupted ~7% of reads (host address-grid
    // tearing). Safety depends on time-WITHIN-phase, so the decision is now structural: the free-
    // running ladder polls only inside the proven-safe early-low zone (see m6502_addr). This
    // function is reduced to the enable knob.
    return (g_dbgBusPipe != 0);
}

// Record the sample-fall reference the instant a data pop completes (the latch pushes AT the fall).
static inline void m6502MarkSampleFall(void)
{
    uint32_t cvr = systick_hw->cvr;
    // Pop-to-pop latency histogram (fast ops pop AT sample falls, so consecutive-pop deltas are
    // whole host cycles): the systick down-counter wraps at 24 bits - deltas beyond ~4 host
    // cycles land in bucket 3 regardless, which is all the resolution the hit-rate needs.
    uint32_t d = (g_lastSampleCvr - cvr) & 0x00FFFFFFu;
    uint32_t T = g_pipePeriodCyc;
    if (T)
        g_pipeHist[(d <= T + (T >> 2)) ? 0 : (d <= 2u * T + (T >> 2)) ? 1 :
                   (d <= 3u * T + (T >> 2)) ? 2 : 3]++;
    g_lastSampleCvr = cvr;
    g_lastSampleUs  = timer_hw->timerawl;
}

static inline void m6502LatchDrain(void);   // defined below; BurstFlush must drain debt first.

static inline void m6502BurstFlush(void)
{
    // HARVEST, don't discard: the in-flight bytes' capture words arrive AHEAD of whatever bus
    // op triggered this flush (RX order), so waiting for them costs nothing the caller wasn't
    // already going to pay - and the bytes then feed later fetches for free.
    if (g_burstLeft)
    {
        // With serve ON the harvest is redundant - the shadow already holds these bytes and the
        // next opcode serves from it - while the harvest WAIT (captures land 1/host-cycle, up to
        // ~2.5us for a deep burst) was the pure-class 4-8us tail (cpuprof-measured). Convert the
        // in-flight words to DEBT instead: same RX total (invariant preserved), drained lazily
        // and non-blocking by DebtEase - C never waits here again.
        if (g_dbgServe)
        {
            g_latchDebt = (uint8_t) (g_latchDebt + g_burstLeft);
            g_burstLeft = 0;
            return;
        }
        m6502LatchDrain();       // debt words precede the burst words in RX - consume them as
                                 // debt, NEVER as harvest (the v2.130 boot-JAM: a serve's debt
                                 // word harvested as the first burst byte = one-slot shift).
        g_qBufAddr = g_burstNext;
        g_qBufIdx  = 0;
        g_qBufLen  = 0;
        do
        {
            STALLED(3, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
            if (g_qBufLen < 8u)
                g_qBuf[g_qBufLen++] = (uint8_t) POP_FIFO(pio_0, smLatch);
            else
                (void) POP_FIFO(pio_0, smLatch);
            g_burstNext++;
        } while (--g_burstLeft);
    }
}

// Drain inherited latch debt (the unused halves of previous ops' capture pairs). Called AFTER a
// fast op pushes its own address, so the wait hides behind that op's bus time; RX FIFO order
// guarantees the debt words precede our own pair.
static inline void m6502LatchDrain(void)
{
    while (g_latchDebt)
    {
        STALLED(3, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
        (void) POP_FIFO(pio_0, smLatch);
        g_latchDebt--;
    }
}

// R2v3 SM-IDLE FENCE. Writes are fire-and-forget (no capture), so before any pio_sm_exec on the
// addr SM we must PROVE every queued write has dispatched - an exec that lands between a word's
// 'out x,16' and 'out exec,16' leaves the OSR half-consumed and the word stream is then skewed
// 16 bits permanently (jmp wdrive never executes again; every address is garbage - the exact
// M1_2 signature). The proof is a read echo: push a 1-byte read of the park address and consume
// its capture - FIFO order guarantees all earlier write words dispatched first. Costs one bus
// cycle, only on the gated/slow path, only when a write is actually outstanding.
static inline void m6502WriteSettle(t_M6502CPU *cpu)
{
    if (!g_wrInFlight)
        return;
    m6502LatchDrain();                            // debt words first: RX budget for our capture.
    m6502PushAddr(M6502_ADDR_RD(~(cpu->ioParkAddr), 0));
    STALLED(3, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
    (void) POP_FIFO(pio_0, smLatch);              // the echo: the SM is provably idle again.
    g_wrInFlight = 0;
}

// Opportunistic debt drain: pops only words ALREADY in RX (past falls) - never blocks.
static inline void m6502DebtEase(void)
{
    // Local copy: g_latchDebt is file-static and Core-1 only, so one load + one store replaces a
    // volatile read-modify-write per popped word (profiled ~7% of PHYSICAL Core-1 time at burst 3).
    uint32_t debt = g_latchDebt;
    if (debt == 0u)
        return;
    while (debt && !pio_sm_is_rx_fifo_empty(pio_0, smLatch))
    {
        (void) POP_FIFO(pio_0, smLatch);
        debt--;
    }
    g_latchDebt = (uint8_t) debt;
}

// Forensic state for the dbgsh `busstate` command: packs SM program counters and irq/fstat views so
// a wedged Core 1's bus engine can be diagnosed live from Core 0.
uint32_t m6502DbgSmState(uint32_t which)
{
    switch (which)
    {
        case 0:  return ((pio_0->irq & 0xFFu) << 24) | ((pio_sm_get_pc(pio_0, smAddr) & 0xFFu) << 16) |
                        ((pio_sm_get_pc(pio_2, smData) & 0xFFu) << 8) | (pio_sm_get_pc(pio_0, smLatch) & 0xFFu);
        case 1:  return ((pio_1->irq & 0xFFu) << 24) | (pio_sm_get_pc(pio_1, smCycle) & 0xFFu);
        case 2:  return pio_0->fstat;
        case 3:  return pio_1->fstat;
        default: return ((offsetAddr & 0xFFu) << 24) | ((offsetData & 0xFFu) << 16) |
                        ((offsetLatch & 0xFFu) << 8) | (offsetCycle & 0xFFu);
    }
}

// Live-patch the ladder width (dbgsh `buspipe rungs <1-4>`): rung slots beyond the requested count
// become plain jumps to the window-close, shrinking the polling span toward the pure fall+tADS
// drive point - rungs=1 is the serialized-IDENTICAL drive position with the 1-cycle sampling kept.
// Bisects "drive position within the low" against "the 1-cycle pairing itself" on the live machine.
// Each patched slot only ever holds one of two valid jump encodings, so an SM fetch that races the
// store executes either one safely.
void M6502CPU_setLadderRungs(uint32_t n)
{
    if (n < 1) n = 1;
    if (n > 4) n = 4;
    for (uint32_t i = 1; i <= 3; i++)
    {
        // Active: `jmp !osre, burst [delay]` (JMP op=000, condition 111=!OSRE in bits 7:5).
        // Disabled: unconditional jmp to the window-close instruction (ladder re-anchor).
        uint32_t d = g_ladderRungDelay ? g_ladderRungDelays[i] : 0u;
        uint16_t instr = (i < n)
            ? (uint16_t) (0x00E0u | (d << 8) | ((offsetAddr + m6502_addr_offset_dispatch) & 0x1Fu))
            : (uint16_t) ((offsetAddr + 7u) & 0x1Fu);   // disabled -> jmp start_addr (idle)
        pio_0->instr_mem[offsetAddr + 3u + i] = instr;  // R2v2: polls 1-3 at instrs 4-6.
    }
    g_ladderRungs = n;
}

// Live-patch the address-setup gap (dbgsh `addrsetup <0-31>`): every `wait 0 gpio CLK2_IN [N]` of
// m6502_addr (the fresh-fall anchor and the burst continuation) gets delay N - the PIO cycles between
// the detected PHI2 fall and the earliest address drive, i.e. our tADS. The .pio value [15] is the
// Model B's and remains the default. A 6512-type host (MASTER) captures the CPU address earlier in
// the low: on the Master our slower-falling A3-A7 lose that race (memtest: a read of 0x20 returns
// 0x30's byte, SHEILA writes miss), so a smaller gap is swept there. The instruction memory is
// write-only, so the slots are found in the assembled source array; each patched slot only ever
// holds a valid wait encoding, so an SM fetch racing the store executes either one safely.
void M6502CPU_setAddrSetup(uint32_t cyc)
{
    if (cyc > 31) cyc = 31;
    if (g_fetchSyncBits && cyc > 7) cyc = 7;             // side-set leaves a 3-bit delay field
    for (uint32_t i = 0; i < m6502_addr_program.length; i++)
        if ((m6502_addr_program_instructions[i] & 0xE0FFu) == (0x2000u | M6502_PIN_CLK2_IN))
            pio_0->instr_mem[offsetAddr + i] = (uint16_t) (0x2000u | s_syncPin | (cyc << 8));
    g_addrSetupCyc = cyc;
}

// After any I/O-page access, PARK the address bus on a side-effect-free ROM address. The addr SM
// otherwise HOLDS the last address between operations, so a held address on a SHEILA register means
// every intervening PHI2 high performs ANOTHER access of that register. Reads of IRA/T1CL/T2CL have
// interrupt-flag-CLEARING side effects, so a lingering address eats keyboard/timer events right as
// they arise - observed as: T1/IRQ never firing after boot (zero /IRQ edges, zero stretched cycles
// at the prompt), dead interactive keyboard while polled SHIFT/CTRL+BREAK works, and flaky
// VIA/CRTC-dependent init (intermittent 16K banner, corrupted video after soft reset). A real 6502
// changes its address EVERY cycle; parking bounds us to ONE extra access after each I/O op.
static inline void m6502ParkAddressAfterIO(t_M6502CPU *cpu, uint16_t addr)
{
    bool io;
    if (!g_dbgIoPark)
        return;
    if (cpu->ioParkFromConfig)
    {
        // Config-driven: park after accesses into any PHYSICALHW region of the persona's memory map.
        io = ((cpu->_SRAM.membankPtr[addr / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PHYSICAL_HW) != 0;
    }
    else
    {
        // TRANSITIONAL compiled-in default for config-less operation (the BBC's SHEILA/FRED/JIM
        // pages, where this behaviour was proven). Remove once personas declare their maps.
        io = m6502InIo(addr);
    }
    if (io)
    {
        // The previous operation MUST be fully complete before touching the addr SM. Writes return
        // with their cycle stream still in flight (only the NEXT op's pio_1-irq0 wait fences them),
        // so a park-after-I/O-write could exec-jmp the addr SM out of the write's own PENDING gated
        // drive: the write address then emerged a fall late and R/W asserted against the still-held
        // I/O address = phantom writes into SHEILA (screen corruption with iopark on + buspipe on).
        // The old irq0-handshake park was ordering-safe implicitly; this wait restores that fence.
        STALLED(2, WAIT_IRQ_SET(pio_1, 0));
        m6502BurstFlush();
        m6502LatchDrain();
        m6502WriteSettle(cpu);   // R2v3: no exec while a write word is in flight (OSR skew).
        // GATED drive of the park address (see m6502_addr): jump the SM to the handshake entry,
        // push once parked, release, and BLOCK until the drive strobe (irq4) confirms the park
        // address is actually out - returning while it was in flight would let the next op's
        // FIFO push race the ladder (the v1.960 one-op-late pipeline-shift class).
        pio_sm_exec(pio_0, smAddr, (uint16_t) (0x0000 + offsetAddr + m6502_addr_offset_addr_gated));
        STALLED(2, WAIT_IRQ_SET(pio_0, 0));
        m6502PushAddr(M6502_ADDR_RD(~(cpu->ioParkAddr), 0));
        CLEAR_IRQ(pio_0, 0);                                  // release: fresh-fall + tADS -> drive.
        g_latchDebt = 1;                                      // its capture word drains later.
    }
}

// PIPELINED opcode fetch (see M6502.h fetchIssue/fetchCollect). Issue: start the fetch on the bus
// WITHOUT blocking for the data - eligibility mirrors the fast-fetch gate; anything else (virtual
// membanks, I/O-page PC, pipeline off) is DEFERRED and collect performs the classic synchronous
// fetch. Collect: block for the data and perform the per-instruction duties the classic path does
// (debug capture, SERVICE_REQUESTS). The core's accounting and /IRQ sampling run between the two =
// hidden behind the bus cycle.
void __not_in_flash_func(m6502FetchIssueCb)(void *context, uint16_t address, uint8_t isOpcode)
{
    t_M6502CPU *cpu = (t_M6502CPU *) context;

    cpu->prefetchAddr     = address;
    cpu->prefetchIsOpcode = isOpcode;

    // HARVEST-BUFFER SERVE (5c): the byte was rescued into C when a bus op broke the stream -
    // no bus activity at all, the cheapest fetch that exists.
    if (g_qBufLen && address == g_qBufAddr)
    {
        cpu->prefetchFast = 2;
        STAT_INC(g_pipeFastCount);
        STAT_INC(g_clsStream);
        if (isOpcode)
            SERVICE_REQUESTS();
        return;
    }

    // STREAMED-OPERAND CONSUME: the byte is already in flight as part of the opcode's
    // speculative burst - ZERO MMIO, the whole point of Phase 5.
    if (!isOpcode && g_burstLeft && address == g_burstNext)
    {
        g_burstLeft--;
        g_burstNext++;
        STAT_INC(g_pipeFastCount);
        STAT_INC(g_clsStream);
        cpu->prefetchFast = 1;
        return;
    }

    // PHASE 5b - NEXT-OPCODE CONSUME (the prefetch queue): in sequential flow the queue has
    // already fetched the next opcode too (a 1-byte instruction leaves its successor's opcode
    // AND first operand in flight). Consume instead of flush+reissue, and TOP UP the stream so
    // straight-line code fetches continuously at the grid rate with no C in the loop at all.
    if (isOpcode && g_burstLeft && address == g_burstNext)
    {
        g_burstLeft--;
        g_burstNext++;
        STAT_INC(g_pipeFastCount);
        STAT_INC(g_clsStream);
        cpu->prefetchFast = 1;
        // Top-up: keep ~g_burstSpec bytes streaming ahead so the next opcode is already in
        // flight. Outstanding bounded to <=7 (RX now 8-deep via FJOIN; a full RX across two
        // burst strobes would merge them and lose a capture); only onto a CLEAN queue (debt
        // pending means the stream is about to break anyway).
        uint32_t spec = g_burstSpec ? g_burstSpec : 1u;
        if (g_burstLeft <= M6502_TOPUPAT && g_latchDebt == 0u && spec > 1u &&
            g_dbgBusPipe && g_dbgPipeFetch && g_dbgReadPhase == 2)
        {
            uint16_t tp = (uint16_t) (g_burstNext + g_burstLeft);
            uint32_t add = spec - 1u;                        // count-1 of the top-up burst
            m6502DebtEase();                                 // debt shares RX headroom too.
            if ((uint32_t) g_burstLeft + 1u + add + g_latchDebt > M6502_RXCAP)
                add = (M6502_RXCAP >= (uint32_t) g_burstLeft + 1u + g_latchDebt)
                      ? (M6502_RXCAP - g_burstLeft - 1u - g_latchDebt) : 0u;
            uint16_t last = (uint16_t) (tp + add);
            if (add && !m6502SpanHitsIo(tp, last) && !m6502SpanHitsSlow(tp, last) && last >= tp &&
                ((cpu->_SRAM.membankPtr[last / MEMORY_BLOCK_SIZE] >> 24) &
                 (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)) != 0)
            {
                m6502PushAddr(M6502_ADDR_RD(~tp, add));
                g_burstLeft = (uint8_t) (g_burstLeft + add + 1u);
            }
        }
        SERVICE_REQUESTS();      // per-instruction duties, same as the push path.
        return;
    }
    if (isOpcode)                // classify WHY this opcode missed the free stream (Stage A aim):
    {
        if (m6502InIo(address) ||
            ((cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE] >> 24) &
             (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)) == 0)
            STAT_INC(g_missIo);
        else if (g_burstLeft || g_qBufLen)   // something WAS prefetched but addr didn't match =
            STAT_INC(g_missBranch);                  // control-flow target (branch/jump/call/return).
        else
            STAT_INC(g_missEmpty);                   // stream fully dry - nothing was prefetched ahead.
    }
    m6502BurstFlush();           // any unconsumed speculative bytes become drainable debt.

    uint32_t membankptr = cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE];
    if (((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)) != 0 &&
        !m6502Virt(address) &&                   // VIRTUAL RAM is not on the bus: classic path.
        g_dbgBusPipe && g_dbgPipeFetch && g_dbgReadPhase == 2 &&
        !m6502InIo(address) && !m6502SlowBlk(address))
    {
        // Turnaround forensics: systick delta from the previous POP (down-counter).
        uint32_t d = (g_lastSampleCvr - systick_hw->cvr) & 0x00FFFFFFu;
        g_pushHist[(d <= 68u) ? 0 : (d <= 102u) ? 1 : (d <= 170u) ? 2 : 3]++;
        if (d < g_pushMinCyc)
            g_pushMinCyc = d;

        if (g_latchDebt)
            m6502LatchDrain();   // RX must have room for the whole burst: a latch stalled on a
                                 // full RX across consecutive strobes would MERGE them (level
                                 // flags) and lose a capture. Debt words arrived long ago -
                                 // this is 1-3 quick pops.

        g_qBufLen = 0;           // any leftover harvest is from a departed stream - stale.
        // OPCODE fetches go out as a SPECULATIVE 3-BYTE BURST (pc, pc+1, pc+2): the opcode
        // costs the usual 2 cycles, the operands then stream at 1 CYCLE EACH on the grid with
        // no C in the loop. Guard: all 3 bytes must be physical non-I/O (the real 6502 always
        // dummy-fetches pc+1; our pc+2 is one further sequential RAM/ROM read - side-effect
        // free); near the I/O window or a physical/virtual membank boundary, degrade to 1.
        // Speculative depth g_burstSpec bytes: opcode + up to (spec-1) look-ahead. The last byte
        // must stay physical non-I/O (real 6502 dummy-fetches pc+1; further sequential RAM/ROM
        // reads are side-effect free). Degrade to 1 near the I/O window / a non-physical span.
        uint32_t burstN = 0;
        if (isOpcode)
        {
            uint32_t want = (g_burstSpec ? g_burstSpec : 1u) - 1u;   // count-1
            m6502DebtEase();                                         // debt shares the RX with
            if (want + g_latchDebt > M6502_RXB)                      // burst captures - clamp.
                want = (M6502_RXB > g_latchDebt) ? (M6502_RXB - g_latchDebt) : 0u;
            uint16_t last = (uint16_t) (address + want);
            // Speculate only when the I/O window is KNOWN (vanilla-disabled = none), the span
            // neither wraps nor overlaps I/O, and its last byte is real physical memory.
            if (m6502IoKnown() && !m6502SpanHitsIo(address, last) && !m6502SpanHitsSlow(address, last) && last >= address &&
                ((cpu->_SRAM.membankPtr[last / MEMORY_BLOCK_SIZE] >> 24) &
                 (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)) != 0)
                burstN = want;
        }
        m6502PushAddr(M6502_ADDR_FETCH(~address, burstN));
        STAT_INC(g_clsFetch);
        g_burstLeft = (uint8_t) burstN;
        g_burstNext = (uint16_t) (address + 1u);
        STAT_INC(g_pipeFastCount);
        cpu->prefetchFast = 1;
    }
    else
        cpu->prefetchFast = 0;
    if (isOpcode)
        SERVICE_REQUESTS();      // per-instruction duties AFTER the push - the bus hides them.
}

// FUSED OPERAND FETCH (target-only; M6502.c fetch8 calls this DIRECTLY instead of the
// fetchIssue+fetchCollect callback pair - one direct call, no prefetch bookkeeping). Semantics
// mirror the issueCb operand branches + collectCb exactly; anything non-trivial (I/O, gated,
// cold shadow, broken stream) falls back to the classic pair, correct by construction.
// Round 7 FAST/SLOW SPLIT. The wrapper below holds ONLY the stream-hit (~10 instructions);
// with LTO it inlines into m6502_run at every operand site, removing the call round-trip from
// the hottest path in the firmware. Everything else lives here, kept out-of-line deliberately.
// In-flight burst byte for an OPERAND fetch - shared by the full slow path and the wrapper's tail.
static inline __attribute__((always_inline)) uint8_t m6502OperandBurstByte(t_M6502CPU *cpu, uint16_t address)
{
    uint8_t data;
    (void) cpu;
    g_burstLeft--;
    g_burstNext++;
    STAT_INC(g_pipeFastCount);
    STAT_INC(g_clsStream);
    if (g_dbgServe)
    {
        uint8_t sv;
        m6502DebtEase();
        if ((uint32_t) g_latchDebt + g_burstLeft <= M6502_RXB && m6502ShadowGet(address, &sv))
        {
            g_latchDebt++;
            STAT_INC(g_clsFetch);
            STAT_INC(g_shadowServe);
            #ifdef INCLUDE_DBGSH
            if (g_dbgInstrLen < 4)
                g_dbgInstrBytes[g_dbgInstrLen++] = sv;
            #endif
            return (sv);
        }
    }
    m6502LatchDrain();
    STALLED(1, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
    data = (uint8_t) POP_FIFO(pio_0, smLatch);
    STAT_INC(g_clsFetch);
    m6502MarkSampleFall();
    s_shadowFillCls = 4;
    m6502ShadowFill(address, data);
    #ifdef INCLUDE_DBGSH
    if (g_dbgInstrLen < 4)
        g_dbgInstrBytes[g_dbgInstrLen++] = data;
    #endif
    return (data);
}

static uint8_t __noinline __not_in_flash_func(m6502FetchOperandSlow)(void *context, uint16_t address)
{
    t_M6502CPU *cpu = (t_M6502CPU *) context;
    uint8_t data;

    // Not on the bus (VIRTUAL RAM, a virtual ROM page not yet imaged): on-chip, revalidating the page.
    if (m6502NonBusByte(cpu, address, cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE], &data))
    {
        #ifdef INCLUDE_DBGSH
        if (g_dbgInstrLen < 4)
            g_dbgInstrBytes[g_dbgInstrLen++] = data;
        #endif
        return (data);
    }

    if (g_qBufLen && address == g_qBufAddr)          // harvest byte: zero bus activity.
    {
        data = g_qBuf[g_qBufIdx++];
        g_qBufAddr++;
        g_qBufLen--;
        STAT_INC(g_pipeFastCount);
        STAT_INC(g_clsStream);
        #ifdef INCLUDE_DBGSH
        if (g_dbgInstrLen < 4)
            g_dbgInstrBytes[g_dbgInstrLen++] = data;
        #endif
        return (data);
    }
    if (g_burstLeft && address == g_burstNext)       // in-flight burst byte.
        return (m6502OperandBurstByte(cpu, address));
    // Fallback: the classic two-callback pair handles every remaining case.
    m6502FetchIssueCb(cpu, address, 0);
    return (m6502FetchCollectCb(cpu));
}

// TAIL for the inline wrapper: it has ALREADY failed the stream-buffer (qBuf) and page-image hit tests,
// so this starts at the on-chip MISS test - the full m6502FetchOperandSlow above re-tested both on every
// wrapper miss (profiled ~2% at burst 3). The 16-bit operand fetch keeps calling the full slow path (it
// can arrive with a 1-byte qBuf remainder or a page-end operand the hit test never saw).
static uint8_t __noinline __not_in_flash_func(m6502FetchOperandTail)(void *context, uint16_t address)
{
    t_M6502CPU *cpu = (t_M6502CPU *) context;
    uint8_t data;

    if (m6502NonBusMiss(cpu, address, cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE], &data))
    {
        #ifdef INCLUDE_DBGSH
        if (g_dbgInstrLen < 4)
            g_dbgInstrBytes[g_dbgInstrLen++] = data;
        #endif
        return (data);
    }
    if (g_burstLeft && address == g_burstNext)       // in-flight burst byte.
        return (m6502OperandBurstByte(cpu, address));
    m6502FetchIssueCb(cpu, address, 0);
    return (m6502FetchCollectCb(cpu));
}

M6502_FASTWRAP uint8_t __not_in_flash_func(m6502FetchOperandFused)(void *context, uint16_t address)
{
    if (g_qBufLen && address == g_qBufAddr)          // stream hit: zero bus activity.
    {
        uint8_t data = g_qBuf[g_qBufIdx++];
        g_qBufAddr++;
        g_qBufLen--;
        STAT_INC(g_pipeFastCount);
        STAT_INC(g_clsStream);
        #ifdef INCLUDE_DBGSH
        if (g_dbgInstrLen < 4)
            g_dbgInstrBytes[g_dbgInstrLen++] = data;
        #endif
        return (data);
    }
    {
        // On-chip page image hit (VIRTUAL RAM, an imaged ROM page): straight from SRAM. Only the hit
        // test is inlined here (it is copied to every operand site); a miss revalidates in the slow path.
        t_M6502CPU *cpu = (t_M6502CPU *) context;
        if (M6502_PAGE_HIT(address, cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE]))
        {
            uint8_t data = m6502Shadow[address];
            SIM_CHARGE_ACCESS();
            #ifdef INCLUDE_DBGSH
            if (g_dbgInstrLen < 4)
                g_dbgInstrBytes[g_dbgInstrLen++] = data;
            #endif
            return (data);
        }
    }
    return m6502FetchOperandTail(context, address);   // qBuf + hit already failed.
}

// FUSED 16-BIT OPERAND FETCH (round 6). Absolute-class addressing (~40% of instructions) fetches
// two sequential operand bytes; the single-byte path paid the call glue and the qBuf checks
// TWICE. When both bytes are already streamed this is one call and one check; any other case
// falls back to two single fetches, byte-identical.
M6502_FASTWRAP uint16_t __not_in_flash_func(m6502FetchOperand16Fused)(void *context, uint16_t address)
{
    if (g_qBufLen >= 2u && address == g_qBufAddr)    // both bytes streamed: zero bus activity.
    {
        uint32_t lo = g_qBuf[g_qBufIdx];
        uint32_t hi = g_qBuf[g_qBufIdx + 1u];
        g_qBufIdx  = (uint8_t) (g_qBufIdx + 2u);
        g_qBufAddr = (uint16_t) (g_qBufAddr + 2u);
        g_qBufLen  = (uint8_t) (g_qBufLen - 2u);
        STAT_INC(g_pipeFastCount); STAT_INC(g_pipeFastCount);
        STAT_INC(g_clsStream);     STAT_INC(g_clsStream);
        #ifdef INCLUDE_DBGSH
        if (g_dbgInstrLen < 3)
        {
            g_dbgInstrBytes[g_dbgInstrLen++] = (uint8_t) lo;
            g_dbgInstrBytes[g_dbgInstrLen++] = (uint8_t) hi;
        }
        #endif
        return (uint16_t) (lo | (hi << 8));
    }
    {
        t_M6502CPU *cpu = (t_M6502CPU *) context;
        uint8_t lo8, hi8;
        uint16_t a1 = (uint16_t) (address + 1u);
        uint32_t mbp = cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE];
        if ((address & 0xFFu) != 0xFFu && M6502_PAGE_HIT(address, mbp))
        {                                        // both bytes in one imaged page: one check.
            SIM_CHARGE_ACCESS();
            SIM_CHARGE_ACCESS();
            lo8 = m6502Shadow[address];
            hi8 = m6502Shadow[a1];
            #ifdef INCLUDE_DBGSH
            if (g_dbgInstrLen < 3)
            {
                g_dbgInstrBytes[g_dbgInstrLen++] = lo8;
                g_dbgInstrBytes[g_dbgInstrLen++] = hi8;
            }
            #endif
            return (uint16_t) (lo8 | ((uint32_t) hi8 << 8));
        }
    }
    uint32_t lo = m6502FetchOperandSlow(context, address);
    uint32_t hi = m6502FetchOperandFused(context, (uint16_t) (address + 1u));
    return (uint16_t) (lo | (hi << 8));
}

// FUSED OPCODE FETCH (target-only; m6502_run's loop top calls this directly, replacing the
// tail fetchIssue + loop-top fetchCollect pair). Hit paths inline; every miss falls back to the
// classic issue+collect pair so burst issuance/classification stays byte-identical.
// Round 7 FAST/SLOW SPLIT (see m6502FetchOperandFused): the stream-hit + per-instruction
// duties live in the wrapper below and inline into m6502_run's loop top; the burst/branch-serve/
// miss machinery stays here out-of-line. m6502ProfOpcode runs in the wrapper - NOT here.
// In-flight burst byte for an OPCODE fetch - always inlined into the fused wrapper (one site: the
// interpreter loop top), so sequential bus-fetched code never calls out. Burst bytes are physical by
// construction (bursts are only issued over physical membank spans), so testing this before the
// on-chip page image is exact.
static inline __attribute__((always_inline)) uint8_t m6502OpcodeBurstByte(t_M6502CPU *cpu, uint16_t address)
{
    uint8_t data;
    (void) cpu;
    g_burstLeft--;
    g_burstNext++;
    STAT_INC(g_pipeFastCount);
    STAT_INC(g_clsStream);
    if (g_dbgServe)
    {
        uint8_t sv;
        m6502DebtEase();
        if ((uint32_t) g_latchDebt + g_burstLeft <= M6502_RXB && m6502ShadowGet(address, &sv))
        {
            g_latchDebt++;
            STAT_INC(g_clsFetch);
            STAT_INC(g_shadowServe);
            #ifdef INCLUDE_DBGSH
            g_dbgInstrBytes[0] = sv;
            g_dbgInstrLen = 1;
            #endif
            SERVICE_REQUESTS();
            return (sv);
        }
    }
    m6502LatchDrain();
    STALLED(1, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
    data = (uint8_t) POP_FIFO(pio_0, smLatch);
    STAT_INC(g_clsFetch);
    m6502MarkSampleFall();
    s_shadowFillCls = 4;
    m6502ShadowFill(address, data);
    #ifdef INCLUDE_DBGSH
    g_dbgInstrBytes[0] = data;
    g_dbgInstrLen = 1;
    #endif
    SERVICE_REQUESTS();
    return (data);
}

static uint8_t __noinline __not_in_flash_func(m6502FetchOpcodeSlow)(void *context, uint16_t address)
{
    t_M6502CPU *cpu = (t_M6502CPU *) context;
    uint8_t data;

    // Not on the bus (VIRTUAL RAM, a virtual ROM page not yet imaged): on-chip, revalidating the page.
    // The wrapper already failed the hit test, and in-flight burst bytes (always physical) never get here.
    if (m6502NonBusMiss(cpu, address, cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE], &data))
    {
        #ifdef INCLUDE_DBGSH
        g_dbgInstrBytes[0] = data;
        g_dbgInstrLen = 1;
        #endif
        SERVICE_REQUESTS();
        return (data);
    }

    // BRANCH-TARGET SERVE: the stream missed (control-flow transfer / stream dry), but in warm
    // code the target bytes are ALREADY IN THE SHADOW - no prediction needed. Serve the opcode
    // from shadow and push its speculative burst in one go: the bus still runs the vanilla fetch
    // (capture -> debt) and the stream restarts at the target with C never waiting. This removes
    // the ~2-host-cycle miss cost from the ~46% of bus-fetched opcodes that are branch targets.
    if (M6502_ENGSW_BRSERVE())                   // serve && pipe-fetch && latch phase: one load.
    {
        uint8_t sv;
        m6502BurstFlush();                       // the old stream is dead - harvest it first.
        m6502DebtEase();
        // Hot at burst 3 (most opcodes arrive here once the short stream runs dry): the I/O window
        // bounds are read ONCE (volatile - each helper call re-loaded both), "window known" is tested
        // first (the old trailing m6502IoKnown() - pure, so the reorder is exact), and the debt is a
        // local. Same decisions as the helper-based version, fewer loads.
        uint16_t ioLo = g_ioRegionLo, ioHi = g_ioRegionHi;
        uint32_t debt = g_latchDebt;
        if (ioHi > ioLo && debt <= M6502_RXB && !(address >= ioLo && address < ioHi) &&
            !m6502SlowBlk(address) && !m6502Virt(address) && m6502ShadowGet(address, &sv))
        {
            uint32_t want = M6502_BRSPEC - 1u;   // branch-target refill depth (knob: brburst).
            if (want + debt + 1u > M6502_RXB)    // RX budget incl our own capture word.
                want = (M6502_RXB > debt + 1u) ? (M6502_RXB - debt - 1u) : 0u;
            uint16_t last = (uint16_t) (address + want);
            // The slow-block map is page-granular: a span inside the opcode's own page is already
            // covered by the m6502SlowBlk(address) test above, so only a page-crossing span walks it.
            if (last < address || !(last < ioLo || address >= ioHi) ||
                (((address ^ last) & 0xFF00u) && m6502SpanHitsSlow(address, last)) ||
                ((cpu->_SRAM.membankPtr[last / MEMORY_BLOCK_SIZE] >> 24) &
                 (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)) == 0)
                want = 0;
            m6502PushAddr(M6502_ADDR_FETCH(~address, want));
            g_latchDebt = (uint8_t) (debt + 1u); // our own (served) byte's capture.
            g_burstLeft = (uint8_t) want;        // the rest stream as usual.
            g_burstNext = (uint16_t) (address + 1u);
            STAT_INC(g_pipeFastCount);
            STAT_INC(g_clsFetch);
            STAT_INC(g_shadowServe);
            #ifdef INCLUDE_DBGSH
            g_dbgInstrBytes[0] = sv;
            g_dbgInstrLen = 1;
            #endif
            SERVICE_REQUESTS();
            return (sv);
        }
    }
    // Miss: the classic pair keeps burst issuance, miss classification and all duties intact.
    m6502FetchIssueCb(cpu, address, 1);
    return (m6502FetchCollectCb(cpu));
}

M6502_FASTWRAP uint8_t __not_in_flash_func(m6502FetchOpcodeFused)(void *context, uint16_t address)
{
    t_M6502CPU *cpu = (t_M6502CPU *) context;        // SERVICE_REQUESTS references cpu.
    (void) cpu;
    m6502ProfOpcode();                               // the per-instruction boundary.
    #ifndef BUILD_SIM
    if (g_fetchEcho)                                 // Master, ACCCON.E: where the code runs steers $3000-$7FFF.
        m6502MosExecTrack(address);
    #endif
    if (g_qBufLen && address == g_qBufAddr)          // harvest byte: zero bus activity.
    {
        uint8_t data = g_qBuf[g_qBufIdx++];
        g_qBufAddr++;
        g_qBufLen--;
        STAT_INC(g_pipeFastCount);
        STAT_INC(g_clsStream);
        #ifdef INCLUDE_DBGSH
        g_dbgInstrBytes[0] = data;
        g_dbgInstrLen = 1;
        #endif
        SERVICE_REQUESTS();
        return (data);
    }
    if (g_burstLeft && address == g_burstNext)       // in-flight burst byte (sequential bus code).
        return (m6502OpcodeBurstByte(cpu, address));
    if (M6502_PAGE_HIT(address, cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE]))
    {
        // On-chip page image hit: one service check per instruction, nothing else.
        uint8_t data = m6502Shadow[address];
        SIM_CHARGE_ACCESS();
        #ifdef INCLUDE_DBGSH
        g_dbgInstrBytes[0] = data;
        g_dbgInstrLen = 1;
        #endif
        SERVICE_REQUESTS();
        return (data);
    }
    return m6502FetchOpcodeSlow(context, address);
}

uint8_t __not_in_flash_func(m6502FetchCollectCb)(void *context)
{
    t_M6502CPU *cpu = (t_M6502CPU *) context;
    uint8_t data;

    if (cpu->prefetchIsOpcode && cpu->prefetchFast)
        g_fetchOpFast++;
    if (!cpu->prefetchFast)                                          // classic paths, duties included.
        return (cpu->prefetchIsOpcode ? M6502CPU_fetchOpcodeByte(cpu, cpu->prefetchAddr)
                                      : M6502CPU_fetchByte(cpu, cpu->prefetchAddr));

    if (cpu->prefetchFast == 2)                  // HARVEST-BUFFER serve: no bus op happened.
    {
        data = g_qBuf[g_qBufIdx++];
        g_qBufAddr++;
        g_qBufLen--;
        #ifdef INCLUDE_DBGSH
        if (cpu->prefetchIsOpcode)
        {
            g_dbgInstrBytes[0] = data;
            g_dbgInstrLen = 1;
        }
        else if (g_dbgInstrLen < 4)
            g_dbgInstrBytes[g_dbgInstrLen++] = data;
        #endif
        return (data);
    }

    // B2b: shadow-serve the in-flight byte (switchable) - its capture becomes debt.
    if (g_dbgServe)
    {
        uint8_t sv;
        m6502DebtEase();
        // RX BUDGET: debt + the burst's remaining in-flight captures must never fill the 8-deep
        // RX, or the latch blocks in `push` and MISSES captures - words debt counts but that
        // never arrive = LatchDrain hangs forever (the v2.131 long-run/pipetest hang).
        if ((uint32_t) g_latchDebt + g_burstLeft <= M6502_RXB && m6502ShadowGet(cpu->prefetchAddr, &sv))
        {
            g_latchDebt++;                       // our word arrives at the fall; drained later.
            STAT_INC(g_clsFetch);
            STAT_INC(g_shadowServe);
            m6502ParkAddressAfterIO(cpu, cpu->prefetchAddr);
            return (sv);
        }
    }
    m6502LatchDrain();                           // inherited debt precedes our word in RX order.
    STALLED(1, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
    data = (uint8_t) POP_FIFO(pio_0, smLatch);   // our capture (the fall sample).
    STAT_INC(g_clsFetch);
    m6502MarkSampleFall();                       // timestamp first (histogram).
    s_shadowFillCls = 4;
    m6502ShadowFill(cpu->prefetchAddr, data);
    m6502ParkAddressAfterIO(cpu, cpu->prefetchAddr);

    #ifdef INCLUDE_DBGSH
    if (cpu->prefetchIsOpcode)
    {
        g_dbgBusFetchAddr = (uint16_t) (sio_hw->gpio_in & 0xFFFF);
        g_dbgInstrBytes[0] = data;
        g_dbgInstrLen = 1;
    }
    else if (g_dbgInstrLen < 4)
        g_dbgInstrBytes[g_dbgInstrLen++] = data;
    #endif
    // SERVICE_REQUESTS moved to the ISSUE side (after the push - hidden behind the bus cycle):
    // the pop-to-next-issue turnaround is the 1-cycle window budget, keep it minimal.
    return (data);
}

// 6512 I/O READ honouring RDY (sticky-R/W mode). The read word drives at the next fall (F1); the
// free-running latch captures at the fall after (F2). RDY's value for the cycle ending at Fn is stable
// from R(n-1)+40ns to Rn+40ns, so reading RDY right after the capture pops says whether THAT cycle was
// accepted: high = the capture is the byte; low = discard it, re-arm the latch (irq 4) for the next
// fall and look again. The address stays driven meanwhile - exactly a held CPU cycle. Then park.
volatile uint32_t g_ioRdTimeouts = 0;                    // 6512 ladder reads whose capture never arrived (dbgsh `cpustat`).
// 6512 LADDER-ONLY READ: the fallback for every read that would otherwise take the GATED path (I/O,
// quarantined blocks, serialised ops) - the cycle SM is the RDY-gated clock on a 6512, so the gated
// exec engine cannot be used. A plain 1-byte ladder word; the latch captures at the first ACCEPTED
// fall (held cycles have no edge), so RDY needs no handling here. Bounded wait: a lost capture costs
// one wrong byte, never a hang.
// I/O CHASE, as on the gated paths: the park drive is QUEUED behind the read word, so the register
// is decoded for exactly its own (accepted) cycle and the park address is on the bus at the next
// fall. The trailing m6502ParkAddressAfterIO is far too late for that - it fences the cycle SM,
// drains and hand-shakes a gated drive, a bus cycle or more after the capture - and a Tube ULA
// register (read-destructive FIFO) was popped once more per read: every other banner byte of a
// PiCoPro in a Master 128 was lost (Oct 16 2026), the same class the Model B chase fixed in
// September. Chased reads skip the trailing park (already parked, and that one costs the fences).
static uint8_t __not_in_flash_func(m6502LadderRead6512)(t_M6502CPU *cpu, uint16_t addr, bool fetch)
{
    uint32_t data = 0xFF, spin = 0;
    bool     chased = false;
    STAT_INC(g_pipeSlowCount);
    s_profGated = 1;
    if (M6502_IOHOOK() && m6502InIo(addr))
        g_ioAccessHook(cpu, addr, -1);
    m6502LatchDrain();                                   // the RX FIFO must hold only our capture.
    m6502WriteSettle(cpu);
    m6502PushAddr(fetch ? M6502_ADDR_FETCH(~addr, 0) : M6502_ADDR_RD(~addr, 0));   // 1-byte word (SYNC on a fetch).
    if (g_dbgIoChase && m6502InIo(addr))
    {
        m6502PushAddr(M6502_ADDR_RDNC(~(cpu->ioParkAddr)));   // park drives at the next accepted fall - no held decode.
        chased = true;
    }
    while ((pio_0->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + smLatch))) != 0 && ++spin < 40000u)
        tight_loop_contents();
    if (spin >= 40000u) g_ioRdTimeouts++;
    else data = POP_FIFO(pio_0, smLatch);
    if (!chased)
        m6502ParkAddressAfterIO(cpu, addr);
    return ((uint8_t) data);
}

uint8_t __not_in_flash_func(M6502CPU_fetchPhysicalMem)(t_M6502CPU *cpu, uint16_t addr)
{
    // Locals.
    uint32_t data;

    m6502BurstFlush();       // abandoned speculative bytes become debt BEFORE any new capture.
    if (g_rdyClk && (m6502InIo(addr) || m6502SlowBlk(addr) || g_dbgReadPhase != 2 || !m6502FastIssueOk()))
        return (m6502LadderRead6512(cpu, addr, true));         // 6512: anything that would go GATED uses the ladder (see above).

    // PIPELINED fast path (the LADDER, see m6502_addr): arm the latch on the irq4 pairing strobe,
    // then just PUSH - the free-running addr SM drives the address at the first ladder rung inside
    // the safe early-low zone (a true 1-cycle op) or, if the push missed the window, at the next
    // genuine fall (the serialized-equal op). Zero C-side timing = stall-immune: a delayed push
    // simply lands in a later window.
    if (g_dbgReadPhase == 2 && g_dbgPipeFetch && !m6502SlowBlk(addr) && m6502FastIssueOk())
    {
        STAT_INC(g_pipeFastCount);
        // B2b: shadow-serve (switchable) - see readPhysicalMem.
        if (g_dbgServe)
        {
            uint8_t sv;
            m6502DebtEase();
            if (M6502_SERVE_IOGATE() && g_latchDebt <= M6502_RXB && m6502ShadowGet(addr, &sv))
            {                                    // IoKnown: never serve on an undeclared map -
                m6502PushAddr(M6502_ADDR_RD(~addr, 0));   // a stale read-sensitive register
                g_latchDebt++;                            // (FDC status poll) must hit the bus.
                STAT_INC(g_clsFetch);
                STAT_INC(g_shadowServe);
                return (sv);
            }
        }
        // WRITE-FENCE SHORTCUT: a fast op needs only the in-flight write's ADDR DRIVE done (irq4),
        // not its whole envelope - the drive lands a full cycle before the cycle SM re-parks. The
        // read's own address then emerges at the fall AFTER the write's strobe with R/W already
        // high = exactly a real 6502's back-to-back write-then-read.
        // No fence, no arm (see m6502_latch v3): push, drain inherited debt behind our own bus
        // time, pop our EARLY word. Ordering is entirely ladder-FIFO + latch-RX-FIFO order.
        m6502PushAddr(M6502_ADDR_RD(~addr, 0));   // 1-byte read word.
        m6502LatchDrain();
        // The cycle SM STAYS PARKED: R/W is already high (correct for a fetch) and SYNC is
        // best-effort on the fast path (PIPELINE_REDESIGN.md 4.4 - neither the BBC nor the Apple I
        // reads it; serialized fetches still pulse it). Its park flag stays set, so the next op's
        // pio_1-irq0 fence passes instantly. This removes ~7 MMIO ops from every fast fetch -
        // measured C-time, not the bus, is the throughput limiter (309k vs the 631k target).
        STALLED(1, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
        data = POP_FIFO(pio_0, smLatch);                     // our capture (the fall sample).
        STAT_INC(g_clsFetch);
        m6502MarkSampleFall();                               // timestamp FIRST - keep the
        s_shadowFillCls = 0;                                 // histogram unskewed by the fill.
        m6502ShadowFill(addr, (uint8_t) data);
        #ifdef DEBUG_PIO
        debugf("FetchF %04x -> %02x\n", addr, (uint8_t) data);
        #endif
        m6502ParkAddressAfterIO(cpu, addr);
        return ((uint8_t) data);
    }

    STAT_INC(g_pipeSlowCount);
    s_profGated = 1;         // profiler: gated op (I/O, slow-block or serialized).
    STALLED(2, WAIT_IRQ_SET(pio_1, 0));      // gated ops need the full cycle-SM fence.
    m6502LatchDrain();
    m6502WriteSettle(cpu);       // R2v3: no exec while a write word is in flight (OSR skew).
    // GATED address drive (see m6502_addr): park the SM at the classic irq0 handshake, push once
    // parked (pushing first would let the free-running ladder drive it early), then release.
    pio_sm_exec(pio_0, smAddr, (uint16_t) (0x0000 + offsetAddr + m6502_addr_offset_addr_gated));
    STALLED(2, WAIT_IRQ_SET(pio_0, 0));
    m6502PushAddr(M6502_ADDR_FETCH(~addr, 0));    // 1-byte fetch word (gated).
    if (g_dbgIoChase && m6502InIo(addr))          // I/O chase: park drives one cycle after the
        m6502PushAddr(M6502_ADDR_RDNC(~(cpu->ioParkAddr)));   // access - no held decode.
    CLEAR_IRQ(pio_0, 0);     // Enable address load (address SM emerges at the next fresh PHI2 fall, F1).
    CLEAR_IRQ(pio_1, 0);     // Enable read state machine.

    // Fresh-edge sync: align this cycle to the SAME fresh PHI2 fall (F1) the address SM drives at, then
    // sample at the fall of the FOLLOWING high (F2) - guaranteeing a full host cycle of address setup,
    // exactly like a real 6502 (address out in PHI1, data latched at the next PHI2 fall). Without this
    // the sample could land at the fall of the high the release happened in, giving the ROM less than
    // its access time - the neighbour-byte read corruption at 330MHz (see m6502_addr in M6502.pio).
    PUSH_INSTR(pio_1, smCycle, s_cycWaitHi);  // 2a: wait  1 gpio, PHI2  (fresh-edge guard; CLK2, or CLK2_IN on a 6512)
    PUSH_INSTR(pio_1, smCycle, s_cycWaitLo);  // 2b: wait  0 gpio, PHI2  (F1 - address emerges here)
    PUSH_INSTR(pio_1, smCycle, 0xe003);  // 2c: set   pins, 3      (SYNC+RW flags, asserted at F1)

    // Wait State loop. If IRQ 7 is set then the SM hasnt detected a RDY signal, if it is clear
    // then wait is asserted so we need to loop adding a Clock Cycle until the RDY signal is removed.
    do
    {
        //  Repeat if irq 7 not set.
        PUSH_INSTR_W(pio_1, smCycle, s_cycWaitHi);              //  3: wait   1 gpio, PHI2 (R2)
        PUSH_INSTR_W(pio_1, smCycle, 0x00c0 + offsetCycle + 5);  //  7: jmp    pin, offset+5 NB: This is the position in cycle_program.
        STALLED(2, WAIT_TX_FIFO_EMPTY(pio_1, smCycle));                      // Need to wait until FIFO is empty to gauge IRQ7 state.
        //  End of Repeat
        // Implied jmp 3 by the while loop.
    } while (GET_IRQ_STATE(pio_1, 7) == 0);
    CLEAR_IRQ(pio_1, 7);  // Clear interrupt which indicated exit from loop.

    if (g_dbgReadPhase == 2)
    {
        // Free-running latch: OUR gated drive produced an [early, fall] pair. The EARLY word is
        // unsafe for stretched 1MHz devices (data may not be valid at rise+180) - discard it; the
        // FALL word is the proven zero-hold, stretch-correct sample.
        PUSH_INSTR_W(pio_1, smCycle, 0xe001);                // 8: set    pins, 1
        PUSH_INSTR_W(pio_1, smCycle, 0x0000 + offsetCycle);  // 9: jmp    start
        STALLED(2, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
        data = POP_FIFO(pio_0, smLatch);                     // our capture (the fall sample).
        m6502MarkSampleFall();
    }
    else
    {
        m6502PushSampleGate(s_cycWaitLo);                    // 6: sample gate (phase LOW: wait 0 gpio -> F2) + settle
        PUSH_INSTR_W(pio_1, smCycle, 0x4008);                // 7: in     pins, 8  (blocking: must not be dropped after settle nops)
        PUSH_INSTR_W(pio_1, smCycle, 0xe001);                // 8: set    pins, 1
        PUSH_INSTR_W(pio_1, smCycle, 0x0000 + offsetCycle);  // 9: jmp    start
        STALLED(2, WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle));
        data = POP_FIFO(pio_1, smCycle);
        g_latchDebt = 1;         // the free-running latch still captured our gated drive.
    }

    // WAIT_TX_FIFO_EMPTY(pio_1, smCycle);                 // Need to wait until FIFO is empty.
    s_shadowFillCls = 1;
    m6502ShadowFill(addr, (uint8_t) data);

    #ifdef DEBUG_PIO
    debugf("Fetch %04x -> %02x\n", addr, (uint8_t) data);
    #endif

    m6502ParkAddressAfterIO(cpu, addr);   // never leave the bus pointing at a side-effect I/O register.

    // Return opcode read from M6502 bus.
    return ((uint8_t) data);
}

// Method to request the M6502 PIO state machine program to perform a
// M6502 Read Cycle and return a byte at the given 'addr' address.
uint8_t __not_in_flash_func(M6502CPU_readPhysicalMem)(t_M6502CPU *cpu, uint16_t addr)
{
    // Locals.
    uint32_t data;

    if (M6502_FEAT_PORT6510 && M6502_PORT6510_RD(addr))
        return (M6502CPU_port6510Read(cpu, addr));      // 6510 $0000/$0001: bus cycle, then the port.

    m6502BurstFlush();       // abandoned speculative bytes become debt BEFORE any new capture.
    if (g_rdyClk && (m6502InIo(addr) || m6502SlowBlk(addr) || g_dbgReadPhase != 2 || !m6502FastIssueOk()))
        return (m6502LadderRead6512(cpu, addr, false));         // 6512: anything that would go GATED uses the ladder (see above).

    // PIPELINED fast path - see fetchPhysicalMem. I/O pages ($FC00-$FEFF) are EXCLUDED: a fast
    // issue puts the address out mid-cycle, which trips the host's 1MHz clock-stretch logic
    // mid-flight and shifts the edges the latch is counting - the capture can then land before the
    // stretched access is valid (garbage from IFR/IER/ROM-select derails the MOS init ~13ms in).
    // Stretched side-effect devices get the full cycle-aligned slow discipline.
    if (g_dbgReadPhase == 2 && !m6502InIo(addr) && !m6502SlowBlk(addr) && m6502FastIssueOk())
    {
        STAT_INC(g_pipeFastCount);
        // B2b: shadow-serve (switchable) - bus op still runs, capture becomes debt.
        if (g_dbgServe)
        {
            uint8_t sv;
            m6502DebtEase();
            if (M6502_SERVE_IOGATE() && g_latchDebt <= M6502_RXB && m6502ShadowGet(addr, &sv))
            {                                    // IoKnown gate - see the fetch-serve comment.
                m6502PushAddr(M6502_ADDR_RD(~addr, 0));
                g_latchDebt++;
                STAT_INC(g_clsRead);
                STAT_INC(g_shadowServe);
                // No park: this branch is guaranteed non-I/O (!m6502InIo above) and iopark only
                // acts on I/O - the call was a per-read no-op (Elite is read-bound; this counts).
                return (sv);
            }
        }
        // No fence, no arm - see fetchPhysicalMem and m6502_latch v3.
        m6502PushAddr(M6502_ADDR_RD(~addr, 0));   // 1-byte read word.
        m6502LatchDrain();
        // Cycle SM stays parked - see fetchPhysicalMem: R/W already high, SYNC already low, the
        // pushed pair was a pure no-op costing 3 MMIO ops per fast read.
        STALLED(1, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
        data = POP_FIFO(pio_0, smLatch);                     // our capture (the fall sample).
        g_wrInFlight = 0;        // our capture echoes: every earlier write word has dispatched.
        STAT_INC(g_clsRead);
        m6502MarkSampleFall();                               // timestamp first (histogram).
        s_shadowFillCls = 2;
        m6502ShadowFill(addr, (uint8_t) data);
        #ifdef DEBUG_PIO
        debugf("ReadF %04x -> %02x\n", addr, (uint8_t) data);
        #endif
        m6502ParkAddressAfterIO(cpu, addr);
        return ((uint8_t) data);
    }

    STAT_INC(g_pipeSlowCount);
    s_profGated = 1;         // profiler: gated op (I/O, slow-block or serialized).
    if (M6502_IOHOOK() && m6502InIo(addr))
        g_ioAccessHook(cpu, addr, -1);   // VIRTUAL: stretch + real-time placement, before the drive.
    STALLED(2, WAIT_IRQ_SET(pio_1, 0));      // gated ops need the full cycle-SM fence.
    m6502LatchDrain();
    m6502WriteSettle(cpu);       // R2v3: no exec while a write word is in flight (OSR skew).
    // GATED address drive - see fetchPhysicalMem: park the SM at the irq0 handshake, THEN push.
    pio_sm_exec(pio_0, smAddr, (uint16_t) (0x0000 + offsetAddr + m6502_addr_offset_addr_gated));
    STALLED(2, WAIT_IRQ_SET(pio_0, 0));
    m6502PushAddr(M6502_ADDR_RD(~addr, 0));       // 1-byte read word (gated).
    if (g_dbgIoChase && m6502InIo(addr))          // I/O chase: park drives one cycle after the
        m6502PushAddr(M6502_ADDR_RDNC(~(cpu->ioParkAddr)));   // access - no held decode.
    CLEAR_IRQ(pio_0, 0);     // Enable address load (address SM emerges at the next fresh PHI2 fall, F1).
    CLEAR_IRQ(pio_1, 0);     // Enable read state machine.

    // Fresh-edge sync to F1 - see fetchPhysicalMem: address setup = one full host cycle before the sample.
    PUSH_INSTR(pio_1, smCycle, s_cycWaitHi);  // 2a: wait  1 gpio, PHI2  (fresh-edge guard; CLK2, or CLK2_IN on a 6512)
    PUSH_INSTR(pio_1, smCycle, s_cycWaitLo);  // 2b: wait  0 gpio, PHI2  (F1 - address emerges here)
    PUSH_INSTR(pio_1, smCycle, 0xe001);  // 2c: set   pins, 1

    // Wait State loop. If IRQ 7 is set then the SM hasnt detected a RDY signal, if it is clear
    // then wait is asserted so we need to loop adding a Clock Cycle until the RDY signal is removed.
    do
    {
        //  Repeat if irq 7 not set.
        PUSH_INSTR_W(pio_1, smCycle, s_cycWaitHi);              //  3: wait   1 gpio, PHI2
        PUSH_INSTR_W(pio_1, smCycle, 0x00c0 + offsetCycle + 5);  //  7: jmp    pin, offset+5 NB: This is the position in cycle_program.
        STALLED(2, WAIT_TX_FIFO_EMPTY(pio_1, smCycle));                      // Need to wait until FIFO is empty to gauge IRQ7 state.
        //  End of Repeat
        // Implied jmp 3 by the while loop.
    } while (GET_IRQ_STATE(pio_1, 7) == 0);
    CLEAR_IRQ(pio_1, 7);  // Clear interrupt which indicated exit from loop.

    if (g_dbgReadPhase == 2)
    {
        // Free-running latch capture pair - see fetchPhysicalMem: discard early, take the fall.
        PUSH_INSTR_W(pio_1, smCycle, 0x0000 + offsetCycle);  // 9: jmp    start
        STALLED(2, WAIT_RX_FIFO_HAS_DATA(pio_0, smLatch));
        data = POP_FIFO(pio_0, smLatch);                     // our capture (the fall sample).
        m6502MarkSampleFall();
    }
    else
    {
        m6502PushSampleGate(s_cycWaitLoD4);                  // 6: sample gate (phase LOW: wait 0 gpio) + settle (diagnostic)
        PUSH_INSTR_W(pio_1, smCycle, 0x4008);                // 7: in     pins, 8  (blocking: must not be dropped after settle nops)
        PUSH_INSTR_W(pio_1, smCycle, 0x0000 + offsetCycle);  // 9: jmp    start
        STALLED(2, WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle));
        data = POP_FIFO(pio_1, smCycle);
        g_latchDebt = 1;         // the free-running latch still captured our gated drive.
    }
    s_shadowFillCls = 3;
    m6502ShadowFill(addr, (uint8_t) data);

    #ifdef DEBUG_PIO
    debugf("Read %04x -> %02x\n", addr, (uint8_t) data);
    #endif

    m6502ParkAddressAfterIO(cpu, addr);   // never leave the bus pointing at a side-effect I/O register.

    // Return byte read from M6502 bus.
    return ((uint8_t) data);
}

// Method to request the M6502_mem_write PIO state machine program to perform a
// M6502 Write Cycle and write the given 'data' byte at the given 'addr' address.
bool __not_in_flash_func(M6502CPU_writePhysicalMem)(t_M6502CPU *cpu, uint16_t addr, uint8_t data)
{
    // Locals.
    bool result = true;

    m6502BurstFlush();       // harvest in-flight stream bytes BEFORE any new capture.
    const bool io = m6502InIo(addr);   // tested once (it was five volatile-load pairs per write: 12.8% of Core 1 for 5% of ops).
    // MEMORY-MAP BARRIER: a write into the I/O / hardware region may REMAP the address space
    // (paged sideways ROM/RAM select - e.g. the BBC's ROMSEL $FE30 that MMFS banks through).
    // Speculatively-prefetched bytes were read from the OLD map, so any of them cached in the
    // harvest buffer are now stale and MUST be refetched honestly. This is host-generic: any
    // write to a PHYSICAL_HW membank (or the transitional I/O window) is treated as a barrier.
    // Without this, deep speculative bursts (burst>=~6) crossing a bank switch served stale
    // opcodes and broke MMFS disk recognition - burst 4 happened to span short enough to miss it.
    if (!m6502IoKnown() ||                                        // vanilla/unknown host: every
        ((cpu->_SRAM.membankPtr[addr / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PHYSICAL_HW) ||
        io)                  // I/O write = potential memory-map remap (paged ROM) -> drop prefetch.
    {
        g_qBufLen = 0;
        // Shadow (B2a): a paging-register write remaps its region; an unknown-map I/O write
        // could remap anything - invalidate accordingly so stale bytes can't verify or serve.
        if (m6502IoKnown() && (addr & g_pageRegMask) == g_pageRegAddr)
        {
            g_pageWrites++;
            m6502ShadowInvalidate(g_pageRegionLo, g_pageRegionHi);
            M6502CPU_romImageInvalidate(g_pageRegionLo, g_pageRegionHi);   // ROM page image too.
            if (g_pageWriteHook)
                g_pageWriteHook(cpu, addr, data);   // driver follows the bank select (virtual sockets).
        }
        // Unknown map: the shadow is NOT MAINTAINED at all (ShadowFill early-outs below), so
        // there is nothing to invalidate. The old whole-shadow sweep here cost a 2048-word
        // memset PER WRITE - the vanilla-at-21% finding (2026-09-23); with no fills the bitmap
        // simply stays empty and writes cost nothing.
    }
    else if (g_qBufLen && (uint16_t) (addr - g_qBufAddr) < g_qBufLen)
        g_qBufLen = 0;       // self-modifying code hit the buffered range - refetch honestly.
    if (!io)
    {
        STAT_INC(g_busRegionWr[addr >> 12]);
        #if M6502_FEAT_WRGUARD
        s_recentWr[s_recentWrIdx++ & 7u] = addr;
        #endif
        if ((addr >= g_shadowWrLo && addr < g_shadowWrHi) || (addr >= g_shadowWr2Lo && addr < g_shadowWr2Hi))
            m6502ShadowWrite(addr, data);   // known-writable RAM: write-through (sole writer).
        else
            m6502ShadowValid[addr >> 5] &= ~(1u << (addr & 31u));  // may ignore writes: shadow
                                                                   // keeps only bus-observed truth.
    }
    // R2v2 NATIVE-LADDER WRITE. The write is a plain ladder word {g_wrJmpInstr | ~addr}: the
    // addr SM 'out exec's the jmp, wdrive drives address + R/W-low in the SAME safe zone as a
    // read, the strobe is that cycle's high, and R/W restores at the next fall (start_addr, +~45ns
    // hold). wdrive does NOT irq-set-4, so the read latch never captures a write - no capture, no
    // debt, NO COALESCING (the single-latch hazard that hung the first R2). Pure FIFO ordering:
    // the next op's word can't dispatch until the write's cycle completes. No fence, no envelope,
    // no cross-SM choreography. The data SM (pio_2) stays slaved to the R/W pin.
    m6502DebtEase();                         // opportunistic; writes add no debt of their own.
    if (io && M6502_IOHOOK())
        g_ioAccessHook(cpu, addr, data);     // VIRTUAL: stretch + real-time placement (see reads).
    {
    // R2v3 BOUNDED IN-FLIGHT: PUSH_FIFO is a raw txf write - it DROPS silently when full. With
    // serve making reads free, C outruns the 2MHz bus on any store loop (a memory clear = back-
    // to-back STAs ~300ns apart vs 500ns/dispatch), the FIFOs fill, and a dropped word desyncs
    // the addr<->data pairing permanently (the R2v2 no-boot). Spin while full: the worst wait is
    // one dispatch (~500ns) and only when 4 writes are already queued - still far below the
    // legacy ~1500ns envelope, and the bus stays saturated at 1 write/cycle.
    STALLED(0, while (pio_sm_is_tx_fifo_full(pio_2, smData)) tight_loop_contents());
    PUSH_FIFO(pio_2, smData, (0x000000 | (data << 8) | 0x00FF));  // queue data: the SM is pure
                                              // R/W-slaved (R2v3), one word per write envelope -
                                              // no release needed, pairing is FIFO order.
    m6502PushAddr(((uint32_t) g_wrJmpInstr << 16) | (uint16_t) ~addr);   // the write word
                                                                         // (wrapper spins on full).
    g_wrInFlight = 1;
    if (io && g_dbgIoChase)                       // I/O chase - see the read sites: without it
        m6502PushAddr(M6502_ADDR_RDNC(~(cpu->ioParkAddr)));   // the written register stays
                                                              // decoded R/W-high = phantom READS
                                                              // of a possibly read-destructive
                                                              // register the cycle after.
    }
    if (io && M6502_IOSNOOP())                    // a driver watching register writes (video tracker).
        g_ioWriteSnoop(cpu, addr, data);
    STAT_INC(g_pipeFastCount);
    STAT_INC(g_clsWrite);
    s_profWr = 1;

    // WRITE-VERIFY (diagnostic - RAM readback is shadow-served when serve on = intent-vs-intent;
    // meaningful for ROM/absent + serve off; pipetest remains the true write oracle).
    if (g_wrvHi > g_wrvLo && addr >= g_wrvLo && addr < g_wrvHi && !io)
    {
        uint8_t back = M6502CPU_readPhysicalMem(cpu, addr);
        if (back == data) g_wrvOk++;
        else { uint8_t i=(uint8_t)(g_wrvIdx&7u); g_wrvAddr[i]=addr; g_wrvWrote[i]=data;
               g_wrvGot[i]=back; g_wrvIdx++; g_wrvFail++; }
    }

    if (M6502_FEAT_PORT6510 && M6502_PORT6510_WR(addr))
        M6502CPU_port6510Write(addr, data);             // 6510 $0000/$0001: the bus cycle is queued, now the port.

    // Return success (no fail at moment).
    return (result);
}
#endif  // !BUILD_SIM

M6502_FASTWRAP uint8_t __not_in_flash_func(M6502CPU_readByte)(void *context, uint16_t address)
{
    // Locals.
    t_M6502CPU *cpu = (t_M6502CPU *) context;

    // Check membank type, call physical reads direct.
    uint32_t membankptr = cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE];
    if ((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
    {
        if (M6502_FEAT_VIRTUAL && (membankptr & MEMBANK_FLAG_VIRT))   // VIRTUAL mode RAM: the image,
            return (m6502VirtRead(address));                           // no bus cycle (tag: no load).
        // (Data reads from a virtual ROM take M6502CPU_readMem, which serves the on-chip page image:
        // the inlined copy here stays minimal - it is replicated at every data-read site.)
        // Round 7 SERVE-HIT INLINE: the exact fast-serve branch of readPhysicalMem, gated so any
        // deviation (burst in flight, I/O, slow block, pipe/serve off, debt at cap, shadow miss)
        // falls to the full function, which re-derives everything - byte-identical behaviour.
        // With LTO this inlines into m6502_run at every data-read site: the common case (warm
        // RAM read under serve) no longer pays two call round-trips.
        #ifndef BUILD_SIM
        if (g_dbgServe && g_dbgReadPhase == 2 && !g_burstLeft && g_dbgBusPipe
            && !m6502InIo(address) && !m6502SlowBlk(address))
        {
            uint8_t sv;
            m6502DebtEase();
            if (M6502_SERVE_IOGATE() && g_latchDebt <= M6502_RXB && m6502ShadowGet(address, &sv))
            {                                    // IoKnown gate - see the fetch-serve comment.
                m6502PushAddr(M6502_ADDR_RD(~address, 0));   // vanilla: the bus still runs it.
                g_latchDebt++;
                STAT_INC(g_pipeFastCount);
                STAT_INC(g_clsRead);
                STAT_INC(g_shadowServe);
                return (sv);
            }
        }
        #endif
        return (M6502CPU_readPhysicalMem(cpu, address));
    }
    return (M6502CPU_readMem(cpu, address, membankptr));

    // B1b: serviced once per instruction at the opcode fetch - not per data read.
}

// Callback from the M6502 Emulator to write a byte to memory. If config indicates use hardware then call directly
// otherwise call the generic write method to decide where the byte should be written.
M6502_FASTWRAP void __not_in_flash_func(M6502CPU_writeByte)(void *context, uint16_t address, uint8_t value)
{
    // Locals.
    t_M6502CPU *cpu = (t_M6502CPU *) context;

    // Check membank type for p
    uint32_t membankptr = cpu->_SRAM.membankPtr[address / MEMORY_BLOCK_SIZE];
    if ((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
    {
        if (M6502_FEAT_VIRTUAL && (membankptr & MEMBANK_FLAG_VIRT))   // VIRTUAL mode RAM: image +
            m6502VirtWrite(cpu, address, value);                       // video write-through.
        else
            M6502CPU_writePhysicalMem(cpu, address, value);
    }
    else
    {
        // Default to membankptr from SRAM table
        M6502CPU_writeMem(cpu, address, membankptr, value);
    }

    // B1b: serviced once per instruction at the opcode fetch - not per data write.
    return;
}


// Available SDK calls.
//
// static uint pio_get_gpio_base (PIO pio)
//     Return the base GPIO base for the PIO instance.
// static int pio_sm_set_config (PIO pio, uint sm, const pio_sm_config *config)
//     Apply a state machine configuration to a state machine.
// static uint pio_get_index (PIO pio)
//     Return the instance number of a PIO instance.
// static uint pio_get_funcsel (PIO pio)
//     Return the funcsel number of a PIO instance.
// static PIO pio_get_instance (uint instance)
//     Convert PIO instance to hardware instance.
// static void pio_gpio_init (PIO pio, uint pin)
//     Setup the function select for a GPIO to use output from the given PIO instance.
// static uint pio_get_dreq (PIO pio, uint sm, bool is_tx)
//     Return the DREQ to use for pacing transfers to/from a particular state machine FIFO.
// int pio_set_gpio_base (PIO pio, uint gpio_base)
//     Set the base GPIO base for the PIO instance.
// bool pio_can_add_program (PIO pio, const pio_program_t *program)
//     Determine whether the given program can (at the time of the call) be loaded onto the PIO instance.
// bool pio_can_add_program_at_offset (PIO pio, const pio_program_t *program, uint offset)
//     Determine whether the given program can (at the time of the call) be loaded onto the PIO instance startingparticular location.
// int pio_add_program (PIO pio, const pio_program_t *program)
//     Attempt to load the program.
// int pio_add_program_at_offset (PIO pio, const pio_program_t *program, uint offset)
//     Attempt to load the program at the specified instruction memory offset.
// void pio_remove_program (PIO pio, const pio_program_t *program, uint loaded_offset)
//     Remove a program from a PIO instance's instruction memory.
// void pio_clear_instruction_memory (PIO pio)
//     Clears all of a PIO instance's instruction memory.
// static void pio_sm_set_enabled (PIO pio, uint sm, bool enabled)
//     Enable or disable a PIO state machine.
// static void pio_set_sm_mask_enabled (PIO pio, uint32_t mask, bool enabled)
//     Enable or disable multiple PIO state machines.
// static void pio_sm_restart (PIO pio, uint sm)
//     Restart a state machine with a known state.
// static void pio_restart_sm_mask (PIO pio, uint32_t mask)
//     Restart multiple state machine with a known state.
// static void pio_sm_clkdiv_restart (PIO pio, uint sm)
//     Restart a state machine's clock divider from a phase of 0.
// static void pio_clkdiv_restart_sm_mask (PIO pio, uint32_t mask)
//     Restart multiple state machines' clock dividers from a phase of 0.
// static void pio_enable_sm_mask_in_sync (PIO pio, uint32_t mask)
//     Enable multiple PIO state machines synchronizing their clock dividers.
// static void pio_set_irq0_source_enabled (PIO pio, pio_interrupt_source_t source, bool enabled)
//     Enable/Disable a single source on a PIO's IRQ 0.
// static void pio_set_irq1_source_enabled (PIO pio, pio_interrupt_source_t source, bool enabled)
//     Enable/Disable a single source on a PIO's IRQ 1.
// static void pio_set_irq0_source_mask_enabled (PIO pio, uint32_t source_mask, bool enabled)
//     Enable/Disable multiple sources on a PIO's IRQ 0.
// static void pio_set_irq1_source_mask_enabled (PIO pio, uint32_t source_mask, bool enabled)
//     Enable/Disable multiple sources on a PIO's IRQ 1.
// static void pio_set_irqn_source_enabled (PIO pio, uint irq_index, pio_interrupt_source_t source, bool enabled)
//     Enable/Disable a single source on a PIO's specified (0/1) IRQ index.
// static void pio_set_irqn_source_mask_enabled (PIO pio, uint irq_index, uint32_t source_mask, bool enabled)
//     Enable/Disable multiple sources on a PIO's specified (0/1) IRQ index.
// static bool pio_interrupt_get (PIO pio, uint pio_interrupt_num)
//     Determine if a particular PIO interrupt is set.
// static void pio_interrupt_clear (PIO pio, uint pio_interrupt_num)
//     Clear a particular PIO interrupt.
// static uint8_t pio_sm_get_pc (PIO pio, uint sm)
//     Return the current program counter for a state machine.
// static void pio_sm_exec (PIO pio, uint sm, uint instr)
//     Immediately execute an instruction on a state machine.
// static bool pio_sm_is_exec_stalled (PIO pio, uint sm)
//     Determine if an instruction set by pio_sm_exec() is stalled executing.
// static void pio_sm_exec_wait_blocking (PIO pio, uint sm, uint instr)
//     Immediately execute an instruction on a state machine and wait for it to complete.
// static void pio_sm_set_wrap (PIO pio, uint sm, uint wrap_target, uint wrap)
//     Set the current wrap configuration for a state machine.
// static void pio_sm_set_out_pins (PIO pio, uint sm, uint out_base, uint out_count)
//     Set the current 'out' pins for a state machine.
// static void pio_sm_set_set_pins (PIO pio, uint sm, uint set_base, uint set_count)
//     Set the current 'set' pins for a state machine.
// static void pio_sm_set_in_pins (PIO pio, uint sm, uint in_base)
//     Set the current 'in' pins for a state machine.
// static void pio_sm_set_sideset_pins (PIO pio, uint sm, uint sideset_base)
//     Set the current 'sideset' pins for a state machine.
// static void pio_sm_set_jmp_pin (PIO pio, uint sm, uint pin)
//     Set the 'jmp' pin for a state machine.
// static void pio_sm_put (PIO pio, uint sm, uint32_t data)
//     Write a word of data to a state machine's TX FIFO.
// static uint32_t pio_sm_get (PIO pio, uint sm)
//     Read a word of data from a state machine's RX FIFO.
// static bool pio_sm_is_rx_fifo_full (PIO pio, uint sm)
//     Determine if a state machine's RX FIFO is full.
// static bool pio_sm_is_rx_fifo_empty (PIO pio, uint sm)
//     Determine if a state machine's RX FIFO is empty.
// static uint pio_sm_get_rx_fifo_level (PIO pio, uint sm)
//     Return the number of elements currently in a state machine's RX FIFO.
// static bool pio_sm_is_tx_fifo_full (PIO pio, uint sm)
//     Determine if a state machine's TX FIFO is full.
// static bool pio_sm_is_tx_fifo_empty (PIO pio, uint sm)
//     Determine if a state machine's TX FIFO is empty.
// static uint pio_sm_get_tx_fifo_level (PIO pio, uint sm)
//     Return the number of elements currently in a state machine's TX FIFO.
// static void pio_sm_put_blocking (PIO pio, uint sm, uint32_t data)
//     Write a word of data to a state machine's TX FIFO, blocking if the FIFO is full.
// static uint32_t pio_sm_get_blocking (PIO pio, uint sm)
//     Read a word of data from a state machine's RX FIFO, blocking if the FIFO is empty.
// void pio_sm_drain_tx_fifo (PIO pio, uint sm)
//     Empty out a state machine's TX FIFO.
// static void pio_sm_set_clkdiv_int_frac (PIO pio, uint sm, uint16_t div_int, uint8_t div_frac)
//     set the current clock divider for a state machine using a 16:8 fraction
// static void pio_sm_set_clkdiv (PIO pio, uint sm, float div)
//     set the current clock divider for a state machine
// static void pio_sm_clear_fifos (PIO pio, uint sm)
//     Clear a state machine's TX and RX FIFOs.
// void pio_sm_set_pins (PIO pio, uint sm, uint32_t pin_values)
//     Use a state machine to set a value on all pins for the PIO instance.
// void pio_sm_set_pins_with_mask (PIO pio, uint sm, uint32_t pin_values, uint32_t pin_mask)
//     Use a state machine to set a value on multiple pins for the PIO instance.
// void pio_sm_set_pindirs_with_mask (PIO pio, uint sm, uint32_t pin_dirs, uint32_t pin_mask)
//     Use a state machine to set the pin directions for multiple pins for the PIO instance.
// int pio_sm_set_consecutive_pindirs (PIO pio, uint sm, uint pins_base, uint pin_count, bool is_out)
//     Use a state machine to set the same pin direction for multiple consecutive pins for the PIO instance.
// void pio_sm_claim (PIO pio, uint sm)
//     Mark a state machine as used.
// void pio_claim_sm_mask (PIO pio, uint sm_mask)
//     Mark multiple state machines as used.
// void pio_sm_unclaim (PIO pio, uint sm)
//     Mark a state machine as no longer used.
// int pio_claim_unused_sm (PIO pio, bool required)
//     Claim a free state machine on a PIO instance.
// bool pio_sm_is_claimed (PIO pio, uint sm)
//     Determine if a PIO state machine is claimed.
// bool pio_claim_free_sm_and_add_program (const pio_program_t *program, PIO *pio, uint *sm, uint *offset)
//     Finds a PIO and statemachine and adds a program into PIO memory.
// bool pio_claim_free_sm_and_add_program_for_gpio_range (const pio_program_t *program, PIO *pio, uint *sm, uint *offset,
// uint gpio_base, uint gpio_count, bool set_gpio_base)
//     Finds a PIO and statemachine and adds a program into PIO memory.
// void pio_remove_program_and_unclaim_sm (const pio_program_t *program, PIO pio, uint sm, uint offset)
//     Removes a program from PIO memory and unclaims the state machine.
// static int pio_get_irq_num (PIO pio, uint irqn)
//     Return an IRQ for a PIO hardware instance.
// static pio_interrupt_source_t pio_get_tx_fifo_not_full_interrupt_source (uint sm)
//     Return the interrupt source for a state machines TX FIFO not full interrupt.
// static pio_interrupt_source_t pio_get_rx_fifo_not_empty_interrupt_source (uint sm)
//     Return the interrupt source for a state machines RX FIFO not empty interrupt.
