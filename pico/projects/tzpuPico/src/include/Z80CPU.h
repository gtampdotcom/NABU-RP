/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80CPU.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU
//                  This file contains the struct and functions used in creating a virtual Z80 which is
//                  realised in physical hardware.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the z80 struct.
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

#ifndef Z80CPU_H
#define Z80CPU_H

//#pragma GCC optimize ("O3")
#include "Z80.h"
#include <pico/stdlib.h>
#include <pico/printf.h>
#include "hardware/pwm.h"
#include "hardware/vreg.h"
#include "pico/util/queue.h"
#include "flash_ram.h"
#include "cJSON.h"
#include "debug.h"

//-------------------------------------------//
//               .----._.----.               //
//     A11 <-01--|1         o|--40-> A10     //
//     A12 <-02--|           |--39-> A09     //
//     A13 <-03--|           |--38-> A08     //
//     A14 <-04--|           |--37-> A07     //
//     A15 <-05--|           |--36-> A06     //
//     CLK --06->|           |--35-> A05     //
//      D4 <-07->|           |--34-> A04     //
//      D3 <-08->|.---------.|--33-> A03     //
//      D5 <-09->|| ZILOG   ||--32-> A02     //
//      D6 <-10->|| Z80     ||--31-> A01     //
//     +5V --11--|| CPU     ||--30-> A00     //
//      D2 <-12->||         ||--29-- GND     //
//      D7 <-13->|'---------'|--28-> RFSH    //
//      D0 <-14->|           |--27-> M1      //
//      D1 <-15->|           |<-26-- RESET   //
//     INT --16->|           |<-25-- BUSREQ  //
//     NMI --17->|           |<-24-- WAIT    //
//    HALT <-18--|           |--23-> BUSACK  //
//    MREQ <-19--|           |--22-> WR      //
//    IORQ <-20--|           |--21-> RD      //
//               '-----------'               //
//-------------------------------------------//

// Debug macro - superceded by debugf
#ifdef DEBUG_SPEC
#define DBG_SPEC(...) printf(__VA_ARGS__)
#else
#define DBG_SPEC(...)
#endif

// Setup the includes according to model. We only add necessary drivers for targetted models per build
// in order to ensure fast RAM is not unduly blocked (each driver adds function in RAM so reserves RAM 
// which may never be used).
#if defined(TARGET_MODEL_AMSTRAD)
#define INCLUDE_AMSTRAD_DRIVERS 1
#elif defined(TARGET_MODEL_SHARP)
#define INCLUDE_SHARP_DRIVERS 1
#elif defined(TARGET_MODEL_TATUNG)
#define INCLUDE_TATUNG_DRIVERS 1
#elif defined(TARGET_MODEL_NABU)
#define INCLUDE_NABU_DRIVERS 1
#elif defined(TARGET_MODEL_OPEN)
#define INCLUDE_OPEN_DRIVERS 1
#else
#define INCLUDE_OTHER_DRIVERS 1
#endif

// IM1 interrupt-acknowledge (INTA) M-cycle, generic for ALL machines.  Some hosts (e.g. the Amstrad
// PCW gate array) watch for the M1+/IORQ acknowledge a real Z80 emits on every accepted maskable
// interrupt.  Z80CPU_busIntAckIM1() reproduces it and is CLOCK-INDEPENDENT (pure CLK-edge sync, no
// calibrated delays), so it lands correctly at any host CPU clock.  DISABLED by default for every
// machine - enable per model (define Z80_IM1_INTA=1 in that model's build) and TEST that machine
// before relying on it, since not all hosts tolerate the extra bus cycle.  NOTE: the Amstrad build
// uses its own bench-tuned PCW_busIntAckIM1 (gated by PCW_IM1_INTA) instead of this generic one.
#ifndef Z80_IM1_INTA
#define Z80_IM1_INTA 0
#endif
#if Z80_IM1_INTA
uint8_t Z80CPU_busIntAckIM1(t_Z80CPU *cpu);
#endif

// Constants
#if defined(TARGET_MODEL_NABU)
#define MEMORY_PAGE_BANKS          93                                    // The NABU: 93 x 64K, for an MSX2 cartridge of 4M (NabuPC.h).
#define MEMORY_ATTR_BANKS          64                                    // Attributes (SRAM) for the first 64: the rest have none.
#else
#define MEMORY_PAGE_BANKS          64                                    // Number of memory page banks, ie. 64 x 64K.
#endif
#ifndef MEMORY_ATTR_BANKS
#define MEMORY_ATTR_BANKS          MEMORY_PAGE_BANKS                     // Banks with block attributes (_memAttr).
#endif
#define MEMORY_PAGE_SIZE           65536                                 // Size of a MEMORY page, normally the address space of the Z80.
#define MEMORY_SIZE                MEMORY_PAGE_BANKS *MEMORY_PAGE_SIZE   // Total size of Banked RAM allocated to Z80.
#define MEMORY_BLOCK_SIZE          512                                   // Size of a switchable memory block.
#define MEMORY_PAGE_BLOCKS         MEMORY_PAGE_SIZE / MEMORY_BLOCK_SIZE  // Number of blocks in a 64K MEMORY page. ie. 64 x 1K blocks.
#define MEMORY_PAGE_GRANULARITY    1                                     // Smallest memory item within the page.
#define IO_PAGE_SIZE               65536                                 // Size of an IO page (max addressing space for z80 IO).
#define T_STATES_PER_LOOP          8192

// Refresh address placed on A0-A7 during the /RFSH half of an M1 cycle.
//
// It must be the ARCHITECTURAL R, not the emulator's raw counter.  The Z80 library runs self->r as a
// free-running 8-bit counter for speed and keeps the true bit 7 separately in self->r7, because a real
// Z80 increments only bits 0-6 - A7 changes solely through "LD R,A".  Pushing the raw counter drove A7
// toggling every 128 M1 cycles, which real silicon never does.
//
// That matters on any machine that manipulates A7 deliberately - a cost-engineered design needing
// 256-row coverage from a 128-row refresh counter would flip bit 7 with LD R,A in its timer interrupt.
// Software reading "LD A,R" saw the correct value while the BUS saw something else, so the two
// disagreed exactly where a machine playing that trick would notice.
#define Z80_REFRESH_ADDR(cpu)   ((uint16_t)((((cpu)->_Z80.r) & 127) | (((cpu)->_Z80.r7) & 128)))
                                  // Number of T-States executed in a single Z80_run loop.

