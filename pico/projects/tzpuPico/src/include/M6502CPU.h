/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6502CPU.h
// Created:         July 2025
// Author(s):       Philip Smart
// Description:     M6502 CPU
//                  This file contains the struct and functions used in creating a virtual M6502 which is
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

#ifndef M6502CPU_H
#define M6502CPU_H

#pragma GCC optimize("O2")

#include "M6502.h"
#include <pico/stdlib.h>
#include <pico/printf.h>
#include <pico/util/queue.h>   // queue_t — inter-core request/response channel.
#include "hardware/pwm.h"
#include "cJSON.h"
#include "debug.h"
#include "flash_ram.h"         // t_FlashAppConfigHeader — per-app flash configuration.
#include "dbghooks.h"          // t_DbgShellHooks + DBG_* sizes, shared with the Z80 side.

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

// Debug macro
#ifdef DEBUG_SPEC
#define DBG_SPEC(...) printf(__VA_ARGS__)
#else
#define DBG_SPEC(...)
#endif

// Constants
#define MEMORY_PAGE_BANKS          64              // Number of memory page banks, ie. 64 x 64K.
#define MEMORY_PAGE_SIZE           65536           // Size of a MEMORY page, normally the address space of the M6502.
#define MEMORY_BLOCK_SIZE          512             // Size of a switchable memory block.
#define MEMORY_PAGE_BLOCKS         MEMORY_PAGE_SIZE / MEMORY_BLOCK_SIZE  // Number of blocks in a 64K MEMORY page. ie. 64 x 1K blocks.
#define MEMORY_PAGE_GRANULARITY    1               // Smallest memory item within the page.
#define IO_PAGE_SIZE               65536           // Size of an IO page (max addressing space for M6502 IO).

#define MEMBANK_TYPE_UNKNOWN       0x00            // Undefined.
#define MEMBANK_TYPE_PHYSICAL      0x01            // Memory bank is real physical RAM or ROM, access via M6502 socket.
#define MEMBANK_TYPE_PHYSICAL_VRAM 0x02            // Memory bank is real physical VRAM, access via M6502 socket, wait states may apply.
#define MEMBANK_TYPE_PHYSICAL_HW   0x04            // Memory bank is real physical Hardware, access via M6502 socket.
#define MEMBANK_TYPE_RAM           0x08            // Memory bank is contained in PSRAM as r/w memory.
#define MEMBANK_TYPE_VRAM          0x10            // Memory bank is contained in PSRAM as mirror VRAM in hardware, it is r/w memory and may have wait states applied.
#define MEMBANK_TYPE_ROM           0x20            // Memory bank is contained in PSRAM as read-only memory.
#define MEMBANK_TYPE_FUNC          0x40            // Memory bank is resolved via a function potentially providing virtual resources.
#define MEMBANK_TYPE_PTR           0x80            // Memory bank is split into pointers, each pointing to Physical, RAM or ROM memory.
// VIRTUAL RAM window tag on a PHYSICAL block's entry: bit 23 sits above the 23-bit RAM offset (every
// user masks & 0x7FFFFF) and below the type byte (>> 24), so it changes no address and no type test.
// The inlined read/write paths test it on the entry they already hold in a register - no load of
// g_virtRamHi per access. Set/cleared by M6502CPU_virtArm; M6502CPU_virtTag() for a block remap.
#define MEMBANK_FLAG_VIRT          (1u << 23)
#define IO_TYPE_PHYSICAL           0x01            // IO bank is a real physical device, access via M6502 socket.

// Options — CPU variant, stored in t_M6502.options.
//
// The 6502 and the 6512 are the same processor above the pins: identical registers, identical
// instruction set (including the undocumented opcodes) and identical cycle timing. The one
// difference is clocking, and it is a pin-direction difference only:
//
//   6502  pin 37 = PHI0 in,  pin 3 = PHI1 out, pin 39 = PHI2 out — we generate PHI1/PHI2 from PHI0
//   6512  pin 37 = PHI2 in,  pin 3 = PHI1 in,  pin 39 = n/c      — the host supplies both phases
//         (the 65SC12 in the BBC Master 128 is this pinout; measured there, Oct 2026: pin 37 = 2MHz,
//         pin 39 silent)
//
// So the variant selects a PIO clock program and a set of pin directions (see
// M6502CPU_applyCpuModel: for a 6512 the host's PHI2 on CLK0 is repeated onto CLK2_IN for the bus
// state machines); nothing in the M6502.c emulation core varies.
#define M6502_MODEL_MOS_6502       0x01            // Standard MOS 6502 — on-chip clock generator, PHI0 input.
#define M6502_MODEL_MOS_6512       0x02            // MOS 6512 — no clock generator, PHI1/PHI2 supplied by the host.
#define M6502_MODEL_CMOS           0x04            // 65C02/65C12 — CMOS core (combines with the clocking bit:
                                                   // 65C02 = 6502-style clocking, 65C12 = 6512-style, the Master's CPU).
#define M6502_MODEL_MOS_6510       0x08            // MOS 6510 (Commodore 64, PICO6510 board) — the NMOS 6502 core with 6502
                                                   // clocking (PHI2 generated from PHI0, on GPIO29 here), no PHI1/SYNC/S.O.,
                                                   // and the on-chip 6-bit I/O port at $0000 (DDR) / $0001 (data) driving
                                                   // P0-P5 (M6502_PIN_P0..P5). See M6502CPU_applyCpuModel / M6502CPU_port6510Init.

// Number of 6502 cycles executed per pass of the Core 1 emulation loop. The loop services external
// signals (Core 0 hold, reset, driver polling) between slices, so this trades emulation throughput
// against signal response latency. Core 0 multiplies emulLoopCount by this to derive the effective
// emulation speed reported in the INF payload — the two must stay in step.
#define M6502_CYCLES_PER_LOOP      1024

// Macros to help with the PIO. The API methods have extra overhead checking for parameters, these macros boil it down
// to the bare minimum.
#define PUSH_INSTR_W(pio, sm, instr)   {                                                                      \
                                           while ((pio->fstat & (1u << (PIO_FSTAT_TXFULL_LSB + (sm)))) != 0)  \
                                             tight_loop_contents();                                           \
                                           pio->txf[(sm)] = (instr);                                          \
                                       }
