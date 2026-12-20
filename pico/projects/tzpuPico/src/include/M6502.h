/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6502.h
// Created:         July 2024
// Author(s):       Philip Smart
// Description:     M6502 CPU
//                  MOS 6502 CPU emulator written in ANSI C
//                  Modeled after the redcode/Z80 emulator for drop-in compatibility in the pico6502.
//                  Implements all 151 official instructions and all undocumented opcodes
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2025 v1.0 - Initial write of the M6502 emulator.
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

#ifndef M6502_H
#define M6502_H

#pragma GCC optimize ("O2")

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>   // NULL — do not define it locally, that clashes with the C library definition.

// Flag bits
#define FLAG_N           0x80
#define FLAG_V           0x40
#define FLAG_U           0x20  // Unused, always 1 on push
#define FLAG_B           0x10
#define FLAG_D           0x08
#define FLAG_I           0x04
#define FLAG_Z           0x02
#define FLAG_C           0x01

// Helper macros
// The macro argument must be fully parenthesised: without it, SET_NZ(x & 0xFF) expands the Z test
// to "x & 0xFF == 0", and == binds tighter than &, so Z is computed as "x & 0" — always false.
// SET_NZ via a 256-entry RAM table (m6502_nzTable[v] = (v&0x80)|(v?0:FLAG_Z)) - one byte load
// replaces the two per-ALU-op conditionals. RAM-resident (filled at reset) so Core 1 never
// XIP-stalls on it. The old branchy form is kept for reference in the git history.
extern unsigned char m6502_nzTable[256];
#define SET_NZ(val)      (cpu->f = (cpu->f & ~(FLAG_N | FLAG_Z)) | m6502_nzTable[(unsigned char)(val)])
#define SET_C(val)       (cpu->f = (cpu->f & ~FLAG_C) | ((val) ? FLAG_C : 0))
#define GET_C            (cpu->f & FLAG_C)

typedef uint8_t     t_Mc8;
typedef uint16_t    t_Mc16;
typedef int32_t     t_McsSize;
typedef uint32_t    t_McuSize;

typedef t_Mc8 (*t_M6502Read)(void *, t_Mc16);
typedef void (*t_M6502Write)(void *, t_Mc16, t_Mc8);
typedef void (*t_M6502Nmi)(void *);
typedef void (*t_M6502Irq)(void *);
typedef void (*t_M6502Halt)(void *, t_Mc8);