#define MEMBANK_TYPE_UNKNOWN       0x00                                  // Undefined.
#define MEMBANK_TYPE_PHYSICAL      0x01                                  // Memory bank is real physical RAM or ROM, access via Z80 socket.
#define MEMBANK_TYPE_PHYSICAL_VRAM 0x02                                  // Memory bank is real physical VRAM, access via Z80 socket, wait states may apply.
#define MEMBANK_TYPE_PHYSICAL_HW   0x04                                  // Memory bank is real physical Hardware, access via Z80 socket.
#define MEMBANK_TYPE_RAM           0x08                                  // Memory bank is contained in PSRAM as r/w memory.
#define MEMBANK_TYPE_VRAM          0x10                                  // Memory bank is contained in PSRAM as mirror VRAM in hardware, it is r/w memory and may have wait states applied.
#define MEMBANK_TYPE_ROM           0x20                                  // Memory bank is contained in PSRAM as read-only memory.
#define MEMBANK_TYPE_FUNC          0x40                                  // Memory bank is resolved via a function potentially providing virtual resources.
#define MEMBANK_TYPE_PTR           0x80                                  // Memory bank is split into pointers, each pointing to Physical, RAM or ROM memory.
#define IO_TYPE_PHYSICAL           0x01                                  // IO bank is a real physical device, access via Z80 socket.

// Macros to help with the PIO. The API methods have extra overhead checking for parameters, these macros boil it down
// to the bare minimum.
#define __func_in_RAM(func_name)        __not_in_flash_func(func_name)
//#define __func_in_RAM(func_name)      __no_inline_not_in_flash(func_name)
#define PUSH_INSTR_W(pio, sm, instr)    {                                                                     \
                                            while ((pio->fstat & (1u << (PIO_FSTAT_TXFULL_LSB + (sm)))) != 0) \
                                                tight_loop_contents();                                        \
                                            pio->txf[(sm)] = ((0xa042 << 16) | instr);                        \
                                        }
#define PUSH_INSTR_W32(pio, sm, iL, iH) {                                                                     \
                                            while ((pio->fstat & (1u << (PIO_FSTAT_TXFULL_LSB + (sm)))) != 0) \
                                                tight_loop_contents();                                        \
                                            pio->txf[(sm)] = ((iH << 16) | iL);                               \
                                        }
#define PUSH_INSTR(pio, sm, instr)      pio->txf[(sm)] = ((0xa042 << 16) | instr);
#define PUSH_INSTR32(pio, sm, iL, iH)   pio->txf[(sm)] = ((iH << 16) | iL);
#define PUSH_FIFO(pio, sm, data)        pio->txf[(sm)] = (data);
#define WAIT_TX_FIFO_EMPTY(pio, sm)     while ((pio->fstat & (1u << (PIO_FSTAT_TXEMPTY_LSB + (sm)))) == 0)    \
                                            tight_loop_contents();
#define WAIT_RX_FIFO_HAS_DATA(pio, sm)  while ((pio->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + (sm)))) != 0)    \
                                            tight_loop_contents();
#define GET_IRQ_STATE(pio, pirq)        (pio->irq & (1u << (pirq)))
#define CLEAR_IRQ(pio, pirq)            pio->irq = (1u << (pirq));
#define POP_FIFO(pio, sm)               (pio->rxf[(sm)])
#define WAIT_IRQ_SET(pio, pirq)         while ((pio->irq & (1u << (pirq))) == 0)                              \
                                            tight_loop_contents();
#define WAIT_IRQ_CLEAR(pio, pirq)       while ((pio->irq & (1u << (pirq))) != 0)                              \
                                            tight_loop_contents();
// BUSRQ scratch register values (loaded into X and Y during init):
// X = start state: <pin values[15:8]> | <pindirs[7:0]> = 0x0000FB1C
// Y = end state:   <pin values[15:8]> | <pindirs[7:0]> = 0x0000FFFF
// Pin mapping (OUT base = /RD, 8 pins):
// MSB->/IORQ | /MREQ | /RFSH | /M1 | /HALT | /BUSACK | /WR | /RD
//        0       0       0      1      1       1        0     0     - Start pindirs (0x1C)
//        1       1       1      1      1       0        1     1     - Start pin values (0xFB)
//        1       1       1      1      1       1        1     1     - End pindirs (0xFF)
//        1       1       1      1      1       1        1     1     - End pin values (0xFF)
#define BUSRQ_START_STATE               0x0000FB1C
#define BUSRQ_END_STATE                 0x0000FFFF

// Wait for the cycle SM to signal ready (IRQ 0).  If BUSRQ is detected (IRQ 6)
// while waiting, handle it inline: wait for the busrq SM to complete its
// sequence, then restart the cycle SM at start_cycle so it re-sets IRQ 0.
// Without this, a BUSRQ that arrives between bus cycles can deadlock the
// cycle SM at `wait 0 irq 6` while the C code waits for IRQ 0 forever.
#define WAIT_CYCLE_READY()              while ((pio_1->irq & (1u << 0)) == 0)                                 \
                                        {                                                                     \
                                            if ((pio_1->irq & (1u << 6)) != 0)                                \
                                            {                                                                 \
                                                WAIT_IRQ_CLEAR(pio_1, 6);                                     \
                                                pio_1->sm[smCycle].instr = pio_encode_jmp(offsetCycle);        \
                                            }                                                                 \
                                        }

// Service BUSRQ and NMI between bus cycles.
// BUSRQ (IRQ6): tri-states buses, waits for busrq SM, restarts cycle SM.
// NMI (IRQ4): delivered immediately from z80_nmi PIO SM.
// __builtin_expect(x, 0) hints these are almost never taken — compiler keeps
// the fall-through (no-interrupt) path inline with no taken-branch penalty.
#define SERVICE_REQUESTS()              if (__builtin_expect((pio_1->irq & (1u << 6)) != 0, 0))               \
                                        {                                                                     \
                                            WAIT_TX_FIFO_EMPTY(pio_1, smCycle);                               \
                                            PUSH_FIFO(pio_0, sm_data, 0x000000);                              \
                                            CLEAR_IRQ(pio_0, 1);                                              \
                                            PUSH_FIFO(pio_0, sm_addr, 0x00000000);                            \
                                            CLEAR_IRQ(pio_0, 0);                                              \
                                            WAIT_IRQ_CLEAR(pio_1, 6);                                         \
                                            pio_1->sm[smCycle].instr = pio_encode_jmp(offsetCycle);            \
                                        }                                                                     \
                                        if (__builtin_expect((pio_2->irq & (1u << 4)) != 0, 0))               \
                                        {                                                                     \
                                            z80_nmi(&cpu->_Z80);                                              \
                                            CLEAR_IRQ(pio_2, 4);                                              \
                                        }