#define PUSH_INSTR(pio, sm, instr)     pio->txf[(sm)] = (instr);
#define PUSH_FIFO(pio, sm, data)       pio->txf[(sm)] = (data);
#define WAIT_TX_FIFO_EMPTY(pio, sm)    while ((pio->fstat & (1u << (PIO_FSTAT_TXEMPTY_LSB + (sm)))) == 0)     \
                                         tight_loop_contents();
#define WAIT_RX_FIFO_HAS_DATA(pio, sm) while ((pio->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + (sm)))) != 0)     \
                                         tight_loop_contents();
#define GET_IRQ_STATE(pio, pirq)       (pio->irq & (1u << (pirq)))
#define CLEAR_IRQ(pio, pirq)           pio->irq = (1u << (pirq));
#define POP_FIFO(pio, sm)              (pio->rxf[(sm)])
#define WAIT_IRQ_SET(pio, pirq)        while ((pio->irq & (1u << (pirq))) == 0)                               \
                                         ;
#define WAIT_IRQ_CLEAR(pio, pirq)      while ((pio->irq & (1u << (pirq))) != 0)                               \
                                         ;
// <end of busrq pin values>|<end of busrq pin dirs>|<start of busrq pin values>|<start of busrq pin dirs>
// MSB->/IORQ | /MREQ | /RFSH | /M1 | /HALT | /BUSACK | /WR | /RD
//        0       0       0      1      1       1        0     0     - Start pindirs
//        1       1       1      1      1       0        1     1     - Start pin values
//        1       1       1      1      1       1        1     1     - End pindirs
//        1       1       1      1      1       1        1     1     - End pin values
// R2v2 ladder word {instr:16 | ~addr:16}: the addr SM EXECUTES the top halfword. READ/fetch
// words carry 'set y, count-1' (0xE040|cnt); WRITE words carry g_wrJmpInstr ('jmp wdrive', which
// skips the read-latch irq4 = no capture/no debt/no coalescing). See m6502_addr in M6502.pio.
#define M6502_ADDR_RD(naddr, cntm1)  ((((uint32_t) 0xE040u | (uint32_t)(cntm1)) << 16) | (uint16_t)(naddr))
// OPCODE-FETCH word: a read word whose exec instruction also carries SYNC high through side-set
// (g_fetchSyncBits = 0x1800 when the address SM runs with the optional SYNC side-set - the 6512
// host - else 0 and the word is a plain read). The Master's memory controller latches "code is
// executing in $C000-$DFFF" from SYNC cycles to steer VDU accesses to the shadow screen.
extern volatile uint16_t g_fetchSyncBits;
// Steered shadow windows (BBC Master host): window idx [lo,hi) is primary RAM normally, 'alt' = the
// host has steered it to its alternate RAM (LYNNE / HAZEL). See the comment in M6502CPU.c.
void M6502CPU_steerWindowSet(uint8_t idx, uint16_t lo, uint16_t hi, bool altExcl);   // altExcl: the alternate RAM is never shadowed.
void M6502CPU_steerWindow(uint8_t idx, bool alt);
extern volatile uint8_t g_mosExec, g_accXBit, g_accEBit;
#define M6502_ADDR_FETCH(naddr, cntm1) ((((uint32_t) (0xE040u | g_fetchSyncBits) | (uint32_t)(cntm1)) << 16) | (uint16_t)(naddr))

#define SERVICE_REQUESTS()                                                                                    \
    /* SINGLE MMIO READ per call (was up to 4): the flags are sticky until their SMs clear them,  \
       so one snapshot is sufficient - and it doubles as the per-instruction /IRQ LEVEL sample    \
       (g_irqFlagsCache) that m6502IrqLinePoll reads WITHOUT its own MMIO access. Sampling /IRQ   \
       once per instruction at the opcode fetch matches real-6502 semantics (level-triggered,     \
       the VIA holds the line until serviced). NB: outer parentheses load-bearing (precedence). */\
    {                                                                                                         \
        uint32_t _irqf = pio_1->irq;                                                                          \
        g_irqFlagsCache = _irqf;                                                                              \
        if ((_irqf & ((1u << 6) | (1u << 5) | (1u << 4))) != 0)                                               \
        {                                                                                                     \
            WAIT_TX_FIFO_EMPTY(pio_1, smCycle);                                                               \
            if ((_irqf & (1u << 6)) != 0)                                                                     \
            {                                                                                                 \
                /* R2v3: NO data-SM word here - the data SM is pure R/W-slaved now; a pushed   \
                   word would pair with the NEXT WRITE's envelope and corrupt it. */                          \
                m6502PushAddr(M6502_ADDR_RD(0x0000u, 0));                                                         \
                CLEAR_IRQ(pio_0, 0);                                                                          \
            }                                                                                                 \
                                                                                                              \
            if (cpu->interrupt == false && (_irqf & (1u << 5)) != 0)                                          \
            {                                                                                                 \
                cpu->interrupt = true;                                                                        \
                M6502CPU_irq(&cpu->_M6502);                                                                   \
            }                                                                                                 \
                                                                                                              \
            if (cpu->nmi == false && (_irqf & (1u << 4)) != 0)                                                \
            {                                                                                                 \
                cpu->nmi = true;                                                                              \
                M6502CPU_nmi(&cpu->_M6502);                                                                   \
            }                                                                                                 \
        }                                                                                                     \
    }

extern volatile uint32_t g_irqFlagsCache;   // pio_1->irq snapshot from the last SERVICE_REQUESTS.
// Engine switches as ONE aligned word: [0] shadow-serve, [1] fast opcode fetch, [2] read phase
// (2 = latch). The old names are aliases (writers unchanged); M6502_ENGSW_BRSERVE tests the
// branch-target-serve condition (serve != 0 && fetch != 0 && phase == 2) with a single 32-bit load.
extern volatile uint8_t  g_engSw[4];
#define g_dbgServe       (g_engSw[0])
#define g_dbgPipeFetch   (g_engSw[1])
#define g_dbgReadPhase   (g_engSw[2])
#define M6502_ENGSW_BRSERVE()  ({ uint32_t _sw = *(volatile uint32_t *) g_engSw;                    \
                                  ((_sw & 0x0000FFu) != 0u) && ((_sw & 0x00FF00u) != 0u) &&        \
                                  ((_sw & 0xFF0000u) == 0x020000u); })
