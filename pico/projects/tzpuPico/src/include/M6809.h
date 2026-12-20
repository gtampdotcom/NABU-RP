/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809.h
// Created:         October 2026
// Author(s):       Philip Smart
// Description:     Motorola MC6809 / Hitachi HD6309 CPU core - public interface.
//
//                  The core is a BUS-CYCLE GENERATOR: every bus cycle the real chip performs -
//                  opcode and operand fetches, reads, writes, the "don't care" cycles at $FFFF and
//                  the discarded reads of real addresses (PC+1 on inherent instructions and the
//                  like) - is handed to the bus layer as ONE call carrying a 32-bit descriptor.
//                  The descriptor says what kind of cycle it is, its address and the per-cycle
//                  status the 6809E puts on its pins (LIC, BUSY, BS for vector fetches), so the
//                  physical bus layer can reproduce the real chip's pin activity exactly and can
//                  issue cycles that need no data (writes, dummies, discards) without waiting.
//                  See docs/PICO6809_DESIGN.md section 4.3.
//
//                  One core serves both CPUs: cpu->model selects MC6809 or HD6309, and on the
//                  HD6309 MD bit 0 selects native mode (extra registers, new instructions, native
//                  cycle counts). Emulation mode is cycle-identical to the MC6809.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 - Initial interface for the pico6809 port.
//                  Oct 2026 - Cycle-exact line latching: linesCaps / M6809_LINECAP_NMIEDGE and
//                             M6809_LINE_NMIEDGE (additive: a zeroed linesCaps selects the exact
//                             per-cycle sampling, so existing bus layers need no change).
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify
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

#ifndef M6809_H
#define M6809_H

#pragma GCC optimize ("O2")

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Condition code register (CC) bits.
#define M6809_CC_E       0x80  // Entire state stacked
#define M6809_CC_F       0x40  // FIRQ mask
#define M6809_CC_H       0x20  // Half carry
#define M6809_CC_I       0x10  // IRQ mask
#define M6809_CC_N       0x08
#define M6809_CC_Z       0x04
#define M6809_CC_V       0x02
#define M6809_CC_C       0x01

// HD6309 mode register (MD) bits.
#define M6309_MD_NATIVE  0x01  // Native mode (write only)
#define M6309_MD_FIRQALL 0x02  // FIRQ stacks the entire state like IRQ (write only)
#define M6309_MD_ILLEGAL 0x40  // Set by an illegal-instruction trap (read only)
#define M6309_MD_DIVZERO 0x80  // Set by a divide-by-zero trap (read only)

// CPU models (cpu->model).
#define M6809_MODEL_MC6809   0
#define M6809_MODEL_HD6309   1

// Interrupt / control line bits, as returned by the optional lines() sampler and as held in
// cpu->lines. A bit SET means the line is ACTIVE (the pin is low).
#define M6809_LINE_IRQ   0x01
#define M6809_LINE_FIRQ  0x02
#define M6809_LINE_NMI   0x04  // Level as seen; the core does the falling-edge detection.
#define M6809_LINE_HALT  0x08
#define M6809_LINE_NMIEDGE 0x10 // OPTIONAL: "a /NMI falling edge occurred since the previous sample"
                                // (a hardware edge latch, reported once and then cleared by the
                                // sampler). The core treats it as an edge whatever the NMI level bit
                                // says, so a pulse shorter than the gap between two samples - or a
                                // release and re-assert between them - is never lost. With
                                // M6809_LINECAP_NMIEDGE it is the ONLY edge source (the level is not
                                // edge-detected, so one edge can never count twice); without, the
                                // level is edge-detected as well. With no sampler
                                // (lines in cpu->lines) the core clears this bit in cpu->lines itself
                                // when it consumes it, so m6809_setLines(cpu, lines | NMIEDGE) posts one
                                // edge.

