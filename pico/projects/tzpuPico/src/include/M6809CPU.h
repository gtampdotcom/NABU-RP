/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809CPU.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     M6809 CPU - the bus glue around the M6809.c core (pico6809).
//                  This file contains the struct and functions used in creating a virtual MC6809 /
//                  HD6309 which is realised in physical hardware: the memory map (the same JSON
//                  persona schema and memory types as the pico6502), PSRAM banking, the driver
//                  framework, reset, the Core-1 run loop and the bus-cycle routing between memory the
//                  firmware serves itself and the host's bus.
//
//                  The core is a bus-cycle generator (M6809.h): every cycle the real chip performs is
//                  ONE call carrying a descriptor. M6809CPU routes each descriptor either to memory it
//                  serves (RAM/ROM/FUNC in PSRAM) or to the bus layer below (M6809CPU_busCycle), which
//                  is the only code that touches the socket. See docs/PICO6809_DESIGN.md 4.3.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write: phase 3 of the pico6809 plan (Base6809 model,
//                                  stage A simulator). The PIO bus layer is phase 5.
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

#ifndef M6809CPU_H
#define M6809CPU_H

#pragma GCC optimize("O2")

#include "M6809.h"
#include "M6809pins.h"
#include <pico/stdlib.h>
#include <pico/printf.h>
#include <pico/util/queue.h>   // queue_t - inter-core request/response channel.
#include "cJSON.h"
#include "debug.h"
#include "flash_ram.h"         // t_FlashAppConfigHeader - per-app flash configuration.
#include "dbghooks.h"          // t_DbgShellHooks + DBG_* sizes, shared with the Z80 and 6502 sides.

// Constants. The memory model is the pico6502's, unchanged: a 64K address space cut into 512-byte
// blocks, each mapped to a type + address, over a 4MB PSRAM pool of 64 x 64K banks.
#define MEMORY_PAGE_BANKS          64              // Number of memory page banks, ie. 64 x 64K.
#define MEMORY_PAGE_SIZE           65536           // Size of a MEMORY page, the 6809 address space.
#define MEMORY_BLOCK_SIZE          512             // Size of a switchable memory block.
#define MEMORY_PAGE_BLOCKS         (MEMORY_PAGE_SIZE / MEMORY_BLOCK_SIZE)
#define MEMORY_PAGE_GRANULARITY    1               // Smallest memory item within the page.
#define IO_PAGE_SIZE               65536           // Kept for layout parity; the 6809 is memory mapped.

#define MEMBANK_TYPE_UNKNOWN       0x00            // Undefined.
#define MEMBANK_TYPE_PHYSICAL      0x01            // Real RAM/ROM on the host, accessed via the 6809 socket.
#define MEMBANK_TYPE_PHYSICAL_VRAM 0x02            // Real VRAM on the host, accessed via the socket.
#define MEMBANK_TYPE_PHYSICAL_HW   0x04            // Real hardware (I/O) on the host, accessed via the socket.
#define MEMBANK_TYPE_RAM           0x08            // PSRAM r/w memory.
#define MEMBANK_TYPE_VRAM          0x10            // PSRAM mirror of host VRAM: reads local, writes local AND to the host (both modes).
#define MEMBANK_TYPE_ROM           0x20            // PSRAM read-only memory.
#define MEMBANK_TYPE_FUNC          0x40            // Resolved by a function (virtual device).
#define MEMBANK_TYPE_PTR           0x80            // Per-address pointers into memPtr[].
#define MEMBANK_TYPE_PHYSICAL_ANY  (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW)

// Number of 6809 bus cycles per pass of the Core 1 emulation loop. The loop services external
// signals (Core 0 hold, reset, driver polling) between slices; Core 0 derives the effective emulation
// speed from the retired-cycle counter, not from this.
#define M6809_CYCLES_PER_LOOP      1024

// CPU variant, from the persona's "cputype": the core model plus the clocking mode. The two are
// independent: MC6809 / HD6309 is the instruction set, "E" is the external-clock part (the host
// supplies E and Q, as the Dragon's SAM does) versus the crystal part (the board drives E/Q, phase 8).
#define M6809_CPUTYPE_6809         0               // "6809"   MC6809,   crystal mode (board drives E/Q)
#define M6809_CPUTYPE_6809E        1               // "6809e"  MC6809E,  external E/Q (Dragon)
#define M6809_CPUTYPE_6309         2               // "6309"   HD6309,   crystal mode
#define M6809_CPUTYPE_6309E        3               // "6309e"  HD63C09E, external E/Q