// Soft IRQ sources as ONE aligned word: [0] = virtual /IRQ line (the cassette ACIA), [1] = the device
// framework's cpu.IRQ net (devices.c), [2] = the 1 MHz bus devices (SCSI host adapter, teletext
// adapter), [3] spare. Each writer stores its own byte; the per-instruction IRQ test reads all four
// with a single 32-bit load (M6502_SOFTIRQ_ANY). The old names stay as aliases.
extern volatile uint8_t  g_m6502SoftIrq[4];
#define g_m6502VirtIrq   (g_m6502SoftIrq[0])
#define g_m6502DevIrq    (g_m6502SoftIrq[1])
#define g_m6502BusIrq    (g_m6502SoftIrq[2])
#define M6502_SOFTIRQ_ANY()  (*(volatile uint32_t *) g_m6502SoftIrq)

// Forward declare the t_M6502CPU structure, needed by the typedef declarations for function prototypes.
// NB: the tag and the typedef must name the SAME type. Previously the struct below was defined
// anonymously (typedef struct { ... } t_M6502CPU) while the callback typedefs referred to
// "struct t_M6502CPU" — a tag that was declared here and never completed. Every handler was
// therefore prototyped against a different, incomplete type to the one actually passed, which the
// compiler reported as an incompatible-pointer warning at each call site. Z80CPU.h uses the
// tag+typedef form for exactly this reason.
struct t_M6502CPU;
typedef struct t_M6502CPU t_M6502CPU;

// Forward declaration for the array to store ROM load addresses.
// As with t_M6502CPU above, the tag and the typedef must be the same type — the ROM config struct
// was defined anonymously while t_VirtualFunc referred to "struct t_drvROMConfig".
struct t_drvROMConfig;
typedef struct t_drvROMConfig t_drvROMConfig;

// Function pointer type for memory access
typedef uint8_t *(*t_MemoryFunc)(struct t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data);

// Function pointer type for memory task processing.
typedef uint8_t *(*t_MemoryTask)(struct t_M6502CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);

// Function pointer type for virtual driver feature processing.
typedef uint8_t *(*t_VirtualFunc)(struct t_M6502CPU *cpu, struct t_drvROMConfig *config);

// Function pointer type for a driver's periodic poll handler, called from the Core 1 emulation loop
// roughly every 250ms of host time. Mirrors t_PollFunc on the Z80 side.
typedef uint8_t (*t_PollFunc)(struct t_M6502CPU *cpu);

// Structure of the internal RP2350 RAM, fast RAM, which is used to initially subdivide the M6502 Address space. Advantage is speed when address space is not complicated.
//                                                                     31:24           23:0
// M6502 Address = 0x0055 -> membankPtr[0x0055 / MEMORY_BLOCK_SIZE] -> <Memory Type>  <Address>
//                                                                   7 6 5 4 3 2 1 0
//                                                                   | | | | | | | |_> PHYSICAL - MOS6502 Physical Address space
//                                                                   | | | | | | |___> RAM      - PSRAM
//                                                                   | | | | | |_____> ROM      - PSRAM (Write blocked)
//                                                                   | | | | |_______> FUNC     - C Function at FlashRAM setup in memioPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)]
//                                                                   | | | |_________> PTR      - Pointer, lookup in memPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)], recurse back into memPtr to arrive at a PHYSICAL/RAM/ROM/FUNC destination.
//                                                                   | | |___________> RESERVED
//                                                                   | !_____________> RESERVED
//                                                                   |_______________> RESERVED
//
typedef struct
{
    uint32_t membankPtr[MEMORY_PAGE_BLOCKS];
} t_SRAM;

// Struture of the block of RAM allocated within the PSRAM IC used to provide banking and internal
// CPU RAM.
// RAM - large pool of memory (4MB) conceptually split into Banks x 64K. This is just for allocation as a bank can be sub-divided by the concept of memory bank pointers.
// memPtr - Array of 64K 32bit pointers (membankPtr). Used to dynamically change a M6502 address space by subdividing it where each byte can point to any byte within RAM/Physical/Virtual.
//                                                                     31:24           23:0
//                                                                   <Memory Type>  <Address>
//                                                                  7 6 5 4 3 2 1 0
//                                                                  | | | | | | | |_> PHYSICAL - M6502 Physical Address space
//                                                                  | | | | | | |___> RAM      - PSRAM
//                                                                  | | | | | |_____> ROM      - PSRAM (Write blocked)
//                                                                  | | | | |_______> FUNC     - C Function at FlashRAM setup in memioPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)]
//                                                                  | | | |_________> PTR      - Pointer, lookup in memPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)], recurse back into memPtr to arrive at a PHYSICAL/RAM/ROM/FUNC destination.
//                                                                  | | |___________> RESERVED
//                                                                  | !_____________> RESERVED
//                                                                  |_______________> RESERVED
// memPtr example:
//          M6502 Address = 0x0000 -> membankPtr[(0x0000 / MEMORY_BLOCK_SIZE) = 0x00] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x0000 & MEMORY_BLOCK_SIZE)] -> RAM|0x010000 -> PSRAM[0x010000 + 0x0000]
//          M6502 Address = 0x0001 -> membankPtr[(0x0001 / MEMORY_BLOCK_SIZE) = 0x00] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x0001 & MEMORY_BLOCK_SIZE)] -> RAM|0x010000 -> PSRAM[0x010000 + 0x0001]
//          ..
//          M6502 Address = 0x03FF -> membankPtr[(0x03FF / MEMORY_BLOCK_SIZE) = 0x00] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x03FF & MEMORY_BLOCK_SIZE)] -> RAM|0x010000 -> PSRAM[0x010000 + 0x03FF]
//          M6502 Address = 0x0400 -> membankPtr[(0x0400 / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x0400 & MEMORY_BLOCK_SIZE)] -> PHYSICAL|0x00E400 -> PHYSICAL[0xE400]
//          ..
//          M6502 Address = 0x07FF -> membankPtr[(0x07FF / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x07FF & MEMORY_BLOCK_SIZE)] -> PHYSICAL|0x00F700 -> PHYSICAL[0xF700]
//          Switch physical to RAM just requires update of the membankPtr ptraddr value.
//          M6502 Address = 0x0400 -> membankPtr[(0x0400 / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000005 -> memPtr[(0x000005 << 10) | (0x0400 & MEMORY_BLOCK_SIZE)] -> RAM|0x020000 -> PSRAM[0x020000 + 0x0400]
//          ..
//          M6502 Address = 0x07FF -> membankPtr[(0x07FF / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000005 -> memPtr[(0x000005 << 10) | (0x07FF & MEMORY_BLOCK_SIZE)] -> RAM|0x020000 -> PSRAM[0x020000 + 0x07FF]
//          Many combinations are possible, even making each byte of the 64K address space in any location, physical, PSRAM or virtual depending upon the architecture being emulated.
// memioPtr - Array of 64K 32bit function pointers, ie. each byte in the M6502 address space can be serviced by a function within this application. The function is called if the membankPtr resolves to a FUNC <Memory type>.
// ioPtr    - Array of 64K 32bit function pointers. Each I/O location in the M6502 address space (64K because instructions output register B onto upper address bus) can be serviced by a function within this application.
//            If an I/O address is not Physical then it is serviced by a function allowing for virtual device drivers.
//
typedef struct
{
    uint8_t RAM[MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE];
    uint32_t memPtr[MEMORY_PAGE_SIZE];
    t_MemoryFunc memioPtr[MEMORY_PAGE_SIZE];
    t_MemoryFunc ioPtr[IO_PAGE_SIZE];
    //uint8_t     (*memioPtr[MEMORY_PAGE_SIZE])(bool read, uint16_t addr, uint8_t data);
    //uint8_t     (*ioPtr[IO_PAGE_SIZE])(uint16_t addr, uint8_t data);
} t_PSRAM;