// Line-sampling capabilities of the bus layer (cpu->linesCaps), set by the bus layer AFTER
// m6809_init() (which clears them, like the callbacks).
//
// When the lines are sampled. The real MC6809 - and XRoar - latch /IRQ and /FIRQ before EVERY bus
// cycle (the latch is overwritten each cycle) and OR "/NMI edge seen AND armed" into the NMI latch on
// every cycle; at the end of each instruction the latches become the levels the next instruction
// boundary acts on. HALT is not latched: it is read at the instruction boundary (and, in SYNC/CWAI,
// after each idle cycle). The core reproduces that exactly in one of two ways:
//
//   linesCaps = 0 (default): the sampler (or cpu->lines) is read before EVERY bus cycle. Exact for
//     any line, whatever the bus layer does - one sampler call per bus cycle.
//
//   linesCaps & M6809_LINECAP_NMIEDGE: the bus layer guarantees that every /NMI falling edge is caught
//     by hardware (e.g. a PIO edge catcher) and reported through M6809_LINE_NMIEDGE at the next sample.
//     NMI then no longer needs a sample on every cycle - an edge caught at any earlier cycle of the
//     instruction is still there at the last one - and /IRQ /FIRQ only matter on the cycle whose latch
//     survives to the boundary, so the core samples only:
//       - at each step start (instruction boundary / idle cycle) - as it always has, for HALT;
//       - before the LAST cycle of each instruction / interrupt entry (the cycles carrying LIC);
//       - before the opcode fetch after a page prefix ($10/$11), for HD6309 native instructions whose
//         last cycle is that fetch;
//       - before the last cycle of CWAI (it carries no LIC) and the write of each TFM byte;
//       - after each SYNC/CWAI idle cycle (the HALT decision) and at NMI dispatch (XRoar drops an NMI
//         edge that arrived during the stacking).
//     Without the edge latch an NMI level must stay low, and high, for at least one cycle start each
//     to be seen (the data sheet's minimum pulse widths); the edge latch has no such limit.
//     That is about one extra sampler call per INSTRUCTION instead of one per bus cycle, and is
//     bus-identical to sampling every cycle (src/test/M6809 checks both against XRoar).
#define M6809_LINECAP_NMIEDGE  0x01
//
//   linesCaps & M6809_LINECAP_POSTLIC (with M6809_LINECAP_NMIEDGE and a live sampler; ignored
//     otherwise): the same latch-critical samples, but each is taken right AFTER the cycle call it
//     belongs to instead of before it, and the sampler must then report the lines AS OF THE START OF
//     THE CYCLE JUST ISSUED (and an NMI edge only if it fell before that start). Only the sample
//     sites move - the step-start and after-idle samples stay where they are, and a sample's value is
//     still only acted on at the next instruction boundary, so the result is identical. It exists
//     for a bus layer that runs AHEAD of the bus (cycles queued, reads served from a shadow): before
//     the cycle call the cycle has not reached the socket yet, after it the bus layer can wait until
//     that cycle is being driven and sample the pins then - XRoar's "latch before each cycle" moment -
//     while the cycle after it still has a whole bus cycle to be issued. The cycles followed by such a
//     sample carry M6809_DESC_SAMPLE, so the bus layer knows which drive to wait for. src/test/M6809
//     checks it against XRoar like the other two.
#define M6809_LINECAP_POSTLIC  0x02

typedef uint8_t     t_Mc8;
typedef uint16_t    t_Mc16;
typedef uint32_t    t_Mc32;
typedef int32_t     t_McsSize;
typedef uint32_t    t_McuSize;

