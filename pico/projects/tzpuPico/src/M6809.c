/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809.c
// Created:         October 2026
// Author(s):       Philip Smart
// Description:     M6809 CPU
//                  Motorola MC6809 / Hitachi HD6309 CPU emulator written in ANSI C (GNU case ranges).
//                  A BUS-CYCLE GENERATOR: every bus cycle the real chip performs - opcode, operand,
//                  data, vector, "don't care" ($FFFF) and discarded reads of real addresses - is one
//                  call to cpu->cycle() with a 32-bit descriptor (kind, address, LIC/BUSY/BS). See
//                  include/M6809.h and docs/PICO6809_DESIGN.md section 4.3.
//
//                  Implements:
//                    - MC6809: all documented instructions plus the undocumented opcode behaviour
//                      (page fall-through, NEG/LSR/DEC/CLR aliases, HCF, illegal RESET/SWI2/FIRQ,
//                      store-immediate, XADDD/XADDU, the $18 CC shift, the extra-cycle ANDCC).
//                    - HD6309: emulation and native mode (MD bit 0), registers E F W Q V MD and the
//                      internal M register, every 6309 instruction (TFM, bit ops, MULD/DIVD/DIVQ,
//                      the inter-register ALU ops, LDQ/STQ, OIM/AIM/EIM/TIM, ...), the illegal
//                      instruction and divide-by-zero traps through $FFF0, native-mode cycle counts
//                      and FIRQ-stacks-all (MD bit 1).
//
//                  Reference oracle: XRoar's mc6809.c / hd6309.c (Ciaran Anscomb, GPLv3+). The bus
//                  cycle sequence - (R/W, address, written data) per cycle - is IDENTICAL to XRoar for
//                  every instruction, interrupt entry, RTI, SYNC, CWAI, HALT and reset, in all three
//                  CPU modes; src/test/M6809 proves it differentially. Where XRoar and the data sheets
//                  disagree XRoar is followed (Dragon-proven) and the point is marked "XRoar:" below.
//
// Credits:         Instruction behaviour, undocumented-opcode semantics and cycle sequences follow
//                  XRoar (Ciaran Anscomb), which in turn credits the Motorola/Hitachi data sheets,
//                  "MC6809 Cycle-By-Cycle Performance", Darren Atkinson's 6809/6309 reference, David
//                  Banks [hoglet67], David Flamand [dfffffff] and Tim Lindner's 6309 fuzzing.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write for the pico6809 port.
//                  Oct 2026 v1.1 - Cycle-exact line latching (the lines may change at ANY bus cycle):
//                                  per-cycle sampling by default, or LIC-keyed sampling with the bus
//                                  layer's NMI edge latch (linesCaps); HALT read after SYNC/CWAI idle
//                                  cycles; NMI edge flag dropped where XRoar drops it.
//
// Notes:           Interrupt sampling model - XRoar's, cycle for cycle, for lines changing at any bus
//                  cycle (src/test/M6809 changes them at random cycles mid-instruction):
//                    - /IRQ /FIRQ are latched before EVERY bus cycle (intLatch, overwritten each
//                      cycle); NMI edges set nmiPending, and "pending AND armed" is OR-ed into the
//                      latch on every cycle; an edge seen while NMI is disarmed (reset until S is
//                      loaded) stays pending and fires once armed;
//                    - at the end of each instruction the latch becomes ACTIVE (intActive) - the next
//                      boundary acts on intActive: a line must be up before the instruction's LAST
//                      cycle to be taken after it (the data sheet's recognition latency);
//                    - HALT is not latched: it is read at the instruction boundary (step start) and
//                      after each SYNC/CWAI idle cycle;
//                    - sampling cost: with linesCaps = 0 the lines are sampled before every cycle;
//                      with M6809_LINECAP_NMIEDGE (the bus layer latches NMI edges in hardware) only
//                      where a latch can survive to a boundary - the LIC cycles and the SMP-flagged ones
//                      - which is bus-identical. See M6809.h.
//
//                  Descriptor status bits (MC6809E data sheet; XRoar does not model them, so they are
//                  checked by targeted tests only):
//                    LIC  - set on the LAST cycle of every instruction (and of every interrupt / SWI /
//                           trap / reset sequence, whose last cycle precedes the handler's opcode
//                           fetch), on every HALT idle cycle taken at an instruction boundary, on every
//                           SYNC idle cycle, and on the stacking writes of a hardware (NMI/FIRQ/IRQ)
//                           interrupt - "LIC will be high when the MPU is halted at the end of an
//                           instruction (not in CWAI or RESET), in SYNC state, or while stacking
//                           during interrupts". Limitation: an HD6309 native-mode instruction whose
//                           ONLY remaining cycle is its opcode fetch (NOP, NEGA, SEX, CLRD, ...) can
//                           not flag that fetch - the descriptor is issued before the opcode is known.
//                    BUSY - set on the read and the modify (dummy) cycle of a read-modify-write
//                           (NEG..CLR memory, OIM/AIM/EIM, STBT), on the first byte of every 16-bit
//                           memory operand (LDX/STD/ADDD/CMPX/LDW/LDQ/STQ/MULD/DIVQ ...), on the first
//                           byte of an indirect-address read, and on the first byte of every vector.
//                    BS   - set on every vector-fetch cycle (kind VECTOR).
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

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <M6809.h>

// Core-1 hotpath rule (carried over from the 6502): the interpreter runs from SRAM on the target -
// XIP stalls from Core 0's flash traffic throttle it and once corrupted bus envelopes. Host builds
// (sim, tests) compile it as ordinary code.
#ifndef BUILD_SIM
#include <pico.h>
#define M6809_HOT(fn) __not_in_flash_func(fn)
#else
#define M6809_HOT(fn) fn
#endif
// Force-inline HOT helpers: they inline INTO the RAM-resident executors, so no section wrapper is
// needed; always_inline defeats GCC's "called from many sites -> keep out of line" heuristic.
#define M6809_HOTI static inline __attribute__((always_inline))

#define M6809_LIKELY(x)   __builtin_expect(!!(x), 1)
#define M6809_UNLIKELY(x) __builtin_expect(!!(x), 0)

// Short names used throughout the instruction code.
#define CC_E    M6809_CC_E
#define CC_F    M6809_CC_F
#define CC_H    M6809_CC_H
#define CC_I    M6809_CC_I
#define CC_N    M6809_CC_N
#define CC_Z    M6809_CC_Z
#define CC_V    M6809_CC_V
#define CC_C    M6809_CC_C
#define LIC     M6809_DESC_LIC
#define BUSY    M6809_DESC_BUSY
#define L_IRQ   M6809_LINE_IRQ
#define L_FIRQ  M6809_LINE_FIRQ
#define L_NMI   M6809_LINE_NMI
#define L_HALT  M6809_LINE_HALT
#define L_NMIEDGE M6809_LINE_NMIEDGE

#define VEC_ILLEGAL 0xFFF0
#define VEC_SWI3    0xFFF2
#define VEC_SWI2    0xFFF4
#define VEC_FIRQ    0xFFF6
#define VEC_IRQ     0xFFF8
#define VEC_SWI     0xFFFA
#define VEC_NMI     0xFFFC
#define VEC_RESET   0xFFFE

//-------------------------------------------------------------------------------------------------------
// Bus cycles. One call per cycle; cpu->cycles counts them. The bus layer may return immediately for
// WRITE / DUMMY / DISCARD (no data needed), which is what lets it issue those ahead.
//-------------------------------------------------------------------------------------------------------
#define DESC(k, a) M6809_DESC((k), (t_Mc16)(a))

// PSHS/PSHU: LIC on the push of the lowest set post-byte bit (the last one stacked).
#define PSH_LIC(bit) ((pb & ((bit) - 1u)) ? 0 : LIC)

// Line latching (XRoar's fetch_byte/store_byte latch, before every bus cycle).
//   - linesCaps = 0 (default): the lines are sampled before EVERY cycle. m6809_run() then routes the
//     cycle call through cycleSampled(), which samples and forwards to cpu->cycle - so the per-site
//     code below is the same either way and the cost is paid only in this mode.
//   - M6809_LINECAP_NMIEDGE (the bus layer latches /NMI edges in hardware): only the cycles whose latch
//     can reach the next boundary decision are sampled - the LIC cycles (the last of each instruction /
//     interrupt entry; LIC is a compile-time constant at almost every call site, so the test folds
//     away) plus the few SMP-flagged cycles below. See M6809.h.
// (In the default mode a LIC cycle is sampled twice - harmless, the sampler is idempotent.)
//   - M6809_LINECAP_POSTLIC as well: the same cycles, sampled right AFTER their cycle call (the bus
//     layer then reports the lines as of that cycle's start - see M6809.h).
// An instruction's last cycle that cannot carry LIC is flagged SMP instead (core-internal descriptor
// bit, stripped before the cycle call): it is sampled like a LIC cycle.
static void cycleSample(t_M6809 *cpu);
M6809_HOTI bool sampleEvery(const t_M6809 *cpu) { return !(cpu->linesCaps & M6809_LINECAP_NMIEDGE); }
#define SMP     (1u << 31)

// A latch-critical (LIC / SMP) cycle: the sample before it, or - POSTLIC - after it, with the cycle
// flagged SAMPLE. Out of line: there is one call site per instruction tail, and the hot path of every
// other cycle stays a plain increment and call.
static t_Mc8 __attribute__((noinline)) M6809_HOT(busSampled)(t_M6809 *cpu, t_Mc32 desc, t_Mc8 data)
{
    if (!cpu->samplePost)
    {
        cycleSample(cpu);
        cpu->cycles++;
        return cpu->cycleRun(cpu->cycleRunCtx, desc, data);
    }
    cpu->cycles++;
    t_Mc8 v = cpu->cycleRun(cpu->cycleRunCtx, desc | M6809_DESC_SAMPLE, data);
    cycleSample(cpu);
    return v;
}

M6809_HOTI t_Mc8 busData(t_M6809 *cpu, t_Mc32 desc)
{
    if (desc & (LIC | SMP))                          // a compile-time constant at almost every site
        return busSampled(cpu, desc & ~SMP, 0);
    cpu->cycles++;
    return cpu->cycleRun(cpu->cycleRunCtx, desc, 0);
}

M6809_HOTI void busNoData(t_M6809 *cpu, t_Mc32 desc, t_Mc8 data)
{
    if (desc & (LIC | SMP))
    {
        (void) busSampled(cpu, desc & ~SMP, data);
        return;
    }
    cpu->cycles++;
    (void) cpu->cycleRun(cpu->cycleRunCtx, desc, data);
}

#define RD(a, f)      busData(cpu, DESC(M6809_CYC_READ, (a)) | (f))
#define WR(a, d, f)   busNoData(cpu, DESC(M6809_CYC_WRITE, (a)) | (f), (t_Mc8)(d))
#define NVMA(f)       busNoData(cpu, DESC(M6809_CYC_DUMMY, 0xFFFF) | (f), 0)
#define PEEK(a, f)    busNoData(cpu, DESC(M6809_CYC_DISCARD, (a)) | (f), 0)
#define VEC(a, f)     busData(cpu, DESC(M6809_CYC_VECTOR, (a)) | M6809_DESC_BS | (f))

// Opcode / prefix fetch at PC.
M6809_HOTI t_Mc8 fetchOpF(t_M6809 *cpu, t_Mc32 f)
{
    t_Mc8 v = busData(cpu, DESC(M6809_CYC_FETCH, cpu->pc) | f);
    cpu->pc++;
    return v;
}
#define fetchOp(cpu) fetchOpF((cpu), 0)

// Operand / post-byte fetch at PC.
M6809_HOTI t_Mc8 opnd(t_M6809 *cpu, t_Mc32 f)
{
    t_Mc8 v = busData(cpu, DESC(M6809_CYC_OPERAND, cpu->pc) | f);
    cpu->pc++;
    return v;
}

M6809_HOTI t_Mc16 opnd16(t_M6809 *cpu, t_Mc32 f)
{
    t_Mc16 hi = opnd(cpu, 0);
    return (t_Mc16) ((hi << 8) | opnd(cpu, f));
}

//-------------------------------------------------------------------------------------------------------
// Condition codes. These are the XRoar/MAME formulations bit for bit (the V formula in particular),
// computed on 32-bit unsigned intermediates exactly as the reference does.
//-------------------------------------------------------------------------------------------------------
#define CLR(m)          (cpu->cc &= (t_Mc8) ~(m))
#define SET_Z8(r)       (cpu->cc |= (((r) & 0xFFu) == 0) ? CC_Z : 0)
#define SET_Z16(r)      (cpu->cc |= (((r) & 0xFFFFu) == 0) ? CC_Z : 0)
#define SET_N8(r)       (cpu->cc |= (t_Mc8) (((r) >> 4) & CC_N))
#define SET_N16(r)      (cpu->cc |= (t_Mc8) (((r) >> 12) & CC_N))
#define SET_H(a,b,r)    (cpu->cc |= (t_Mc8) ((((a) ^ (b) ^ (r)) << 1) & CC_H))
#define SET_C8(r)       (cpu->cc |= (t_Mc8) (((r) >> 8) & CC_C))
#define SET_C16(r)      (cpu->cc |= (t_Mc8) (((r) >> 16) & CC_C))
#define SET_V8(a,b,r)   (cpu->cc |= (t_Mc8) ((((a) ^ (b) ^ (r) ^ ((r) >> 1)) >> 6) & CC_V))
#define SET_V16(a,b,r)  (cpu->cc |= (t_Mc8) ((((a) ^ (b) ^ (r) ^ ((r) >> 1)) >> 14) & CC_V))
#define SET_NZ8(r)      (SET_N8(r), SET_Z8(r))
#define SET_NZ16(r)     (SET_N16(r), SET_Z16(r))
#define SET_NZC8(r)     (SET_N8(r), SET_Z8(r), SET_C8(r))
#define SET_NZC16(r)    (SET_N16(r), SET_Z16(r), SET_C16(r))
#define SET_NZVC8(a,b,r)  (SET_N8(r), SET_Z8(r), SET_V8(a,b,r), SET_C8(r))
#define SET_NZVC16(a,b,r) (SET_N16(r), SET_Z16(r), SET_V16(a,b,r), SET_C16(r))

M6809_HOTI t_Mc16 sex8(t_Mc8 v)  { return (t_Mc16) (int16_t) (int8_t) v; }
M6809_HOTI t_Mc16 sex5(t_Mc8 v)  { return (t_Mc16) ((v & 0x0F) - (v & 0x10)); }