// SERVICE_REQUESTS + RESET check.  Used only in fetchOpcode (once per instruction).
// Reads PIO2 IRQ register once and checks both NMI (IRQ4) and RESET (IRQ3).
// RESET forces z80_run exit via z80_break().
#define SERVICE_REQUESTS_WITH_RESET()   if ((pio_1->irq & (1u << 6)) != 0)                                    \
                                        {                                                                     \
                                            WAIT_TX_FIFO_EMPTY(pio_1, smCycle);                               \
                                            PUSH_FIFO(pio_0, sm_data, 0x000000);                              \
                                            CLEAR_IRQ(pio_0, 1);                                              \
                                            PUSH_FIFO(pio_0, sm_addr, 0x00000000);                            \
                                            CLEAR_IRQ(pio_0, 0);                                              \
                                            WAIT_IRQ_CLEAR(pio_1, 6);                                         \
                                            pio_1->sm[smCycle].instr = pio_encode_jmp(offsetCycle);            \
                                        }                                                                     \
                                        {                                                                     \
                                            uint32_t _pio2irq = pio_2->irq;                                   \
                                            if ((_pio2irq & (1u << 4)) != 0)                                  \
                                            { z80_nmi(&cpu->_Z80); CLEAR_IRQ(pio_2, 4); }                    \
                                            if ((_pio2irq & (1u << 3)) != 0)                                  \
                                            { z80_break(&cpu->_Z80); CLEAR_IRQ(pio_2, 3); }                  \
                                        }

// BUSRQ-only check — used in fetchByte/readByte/writeByte where NMI and INT
// are NOT sampled (per Z80 spec: NMI/INT at instruction boundaries only).
// BUSRQ IS sampled every M-cycle.  Also handles PIO cycle SM restart if
// IRQ6 fires from state transitions.
#define SERVICE_BUSRQ()                 if ((pio_1->irq & (1u << 6)) != 0)                                    \
                                        {                                                                     \
                                            WAIT_TX_FIFO_EMPTY(pio_1, smCycle);                               \
                                            PUSH_FIFO(pio_0, sm_data, 0x000000);                              \
                                            CLEAR_IRQ(pio_0, 1);                                              \
                                            PUSH_FIFO(pio_0, sm_addr, 0x00000000);                            \
                                            CLEAR_IRQ(pio_0, 0);                                              \
                                            WAIT_IRQ_CLEAR(pio_1, 6);                                         \
                                            pio_1->sm[smCycle].instr = pio_encode_jmp(offsetCycle);            \
                                        }

// Inline z80_int — saves a function call (~10-15 cycles) on EVERY opcode/operand
// fetch.  The library's z80_int() is just 3 struct accesses + conditional, but
// the function call overhead (indirect branch through libZ80.a) is significant
// when the RP2350 is operating at the edge of its timing budget (340MHz for 4MHz
// Z80 host clock = ~85 cycles per T-state).
//
// Expands: if (!(z80->int_line = state)) z80->request &= ~8;
//          else if (z80->iff1) z80->request |= 8;
#define Z80_INLINE_INT(z80, state)      do {                                                                      \
                                            if (!((z80)->int_line = (state)))                                     \
                                                (z80)->request &= ~(zuint8)Z80_REQUEST_INT;                      \
                                            else if ((z80)->iff1)                                                 \
                                                (z80)->request |= (zuint8)Z80_REQUEST_INT;                       \
                                        } while (0)

// Externally triggered tasks which the Z80CPU or drivers must execute.
enum Z80CPU_TASK_NAME
{
    FLOPPY_DISK_CHANGE = 0,  // Execute a floppy disk change.
    QUICK_DISK_CHANGE = 1,   // Execute a quick disk change.
    RAMFILE_CHANGE = 2,      // Execute a RAMFILE backup change.
    HARD_DISK_CHANGE = 3,    // Execute a hard disk image change.
    CMT_QUEUE_CHANGE = 4,    // Mutate the virtual cassette tape queue (param: "A:<file>" add, "D:<idx>" delete, "S:<idx>" seek).
    DRIVE_MODE_CHANGE = 5,   // Switch a disk unit between Virtual and Real (param: "F:<0|1>" floppy, "Q:<0|1>" QD;
                             // 0 = virtual emulation, 1 = physical hardware passthrough). Broadcast to all interfaces;
                             // the active FDC interface handles 'F', the active QD interface handles 'Q'.
};

// Forward declare the Z80 CPU structure, needed by the declarations for function prototypes.
struct Z80CPU;
typedef struct Z80CPU t_Z80CPU;

// Forward declaration for the array to store ROM load addresses.
//struct t_drvROMConfig;
//typedef struct t_drvROMConfig t_drvROMConfig;

// Forward declaration of the driver Config as it is used in the function prototype which itself is used within a dependent struct declaration.
struct t_drvConfig;
struct t_drvIFConfig;
typedef struct t_drvConfig t_drvConfig;
typedef struct t_drvIFConfig t_drvIFConfig;

// Function pointer type for memory access
typedef uint8_t *(*t_MemoryFunc)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

// Function pointer type for reset handler.
typedef uint8_t (*t_ResetFunc)(t_Z80CPU *cpu);

// Function pointer type for polling handler.
typedef uint8_t (*t_PollFunc)(t_Z80CPU *cpu);