//-------------------------------------------------------------------------------------------------------
// Bus cycle descriptor.
//
//   bits  0-15  address
//   bits 16-18  kind (M6809_CYC_*)
//   bit  19     LIC  - this is the Last Instruction Cycle (the next cycle is an opcode fetch)
//   bit  20     BUSY - read-modify-write, first byte of a 16-bit operand, or first vector byte
//   bit  21     BS   - vector fetch / interrupt acknowledge (BA/BS = 01)
//   bit  22     reserved, zero (the bus layer's BA - M6809CPU.h)
//   bit  23     SAMPLE - (only with M6809_LINECAP_POSTLIC in effect) the core will call the line
//               sampler right after this cycle and wants the lines as of this cycle's start: set on
//               the LIC cycles and the few non-LIC latch-critical cycles. Not a bus signal.
//   bits 24-31  reserved, zero
//
// Kinds. Only READ, FETCH, OPERAND and VECTOR return data the core uses; the bus layer may treat
// WRITE, DUMMY and DISCARD as fire-and-forget and return immediately.
//   READ     data read the instruction uses (memory operand, stack pull, indirect pointer, ...)
//   WRITE    data write; the byte is the cycle call's data argument
//   DUMMY    VMA-false "don't care" cycle: address is always $FFFF, R/W high, AVMA low
//   DISCARD  a real read whose data the CPU ignores (e.g. PC+1 after an inherent opcode). It MUST
//            appear on the bus at that address - hosts see it - but the byte is not needed.
//   FETCH    opcode fetch, including the $10/$11 page prefix and the following opcode byte
//   OPERAND  operand / post-byte fetch from the instruction stream (address = PC)
//   VECTOR   interrupt / reset vector read (BS is also set)
//-------------------------------------------------------------------------------------------------------
#define M6809_CYC_READ     0u
#define M6809_CYC_WRITE    1u
#define M6809_CYC_DUMMY    2u
#define M6809_CYC_DISCARD  3u
#define M6809_CYC_FETCH    4u
#define M6809_CYC_OPERAND  5u
#define M6809_CYC_VECTOR   6u

#define M6809_DESC_ADDR(d)    ((t_Mc16)((d) & 0xFFFFu))
#define M6809_DESC_KIND(d)    (((d) >> 16) & 0x7u)
#define M6809_DESC_LIC        (1u << 19)
#define M6809_DESC_BUSY       (1u << 20)
#define M6809_DESC_BS         (1u << 21)
#define M6809_DESC_SAMPLE     (1u << 23)
#define M6809_DESC(kind, addr) ((t_Mc32)(addr) | ((t_Mc32)(kind) << 16))

// Bus cycle callback: perform ONE bus cycle described by desc. For WRITE, data is the byte to
// write. Returns the byte read (ignored by the core for WRITE/DUMMY/DISCARD).
typedef t_Mc8 (*t_M6809Cycle)(void *context, t_Mc32 desc, t_Mc8 data);

// Optional live line sampler. Returns the M6809_LINE_* bits currently ACTIVE. When set, the core
// calls it instead of reading cpu->lines - the M6502 core's lesson: a level latched once per run slice
// goes stale. It is called before every bus cycle, or only at the latch-critical cycles when the bus
// layer declares M6809_LINECAP_NMIEDGE (see linesCaps above); it may be called more than once for
// the same cycle, so it must be idempotent apart from consuming M6809_LINE_NMIEDGE.
typedef t_Mc8 (*t_M6809Lines)(void *context);

// CPU run states (cpu->state).
#define M6809_STATE_RUN    0   // Executing instructions
#define M6809_STATE_SYNC   1   // SYNC: waiting for any interrupt line (BA/BS = 10)
#define M6809_STATE_CWAI   2   // CWAI: state stacked, waiting for an unmasked interrupt
#define M6809_STATE_HALT   3   // HALT line asserted and acknowledged (BA/BS = 11, bus floated)
// Internal states (core-private sub-steps of the data sheet flow chart; visible to the debugger).
#define M6809_STATE_TFM       4  // HD6309 TFM block transfer in progress (one byte per step)
#define M6809_STATE_RESET     5  // reset sequence pending (waits here while HALT is asserted)
#define M6809_STATE_HCF       6  // MC6809 $14/$15/$CD lock-up: dummy cycles until reset
#define M6809_STATE_RUN_NOHALT 7 // instruction boundary that skips the HALT test (after SYNC / TFM)
#define M6809_STATE_SYNC_HALT 8  // SYNC with HALT asserted
#define M6809_STATE_CWAI_HALT 9  // CWAI wait with HALT asserted
#define M6809_STATE_RESET_HALT 10 // reset sequence held by HALT (after its first cycle)