// 8-bit unary ops.
M6809_HOTI t_Mc8 aluNeg(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = ~(t_Mc32) in + 1u; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC8(0u, (t_Mc32) in, o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluNgc(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = ~(t_Mc32) in + (~(t_Mc32) cpu->cc & 1u); CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC8(0u, (t_Mc32) in, o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluCom(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = ~(t_Mc32) in; CLR(CC_N|CC_Z|CC_V); SET_NZ8(o); cpu->cc |= CC_C; return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluLsr(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = ((t_Mc32) in >> 1) | (((t_Mc32) in & 1u) << 8); CLR(CC_N|CC_Z|CC_C); SET_NZC8(o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluRor(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 x = in | ((t_Mc32) (cpu->cc & 1u) << 8); t_Mc32 o = (x >> 1) | ((x & 1u) << 8); CLR(CC_N|CC_Z|CC_C); SET_NZC8(o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluAsr(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 x = in | (((t_Mc32) in & 0x80u) << 1); t_Mc32 o = (x >> 1) | ((x & 1u) << 8); CLR(CC_N|CC_Z|CC_C); SET_NZC8(o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluLsl(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = (t_Mc32) in << 1; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC8((t_Mc32) in, (t_Mc32) in, o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluRol(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = ((t_Mc32) in << 1) | (cpu->cc & 1u); CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC8((t_Mc32) in, (t_Mc32) in, o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluDec(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = (t_Mc32) in - 1u; CLR(CC_N|CC_Z|CC_V); SET_NZ8(o); if (o == 0x7Fu) cpu->cc |= CC_V; return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluInc(t_M6809 *cpu, t_Mc8 in)  { t_Mc32 o = (t_Mc32) in + 1u; CLR(CC_N|CC_Z|CC_V); SET_NZ8(o); if (o == 0x80u) cpu->cc |= CC_V; return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluTst(t_M6809 *cpu, t_Mc8 in)  { CLR(CC_N|CC_Z|CC_V); SET_NZ8((t_Mc32) in); return in; }
M6809_HOTI t_Mc8 aluClr(t_M6809 *cpu)            { CLR(CC_N|CC_V|CC_C); cpu->cc |= CC_Z; return 0; }
// MC6809 undocumented: DEC that also sets C (in == 0) [hoglet67]; CLR that leaves C alone.
M6809_HOTI t_Mc8 aluXdec(t_M6809 *cpu, t_Mc8 in) { t_Mc32 o = (t_Mc32) in - 1u; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZ8(o); if (o == 0x7Fu) cpu->cc |= CC_V; if (in == 0) cpu->cc |= CC_C; return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluXclr(t_M6809 *cpu)           { CLR(CC_N|CC_Z|CC_V); cpu->cc |= CC_Z; return 0; }

// DAA: C is never cleared, only set; V per [hoglet67].
M6809_HOTI t_Mc8 aluDaa(t_M6809 *cpu, t_Mc8 in)
{
    t_Mc32 add = 0;
    if ((in & 0x0F) >= 0x0A || (cpu->cc & CC_H)) add |= 0x06;
    if (in >= 0x90 && (in & 0x0F) >= 0x0A)        add |= 0x60;
    if (in >= 0xA0 || (cpu->cc & CC_C))           add |= 0x60;
    t_Mc32 o = in + add;
    CLR(CC_N|CC_Z|CC_V);
    SET_NZC8(o);
    cpu->cc |= (t_Mc8) (((o >> 6) ^ ((t_Mc32) cpu->cc << 1)) & CC_V);
    return (t_Mc8) o;
}

// 8-bit binary ops.
M6809_HOTI t_Mc8 aluSub(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a - b; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC8(a, b, o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluSbc(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a - b - (cpu->cc & CC_C); CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC8(a, b, o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluAnd(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a & b; CLR(CC_N|CC_Z|CC_V); SET_NZ8(o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluEor(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a ^ b; CLR(CC_N|CC_Z|CC_V); SET_NZ8(o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluOr (t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a | b; CLR(CC_N|CC_Z|CC_V); SET_NZ8(o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluLd (t_M6809 *cpu, t_Mc32 b)           { CLR(CC_N|CC_Z|CC_V); SET_NZ8(b); return (t_Mc8) b; }
M6809_HOTI t_Mc8 aluAdc(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a + b + (cpu->cc & CC_C); CLR(CC_H|CC_N|CC_Z|CC_V|CC_C); SET_NZVC8(a, b, o); SET_H(a, b, o); return (t_Mc8) o; }
M6809_HOTI t_Mc8 aluAdd(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a + b; CLR(CC_H|CC_N|CC_Z|CC_V|CC_C); SET_NZVC8(a, b, o); SET_H(a, b, o); return (t_Mc8) o; }

// 16-bit ops (HD6309 inherent D/W and the 16-bit arithmetic).
M6809_HOTI t_Mc16 alu16Neg(t_M6809 *cpu, t_Mc16 in) { t_Mc32 o = ~(t_Mc32) in + 1u; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC16(0u, (t_Mc32) in, o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Com(t_M6809 *cpu, t_Mc16 in) { t_Mc32 o = ~(t_Mc32) in; CLR(CC_N|CC_Z|CC_V); SET_NZ16(o); cpu->cc |= CC_C; return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Lsr(t_M6809 *cpu, t_Mc16 in) { t_Mc32 o = ((t_Mc32) in >> 1) | (((t_Mc32) in & 1u) << 16); CLR(CC_N|CC_Z|CC_C); SET_NZC16(o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Ror(t_M6809 *cpu, t_Mc16 in) { t_Mc32 x = in | ((t_Mc32) (cpu->cc & 1u) << 16); t_Mc32 o = (x >> 1) | ((x & 1u) << 16); CLR(CC_N|CC_Z|CC_C); SET_NZC16(o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Asr(t_M6809 *cpu, t_Mc16 in) { t_Mc32 x = in | (((t_Mc32) in & 0x8000u) << 1); t_Mc32 o = (x >> 1) | ((x & 1u) << 16); CLR(CC_N|CC_Z|CC_C); SET_NZC16(o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Lsl(t_M6809 *cpu, t_Mc16 in) { t_Mc32 o = (t_Mc32) in << 1; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC16((t_Mc32) in, (t_Mc32) in, o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Rol(t_M6809 *cpu, t_Mc16 in) { t_Mc32 o = ((t_Mc32) in << 1) | (cpu->cc & 1u); CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC16((t_Mc32) in, (t_Mc32) in, o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Dec(t_M6809 *cpu, t_Mc16 in) { t_Mc32 o = (t_Mc32) in - 1u; CLR(CC_N|CC_Z|CC_V); SET_NZ16(o); if (o == 0x7FFFu) cpu->cc |= CC_V; return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Inc(t_M6809 *cpu, t_Mc16 in) { t_Mc32 o = (t_Mc32) in + 1u; CLR(CC_N|CC_Z|CC_V); SET_NZ16(o); if (o == 0x8000u) cpu->cc |= CC_V; return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Tst(t_M6809 *cpu, t_Mc16 in) { CLR(CC_N|CC_Z|CC_V); SET_NZ16((t_Mc32) in); return in; }
M6809_HOTI t_Mc16 alu16Clr(t_M6809 *cpu)            { CLR(CC_N|CC_V|CC_C); cpu->cc |= CC_Z; return 0; }
M6809_HOTI t_Mc16 alu16Sub(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a - b; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC16(a, b, o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Sbc(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a - b - (cpu->cc & CC_C); CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC16(a, b, o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16And(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a & b; CLR(CC_N|CC_Z|CC_V); SET_NZ16(o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Eor(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a ^ b; CLR(CC_N|CC_Z|CC_V); SET_NZ16(o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Or (t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a | b; CLR(CC_N|CC_Z|CC_V); SET_NZ16(o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Ld (t_M6809 *cpu, t_Mc32 b)           { CLR(CC_N|CC_Z|CC_V); SET_NZ16(b); return (t_Mc16) b; }
M6809_HOTI t_Mc16 alu16Adc(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a + b + (cpu->cc & CC_C); CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC16(a, b, o); return (t_Mc16) o; }
M6809_HOTI t_Mc16 alu16Add(t_M6809 *cpu, t_Mc32 a, t_Mc32 b) { t_Mc32 o = a + b; CLR(CC_N|CC_Z|CC_V|CC_C); SET_NZVC16(a, b, o); return (t_Mc16) o; }

// Branch condition from the low nibble of the opcode (odd = inverted).
M6809_HOTI bool branchCond(t_Mc8 cc, unsigned op)
{
    bool cond;
    switch ((op >> 1) & 7)
    {
        default:
        case 0: cond = true; break;                                                       // BRA / BRN
        case 1: cond = !(cc & (CC_Z | CC_C)); break;                                      // BHI / BLS
        case 2: cond = !(cc & CC_C); break;                                               // BCC / BCS
        case 3: cond = !(cc & CC_Z); break;                                               // BNE / BEQ
        case 4: cond = !(cc & CC_V); break;                                               // BVC / BVS
        case 5: cond = !(cc & CC_N); break;                                               // BPL / BMI
        case 6: cond = !((cc ^ (cc << 2)) & CC_N); break;                                 // BGE / BLT
        case 7: cond = !(((cc & (CC_N | CC_Z)) ^ ((cc & CC_V) << 2))); break;             // BGT / BLE
    }
    return cond != (bool) (op & 1);
}

//-------------------------------------------------------------------------------------------------------
// NMI arming. XRoar latches "NMI armed AND NMI pending" on EVERY bus cycle, so arming counts for the
// current instruction only if at least one cycle follows it. Sites where cycles follow call the
// "early" form (latch now); sites at the very end of an instruction just set the flag (it takes
// effect from the next instruction's first cycle, which is identical).
//-------------------------------------------------------------------------------------------------------
M6809_HOTI void armNmi(t_M6809 *cpu)
{
    cpu->nmiArmed = 1;
}

M6809_HOTI void armNmiEarly(t_M6809 *cpu)
{
    cpu->nmiArmed = 1;
    if (cpu->nmiPending) cpu->intLatch |= L_NMI;
}

// Latch the sampled lines for the cycles of this step (XRoar's per-cycle fetch/store latch).
M6809_HOTI void latchLines(t_M6809 *cpu, t_Mc8 ln)
{
    cpu->intLatch = (t_Mc8) ((cpu->intLatch & L_NMI) | (ln & (L_IRQ | L_FIRQ)) |
                             ((cpu->nmiPending && cpu->nmiArmed) ? L_NMI : 0));
}

// NMI falling-edge detection. Without M6809_LINECAP_NMIEDGE the edge is found on the sampled level
// (and an M6809_LINE_NMIEDGE posted through cpu->lines / the sampler counts too); with it the bus
// layer's hardware edge latch is the ONLY source - the level is not looked at, so a level read a
// moment before or after the latch can never make one edge count twice.
M6809_HOTI void sampleNmi(t_M6809 *cpu, t_Mc8 ln)
{
    t_Mc8 n = (ln & L_NMI) ? 1 : 0;
    if (M6809_UNLIKELY(ln & L_NMIEDGE))
    {
        cpu->nmiPending = 1;
        if (!cpu->linesFn) cpu->lines &= (t_Mc8) ~L_NMIEDGE;   // consumed (posted via cpu->lines)
    }
    else if (n && !cpu->nmiPrev && sampleEvery(cpu)) cpu->nmiPending = 1;
    cpu->nmiPrev = n;
}

// The lines now: the live sampler if installed, else cpu->lines.
M6809_HOTI t_Mc8 linesNow(t_M6809 *cpu)
{
    return cpu->linesFn ? cpu->linesFn(cpu->context) : cpu->lines;
}

// A mid-step sample: edge detection plus the per-cycle latch.
static void __attribute__((noinline)) M6809_HOT(cycleSample)(t_M6809 *cpu)
{
    t_Mc8 ln = linesNow(cpu);
    sampleNmi(cpu, ln);
    latchLines(cpu, ln);
}

// The default (sample-every-cycle) route of every bus cycle: context is the core itself.
static t_Mc8 M6809_HOT(cycleSampled)(void *context, t_Mc32 desc, t_Mc8 data)
{
    t_M6809 *cpu = (t_M6809 *) context;
    cycleSample(cpu);
    return cpu->cycle(cpu->context, desc, data);
}

// The lines as XRoar reads HALT after a SYNC / CWAI idle cycle, and edge detection up to a point where
// XRoar clears its NMI flag (no latch: the next cycle latches).
M6809_HOTI t_Mc8 sampleAfterIdle(t_M6809 *cpu)
{
    t_Mc8 ln = linesNow(cpu);
    sampleNmi(cpu, ln);
    return ln;
}

// Would the next boundary take an interrupt (data sheet priority NMI > FIRQ > IRQ)?
M6809_HOTI bool intWanted(const t_M6809 *cpu)
{
    t_Mc8 a = cpu->intActive;
    return (a & L_NMI) || ((a & L_FIRQ) && !(cpu->cc & CC_F)) || ((a & L_IRQ) && !(cpu->cc & CC_I));
}

//-------------------------------------------------------------------------------------------------------
// Stack.
//-------------------------------------------------------------------------------------------------------
M6809_HOTI void pushS8(t_M6809 *cpu, t_Mc8 v, t_Mc32 f)    { cpu->s--; WR(cpu->s, v, f); }
M6809_HOTI void pushU8(t_M6809 *cpu, t_Mc8 v, t_Mc32 f)    { cpu->u--; WR(cpu->u, v, f); }
// Word push: low byte first (higher address), then high byte. fa applies to both bytes, fl to the
// last (high) byte only.
M6809_HOTI void pushS16(t_M6809 *cpu, t_Mc16 v, t_Mc32 fa, t_Mc32 fl) { pushS8(cpu, (t_Mc8) v, fa); pushS8(cpu, (t_Mc8) (v >> 8), fa | fl); }
M6809_HOTI void pushU16(t_M6809 *cpu, t_Mc16 v, t_Mc32 fl)            { pushU8(cpu, (t_Mc8) v, 0);  pushU8(cpu, (t_Mc8) (v >> 8), fl); }
M6809_HOTI t_Mc8  pullS8(t_M6809 *cpu)  { t_Mc8 v = RD(cpu->s, 0); cpu->s++; return v; }
M6809_HOTI t_Mc8  pullU8(t_M6809 *cpu)  { t_Mc8 v = RD(cpu->u, 0); cpu->u++; return v; }
M6809_HOTI t_Mc16 pullS16(t_M6809 *cpu) { t_Mc16 h = pullS8(cpu); return (t_Mc16) ((h << 8) | pullS8(cpu)); }
M6809_HOTI t_Mc16 pullU16(t_M6809 *cpu) { t_Mc16 h = pullU8(cpu); return (t_Mc16) ((h << 8) | pullU8(cpu)); }

// Push the entire state (IRQ/NMI/SWI frame). E/F are stacked in HD6309 native mode. hw = LIC on the
// writes (hardware interrupt stacking). Does NOT set CC.E - see stackEntire().
M6809_HOTI void pushEntire(t_M6809 *cpu, bool nat, t_Mc32 hw)
{
    NVMA(0);
    pushS16(cpu, cpu->pc, hw, 0);
    pushS16(cpu, cpu->u,  hw, 0);
    pushS16(cpu, cpu->y,  hw, 0);
    pushS16(cpu, cpu->x,  hw, 0);
    pushS8(cpu, cpu->dp, hw);
    if (nat)
    {
        pushS8(cpu, cpu->f, hw);
        pushS8(cpu, cpu->e, hw);
    }
    pushS8(cpu, cpu->b, hw);
    pushS8(cpu, cpu->a, hw);
    pushS8(cpu, cpu->cc, hw);
}

M6809_HOTI void stackEntire(t_M6809 *cpu, bool nat, t_Mc32 hw)
{
    cpu->cc |= CC_E;
    pushEntire(cpu, nat, hw);
}

M6809_HOTI void stackFirq(t_M6809 *cpu, t_Mc32 hw)
{
    cpu->cc &= (t_Mc8) ~CC_E;
    NVMA(0);
    pushS16(cpu, cpu->pc, hw, 0);
    pushS8(cpu, cpu->cc, hw);
}

// Mask, dummy, vector (BS, BUSY on the first byte), dummy. The last cycle precedes the handler's
// first opcode fetch, so it carries LIC.
static void M6809_HOT(takeInt)(t_M6809 *cpu, t_Mc8 mask, t_Mc16 vec)
{
    cpu->cc |= mask;
    NVMA(0);
    t_Mc16 hi = VEC(vec, BUSY);
    cpu->pc = (t_Mc16) ((hi << 8) | VEC((t_Mc16) (vec + 1), 0));
    NVMA(LIC);
    cpu->state = M6809_STATE_RUN;
}

//-------------------------------------------------------------------------------------------------------
// Register file helpers for EXG/TFR/TFM/inter-register ops.
//-------------------------------------------------------------------------------------------------------
M6809_HOTI t_Mc16 tfmReg(const t_M6809 *cpu, unsigned r)
{
    switch (r)
    {
        case 0:  return cpu->d;
        case 1:  return cpu->x;
        case 2:  return cpu->y;
        case 3:  return cpu->u;
        default: return cpu->s;
    }
}

M6809_HOTI void tfmSet(t_M6809 *cpu, unsigned r, t_Mc16 v)
{
    switch (r)
    {
        case 0:  cpu->d = v; break;
        case 1:  cpu->x = v; break;
        case 2:  cpu->y = v; break;
        case 3:  cpu->u = v; break;
        default: cpu->s = v; break;
    }
}

//-------------------------------------------------------------------------------------------------------
// Effective addresses. 'lic' is applied to the routine's LAST cycle (only JMP uses it: for every
// other caller more cycles follow). 'nat' = HD6309 native mode (constant 0 for the MC6809).
//-------------------------------------------------------------------------------------------------------
M6809_HOTI t_Mc16 eaDirect(t_M6809 *cpu, bool nat, t_Mc32 lic)
{
    t_Mc16 ea = (t_Mc16) ((cpu->dp << 8) | opnd(cpu, nat ? lic : 0));
    if (!nat) NVMA(lic);
    return ea;
}

M6809_HOTI t_Mc16 eaExtended(t_M6809 *cpu, bool nat, t_Mc32 lic)
{
    t_Mc16 ea = opnd16(cpu, nat ? lic : 0);
    if (!nat) NVMA(lic);
    return ea;
}

// Indexed writeback of the base register; a changed S arms NMI (cycles always follow - JMP undoes
// the early latch itself).
M6809_HOTI void idxWriteback(t_M6809 *cpu, unsigned pb, t_Mc16 reg)
{
    switch ((pb >> 5) & 3)
    {
        case 0: cpu->x = reg; break;
        case 1: cpu->y = reg; break;
        case 2: cpu->u = reg; break;
        default:
            if (cpu->s != reg) armNmiEarly(cpu);
            cpu->s = reg;
            break;
    }
}

M6809_HOTI t_Mc16 idxBase(const t_M6809 *cpu, unsigned pb)
{
    switch ((pb >> 5) & 3)
    {
        case 0:  return cpu->x;
        case 1:  return cpu->y;
        case 2:  return cpu->u;
        default: return cpu->s;
    }
}

// MC6809 indexed. Undocumented post-bytes per XRoar/[dfffffff]: xxxx0111 = ,A ; 1RRx1010 = PC|$FF
// (timing only); 1RRx1110 = $FFFF.
static t_Mc16 M6809_HOT(eaIndexed6809)(t_M6809 *cpu, t_Mc32 lic)
{
    unsigned pb  = opnd(cpu, 0);
    t_Mc16   reg = idxBase(cpu, pb);
    t_Mc16   ea;

    if (!(pb & 0x80))
    {
        PEEK(cpu->pc, 0);
        NVMA(lic);
        return (t_Mc16) (reg + sex5((t_Mc8) (pb & 0x1F)));
    }
    t_Mc32 lc = (pb & 0x10) ? 0 : lic;                 // last cycle of the mode itself
    switch (pb & 0x0F)
    {
        default:
        case 0x00: ea = reg; reg += 1; PEEK(cpu->pc, 0); NVMA(0); NVMA(lc); break;
        case 0x01: ea = reg; reg += 2; PEEK(cpu->pc, 0); NVMA(0); NVMA(0); NVMA(lc); break;
        case 0x02: reg -= 1; ea = reg; PEEK(cpu->pc, 0); NVMA(0); NVMA(lc); break;
        case 0x03: reg -= 2; ea = reg; PEEK(cpu->pc, 0); NVMA(0); NVMA(0); NVMA(lc); break;
        case 0x04: ea = reg; PEEK(cpu->pc, lc); break;
        case 0x05: ea = (t_Mc16) (reg + sex8(cpu->b)); PEEK(cpu->pc, 0); NVMA(lc); break;
        case 0x07:                                                                        // undocumented
        case 0x06: ea = (t_Mc16) (reg + sex8(cpu->a)); PEEK(cpu->pc, 0); NVMA(lc); break;
        case 0x08: ea = sex8(opnd(cpu, 0)); ea = (t_Mc16) (ea + reg); NVMA(lc); break;
        case 0x09: ea = opnd16(cpu, 0); ea = (t_Mc16) (ea + reg); NVMA(0); NVMA(0); NVMA(lc); break;
        case 0x0A: ea = (t_Mc16) (cpu->pc | 0xFF); PEEK(cpu->pc, 0); NVMA(0); NVMA(0); NVMA(lc); break;  // XRoar: timing only
        case 0x0B: ea = (t_Mc16) (reg + cpu->d); PEEK(cpu->pc, 0); PEEK((t_Mc16) (cpu->pc + 1), 0); NVMA(0); NVMA(0); NVMA(lc); break;
        case 0x0C: ea = sex8(opnd(cpu, 0)); ea = (t_Mc16) (ea + cpu->pc); NVMA(lc); break;
        case 0x0D: ea = opnd16(cpu, 0); ea = (t_Mc16) (ea + cpu->pc); PEEK(cpu->pc, 0); NVMA(0); NVMA(0); NVMA(lc); break;
        case 0x0E: PEEK(cpu->pc, 0); ea = 0xFFFF; NVMA(0); NVMA(0); NVMA(0); NVMA(lc); break;          // undocumented
        case 0x0F: ea = opnd16(cpu, 0); NVMA(lc); break;
    }
    if (pb & 0x10)
    {
        t_Mc16 hi = RD(ea, BUSY);
        ea = (t_Mc16) ((hi << 8) | RD((t_Mc16) (ea + 1), 0));
        NVMA(lic);
    }
    idxWriteback(cpu, pb, reg);
    return ea;
}

// HD6309 indexed: adds the W-relative modes and ,E / ,F / ,W offsets; native mode drops dummies.
static t_Mc16 M6809_HOT(eaIndexed6309)(t_M6809 *cpu, t_Mc32 lic)
{
    const bool nat = (cpu->md & M6309_MD_NATIVE) != 0;
    unsigned pb  = opnd(cpu, 0);
    t_Mc16   reg = idxBase(cpu, pb);
    t_Mc16   ea;

    if (!(pb & 0x80))
    {
        PEEK(cpu->pc, 0);
        NVMA(lic);
        return (t_Mc16) (reg + sex5((t_Mc8) pb));
    }
    t_Mc32 lc = (pb & 0x10) ? 0 : lic;
    t_Mc32 ln = nat ? lc : 0;                          // last cycle when the emulation dummy is dropped
    if (pb == 0x8F || pb == 0x90)                      // ,W / [,W]
    {
        ea = cpu->w;
        NVMA(lc);
    }
    else if (pb == 0xAF || pb == 0xB0)                 // n16,W / [n16,W]
    {
        ea = opnd16(cpu, 0);
        ea = (t_Mc16) (ea + cpu->w);
        NVMA(lc);
    }
    else if (pb == 0xCF || pb == 0xD0)                 // ,W++ / [,W++]
    {
        ea = cpu->w;
        cpu->w += 2;
        NVMA(0); NVMA(lc);
    }
    else if (pb == 0xEF || pb == 0xF0)                 // ,--W / [,--W]
    {
        cpu->w -= 2;
        ea = cpu->w;
        NVMA(0); NVMA(lc);
    }
    else switch (pb & 0x0F)
    {
        default:
        case 0x00: ea = reg; reg += 1; PEEK(cpu->pc, 0); NVMA(ln); if (!nat) NVMA(lc); break;
        case 0x01: ea = reg; reg += 2; PEEK(cpu->pc, 0); NVMA(0); NVMA(ln); if (!nat) NVMA(lc); break;
        case 0x02: reg -= 1; ea = reg; PEEK(cpu->pc, 0); NVMA(ln); if (!nat) NVMA(lc); break;
        case 0x03: reg -= 2; ea = reg; PEEK(cpu->pc, 0); NVMA(0); NVMA(ln); if (!nat) NVMA(lc); break;
        case 0x04: ea = reg; PEEK(cpu->pc, lc); break;
        case 0x05: ea = (t_Mc16) (reg + sex8(cpu->b)); PEEK(cpu->pc, 0); NVMA(lc); break;
        case 0x06: ea = (t_Mc16) (reg + sex8(cpu->a)); PEEK(cpu->pc, 0); NVMA(lc); break;
        case 0x07: ea = (t_Mc16) (reg + sex8(cpu->e)); PEEK(cpu->pc, 0); NVMA(lc); break;
        case 0x08: ea = sex8(opnd(cpu, 0)); ea = (t_Mc16) (ea + reg); NVMA(lc); break;
        case 0x09: ea = opnd16(cpu, 0); ea = (t_Mc16) (ea + reg); NVMA(0); NVMA(ln); if (!nat) NVMA(lc); break;
        case 0x0A: ea = (t_Mc16) (reg + sex8(cpu->f)); PEEK(cpu->pc, 0); NVMA(lc); break;
        case 0x0B: ea = (t_Mc16) (reg + cpu->d); PEEK(cpu->pc, 0); PEEK((t_Mc16) (cpu->pc + 1), 0); NVMA(ln);
                   if (!nat) { NVMA(0); NVMA(lc); } break;
        case 0x0C: ea = sex8(opnd(cpu, 0)); ea = (t_Mc16) (ea + cpu->pc); NVMA(lc); break;
        case 0x0D: ea = opnd16(cpu, 0); ea = (t_Mc16) (ea + cpu->pc); PEEK(cpu->pc, 0); NVMA(ln);
                   if (!nat) { NVMA(0); NVMA(lc); } break;
        case 0x0E: ea = (t_Mc16) (reg + cpu->w); NVMA(0); NVMA(lc); break;
        case 0x0F: ea = opnd16(cpu, ln); if (!nat) NVMA(lc); break;
    }
    if (pb & 0x10)
    {
        t_Mc16 hi = RD(ea, BUSY);
        ea = (t_Mc16) ((hi << 8) | RD((t_Mc16) (ea + 1), 0));
        NVMA(lic);
    }
    idxWriteback(cpu, pb, reg);
    return ea;
}

// Effective address for addressing-mode bits 4-5 of the opcode (1 direct, 2 indexed, 3 extended).
M6809_HOTI t_Mc16 eaMode(t_M6809 *cpu, unsigned mode, bool h6309, bool nat)
{
    switch (mode)
    {
        case 1:  return eaDirect(cpu, nat, 0);
        case 2:  return h6309 ? eaIndexed6309(cpu, 0) : eaIndexed6809(cpu, 0);
        default: return eaExtended(cpu, nat, 0);
    }
}

// 8-bit operand for mode bits 4-5 (0 immediate). 'lic' on the operand's (final) cycle.
M6809_HOTI t_Mc8 ld8(t_M6809 *cpu, unsigned mode, bool h6309, bool nat, t_Mc32 lic)
{
    if (mode == 0) return opnd(cpu, lic);
    t_Mc16 ea = eaMode(cpu, mode, h6309, nat);
    return RD(ea, lic);
}

// 16-bit operand: BUSY on the first byte of a memory operand.
M6809_HOTI t_Mc16 ld16(t_M6809 *cpu, unsigned mode, bool h6309, bool nat, t_Mc32 lic)
{
    if (mode == 0) return opnd16(cpu, lic);
    t_Mc16 ea = eaMode(cpu, mode, h6309, nat);
    t_Mc16 hi = RD(ea, BUSY);
    return (t_Mc16) ((hi << 8) | RD((t_Mc16) (ea + 1), lic));
}

//-------------------------------------------------------------------------------------------------------
// Undefined-opcode notification (cold). The MC6809 executes its undocumented behaviour regardless;
// on the HD6309 the trap is taken as well.
//-------------------------------------------------------------------------------------------------------
// Documented MC6809 opcodes, one bit per opcode, for pages 0, $10 and $11 (flash-resident; only
// consulted when cpu->illegal is installed).
static const uint32_t s_m6809Doc[3][8] = {
    { 0xF6CCF7D9u, 0xBEFFFFFFu, 0xB7D9B7D9u, 0xF7D9F7D9u, 0xFFFF7F7Fu, 0xFFFFFFFFu, 0xFFFF5F7Fu, 0xFFFFFFFFu },
    { 0x00000000u, 0x8000FFFEu, 0x00000000u, 0x00000000u, 0xD0085008u, 0xD008D008u, 0xC0004000u, 0xC000C000u },
    { 0x00000000u, 0x80000000u, 0x00000000u, 0x00000000u, 0x10081008u, 0x10081008u, 0x00000000u, 0x00000000u },
};

static void m6809Illegal6809(t_M6809 *cpu, t_Mc16 opPC, unsigned op, bool chained)
{
    unsigned page = op >> 8;              // 0, 2 or 3
    unsigned idx  = page ? page - 1 : 0;
    unsigned lo   = op & 0xFF;
    if (chained || !(s_m6809Doc[idx][lo >> 5] & (1u << (lo & 31))))
        cpu->illegal(cpu->context, opPC, (t_Mc8) lo);
}

//-------------------------------------------------------------------------------------------------------
// MC6809 instruction executor: fetch (with page prefixes) and execute one instruction. Case sets are
// XRoar's, including the page 2/3 fall-through of unprefixed opcodes.
//-------------------------------------------------------------------------------------------------------
static void M6809_HOT(exec6809)(t_M6809 *cpu)
{
    const t_Mc16 opPC = cpu->pc;
    unsigned op = fetchOp(cpu);
    bool chained = false;
    if (M6809_UNLIKELY((op & 0xFE) == 0x10))
    {
        unsigned page = (op == 0x10) ? 0x200 : 0x300;   // the first prefix selects the page
        op = fetchOp(cpu);
        while ((op & 0xFE) == 0x10) { chained = true; op = fetchOp(cpu); }
        op |= page;
    }
    if (M6809_UNLIKELY(cpu->illegal != NULL)) m6809Illegal6809(cpu, opPC, op, chained);

    switch (op)
    {
        // NEG..CLR: direct / A / B / indexed / extended (+ undocumented aliases).
        case 0x000 ... 0x00D: case 0x00F: case 0x040 ... 0x06D: case 0x06F: case 0x070 ... 0x07D: case 0x07F:
        case 0x200 ... 0x20D: case 0x20F: case 0x240 ... 0x26D: case 0x26F: case 0x270 ... 0x27D: case 0x27F:
        case 0x300 ... 0x30D: case 0x30F: case 0x340 ... 0x36D: case 0x36F: case 0x370 ... 0x37D: case 0x37F:
        {
            unsigned mode = (op >> 4) & 0xF;
            unsigned sub  = op & 0xF;
            t_Mc32   bz   = (sub == 0xD) ? 0 : BUSY;      // TST is not read-modify-write
            t_Mc16   ea   = 0;
            t_Mc8    t;
            switch (mode)
            {
                case 0x0: ea = eaDirect(cpu, 0, 0);    t = RD(ea, bz); break;
                case 0x4: t = cpu->a; break;
                case 0x5: t = cpu->b; break;
                case 0x6: ea = eaIndexed6809(cpu, 0);  t = RD(ea, bz); break;
                default:  ea = eaExtended(cpu, 0, 0);  t = RD(ea, bz); break;
            }
            switch (sub)
            {
                case 0x0: case 0x1: t = aluNeg(cpu, t); break;
                case 0x2: t = aluNgc(cpu, t); break;                                      // undocumented
                case 0x3: t = aluCom(cpu, t); break;
                case 0x4: case 0x5: t = aluLsr(cpu, t); break;
                case 0x6: t = aluRor(cpu, t); break;
                case 0x7: t = aluAsr(cpu, t); break;
                case 0x8: t = aluLsl(cpu, t); break;
                case 0x9: t = aluRol(cpu, t); break;
                case 0xA: t = aluDec(cpu, t); break;
                case 0xB: t = aluXdec(cpu, t); break;                                     // undocumented
                case 0xC: t = aluInc(cpu, t); break;
                case 0xD: t = aluTst(cpu, t); break;
                case 0xE: t = aluXclr(cpu); break;                                        // undocumented
                default:  t = aluClr(cpu); break;
            }
            if (sub == 0xD)
            {
                // XRoar: TST spends two dummy cycles in EVERY mode, so TSTA/TSTB take 3 cycles
                // (the data sheet says 2).
                NVMA(0);
                NVMA(LIC);
            }
            else if (mode == 0x4) { cpu->a = t; PEEK(cpu->pc, LIC); }
            else if (mode == 0x5) { cpu->b = t; PEEK(cpu->pc, LIC); }
            else                  { NVMA(BUSY); WR(ea, t, LIC); }
            break;
        }

        // JMP direct / indexed / extended.
        case 0x00E: case 0x06E: case 0x07E: case 0x20E: case 0x26E: case 0x27E: case 0x30E: case 0x36E: case 0x37E:
        {
            unsigned mode = (op >> 4) & 0xF;
            if (mode == 0x0)      cpu->pc = eaDirect(cpu, 0, LIC);
            else if (mode == 0x7) cpu->pc = eaExtended(cpu, 0, LIC);
            else
            {
                // No cycle follows a JMP's S writeback, so an arming there must not latch NMI for
                // this instruction (the LIC cycle's own latch, taken before it, stands).
                const t_Mc8 armed = cpu->nmiArmed;
                cpu->pc = eaIndexed6809(cpu, LIC);
                if (!armed) cpu->intLatch &= (t_Mc8) ~L_NMI;
            }
            break;
        }

        // NOP (and undocumented $1B).
        case 0x012: case 0x01B: case 0x212: case 0x21B: case 0x312: case 0x31B:
            PEEK(cpu->pc, LIC);
            break;

        // SYNC.
        case 0x013: case 0x213: case 0x313:
            PEEK(cpu->pc, LIC);
            cpu->state = M6809_STATE_SYNC;
            return;                                     // XRoar: no end-of-instruction latch

        // HCF (undocumented $14 $15 $CD): the CPU locks up until reset.
        case 0x014: case 0x015: case 0x0CD: case 0x214: case 0x215: case 0x2CD: case 0x314: case 0x315: case 0x3CD:
            cpu->state = M6809_STATE_HCF;
            break;

        // LBRA (also $108D/$118D).
        case 0x016: case 0x216: case 0x28D: case 0x316: case 0x38D:
        {
            t_Mc16 rel = opnd16(cpu, 0);
            cpu->pc = (t_Mc16) (cpu->pc + rel);
            NVMA(0);
            NVMA(LIC);
            break;
        }

        // LBSR.
        case 0x017: case 0x217: case 0x317:
        {
            t_Mc16 ea = opnd16(cpu, 0);
            ea = (t_Mc16) (ea + cpu->pc);
            NVMA(0); NVMA(0); NVMA(0); NVMA(0);
            pushS16(cpu, cpu->pc, 0, LIC);
            cpu->pc = ea;
            break;
        }

        // Undocumented $18: CC shift with mask [hoglet67] - reads the operand without advancing PC.
        case 0x018: case 0x218: case 0x318:
        {
            t_Mc8 data = RD(cpu->pc, 0);
            cpu->cc = (t_Mc8) ((cpu->cc & data) << 1);
            cpu->cc |= (cpu->cc >> 2) & CC_V;
            NVMA(LIC);
            break;
        }

        // DAA.
        case 0x019: case 0x219: case 0x319:
            cpu->a = aluDaa(cpu, cpu->a);
            PEEK(cpu->pc, LIC);
            break;

        // ORCC.
        case 0x01A: case 0x21A: case 0x31A:
            cpu->cc |= opnd(cpu, 0);
            PEEK(cpu->pc, LIC);
            break;

        // ANDCC.
        case 0x01C: case 0x21C: case 0x31C:
            cpu->cc &= opnd(cpu, 0);
            PEEK(cpu->pc, LIC);
            break;

        // SEX.
        case 0x01D: case 0x21D: case 0x31D:
            cpu->d = sex8(cpu->b);
            CLR(CC_N | CC_Z);
            SET_NZ16((t_Mc32) cpu->d);
            PEEK(cpu->pc, LIC);
            break;

        // EXG (MC6809 register semantics, incl. the undefined-register $FFFF / $FFxx behaviour).
        case 0x01E: case 0x21E: case 0x31E:
        {
            unsigned pb = opnd(cpu, 0);
            t_Mc16 t1, t2;
            switch (pb >> 4)
            {
                case 0x0: t1 = cpu->d; break;
                case 0x1: t1 = cpu->x; break;
                case 0x2: t1 = cpu->y; break;
                case 0x3: t1 = cpu->u; break;
                case 0x4: t1 = cpu->s; break;
                case 0x5: t1 = cpu->pc; break;
                case 0x8: t1 = (t_Mc16) (cpu->a | 0xFF00); break;
                case 0x9: t1 = (t_Mc16) (cpu->b | 0xFF00); break;
                case 0xA: t1 = (t_Mc16) ((cpu->cc << 8) | cpu->cc); break;
                case 0xB: t1 = (t_Mc16) ((cpu->dp << 8) | cpu->dp); break;
                default:  t1 = 0xFFFF; break;
            }
            switch (pb & 0xF)
            {
                case 0x0: t2 = cpu->d;  cpu->d = t1; break;
                case 0x1: t2 = cpu->x;  cpu->x = t1; break;
                case 0x2: t2 = cpu->y;  cpu->y = t1; break;
                case 0x3: t2 = cpu->u;  cpu->u = t1; break;
                case 0x4: t2 = cpu->s;  cpu->s = t1; armNmiEarly(cpu); break;
                case 0x5: t2 = cpu->pc; cpu->pc = t1; break;
                case 0x8: t2 = (t_Mc16) (cpu->a | 0xFF00);  cpu->a  = (t_Mc8) t1; break;
                case 0x9: t2 = (t_Mc16) (cpu->b | 0xFF00);  cpu->b  = (t_Mc8) t1; break;
                case 0xA: t2 = (t_Mc16) (cpu->cc | 0xFF00); cpu->cc = (t_Mc8) t1; break;
                case 0xB: t2 = (t_Mc16) (cpu->dp | 0xFF00); cpu->dp = (t_Mc8) t1; break;
                default:  t2 = 0xFFFF; break;
            }
            switch (pb >> 4)
            {
                case 0x0: cpu->d = t2; break;
                case 0x1: cpu->x = t2; break;
                case 0x2: cpu->y = t2; break;
                case 0x3: cpu->u = t2; break;
                case 0x4: cpu->s = t2; armNmiEarly(cpu); break;
                case 0x5: cpu->pc = t2; break;
                case 0x8: cpu->a = (t_Mc8) t2; break;
                case 0x9: cpu->b = (t_Mc8) t2; break;
                case 0xA: cpu->cc = (t_Mc8) t2; break;
                case 0xB: cpu->dp = (t_Mc8) t2; break;
                default: break;
            }
            NVMA(0); NVMA(0); NVMA(0); NVMA(0); NVMA(0); NVMA(LIC);
            break;
        }

        // TFR.
        case 0x01F: case 0x21F: case 0x31F:
        {
            unsigned pb = opnd(cpu, 0);
            t_Mc16 t1;
            switch (pb >> 4)
            {
                case 0x0: t1 = cpu->d; break;
                case 0x1: t1 = cpu->x; break;
                case 0x2: t1 = cpu->y; break;
                case 0x3: t1 = cpu->u; break;
                case 0x4: t1 = cpu->s; break;
                case 0x5: t1 = cpu->pc; break;
                case 0x8: t1 = (t_Mc16) (cpu->a | 0xFF00); break;
                case 0x9: t1 = (t_Mc16) (cpu->b | 0xFF00); break;
                case 0xA: t1 = (t_Mc16) ((cpu->cc << 8) | cpu->cc); break;
                case 0xB: t1 = (t_Mc16) ((cpu->dp << 8) | cpu->dp); break;
                default:  t1 = 0xFFFF; break;
            }
            switch (pb & 0xF)
            {
                case 0x0: cpu->d = t1; break;
                case 0x1: cpu->x = t1; break;
                case 0x2: cpu->y = t1; break;
                case 0x3: cpu->u = t1; break;
                case 0x4: cpu->s = t1; armNmiEarly(cpu); break;
                case 0x5: cpu->pc = t1; break;
                case 0x8: cpu->a = (t_Mc8) t1; break;
                case 0x9: cpu->b = (t_Mc8) t1; break;
                case 0xA: cpu->cc = (t_Mc8) t1; break;
                case 0xB: cpu->dp = (t_Mc8) t1; break;
                default: break;
            }
            NVMA(0); NVMA(0); NVMA(0); NVMA(LIC);
            break;
        }

        // Short branches.
        case 0x020 ... 0x02F:
        {
            t_Mc16 rel = sex8(opnd(cpu, 0));
            NVMA(LIC);
            if (branchCond(cpu->cc, op)) cpu->pc = (t_Mc16) (cpu->pc + rel);
            break;
        }

        // LEAX / LEAY / LEAS / LEAU.
        case 0x030: case 0x230:
            cpu->x = eaIndexed6809(cpu, 0);
            CLR(CC_Z); SET_Z16((t_Mc32) cpu->x);
            NVMA(LIC);
            break;
        case 0x031: case 0x231:
            cpu->y = eaIndexed6809(cpu, 0);
            CLR(CC_Z); SET_Z16((t_Mc32) cpu->y);
            NVMA(LIC);
            break;
        case 0x032: case 0x232:
            cpu->s = eaIndexed6809(cpu, 0);
            NVMA(LIC);
            armNmi(cpu);
            break;
        case 0x033: case 0x233:
            cpu->u = eaIndexed6809(cpu, 0);
            NVMA(LIC);
            break;

        // PSHS / PULS / PSHU / PULU.
        case 0x034: case 0x234: case 0x334:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0); NVMA(0);
            PEEK(cpu->s, pb ? 0 : LIC);
            if (pb & 0x80) pushS16(cpu, cpu->pc, 0, PSH_LIC(0x80));
            if (pb & 0x40) pushS16(cpu, cpu->u,  0, PSH_LIC(0x40));
            if (pb & 0x20) pushS16(cpu, cpu->y,  0, PSH_LIC(0x20));
            if (pb & 0x10) pushS16(cpu, cpu->x,  0, PSH_LIC(0x10));
            if (pb & 0x08) pushS8(cpu, cpu->dp, PSH_LIC(0x08));
            if (pb & 0x04) pushS8(cpu, cpu->b,  PSH_LIC(0x04));
            if (pb & 0x02) pushS8(cpu, cpu->a,  PSH_LIC(0x02));
            if (pb & 0x01) pushS8(cpu, cpu->cc, LIC);
            armNmi(cpu);
            break;
        }
        case 0x035: case 0x235: case 0x335:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0); NVMA(0);
            if (pb & 0x01) cpu->cc = pullS8(cpu);
            if (pb & 0x02) cpu->a  = pullS8(cpu);
            if (pb & 0x04) cpu->b  = pullS8(cpu);
            if (pb & 0x08) cpu->dp = pullS8(cpu);
            if (pb & 0x10) cpu->x  = pullS16(cpu);
            if (pb & 0x20) cpu->y  = pullS16(cpu);
            if (pb & 0x40) cpu->u  = pullS16(cpu);
            if (pb & 0x80) cpu->pc = pullS16(cpu);
            PEEK(cpu->s, LIC);
            armNmi(cpu);
            break;
        }
        case 0x036: case 0x236: case 0x336:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0); NVMA(0);
            PEEK(cpu->u, pb ? 0 : LIC);
            if (pb & 0x80) pushU16(cpu, cpu->pc, PSH_LIC(0x80));
            if (pb & 0x40) pushU16(cpu, cpu->s,  PSH_LIC(0x40));
            if (pb & 0x20) pushU16(cpu, cpu->y,  PSH_LIC(0x20));
            if (pb & 0x10) pushU16(cpu, cpu->x,  PSH_LIC(0x10));
            if (pb & 0x08) pushU8(cpu, cpu->dp, PSH_LIC(0x08));
            if (pb & 0x04) pushU8(cpu, cpu->b,  PSH_LIC(0x04));
            if (pb & 0x02) pushU8(cpu, cpu->a,  PSH_LIC(0x02));
            if (pb & 0x01) pushU8(cpu, cpu->cc, LIC);
            break;
        }
        case 0x037: case 0x237: case 0x337:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0); NVMA(0);
            if (pb & 0x01) cpu->cc = pullU8(cpu);
            if (pb & 0x02) cpu->a  = pullU8(cpu);
            if (pb & 0x04) cpu->b  = pullU8(cpu);
            if (pb & 0x08) cpu->dp = pullU8(cpu);
            if (pb & 0x10) cpu->x  = pullU16(cpu);
            if (pb & 0x20) cpu->y  = pullU16(cpu);
            if (pb & 0x40) { cpu->s = pullU16(cpu); armNmiEarly(cpu); }
            if (pb & 0x80) cpu->pc = pullU16(cpu);
            PEEK(cpu->u, LIC);
            break;
        }

        // Undocumented $38: ANDCC with one extra cycle.
        case 0x038: case 0x238: case 0x338:
            cpu->cc &= opnd(cpu, 0);
            PEEK(cpu->pc, 0);
            NVMA(LIC);
            break;

        // RTS.
        case 0x039: case 0x239: case 0x339:
            PEEK(cpu->pc, 0);
            cpu->pc = pullS16(cpu);
            NVMA(LIC);
            break;

        // ABX.
        case 0x03A: case 0x23A: case 0x33A:
            cpu->x = (t_Mc16) (cpu->x + cpu->b);
            PEEK(cpu->pc, 0);
            NVMA(LIC);
            break;

        // RTI.
        case 0x03B: case 0x23B: case 0x33B:
            PEEK(cpu->pc, 0);
            cpu->cc = pullS8(cpu);
            if (cpu->cc & CC_E)
            {
                cpu->a  = pullS8(cpu);
                cpu->b  = pullS8(cpu);
                cpu->dp = pullS8(cpu);
                cpu->x  = pullS16(cpu);
                cpu->y  = pullS16(cpu);
                cpu->u  = pullS16(cpu);
            }
            cpu->pc = pullS16(cpu);
            armNmiEarly(cpu);
            PEEK(cpu->s, LIC);
            break;

        // CWAI: AND CC, stack the entire state, then wait (state CWAI) for an unmasked interrupt.
        case 0x03C: case 0x23C: case 0x33C:
            cpu->cc &= opnd(cpu, 0);
            PEEK(cpu->pc, 0);
            NVMA(0);
            stackEntire(cpu, 0, 0);
            NVMA(SMP);                                  // no LIC in CWAI, but this latch goes active
            cpu->state = M6809_STATE_CWAI;
            break;

        // MUL.
        case 0x03D: case 0x23D: case 0x33D:
        {
            t_Mc32 r = (t_Mc32) cpu->a * cpu->b;
            cpu->d = (t_Mc16) r;
            CLR(CC_Z | CC_C);
            SET_Z16(r);
            if (r & 0x80) cpu->cc |= CC_C;
            PEEK(cpu->pc, 0);
            for (int i = 0; i < 8; i++) NVMA(0);
            NVMA(LIC);
            break;
        }

        // Undocumented $3E: RESET through the reset vector, CC.E/F/I untouched, NMI stays armed.
        case 0x03E:
            PEEK(cpu->pc, 0);
            pushEntire(cpu, 0, 0);
            takeInt(cpu, 0, VEC_RESET);
            return;

        // SWI.
        case 0x03F:
            PEEK(cpu->pc, 0);
            stackEntire(cpu, 0, 0);
            takeInt(cpu, CC_F | CC_I, VEC_SWI);
            return;

        // 8-bit accumulator arithmetic (A: $80-$BF, B: $C0-$FF). $87/$C7: undocumented "store
        // immediate" = N set, value discarded.
        case 0x080 ... 0x082: case 0x084 ... 0x08B: case 0x090 ... 0x092: case 0x094 ... 0x096: case 0x098 ... 0x09B:
        case 0x0A0 ... 0x0A2: case 0x0A4 ... 0x0A6: case 0x0A8 ... 0x0AB: case 0x0B0 ... 0x0B2: case 0x0B4 ... 0x0B6: case 0x0B8 ... 0x0BB:
        case 0x0C0 ... 0x0C2: case 0x0C4 ... 0x0CB: case 0x0D0 ... 0x0D2: case 0x0D4 ... 0x0D6: case 0x0D8 ... 0x0DB:
        case 0x0E0 ... 0x0E2: case 0x0E4 ... 0x0E6: case 0x0E8 ... 0x0EB: case 0x0F0 ... 0x0F2: case 0x0F4 ... 0x0F6: case 0x0F8 ... 0x0FB:
        case 0x280 ... 0x282: case 0x284 ... 0x28B: case 0x290 ... 0x292: case 0x294 ... 0x296: case 0x298 ... 0x29B:
        case 0x2A0 ... 0x2A2: case 0x2A4 ... 0x2A6: case 0x2A8 ... 0x2AB: case 0x2B0 ... 0x2B2: case 0x2B4 ... 0x2B6: case 0x2B8 ... 0x2BB:
        case 0x2C0 ... 0x2C2: case 0x2C4 ... 0x2CB: case 0x2D0 ... 0x2D2: case 0x2D4 ... 0x2D6: case 0x2D8 ... 0x2DB:
        case 0x2E0 ... 0x2E2: case 0x2E4 ... 0x2E6: case 0x2E8 ... 0x2EB: case 0x2F0 ... 0x2F2: case 0x2F4 ... 0x2F6: case 0x2F8 ... 0x2FB:
        case 0x380 ... 0x382: case 0x384 ... 0x38B: case 0x390 ... 0x392: case 0x394 ... 0x396: case 0x398 ... 0x39B:
        case 0x3A0 ... 0x3A2: case 0x3A4 ... 0x3A6: case 0x3A8 ... 0x3AB: case 0x3B0 ... 0x3B2: case 0x3B4 ... 0x3B6: case 0x3B8 ... 0x3BB:
        case 0x3C0 ... 0x3C2: case 0x3C4 ... 0x3CB: case 0x3D0 ... 0x3D2: case 0x3D4 ... 0x3D6: case 0x3D8 ... 0x3DB:
        case 0x3E0 ... 0x3E2: case 0x3E4 ... 0x3E6: case 0x3E8 ... 0x3EB: case 0x3F0 ... 0x3F2: case 0x3F4 ... 0x3F6: case 0x3F8 ... 0x3FB:
        {
            t_Mc32 t2 = ld8(cpu, (op >> 4) & 3, 0, 0, LIC);
            t_Mc32 t1 = (op & 0x40) ? cpu->b : cpu->a;
            switch (op & 0xF)
            {
                case 0x0: t1 = aluSub(cpu, t1, t2); break;
                case 0x1: (void) aluSub(cpu, t1, t2); break;
                case 0x2: t1 = aluSbc(cpu, t1, t2); break;
                case 0x4: t1 = aluAnd(cpu, t1, t2); break;
                case 0x5: (void) aluAnd(cpu, t1, t2); break;
                case 0x6: t1 = aluLd(cpu, t2); break;
                case 0x7: CLR(CC_N | CC_Z | CC_V); cpu->cc |= CC_N; break;               // undocumented
                case 0x8: t1 = aluEor(cpu, t1, t2); break;
                case 0x9: t1 = aluAdc(cpu, t1, t2); break;
                case 0xA: t1 = aluOr(cpu, t1, t2); break;
                default:  t1 = aluAdd(cpu, t1, t2); break;
            }
            if (op & 0x40) cpu->b = (t_Mc8) t1; else cpu->a = (t_Mc8) t1;
            break;
        }

        // SUBD / ADDD.
        case 0x083: case 0x093: case 0x0A3: case 0x0B3: case 0x0C3: case 0x0D3: case 0x0E3: case 0x0F3:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 0, 0, 0);
            t_Mc16 r  = (op & 0x40) ? alu16Add(cpu, cpu->d, t2) : alu16Sub(cpu, cpu->d, t2);
            NVMA(LIC);
            cpu->d = r;
            break;
        }

        // CMPX / CMPD / CMPY / CMPU / CMPS.
        case 0x08C: case 0x09C: case 0x0AC: case 0x0BC:
        case 0x283: case 0x293: case 0x2A3: case 0x2B3: case 0x28C: case 0x29C: case 0x2AC: case 0x2BC:
        case 0x383: case 0x393: case 0x3A3: case 0x3B3: case 0x38C: case 0x39C: case 0x3AC: case 0x3BC:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 0, 0, 0);
            t_Mc32 t1;
            switch (op & 0x308)
            {
                default:
                case 0x000: t1 = cpu->x; break;
                case 0x200: t1 = cpu->d; break;
                case 0x208: t1 = cpu->y; break;
                case 0x300: t1 = cpu->u; break;
                case 0x308: t1 = cpu->s; break;
            }
            (void) alu16Sub(cpu, t1, t2);
            NVMA(LIC);
            break;
        }

        // Undocumented XADDD ($10C3..) / XADDU ($11C3..) [hoglet67]: flags only.
        case 0x2C3: case 0x2D3: case 0x2E3: case 0x2F3:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 0, 0, 0);
            (void) alu16Add(cpu, cpu->d, t2);
            NVMA(LIC);
            break;
        }
        case 0x3C3: case 0x3D3: case 0x3E3: case 0x3F3:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 0, 0, 0);
            (void) alu16Add(cpu, (t_Mc32) (cpu->u | 0xFF00), t2);
            NVMA(LIC);
            break;
        }

        // BSR / JSR.
        case 0x08D: case 0x09D: case 0x0AD: case 0x0BD: case 0x29D: case 0x2AD: case 0x2BD: case 0x39D: case 0x3AD: case 0x3BD:
        {
            unsigned mode = (op >> 4) & 3;
            t_Mc16 ea;
            if (mode == 0)
            {
                ea = sex8(opnd(cpu, 0));
                ea = (t_Mc16) (ea + cpu->pc);
                NVMA(0); NVMA(0); NVMA(0);
            }
            else
            {
                ea = eaMode(cpu, mode, 0, 0);
                PEEK(ea, 0);
                NVMA(0);
            }
            pushS16(cpu, cpu->pc, 0, LIC);
            cpu->pc = ea;
            break;
        }

        // LDX / LDD / LDU / LDY / LDS.
        case 0x08E: case 0x09E: case 0x0AE: case 0x0BE: case 0x0CC: case 0x0DC: case 0x0EC: case 0x0FC:
        case 0x0CE: case 0x0DE: case 0x0EE: case 0x0FE:
        case 0x28E: case 0x29E: case 0x2AE: case 0x2BE: case 0x2CE: case 0x2DE: case 0x2EE: case 0x2FE:
        {
            t_Mc16 v = alu16Ld(cpu, ld16(cpu, (op >> 4) & 3, 0, 0, LIC));
            switch (op & 0x34E)
            {
                default:
                case 0x00E: cpu->x = v; break;
                case 0x04C: cpu->d = v; break;
                case 0x04E: cpu->u = v; break;
                case 0x20E: cpu->y = v; break;
                case 0x24E: cpu->s = v; armNmi(cpu); break;
            }
            break;
        }

        // Undocumented STX / STU immediate: a discarded read of the operand byte, then the low byte of
        // the register is written over the next byte of the instruction stream.
        case 0x08F: case 0x0CF: case 0x28F: case 0x2CF: case 0x38F: case 0x3CF:
        {
            t_Mc16 t1 = (op & 0x40) ? cpu->u : cpu->x;
            PEEK(cpu->pc, 0);
            cpu->pc++;
            WR(cpu->pc, t1, LIC);
            cpu->pc++;
            CLR(CC_N | CC_Z | CC_V);
            cpu->cc |= CC_N;
            break;
        }

        // STA / STB.
        case 0x097: case 0x0A7: case 0x0B7: case 0x0D7: case 0x0E7: case 0x0F7:
        case 0x297: case 0x2A7: case 0x2B7: case 0x2D7: case 0x2E7: case 0x2F7:
        case 0x397: case 0x3A7: case 0x3B7: case 0x3D7: case 0x3E7: case 0x3F7:
        {
            t_Mc16 ea = eaMode(cpu, (op >> 4) & 3, 0, 0);
            t_Mc8  v  = (op & 0x40) ? cpu->b : cpu->a;
            WR(ea, v, LIC);
            CLR(CC_N | CC_Z | CC_V);
            SET_NZ8((t_Mc32) v);
            break;
        }

        // STX / STD / STU / STY / STS.
        case 0x09F: case 0x0AF: case 0x0BF: case 0x0DD: case 0x0ED: case 0x0FD: case 0x0DF: case 0x0EF: case 0x0FF:
        case 0x29F: case 0x2AF: case 0x2BF: case 0x2DF: case 0x2EF: case 0x2FF:
        {
            t_Mc16 ea = eaMode(cpu, (op >> 4) & 3, 0, 0);
            t_Mc16 v;
            switch (op & 0x34E)
            {
                default:
                case 0x00E: v = cpu->x; break;
                case 0x04C: v = cpu->d; break;
                case 0x04E: v = cpu->u; break;
                case 0x20E: v = cpu->y; break;
                case 0x24E: v = cpu->s; break;
            }
            CLR(CC_N | CC_Z | CC_V);
            SET_NZ16((t_Mc32) v);
            WR(ea, v >> 8, BUSY);
            WR((t_Mc16) (ea + 1), v, LIC);
            break;
        }

        // Long branches.
        case 0x220 ... 0x22F:
        {
            t_Mc16 rel = opnd16(cpu, 0);
            if (branchCond(cpu->cc, op))
            {
                cpu->pc = (t_Mc16) (cpu->pc + rel);
                NVMA(0);
            }
            NVMA(LIC);
            break;
        }

        // Undocumented $103E (SWI2 vector) / $113E (FIRQ vector) [hoglet67]: entire state pushed
        // without setting E, no masks set.
        case 0x23E:
            PEEK(cpu->pc, 0);
            pushEntire(cpu, 0, 0);
            takeInt(cpu, 0, VEC_SWI2);
            return;
        case 0x33E:
            PEEK(cpu->pc, 0);
            pushEntire(cpu, 0, 0);
            takeInt(cpu, 0, VEC_FIRQ);
            return;

        // SWI2 / SWI3 (no masks).
        case 0x23F:
            PEEK(cpu->pc, 0);
            stackEntire(cpu, 0, 0);
            takeInt(cpu, 0, VEC_SWI2);
            return;
        case 0x33F:
            PEEK(cpu->pc, 0);
            stackEntire(cpu, 0, 0);
            takeInt(cpu, 0, VEC_SWI3);
            return;

        // Everything else: one dummy cycle.
        default:
            NVMA(LIC);
            break;
    }
    cpu->intActive = cpu->intLatch;                     // end of instruction: latched lines go active
}

//-------------------------------------------------------------------------------------------------------
// HD6309 instruction executor (emulation and native mode).
//-------------------------------------------------------------------------------------------------------

// Illegal-instruction trap (cold): two dead cycles, MD.IL, entire state, vector $FFF0.
static void m6309Trap(t_M6809 *cpu, t_Mc16 opPC, unsigned op, bool nat)
{
    if (cpu->illegal) cpu->illegal(cpu->context, opPC, (t_Mc8) op);
    PEEK(cpu->pc, 0);
    PEEK(cpu->pc, 0);
    cpu->md |= M6309_MD_ILLEGAL;
    stackEntire(cpu, nat, 0);
    takeInt(cpu, CC_F | CC_I, VEC_ILLEGAL);
}

// Divide-by-zero trap (DIVD / DIVQ).
static void m6309DivZero(t_M6809 *cpu, bool nat)
{
    cpu->md |= M6309_MD_DIVZERO;
    CLR(CC_N | CC_Z | CC_V);
    cpu->cc |= CC_Z;                                    // [hoglet67]
    stackEntire(cpu, nat, 0);
    takeInt(cpu, CC_F | CC_I, VEC_ILLEGAL);
}

// HD6309 EXG/TFR/inter-register source value (EXG/TFR form: 8-bit registers duplicated).
M6809_HOTI t_Mc16 reg6309(const t_M6809 *cpu, unsigned r)
{
    switch (r)
    {
        case 0x0: return cpu->d;
        case 0x1: return cpu->x;
        case 0x2: return cpu->y;
        case 0x3: return cpu->u;
        case 0x4: return cpu->s;
        case 0x5: return cpu->pc;
        case 0x6: return cpu->w;
        case 0x7: return cpu->v;
        case 0x8: return (t_Mc16) ((cpu->a << 8) | cpu->a);
        case 0x9: return (t_Mc16) ((cpu->b << 8) | cpu->b);
        case 0xA: return (t_Mc16) ((cpu->cc << 8) | cpu->cc);
        case 0xB: return (t_Mc16) ((cpu->dp << 8) | cpu->dp);
        case 0xE: return (t_Mc16) ((cpu->e << 8) | cpu->e);
        case 0xF: return (t_Mc16) ((cpu->f << 8) | cpu->f);
        default:  return 0;
    }
}

// HD6309 EXG/TFR destination write: A, DP, E take the high byte, B, CC, F the low byte.
M6809_HOTI void set6309(t_M6809 *cpu, unsigned r, t_Mc16 v)
{
    switch (r)
    {
        case 0x0: cpu->d = v; break;
        case 0x1: cpu->x = v; break;
        case 0x2: cpu->y = v; break;
        case 0x3: cpu->u = v; break;
        case 0x4: cpu->s = v; armNmiEarly(cpu); break;
        case 0x5: cpu->pc = v; break;
        case 0x6: cpu->w = v; break;
        case 0x7: cpu->v = v; break;
        case 0x8: cpu->a = (t_Mc8) (v >> 8); break;
        case 0x9: cpu->b = (t_Mc8) v; break;
        case 0xA: cpu->cc = (t_Mc8) v; break;
        case 0xB: cpu->dp = (t_Mc8) (v >> 8); break;
        case 0xE: cpu->e = (t_Mc8) (v >> 8); break;
        case 0xF: cpu->f = (t_Mc8) v; break;
        default: break;
    }
}

// The 0-cycle-per-dummy native mode turns several "dummy, dummy" tails into nothing; these
// helpers put LIC on whichever cycle ends up last.
#define LN(nat)   ((nat) ? LIC : 0)                     // LIC if the native form ends here
#define NVMA_E(nat, f) do { if (!(nat)) NVMA(f); } while (0)  // emulation-only dummy

static void M6809_HOT(exec6309)(t_M6809 *cpu)
{
    const t_Mc16 opPC = cpu->pc;
    const bool nat = (cpu->md & M6309_MD_NATIVE) != 0;
    unsigned op = fetchOp(cpu);
    if (M6809_UNLIKELY((op & 0xFE) == 0x10))
    {
        unsigned page = (op == 0x10) ? 0x200 : 0x300;
        // A native page 2/3 instruction can END on this fetch (no LIC possible), so with the
        // edge-latched contract its latch must be taken here (the default samples every cycle).
        op = fetchOpF(cpu, nat ? SMP : 0);
        while ((op & 0xFE) == 0x10)
            op = fetchOpF(cpu, nat ? SMP : 0);
        op |= page;
    }

    switch (op)
    {
        // NEG..CLR direct / A / B / indexed / extended.
        case 0x000: case 0x003: case 0x004: case 0x006 ... 0x00A: case 0x00C: case 0x00D: case 0x00F:
        case 0x040: case 0x043: case 0x044: case 0x046 ... 0x04A: case 0x04C: case 0x04D: case 0x04F:
        case 0x050: case 0x053: case 0x054: case 0x056 ... 0x05A: case 0x05C: case 0x05D: case 0x05F:
        case 0x060: case 0x063: case 0x064: case 0x066 ... 0x06A: case 0x06C: case 0x06D: case 0x06F:
        case 0x070: case 0x073: case 0x074: case 0x076 ... 0x07A: case 0x07C: case 0x07D: case 0x07F:
        {
            unsigned mode = (op >> 4) & 0xF;
            unsigned sub  = op & 0xF;
            t_Mc32   bz   = (sub == 0xD) ? 0 : BUSY;
            t_Mc16   ea   = 0;
            t_Mc8    t;
            switch (mode)
            {
                case 0x0: ea = eaDirect(cpu, nat, 0);  t = RD(ea, bz); break;
                case 0x4: t = cpu->a; break;
                case 0x5: t = cpu->b; break;
                case 0x6: ea = eaIndexed6309(cpu, 0);  t = RD(ea, bz); break;
                default:  ea = eaExtended(cpu, nat, 0); t = RD(ea, bz); break;
            }
            switch (sub)
            {
                case 0x0: t = aluNeg(cpu, t); break;
                case 0x3: t = aluCom(cpu, t); break;
                case 0x4: t = aluLsr(cpu, t); break;
                case 0x6: t = aluRor(cpu, t); break;
                case 0x7: t = aluAsr(cpu, t); break;
                case 0x8: t = aluLsl(cpu, t); break;
                case 0x9: t = aluRol(cpu, t); break;
                case 0xA: t = aluDec(cpu, t); break;
                case 0xC: t = aluInc(cpu, t); break;
                case 0xD: t = aluTst(cpu, t); break;
                default:  t = aluClr(cpu); break;
            }
            if (sub == 0xD)
            {
                NVMA(LN(nat));                          // XRoar: TST has one dummy more than the
                NVMA_E(nat, LIC);                       // data sheet in both modes (see 6809)
            }
            else if (mode == 0x4) { cpu->a = t; if (!nat) PEEK(cpu->pc, LIC); }
            else if (mode == 0x5) { cpu->b = t; if (!nat) PEEK(cpu->pc, LIC); }
            else                  { NVMA(BUSY); cpu->m = t; WR(ea, t, LIC); }
            break;
        }

        // OIM / AIM / EIM / TIM: immediate mask into M, then direct / indexed / extended memory.
        case 0x001: case 0x061: case 0x071: case 0x002: case 0x062: case 0x072:
        case 0x005: case 0x065: case 0x075: case 0x00B: case 0x06B: case 0x07B:
        {
            unsigned sub = op & 0xF;
            cpu->m = opnd(cpu, 0);
            t_Mc16 ea;
            switch ((op >> 4) & 0xF)
            {
                case 0x0: ea = eaDirect(cpu, nat, 0); break;
                case 0x6: ea = eaIndexed6309(cpu, 0); break;
                default:  ea = eaExtended(cpu, nat, 0); break;
            }
            t_Mc8 t = RD(ea, (sub == 0xB) ? 0 : BUSY);
            switch (sub)
            {
                case 0x1: t = aluOr(cpu, t, cpu->m); break;
                case 0x5: t = aluEor(cpu, t, cpu->m); break;
                default:  t = aluAnd(cpu, t, cpu->m); break;     // AIM, TIM
            }
            if (sub == 0xB) NVMA(LIC);
            else            WR(ea, t, LIC);
            break;
        }

        // JMP.
        case 0x00E: case 0x06E: case 0x07E:
        {
            unsigned mode = (op >> 4) & 0xF;
            if (mode == 0x0)      cpu->pc = eaDirect(cpu, nat, LIC);
            else if (mode == 0x7) cpu->pc = eaExtended(cpu, nat, LIC);
            else
            {
                const t_Mc8 armed = cpu->nmiArmed;     // see the MC6809 JMP
                cpu->pc = eaIndexed6309(cpu, LIC);
                if (!armed) cpu->intLatch &= (t_Mc8) ~L_NMI;
            }
            break;
        }

        // NOP.
        case 0x012:
            if (!nat) PEEK(cpu->pc, LIC);
            break;

        // SYNC.
        case 0x013:
            if (!nat) PEEK(cpu->pc, LIC);
            cpu->state = M6809_STATE_SYNC;
            return;

        // SEXW.
        case 0x014:
            cpu->d = (cpu->w & 0x8000) ? 0xFFFF : 0;
            CLR(CC_N | CC_Z);
            SET_N16((t_Mc32) cpu->d);
            if (cpu->d == 0 && cpu->w == 0) cpu->cc |= CC_Z;
            NVMA(0); NVMA(0); NVMA(LIC);
            break;

        // LBRA / LBSR.
        case 0x016:
        {
            t_Mc16 rel = opnd16(cpu, 0);
            cpu->pc = (t_Mc16) (cpu->pc + rel);
            NVMA(LN(nat));
            NVMA_E(nat, LIC);
            break;
        }
        case 0x017:
        {
            t_Mc16 ea = opnd16(cpu, 0);
            ea = (t_Mc16) (ea + cpu->pc);
            NVMA(0); NVMA(0);
            if (!nat) { NVMA(0); NVMA(0); }
            pushS16(cpu, cpu->pc, 0, LIC);
            cpu->pc = ea;
            break;
        }

        // DAA / ORCC / ANDCC / SEX.
        case 0x019:
            cpu->a = aluDaa(cpu, cpu->a);
            if (!nat) PEEK(cpu->pc, LIC);
            break;
        case 0x01A:
            cpu->cc |= opnd(cpu, LN(nat));
            if (!nat) PEEK(cpu->pc, LIC);
            break;
        case 0x01C:
            cpu->cc &= opnd(cpu, LN(nat));
            if (!nat) PEEK(cpu->pc, LIC);
            break;
        case 0x01D:
            cpu->d = sex8(cpu->b);
            CLR(CC_N | CC_Z);
            SET_NZ16((t_Mc32) cpu->d);
            if (!nat) PEEK(cpu->pc, LIC);
            break;

        // EXG / TFR (HD6309 register file).
        case 0x01E:
        {
            unsigned pb = opnd(cpu, 0);
            unsigned r1 = pb >> 4, r2 = pb & 0xF;
            t_Mc16 t1 = reg6309(cpu, r1);
            t_Mc16 t2 = reg6309(cpu, r2);
            set6309(cpu, r2, t1);
            set6309(cpu, r1, t2);
            NVMA(0); NVMA(0); NVMA(LN(nat));
            if (!nat) { NVMA(0); NVMA(0); NVMA(LIC); }
            break;
        }
        case 0x01F:
        {
            unsigned pb = opnd(cpu, 0);
            set6309(cpu, pb & 0xF, reg6309(cpu, pb >> 4));
            NVMA(0); NVMA(LN(nat));
            if (!nat) { NVMA(0); NVMA(LIC); }
            break;
        }

        // Short branches.
        case 0x020 ... 0x02F:
        {
            t_Mc16 rel = sex8(opnd(cpu, 0));
            NVMA(LIC);
            if (branchCond(cpu->cc, op)) cpu->pc = (t_Mc16) (cpu->pc + rel);
            break;
        }

        // LEAX / LEAY / LEAS / LEAU.
        case 0x030:
            cpu->x = eaIndexed6309(cpu, 0);
            CLR(CC_Z); SET_Z16((t_Mc32) cpu->x);
            NVMA(LIC);
            break;
        case 0x031:
            cpu->y = eaIndexed6309(cpu, 0);
            CLR(CC_Z); SET_Z16((t_Mc32) cpu->y);
            NVMA(LIC);
            break;
        case 0x032:
            cpu->s = eaIndexed6309(cpu, 0);
            NVMA(LIC);
            armNmi(cpu);
            break;
        case 0x033:
            cpu->u = eaIndexed6309(cpu, 0);
            NVMA(LIC);
            break;

        // PSHS / PULS / PSHU / PULU.
        case 0x034:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0);
            NVMA_E(nat, 0);
            PEEK(cpu->s, pb ? 0 : LIC);
            if (pb & 0x80) pushS16(cpu, cpu->pc, 0, PSH_LIC(0x80));
            if (pb & 0x40) pushS16(cpu, cpu->u,  0, PSH_LIC(0x40));
            if (pb & 0x20) pushS16(cpu, cpu->y,  0, PSH_LIC(0x20));
            if (pb & 0x10) pushS16(cpu, cpu->x,  0, PSH_LIC(0x10));
            if (pb & 0x08) pushS8(cpu, cpu->dp, PSH_LIC(0x08));
            if (pb & 0x04) pushS8(cpu, cpu->b,  PSH_LIC(0x04));
            if (pb & 0x02) pushS8(cpu, cpu->a,  PSH_LIC(0x02));
            if (pb & 0x01) pushS8(cpu, cpu->cc, LIC);
            armNmi(cpu);
            break;
        }
        case 0x035:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0);
            NVMA_E(nat, 0);
            if (pb & 0x01) cpu->cc = pullS8(cpu);
            if (pb & 0x02) cpu->a  = pullS8(cpu);
            if (pb & 0x04) cpu->b  = pullS8(cpu);
            if (pb & 0x08) cpu->dp = pullS8(cpu);
            if (pb & 0x10) cpu->x  = pullS16(cpu);
            if (pb & 0x20) cpu->y  = pullS16(cpu);
            if (pb & 0x40) cpu->u  = pullS16(cpu);
            if (pb & 0x80) cpu->pc = pullS16(cpu);
            PEEK(cpu->s, LIC);
            armNmi(cpu);
            break;
        }
        case 0x036:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0);
            NVMA_E(nat, 0);
            PEEK(cpu->u, pb ? 0 : LIC);
            if (pb & 0x80) pushU16(cpu, cpu->pc, PSH_LIC(0x80));
            if (pb & 0x40) pushU16(cpu, cpu->s,  PSH_LIC(0x40));
            if (pb & 0x20) pushU16(cpu, cpu->y,  PSH_LIC(0x20));
            if (pb & 0x10) pushU16(cpu, cpu->x,  PSH_LIC(0x10));
            if (pb & 0x08) pushU8(cpu, cpu->dp, PSH_LIC(0x08));
            if (pb & 0x04) pushU8(cpu, cpu->b,  PSH_LIC(0x04));
            if (pb & 0x02) pushU8(cpu, cpu->a,  PSH_LIC(0x02));
            if (pb & 0x01) pushU8(cpu, cpu->cc, LIC);
            break;
        }
        case 0x037:
        {
            unsigned pb = opnd(cpu, 0);
            NVMA(0);
            NVMA_E(nat, 0);
            if (pb & 0x01) cpu->cc = pullU8(cpu);
            if (pb & 0x02) cpu->a  = pullU8(cpu);
            if (pb & 0x04) cpu->b  = pullU8(cpu);
            if (pb & 0x08) cpu->dp = pullU8(cpu);
            if (pb & 0x10) cpu->x  = pullU16(cpu);
            if (pb & 0x20) cpu->y  = pullU16(cpu);
            if (pb & 0x40) { cpu->s = pullU16(cpu); armNmiEarly(cpu); }
            if (pb & 0x80) cpu->pc = pullU16(cpu);
            PEEK(cpu->u, LIC);
            break;
        }

        // RTS / ABX / RTI / CWAI / MUL / SWI.
        case 0x039:
            if (!nat) PEEK(cpu->pc, 0);
            cpu->pc = pullS16(cpu);
            NVMA(LIC);
            break;
        case 0x03A:
            cpu->x = (t_Mc16) (cpu->x + cpu->b);
            if (!nat) { PEEK(cpu->pc, 0); NVMA(LIC); }
            break;
        case 0x03B:
            PEEK(cpu->pc, 0);
            cpu->cc = pullS8(cpu);
            if (cpu->cc & CC_E)
            {
                cpu->a = pullS8(cpu);
                cpu->b = pullS8(cpu);
                if (nat)
                {
                    cpu->e = pullS8(cpu);
                    cpu->f = pullS8(cpu);
                }
                cpu->dp = pullS8(cpu);
                cpu->x  = pullS16(cpu);
                cpu->y  = pullS16(cpu);
                cpu->u  = pullS16(cpu);
            }
            cpu->pc = pullS16(cpu);
            armNmiEarly(cpu);
            PEEK(cpu->s, LIC);
            break;
        case 0x03C:
            cpu->cc &= opnd(cpu, 0);
            PEEK(cpu->pc, 0);
            NVMA(0);
            stackEntire(cpu, nat, 0);
            NVMA(SMP);                                  // see the MC6809 CWAI
            cpu->state = M6809_STATE_CWAI;
            break;
        case 0x03D:
        {
            cpu->m = cpu->b;
            t_Mc32 r = (t_Mc32) cpu->a * cpu->b;
            cpu->d = (t_Mc16) r;
            CLR(CC_Z | CC_C);
            SET_Z16(r);
            if (r & 0x80) cpu->cc |= CC_C;
            PEEK(cpu->pc, 0);
            for (int i = 0; i < 7; i++) NVMA(0);
            NVMA(LN(nat));
            NVMA_E(nat, LIC);
            break;
        }
        case 0x03F:
            PEEK(cpu->pc, 0);
            stackEntire(cpu, nat, 0);
            takeInt(cpu, CC_F | CC_I, VEC_SWI);
            return;

        // 8-bit accumulator arithmetic.
        case 0x080 ... 0x082: case 0x084 ... 0x086: case 0x088 ... 0x08B: case 0x090 ... 0x092: case 0x094 ... 0x096: case 0x098 ... 0x09B:
        case 0x0A0 ... 0x0A2: case 0x0A4 ... 0x0A6: case 0x0A8 ... 0x0AB: case 0x0B0 ... 0x0B2: case 0x0B4 ... 0x0B6: case 0x0B8 ... 0x0BB:
        case 0x0C0 ... 0x0C2: case 0x0C4 ... 0x0C6: case 0x0C8 ... 0x0CB: case 0x0D0 ... 0x0D2: case 0x0D4 ... 0x0D6: case 0x0D8 ... 0x0DB:
        case 0x0E0 ... 0x0E2: case 0x0E4 ... 0x0E6: case 0x0E8 ... 0x0EB: case 0x0F0 ... 0x0F2: case 0x0F4 ... 0x0F6: case 0x0F8 ... 0x0FB:
        {
            t_Mc32 t2 = ld8(cpu, (op >> 4) & 3, 1, nat, LIC);
            t_Mc32 t1 = (op & 0x40) ? cpu->b : cpu->a;
            switch (op & 0xF)
            {
                case 0x0: t1 = aluSub(cpu, t1, t2); break;
                case 0x1: (void) aluSub(cpu, t1, t2); break;
                case 0x2: t1 = aluSbc(cpu, t1, t2); break;
                case 0x4: t1 = aluAnd(cpu, t1, t2); break;
                case 0x5: (void) aluAnd(cpu, t1, t2); break;
                case 0x6: t1 = aluLd(cpu, t2); break;
                case 0x8: t1 = aluEor(cpu, t1, t2); break;
                case 0x9: t1 = aluAdc(cpu, t1, t2); break;
                case 0xA: t1 = aluOr(cpu, t1, t2); break;
                default:  t1 = aluAdd(cpu, t1, t2); break;
            }
            if (op & 0x40) cpu->b = (t_Mc8) t1; else cpu->a = (t_Mc8) t1;
            break;
        }

        // SUBD / ADDD.
        case 0x083: case 0x093: case 0x0A3: case 0x0B3: case 0x0C3: case 0x0D3: case 0x0E3: case 0x0F3:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 1, nat, LN(nat));
            t_Mc16 r  = (op & 0x40) ? alu16Add(cpu, cpu->d, t2) : alu16Sub(cpu, cpu->d, t2);
            NVMA_E(nat, LIC);
            cpu->d = r;
            break;
        }

        // CMPX / CMPD / CMPY / CMPU / CMPS.
        case 0x08C: case 0x09C: case 0x0AC: case 0x0BC:
        case 0x283: case 0x293: case 0x2A3: case 0x2B3: case 0x28C: case 0x29C: case 0x2AC: case 0x2BC:
        case 0x383: case 0x393: case 0x3A3: case 0x3B3: case 0x38C: case 0x39C: case 0x3AC: case 0x3BC:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 1, nat, LN(nat));
            t_Mc32 t1;
            switch (op & 0x308)
            {
                default:
                case 0x000: t1 = cpu->x; break;
                case 0x200: t1 = cpu->d; break;
                case 0x208: t1 = cpu->y; break;
                case 0x300: t1 = cpu->u; break;
                case 0x308: t1 = cpu->s; break;
            }
            (void) alu16Sub(cpu, t1, t2);
            NVMA_E(nat, LIC);
            break;
        }

        // BSR / JSR.
        case 0x08D: case 0x09D: case 0x0AD: case 0x0BD:
        {
            unsigned mode = (op >> 4) & 3;
            t_Mc16 ea;
            if (mode == 0)
            {
                ea = sex8(opnd(cpu, 0));
                ea = (t_Mc16) (ea + cpu->pc);
                NVMA(0); NVMA(0);
                NVMA_E(nat, 0);
            }
            else
            {
                ea = eaMode(cpu, mode, 1, nat);
                PEEK(ea, 0);
                NVMA(0);
            }
            pushS16(cpu, cpu->pc, 0, LIC);
            cpu->pc = ea;
            break;
        }

        // LDX / LDD / LDU / LDW / LDY / LDS.
        case 0x08E: case 0x09E: case 0x0AE: case 0x0BE: case 0x0CC: case 0x0DC: case 0x0EC: case 0x0FC:
        case 0x0CE: case 0x0DE: case 0x0EE: case 0x0FE:
        case 0x286: case 0x296: case 0x2A6: case 0x2B6:
        case 0x28E: case 0x29E: case 0x2AE: case 0x2BE: case 0x2CE: case 0x2DE: case 0x2EE: case 0x2FE:
        {
            t_Mc16 v = alu16Ld(cpu, ld16(cpu, (op >> 4) & 3, 1, nat, LIC));
            switch (op & 0x34E)
            {
                default:
                case 0x00E: cpu->x = v; break;
                case 0x04C: cpu->d = v; break;
                case 0x04E: cpu->u = v; break;
                case 0x206: cpu->w = v; break;
                case 0x20E: cpu->y = v; break;
                case 0x24E: cpu->s = v; armNmi(cpu); break;
            }
            break;
        }

        // STA / STB / STE / STF.
        case 0x097: case 0x0A7: case 0x0B7: case 0x0D7: case 0x0E7: case 0x0F7:
        case 0x397: case 0x3A7: case 0x3B7: case 0x3D7: case 0x3E7: case 0x3F7:
        {
            t_Mc16 ea = eaMode(cpu, (op >> 4) & 3, 1, nat);
            t_Mc8  v;
            switch (op & 0x340)
            {
                default:
                case 0x000: v = cpu->a; break;
                case 0x040: v = cpu->b; break;
                case 0x300: v = cpu->e; break;
                case 0x340: v = cpu->f; break;
            }
            WR(ea, v, LIC);
            CLR(CC_N | CC_Z | CC_V);
            SET_NZ8((t_Mc32) v);
            break;
        }

        // STX / STD / STU / STW / STY / STS.
        case 0x09F: case 0x0AF: case 0x0BF: case 0x0DD: case 0x0ED: case 0x0FD: case 0x0DF: case 0x0EF: case 0x0FF:
        case 0x297: case 0x2A7: case 0x2B7:
        case 0x29F: case 0x2AF: case 0x2BF: case 0x2DF: case 0x2EF: case 0x2FF:
        {
            t_Mc16 ea = eaMode(cpu, (op >> 4) & 3, 1, nat);
            t_Mc16 v;
            switch (op & 0x34E)
            {
                default:
                case 0x00E: v = cpu->x; break;
                case 0x04C: v = cpu->d; break;
                case 0x04E: v = cpu->u; break;
                case 0x206: v = cpu->w; break;
                case 0x20E: v = cpu->y; break;
                case 0x24E: v = cpu->s; break;
            }
            CLR(CC_N | CC_Z | CC_V);
            SET_NZ16((t_Mc32) v);
            WR(ea, v >> 8, BUSY);
            WR((t_Mc16) (ea + 1), v, LIC);
            break;
        }

        // LDQ immediate. XRoar/[hoglet67]: V untouched, Z from D only.
        case 0x0CD:
            cpu->d = opnd16(cpu, 0);
            cpu->w = opnd16(cpu, LIC);
            CLR(CC_N | CC_Z);
            SET_N16((t_Mc32) cpu->d);
            if (cpu->d == 0) cpu->cc |= CC_Z;
            break;

        // Long branches ($1020 LBRA is not valid on the 6309: it traps).
        case 0x221 ... 0x22F:
        {
            t_Mc16 rel = opnd16(cpu, 0);
            if (branchCond(cpu->cc, op))
            {
                cpu->pc = (t_Mc16) (cpu->pc + rel);
                NVMA_E(nat, 0);
            }
            NVMA(LIC);
            break;
        }

        // ADDR / ADCR / SUBR / SBCR / ANDR / ORR / EORR / CMPR. XRoar: S as destination does not arm
        // NMI; CC as destination is overwritten by the result after the flags are set.
        case 0x230 ... 0x237:
        {
            unsigned pb = opnd(cpu, 0);
            unsigned dr = pb & 0xF, sr = pb >> 4;
            if (!(pb & 0x08))
            {
                t_Mc32 t1 = reg6309(cpu, dr), t2;          // dr is 0-7 here: a 16-bit register
                switch (sr)
                {
                    case 0x8: case 0x9:
                    case 0x0: t2 = cpu->d; break;
                    case 0x1: t2 = cpu->x; break;
                    case 0x2: t2 = cpu->y; break;
                    case 0x3: t2 = cpu->u; break;
                    case 0x4: t2 = cpu->s; break;
                    case 0x5: t2 = cpu->pc; break;
                    case 0xE: case 0xF:
                    case 0x6: t2 = cpu->w; break;
                    case 0x7: t2 = cpu->v; break;
                    case 0xA: t2 = cpu->cc; break;
                    case 0xB: t2 = (t_Mc32) ((cpu->dp << 8) | cpu->m); break;         // [hoglet67]
                    default:  t2 = 0; break;
                }
                switch (op & 0xF)
                {
                    case 0x0: t1 = alu16Add(cpu, t1, t2); break;
                    case 0x1: t1 = alu16Adc(cpu, t1, t2); break;
                    case 0x2: t1 = alu16Sub(cpu, t1, t2); break;
                    case 0x3: t1 = alu16Sbc(cpu, t1, t2); break;
                    case 0x4: t1 = alu16And(cpu, t1, t2); break;
                    case 0x5: t1 = alu16Or(cpu, t1, t2); break;
                    case 0x6: t1 = alu16Eor(cpu, t1, t2); break;
                    default:  (void) alu16Sub(cpu, t1, t2); break;
                }
                switch (dr)
                {
                    case 0x0: cpu->d = (t_Mc16) t1; break;
                    case 0x1: cpu->x = (t_Mc16) t1; break;
                    case 0x2: cpu->y = (t_Mc16) t1; break;
                    case 0x3: cpu->u = (t_Mc16) t1; break;
                    case 0x4: cpu->s = (t_Mc16) t1; break;
                    case 0x5: cpu->pc = (t_Mc16) t1; break;
                    case 0x6: cpu->w = (t_Mc16) t1; break;
                    default:  cpu->v = (t_Mc16) t1; break;
                }
            }
            else
            {
                t_Mc32 t1, t2;
                switch (dr)
                {
                    case 0x8: t1 = cpu->a; break;
                    case 0x9: t1 = cpu->b; break;
                    case 0xA: t1 = cpu->cc; break;
                    case 0xB: t1 = cpu->dp; break;
                    case 0xE: t1 = cpu->e; break;
                    case 0xF: t1 = cpu->f; break;
                    default:  t1 = 0; break;
                }
                switch (sr)
                {
                    case 0x0: t2 = cpu->d & 0xFF; break;
                    case 0x1: t2 = cpu->x & 0xFF; break;
                    case 0x2: t2 = cpu->y & 0xFF; break;
                    case 0x3: t2 = cpu->u & 0xFF; break;
                    case 0x4: t2 = cpu->s & 0xFF; break;
                    case 0x5: t2 = cpu->pc & 0xFF; break;
                    case 0x6: t2 = cpu->w & 0xFF; break;
                    case 0x7: t2 = cpu->v & 0xFF; break;
                    case 0x8: t2 = cpu->a; break;
                    case 0x9: t2 = cpu->b; break;
                    case 0xA: t2 = cpu->cc; break;
                    case 0xB: t2 = cpu->dp; break;
                    case 0xE: t2 = cpu->e; break;
                    case 0xF: t2 = cpu->f; break;
                    default:  t2 = 0; break;
                }
                switch (op & 0xF)
                {
                    case 0x0: t1 = aluAdd(cpu, t1, t2); break;
                    case 0x1: t1 = aluAdc(cpu, t1, t2); break;
                    case 0x2: t1 = aluSub(cpu, t1, t2); break;
                    case 0x3: t1 = aluSbc(cpu, t1, t2); break;
                    case 0x4: t1 = aluAnd(cpu, t1, t2); break;
                    case 0x5: t1 = aluOr(cpu, t1, t2); break;
                    case 0x6: t1 = aluEor(cpu, t1, t2); break;
                    default:  (void) aluSub(cpu, t1, t2); break;
                }
                switch (dr)
                {
                    case 0x8: cpu->a = (t_Mc8) t1; break;
                    case 0x9: cpu->b = (t_Mc8) t1; break;
                    case 0xA: cpu->cc = (t_Mc8) t1; break;
                    case 0xB: cpu->dp = (t_Mc8) t1; break;
                    case 0xE: cpu->e = (t_Mc8) t1; break;
                    case 0xF: cpu->f = (t_Mc8) t1; break;
                    default: break;
                }
            }
            NVMA(LIC);
            break;
        }

        // PSHSW / PULSW / PSHUW / PULUW.
        case 0x238: NVMA(0); NVMA(0); pushS8(cpu, cpu->f, 0); pushS8(cpu, cpu->e, LIC); break;
        case 0x239: NVMA(0); NVMA(0); cpu->e = pullS8(cpu); cpu->f = RD(cpu->s, LIC); cpu->s++; break;
        case 0x23A: NVMA(0); NVMA(0); pushU8(cpu, cpu->f, 0); pushU8(cpu, cpu->e, LIC); break;
        case 0x23B: NVMA(0); NVMA(0); cpu->e = pullU8(cpu); cpu->f = RD(cpu->u, LIC); cpu->u++; break;

        // SWI2.
        case 0x23F:
            PEEK(cpu->pc, 0);
            stackEntire(cpu, nat, 0);
            takeInt(cpu, 0, VEC_SWI2);
            return;

        // D / W inherent (NEGD COMD LSRD RORD ASRD LSLD ROLD DECD INCD TSTD CLRD, COMW LSRW RORW ROLW
        // DECW INCW TSTW CLRW).
        case 0x240: case 0x243: case 0x244: case 0x246 ... 0x24A: case 0x24C: case 0x24D: case 0x24F:
        case 0x253: case 0x254: case 0x256: case 0x259: case 0x25A: case 0x25C: case 0x25D: case 0x25F:
        {
            t_Mc16 t = (op & 0x10) ? cpu->w : cpu->d;
            switch (op & 0xF)
            {
                case 0x0: t = alu16Neg(cpu, t); break;
                case 0x3: t = alu16Com(cpu, t); break;
                case 0x4: t = alu16Lsr(cpu, t); break;
                case 0x6: t = alu16Ror(cpu, t); break;
                case 0x7: t = alu16Asr(cpu, t); break;
                case 0x8: t = alu16Lsl(cpu, t); break;
                case 0x9: t = alu16Rol(cpu, t); break;
                case 0xA: t = alu16Dec(cpu, t); break;
                case 0xC: t = alu16Inc(cpu, t); break;
                case 0xD: t = alu16Tst(cpu, t); break;
                default:  t = alu16Clr(cpu); break;
            }
            if ((op & 0xF) != 0xD)
            {
                if (op & 0x10) cpu->w = t; else cpu->d = t;
            }
            NVMA_E(nat, LIC);
            break;
        }

        // SUBW / CMPW / ADDW.
        case 0x280: case 0x290: case 0x2A0: case 0x2B0: case 0x281: case 0x291: case 0x2A1: case 0x2B1:
        case 0x28B: case 0x29B: case 0x2AB: case 0x2BB:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 1, nat, LN(nat));
            t_Mc16 t1 = cpu->w;
            switch (op & 0xF)
            {
                case 0x0: t1 = alu16Sub(cpu, t1, t2); break;
                case 0x1: (void) alu16Sub(cpu, t1, t2); break;
                default:  t1 = alu16Add(cpu, t1, t2); break;
            }
            NVMA_E(nat, LIC);
            cpu->w = t1;
            break;
        }

        // SBCD / ANDD / BITD / EORD / ADCD / ORD.
        case 0x282: case 0x292: case 0x2A2: case 0x2B2: case 0x284: case 0x294: case 0x2A4: case 0x2B4:
        case 0x285: case 0x295: case 0x2A5: case 0x2B5: case 0x288: case 0x298: case 0x2A8: case 0x2B8:
        case 0x289: case 0x299: case 0x2A9: case 0x2B9: case 0x28A: case 0x29A: case 0x2AA: case 0x2BA:
        {
            t_Mc32 t2 = ld16(cpu, (op >> 4) & 3, 1, nat, LN(nat));
            t_Mc16 t1 = cpu->d;
            switch (op & 0xF)
            {
                case 0x2: t1 = alu16Sbc(cpu, t1, t2); break;
                case 0x4: t1 = alu16And(cpu, t1, t2); break;
                case 0x5: (void) alu16And(cpu, t1, t2); break;
                case 0x8: t1 = alu16Eor(cpu, t1, t2); break;
                case 0x9: t1 = alu16Adc(cpu, t1, t2); break;
                default:  t1 = alu16Or(cpu, t1, t2); break;
            }
            NVMA_E(nat, LIC);
            cpu->d = t1;
            break;
        }

        // LDQ / STQ memory.
        case 0x2DC: case 0x2EC: case 0x2FC:
        {
            t_Mc16 ea = eaMode(cpu, (op >> 4) & 3, 1, nat);
            t_Mc16 hi = RD(ea, BUSY);
            cpu->d = (t_Mc16) ((hi << 8) | RD((t_Mc16) (ea + 1), 0));
            hi = RD((t_Mc16) (ea + 2), 0);
            cpu->w = (t_Mc16) ((hi << 8) | RD((t_Mc16) (ea + 3), LIC));
            CLR(CC_N | CC_Z | CC_V);
            SET_N16((t_Mc32) cpu->d);
            if (cpu->d == 0 && cpu->w == 0) cpu->cc |= CC_Z;
            break;
        }
        case 0x2DD: case 0x2ED: case 0x2FD:
        {
            t_Mc16 ea = eaMode(cpu, (op >> 4) & 3, 1, nat);
            WR(ea, cpu->d >> 8, BUSY);
            WR((t_Mc16) (ea + 1), cpu->d, 0);
            WR((t_Mc16) (ea + 2), cpu->w >> 8, 0);
            WR((t_Mc16) (ea + 3), cpu->w, LIC);
            CLR(CC_N | CC_Z | CC_V);
            SET_N16((t_Mc32) cpu->d);
            if (cpu->d == 0 && cpu->w == 0) cpu->cc |= CC_Z;
            break;
        }

        // BAND BIAND BOR BIOR BEOR BIEOR LDBT STBT (direct memory bit <-> CC/A/B bit).
        case 0x330 ... 0x337:
        {
            const bool stbt = (op & 7) == 7;
            unsigned pb   = opnd(cpu, 0);
            t_Mc16   ea   = eaDirect(cpu, nat, 0);
            t_Mc32   mem  = RD(ea, stbt ? BUSY : 0);
            NVMA(stbt ? BUSY : LIC);
            unsigned dbit = pb & 7, sbit = (pb >> 3) & 7, rc = (pb >> 6) & 3;
            t_Mc32   dmsk = 1u << dbit;
            t_Mc32   rv;
            switch (rc)
            {
                case 0:  rv = cpu->cc; break;
                case 1:  rv = cpu->a; break;
                case 2:  rv = cpu->b; break;
                default: rv = 0; break;                 // invalid register: no trap
            }
            t_Mc32 out;
            switch (op & 7)
            {
                case 0:  out = (mem >> sbit) & (rv >> dbit); break;
                case 1:  out = (~mem >> sbit) & (rv >> dbit); break;
                case 2:  out = (mem >> sbit) | (rv >> dbit); break;
                case 3:  out = (~mem >> sbit) | (rv >> dbit); break;
                case 4:  out = (mem >> sbit) ^ (rv >> dbit); break;
                case 5:  out = (~mem >> sbit) ^ (rv >> dbit); break;
                case 6:  out = mem >> sbit; break;
                default: out = rv >> sbit; break;
            }
            out &= 1;
            if (stbt)
            {
                mem = (mem & ~dmsk) | (out << dbit);
                WR(ea, mem, LIC);
            }
            else switch (rc)
            {
                case 1:  cpu->a  = (t_Mc8) ((cpu->a  & ~dmsk) | (out << dbit)); break;
                case 2:  cpu->b  = (t_Mc8) ((cpu->b  & ~dmsk) | (out << dbit)); break;
                default: cpu->cc = (t_Mc8) ((cpu->cc & ~dmsk) | (out << dbit)); break;
            }
            break;
        }

        // TFM r0+,r1+ / r0-,r1- / r0+,r1 / r0,r1+. Set up here; the transfer runs one byte per step
        // in state TFM, interruptible between bytes (PC is held on the instruction meanwhile).
        case 0x338 ... 0x33B:
        {
            switch (op & 3)
            {
                case 0:  cpu->tfmSrcMod = 1;      cpu->tfmDstMod = 1;      break;
                case 1:  cpu->tfmSrcMod = 0xFFFF; cpu->tfmDstMod = 0xFFFF; break;
                case 2:  cpu->tfmSrcMod = 1;      cpu->tfmDstMod = 0;      break;
                default: cpu->tfmSrcMod = 0;      cpu->tfmDstMod = 1;      break;
            }
            unsigned pb = opnd(cpu, 0);
            unsigned sr = pb >> 4, dr = pb & 0xF;
            bool valid  = sr <= 4 && dr <= 4;
            NVMA(0); NVMA(0);
            NVMA((valid && cpu->w == 0) ? LIC : 0);     // a zero count ends right here
            cpu->cc &= (t_Mc8) ~CC_Z;                   // [hoglet67]
            if (!valid)
            {
                if (cpu->illegal) cpu->illegal(cpu->context, opPC, (t_Mc8) op);
                stackEntire(cpu, nat, 0);
                takeInt(cpu, CC_F | CC_I, VEC_ILLEGAL);
                return;
            }
            if (cpu->w == 0)
            {
                cpu->cc |= CC_Z;                        // nothing to move: done (XRoar's 0-cycle pass)
                break;
            }
            cpu->tfmSrc = (t_Mc8) sr;
            cpu->tfmDst = (t_Mc8) dr;
            cpu->pc = (t_Mc16) (cpu->pc - 3);           // held on the TFM while bytes move (XRoar:
            cpu->state = M6809_STATE_TFM;               // PC-3, so a prefix chain resumes one byte in)
            return;
        }

        // BITMD: test and clear the read-only MD bits.
        case 0x33C:
        {
            cpu->m = opnd(cpu, 0);
            t_Mc8 data = cpu->m & (M6309_MD_DIVZERO | M6309_MD_ILLEGAL);
            if (cpu->md & data) cpu->cc &= (t_Mc8) ~CC_Z; else cpu->cc |= CC_Z;
            cpu->md &= (t_Mc8) ~data;
            NVMA(LIC);
            break;
        }

        // LDMD: write the write-only MD bits.
        case 0x33D:
        {
            t_Mc8 data = opnd(cpu, 0) & (M6309_MD_FIRQALL | M6309_MD_NATIVE);
            cpu->md = (t_Mc8) ((cpu->md & ~(M6309_MD_FIRQALL | M6309_MD_NATIVE)) | data);
            NVMA(0);
            NVMA(LIC);
            break;
        }

        // SWI3.
        case 0x33F:
            PEEK(cpu->pc, 0);
            stackEntire(cpu, nat, 0);
            takeInt(cpu, 0, VEC_SWI3);
            return;

        // E / F inherent (COM DEC INC TST CLR).
        case 0x343: case 0x34A: case 0x34C: case 0x34D: case 0x34F:
        case 0x353: case 0x35A: case 0x35C: case 0x35D: case 0x35F:
        {
            t_Mc8 t = (op & 0x10) ? cpu->f : cpu->e;
            switch (op & 0xF)
            {
                case 0x3: t = aluCom(cpu, t); break;
                case 0xA: t = aluDec(cpu, t); break;
                case 0xC: t = aluInc(cpu, t); break;
                case 0xD: t = aluTst(cpu, t); break;
                default:  t = aluClr(cpu); break;
            }
            if ((op & 0xF) == 0xD)
            {
                NVMA(LN(nat));
                NVMA_E(nat, LIC);
            }
            else
            {
                if (op & 0x10) cpu->f = t; else cpu->e = t;
                NVMA_E(nat, LIC);
            }
            break;
        }

        // SUBE CMPE LDE ADDE / SUBF CMPF LDF ADDF.
        case 0x380: case 0x381: case 0x386: case 0x38B: case 0x390: case 0x391: case 0x396: case 0x39B:
        case 0x3A0: case 0x3A1: case 0x3A6: case 0x3AB: case 0x3B0: case 0x3B1: case 0x3B6: case 0x3BB:
        case 0x3C0: case 0x3C1: case 0x3C6: case 0x3CB: case 0x3D0: case 0x3D1: case 0x3D6: case 0x3DB:
        case 0x3E0: case 0x3E1: case 0x3E6: case 0x3EB: case 0x3F0: case 0x3F1: case 0x3F6: case 0x3FB:
        {
            t_Mc32 t2 = ld8(cpu, (op >> 4) & 3, 1, nat, LIC);
            t_Mc32 t1 = (op & 0x40) ? cpu->f : cpu->e;
            switch (op & 0xF)
            {
                case 0x0: t1 = aluSub(cpu, t1, t2); break;
                case 0x1: (void) aluSub(cpu, t1, t2); break;
                case 0x6: t1 = aluLd(cpu, t2); break;
                default:  t1 = aluAdd(cpu, t1, t2); break;
            }
            if (op & 0x40) cpu->f = (t_Mc8) t1; else cpu->e = (t_Mc8) t1;
            break;
        }

        // DIVD: D / 8-bit -> A remainder, B quotient. Cycle shape per [hoglet67] / XRoar.
        case 0x38D: case 0x39D: case 0x3AD: case 0x3BD:
        {
            t_Mc8  t2 = ld8(cpu, (op >> 4) & 3, 1, nat, 0);
            t_Mc16 t1 = cpu->d;
            NVMA(0); NVMA(0); NVMA(0);
            if (t2 == 0) { m6309DivZero(cpu, nat); return; }
            bool nsign = false, vsign = false;
            if (t1 & 0x8000)
            {
                t1 = (t_Mc16) (~t1 + 1);
                cpu->d = t1;                            // the negation sticks even if aborted
                NVMA(0);
                nsign = true;
            }
            if (t2 & 0x80)
            {
                t2 = (t_Mc8) (~t2 + 1);
                NVMA(0);
                vsign = true;
            }
            t_Mc16 quot = (t_Mc16) (t1 / t2);
            t_Mc8  rem  = (t_Mc8) (t1 % t2);
            bool range  = (quot >> 8) != 0;
            for (int i = 0; i < 5; i++) NVMA(0);
            NVMA(range ? LIC : 0);
            CLR(CC_N | CC_Z | CC_V | CC_C);
            if (range)
            {
                cpu->cc |= CC_V;                        // range overflow: registers left as they are
                if (nsign) cpu->cc |= CC_N;
                break;
            }
            if (nsign) rem = (t_Mc8) (~rem + 1);
            if (nsign != vsign)
            {
                t_Mc16 nq = (t_Mc16) (~quot + 1);
                if ((nq & 0x80) && !(quot & 0x80)) quot = nq;
                cpu->m = 0xFF;
            }
            else cpu->m = 0;
            bool ok = ((((t_Mc32) quot >> 15) ^ ((t_Mc32) (t_Mc8) quot >> 7)) & 1) == 0;
            for (int i = 0; i < 11; i++) NVMA(0);
            NVMA(ok ? 0 : LIC);
            cpu->a = rem;
            cpu->b = (t_Mc8) quot;
            cpu->cc |= cpu->b & 1;
            if (ok)
            {
                SET_NZ8((t_Mc32) cpu->b);
                NVMA(LIC);
            }
            else cpu->cc |= CC_N | CC_V;                // two's complement overflow
            break;
        }

        // DIVQ: Q / 16-bit -> D remainder, W quotient.
        case 0x38E: case 0x39E: case 0x3AE: case 0x3BE:
        {
            t_Mc16 t2 = ld16(cpu, (op >> 4) & 3, 1, nat, 0);
            t_Mc32 t1 = m6809_getQ(cpu);
            NVMA(0); NVMA(0); NVMA(0);
            if (t2 == 0) { m6309DivZero(cpu, nat); return; }
            bool nsign = false, vsign = false;
            if (t1 >> 31)
            {
                t1 = ~t1 + 1;
                m6809_setQ(cpu, t1);
                NVMA(0);
                nsign = true;
            }
            if (t2 >> 15)
            {
                t2 = (t_Mc16) (~t2 + 1);
                NVMA(0);
                vsign = true;
            }
            t_Mc32 quot = t1 / t2;
            t_Mc16 rem  = (t_Mc16) (t1 % t2);
            bool range  = (quot >> 16) != 0;
            for (int i = 0; i < 5; i++) NVMA(0);
            NVMA(range ? LIC : 0);
            CLR(CC_N | CC_Z | CC_V | CC_C);
            if (range)
            {
                cpu->cc |= CC_V;
                if (nsign) cpu->cc |= CC_N;
                break;
            }
            if (nsign) rem = (t_Mc16) (~rem + 1);
            if (nsign != vsign)
            {
                t_Mc32 nq = ~quot + 1;
                if ((nq & 0x8000) && !(quot & 0x8000)) quot = nq;
                cpu->m = 0xFF;
            }
            else cpu->m = 0;
            for (int i = 0; i < 20; i++) NVMA(0);
            NVMA(LIC);
            cpu->d = rem;
            cpu->w = (t_Mc16) quot;
            cpu->cc |= cpu->w & 1;
            if ((((quot >> 31) ^ ((t_Mc32) cpu->e >> 7)) & 1) == 0) SET_NZ16((t_Mc32) cpu->w);
            else cpu->cc |= CC_N | CC_V;
            break;
        }

        // MULD: D * 16-bit signed -> Q. XRoar: N (not Z) is set when the high word is zero.
        case 0x38F: case 0x39F: case 0x3AF: case 0x3BF:
        {
            t_Mc16 t2 = ld16(cpu, (op >> 4) & 3, 1, nat, 0);
            int32_t r = (int32_t) (int16_t) cpu->d * (int32_t) (int16_t) t2;
            cpu->m = (r < 0) ? 0xFF : 0x00;            // [hoglet67]
            for (int i = 0; i < 23; i++) NVMA(0);
            NVMA(LIC);
            m6809_setQ(cpu, (t_Mc32) r);
            CLR(CC_N | CC_Z);
            SET_N16((t_Mc32) cpu->d);
            if (cpu->d == 0) cpu->cc |= CC_N;
            break;
        }

        // Anything else: illegal-instruction trap.
        default:
            m6309Trap(cpu, opPC, op, nat);
            return;
    }
    cpu->intActive = cpu->intLatch;
}

//-------------------------------------------------------------------------------------------------------
// Steps. Each call to a step performs whole bus cycles and leaves the CPU at a point where the bus
// layer (and XRoar's run loop) can stop: an instruction boundary, one SYNC/CWAI/HALT idle cycle, one
// TFM byte, or the end of an interrupt entry.
//-------------------------------------------------------------------------------------------------------
M6809_HOTI void execOne(t_M6809 *cpu)
{
    if (cpu->model == M6809_MODEL_HD6309) exec6309(cpu);
    else                                  exec6809(cpu);
}

M6809_HOTI bool isNative(const t_M6809 *cpu)
{
    return cpu->model == M6809_MODEL_HD6309 && (cpu->md & M6309_MD_NATIVE);
}

// Instruction-boundary interrupt entry (data sheet label B): two discarded PC reads, the stack frame
// (LIC on the stacking writes), then the vector. Returns true if an interrupt was taken.
static bool M6809_HOT(intEntry)(t_M6809 *cpu)
{
    t_Mc8 act = cpu->intActive;
    if (act & L_NMI)
    {
        PEEK(cpu->pc, 0); PEEK(cpu->pc, 0);
        stackEntire(cpu, isNative(cpu), LIC);
        // XRoar clears its NMI edge flag HERE, after the stacking: an edge that arrived during the
        // last stacking write is dropped with it, so bring the edge detector up to this point first.
        (void) sampleAfterIdle(cpu);
        cpu->intActive &= (t_Mc8) ~L_NMI;
        cpu->intLatch  &= (t_Mc8) ~L_NMI;
        cpu->nmiPending = 0;
        takeInt(cpu, CC_F | CC_I, VEC_NMI);
        return true;
    }
    if ((act & L_FIRQ) && !(cpu->cc & CC_F))
    {
        PEEK(cpu->pc, 0); PEEK(cpu->pc, 0);
        if (cpu->model == M6809_MODEL_HD6309 && (cpu->md & M6309_MD_FIRQALL)) stackEntire(cpu, isNative(cpu), LIC);
        else                                                                 stackFirq(cpu, LIC);
        takeInt(cpu, CC_F | CC_I, VEC_FIRQ);
        return true;
    }
    if ((act & L_IRQ) && !(cpu->cc & CC_I))
    {
        PEEK(cpu->pc, 0); PEEK(cpu->pc, 0);
        stackEntire(cpu, isNative(cpu), LIC);
        takeInt(cpu, CC_I, VEC_IRQ);
        return true;
    }
    return false;
}

// CWAI: the frame is already stacked - take the vector of an unmasked interrupt.
static bool M6809_HOT(cwaiDispatch)(t_M6809 *cpu, t_Mc8 ln)
{
    t_Mc8 act = cpu->intActive;
    if (act & L_NMI)
    {
        cpu->intActive &= (t_Mc8) ~L_NMI;
        cpu->intLatch  &= (t_Mc8) ~L_NMI;
        cpu->nmiPending = 0;
        latchLines(cpu, ln);
        takeInt(cpu, CC_F | CC_I, VEC_NMI);
        return true;
    }
    if ((act & L_FIRQ) && !(cpu->cc & CC_F)) { latchLines(cpu, ln); takeInt(cpu, CC_F | CC_I, VEC_FIRQ); return true; }
    if ((act & L_IRQ)  && !(cpu->cc & CC_I)) { latchLines(cpu, ln); takeInt(cpu, CC_I, VEC_IRQ); return true; }
    return false;
}

// TFM completion: step over the instruction, Z set [hoglet67]. XRoar does this in a separate pass
// with no bus cycles; folding it into the step that moved the last byte is bus-identical (no cycle,
// no latch, no interrupt test lies between them).
M6809_HOTI void tfmDone(t_M6809 *cpu)
{
    cpu->pc = (t_Mc16) (cpu->pc + 3);
    cpu->cc |= CC_Z;
    cpu->state = M6809_STATE_RUN;
    cpu->intActive = cpu->intLatch;
}

// One TFM byte: read source (an interrupt due at this boundary aborts here, PC still on the TFM),
// dummy, write destination, step the pointers.
static void M6809_HOT(tfmStep)(t_M6809 *cpu, t_Mc8 ln)
{
    if (cpu->w == 0)                                    // only if W was zeroed from outside
    {
        tfmDone(cpu);
        return;
    }
    latchLines(cpu, ln);
    bool abort = intWanted(cpu);
    cpu->m = RD(tfmReg(cpu, cpu->tfmSrc), abort ? LIC : 0);
    if (abort)
    {
        cpu->state = M6809_STATE_RUN_NOHALT;
        return;
    }
    NVMA(0);
    WR(tfmReg(cpu, cpu->tfmDst), cpu->m, ((cpu->w == 1) ? LIC : 0) | SMP);   // SMP: this latch goes active below
    tfmSet(cpu, cpu->tfmSrc, (t_Mc16) (tfmReg(cpu, cpu->tfmSrc) + cpu->tfmSrcMod));
    tfmSet(cpu, cpu->tfmDst, (t_Mc16) (tfmReg(cpu, cpu->tfmDst) + cpu->tfmDstMod));
    cpu->w--;
    cpu->intActive = cpu->intLatch;
    if (cpu->w == 0) tfmDone(cpu);
}

// Everything that is not "RUN with nothing pending".
static void M6809_HOT(stepSlow)(t_M6809 *cpu, t_Mc8 ln)
{
    sampleNmi(cpu, ln);
    switch (cpu->state)
    {
        case M6809_STATE_RUN:
        case M6809_STATE_HALT:
            latchLines(cpu, ln);
            if (ln & L_HALT)
            {
                cpu->state  = M6809_STATE_HALT;         // halted at an instruction boundary: LIC
                cpu->busAck = 1;
                NVMA(LIC);
                return;
            }
            cpu->busAck = 0;
            cpu->state  = M6809_STATE_RUN;
            if (cpu->intActive && intEntry(cpu)) return;
            execOne(cpu);
            return;

        case M6809_STATE_RUN_NOHALT:
            latchLines(cpu, ln);
            cpu->state = M6809_STATE_RUN;
            if (cpu->intActive && intEntry(cpu)) return;
            execOne(cpu);
            return;

        case M6809_STATE_SYNC:
            // Any latched line - masked or not - ends SYNC (a masked one just resumes execution).
            cpu->intActive = cpu->intLatch;
            latchLines(cpu, ln);
            NVMA(LIC);
            if (cpu->intActive)
            {
                NVMA(LIC);
                cpu->state = M6809_STATE_RUN_NOHALT;
            }
            else if (sampleAfterIdle(cpu) & L_HALT)     // XRoar reads HALT AFTER the idle cycle
            {
                cpu->state  = M6809_STATE_SYNC_HALT;
                cpu->busAck = 1;
            }
            return;

        case M6809_STATE_SYNC_HALT:
            latchLines(cpu, ln);
            NVMA(LIC);
            if (!(sampleAfterIdle(cpu) & L_HALT))
            {
                cpu->state  = M6809_STATE_SYNC;
                cpu->busAck = 0;
            }
            return;

        case M6809_STATE_CWAI:
            if (cwaiDispatch(cpu, ln)) return;
            cpu->intActive = cpu->intLatch;
            latchLines(cpu, ln);
            NVMA(0);
            if (sampleAfterIdle(cpu) & L_HALT)
            {
                cpu->state  = M6809_STATE_CWAI_HALT;
                cpu->busAck = 1;
            }
            return;

        case M6809_STATE_CWAI_HALT:
            cpu->intActive = cpu->intLatch;
            latchLines(cpu, ln);
            NVMA(0);
            if (!(sampleAfterIdle(cpu) & L_HALT))
            {
                cpu->state  = M6809_STATE_CWAI;
                cpu->busAck = 0;
            }
            return;

        case M6809_STATE_TFM:
            tfmStep(cpu, ln);
            return;

        case M6809_STATE_RESET:
            // XRoar: the reset sequence starts by dropping any NMI edge - including one that arrived
            // at this very boundary. An edge seen while HALT then holds the reset is kept.
            cpu->nmiPending = 0;
            // fall through
        case M6809_STATE_RESET_HALT:
            latchLines(cpu, ln);
            if (ln & L_HALT)
            {
                cpu->state  = M6809_STATE_RESET_HALT;
                cpu->busAck = 1;
                NVMA(0);
                return;
            }
            cpu->busAck = 0;
            takeInt(cpu, 0, VEC_RESET);
            return;

        default:                                        // HCF
            latchLines(cpu, ln);
            NVMA(0);
            return;
    }
}

//-------------------------------------------------------------------------------------------------------
// Public API.
//-------------------------------------------------------------------------------------------------------
void m6809_init(t_M6809 *cpu, t_Mc8 model)
{
    // Everything is cleared, callbacks and context included: install them after init (re-init, e.g.
    // to change model, needs them installed again). No bus activity - the reset vector is fetched by
    // the first run().
    memset(cpu, 0, sizeof(*cpu));
    cpu->model = (model == M6809_MODEL_HD6309) ? M6809_MODEL_HD6309 : M6809_MODEL_MC6809;
    if (cpu->model == M6809_MODEL_HD6309)
    {
        // As XRoar: the 6309 powers up with its 16-bit registers mostly set.
        cpu->d = cpu->x = cpu->y = cpu->u = cpu->s = cpu->w = cpu->v = 0xFFFF;
    }
    m6809_reset(cpu);
}

void m6809_reset(t_M6809 *cpu)
{
    // Data sheet: DP cleared, F and I set, NMI disarmed until S is loaded; the HD6309 also clears MD.
    // Other registers are left alone. The vector fetch happens on the next run() (state RESET), and
    // waits there while HALT is asserted. nmiPrev keeps tracking the line, so a level held across
    // reset is not mistaken for a new edge.
    cpu->dp        = 0;
    cpu->cc       |= CC_F | CC_I;
    if (cpu->model == M6809_MODEL_HD6309) cpu->md = 0;
    cpu->nmiArmed  = 0;
    cpu->nmiPending = 0;
    cpu->intLatch  = 0;
    cpu->intActive = 0;
    cpu->busAck    = 0;
    cpu->state     = M6809_STATE_RESET;
}

void m6809_setLines(t_M6809 *cpu, t_Mc8 lines)
{
    cpu->lines = lines;
}

// Device timers: the t_M6502 semantics - count down by the cycles each step executed; at zero the
// callback runs at that (instruction) boundary.
static void m6809DevTimers(t_M6809 *cpu, t_McuSize n)
{
    if (cpu->devDelay)
    {
        if (cpu->devDelay > n) cpu->devDelay = (t_Mc16) (cpu->devDelay - n);
        else                   { cpu->devDelay = 0; if (cpu->devTimer) cpu->devTimer(cpu->context); }
    }
    if (cpu->devDelay2)
    {
        if (cpu->devDelay2 > n) cpu->devDelay2 = (t_Mc16) (cpu->devDelay2 - n);
        else                    { cpu->devDelay2 = 0; if (cpu->devTimer2) cpu->devTimer2(cpu->context); }
    }
}

t_McsSize M6809_HOT(m6809_run)(t_M6809 *cpu, t_McsSize cycles)
{
    if (cycles <= 0) return 0;
    // The cycle route for this slice (callbacks and linesCaps are only changed between slices).
    if (sampleEvery(cpu)) { cpu->cycleRun = cycleSampled; cpu->cycleRunCtx = cpu; }
    else                  { cpu->cycleRun = cpu->cycle;   cpu->cycleRunCtx = cpu->context; }
    // POSTLIC needs the NMIEDGE contract and a live sampler (cpu->lines cannot be "as of" a cycle).
    cpu->samplePost = (t_Mc8) (!sampleEvery(cpu) && (cpu->linesCaps & M6809_LINECAP_POSTLIC) && cpu->linesFn);
    const t_McuSize start = cpu->cycles;
    const t_McuSize limit = start + (t_McuSize) cycles;
    do
    {
        const t_McuSize c0 = cpu->cycles;
        // Live lines when a sampler is installed, else the latched cpu->lines.
        const t_Mc8 ln = cpu->linesFn ? cpu->linesFn(cpu->context) : cpu->lines;
        // One combined test: RUN state, no line active and nothing latched/pending (intAny packs
        // nmiPrev, nmiPending, intLatch and intActive) -> straight to the instruction.
        if (M6809_LIKELY(cpu->state == M6809_STATE_RUN) && M6809_LIKELY((ln | cpu->intAny) == 0))
            execOne(cpu);
        else
            stepSlow(cpu, ln);
        if (M6809_UNLIKELY(cpu->devDelayAny))       // either device timer armed (one 32-bit load)
            m6809DevTimers(cpu, cpu->cycles - c0);
    } while ((t_McsSize) (limit - cpu->cycles) > 0);  // wrap-safe slice bound (see M6502.c)
    return (t_McsSize) (cpu->cycles - start);
}