// Function pointer type for task handler.
typedef uint8_t (*t_TaskFunc)(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

// Function pointer type for memory task processing.
typedef uint8_t *(*t_MemoryTask)(t_Z80CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);

// ---------------------------------------------------------------------------
// Debug shell hooks and the sizes of the embedded debug state now live in
// dbghooks.h, shared verbatim with M6502CPU.h so the CPU-neutral debug shell
// works against a single definition.  t_DbgShellHooks, DBG_MAX_BP, DBG_TRACE_SZ
// and DBG_CORRUPT_SZ all come from there.
// ---------------------------------------------------------------------------
#include "dbghooks.h"

// Function pointer type for virtual driver feature processing.
typedef uint8_t *(*t_VirtualFunc)(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);


// Structure of the internal RP2350 RAM, fast RAM, which is used to initially subdivide the Z80 Address space. Advantage is speed when address space is not complicated.
//                                                                     31:24        23:16        15:0
// Z80 Address = 0x0055 -> membankPtr[0x0055 / MEMORY_BLOCK_SIZE] -> <Memory Type>  <Bank> <16bit Z80 Address>
//                                                                  7 6 5 4 3 2 1 0
//                                                                  | | | | | | | |_> PHYSICAL      - Z80 Physical Address space
//                                                                  | | | | | | |___> PHYSICAL VRAM - Z80 Physical VRAM
//                                                                  | | | | | |_____> PHYSICAL HW   - Z80 Physical Hardware.
//                                                                  | | | | |_______> RAM           - PSRAM RAM (R/W)
//                                                                  | | | |_________> VRAM          - PSRAM VRAM mirror
//                                                                  | | |___________> ROM           - PSRAM (Write blocked)
//                                                                  | !_____________> FUNC          - C Function at FlashRAM setup in memioPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)]
//                                                                  |_______________> PTR           - Pointer, lookup in memPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)], recurse back into memPtr to arrive at a PHYSICAL/RAM/ROM/FUNC destination.
//
// Attributes per block of memory. The attributes need to cover the entire RAM not just the primary 64K. This is needed in case of rapid bank switching where a ROM could have
// wait cycles, TSync enabled etc and RAM has none.
typedef struct
{
    uint8_t waitStates;  // Number of wait states to add during access to internal ROM/RAM
    bool tCycSync;       // Enable T Cycle synchoronisation during execution within internal ROM/RAM.
} t_memAttr;

// Struture of the block of RAM allocated within the PSRAM IC used to provide banking and internal
// CPU RAM.
// RAM - large pool of memory (4MB) conceptually split into Banks x 64K. This is just for allocation as a bank can be sub-divided by the concept of memory bank pointers.
// memPtr - Array of 64K 32bit pointers (memPtr). Used to dynamically change a Z80 address space by subdividing it where each byte can point to any byte within RAM/Physical/Virtual.
//                                                                     31:24    23:16        15:0
// Z80 Address = 0x0055 -> memPtr[0x0055 / MEMORY_BLOCK_SIZE] -> <Memory Type>  <Bank> <16bit Z80 Address>
//                                                              7 6 5 4 3 2 1 0
//                                                              | | | | | | | |_> PHYSICAL      - Z80 Physical Address space
//                                                              | | | | | | |___> PHYSICAL VRAM - Z80 Physical VRAM
//                                                              | | | | | |_____> PHYSICAL HW   - Z80 Physical Hardware.
//                                                              | | | | |_______> RAM           - PSRAM RAM (R/W)
//                                                              | | | |_________> VRAM          - PSRAM VRAM mirror
//                                                              | | |___________> ROM           - PSRAM (Write blocked)
//                                                              | !_____________> FUNC          - C Function at FlashRAM setup in memioPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)]
//                                                              |_______________> PTR           - Pointer, lookup in memPtr[Address << 10 | (0x0055 & MEMORY_BLOCK_SIZE)], recurse back into memPtr to arrive
//                                                                                                at a PHYSICAL/RAM/ROM/FUNC destination.
// memPtr example:
//          Z80 Address = 0x0000 -> membankPtr[(0x0000 / MEMORY_BLOCK_SIZE) = 0x00] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x0000 & MEMORY_BLOCK_SIZE)] -> RAM|0x010000 -> PSRAM[0x010000 + 0x0000]
//          Z80 Address = 0x0001 -> membankPtr[(0x0001 / MEMORY_BLOCK_SIZE) = 0x00] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x0001 & MEMORY_BLOCK_SIZE)] -> RAM|0x010000 -> PSRAM[0x010000 + 0x0001]
//          ..
//          Z80 Address = 0x03FF -> membankPtr[(0x03FF / MEMORY_BLOCK_SIZE) = 0x00] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x03FF & MEMORY_BLOCK_SIZE)] -> RAM|0x010000 -> PSRAM[0x010000 + 0x03FF]
//          Z80 Address = 0x0400 -> membankPtr[(0x0400 / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x0400 & MEMORY_BLOCK_SIZE)] -> PHYSICAL|0x00E400 -> PHYSICAL[0xE400]
//          ..
//          Z80 Address = 0x07FF -> membankPtr[(0x07FF / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000004 -> memPtr[(0x000004 << 10) | (0x07FF & MEMORY_BLOCK_SIZE)] -> PHYSICAL|0x00F700 -> PHYSICAL[0xF700]
//          Switch physical to RAM just requires update of the membankPtr ptraddr value.
//          Z80 Address = 0x0400 -> membankPtr[(0x0400 / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000005 -> memPtr[(0x000005 << 10) | (0x0400 & MEMORY_BLOCK_SIZE)] -> RAM|0x020000 -> PSRAM[0x020000 + 0x0400]
//          ..
//          Z80 Address = 0x07FF -> membankPtr[(0x07FF / MEMORY_BLOCK_SIZE) = 0x01] -> PTR|ptraddr = 0x000005 -> memPtr[(0x000005 << 10) | (0x07FF & MEMORY_BLOCK_SIZE)] -> RAM|0x020000 -> PSRAM[0x020000 + 0x07FF]
//          Many combinations are possible, even making each byte of the 64K address space in any location, physical, PSRAM or virtual depending upon the architecture being emulated.
// memioPtr - Array of 64K 32bit function pointers, ie. each byte in the Z80 address space can be serviced by a function within this application. The function is called if the membankPtr resolves to a RAM/VRAM/ROM <Memory Type>
//          - overriding actual RAM/ROM/VRAM or if the FUNC <Memory type> is set. This allows for individual addresses to be designated as memory I/O without subdividing a block into PTR. If overriding PHYSICAL then you would
//          - need to set the block as a PTR and then subdivide each byte location in memPtr as to its type.
// ioPtr    - Array of 64K 32bit function pointers. Each I/O location in the Z80 address space (64K because instructions output register B onto upper address bus) can be serviced by a function within this application.
//            If an I/O address is not Physical then it is serviced by a function allowing for virtual device drivers.
//
typedef struct
{
    uint8_t         RAM[MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE];
    uint32_t        memPtr[MEMORY_PAGE_SIZE];
    t_MemoryFunc    memioPtr[MEMORY_PAGE_SIZE];  // Function pointer array in PSRAM (64K × 4 bytes).
    t_MemoryFunc    ioPtr[IO_PAGE_SIZE];
} t_Z80PSRAM;

// Size of the SRAM bitmap for memioPtr: 1 bit per Z80 address = 64K/8 = 8KB.
#define MEMIO_BITMAP_SIZE   (MEMORY_PAGE_SIZE / 8)

// Struct for string-value pair
typedef struct
{
    const char     *constant;          // String to compare against
    uint8_t         value;             // Value to return on match
} t_StringValuePair;

// Struct for function name to function pointer mapping
typedef struct
{
    const char     *funcName;          // Function name from JSON
    t_MemoryFunc    funcPtr;           // Corresponding function pointer
} t_FuncMap;

// Struct for task name to function pointer mapping.
typedef struct
{
    const char     *taskName;          // Task name from JSON
    t_MemoryTask    taskPtr;           // Corresponding function pointer
} t_TaskMap;

// Struct for virtual driver name to function pointer mapping.
typedef struct
{
    const char     *virtualFuncName;   // Virtual function name from JSON
    t_VirtualFunc   virtualFuncPtr;    // Corresponding function pointer
} t_VirtualFuncMap;

// Struct for storing a set of locations to extract data from a file @ position and save it into internal RAM
// to represent a ROM image in a Banked ROM/RAM location.
typedef struct
{
    uint32_t        position;          // Position within the file where the data should be taken and loaded into bank:addr.
    uint32_t        addr;              // Address in a RAM bank where to place the file data.
    uint16_t        bank;              // RAM Bank in which addr is located.
    uint32_t        size;              // Number of bytes to copy into RAM at bank:addr.
    uint8_t         wait;              // Number of wait cycles to add to the fetch cycle whilst accessing this memory block.
    uint8_t         sync;              // Synchronise memory access to this block with the rising edge of the host clock.
} t_drvROMLoadAddr;

// Struct for storing data of a ROM to be used by a driver interface.
typedef struct
{
    char           *romFile;           // Name of ROM file.
    int             romAddrCount;      // Number of load addresses for this file.
    t_drvROMLoadAddr *romAddr;         // Struct array of load addresses to slice the ROM into internal memory banks.
} t_drvROMConfig;

// Struct for storing address remapping data.
typedef struct
{
    uint16_t        srcAddr;           // Source address to be remapped.
    uint16_t        size;              // Size of address range to be remapped.
    uint16_t        dstAddr;           // Destination address where source will be remapped.
} t_addrReMap;

// Struct for storing IO remapping data.
typedef struct
{
    uint16_t        srcAddr;           // Source address to be remapped.
    uint16_t        size;              // Size of address range to be remapped.
    bool            width;             // 8bit (false) or 16bit (true) srcAddr requiring remapping.
    uint16_t        dstAddr;           // Destination address where source will be remapped.
} t_ioReMap;

// Struct for storing interface configuration parameters.
// Each param entry is a key/value pair — the key determines the parameter type.
typedef struct
{
    char           *file;              // "file" key: name of a file required by the interface.
    char           *ip;                // "ip" key: IP address string, e.g. "192.168.1.210:6800".
    int             port;              // "port" key: base Z80 I/O port for the interface (0 = driver default).
} t_ifParam;

// Struct for storing a drivers interface configuration.
struct t_drvIFConfig
{
    const char     *name;              // Name of interface.
    bool            isPhysical;        // Is this a physical interface or a virtual one?
    int             romCount;          // Number of ROM's for this interface.
    t_drvROMConfig *romConfig;         // Struct array of ROM descriptions and configuration.
    int             addrMapCount;      // Number of address remaps for this interface.
    t_addrReMap    *addrMap;           // Struct array of address remapping descriptors.
    int             ioMapCount;        // Number of IO remaps for this interface.
    t_ioReMap      *ioMap;             // Struct array of IO remapping descriptors.
    int             ifParamCount;      // Number of IO remaps for this interface.
    t_ifParam      *ifParam;           // Struct array of IO remapping descriptors.
};

// Struct for storing a drivers detail.
struct t_drvConfig
{
    const char     *name;              // Name of the driver. 1:1 mapping with t_VirtualFuncMap.virtualFuncName
    bool            isPhysical;        // Should the driver use physical mappings (ROM/RAM etc) or virtual?
    int             romCount;          // Number of driver-level ROM's (e.g., system ROM replacement).
    t_drvROMConfig *romConfig;         // Struct array of driver-level ROM descriptions.
    int             ifCount;           // Number of interfaces stored.
    t_drvIFConfig  *ifConfig;          // Driver interface configuration. Each driver can have multiple optional interfaces.
    t_ResetFunc     resetPtr;          // Pointer to a reset handler for this driver.
    t_PollFunc      pollPtr;           // Pointer to a polling handler for this driver.
    t_TaskFunc      taskPtr;           // Pointer to a task handler for this driver.
    bool            vblankIgnore;      // "vblank":"IGNORE" - driver may satisfy a ROM's video-blanking poll
                                       // immediately (e.g. MZ-80K SP-1002 SYNC) instead of waiting on 8255 PC.
                                       // Kept LAST so adding it never shifts the offsets of the fields above.
};

// Struct for storing the list of drivers.
typedef struct
{
    int             drvCount;          // Number of drivers in array,
    t_drvConfig    *driver;            // Configuration for a single driver.
} t_drivers;

// Structure to group together control variables and structures relevant to the Z80 Emulation module.
struct Z80CPU
{
    Z80             _Z80;              // Main Z80 Emulation context, encapsulates the Z80 Emulator state.
    uint32_t        _membankPtr[MEMORY_PAGE_BLOCKS];  // Fast RAM - quickest RAM which is RP2350's 'limited' main memory used for indexing CPU address to address in RAM array.
    t_memAttr       _memAttr[MEMORY_ATTR_BANKS][MEMORY_PAGE_BLOCKS];  // Fast RAM - attributes associated with each RAM block (Z80_MEMATTR).
    t_Z80PSRAM     *_z80PSRAM;         // PSRAM - Slower RAM as it is accessed via SPI, used for banked RAM and general storage.
    uint8_t         memioMap[MEMIO_BITMAP_SIZE]; // SRAM bitmap: 1 bit per Z80 addr, set if memioPtr[addr] != NULL.
    t_drivers       _drivers;          // Handle to array of structures to specify active drivers and their configuration.
    queue_t         requestQueue;      // Inter core command request queue. Used to dispatch commands from the Z80 to core0 for processing.
    queue_t         responseQueue;     // Inter core command wresponse queue. Used to dispatch responses to commands received from the Z80 on core0.
    t_FlashAppConfigHeader *appConfig; // Pointer to flash app config header (set by persona driver, used by interface drivers for ROM access).
    bool            halt;              // Halt state, true = active.
    bool            refreshEnable;     // Enable DRAM refresh during virtual memory fetches. Set via JSON config "z80refresh" parameter.
    uint16_t        refreshInterval;   // "z80refresh" as an interval: do one physical refresh/M1 bus cycle every N virtual opcode fetches. 1 = every fetch (full, legacy behaviour); >1 = periodic/"targeted" (keeps peripherals such as the MZ-800 Z80-PIO IM2 interrupt logic clocked without the full-speed penalty).
    uint16_t        refreshCounter;    // Running fetch count toward refreshInterval.
    // NOTE: membank type checks in fetchOpcode/fetchByte/readByte/writeByte use
    // __builtin_expect to hint physical path as likely — compiler keeps it inline
    // with no taken-branch penalty.  Virtual path moved to cold section.
    uint8_t         refreshRow;        // 8-bit DRAM refresh row counter (0-255). Used instead of R register for physical refresh
                                       // address — R only auto-increments 7 bits, insufficient for 256Kbit DRAMs (µPD41257, 256 rows).
    // GPIO drive strength and slew rate per pin group.  Configurable via JSON
    // "core" section keys: "addrDrive", "dataDrive", "ctrlDrive" (0=2mA, 1=4mA,
    // 2=8mA, 3=12mA) and "addrSlew", "dataSlew", "ctrlSlew" (0=slow, 1=fast).
    // Default 2mA/slow matches real Z80 drive levels.  Higher values may be
    // needed for heavily-loaded buses; lower values reduce EMI.
    // Per-pin overrides in JSON "pinOverrides" array: [{"pin":"IORQ","drive":2,"slew":0}, ...]
    uint8_t         addrDrive;         // Address bus (A0-A15) drive strength: 0=2mA,1=4mA,2=8mA,3=12mA
    uint8_t         dataDrive;         // Data bus (D0-D7) drive strength
    uint8_t         ctrlDrive;         // Control signals (/RD,/WR,/M1 etc.) drive strength
    uint8_t         addrSlew;          // Address bus slew rate: 0=slow, 1=fast
    uint8_t         dataSlew;          // Data bus slew rate
    uint8_t         ctrlSlew;          // Control signals slew rate
    uint8_t         addrSchmitt;       // Address bus Schmitt trigger: 0=off, 1=on
    uint8_t         dataSchmitt;       // Data bus Schmitt trigger
    uint8_t         ctrlSchmitt;       // Control signals Schmitt trigger
    uint8_t         addrPull;          // Address bus pull: 0=float, 1=pull-up, 2=pull-down
    uint8_t         dataPull;          // Data bus pull
    uint8_t         ctrlPull;          // Control signals pull
    #define GPIO_PIN_OVERRIDE_MAX 16
    struct {
        uint8_t     gpio;              // GPIO pin number (0xFF = unused)
        uint8_t     drive;             // 0-3 or 0xFF (use group default)
        uint8_t     slew;              // 0-1 or 0xFF (use group default)
        uint8_t     schmitt;           // 0-1 or 0xFF (use group default)
        uint8_t     pull;              // 0-2 or 0xFF (use group default)
    }               pinOverride[GPIO_PIN_OVERRIDE_MAX];
    uint8_t         pinOverrideCount;
    bool            virtualIOWait;     // Purely-virtual I/O handlers should call VIRTUAL_IO_WAIT() to match real Z80 I/O cycle timing.
    volatile bool   hold;              // Hold CPU processing, used by Core 0 when access to physical is needed.
    volatile bool   holdAck;           // Hold confirmation flag.
    volatile bool   forceReset;        // Force a CPU reset asynchronously.
    uint32_t        hostClkHz;         // Measured host clock frequency in Hz (GPIO35, measured at boot).
    uint32_t        emulSpeedHz;       // Effective emulation speed in Hz (computed from Z80 cycle counter).
    int32_t         floppyDriveCount;  // Floppy drives the active FDC driver actually exposes (0 = unknown -> web GUI shows all).
    int32_t         quickDiskDriveCount; // QD drives the active QD interface exposes when VIRTUAL (0 = none/physical). Web GUI hides QD menu when 0.
    bool            cmtActive;         // True when a VIRTUAL CMT interface is active. Web GUI hides the CMT menu when false.
    bool            floppyReal;        // Runtime deck mode of the (virtual-configured) FDC: false = virtual, true = real
                                       // physical passthrough (DRIVE_MODE_CHANGE "F:<n>"). Reported via INF (fddMode).
    int32_t         floppySides;       // Sides per virtual floppy drive (1; 2 = the web GUI offers Side A/B slots per drive).
    bool            qdReal;            // Runtime deck mode of the (virtual-configured) QD unit: false = virtual, true =
                                       // real physical passthrough (DRIVE_MODE_CHANGE "Q:<n>"). Reported via INF (qdMode).
    volatile uint32_t emulLoopCount;   // Incremented by Core 1 after each z80_run() call (32-bit, atomic on ARM).

    // ---- Z80 execution stall monitor -------------------------------------------------------------
    // Machines whose DRAM is refreshed solely by the Z80's own /RFSH cycles (the Amstrad PCW: its ASIC
    // has no refresh generator) lose memory rows whenever emulation pauses.  DRAM wants all 256 rows
    // inside ~4ms and normal execution covers them in about 1ms, so the margin is thin and any stall -
    // an SD wait, a mutex, a debugf - can drop rows.  The symptom is stray pixels, then a crash, minutes
    // later; nothing in the logs points at the cause.
    //
    // Core 1 contributes NOTHING to this: it already increments emulLoopCount, and Core 0 samples that
    // from a timer.  The hot path must stay as close to a real Z80 as possible, so no timing calls, no
    // markers and no counters are added there.
    //
    // Note the granularity differs by build: the debug shell runs one instruction per z80_run() call,
    // the release build T_STATES_PER_LOOP (~2ms of emulated time).  What matters is therefore the GAP
    // DISTRIBUTION - a healthy baseline with a much larger maximum - not any single sample.
    struct {
        bool     enabled;              // Sampler running.
        uint32_t lastLoop;             // Last emulLoopCount seen by the sampler.
        uint32_t lastChangeUs;         // When it last moved.
        uint32_t maxGapUs;             // Longest gap between increments (the worst stall).
        uint32_t maxGapAtMs;           // Time since boot when that happened.
        uint32_t minGapUs;             // Shortest gap - the healthy baseline for this build.
        uint32_t gapsOver4ms;          // Gaps past the DRAM refresh deadline.
        uint32_t gapsOver10ms;
        uint32_t gapsOver50ms;
        uint32_t gapCount;             // Gaps measured.
        uint32_t startMs;              // When monitoring began.
        uint32_t reportGapUs;          // A new worst gap the main loop has yet to report (0 = none).
        bool     frozenReported;       // "Z80 not executing at all" already announced for this freeze.
        uint32_t windowMaxUs;          // Worst gap within the current reporting window.
        uint32_t windowOver4ms;        // Gaps past the deadline within the current window.
        uint32_t windowSlices;         // Slices run within the current window (for the execution rate).
        uint32_t windowStartMs;        // When the current window opened.
    } stallMon;
    volatile uint32_t intPinLowCount;  // Diagnostic: count of z80_run loops where /INT (GPIO33) was LOW.
    uint32_t        m1DelayCount;      // Virtual mode: T-state counter for delaying M1 bus cycles after EI.

    // Software interrupt source — a generic hook that lets a fully-emulated (software-only) virtual
    // device (e.g. an emulated Z80 SIO on an expansion card) participate in the Z80 maskable-interrupt
    // / IM2 vectored-interrupt sequence without a physical interrupt chip on the bus. The three
    // /INT-sampling sites (fetchOpcode/nop/reti) OR swIntAssert into the physical /INT (GPIO33) level;
    // Z80CPU_readIntAck returns swIntAckVector() during the INTA cycle when swIntAssert is set; and the
    // default Z80CPU_reti calls swIntReti() for daisy-chain EOI. NULL/false when unused (no overhead
    // beyond a single bool read per fetch). Written by Core 1 (and the Core 0 USB service, which only
    // toggles the bool — atomic on ARM).
    volatile bool   swIntAssert;       // Software /INT line level (a virtual device requests an interrupt).
    uint8_t       (*swIntAckVector)(t_Z80CPU *cpu); // INTA vector supplier when swIntAssert set (NULL -> 0xFF).
    void          (*swIntReti)(t_Z80CPU *cpu);      // RETI/EOI notify for the software daisy chain (NULL -> none).

    // Pending task from Core 0 — processed by Core 1 in the emulation loop.
    // Core 0 writes these, Core 1 reads and clears pendingTask.
    volatile enum Z80CPU_TASK_NAME pendingTask;// Task to execute (0 = none pending).
    volatile bool   pendingTaskReady;  // True = Core 0 has posted a task.
    char            pendingTaskParam[128];// Parameter string for the task.

#ifdef INCLUDE_DBGSH
    // --- Debug / ICE support (written by Core 0, read by Core 1) ---
    volatile bool   dbgBpActive;           // True if any breakpoint is set — Core 1 checks this flag.
    volatile bool   dbgBpHit;              // True when Core 1 hits a breakpoint (Core 0 reads and clears).
    volatile uint16_t dbgBpHitAddr;        // PC value at breakpoint hit.
    uint16_t        dbgBpAddr[DBG_MAX_BP]; // Breakpoint addresses.
    bool            dbgBpUsed[DBG_MAX_BP]; // True if slot has a breakpoint set.
    int             dbgBpCount;            // Number of active breakpoints.
    volatile int    dbgStepCount;          // >0: Core 1 executes N instructions then re-holds. 0 = normal run.
    volatile bool   dbgCaptureInstr;       // True = callbacks capture instruction bytes.
    volatile bool   dbgTraceEnabled;       // True = Core 1 records PC+opcode into trace ring.
    volatile uint32_t dbgTraceHead;        // Write index into trace ring (wraps at DBG_TRACE_SZ).
    volatile uint32_t dbgTraceCount;       // Total entries written (for wrap detection).
    uint32_t        dbgTrace[DBG_TRACE_SZ];// Ring buffer: [31:16]=PC, [15:8]=opcode, [7:0]=flags(F register).

    // Fetch corruption detection — re-reads physical memory to verify fetched opcode.
    volatile bool   dbgVerifyEnabled;      // True = verify EVERY fetch (doubles bus traffic).
    volatile uint32_t dbgCorruptCount;     // Total corruptions detected.
    volatile uint32_t dbgCorruptHead;      // Write index into corruption log.
    uint32_t        dbgCorrupt[DBG_CORRUPT_SZ]; // Log: [31:16]=PC, [15:8]=fetched, [7:0]=verified.

    // Driver-registered debug hooks for machine-specific trace commands.
    t_DbgShellHooks dbgHooks;
#endif
};

// A block's attributes. Banks from MEMORY_ATTR_BANKS on have none: no wait states, no T cycle sync.
#if MEMORY_ATTR_BANKS < MEMORY_PAGE_BANKS
extern t_memAttr z80NoAttr;                     // In SRAM: Core 1 reads it, never flash.
#define Z80_MEMATTR(cpu, bank, block) ((bank) < MEMORY_ATTR_BANKS ? &(cpu)->_memAttr[bank][block] : &z80NoAttr)
#else
#define Z80_MEMATTR(cpu, bank, block) (&(cpu)->_memAttr[bank][block])
#endif

// Bitmap helpers for memioMap — 1 bit per Z80 address in fast SRAM.
// Check before accessing memioPtr in PSRAM to avoid slow SPI reads on the hot path.
#define MEMIO_BIT_SET(cpu, addr)    ((cpu)->memioMap[(addr) >> 3] |=  (1 << ((addr) & 7)))
#define MEMIO_BIT_CLR(cpu, addr)    ((cpu)->memioMap[(addr) >> 3] &= ~(1 << ((addr) & 7)))
#define MEMIO_BIT_TEST(cpu, addr)   ((cpu)->memioMap[(addr) >> 3] &   (1 << ((addr) & 7)))

#ifdef INCLUDE_DBGSH
// Instruction capture buffer — in SRAM for cross-core coherency.
// Declared in Z80CPU.c, accessed from dbgsh.c.
extern volatile uint8_t g_dbgInstrBytes[4];
extern volatile uint8_t g_dbgInstrLen;
extern volatile uint16_t g_dbgBusFetchAddr;
extern volatile uint8_t g_dbgForceM1Wait;
extern volatile uint8_t g_dbgForceIOWait;

// PIO program offsets — declared static in Z80CPU.c, exposed for piodbg diagnostic.
extern uint offset_addr, offset_data;
extern uint offsetCycle, offset_busrq;
extern uint offset_nmi, offset_wait, offset_sync, offset_reset;
#endif

// Wait 4 host CLK cycles after purely-virtual I/O so the host ASIC gets its
// expected bus idle time for DRAM refresh / video DMA.  Only needed when the
// handler does NO physical bus transaction itself (e.g. virtual FDC, printer).
// Handlers that call readPhysicalIO/writePhysicalIO already generate bus time.
#define VIRTUAL_IO_WAIT(cpu) do {                                               \
    if ((cpu)->virtualIOWait) {                                                 \
        volatile uint32_t *_hi = &((sio_hw_t *)0xd0000000)->gpio_hi_in;        \
        for (int _i = 0; _i < 4; _i++) {                                       \
            while (!(*_hi & (1u << 3))) tight_loop_contents();                  \
            while ( (*_hi & (1u << 3))) tight_loop_contents();                  \
        }                                                                       \
    }                                                                           \
} while(0)