// Struct for string-value pair
typedef struct
{
    const char *constant;  // String to compare against
    uint8_t value;         // Value to return on match
} t_StringValuePair;

// Struct for function name to function pointer mapping
typedef struct
{
    const char *funcName;  // Function name from JSON
    t_MemoryFunc funcPtr;  // Corresponding function pointer
} t_FuncMap;

// Struct for task name to function pointer mapping.
typedef struct
{
    const char *taskName;  // Task name from JSON
    t_MemoryTask taskPtr;  // Corresponding function pointer
} t_TaskMap;

// Struct for virtual driver name to function pointer mapping.
typedef struct
{
    const char *virtualFuncName;   // Virtual function name from JSON
    t_VirtualFunc virtualFuncPtr;  // Corresponding function pointer
} t_VirtualFuncMap;

// Struct for storing a set of locations to extract data from a file @ position and save it into internal RAM
// to represent a ROM image in a Banked ROM/RAM location.
typedef struct
{
    uint32_t position;  // Position within the file where the data should be taken and loaded into bank:addr.
    uint32_t addr;      // Address in a RAM bank where to place the file data.
    uint16_t bank;      // RAM Bank in which addr is located.
    uint32_t size;      // Number of bytes to copy into RAM at bank:addr.
} t_drvROMLoadAddr;

// Struct for storing data of a ROM to be used by a driver.
struct t_drvROMConfig
{
    char *romFile;              // Name of ROM file.
    int romAddrCount;           // Number of load addresses for this file.
    t_drvROMLoadAddr *romAddr;  // Struct array of load addresses to slice the ROM into internal memory banks.
};

// Struct for storing address remapping data. Mirrors the picoZ80 t_addrReMap.
//
// NB: there is deliberately no t_ioReMap counterpart here. The 6502 has no separate I/O address
// space — peripherals are memory mapped — so an interface's base "port" is just an address, and
// relocating it is an address remap. See t_ifParam.baseAddr below.
typedef struct
{
    uint16_t srcAddr;  // Source address to be remapped.
    uint16_t size;     // Size of address range to be remapped.
    uint16_t dstAddr;  // Destination address where source will be remapped.
} t_addrReMap;

// Struct for storing interface configuration parameters.
// Each param entry is a key/value pair — the key determines the parameter type.
typedef struct
{
    char *file;        // "file" key: name of a file required by the interface.
    char *ip;          // "ip" key: IP address string, e.g. "192.168.1.210:6800".
    int   baseAddr;    // "port" key: base address of the memory-mapped interface (0 = driver default).
} t_ifParam;

// Struct for storing a drivers interface configuration.
typedef struct
{
    const char     *name;          // Name of interface.
    bool            isPhysical;    // Is this a physical interface or a virtual one?
    int             romCount;      // Number of ROM's for this interface.
    t_drvROMConfig *romConfig;     // Struct array of ROM descriptions and configuration.
    int             addrMapCount;  // Number of address remaps for this interface.
    t_addrReMap    *addrMap;       // Struct array of address remapping descriptors.
    int             ifParamCount;  // Number of parameters for this interface.
    t_ifParam      *ifParam;       // Struct array of interface parameters.
} t_drvIFConfig;

// Struct for storing a drivers detail.
typedef struct
{
    const char     *name;          // Name of the driver. 1:1 mapping with t_VirtualFuncMap.virtualFuncName
    bool            isPhysical;    // Should the driver use physical mappings (ROM/RAM etc) or virtual?
    int             romCount;      // Number of driver-level ROM's (e.g., system ROM replacement).
    t_drvROMConfig *romConfig;     // Struct array of driver-level ROM descriptions.
    int             ifCount;       // Number of interfaces stored.
    t_drvIFConfig  *ifConfig;      // Driver interface configuration. Each driver can have multiple optional interfaces.
    t_PollFunc      pollPtr;       // Optional periodic poll handler, called from the Core 1 loop (NULL = none).
} t_drvConfig;

// Struct for storing the list of drivers.
typedef struct
{
    int drvCount;         // Number of drivers in array,
    t_drvConfig *driver;  // Configuration for a single driver.
} t_drivers;