// Result of the boot clock self-detect (GPIO31, E).
#define M6809_CLKDET_NONE          0               // No E edges: no host, or a 6809-mode (crystal) host.
#define M6809_CLKDET_6809E         1               // E toggling: a 6809E host is supplying the clock.

//-------------------------------------------------------------------------------------------------------
// BUS LAYER - the boundary between the firmware and the socket.
//
// The core hands M6809CPU one descriptor per cycle (M6809.h). M6809CPU decides whether the cycle
// belongs to the host's bus; if it does, it calls M6809CPU_busCycle with the core's descriptor plus the
// BA/BS status bits below. Exactly one implementation is linked:
//   - target: M6809CPU_bus.inl (included by M6809CPU.c) on the M6809.pio engine (design doc phase 5);
//   - simulator: sim/src/bus6809_sim.c, which hands each descriptor to a synthetic host machine.
//
// Contract, written for the PIO implementation:
//   - Cycles complete on the bus IN ISSUE ORDER, one per E period.
//   - WRITE, DUMMY and DISCARD need no data back. The bus layer may QUEUE them (push the descriptor and,
//     for WRITE, the byte into the address/data SM FIFOs) and return at once without waiting for the
//     cycle; the returned value is ignored by the caller.
//   - READ, FETCH, OPERAND and VECTOR block until that cycle's data has been latched at E fall. A read
//     therefore also waits for every queued cycle ahead of it - that is the only synchronisation point.
//   - M6809CPU_busFlush() waits until every queued cycle has completed. It is called before anything
//     else touches the socket (Core 0 taking the bus, a host reset, a mode change).
//   - Status per cycle: BA/BS ride in the descriptor (M6809_DESC_BA here, M6809_DESC_BS from the core).
//       BA=0 BS=0 normal run, BA=0 BS=1 vector fetch (core sets BS), BA=1 BS=0 SYNC acknowledge
//       (cpu->state SYNC), BA=1 BS=1 HALT / bus grant (cpu->busAck - the bus layer FLOATS the address,
//       data and R/W lines for such a cycle but still counts it). LIC and BUSY travel in the core's
//       descriptor bits; AVMA is the bus layer's to derive from queue depth (design doc 4.3 item 4).
//   - Lateness: if a cycle's descriptor is not queued by the time its address must be driven, the bus
//     layer runs a $FFFF dummy (R/W high, AVMA low, LIC/BUSY low, BA/BS of the current run state) in its
//     place and the descriptor follows in the next cycle. Never any other address: a late or idle cycle
//     must not touch the Dragon's SAM registers ($FFC0-$FFDF).
//   - PHYSICAL mode: EVERY cycle the core performs reaches the bus, DUMMY ($FFFF) included - the host
//     counts E cycles (the Dragon's SAM). Reads the firmware serves itself still go out, re-kinded as
//     DISCARD (no capture), and writes go out as written. VIRTUAL mode: only cycles whose address maps
//     to a PHYSICAL* block reach the bus; DUMMY cycles do not.
//   - Lines (M6809CPU_busLines, called through the core's sampler M6809CPU_lines). The core latches
//     /IRQ /FIRQ /NMI like the real chip - as of each bus cycle (M6809.h, "When the lines are sampled").
//     Two contracts, chosen by the bus layer in M6809CPU_busAttach (after m6809_init has cleared it):
//       * cpu->_M6809.linesCaps = 0 (default): the core calls the sampler before EVERY bus cycle.
//         Exact with any bus layer, but one busLines() per cycle.
//       * cpu->_M6809.linesCaps = M6809_LINECAP_NMIEDGE: the bus layer latches every /NMI falling edge
//         in hardware (PIO edge catcher) and reports it ONCE, as M6809_LINE_NMIEDGE, at the next
//         busLines() - the NMI level bit is then ignored by the core, so report the edge only through
//         M6809_LINE_NMIEDGE (not by forcing M6809_LINE_NMI). The core then samples only at the step
//         start and before each instruction's LIC (last) cycle plus a few explicit points: about two
//         busLines() per instruction. This is the contract the target PIO layer should provide.
//       * plus M6809_LINECAP_POSTLIC (the target PIO layer, phase 6): the bus layer runs AHEAD of the
//         socket (writes / dummies queued, reads served from the shadow), so "now" is not the cycle the
//         core is at. The core takes each latch-critical sample right after the cycle it belongs to
//         (that descriptor carries M6809_DESC_SAMPLE); the bus layer marks that word, waits until the
//         PIO has driven it and samples the pins at that moment - the start of the cycle, XRoar's
//         latch point - while the next cycle still has a whole E period to be queued.
//     busLines() consumes the edge latch (and a pending POSTLIC sample), so only Core 1's core may call
//     it while the CPU runs. Anything else (dbgsh's register view on Core 0) uses M6809CPU_linesPeek /
//     M6809CPU_busLinesPeek, which consume nothing and never wait.
//   - Reads with M6809_DESC_SHADOW (phase 6 verify mode, M6809CPU_shadow.inl): the firmware already
//     has the byte (in `data`). The bus layer runs the cycle exactly as its kind says (it is a read on
//     the wire) and may return `data` at once, comparing a capture later (M6809CPU_shadowCorrect on a
//     mismatch) - or return the real byte, as the simulators do. Shadow-served reads that are not
//     verified arrive re-kinded DISCARD (same pins, no capture).
//
// Routing hook points (for drivers adding per-address read substitution or I/O interception): blocks
// typed FUNC / PTR / RAM / ROM / VRAM are served by M6809CPU_cycle itself and never reach the shadow or
// the bus-layer speculation; PHYSICAL* blocks go through m6809PhysCycle (M6809CPU_shadow.inl), then
// M6809CPU_busCycle. A driver that changes the host's memory map outside the shadow's rules calls
// M6809CPU_shadowInvalidate().
//-------------------------------------------------------------------------------------------------------
#define M6809_DESC_BA              (1u << 22)      // BA status bit for the bus layer (BS is M6809_DESC_BS, bit 21).
#define M6809_DESC_SHADOW          (1u << 24)      // read served from the shadow, `data` = its byte (verify mode).
#define M6809_DESC_BABS_MASK       (M6809_DESC_BA | M6809_DESC_BS)
#define M6809_DESC_REKIND(d, k)    (((d) & ~(0x7u << 16)) | ((uint32_t) (k) << 16))