typedef struct
{
    // 6502 registers
    t_Mc8       a;                // Accumulator
    t_Mc8       x;                // X index
    t_Mc8       y;                // Y index
    t_Mc8       s;                // Stack pointer (0x0100 + s)
    t_Mc8       f;                // Processor status (flags: NV- BDIZC)
    t_Mc16      pc;               // Program counter

    // State
    t_McuSize   cycles;           // Cumulative cycles
    t_McuSize   cycleLimit;       // For run
    t_Mc8       halted;           // Halted state (for KIL opcodes)
    t_Mc8       irqLevel;         // IRQ line state (level-triggered)
    t_Mc8       nmiEdge;          // NMI edge detect (pulse)
    union {                       // Both device-timer counts in one word: the per-instruction test
      struct {                    // is a single 32-bit load of devDelayAny (0 = both idle).
    t_Mc16      devDelay;         // Device timer: cycles until devTimer() is called at an instruction
                                  // boundary (0 = idle). A virtual device uses it to raise its next
                                  // data request / completion a real byte-time after the last transfer
                                  // - status and interrupt changing together, and never from inside
                                  // the host's interrupt handler (the 8271's 64us/byte = 128 cycles).
    t_Mc16      devDelay2;        // Second device timer slot, same semantics: a device that needs its own
      };                          // cadence (the Econet ADLC's 40us byte time) while another owns devTimer.
      uint32_t  devDelayAny;
    };
    void      (*devTimer)(void *context);
    void      (*devTimer2)(void *context);
    t_Mc16      options;          // CPU type options, ie. 6502, 6512 etc
    t_Mc8       cmos;             // 65C02/65C12 core: CMOS instruction set ((zp), STZ, BRA,
                                  // PHX/PHY, TSB/TRB, BIT variants, JMP bugs fixed; NMOS
                                  // undocumented opcodes become defined NOPs, nothing jams).

    // Callbacks
    void        *context;
    t_M6502Read  fetchOpcode;
    t_M6502Read  fetch;
    t_M6502Read  read;
    t_M6502Write write;
    t_M6502Nmi   nmi;
    t_M6502Irq   irq;
    t_M6502Halt  halt;            // Called on halt (KIL) or BRK if needed

    // OPTIONAL live /IRQ line sampler. A real 6502 samples the level-triggered /IRQ line EVERY
    // instruction; a latched irqLevel refreshed once per emulation slice can go STALE within the
    // slice - observed on the BBC: early MOS init silences the interrupt sources (the ACIA keeps
    // asserting through /RES - no reset pin) and then CLIs in the same slice, so the stale latched
    // level fired a PHANTOM interrupt through a not-yet-valid vector -> jump to $0002 -> KIL (the
    // "first BREAK press is ignored" fault). When set, m6502_run consults this callback at each
    // interrupt-check instead of irqLevel; leave NULL (the simulator does) for latched semantics.
    t_Mc8      (*irqLine)(void *context);

    // OPTIONAL opcode-fetch pipelining, mirroring real silicon: a 6502 puts the NEXT opcode's
    // fetch on the bus during the final cycle of the current instruction, and DISCARDS the fetched
    // byte when an interrupt wins the race. When both callbacks are set, m6502_run issues the next
    // opcode fetch immediately after each instruction's execute (fetchIssue - must not block on
    // the data) and collects the byte at the top of the next iteration (fetchCollect - blocks for
    // the remaining bus time). The cycle accounting and interrupt-line sampling run while the bus
    // works = the C time is hidden behind the bus cycle. Interrupt entry and run-slice exit drain
    // a live prefetch by collecting and discarding it - exactly the real chip's dummy fetch.
    // Leave NULL (the simulator does) for the classic strictly-serial fetchOpcode path.
    void       (*fetchIssue)(void *context, t_Mc16 addr, t_Mc8 isOpcode);
    t_Mc8      (*fetchCollect)(void *context);
    t_Mc8       prefetchLive;     // core-internal: an issued opcode fetch is in flight.
    t_Mc8       pipelineFetch;    // TARGET, unknown-map mode: overlap the next opcode fetch with
                                  // this instruction's tail work (the real 6502's fetch overlap).
                                  // Set by the bus layer when no I/O window is declared - the
                                  // serve/stream engine is gated off there, so the serial path
                                  // otherwise pays C-gap + bus-wait per op (vanilla-at-37%).

    // Stub fields for Z80 compatibility (unused)
    /*
    t_Mc8 b, c, d, e, h, l;
    t_Mc8 a_, f_, b_, c_, d_, e_, h_, l_;
    t_Mc16 ix, iy, sp;
    t_Mc16 memptr;
    t_Mc8 i;
    t_Mc8 r;
    t_Mc8 r7;
    t_Mc8 iff1, iff2, im;
    t_Mc8 q, last_q;
    t_Mc8 tstates;
    t_Mc8 stop;
    t_Mc8 patch; // Not a field, stub
*/
} t_M6502;

// Public API — implemented in M6502.c.
void      m6502_reset(t_M6502 *cpu);
void      m6502_power(t_M6502 *cpu, bool state);
void      m6502_nmi(t_M6502 *cpu);
t_McsSize m6502_interrupt(t_M6502 *cpu, t_Mc8 data);
t_McsSize m6502_run(t_M6502 *cpu, t_McsSize cycles);