// Structure to group together control variables and structures relevant to the M6502 Emulation module.
//
// The fields from hostClkHz downwards are the contract the shared support layer relies on — see
// include/cpu.h. Keep them named identically to their t_Z80CPU counterparts so ESP.c can stay
// single-sourced across both products.
struct t_M6502CPU
{
    t_M6502 _M6502;      // Main M6502 Emulation context, encapsulates the M6502 Emulator state.
    t_SRAM _SRAM;        // Fast RAM - quickest RAM which is RP2350's 'limited' main memory.
    t_PSRAM *_PSRAM;     // PSRAM - Slower RAM as it is accessed via SPI, used for banked RAM and general storage etc.
    t_drivers _drivers;  // Handle to array of structures to specify active drivers and their configuration.
    bool nmi;            // Non-Maskable interrupt state, true = nmi active.
    bool interrupt;      // Maskable interrupt state, true = interrupt active.
    bool halt;           // Halt state, true = active.

    // Inter-core command channel. Core 1 runs the emulation, Core 0 services file/disk I/O and
    // the ESP32 link; requests flow 1->0 and responses 0->1.
    queue_t requestQueue;
    queue_t responseQueue;

    // Pointer to flash app config header (set by persona driver, used by interface drivers for ROM access).
    t_FlashAppConfigHeader *appConfig;

    // Core 0 needs to stop Core 1 touching the bus when it wants physical access itself.
    volatile bool hold;        // Hold CPU processing.
    volatile bool holdAck;     // Hold confirmation flag.
    volatile bool forceReset;  // Force a CPU reset asynchronously.

    // Reported to the ESP32 in the INF payload and rendered by the web GUI.
    uint32_t hostClkHz;            // Measured host clock frequency in Hz (CLK0, measured at boot).
    uint32_t emulSpeedHz;          // Effective emulation speed in Hz (computed from the 6502 cycle counter).
    int32_t  floppyDriveCount;     // Floppy drives the active FDC driver actually exposes (0 = unknown -> web GUI shows all).
    int32_t  quickDiskDriveCount;  // QD drives the active QD interface exposes when VIRTUAL (0 = none/physical).
    bool     cmtActive;            // True when a VIRTUAL cassette interface is active.
    bool     floppyReal;           // Runtime deck mode of the FDC: false = virtual, true = real passthrough.
    bool     qdReal;               // Runtime deck mode of the QD unit: false = virtual, true = real passthrough.
    int32_t  floppySides;          // Sides per virtual floppy drive (1; 2 = the web GUI offers Side A/B slots per drive).

    volatile uint32_t emulLoopCount;  // Incremented by Core 1 after each m6502_run() call (32-bit, atomic on ARM).

    // ---- 6502 execution stall monitor ------------------------------------------------------------
    // Field-for-field mirror of t_Z80CPU.stallMon (ported from BaseZ80), kept CPU-neutral. Runs wholly
    // on Core 0 from a 250us repeating timer, sampling emulLoopCount (which Core 1 already increments),
    // so the emulation hot path gains NOTHING - no timing calls, no markers, no counters. A gap between
    // increments is a window in which the 6502 issued no bus cycles: a slow slice, or - if it never
    // closes - a frozen emulation. The 6502 has no /RFSH DRAM concern, but the same gap distribution is
    // the cleanest way to tell "we stalled" from "the host is running corrupted code".
    //
    // Granularity differs by build: the debug shell runs one instruction per m6502_run() call, the
    // release build M6502_CYCLES_PER_LOOP. What matters is the GAP DISTRIBUTION - a healthy baseline
    // with a much larger maximum - not any single sample.
    struct {
        bool     enabled;              // Sampler running.
        uint32_t lastLoop;             // Last emulLoopCount seen by the sampler.
        uint32_t lastChangeUs;         // When it last moved.
        uint32_t maxGapUs;             // Longest gap between increments (the worst stall).
        uint32_t maxGapAtMs;           // Time since boot when that happened.
        uint32_t minGapUs;             // Shortest gap - the healthy baseline for this build.
        uint32_t gapsOver4ms;          // Gaps past a 4ms threshold.
        uint32_t gapsOver10ms;
        uint32_t gapsOver50ms;
        uint32_t gapCount;             // Gaps measured.
        uint32_t startMs;              // When monitoring began.
        uint32_t reportGapUs;          // A new worst gap the main loop has yet to report (0 = none).
        bool     frozenReported;       // "6502 not executing at all" already announced for this freeze.
        uint32_t resetHeldSamples;     // Samples of the open gap during which the host held /RES low (the sampler sees it even while the main loop is blocked).
        uint32_t windowMaxUs;          // Worst gap within the current reporting window.
        uint32_t windowOver4ms;        // Gaps past the threshold within the current window.
        uint32_t windowSlices;         // Slices run within the current window (for the execution rate).
        uint32_t windowStartMs;        // When the current window opened.
    } stallMon;

    // Mirrors the DBE override the ESP32 drives (its GPIO38 -> U13A). The RP2350 has no line of
    // sight to that pin, so both sides derive it from the same persona configuration: true when
    // DBE must be ignored (a 6502 host, or a 6512 whose DBE is driven from PHI2 rather than being
    // used as a bus grant).
    bool dbeOverride;

    // I/O address parking (vanilla-core, config-driven). When a persona's memory map declares
    // PHYSICALHW regions, any access into one is followed by re-pointing the address bus at
    // ioParkAddr, so the bus never lingers on a side-effect register between (slow) emulated ops -
    // approximating the real chip, whose address moves every cycle. Without a config the
    // TRANSITIONAL compiled-in default applies (see m6502ParkAddressAfterIO).
    // Phase-0 pipeline test harness (PIPELINE_REDESIGN.md): the debug shell requests a Core-1-paced
    // mixed bus-op pattern (the access rhythm that reproduces pipeline corruption where memtest's
    // uniform Core-0 pattern cannot); Core 1 services it in its loop and posts the results here.
    volatile uint32_t pipeTestReq;       // iterations requested (0 = idle)
    volatile uint32_t pipeTestErrors;    // mismatch count from the last run
    volatile uint32_t pipeTestOps;       // bus operations executed
    volatile uint8_t  pipeTestDone;      // 1 = results valid
    volatile uint8_t  pipeTestRunning;   // 1 = Core 1 is executing the test now
    volatile uint32_t pipeTestFail[8];   // first failures: (addr<<16)|(expected<<8)|got
    volatile uint8_t  pipeTestFailPat[8];// pattern id of each failure; bit7 = re-read matched (transient)
    volatile uint16_t pipeTestMask;      // bit n = run pattern n; 0 = full mix (all patterns)
    volatile uint8_t  pipeTestStop;      // 1 = stop at the first failure, preserving bus evidence