// Forward declare the t_M6809CPU structure, needed by the typedef declarations for function prototypes.
// The tag and the typedef name the SAME type (see the note in M6502CPU.h for why that matters).
struct t_M6809CPU;
typedef struct t_M6809CPU t_M6809CPU;
struct t_drvROMConfig;
typedef struct t_drvROMConfig t_drvROMConfig;

// Function pointer types - the M6502CPU shapes, retyped for the 6809 CPU object.
typedef uint8_t *(*t_MemoryFunc)(struct t_M6809CPU *cpu, bool read, uint16_t addr, uint8_t data);
typedef uint8_t *(*t_MemoryTask)(struct t_M6809CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);
typedef uint8_t *(*t_VirtualFunc)(struct t_M6809CPU *cpu, struct t_drvROMConfig *config);
typedef uint8_t (*t_PollFunc)(struct t_M6809CPU *cpu);
// Optional per-persona config hook: called while the persona JSON is parsed (Core 1 init, before the
// persona's init function) with the whole driver object, for keys the generic parser does not know.
typedef bool (*t_ConfigFunc)(struct t_M6809CPU *cpu, cJSON *driver);

// Fast on-chip SRAM block map: membankPtr[addr / MEMORY_BLOCK_SIZE] = <type:8><address:24>. The layout
// and the type bits are the pico6502's - see the long comment in M6502CPU.h.
typedef struct
{
    uint32_t membankPtr[MEMORY_PAGE_BLOCKS];
} t_SRAM;

// The PSRAM pool: banked RAM plus the per-address pointer and handler tables. Member for member the
// same as the pico6502's t_PSRAM so the CPU-neutral debug shell's memory commands apply unchanged.
typedef struct
{
    uint8_t      RAM[MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE];
    uint32_t     memPtr[MEMORY_PAGE_SIZE];
    t_MemoryFunc memioPtr[MEMORY_PAGE_SIZE];
    t_MemoryFunc ioPtr[IO_PAGE_SIZE];
} t_PSRAM;