// Internal helpers. These are file-static in M6502.c; the forward declarations live there rather
// than here so that translation units which merely include this header (M6502CPU.c and friends)
// do not pick up "static declared but never defined" diagnostics.
#if 0
static t_Mc8  fetch8(t_M6502 *cpu);
static t_Mc16 fetch16(t_M6502 *cpu);
static t_Mc8  mem_read(t_M6502 *cpu, t_Mc16 addr);
static void mem_write(t_M6502 *cpu, t_Mc16 addr, t_Mc8 val);
static void push8(t_M6502 *cpu, t_Mc8 val);
static t_Mc8  pull8(t_M6502 *cpu);
static void push16(t_M6502 *cpu, t_Mc16 val);
static t_Mc16 pull16(t_M6502 *cpu);
static t_Mc16 addr_zpg(t_M6502 *cpu);
static t_Mc16 addr_zpgx(t_M6502 *cpu);
static t_Mc16 addr_zpgy(t_M6502 *cpu);
static t_Mc16 addr_abs(t_M6502 *cpu);
static t_Mc16 addr_absx(t_M6502 *cpu, bool *pageCross);
static t_Mc16 addr_absy(t_M6502 *cpu, bool *pageCross);
static t_Mc16 addr_ind(t_M6502 *cpu);
static t_Mc16 addr_indx(t_M6502 *cpu);
static t_Mc16 addr_indy(t_M6502 *cpu, bool *pageCross);
static t_Mc16 addr_rel(t_M6502 *cpu);
static void adc(t_M6502 *cpu, t_Mc8 val);
static void sbc(t_M6502 *cpu, t_Mc8 val);
static void and_(t_M6502 *cpu, t_Mc8 val);
static void eor(t_M6502 *cpu, t_Mc8 val);
static void ora(t_M6502 *cpu, t_Mc8 val);
static void bit(t_M6502 *cpu, t_Mc8 val);
static void cmp(t_M6502 *cpu, t_Mc8 reg, t_Mc8 val);
static void inc_mem(t_M6502 *cpu, t_Mc16 addr);
static void dec_mem(t_M6502 *cpu, t_Mc16 addr);
static void asl_mem(t_M6502 *cpu, t_Mc16 addr);
static void asl_a(t_M6502 *cpu);
static void lsr_mem(t_M6502 *cpu, t_Mc16 addr);
static void lsr_a(t_M6502 *cpu);
static void rol_mem(t_M6502 *cpu, t_Mc16 addr);
static void rol_a(t_M6502 *cpu);
static void ror_mem(t_M6502 *cpu, t_Mc16 addr);
static void ror_a(t_M6502 *cpu);
static void slo(t_M6502 *cpu, t_Mc16 addr);
static void rla(t_M6502 *cpu, t_Mc16 addr);
static void sre(t_M6502 *cpu, t_Mc16 addr);
static void rra(t_M6502 *cpu, t_Mc16 addr);
static void sax(t_M6502 *cpu, t_Mc16 addr);
static void lax(t_M6502 *cpu, t_Mc16 addr);
static void dcp(t_M6502 *cpu, t_Mc16 addr);
static void isc(t_M6502 *cpu, t_Mc16 addr);
static void anc(t_M6502 *cpu, t_Mc8 val);
static void alr(t_M6502 *cpu, t_Mc8 val);
static void arr(t_M6502 *cpu, t_Mc8 val);
static void xaa(t_M6502 *cpu, t_Mc8 val);
static void ahx(t_M6502 *cpu, t_Mc16 addr);
static void tas(t_M6502 *cpu, t_Mc16 addr);
static void shy(t_M6502 *cpu, t_Mc16 addr);
static void shx(t_M6502 *cpu, t_Mc16 addr);
static void las(t_M6502 *cpu, t_Mc16 addr);
static void kil(t_M6502 *cpu);
#endif

#endif // M6502_H