    uint16_t prefetchAddr;       // pipelined opcode fetch: target of the in-flight issue.
    uint8_t  prefetchFast;       // 1 = fast-path fetch in flight; 0 = deferred (collect fetches).
    uint8_t  prefetchIsOpcode;   // 1 = opcode fetch (SYNC-class duties); 0 = operand byte.

    bool     ioParkFromConfig;   // true = a config declared PHYSICALHW region(s); park by membank type.
    uint16_t ioParkAddr;         // park target; default $FFFC (reset vector - mapped ROM on any
                                 // bootable 6502 system) for config personas, $C000 transitional.

    #ifdef INCLUDE_DBGSH
    // --- Debug / ICE support (written by Core 0, read by Core 1) ---
    //
    // Field-for-field identical to the block in t_Z80CPU, deliberately: the debug shell is a single
    // CPU-neutral dbgsh.c, and keeping the names the same is what lets its breakpoint, single-step
    // and trace code compile unchanged against either CPU. The sizes come from dbghooks.h.
    volatile bool     dbgBpActive;             // True if any breakpoint is set — Core 1 checks this flag.
    volatile bool     dbgBpHit;                // True when Core 1 hits a breakpoint (Core 0 reads and clears).
    volatile uint16_t dbgBpHitAddr;            // PC value at breakpoint hit.
    uint16_t          dbgBpAddr[DBG_MAX_BP];   // Breakpoint addresses.
    bool              dbgBpUsed[DBG_MAX_BP];   // True if slot has a breakpoint set.
    int               dbgBpCount;              // Number of active breakpoints.
    volatile int      dbgStepCount;            // >0: Core 1 executes N instructions then re-holds. 0 = normal run.
    volatile uint32_t dbgBpSkipAddr;           // One-shot: PC to execute WITHOUT breaking (resume off a bp). DBG_BP_NONE = none.
    volatile bool     dbgCaptureInstr;         // True = callbacks capture instruction bytes.
    volatile bool     dbgTraceEnabled;         // True = Core 1 records PC+opcode into trace ring.
    volatile uint32_t dbgTraceHead;            // Write index into trace ring (wraps at DBG_TRACE_SZ).
    volatile uint32_t dbgTraceCount;           // Total entries written (for wrap detection).
    uint32_t          dbgTrace[DBG_TRACE_SZ];  // Ring buffer: [31:16]=PC, [15:8]=opcode, [7:0]=flags(P register).

    // Fetch corruption detection — re-reads physical memory to verify the fetched opcode.
    volatile bool     dbgVerifyEnabled;        // True = verify EVERY fetch (doubles bus traffic).
    volatile uint32_t dbgCorruptCount;         // Total corruptions detected.
    volatile uint32_t dbgCorruptHead;          // Write index into corruption log.
    uint32_t          dbgCorrupt[DBG_CORRUPT_SZ];  // Log: [31:16]=PC, [15:8]=fetched, [7:0]=verified.

    // Driver-registered debug hooks for machine-specific trace commands.
    t_DbgShellHooks   dbgHooks;
    #endif
};

// Public function prototypes
t_M6502CPU *M6502CPU_init(void);
int M6502CPU_init_pio(void);
void M6502CPU_deinit(t_M6502CPU *cpu);
// cfgAppNo selects the flash partition's configuration from the "6502" array, exactly as
// Z80CPU_configFromJSON selects from "z80". Index 0 is the bootloader slot; personas are 1 and 2.
// configFromJSON reads the config from FLASH (no ESP) - the Z80 model; configFromParsedRoot is the
// shared parser body taking an already-parsed rp2350 tree (used by the flash path and the apply path).
bool M6502CPU_configFromJSON(t_M6502CPU *cpu, int cfgAppNo);
int  M6502CPU_flashRomRead(t_M6502CPU *cpu, const char *fileName, uint8_t *dest, int maxLen);
int  M6502CPU_flashRomReadOfs(t_M6502CPU *cpu, const char *fileName, uint8_t *dest, int maxLen, uint32_t ofs);
bool M6502CPU_configFromParsedRoot(t_M6502CPU *cpu, cJSON *configRoot, int cfgAppNo);
bool M6502CPU_parseJSONStore(t_M6502CPU *cpu, cJSON *configRoot, uint8_t cfgApp, char *json);  // config -> FLASH
void M6502CPU_cpu_init(t_M6502CPU *cpu);   // Core-1 init: flash config -> clock model -> drivers -> host reset.
void M6502CPU_InitDrivers(t_M6502CPU *cpu);
void M6502CPU_reset(t_M6502CPU *cpu);
void M6502CPU_cpu(t_M6502CPU *cpu);
void M6502CPU_applyCpuModel(t_M6502CPU *cpu);
bool M6502CPU_busReleased(t_M6502CPU *cpu);
// MOS 6510 on-chip I/O port ($0000 DDR / $0001 data). Init arms it from the configured model (called by
// M6502CPU_applyCpuModel, board and sim); State reports it for the debug shell (false = not a 6510).
extern volatile uint8_t g_port6510;
extern uint8_t g_portBusCycle;
void    M6502CPU_port6510Init(t_M6502CPU *cpu);
bool    M6502CPU_port6510State(uint8_t *ddr, uint8_t *data, uint8_t *pins);
// The hooks, called by the bus functions (M6502CPU_readPhysicalMem / writePhysicalMem on the board and in
// the simulator, readMem / writeMem for a PSRAM-mapped block 0): RD is true for a $0000/$0001 read that
// the port answers (not while its own bus cycle runs), WR for a write it latches after the bus cycle.
#define M6502_PORT6510_RD(a)  (__builtin_expect((uint16_t) (a) < 2u, 0) && g_port6510 && !g_portBusCycle)
#define M6502_PORT6510_WR(a)  (__builtin_expect((uint16_t) (a) < 2u, 0) && g_port6510)
uint8_t M6502CPU_port6510Read(t_M6502CPU *cpu, uint16_t address);
void    M6502CPU_port6510Write(uint16_t address, uint8_t value);