// JSON lookup table shapes (same as the pico6502).
typedef struct
{
    const char *constant;
    uint8_t     value;
} t_StringValuePair;

typedef struct
{
    const char  *funcName;
    t_MemoryFunc funcPtr;
} t_FuncMap;

typedef struct
{
    const char  *taskName;
    t_MemoryTask taskPtr;
} t_TaskMap;

typedef struct
{
    const char   *virtualFuncName;
    t_VirtualFunc virtualFuncPtr;
    t_ConfigFunc  configFuncPtr;      // NULL = the persona has no keys of its own.
} t_VirtualFuncMap;

// ROM load slices, ROM configs, address remaps, interface parameters, interface and driver configs:
// the pico6502 driver framework structures, so a persona written for one reads the same on the other.
typedef struct
{
    uint32_t position;  // Position within the file where the data should be taken.
    uint32_t addr;      // Address in a RAM bank where to place the file data.
    uint16_t bank;      // RAM Bank in which addr is located.
    uint32_t size;      // Number of bytes to copy.
} t_drvROMLoadAddr;

struct t_drvROMConfig
{
    char             *romFile;       // Name of ROM file.
    int               romAddrCount;  // Number of load addresses for this file.
    t_drvROMLoadAddr *romAddr;       // Load slices.
};

typedef struct
{
    uint16_t srcAddr;   // Source address to be remapped.
    uint16_t size;      // Size of address range to be remapped.
    uint16_t dstAddr;   // Destination address.
} t_addrReMap;

typedef struct
{
    char *file;         // "file" key.
    char *ip;           // "ip" key.
    int   baseAddr;     // "port" key: base address of a memory-mapped interface (0 = driver default).
} t_ifParam;

typedef struct
{
    const char     *name;
    bool            isPhysical;
    int             romCount;
    t_drvROMConfig *romConfig;
    int             addrMapCount;
    t_addrReMap    *addrMap;
    int             ifParamCount;
    t_ifParam      *ifParam;
} t_drvIFConfig;

typedef struct
{
    const char     *name;          // Name of the driver. 1:1 mapping with t_VirtualFuncMap.virtualFuncName
    bool            isPhysical;    // Driver "type": PHYSICAL (default) or VIRTUAL.
    int             romCount;      // Number of driver-level ROMs.
    t_drvROMConfig *romConfig;     // Driver-level ROM descriptions.
    int             ifCount;       // Number of interfaces stored.
    t_drvIFConfig  *ifConfig;      // Interface configuration.
    t_PollFunc      pollPtr;       // Optional periodic poll handler, called from the Core 1 loop (NULL = none).
} t_drvConfig;

typedef struct
{
    int          drvCount;
    t_drvConfig *driver;
} t_drivers;

// Structure to group together control variables and structures relevant to the M6809 Emulation module.
//
// The fields from hostClkHz downwards are the contract the shared support layer relies on - see
// include/cpu.h. They are named identically to their t_Z80CPU / t_M6502CPU counterparts.
struct t_M6809CPU
{
    t_M6809    _M6809;      // The core: registers, state, callbacks.
    t_SRAM     _SRAM;       // Fast RAM block map.
    t_PSRAM   *_PSRAM;      // PSRAM pool.
    t_drivers  _drivers;    // Active drivers and their configuration.
    bool       nmi;         // Line states as last sampled, for the debug shell's status view.
    bool       interrupt;
    bool       halt;

    // Inter-core command channel (Core 1 -> Core 0 requests, Core 0 -> Core 1 responses).
    queue_t requestQueue;
    queue_t responseQueue;

    // Pointer to flash app config header (set by main, used by drivers for ROM access).
    t_FlashAppConfigHeader *appConfig;

    // Core 0 needs to stop Core 1 touching the bus when it wants physical access itself.
    volatile bool hold;
    volatile bool holdAck;
    volatile bool forceReset;

    // Reported to the ESP32 in the INF payload and rendered by the web GUI.
    uint32_t hostClkHz;            // Measured host E clock in Hz (0 = none seen at boot).
    uint32_t emulSpeedHz;          // Effective emulation speed in Hz (retired-cycle counter).
    int32_t  floppyDriveCount;
    int32_t  quickDiskDriveCount;
    bool     cmtActive;
    bool     floppyReal;
    bool     qdReal;
    int32_t  floppySides;
    bool     dbeOverride;          // Not used on the PICO6809 (the ESP32's override pin is unconnected);
                                   // kept false so the INF payload reports a released override.