// Set a memioPtr entry and update the SRAM bitmap.
#define MEMIO_SET(cpu, addr, func) do { \
    (cpu)->_z80PSRAM->memioPtr[(addr)] = (t_MemoryFunc)(func); \
    if ((func) != NULL) MEMIO_BIT_SET(cpu, addr); \
    else                MEMIO_BIT_CLR(cpu, addr); \
} while(0)

// Struct for double-value pair
typedef struct
{
    double          constant;          // Voltage * 100 to compare against
    enum vreg_voltage value;           // Value to return on match
} t_doubleValuePair;

// Public function prototypes
t_Z80CPU *Z80CPU_init(void);
int Z80CPU_init_pio(void);
void Z80CPU_deinit(t_Z80CPU *cpu);
bool Z80CPU_configFromJSON(t_Z80CPU *cpu, int cfgAppNo);
bool Z80CPU_parseJSONStore(t_Z80CPU *cpu, cJSON *configRoot, uint8_t cfgApp, char *json);
extern volatile uint32_t g_z80CycleCount;      // T-states of the slices done (_Z80.cycles: of this one).
extern volatile bool Z80CPU_refreshRead;       // refreshEnable: refresh with a plain read of the row, no M1 or /RFSH.
extern volatile bool Z80CPU_softReset;         // The next forceReset is the CPU's and the drivers' only: no /RESET pulse.
void Z80CPU_ForceHostResetActive(t_Z80CPU *cpu, bool resetHardware);
void Z80CPU_reset(t_Z80CPU *cpu, bool physicalReset);
void Z80CPU_cpu_init(t_Z80CPU *cpu);
void Z80CPU_cpu(t_Z80CPU *cpu);