// Execution stall monitor (ported from BaseZ80, CPU-neutral). Start() arms a Core-0 repeating timer
// that samples emulLoopCount; Poll() must be called from the Core-0 main loop (NOT the timer IRQ,
// because it calls debugf which takes a mutex the main loop may hold) to emit SLOW SLICE / FROZEN
// reports; Reset() re-baselines the counters. See t_M6502CPU.stallMon.
void M6502CPU_stallMonStart(t_M6502CPU *cpu);
void M6502CPU_stallMonReset(t_M6502CPU *cpu);
void M6502CPU_stallMonPoll(t_M6502CPU *cpu);

// Recompute the bus read-settle (g_dbgReadSettle) in PIO cycles from the live system clock, so the
// fixed ~ns skew compensation holds across clock changes (e.g. config.json raising the core to 330MHz).
// Call after any set_sys_clock change. No-op in the sim build. See M6502_READ_SETTLE_NS in M6502CPU.c.
void M6502CPU_applyReadTiming(void);
void M6502CPU_setLadderRungs(uint32_t n);           // ladder width 1-4 (dbgsh `buspipe rungs`).
void M6502CPU_setAddrSetup(uint32_t cyc);           // fall-to-address-drive gap 0-31 PIO cyc (dbgsh `addrsetup`).
bool M6502CPU_setPhi2Rise(uint32_t ns);             // 6512 mode: the PHI2 copy's rise, ns after the host's fall (dbgsh `phi2rise`).
uint32_t M6502CPU_getPhi2Rise(void);
void M6502CPU_setWriteOrder(bool addrFirst);        // wdrive order: false = R/W then address (6502), true = address first.
void M6502CPU_setRung1Delay(uint32_t d);            // first ladder rung's poll delay 0-31 PIO cyc (dbgsh `rungdelay`).
void M6502CPU_setLatchBelt(bool on);                // read latch's settle-to-low wait (dbgsh `latchbelt`); 6502 latch only.
void M6502CPU_setLatchAge(uint32_t d);              // 6512 latch pass delay 0-31 PIO cyc (dbgsh `latchage`).
void M6502CPU_setLatch6512(bool on);                // select the read latch program (dbgsh `latch6512`).
uint32_t M6502CPU_clockCapture(uint32_t *buf, uint32_t words, uint32_t src, uint32_t load);
                                                    // dbgsh `clkcap`: 1-bit sampler; src 0 = CLK0 (pin 37), 1 = CLK2_IN copy, 2 = CLK1_IN (pin 3);
                                                    // load 0 idle, 1 PSRAM reads, 2 flash reads during the capture. Returns ps/sample.
bool     M6502CPU_setClockFly(bool on);             // 6512 mode: flywheel copy on/off (dbgsh `clkfly`).
bool     M6502CPU_getClockFly(void);
bool     M6502CPU_setFlyFall(uint32_t ns);          // 6512 flywheel: the copy's fall delay after the host's, ns (dbgsh `flyfall`).
uint32_t M6502CPU_getFlyFall(void);
bool     M6502CPU_setDbeDrive(bool on);             // 6512 mode: RP2350 drives the DBE node high (dbgsh `dbedrive`, config "dbedrive").
bool     M6502CPU_getDbeDrive(void);
bool     M6502CPU_setClockDrive(uint32_t mA, bool fast);   // 6512 mode: GPIO29 (pin-39 node) pad drive (dbgsh `clkdrive`).
void     M6502CPU_getClockDrive(uint32_t *mA, bool *fast);
bool     M6502CPU_traceStalled(void);               // last clkcap/bustrace saw PIO RXSTALL (M6502CPU_traceStallAt says at which DMA word).
int32_t  M6502CPU_traceStallAt(void);
bool     M6502CPU_clockCopyPark(void);              // 6512 mode, held: stop driving the pin-39 node (dbgsh `clkcap quiet`, `pin39probe`).
void     M6502CPU_clockCopyResume(void);
void     M6502CPU_pin39Probe(uint32_t *onesDown, uint32_t *onesUp, uint32_t *onesNone);
uint32_t M6502CPU_busTrace(t_M6502CPU *cpu, uint16_t addr, int wrByte, uint pinB, uint32_t *bufA, uint32_t *bufB, uint32_t words,
                           uint32_t *posW, uint32_t *posR, uint8_t *rd, uint pinA);   // pinA 0 = the host clock
                                                    // dbgsh `bustrace`: two lock-step 1-bit samplers (pin 37 + pinB) around a held write+read of addr.
bool M6502CPU_setClockLock(uint32_t ns);            // 6512 mode: clock follower edge lockout, ns (dbgsh `clklock`).
uint32_t M6502CPU_getClockLock(void);
extern volatile uint32_t g_phi2ReturnHz;            // clock measured on the pin-39 return at boot (0 = silent).

#ifdef INCLUDE_DBGSH
// Description of one PIO state machine driving the 6502 bus interface. Exported so the debug
// shell's 'piodbg' can report where each program was loaded and whether its machine is running,
// without duplicating the SM assignment that M6502CPU.c owns.
typedef struct
{
    const char *name;      // "addr", "data", "cycle", "so", "irq", "nmi", "clock"
    const char *purpose;   // One-line description for the dump.
    uint8_t     pioIdx;    // 0, 1 or 2 — which PIO block.
    uint8_t     sm;        // State machine index within that block.
    uint16_t    offset;    // Instruction offset the program was loaded at.
} t_M6502PioSm;

// Fill *map with the state machine table and return the number of entries.
int M6502CPU_getPioMap(const t_M6502PioSm **map);
#endif
void M6502CPU_pollDrivers(t_M6502CPU *cpu);
void M6502CPU_ForceHostResetActive(t_M6502CPU *cpu, bool release);

// Private prototypes used by JSON configuration.
bool M6502CPU_configMemoryFromJSON(t_M6502CPU *cpu, cJSON *memorymap, size_t items);
bool M6502CPU_configIOFromJSON(t_M6502CPU *cpu, cJSON *iomap, size_t items);
bool M6502CPU_configVirtualFromJSON(t_M6502CPU *cpu, cJSON *virtualmap, size_t items);
uint8_t M6502CPU_getMemoryType(const char *input);
t_MemoryFunc M6502CPU_getMemoryFunc(const char *funcName);
t_MemoryTask M6502CPU_getMemoryTask(const char *taskName);
t_VirtualFunc M6502CPU_getVirtualFunc(const char *funcName);