    volatile uint32_t emulLoopCount;  // Incremented by Core 1 after each m6809_run() call.

    // CPU variant and bus mode, from the persona.
    uint8_t  cpuType;              // M6809_CPUTYPE_*.
    bool     virtualMode;          // false = PHYSICAL (every cycle on the bus), true = VIRTUAL.
    uint8_t  clockDetect;          // M6809_CLKDET_* from the boot self-detect.

    // Execution stall monitor - field-for-field the pico6502's (see M6502CPU.h).
    struct {
        bool     enabled;
        uint32_t lastLoop;
        uint32_t lastChangeUs;
        uint32_t maxGapUs;
        uint32_t maxGapAtMs;
        uint32_t minGapUs;
        uint32_t gapsOver4ms;
        uint32_t gapsOver10ms;
        uint32_t gapsOver50ms;
        uint32_t gapCount;
        uint32_t startMs;
        uint32_t reportGapUs;
        bool     frozenReported;
        uint32_t resetHeldSamples;
        uint32_t windowMaxUs;
        uint32_t windowOver4ms;
        uint32_t windowSlices;
        uint32_t windowStartMs;
    } stallMon;

    #ifdef INCLUDE_DBGSH
    // --- Debug / ICE support (written by Core 0, read by Core 1) ---
    // Field-for-field identical to the blocks in t_Z80CPU / t_M6502CPU: the debug shell is one
    // CPU-neutral dbgsh.c and compiles its breakpoint, step and trace code against these names.
    volatile bool     dbgBpActive;
    volatile bool     dbgBpHit;
    volatile uint16_t dbgBpHitAddr;
    uint16_t          dbgBpAddr[DBG_MAX_BP];
    bool              dbgBpUsed[DBG_MAX_BP];
    int               dbgBpCount;
    volatile int      dbgStepCount;
    volatile uint32_t dbgBpSkipAddr;
    volatile bool     dbgCaptureInstr;
    volatile bool     dbgTraceEnabled;
    volatile uint32_t dbgTraceHead;
    volatile uint32_t dbgTraceCount;
    uint32_t          dbgTrace[DBG_TRACE_SZ];  // [31:16]=PC, [15:8]=opcode, [7:0]=CC.

    volatile bool     dbgVerifyEnabled;
    volatile uint32_t dbgCorruptCount;
    volatile uint32_t dbgCorruptHead;
    uint32_t          dbgCorrupt[DBG_CORRUPT_SZ];

    t_DbgShellHooks   dbgHooks;
    #endif
};

// ACCESS-HANDLER BITMAP (on-chip SRAM): bit set = memioPtr[addr] holds a handler (see M6502CPU.h).
// What a handler means depends on the address's memory type:
//   - FUNC: the handler IS the memory (reads return its value cast from the pointer).
//   - RAM / VRAM / ROM: a tandem function, called after the PSRAM access (its value is ignored).
//   - PHYSICAL*: a PHYSICAL SNOOP, called after the cycle went to the host. A read passes the host's
//     byte in 'data' and the handler's value (cast from the pointer) replaces it - so a persona can
//     merge a virtual signal into a real register (the Dragon's cassette bit in PIA1 PA0, the virtual
//     cartridge's CB1 flag in PIA1 CRB) without costing the host a cycle; a write passes the byte
//     written (return ignored), for shadowing write-only hardware (the Dragon's SAM).
extern uint8_t g_m6809MemioMap[65536 / 8];
#define M6809_MEMIO_TEST(a)        (g_m6809MemioMap[(uint16_t) (a) >> 3] & (1u << ((a) & 7u)))
#define M6809_SET_MEMIO(cpu, a, fn)                                                                   \
    do {                                                                                              \
        uint32_t _ma = (uint32_t) (a) & 0xFFFFu;                                                      \
        (cpu)->_PSRAM->memioPtr[_ma] = (fn);                                                          \
        if ((cpu)->_PSRAM->memioPtr[_ma])                                                             \
            g_m6809MemioMap[_ma >> 3] |= (uint8_t) (1u << (_ma & 7u));                                \
        else                                                                                          \
            g_m6809MemioMap[_ma >> 3] &= (uint8_t) ~(1u << (_ma & 7u));                               \
    } while (0)