typedef struct
{
    // Registers. D = A:B and, on the HD6309, W = E:F and Q = D:W. Little-endian host (ARM, x86).
    union { t_Mc16 d; struct { t_Mc8 b, a; }; };
    union { t_Mc16 w; struct { t_Mc8 f, e; }; };   // HD6309 only
    t_Mc16      x, y, u, s, pc;
    t_Mc16      v;                // HD6309 only: transfer value register
    t_Mc8       dp;               // Direct page
    t_Mc8       cc;               // Condition codes
    t_Mc8       md;               // HD6309 only: mode register

    // Model and state.
    t_Mc8       model;            // M6809_MODEL_*
    t_Mc8       state;            // M6809_STATE_*
    t_Mc8       lines;            // Latched M6809_LINE_* bits, used when lines() is NULL
    t_Mc8       nmiArmed;         // NMI is disabled from reset until S is first loaded
    t_Mc8       busAck;           // Set while HALT/bus grant is acknowledged (bus layer floats)
    t_Mc8       linesCaps;        // M6809_LINECAP_* of the bus layer (0 = sample every bus cycle)
    t_Mc8       samplePost;       // (core-private) POSTLIC in effect for this run() slice
    // Interrupt sampling state, held in one word so the per-instruction "anything to do?" test is
    // a single load. intLatch = levels latched during the current instruction (M6809_LINE_* bits,
    // NMI bit = armed edge), intActive = latched at the end of the previous instruction - the
    // value the next instruction boundary acts on (data sheet: one instruction of latency).
    union {
      struct {
    t_Mc8       nmiPrev;          // Previous NMI level, for edge detection
    t_Mc8       nmiPending;       // Falling edge seen, not yet serviced
    t_Mc8       intLatch;         // (core-private)
    t_Mc8       intActive;        // (core-private)
      };
      uint32_t  intAny;
    };
    t_Mc8       m;                // HD6309 internal "M" scratch register (visible through e.g.
                                  // ADDR DP,X and the DIVD/MULD/OIM side effects)
    t_Mc8       tfmSrc, tfmDst;   // HD6309 TFM source / destination register (0-4 = D X Y U S)
    t_Mc16      tfmSrcMod;        // TFM pointer steps (+1, -1 or 0, as 16-bit two's complement)
    t_Mc16      tfmDstMod;
    t_McuSize   cycles;           // Cumulative bus cycles

    // Device timers - identical semantics to t_M6502 (cycles until the callback runs at an
    // instruction boundary, 0 = idle), held in one word so the per-instruction test is one load.
    union {
      struct {
    t_Mc16      devDelay;
    t_Mc16      devDelay2;
      };
      uint32_t  devDelayAny;
    };
    void      (*devTimer)(void *context);
    void      (*devTimer2)(void *context);

    // Callbacks.
    void        *context;
    t_M6809Cycle cycle;           // REQUIRED: one call per bus cycle
    t_M6809Lines linesFn;         // OPTIONAL: live line sampler (see above)
    void       (*illegal)(void *context, t_Mc16 pc, t_Mc8 opcode); // OPTIONAL: undefined-opcode
                                  // notification (MC6809 executes its undocumented behaviour anyway;
                                  // the HD6309 also takes its illegal-instruction trap).

    // Core-private: the cycle call actually made, chosen by m6809_run() from cycle / context /
    // linesCaps on entry (cycle itself, or a wrapper that samples the lines first).
    t_M6809Cycle cycleRun;
    void        *cycleRunCtx;
} t_M6809;

// Public API - implemented in M6809.c.
void      m6809_init(t_M6809 *cpu, t_Mc8 model);       // clear state, select model, no bus activity
void      m6809_reset(t_M6809 *cpu);                    // hardware reset: next run() fetches $FFFE
t_McsSize m6809_run(t_M6809 *cpu, t_McsSize cycles);   // run >= cycles bus cycles (whole
                                                        // instructions); returns cycles executed
void      m6809_setLines(t_M6809 *cpu, t_Mc8 lines);    // update cpu->lines (no live sampler);
                                                        // M6809_LINE_NMIEDGE posts one NMI edge

// Register access helpers for the debugger and tests.
static inline t_Mc32 m6809_getQ(const t_M6809 *cpu) { return ((t_Mc32) cpu->d << 16) | cpu->w; }
static inline void   m6809_setQ(t_M6809 *cpu, t_Mc32 q) { cpu->d = (t_Mc16)(q >> 16); cpu->w = (t_Mc16) q; }
static inline bool   m6809_isNative(const t_M6809 *cpu) { return cpu->model == M6809_MODEL_HD6309 && (cpu->md & M6309_MD_NATIVE); }

#endif // M6809_H