// Private prototypes for internal memory access functions or dedicated address range functions.
// Used and mapped within the funcMap[] array.
uint8_t M6502CPU_refreshDRAM(bool read, uint16_t addr, uint8_t data);

// Private prototypes for memory setup tasks.
// Used and mapped within the taskMap[] array.
void M6502CPU_taskMirrorPhysicalToInternalRAM(t_M6502CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);
void M6502CPU_taskMirrorInternalRAMToPhysical(t_M6502CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);

uint8_t M6502CPU_virtualData(bool read, uint16_t addr, uint8_t data);

// Persona entry points, mapped within the virtualFuncMap[] array. Each is declared by its own
// driver header (e.g. drivers/Other/Open6502.h); nothing is declared here.

// Private function prototypes
uint8_t M6502CPU_fetchPhysicalMem(t_M6502CPU *cpu, uint16_t addr);
uint8_t M6502CPU_readPhysicalMem(t_M6502CPU *cpu, uint16_t addr);
bool M6502CPU_writePhysicalMem(t_M6502CPU *cpu, uint16_t addr, uint8_t data);

// Callback prototypes used by the M6502 emulation.
uint8_t M6502CPU_readMem(t_M6502CPU *cpu, uint16_t addr, uint32_t membankptr);
bool M6502CPU_writeMem(t_M6502CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t data);
uint8_t M6502CPU_fetchOpcodeByte(void *context, uint16_t address);
void    m6502FetchIssueCb(void *context, uint16_t address, uint8_t isOpcode); // pipelined fetch: issue...
uint8_t m6502FetchCollectCb(void *context);                   // ...and collect (see M6502.h).
uint8_t M6502CPU_fetchByte(void *context, uint16_t address);
uint8_t M6502CPU_readByte(void *context, uint16_t address);
void M6502CPU_writeByte(void *context, uint16_t address, uint8_t value);
void M6502CPU_nmi(void *context);
void M6502CPU_irq(void *context);
void M6502CPU_halt(void *context, t_Mc8 state);   // Signature must match t_M6502Halt in M6502.h.

#ifdef INCLUDE_DBGSH
// Instruction-byte capture, filled in by the fetch callbacks on Core 1 and read by the debug shell
// on Core 0. Declared here rather than in dbgsh.h so both CPUs expose it identically.
extern volatile uint8_t g_dbgInstrBytes[4];
extern volatile uint8_t g_dbgInstrLen;
extern volatile uint16_t g_dbgBusFetchAddr;
#endif

bool M6502CPU_parseIpPort(const char *s, uint32_t *ipOut, uint16_t *portOut);   // "a.b.c.d[:port]" (network interfaces).
extern void (*g_core0ServiceHook)(void);                                           // Core 0 main-loop service for virtual devices.

// ACCESS-HANDLER BITMAP (on-chip SRAM): bit set = memioPtr[addr] holds a handler. The handler table
// itself (256K) lives in PSRAM, so the generic RAM/ROM access path tests this bitmap first instead of
// reading the table on every access - the picoZ80's MEMIO_BIT_TEST. Every memioPtr assignment goes
// through M6502_SET_MEMIO so the two never disagree.
extern uint8_t g_m6502MemioMap[65536 / 8];
#define M6502_MEMIO_TEST(a)        (g_m6502MemioMap[(uint16_t) (a) >> 3] & (1u << ((a) & 7u)))
#define M6502_SET_MEMIO(cpu, a, fn)                                                                   \
    do {                                                                                              \
        uint32_t _ma = (uint32_t) (a) & 0xFFFFu;                                                      \
        (cpu)->_PSRAM->memioPtr[_ma] = (fn);                                                          \
        if ((cpu)->_PSRAM->memioPtr[_ma])                                                             \
            g_m6502MemioMap[_ma >> 3] |= (uint8_t) (1u << (_ma & 7u));                                \
        else                                                                                          \
            g_m6502MemioMap[_ma >> 3] &= (uint8_t) ~(1u << (_ma & 7u));                               \
    } while (0)

// VIRTUAL mode (a machine driver's "type": "VIRTUAL" - see the VIRTUAL RAM WINDOW in M6502CPU.c).
extern volatile uint16_t g_virtRamHi;                         // [0,hi) = CPU RAM in the pico; 0 = off.
extern volatile uint32_t g_vidMap[4];                         // 256-byte pages the host video reads.
extern volatile uint32_t g_vidStale[4];                       // pages whose host copy is behind.
extern volatile uint32_t g_virtReads, g_virtWrites, g_virtWrThru, g_virtStreamed;
extern void (*g_ioWriteSnoop)(t_M6502CPU *cpu, uint16_t addr, uint8_t data);   // I/O-window write tap.
extern void (*g_ioAccessHook)(t_M6502CPU *cpu, uint16_t addr, int wdata);   // wdata: the byte written, -1 = a read.
extern volatile uint8_t g_paceChunk;   // cycles per paced chunk (VIRTUAL 64, locked PHYSICAL 32).   // I/O-window access tap (pre-access).
void        M6502CPU_paceSync(t_M6502CPU *cpu);   // paced modes: wait for the current cycle's real time.
extern void (*g_preRunHook)(t_M6502CPU *cpu);                 // one-shot, before the first instruction.
extern volatile uint8_t  g_paceMul;                           // 0 = max, 1 = real, 2/4 = multiples.
extern volatile uint32_t g_paceWaitUs;
extern volatile uint8_t  g_paceNoDebt;                        // 1 = time lost to the bus is never caught up (bus-locked PHYSICAL).
void    M6502CPU_virtArm(t_M6502CPU *cpu, uint16_t hi, const uint32_t initialVidMap[4]);
uint32_t M6502CPU_virtTag(uint32_t blk, uint32_t entry);   // entry for block blk, window-tagged if inside.
void    M6502CPU_virtWrite(t_M6502CPU *cpu, uint16_t a, uint8_t d);
uint8_t M6502CPU_virtRead(uint16_t a);
void    M6502CPU_virtStreamPage(t_M6502CPU *cpu, uint32_t page);
void    M6502CPU_romImageInvalidate(uint32_t lo, uint32_t hi);   // ROM page image: drop [lo,hi).
extern volatile uint32_t g_romFills;
void    M6502CPU_reset(t_M6502CPU *cpu);

#endif  // M6502CPU_H