// Soft interrupt sources as ONE aligned word (the M6502 lesson: one load per instruction). Each byte
// holds M6809_LINE_* bits a virtual source asserts: [0] = drivers, [1] = the device framework's cpu.*
// nets (devices.c), [2] = the simulator's host machine, [3] spare. ORed into the live line sample.
extern volatile uint8_t g_m6809SoftLines[4];
#define g_m6809DrvLines   (g_m6809SoftLines[0])
#define g_m6809DevLines   (g_m6809SoftLines[1])
#define M6809_SOFTLINES_ANY()  (*(volatile uint32_t *) g_m6809SoftLines)

// Retired-work counters (Core 1 writes, Core 0 reads for the INF speed and 'cpustat').
extern volatile uint32_t g_m6809CycleCount;   // bus cycles (the core's cpu->cycles, flushed per slice).
extern volatile uint32_t g_m6809InstrCount;   // instructions (one per LIC-flagged cycle).
// Model of the running core, for the debug shell's disassembler wrappers (MC6809 / HD6309).
extern volatile uint8_t  g_m6809Model;

// Public function prototypes.
t_M6809CPU *M6809CPU_init(void);
int  M6809CPU_init_pio(void);                // board pins (BUSFLOAT held high) + the E self-detect.
void M6809CPU_deinit(t_M6809CPU *cpu);
bool M6809CPU_configFromJSON(t_M6809CPU *cpu, int cfgAppNo);
int  M6809CPU_flashRomRead(t_M6809CPU *cpu, const char *fileName, uint8_t *dest, int maxLen);
int  M6809CPU_flashRomReadOfs(t_M6809CPU *cpu, const char *fileName, uint8_t *dest, int maxLen, uint32_t ofs);
bool M6809CPU_configFromParsedRoot(t_M6809CPU *cpu, cJSON *configRoot, int cfgAppNo);
bool M6809CPU_parseJSONStore(t_M6809CPU *cpu, cJSON *configRoot, uint8_t cfgApp, char *json);
void M6809CPU_cpu_init(t_M6809CPU *cpu);     // Core-1 init: flash config -> CPU model -> drivers -> host reset.
void M6809CPU_InitDrivers(t_M6809CPU *cpu);
void M6809CPU_reset(t_M6809CPU *cpu);
void M6809CPU_cpu(t_M6809CPU *cpu);          // Core-1 run loop, never returns (except in the sim on reboot).
void M6809CPU_applyCpuModel(t_M6809CPU *cpu);
void M6809CPU_pollDrivers(t_M6809CPU *cpu);
void M6809CPU_ForceHostResetActive(t_M6809CPU *cpu, bool resetHardware);
const char *M6809CPU_cpuTypeName(uint8_t cpuType);
void M6809CPU_stallMonStart(t_M6809CPU *cpu);
void M6809CPU_stallMonReset(t_M6809CPU *cpu);
void M6809CPU_stallMonPoll(t_M6809CPU *cpu);

// Bus layer (see the contract above). Implemented once per build: M6809CPU_bus.inl (target) or
// sim/src/bus6809_sim.c.
void    M6809CPU_busAttach(t_M6809CPU *cpu);         // Core 1 init: the CPU handle the bus layer serves.
uint8_t M6809CPU_busCycle(t_M6809CPU *cpu, uint32_t desc, uint8_t data);
void    M6809CPU_busFlush(t_M6809CPU *cpu);
uint8_t M6809CPU_busLines(t_M6809CPU *cpu);          // M6809_LINE_* bits active on the socket.
bool    M6809CPU_busResetAsserted(t_M6809CPU *cpu);  // host holding /RESET low.
void    M6809CPU_busHostReset(t_M6809CPU *cpu, bool assert);  // drive the host's /RESET.
void    M6809CPU_busEnable(t_M6809CPU *cpu, bool on);         // BUSFLOAT: false = floated (power-on state).
uint8_t M6809CPU_detectClock(void);                  // boot self-detect on GPIO31 (E): M6809_CLKDET_*.
// Target-only bus-engine tuning (M6809CPU_bus.inl), applied at the next busAttach. Defaults: hold 30ns,
// close 85ns (the Dragon's fast ROM cycle), AVMA relaxed, read latch pre-fall; 6809 mode E = 1MHz,
// free-running.
void    M6809CPU_busSetTiming(uint16_t holdNs, uint16_t closeNs, bool avmaStrict, bool latchAtFall);
void    M6809CPU_busSetCrystal(uint32_t eHz, bool lockExtal);