// Private prototypes used by JSON configuration.
bool Z80CPU_configMemoryFromJSON(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, cJSON *memorymap, size_t items);
bool Z80CPU_configIOFromJSON(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, cJSON *iomap, size_t items);
bool Z80CPU_configVirtualFromJSON(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, cJSON *virtualmap, size_t items);
uint32_t Z80CPU_ReadROM(t_FlashAppConfigHeader *appConfig,
                        const char *fileName,
                        void *ctx,
                        void *cfg,
                        void (*cb)(void *ctx, void *cfg, char *buf, int len),
                        uint8_t *memLocation,
                        int maxLen,
                        int startFilePos);
uint8_t Z80CPU_getMemoryType(const char *input);
t_MemoryFunc Z80CPU_getMemoryFunc(const char *funcName);
t_MemoryTask Z80CPU_getMemoryTask(const char *taskName);
t_VirtualFunc Z80CPU_getVirtualFunc(const char *funcName);

// Private prototypes for internal memory access functions or dedicated address range functions.
// Used and mapped within the funcMap[] array.
uint8_t Z80CPU_refreshDRAM(void *context, bool read, uint16_t addr, uint8_t data);
void    Z80CPU_refreshHeld(t_Z80CPU *cpu);
extern volatile uint8_t Z80CPU_writeTail;         // How a memory write on the bus ends (Z80CPU_writePhysicalMem).
extern volatile uint8_t Z80CPU_fetchTail;         // How an M1 cycle on the bus ends: 0 cycle_refresh, or Z80CPU_fetchTailed's.
uint8_t Z80CPU_fetchTailed(t_Z80CPU *cpu, uint16_t addr, uint8_t tail);
void    Z80CPU_disableBusrq(void);   // Disable BUSRQ SM and clear IRQ6 — for machines without BUSRQ.

// Bus arbitration helpers used by virtual bus-master devices (e.g. a Z80DMA device).
// /BUSACK is owned by the z80_busrq PIO SM, so it must be driven through PIO1 and never via gpio_put().
void    Z80CPU_setBusAck(bool assert);        // Assert/release /BUSACK while a virtual master owns the bus.
bool    Z80CPU_hostBusRequested(void);        // True while a real host /BUSRQ is pending (PIO1 IRQ6).
void    Z80CPU_applyGpioConfig(t_Z80CPU *cpu);  // Apply drive strength/slew rate from JSON config.

// Private prototypes for memory setup tasks.
// Used and mapped within the taskMap[] array.
void Z80CPU_taskMirrorPhysicalToInternalRAM(t_Z80CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);
void Z80CPU_taskMirrorInternalRAMToPhysical(t_Z80CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size);
void Z80CPU_task(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

uint8_t Z80CPU_virtualData(bool read, uint16_t addr, uint8_t data);

// Private virtual configuration functions.
// Used and mapped within the virtualFuncMap[] array.
uint8_t Z80CPU_configureAsMZ700(t_Z80CPU *cpu, t_drvConfig *config);

// Private function prototypes
uint8_t Z80CPU_fetchPhysicalMem(t_Z80CPU *cpu, uint16_t addr);
uint8_t Z80CPU_readPhysicalMem(t_Z80CPU *cpu, uint16_t addr);
bool    Z80CPU_writePhysicalMem(t_Z80CPU *cpu, uint16_t addr, uint8_t data);
uint8_t Z80CPU_readPhysicalIO(t_Z80CPU *cpu, uint16_t addr);
bool    Z80CPU_writePhysicalIO(t_Z80CPU *cpu, uint16_t addr, uint8_t data);
bool    Z80CPU_waitPhysicalStates(t_Z80CPU *cpu, uint32_t waitTStates);
bool    Z80CPU_syncPhysical(t_Z80CPU *cpu);
bool    Z80CPU_syncPhysicalStates(t_Z80CPU *cpu, uint32_t waitTStates);
uint8_t Z80CPU_fetchPhysicalIntVectorIM02(t_Z80CPU *cpu, uint16_t addr);
uint8_t Z80CPU_fetchPhysicalNMIAck(t_Z80CPU *cpu, uint16_t addr);

// Callback prototypes used by the Z80 emulation.
uint8_t Z80CPU_readMem(t_Z80CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t waitStates);
bool    Z80CPU_writeMem(t_Z80CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t waitStates, uint8_t data);
uint8_t Z80CPU_readIO(t_Z80CPU *cpu, uint16_t addr);

// Execution stall monitor - see t_Z80CPU.stallMon.  Core 0 only.
void Z80CPU_stallMonStart(t_Z80CPU *cpu);
void Z80CPU_stallMonReset(t_Z80CPU *cpu);
void Z80CPU_stallMonPoll(t_Z80CPU *cpu);        // Core 0 main loop: emits findings (never from the timer IRQ).
bool    Z80CPU_writeIO(t_Z80CPU *cpu, uint16_t addr, uint8_t data);
uint8_t Z80CPU_fetchOpcode(void *context, uint16_t address);
uint8_t Z80CPU_fetchByte(void *context, uint16_t address);
uint8_t Z80CPU_readByte(void *context, uint16_t address);
void    Z80CPU_writeByte(void *context, uint16_t address, uint8_t value);
void    Z80CPU_serviceSignals(t_Z80CPU *cpu);   // /INT sample + NMI/BUSRQ service, no bus cycle.

// Cycle-engine context, exported for machine-specific bus-cycle variants.  The PCW's timing-matched
// streams live in ITS DRIVER (PCW9512.c), not in this core, so other hosts are untouched; they need
// the state-machine numbers and the z80_cycle program's label addresses to push their own streams.
// Filled once at init, read-only thereafter.
typedef struct {
    uint32_t smAddr;                 // pio_0 address SM.
    uint32_t smData;                 // pio_0 data SM.
    uint32_t smCycle;                // pio_1 cycle SM.
    uint32_t offsetCycle;            // z80_cycle program load offset (WAIT_CYCLE_READY needs it).
    uint32_t cycleWait;              // offsetCycle + CYCLE_WAIT      (TW loop entry).
    uint32_t cycleWaitEval;          // offsetCycle + CYCLE_WAIT_EVAL (/WAIT pin check).
    uint32_t cycleData;              // offsetCycle + CYCLE_DATA      (T3 data sampling).
    uint32_t cycleRefresh;           // offsetCycle + CYCLE_REFRESH   (T3/T4 refresh phase).
    uint32_t cycleEnd;               // offsetCycle + CYCLE_END       (cleanup / signal done).
} t_Z80PioCtx;
extern t_Z80PioCtx g_z80PioCtx;
uint8_t Z80CPU_readIntAck(void *context, uint16_t address);
uint8_t Z80CPU_fetchIntAckIM0(void *context, uint16_t address);
uint8_t Z80CPU_nmia(void *context, uint16_t address);
void    Z80CPU_ldia(void *context);
void    Z80CPU_ldra(void *context);
void    Z80CPU_reti(void *context);
void    Z80CPU_retn(void *context);
uint8_t Z80CPU_illegal(void *context, uint8_t opcode);
uint8_t Z80CPU_nop(void *context, uint16_t address);
void    Z80CPU_halt(void *context, zboolean state);

#endif  // Z80CPU_H