// Core callbacks (installed by M6809CPU_init after m6809_init, which clears them).
t_Mc8 M6809CPU_cycle(void *context, t_Mc32 desc, t_Mc8 data);
t_Mc8 M6809CPU_lines(void *context);
// The lines as M6809CPU_lines would report them, without consuming an edge or waiting (Core 0 views).
t_Mc8   M6809CPU_linesPeek(t_M6809CPU *cpu);
uint8_t M6809CPU_busLinesPeek(t_M6809CPU *cpu);

// Read shadow (phase 6, M6809CPU_shadow.inl). Persona key "shadow": "off" (default) | "on" | "verify".
#define M6809_SHADOW_OFF           0
#define M6809_SHADOW_ON            1
#define M6809_SHADOW_VERIFY        2
extern volatile uint8_t  g_m6809ShadowMode;
extern volatile uint32_t g_m6809ShadowHits, g_m6809ShadowFills, g_m6809ShadowMismatch, g_m6809ShadowInvals;
void M6809CPU_shadowSetMode(uint8_t mode);
void M6809CPU_shadowInvalidate(uint16_t lo, uint16_t hi);
void M6809CPU_shadowCorrect(uint16_t addr, uint8_t hostVal);
void M6809CPU_shadowHostReset(void);
// Target bus-layer statistics (M6809CPU_bus.inl; not in the simulators' bus layers).
extern volatile uint32_t g_m6809BusTimeouts, g_m6809BusLatchSkips, g_m6809BusStateSwitch;
extern volatile uint32_t g_m6809BusSpecHit, g_m6809BusSpecMiss, g_m6809BusAbsorbed, g_m6809BusVerified;
extern volatile uint32_t g_m6809BusCapLost, g_m6809BusPostWaits;

// Memory-model helpers: internal map access and the JSON lookups.
uint8_t M6809CPU_readMem(t_M6809CPU *cpu, uint16_t addr, uint32_t membankptr);
bool    M6809CPU_writeMem(t_M6809CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t data);
bool    M6809CPU_configMemoryFromJSON(t_M6809CPU *cpu, cJSON *memorymap, size_t items);
bool    M6809CPU_configDriversFromJSON(t_M6809CPU *cpu, cJSON *driversmap, size_t driversCount);
uint8_t M6809CPU_getMemoryType(const char *input);
t_MemoryFunc  M6809CPU_getMemoryFunc(const char *funcName);
t_MemoryTask  M6809CPU_getMemoryTask(const char *taskName);
t_VirtualFunc M6809CPU_getVirtualFunc(const char *funcName);
void M6809CPU_taskMirrorPhysicalToInternalRAM(t_M6809CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);
void M6809CPU_taskMirrorInternalRAMToPhysical(t_M6809CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);

// Single bus cycles for Core 0 (debug shell, memory tasks). The caller must own the bus: Core 1 held.
uint8_t M6809CPU_fetchPhysicalMem(t_M6809CPU *cpu, uint16_t addr);
uint8_t M6809CPU_readPhysicalMem(t_M6809CPU *cpu, uint16_t addr);
bool    M6809CPU_writePhysicalMem(t_M6809CPU *cpu, uint16_t addr, uint8_t data);

#ifdef INCLUDE_DBGSH
// Instruction-byte capture, filled in by the cycle callback on Core 1 and read by the debug shell.
extern volatile uint8_t  g_dbgInstrBytes[4];
extern volatile uint8_t  g_dbgInstrLen;
extern volatile uint16_t g_dbgBusFetchAddr;
#endif

extern void (*g_core0ServiceHook)(void);     // Core 0 main-loop service for virtual devices.
extern void (*g_hostResetHook)(t_M6809CPU *cpu);   // virtual devices on the reset line (NULL = none).
// Persona start-up work still running on Core 0 (a counter: each piece adds one at Core 1 init and its
// Core 0 job takes it away). The Core 1 loop does not start the CPU while it is non-zero (10s ceiling).
extern volatile uint8_t g_m6809StartHold;

#endif  // M6809CPU_H
