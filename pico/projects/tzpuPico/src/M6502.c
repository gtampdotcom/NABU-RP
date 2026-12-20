/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6502.c
// Created:         July 2025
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

#include <stdint.h>
#include <stdbool.h>
#include <M6502.h>
#include "M6502Features.h"   // hot-path feature gates (PHYSICAL speed measurement).

// Core-1 hotpath rule: the interpreter must run from SRAM on the target - XIP stalls from Core 0's
// flash traffic both throttle throughput (measured: fetch rate pinned at ~277k/s with the bus only
// ~45% occupied) and once corrupted bus envelopes (the lost-write saga). Portable builds (sim)
// compile it as ordinary code.
#ifndef BUILD_SIM
#include <pico.h>
#define M6502_HOT(fn) __not_in_flash_func(fn)
#else
#define M6502_HOT(fn) fn
#endif
// Force-inline HOT helpers: they inline INTO m6502_run (itself RAM-resident), so the section
// wrapper is unnecessary; always_inline defeats GCC's "called from 30+ sites -> keep out of
// line" heuristic. Used for the hot indirect addressing modes and ADC/SBC.
#define M6502_HOTI static inline __attribute__((always_inline))

// NZ flag lookup (see SET_NZ in M6502.h). RAM-resident (.bss), filled once at reset.
unsigned char m6502_nzTable[256];
static void m6502_initNZ(void)
{
    for (int v = 0; v < 256; v++)
        m6502_nzTable[v] = (unsigned char) ((v & 0x80) | (v == 0 ? FLAG_Z : 0));
}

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


// Operand bytes each opcode FETCHES (via fetch8/fetch16/addr_*) IN THIS CORE - extracted
// mechanically from the dispatch switch (PIPELINE_REDESIGN.md 3.2: count addr_*/fetch8/fetch16
// per case). BRK and KIL are 0 here (this core bumps pc without a bus fetch). REGENERATE with the
// extraction script whenever the switch changes - never hand-edit.
#ifdef BUILD_SIM   // target builds stream operands via the fused calls; only the sim's
                   // issue-ahead path consults this table (the -Wunused fix, tidy pass).
static const uint8_t m6502OperandBytes[256] = {
    0, 1, 0, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2,
    2, 1, 0, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2,
    0, 1, 0, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2,
    0, 1, 0, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1, 2, 2, 2, 2,
    1, 1, 0, 1, 1, 1, 1, 1, 0, 2, 0, 2, 2, 2, 2, 2
};
#endif

// Fetch functions
#ifndef BUILD_SIM
uint8_t m6502FetchOperandFused(void *context, uint16_t address);  // M6502CPU.c - single direct
uint8_t m6502FetchOpcodeFused(void *context, uint16_t address);   // calls, no callback pairs.
uint16_t m6502FetchOperand16Fused(void *context, uint16_t address); // both abs bytes, one call.
#endif

M6502_HOTI t_Mc8 fetch8(t_M6502 *cpu)   // round 6: force-inlined (the RAM-section attribute
                                        // had silently blocked inlining - 115 call sites).
{
    t_Mc16 addr = cpu->pc++;
    if (cpu->prefetchLive)
    {
        cpu->prefetchLive = 0;   // operand STREAMED by the dispatch loop - in flight for this pc.
        return cpu->fetchCollect(cpu->context);
    }
    #ifndef BUILD_SIM
    if (cpu->fetchIssue)         // target bus present: fused operand path (issue+collect in one).
        return m6502FetchOperandFused(cpu->context, addr);
    #endif
    return cpu->fetch ? cpu->fetch(cpu->context, addr) : cpu->read(cpu->context, addr);
}

M6502_HOTI t_Mc16 fetch16(t_M6502 *cpu)  // round 6: force-inlined (76 call sites).
{
    #ifndef BUILD_SIM
    if (cpu->fetchIssue && !cpu->prefetchLive)   // target: both bytes in ONE fused call.
    {
        t_Mc16 a = cpu->pc;
        cpu->pc = (t_Mc16) (cpu->pc + 2u);
        return m6502FetchOperand16Fused(cpu->context, a);
    }
    #endif
    t_Mc8 low = fetch8(cpu);
    #ifdef BUILD_SIM
    if (cpu->fetchIssue && !cpu->prefetchLive)     // stream byte 3: it rides the bus during
    {                                              // byte 2's post-processing.
        cpu->fetchIssue(cpu->context, cpu->pc, 0);
        cpu->prefetchLive = 1;
    }
    #endif
    t_Mc8 high = fetch8(cpu);
    return low | (high << 8);
}

// Memory access. On the target the callbacks are known at build time - direct extern calls
// save the indirect-call overhead (~5-10 cycles) on every data access; the sim keeps the
// configurable function pointers.
#ifndef BUILD_SIM
uint8_t M6502CPU_readByte(void *context, uint16_t address);
void    M6502CPU_writeByte(void *context, uint16_t address, uint8_t value);
#endif

M6502_HOTI t_Mc8 mem_read(t_M6502 *cpu, t_Mc16 addr)   // round 7: the section attr blocked inlining
{
    #ifndef BUILD_SIM
    return M6502CPU_readByte(cpu->context, addr);
    #else
    return cpu->read(cpu->context, addr);
    #endif
}

M6502_HOTI void mem_write(t_M6502 *cpu, t_Mc16 addr, t_Mc8 val)
{
    #ifndef BUILD_SIM
    M6502CPU_writeByte(cpu->context, addr, val);
    #else
    cpu->write(cpu->context, addr, val);
    #endif
}

// Stack helpers
static void M6502_HOT(push8)(t_M6502 *cpu, t_Mc8 val)
{
    mem_write(cpu, 0x0100 + cpu->s--, val);
}

static t_Mc8 M6502_HOT(pull8)(t_M6502 *cpu)
{
    return mem_read(cpu, 0x0100 + ++cpu->s);
}

static void M6502_HOT(push16)(t_M6502 *cpu, t_Mc16 val)
{
    push8(cpu, val >> 8);
    push8(cpu, val & 0xFF);
}

static t_Mc16 M6502_HOT(pull16)(t_M6502 *cpu)
{
    t_Mc8 low = pull8(cpu);
    t_Mc8 high = pull8(cpu);
    return (high << 8) | low;
}

// Addressing modes helpers
M6502_HOTI t_Mc16 addr_zpg(t_M6502 *cpu)
{
    return fetch8(cpu);
}

M6502_HOTI t_Mc16 addr_zpgx(t_M6502 *cpu)
{
    return (addr_zpg(cpu) + cpu->x) & 0xFF;
}

M6502_HOTI t_Mc16 addr_zpgy(t_M6502 *cpu)
{
    return (addr_zpg(cpu) + cpu->y) & 0xFF;
}

M6502_HOTI t_Mc16 addr_abs(t_M6502 *cpu)
{
    return fetch16(cpu);
}

M6502_HOTI t_Mc16 addr_absx(t_M6502 *cpu, bool *pageCross)
{
    t_Mc16 base = addr_abs(cpu);
    t_Mc16 addr = base + cpu->x;
    if (pageCross) *pageCross = (addr & 0xFF00) != (base & 0xFF00);
    return addr;
}

M6502_HOTI t_Mc16 addr_absy(t_M6502 *cpu, bool *pageCross)
{
    t_Mc16 base = addr_abs(cpu);
    t_Mc16 addr = base + cpu->y;
    if (pageCross) *pageCross = (addr & 0xFF00) != (base & 0xFF00);
    return addr;
}

M6502_HOTI t_Mc16 addr_ind(t_M6502 *cpu)
{
    t_Mc16 ptr = fetch16(cpu);
    t_Mc8 low = mem_read(cpu, ptr);
    t_Mc8 high = mem_read(cpu, (ptr & 0xFF00) | ((ptr + 1) & 0xFF)); // 6502 bug: no page cross carry
    return low | (high << 8);
}

M6502_HOTI t_Mc16 addr_indx(t_M6502 *cpu)
{
    t_Mc16 ptr = (fetch8(cpu) + cpu->x) & 0xFF;
    t_Mc8 low = mem_read(cpu, ptr);
    t_Mc8 high = mem_read(cpu, (ptr + 1) & 0xFF);
    return low | (high << 8);
}

// CMOS (zp): zero-page indirect without indexing - the 65C02 column the NMOS decodes as JAM.
M6502_HOTI t_Mc16 addr_zpi(t_M6502 *cpu)
{
    t_Mc16 ptr = fetch8(cpu);
    t_Mc8 low = mem_read(cpu, ptr);
    t_Mc8 high = mem_read(cpu, (ptr + 1) & 0xFF);
    return low | (high << 8);
}

M6502_HOTI t_Mc16 addr_indy(t_M6502 *cpu, bool *pageCross)
{
    t_Mc16 ptr = fetch8(cpu);
    t_Mc8 low = mem_read(cpu, ptr);
    t_Mc8 high = mem_read(cpu, (ptr + 1) & 0xFF);
    t_Mc16 base = low | (high << 8);
    t_Mc16 addr = base + cpu->y;
    if (pageCross) *pageCross = (addr & 0xFF00) != (base & 0xFF00);
    return addr;
}

M6502_HOTI t_Mc16 addr_rel(t_M6502 *cpu)
{
    t_Mc8 offset = fetch8(cpu);
    return cpu->pc + (int8_t)offset;
}

// Instruction helpers
//
// ADC — NMOS 6502 semantics.
//
// Binary mode is straightforward. Decimal (BCD) mode on the NMOS part is not simply "binary then
// adjust": the flags are produced at different points of the internal sequence, which is why the
// low nibble fix-up (+6) and the high nibble fix-up (+0x60) are applied separately and N/V are
// sampled from the partially-adjusted high nibble while Z comes from the plain binary sum. This
// is the documented NMOS behaviour (Bruce Clark, "6502 Decimal Mode"); the 65C02 differs.
M6502_HOTI void adc(t_M6502 *cpu, t_Mc8 val)
{
    t_Mc16 binSum = (t_Mc16)cpu->a + val + GET_C;      // Plain binary result — Z is always taken from this.

    if (cpu->f & FLAG_D)
    {
        // BCD mode.
        t_Mc16 lo = (t_Mc16)(cpu->a & 0x0F) + (val & 0x0F) + GET_C;
        t_Mc16 hi = (t_Mc16)(cpu->a & 0xF0) + (val & 0xF0);

        // Z is derived from the binary sum, not from the decimal-adjusted result.
        if ((binSum & 0xFF) == 0) cpu->f |= FLAG_Z; else cpu->f &= ~FLAG_Z;

        // Low nibble fix-up. The carry out of the low digit lands in the high nibble accumulator.
        if (lo > 0x09)
        {
            hi += 0x10;
            lo += 0x06;
        }

        // N and V are sampled here, after the low-nibble fix-up but before the high-nibble one.
        if (hi & 0x80) cpu->f |= FLAG_N; else cpu->f &= ~FLAG_N;
        if (~(cpu->a ^ val) & (cpu->a ^ hi) & 0x80) cpu->f |= FLAG_V; else cpu->f &= ~FLAG_V;

        // High nibble fix-up, then carry out.
        if (hi > 0x90) hi += 0x60;
        SET_C(hi & 0xFF00);

        cpu->a = (t_Mc8)((hi & 0xF0) | (lo & 0x0F));
        if (cpu->cmos)
            SET_NZ(cpu->a);      // 65C02 fixes decimal N/Z: from the ADJUSTED result.
    }
    else
    {
        // Binary mode.
        bool c = binSum > 0xFF;
        bool v = ~(cpu->a ^ val) & (cpu->a ^ binSum) & 0x80;
        cpu->a = binSum & 0xFF;
        SET_NZ(cpu->a);
        SET_C(c);
        cpu->f = (cpu->f & ~FLAG_V) | (v ? FLAG_V : 0);
    }
}

// SBC — NMOS 6502 semantics.
//
// On the NMOS part every flag (N, V, Z, C) comes from the *binary* subtraction regardless of the
// D flag; only the value written back to A is decimal-adjusted. Note this cannot be expressed as
// adc(~val): that identity only holds in binary mode.
M6502_HOTI void sbc(t_M6502 *cpu, t_Mc8 val)
{
    t_Mc16 borrow = GET_C ? 0 : 1;
    int32_t diff = (int32_t)cpu->a - val - (int32_t)borrow;

    // Flags always come from the binary result.
    SET_NZ((t_Mc8)(diff & 0xFF));
    SET_C(!(diff & 0x100));
    cpu->f = (cpu->f & ~FLAG_V) | (((cpu->a ^ val) & (cpu->a ^ (t_Mc16)diff) & 0x80) ? FLAG_V : 0);

    if (cpu->f & FLAG_D)
    {
        // BCD mode — nibble-wise subtraction with -6 / -0x60 fix-ups.
        int32_t lo = (int32_t)(cpu->a & 0x0F) - (val & 0x0F) - (int32_t)borrow;
        if (lo & 0x10) lo = ((lo - 0x06) & 0x0F) - 0x10;
        lo += (int32_t)(cpu->a & 0xF0) - (val & 0xF0);
        if (lo & 0x100) lo -= 0x60;
        cpu->a = (t_Mc8)(lo & 0xFF);
        if (cpu->cmos)
            SET_NZ(cpu->a);      // 65C02 fixes decimal N/Z: from the ADJUSTED result.
    }
    else
    {
        cpu->a = (t_Mc8)(diff & 0xFF);
    }
}

static void M6502_HOT(and_)(t_M6502 *cpu, t_Mc8 val)
{
    cpu->a &= val;
    SET_NZ(cpu->a);
}

static void M6502_HOT(eor)(t_M6502 *cpu, t_Mc8 val)
{
    cpu->a ^= val;
    SET_NZ(cpu->a);
}

static void M6502_HOT(ora)(t_M6502 *cpu, t_Mc8 val)
{
    cpu->a |= val;
    SET_NZ(cpu->a);
}

static void M6502_HOT(bit)(t_M6502 *cpu, t_Mc8 val)
{
    t_Mc8 res = cpu->a & val;
    cpu->f = (cpu->f & ~ (FLAG_N | FLAG_V | FLAG_Z)) | (val & (FLAG_N | FLAG_V)) | ((res == 0) ? FLAG_Z : 0);
}

static void M6502_HOT(cmp)(t_M6502 *cpu, t_Mc8 reg, t_Mc8 val)
{
    t_Mc16 diff = reg - val;
    SET_NZ(diff & 0xFF);
    SET_C(!(diff & 0x100));
}

static void M6502_HOT(inc_mem)(t_M6502 *cpu, t_Mc16 addr)
{
    t_Mc8 val = mem_read(cpu, addr) + 1;
    mem_write(cpu, addr, val);
    SET_NZ(val);
}

static void M6502_HOT(dec_mem)(t_M6502 *cpu, t_Mc16 addr)
{
    t_Mc8 val = mem_read(cpu, addr) - 1;
    mem_write(cpu, addr, val);
    SET_NZ(val);
}

static void M6502_HOT(asl_mem)(t_M6502 *cpu, t_Mc16 addr)
{
    t_Mc8 val = mem_read(cpu, addr);
    bool c = val & 0x80;
    val <<= 1;
    mem_write(cpu, addr, val);
    SET_NZ(val);
    SET_C(c);
}

static void M6502_HOT(asl_a)(t_M6502 *cpu)
{
    bool c = cpu->a & 0x80;
    cpu->a <<= 1;
    SET_NZ(cpu->a);
    SET_C(c);
}

static void M6502_HOT(lsr_mem)(t_M6502 *cpu, t_Mc16 addr)
{
    t_Mc8 val = mem_read(cpu, addr);
    bool c = val & 0x01;
    val >>= 1;
    mem_write(cpu, addr, val);
    SET_NZ(val);
    SET_C(c);
}

static void M6502_HOT(lsr_a)(t_M6502 *cpu)
{
    bool c = cpu->a & 0x01;
    cpu->a >>= 1;
    SET_NZ(cpu->a);
    SET_C(c);
}

static void M6502_HOT(rol_mem)(t_M6502 *cpu, t_Mc16 addr)
{
    t_Mc8 val = mem_read(cpu, addr);
    bool c = val & 0x80;
    val = (val << 1) | GET_C;
    mem_write(cpu, addr, val);
    SET_NZ(val);
    SET_C(c);
}

static void M6502_HOT(rol_a)(t_M6502 *cpu)
{
    bool c = cpu->a & 0x80;
    cpu->a = (cpu->a << 1) | GET_C;
    SET_NZ(cpu->a);
    SET_C(c);
}

static void M6502_HOT(ror_mem)(t_M6502 *cpu, t_Mc16 addr)
{
    t_Mc8 val = mem_read(cpu, addr);
    bool c = val & 0x01;
    val = (val >> 1) | (GET_C << 7);
    mem_write(cpu, addr, val);
    SET_NZ(val);
    SET_C(c);
}

static void M6502_HOT(ror_a)(t_M6502 *cpu)
{
    bool c = cpu->a & 0x01;
    cpu->a = (cpu->a >> 1) | (GET_C << 7);
    SET_NZ(cpu->a);
    SET_C(c);
}

// Undocumented instructions
static void M6502_HOT(slo)(t_M6502 *cpu, t_Mc16 addr)
{ // ASL + ORA
    asl_mem(cpu, addr);
    t_Mc8 val = mem_read(cpu, addr);
    ora(cpu, val);
}

static void M6502_HOT(rla)(t_M6502 *cpu, t_Mc16 addr)
{ // ROL + AND
    rol_mem(cpu, addr);
    t_Mc8 val = mem_read(cpu, addr);
    and_(cpu, val);
}

static void M6502_HOT(sre)(t_M6502 *cpu, t_Mc16 addr)
{ // LSR + EOR
    lsr_mem(cpu, addr);
    t_Mc8 val = mem_read(cpu, addr);
    eor(cpu, val);
}

static void M6502_HOT(rra)(t_M6502 *cpu, t_Mc16 addr)
{ // ROR + ADC
    ror_mem(cpu, addr);
    t_Mc8 val = mem_read(cpu, addr);
    adc(cpu, val);
}

static void M6502_HOT(sax)(t_M6502 *cpu, t_Mc16 addr)
{ // Store A & X
    t_Mc8 val = cpu->a & cpu->x;
    mem_write(cpu, addr, val);
}

static void M6502_HOT(lax)(t_M6502 *cpu, t_Mc16 addr)
{ // Load A and X
    t_Mc8 val = mem_read(cpu, addr);
    cpu->a = val;
    cpu->x = val;
    SET_NZ(val);
}

static void M6502_HOT(dcp)(t_M6502 *cpu, t_Mc16 addr)
{ // DEC + CMP
    dec_mem(cpu, addr);
    t_Mc8 val = mem_read(cpu, addr);
    cmp(cpu, cpu->a, val);
}

static void M6502_HOT(isc)(t_M6502 *cpu, t_Mc16 addr)
{ // INC + SBC
    inc_mem(cpu, addr);
    t_Mc8 val = mem_read(cpu, addr);
    sbc(cpu, val);
}

static void M6502_HOT(anc)(t_M6502 *cpu, t_Mc8 val)
{ // AND + set C if N
    and_(cpu, val);
    SET_C(cpu->f & FLAG_N);
}

static void M6502_HOT(alr)(t_M6502 *cpu, t_Mc8 val)
{ // AND + LSR
    and_(cpu, val);
    lsr_a(cpu);
}

static void M6502_HOT(arr)(t_M6502 *cpu, t_Mc8 val)
{ // AND + ROR, with BCD quirks
    and_(cpu, val);
    ror_a(cpu);   // Rotates the old C in at bit 7; C is then overwritten from bit 6 below.
    bool bit5 = cpu->a & 0x20;
    bool bit6 = cpu->a & 0x40;
    if (bit6) cpu->f |= FLAG_C; else cpu->f &= ~FLAG_C;
    cpu->f = (cpu->f & ~FLAG_V) | ((bit5 != bit6) ? FLAG_V : 0);
}

static void M6502_HOT(xaa)(t_M6502 *cpu, t_Mc8 val)
{ // Unstable, approximate as A = X & val
    cpu->a = cpu->x & val;
    SET_NZ(cpu->a);
}

static void M6502_HOT(ahx)(t_M6502 *cpu, t_Mc16 addr)
{ // Unstable, A & X & (addr>>8 +1)
    t_Mc8 high = (addr >> 8) + 1;
    t_Mc8 val = cpu->a & cpu->x & high;
    mem_write(cpu, addr, val);
}

static void M6502_HOT(tas)(t_M6502 *cpu, t_Mc16 addr)
{ // Unstable, S = A & X, mem = S & (addr>>8 +1)
    cpu->s = cpu->a & cpu->x;
    t_Mc8 high = (addr >> 8) + 1;
    t_Mc8 val = cpu->s & high;
    mem_write(cpu, addr, val);
}

static void M6502_HOT(shy)(t_M6502 *cpu, t_Mc16 addr)
{ // Y & (addr>>8 +1) to mem, unstable
    t_Mc8 high = (addr >> 8) + 1;
    t_Mc8 val = cpu->y & high;
    mem_write(cpu, addr, val);
}

static void M6502_HOT(shx)(t_M6502 *cpu, t_Mc16 addr)
{ // X & (addr>>8 +1) to mem, unstable
    t_Mc8 high = (addr >> 8) + 1;
    t_Mc8 val = cpu->x & high;
    mem_write(cpu, addr, val);
}

static void M6502_HOT(las)(t_M6502 *cpu, t_Mc16 addr)
{ // mem & S to A, X, S
    t_Mc8 val = mem_read(cpu, addr) & cpu->s;
    cpu->a = val;
    cpu->x = val;
    cpu->s = val;
    SET_NZ(val);
}

static void M6502_HOT(kil)(t_M6502 *cpu)
{ // Undocumented halt
    cpu->halted = 1;
    if (cpu->halt) cpu->halt(cpu->context, 1);
    cpu->pc--; // Jam, repeat opcode
}

// Reset
void m6502_reset(t_M6502 *cpu)
{
    m6502_initNZ();          // (re)build the NZ table - RAM-resident, idempotent.
    cpu->a = 0;
    cpu->x = 0;
    cpu->y = 0;
    // The reset sequence performs three "fake" stack pushes (reads, R/W stays high), so S ends up
    // three lower than it started. From an indeterminate power-on value real parts settle on 0xFD,
    // which is what software that inspects S after reset expects.
    cpu->s = 0xFD;
    cpu->f = FLAG_U | FLAG_I;
    cpu->pc = mem_read(cpu, 0xFFFC) | (mem_read(cpu, 0xFFFD) << 8);
    cpu->irqLevel = 0;
    cpu->nmiEdge = 0;
    cpu->devDelay = 0;
    cpu->devDelay2 = 0;
    cpu->halted = 0;
    cpu->cycles = 0;
}

void m6502_power(t_M6502 *cpu, bool state)
{
    if (state) m6502_reset(cpu);
    else
    {
        // Power off, reset state
        cpu->pc = 0;
        cpu->halted = 1;
    }
}

// Interrupt functions
void m6502_nmi(t_M6502 *cpu)
{
    cpu->nmiEdge = 1; // Set edge for processing in run
    cpu->nmi(cpu->context);
}

t_McsSize m6502_interrupt(t_M6502 *cpu, t_Mc8 data)
{
    (void)data; // Unused, 6502 IRQ no data
    cpu->irqLevel = 1; // Set high
    cpu->irq(cpu->context);
    return 0;
}

// CMOS (65C02/65C12) opcode overlay. Returns the instruction's cycle count when it handled the
// opcode, 0 to fall through to the shared NMOS dispatch. Covers: the (zp) column, the new CMOS
// instructions, the fixed JMP (abs), and the NMOS-undocumented space (defined NOPs on CMOS -
// nothing jams; the 65SC12 lacks the Rockwell bit ops, so those columns are NOPs too).
static t_McuSize M6502_HOT(m6502CmosOp)(t_M6502 *cpu, t_Mc8 opcode)
{
    t_Mc16 addr;
    t_Mc8  val;
    bool   pageCross = false;

    switch (opcode)
    {
        // ---- (zp) addressing: ORA AND EOR ADC STA LDA CMP SBC ----
        case 0x12: ora(cpu, mem_read(cpu, addr_zpi(cpu))); return (5);
        case 0x32: and_(cpu, mem_read(cpu, addr_zpi(cpu))); return (5);
        case 0x52: eor(cpu, mem_read(cpu, addr_zpi(cpu))); return (5);
        case 0x72: adc(cpu, mem_read(cpu, addr_zpi(cpu))); return (5);
        case 0x92: mem_write(cpu, addr_zpi(cpu), cpu->a);  return (5);
        case 0xB2: cpu->a = mem_read(cpu, addr_zpi(cpu)); SET_NZ(cpu->a); return (5);
        case 0xD2: cmp(cpu, cpu->a, mem_read(cpu, addr_zpi(cpu))); return (5);
        case 0xF2: sbc(cpu, mem_read(cpu, addr_zpi(cpu))); return (5);
        // ---- stack ops ----
        case 0x5A: push8(cpu, cpu->y); return (3);                       // PHY
        case 0x7A: cpu->y = pull8(cpu); SET_NZ(cpu->y); return (4);      // PLY
        case 0xDA: push8(cpu, cpu->x); return (3);                       // PHX
        case 0xFA: cpu->x = pull8(cpu); SET_NZ(cpu->x); return (4);      // PLX
        // ---- INC/DEC A ----
        case 0x1A: cpu->a++; SET_NZ(cpu->a); return (2);
        case 0x3A: cpu->a--; SET_NZ(cpu->a); return (2);
        // ---- STZ ----
        case 0x64: mem_write(cpu, addr_zpg(cpu),  0); return (3);
        case 0x74: mem_write(cpu, addr_zpgx(cpu), 0); return (4);
        case 0x9C: mem_write(cpu, addr_abs(cpu),  0); return (4);
        case 0x9E: mem_write(cpu, addr_absx(cpu, NULL), 0); return (5);
        // ---- TSB / TRB: Z from A&M; memory |= A / &= ~A ----
        case 0x04: case 0x0C: case 0x14: case 0x1C:
        {
            addr = (opcode & 0x08) ? addr_abs(cpu) : addr_zpg(cpu);
            val  = mem_read(cpu, addr);
            if (val & cpu->a) cpu->f &= ~FLAG_Z; else cpu->f |= FLAG_Z;
            mem_write(cpu, addr, (opcode & 0x10) ? (t_Mc8)(val & ~cpu->a)   // TRB
                                                 : (t_Mc8)(val |  cpu->a)); // TSB
            return ((opcode & 0x08) ? 6 : 5);
        }
        // ---- BIT variants ----
        case 0x34: val = mem_read(cpu, addr_zpgx(cpu)); goto cmosBitFull;
        case 0x3C: val = mem_read(cpu, addr_absx(cpu, &pageCross));
cmosBitFull:
            if (cpu->a & val) cpu->f &= ~FLAG_Z; else cpu->f |= FLAG_Z;
            cpu->f = (cpu->f & ~(FLAG_N | FLAG_V)) | (val & (FLAG_N | FLAG_V));
            return ((opcode == 0x34) ? 4 : (pageCross ? 5 : 4));
        case 0x89:                                       // BIT # - Z ONLY, N/V untouched.
            val = fetch8(cpu);
            if (cpu->a & val) cpu->f &= ~FLAG_Z; else cpu->f |= FLAG_Z;
            return (2);
        // ---- branches / jumps ----
        case 0x80:                                       // BRA - always taken.
            addr = addr_rel(cpu);
            pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
            cpu->pc = addr;
            return (pageCross ? 4 : 3);
        case 0x6C:                                       // JMP (abs) - page-wrap bug FIXED.
        {
            t_Mc16 ptr = fetch16(cpu);
            cpu->pc = mem_read(cpu, ptr) | (mem_read(cpu, (t_Mc16)(ptr + 1)) << 8);
            return (6);
        }
        case 0x7C:                                       // JMP (abs,X)
        {
            t_Mc16 ptr = (t_Mc16)(fetch16(cpu) + cpu->x);
            cpu->pc = mem_read(cpu, ptr) | (mem_read(cpu, (t_Mc16)(ptr + 1)) << 8);
            return (6);
        }
        // ---- former KIL column ($x2 immediates): defined 2-byte NOPs ----
        case 0x02: case 0x22: case 0x42: case 0x62:
            (void) fetch8(cpu);
            return (2);
        default:
            break;
    }
    // NMOS-undocumented columns are defined NOPs on CMOS: $x3/$x7/$xB/$xF one-byte one-cycle.
    // Everything else is shared with the NMOS core - fall through to the main dispatch.
    switch (opcode & 0x0F)
    {
        case 0x03: case 0x07: case 0x0B: case 0x0F:
            return (1);
        default:
            return (0);
    }
}

// The opcodes m6502CmosOp handles (its case labels + the $x3/$x7/$xB/$xF defined-NOP columns),
// generated from the function: every other opcode skips the out-of-line call - before this, every
// instruction on a CMOS persona (the BBC Master) paid a call + switch just to be told "not mine".
// Keep in step with m6502CmosOp (it may still return 0 for one of these; the call stays correct).
#if M6502_FEAT_CMOS
static uint32_t s_cmosOps[8] = {   // NOT const: read every instruction, so it lives in SRAM, not flash (XIP).
    0x9C9C989Cu, 0x9C9C888Cu, 0x8C8C888Cu, 0x9C9C989Cu, 0xD88C8A89u, 0x888C8888u, 0x8C8C8888u, 0x8C8C8888u };
#endif

// Main run function
// Retire counters (B0 scoreboard): instructions retired + emulated 6502 cycles. Read/reset by
// the harness (dbgsh `cpustat`) to report instr/s and the speed ratio vs the real host clock.
volatile uint32_t g_m6502InstrCount = 0;
volatile uint32_t g_m6502CycleCount = 0;

t_McsSize M6502_HOT(m6502_run)(t_M6502 *cpu, t_McsSize cycles)
{
    if (cycles < 0) return 0;
    t_McuSize startCycles = cpu->cycles;
    #if M6502_FEAT_CMOS
    const t_Mc8 cmos = cpu->cmos;   // fixed for the slice: read once, not per instruction (memory
                                    // writes through cpu-> would otherwise force a reload each time).
    #endif
    uint32_t  sliceInstr = 0;        // retire counters accumulated locally, flushed once at return
                                     // (was two volatile RMWs PER instruction).
    cpu->cycleLimit = cpu->cycles + (t_McuSize)cycles;
    cpu->prefetchLive = 0;   // never trust prefetch state across run slices.
    // WRAP-SAFE slice bound (the 42-minute freeze, 2026-09-23): cycles is 32-bit and wraps
    // after ~4.29G emulated cycles (~42min at 2MHz). An absolute '<' dies at the wrap - the
    // limit overflows to a small value, the loop exits instantly on every slice, and the
    // emulation freezes while the machine keeps clocking. Sequence-number arithmetic (unsigned
    // subtract, signed compare) is wrap-immune; slices are tiny relative to 2^31 so the delta
    // is always well-defined.
    while ((t_McsSize)(cpu->cycleLimit - cpu->cycles) > 0 && !cpu->halted)
    {
        // Handle NMI (edge triggered)
        if (cpu->nmiEdge)
        {
            if (cpu->prefetchLive)                    // drain: the real chip's discarded dummy
            {                                         // fetch on interrupt entry.
                cpu->fetchCollect(cpu->context);
                cpu->prefetchLive = 0;
            }
            cpu->nmiEdge = 0;
            push16(cpu, cpu->pc);
            push8(cpu, cpu->f | FLAG_U);
            cpu->f &= ~FLAG_D;
            cpu->f |= FLAG_I;
            cpu->pc = mem_read(cpu, 0xFFFA) | (mem_read(cpu, 0xFFFB) << 8);
            cpu->cycles += 7;
            continue;
        }
        // Handle IRQ (level triggered). Sample the LIVE line when a sampler is installed - per
        // instruction, like real silicon - falling back to the latched irqLevel otherwise.
        #ifndef BUILD_SIM
        // Direct read of the per-instruction irq snapshot (see SERVICE_REQUESTS) - saves the
        // indirect irqLine call (~10-15 cycles) every instruction. Sim keeps the callback.
        extern volatile uint32_t g_irqFlagsCache;
            #if M6502_FEAT_SOFTIRQ
        extern volatile uint8_t  g_m6502SoftIrq[4];   // [0] virtual line, [1] device net, [2] bus devices: one 32-bit load.
        if ((((g_irqFlagsCache >> 5) & 1u) | *(volatile uint32_t *) g_m6502SoftIrq) && !(cpu->f & FLAG_I))
            #else
        if (((g_irqFlagsCache >> 5) & 1u) && !(cpu->f & FLAG_I))
            #endif
        #else
        extern volatile uint8_t  g_m6502SoftIrq[4];
        if (((cpu->irqLine ? cpu->irqLine(cpu->context) : cpu->irqLevel) | g_m6502SoftIrq[1] | g_m6502SoftIrq[2]) && !(cpu->f & FLAG_I))
        #endif
        {
            if (cpu->prefetchLive)                    // drain - see the NMI path.
            {
                cpu->fetchCollect(cpu->context);
                cpu->prefetchLive = 0;
            }
            push16(cpu, cpu->pc);
            push8(cpu, cpu->f | FLAG_U);
            cpu->f &= ~FLAG_D;
            cpu->f |= FLAG_I;
            cpu->pc = mem_read(cpu, 0xFFFE) | (mem_read(cpu, 0xFFFF) << 8);
            cpu->cycles += 7;
            cpu->irqLevel = 0; // Assume acknowledged, user can set again if needed
            continue;
        }
        // Fetch opcode
        t_Mc16 opcAddr = cpu->pc;
        t_Mc8 opcode;
        if (cpu->prefetchLive)
        {
            opcode = cpu->fetchCollect(cpu->context);  // issued for this pc at the end of the
            cpu->prefetchLive = 0;                     // previous instruction (pipelined fetch).
        }
        #ifndef BUILD_SIM
        else if (cpu->fetchIssue)
            opcode = m6502FetchOpcodeFused(cpu->context, opcAddr);   // fused single call.
        #endif
        else
            opcode = cpu->fetchOpcode ? cpu->fetchOpcode(cpu->context, opcAddr) : cpu->read(cpu->context, opcAddr);
        cpu->pc++;
        // OPERAND STREAMING (Phase 3): put the first operand byte on the bus NOW - it fetches
        // during the dispatch jump and the addressing-helper C; fetch8 collects it.
        #ifdef BUILD_SIM
        if (cpu->fetchIssue && m6502OperandBytes[opcode])
        {
            cpu->fetchIssue(cpu->context, cpu->pc, 0);
            cpu->prefetchLive = 1;
        }
        #endif
        t_McuSize instrCycles = 0;
        bool pageCross = false;
        t_Mc16 addr = 0;
        t_Mc8 val = 0;

        // CMOS OVERLAY (65C02/65C12 - the BBC Master's MOS 3.x is CMOS code): divergent opcodes
        // are handled out-of-line and the NMOS switch below never sees them; a zero return falls
        // through to the shared NMOS dispatch, so the NMOS hot path pays one predictable branch.
        #if M6502_FEAT_CMOS
        if (cmos && ((s_cmosOps[opcode >> 5] >> (opcode & 31u)) & 1u))
        {
            instrCycles = m6502CmosOp(cpu, opcode);
            if (instrCycles)
                goto cmosRetired;
        }
        #endif

        switch (opcode)
        {
            case 0x00: // BRK imp
                cpu->pc++;
                push16(cpu, cpu->pc);
                push8(cpu, cpu->f | FLAG_B | FLAG_U);
                cpu->f |= FLAG_I;
                cpu->pc = mem_read(cpu, 0xFFFE) | (mem_read(cpu, 0xFFFF) << 8);
                instrCycles = 7;
                break;
            case 0x01: // ORA (zpg,x)
                addr = addr_indx(cpu);
                val = mem_read(cpu, addr);
                ora(cpu, val);
                instrCycles = 6;
                break;
            case 0x02: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x03: // *SLO (zpg,x)
                addr = addr_indx(cpu);
                slo(cpu, addr);
                instrCycles = 8;
                break;
            case 0x04: // *NOP zpg
                addr = addr_zpg(cpu);
                instrCycles = 3;
                break;
            case 0x05: // ORA zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                ora(cpu, val);
                instrCycles = 3;
                break;
            case 0x06: // ASL zpg
                addr = addr_zpg(cpu);
                asl_mem(cpu, addr);
                instrCycles = 5;
                break;
            case 0x07: // *SLO zpg
                addr = addr_zpg(cpu);
                slo(cpu, addr);
                instrCycles = 5;
                break;
            case 0x08: // PHP imp
                push8(cpu, cpu->f | FLAG_U | FLAG_B);
                instrCycles = 3;
                break;
            case 0x09: // ORA #
                val = fetch8(cpu);
                ora(cpu, val);
                instrCycles = 2;
                break;
            case 0x0A: // ASL A
                asl_a(cpu);
                instrCycles = 2;
                break;
            case 0x0B: // *ANC #
                val = fetch8(cpu);
                anc(cpu, val);
                instrCycles = 2;
                break;
            case 0x0C: // *NOP abs
                addr = addr_abs(cpu);
                instrCycles = 4;
                break;
            case 0x0D: // ORA abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                ora(cpu, val);
                instrCycles = 4;
                break;
            case 0x0E: // ASL abs
                addr = addr_abs(cpu);
                asl_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x0F: // *SLO abs
                addr = addr_abs(cpu);
                slo(cpu, addr);
                instrCycles = 6;
                break;
            case 0x10: // BPL rel
                addr = addr_rel(cpu);
                if (!(cpu->f & FLAG_N))
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0x11: // ORA (zpg),y
                addr = addr_indy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                ora(cpu, val);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0x12: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x13: // *SLO (zpg),y
                addr = addr_indy(cpu, NULL);
                slo(cpu, addr);
                instrCycles = 8;
                break;
            case 0x14: // *NOP zpg,x
                addr = addr_zpgx(cpu);
                instrCycles = 4;
                break;
            case 0x15: // ORA zpg,x
                addr = addr_zpgx(cpu);
                val = mem_read(cpu, addr);
                ora(cpu, val);
                instrCycles = 4;
                break;
            case 0x16: // ASL zpg,x
                addr = addr_zpgx(cpu);
                asl_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x17: // *SLO zpg,x
                addr = addr_zpgx(cpu);
                slo(cpu, addr);
                instrCycles = 6;
                break;
            case 0x18: // CLC imp
                cpu->f &= ~FLAG_C;
                instrCycles = 2;
                break;
            case 0x19: // ORA abs,y
                addr = addr_absy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                ora(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x1A: // *NOP imp
                instrCycles = 2;
                break;
            case 0x1B: // *SLO abs,y
                addr = addr_absy(cpu, NULL);
                slo(cpu, addr);
                instrCycles = 7;
                break;
            case 0x1C: // *NOP abs,x
                addr = addr_absx(cpu, &pageCross);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x1D: // ORA abs,x
                addr = addr_absx(cpu, &pageCross);
                val = mem_read(cpu, addr);
                ora(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x1E: // ASL abs,x
                addr = addr_absx(cpu, NULL);
                asl_mem(cpu, addr);
                instrCycles = 7;
                break;
            case 0x1F: // *SLO abs,x
                addr = addr_absx(cpu, NULL);
                slo(cpu, addr);
                instrCycles = 7;
                break;
            case 0x20: // JSR abs
                addr = addr_abs(cpu);
                push16(cpu, cpu->pc - 1);
                cpu->pc = addr;
                instrCycles = 6;
                break;
            case 0x21: // AND (zpg,x)
                addr = addr_indx(cpu);
                val = mem_read(cpu, addr);
                and_(cpu, val);
                instrCycles = 6;
                break;
            case 0x22: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x23: // *RLA (zpg,x)
                addr = addr_indx(cpu);
                rla(cpu, addr);
                instrCycles = 8;
                break;
            case 0x24: // BIT zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                bit(cpu, val);
                instrCycles = 3;
                break;
            case 0x25: // AND zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                and_(cpu, val);
                instrCycles = 3;
                break;
            case 0x26: // ROL zpg
                addr = addr_zpg(cpu);
                rol_mem(cpu, addr);
                instrCycles = 5;
                break;
            case 0x27: // *RLA zpg
                addr = addr_zpg(cpu);
                rla(cpu, addr);
                instrCycles = 5;
                break;
            case 0x28: // PLP imp
                cpu->f = pull8(cpu) & ~FLAG_U & ~FLAG_B; // Ignore B, U always 0 here?
                instrCycles = 4;
                break;
            case 0x29: // AND #
                val = fetch8(cpu);
                and_(cpu, val);
                instrCycles = 2;
                break;
            case 0x2A: // ROL A
                rol_a(cpu);
                instrCycles = 2;
                break;
            case 0x2B: // *ANC #
                val = fetch8(cpu);
                anc(cpu, val);
                instrCycles = 2;
                break;
            case 0x2C: // BIT abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                bit(cpu, val);
                instrCycles = 4;
                break;
            case 0x2D: // AND abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                and_(cpu, val);
                instrCycles = 4;
                break;
            case 0x2E: // ROL abs
                addr = addr_abs(cpu);
                rol_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x2F: // *RLA abs
                addr = addr_abs(cpu);
                rla(cpu, addr);
                instrCycles = 6;
                break;
            case 0x30: // BMI rel
                addr = addr_rel(cpu);
                if (cpu->f & FLAG_N)
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0x31: // AND (zpg),y
                addr = addr_indy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                and_(cpu, val);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0x32: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x33: // *RLA (zpg),y
                addr = addr_indy(cpu, NULL);
                rla(cpu, addr);
                instrCycles = 8;
                break;
            case 0x34: // *NOP zpg,x
                addr = addr_zpgx(cpu);
                instrCycles = 4;
                break;
            case 0x35: // AND zpg,x
                addr = addr_zpgx(cpu);
                val = mem_read(cpu, addr);
                and_(cpu, val);
                instrCycles = 4;
                break;
            case 0x36: // ROL zpg,x
                addr = addr_zpgx(cpu);
                rol_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x37: // *RLA zpg,x
                addr = addr_zpgx(cpu);
                rla(cpu, addr);
                instrCycles = 6;
                break;
            case 0x38: // SEC imp
                cpu->f |= FLAG_C;
                instrCycles = 2;
                break;
            case 0x39: // AND abs,y
                addr = addr_absy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                and_(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x3A: // *NOP imp
                instrCycles = 2;
                break;
            case 0x3B: // *RLA abs,y
                addr = addr_absy(cpu, NULL);
                rla(cpu, addr);
                instrCycles = 7;
                break;
            case 0x3C: // *NOP abs,x
                addr = addr_absx(cpu, &pageCross);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x3D: // AND abs,x
                addr = addr_absx(cpu, &pageCross);
                val = mem_read(cpu, addr);
                and_(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x3E: // ROL abs,x
                addr = addr_absx(cpu, NULL);
                rol_mem(cpu, addr);
                instrCycles = 7;
                break;
            case 0x3F: // *RLA abs,x
                addr = addr_absx(cpu, NULL);
                rla(cpu, addr);
                instrCycles = 7;
                break;
            case 0x40: // RTI imp
                cpu->f = pull8(cpu) & ~FLAG_B & ~FLAG_U;
                cpu->pc = pull16(cpu);
                instrCycles = 6;
                break;
            case 0x41: // EOR (zpg,x)
                addr = addr_indx(cpu);
                val = mem_read(cpu, addr);
                eor(cpu, val);
                instrCycles = 6;
                break;
            case 0x42: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x43: // *SRE (zpg,x)
                addr = addr_indx(cpu);
                sre(cpu, addr);
                instrCycles = 8;
                break;
            case 0x44: // *NOP zpg
                addr = addr_zpg(cpu);
                instrCycles = 3;
                break;
            case 0x45: // EOR zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                eor(cpu, val);
                instrCycles = 3;
                break;
            case 0x46: // LSR zpg
                addr = addr_zpg(cpu);
                lsr_mem(cpu, addr);
                instrCycles = 5;
                break;
            case 0x47: // *SRE zpg
                addr = addr_zpg(cpu);
                sre(cpu, addr);
                instrCycles = 5;
                break;
            case 0x48: // PHA imp
                push8(cpu, cpu->a);
                instrCycles = 3;
                break;
            case 0x49: // EOR #
                val = fetch8(cpu);
                eor(cpu, val);
                instrCycles = 2;
                break;
            case 0x4A: // LSR A
                lsr_a(cpu);
                instrCycles = 2;
                break;
            case 0x4B: // *ALR #
                val = fetch8(cpu);
                alr(cpu, val);
                instrCycles = 2;
                break;
            case 0x4C: // JMP abs
                addr = addr_abs(cpu);
                cpu->pc = addr;
                instrCycles = 3;
                break;
            case 0x4D: // EOR abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                eor(cpu, val);
                instrCycles = 4;
                break;
            case 0x4E: // LSR abs
                addr = addr_abs(cpu);
                lsr_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x4F: // *SRE abs
                addr = addr_abs(cpu);
                sre(cpu, addr);
                instrCycles = 6;
                break;
            case 0x50: // BVC rel
                addr = addr_rel(cpu);
                if (!(cpu->f & FLAG_V))
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0x51: // EOR (zpg),y
                addr = addr_indy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                eor(cpu, val);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0x52: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x53: // *SRE (zpg),y
                addr = addr_indy(cpu, NULL);
                sre(cpu, addr);
                instrCycles = 8;
                break;
            case 0x54: // *NOP zpg,x
                addr = addr_zpgx(cpu);
                instrCycles = 4;
                break;
            case 0x55: // EOR zpg,x
                addr = addr_zpgx(cpu);
                val = mem_read(cpu, addr);
                eor(cpu, val);
                instrCycles = 4;
                break;
            case 0x56: // LSR zpg,x
                addr = addr_zpgx(cpu);
                lsr_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x57: // *SRE zpg,x
                addr = addr_zpgx(cpu);
                sre(cpu, addr);
                instrCycles = 6;
                break;
            case 0x58: // CLI imp
                cpu->f &= ~FLAG_I;
                instrCycles = 2;
                break;
            case 0x59: // EOR abs,y
                addr = addr_absy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                eor(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x5A: // *NOP imp
                instrCycles = 2;
                break;
            case 0x5B: // *SRE abs,y
                addr = addr_absy(cpu, NULL);
                sre(cpu, addr);
                instrCycles = 7;
                break;
            case 0x5C: // *NOP abs,x
                addr = addr_absx(cpu, &pageCross);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x5D: // EOR abs,x
                addr = addr_absx(cpu, &pageCross);
                val = mem_read(cpu, addr);
                eor(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x5E: // LSR abs,x
                addr = addr_absx(cpu, NULL);
                lsr_mem(cpu, addr);
                instrCycles = 7;
                break;
            case 0x5F: // *SRE abs,x
                addr = addr_absx(cpu, NULL);
                sre(cpu, addr);
                instrCycles = 7;
                break;
            case 0x60: // RTS imp
                cpu->pc = pull16(cpu) + 1;
                instrCycles = 6;
                break;
            case 0x61: // ADC (zpg,x)
                addr = addr_indx(cpu);
                val = mem_read(cpu, addr);
                adc(cpu, val);
                instrCycles = 6;
                break;
            case 0x62: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x63: // *RRA (zpg,x)
                addr = addr_indx(cpu);
                rra(cpu, addr);
                instrCycles = 8;
                break;
            case 0x64: // *NOP zpg
                addr = addr_zpg(cpu);
                instrCycles = 3;
                break;
            case 0x65: // ADC zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                adc(cpu, val);
                instrCycles = 3;
                break;
            case 0x66: // ROR zpg
                addr = addr_zpg(cpu);
                ror_mem(cpu, addr);
                instrCycles = 5;
                break;
            case 0x67: // *RRA zpg
                addr = addr_zpg(cpu);
                rra(cpu, addr);
                instrCycles = 5;
                break;
            case 0x68: // PLA imp
                cpu->a = pull8(cpu);
                SET_NZ(cpu->a);
                instrCycles = 4;
                break;
            case 0x69: // ADC #
                val = fetch8(cpu);
                adc(cpu, val);
                instrCycles = 2;
                break;
            case 0x6A: // ROR A
                ror_a(cpu);
                instrCycles = 2;
                break;
            case 0x6B: // *ARR #
                val = fetch8(cpu);
                arr(cpu, val);
                instrCycles = 2;
                break;
            case 0x6C: // JMP ind
                addr = addr_ind(cpu);
                cpu->pc = addr;
                instrCycles = 5;
                break;
            case 0x6D: // ADC abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                adc(cpu, val);
                instrCycles = 4;
                break;
            case 0x6E: // ROR abs
                addr = addr_abs(cpu);
                ror_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x6F: // *RRA abs
                addr = addr_abs(cpu);
                rra(cpu, addr);
                instrCycles = 6;
                break;
            case 0x70: // BVS rel
                addr = addr_rel(cpu);
                if (cpu->f & FLAG_V)
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0x71: // ADC (zpg),y
                addr = addr_indy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                adc(cpu, val);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0x72: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x73: // *RRA (zpg),y
                addr = addr_indy(cpu, NULL);
                rra(cpu, addr);
                instrCycles = 8;
                break;
            case 0x74: // *NOP zpg,x
                addr = addr_zpgx(cpu);
                instrCycles = 4;
                break;
            case 0x75: // ADC zpg,x
                addr = addr_zpgx(cpu);
                val = mem_read(cpu, addr);
                adc(cpu, val);
                instrCycles = 4;
                break;
            case 0x76: // ROR zpg,x
                addr = addr_zpgx(cpu);
                ror_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0x77: // *RRA zpg,x
                addr = addr_zpgx(cpu);
                rra(cpu, addr);
                instrCycles = 6;
                break;
            case 0x78: // SEI imp
                cpu->f |= FLAG_I;
                instrCycles = 2;
                break;
            case 0x79: // ADC abs,y
                addr = addr_absy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                adc(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x7A: // *NOP imp
                instrCycles = 2;
                break;
            case 0x7B: // *RRA abs,y
                addr = addr_absy(cpu, NULL);
                rra(cpu, addr);
                instrCycles = 7;
                break;
            case 0x7C: // *NOP abs,x
                addr = addr_absx(cpu, &pageCross);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x7D: // ADC abs,x
                addr = addr_absx(cpu, &pageCross);
                val = mem_read(cpu, addr);
                adc(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0x7E: // ROR abs,x
                addr = addr_absx(cpu, NULL);
                ror_mem(cpu, addr);
                instrCycles = 7;
                break;
            case 0x7F: // *RRA abs,x
                addr = addr_absx(cpu, NULL);
                rra(cpu, addr);
                instrCycles = 7;
                break;
            case 0x80: // *NOP #
                fetch8(cpu);
                instrCycles = 2;
                break;
            case 0x81: // STA (zpg,x)
                addr = addr_indx(cpu);
                mem_write(cpu, addr, cpu->a);
                instrCycles = 6;
                break;
            case 0x82: // *NOP #
                fetch8(cpu);
                instrCycles = 2;
                break;
            case 0x83: // *SAX (zpg,x)
                addr = addr_indx(cpu);
                sax(cpu, addr);
                instrCycles = 6;
                break;
            case 0x84: // STY zpg
                addr = addr_zpg(cpu);
                mem_write(cpu, addr, cpu->y);
                instrCycles = 3;
                break;
            case 0x85: // STA zpg
                addr = addr_zpg(cpu);
                mem_write(cpu, addr, cpu->a);
                instrCycles = 3;
                break;
            case 0x86: // STX zpg
                addr = addr_zpg(cpu);
                mem_write(cpu, addr, cpu->x);
                instrCycles = 3;
                break;
            case 0x87: // *SAX zpg
                addr = addr_zpg(cpu);
                sax(cpu, addr);
                instrCycles = 3;
                break;
            case 0x88: // DEY imp
                cpu->y--;
                SET_NZ(cpu->y);
                instrCycles = 2;
                break;
            case 0x89: // *NOP #
                fetch8(cpu);
                instrCycles = 2;
                break;
            case 0x8A: // TXA imp
                cpu->a = cpu->x;
                SET_NZ(cpu->a);
                instrCycles = 2;
                break;
            case 0x8B: // *XAA #
                val = fetch8(cpu);
                xaa(cpu, val);
                instrCycles = 2;
                break;
            case 0x8C: // STY abs
                addr = addr_abs(cpu);
                mem_write(cpu, addr, cpu->y);
                instrCycles = 4;
                break;
            case 0x8D: // STA abs
                addr = addr_abs(cpu);
                mem_write(cpu, addr, cpu->a);
                instrCycles = 4;
                break;
            case 0x8E: // STX abs
                addr = addr_abs(cpu);
                mem_write(cpu, addr, cpu->x);
                instrCycles = 4;
                break;
            case 0x8F: // *SAX abs
                addr = addr_abs(cpu);
                sax(cpu, addr);
                instrCycles = 4;
                break;
            case 0x90: // BCC rel
                addr = addr_rel(cpu);
                if (!(cpu->f & FLAG_C))
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0x91: // STA (zpg),y
                addr = addr_indy(cpu, NULL);
                mem_write(cpu, addr, cpu->a);
                instrCycles = 6;
                break;
            case 0x92: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0x93: // *AHX (zpg),y
                addr = addr_indy(cpu, NULL);
                ahx(cpu, addr);
                instrCycles = 6;
                break;
            case 0x94: // STY zpg,x
                addr = addr_zpgx(cpu);
                mem_write(cpu, addr, cpu->y);
                instrCycles = 4;
                break;
            case 0x95: // STA zpg,x
                addr = addr_zpgx(cpu);
                mem_write(cpu, addr, cpu->a);
                instrCycles = 4;
                break;
            case 0x96: // STX zpg,y
                addr = addr_zpgy(cpu);
                mem_write(cpu, addr, cpu->x);
                instrCycles = 4;
                break;
            case 0x97: // *SAX zpg,y
                addr = addr_zpgy(cpu);
                sax(cpu, addr);
                instrCycles = 4;
                break;
            case 0x98: // TYA imp
                cpu->a = cpu->y;
                SET_NZ(cpu->a);
                instrCycles = 2;
                break;
            case 0x99: // STA abs,y
                addr = addr_absy(cpu, NULL);
                mem_write(cpu, addr, cpu->a);
                instrCycles = 5;
                break;
            case 0x9A: // TXS imp
                cpu->s = cpu->x;
                instrCycles = 2;
                break;
            case 0x9B: // *TAS abs,y
                addr = addr_absy(cpu, NULL);
                tas(cpu, addr);
                instrCycles = 5;
                break;
            case 0x9C: // *SHY abs,x
                addr = addr_absx(cpu, NULL);
                shy(cpu, addr);
                instrCycles = 5;
                break;
            case 0x9D: // STA abs,x
                addr = addr_absx(cpu, NULL);
                mem_write(cpu, addr, cpu->a);
                instrCycles = 5;
                break;
            case 0x9E: // *SHX abs,y
                addr = addr_absy(cpu, NULL);
                shx(cpu, addr);
                instrCycles = 5;
                break;
            case 0x9F: // *AHX abs,y
                addr = addr_absy(cpu, NULL);
                ahx(cpu, addr);
                instrCycles = 5;
                break;
            case 0xA0: // LDY #
                cpu->y = fetch8(cpu);
                SET_NZ(cpu->y);
                instrCycles = 2;
                break;
            case 0xA1: // LDA (zpg,x)
                addr = addr_indx(cpu);
                cpu->a = mem_read(cpu, addr);
                SET_NZ(cpu->a);
                instrCycles = 6;
                break;
            case 0xA2: // LDX #
                cpu->x = fetch8(cpu);
                SET_NZ(cpu->x);
                instrCycles = 2;
                break;
            case 0xA3: // *LAX (zpg,x)
                addr = addr_indx(cpu);
                lax(cpu, addr);
                instrCycles = 6;
                break;
            case 0xA4: // LDY zpg
                addr = addr_zpg(cpu);
                cpu->y = mem_read(cpu, addr);
                SET_NZ(cpu->y);
                instrCycles = 3;
                break;
            case 0xA5: // LDA zpg
                addr = addr_zpg(cpu);
                cpu->a = mem_read(cpu, addr);
                SET_NZ(cpu->a);
                instrCycles = 3;
                break;
            case 0xA6: // LDX zpg
                addr = addr_zpg(cpu);
                cpu->x = mem_read(cpu, addr);
                SET_NZ(cpu->x);
                instrCycles = 3;
                break;
            case 0xA7: // *LAX zpg
                addr = addr_zpg(cpu);
                lax(cpu, addr);
                instrCycles = 3;
                break;
            case 0xA8: // TAY imp
                cpu->y = cpu->a;
                SET_NZ(cpu->y);
                instrCycles = 2;
                break;
            case 0xA9: // LDA #
                cpu->a = fetch8(cpu);
                SET_NZ(cpu->a);
                instrCycles = 2;
                break;
            case 0xAA: // TAX imp
                cpu->x = cpu->a;
                SET_NZ(cpu->x);
                instrCycles = 2;
                break;
            case 0xAB: // *LAX #
                val = fetch8(cpu);
                cpu->a = val;
                cpu->x = val;
                SET_NZ(val);
                instrCycles = 2;
                break;
            case 0xAC: // LDY abs
                addr = addr_abs(cpu);
                cpu->y = mem_read(cpu, addr);
                SET_NZ(cpu->y);
                instrCycles = 4;
                break;
            case 0xAD: // LDA abs
                addr = addr_abs(cpu);
                cpu->a = mem_read(cpu, addr);
                SET_NZ(cpu->a);
                instrCycles = 4;
                break;
            case 0xAE: // LDX abs
                addr = addr_abs(cpu);
                cpu->x = mem_read(cpu, addr);
                SET_NZ(cpu->x);
                instrCycles = 4;
                break;
            case 0xAF: // *LAX abs
                addr = addr_abs(cpu);
                lax(cpu, addr);
                instrCycles = 4;
                break;
            case 0xB0: // BCS rel
                addr = addr_rel(cpu);
                if (cpu->f & FLAG_C)
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0xB1: // LDA (zpg),y
                addr = addr_indy(cpu, &pageCross);
                cpu->a = mem_read(cpu, addr);
                SET_NZ(cpu->a);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0xB2: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0xB3: // *LAX (zpg),y
                addr = addr_indy(cpu, &pageCross);
                lax(cpu, addr);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0xB4: // LDY zpg,x
                addr = addr_zpgx(cpu);
                cpu->y = mem_read(cpu, addr);
                SET_NZ(cpu->y);
                instrCycles = 4;
                break;
            case 0xB5: // LDA zpg,x
                addr = addr_zpgx(cpu);
                cpu->a = mem_read(cpu, addr);
                SET_NZ(cpu->a);
                instrCycles = 4;
                break;
            case 0xB6: // LDX zpg,y
                addr = addr_zpgy(cpu);
                cpu->x = mem_read(cpu, addr);
                SET_NZ(cpu->x);
                instrCycles = 4;
                break;
            case 0xB7: // *LAX zpg,y
                addr = addr_zpgy(cpu);
                lax(cpu, addr);
                instrCycles = 4;
                break;
            case 0xB8: // CLV imp
                cpu->f &= ~FLAG_V;
                instrCycles = 2;
                break;
            case 0xB9: // LDA abs,y
                addr = addr_absy(cpu, &pageCross);
                cpu->a = mem_read(cpu, addr);
                SET_NZ(cpu->a);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xBA: // TSX imp
                cpu->x = cpu->s;
                SET_NZ(cpu->x);
                instrCycles = 2;
                break;
            case 0xBB: // *LAS abs,y
                addr = addr_absy(cpu, &pageCross);
                las(cpu, addr);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xBC: // LDY abs,x
                addr = addr_absx(cpu, &pageCross);
                cpu->y = mem_read(cpu, addr);
                SET_NZ(cpu->y);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xBD: // LDA abs,x
                addr = addr_absx(cpu, &pageCross);
                cpu->a = mem_read(cpu, addr);
                SET_NZ(cpu->a);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xBE: // LDX abs,y
                addr = addr_absy(cpu, &pageCross);
                cpu->x = mem_read(cpu, addr);
                SET_NZ(cpu->x);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xBF: // *LAX abs,y
                addr = addr_absy(cpu, &pageCross);
                lax(cpu, addr);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xC0: // CPY #
                val = fetch8(cpu);
                cmp(cpu, cpu->y, val);
                instrCycles = 2;
                break;
            case 0xC1: // CMP (zpg,x)
                addr = addr_indx(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->a, val);
                instrCycles = 6;
                break;
            case 0xC2: // *NOP #
                fetch8(cpu);
                instrCycles = 2;
                break;
            case 0xC3: // *DCP (zpg,x)
                addr = addr_indx(cpu);
                dcp(cpu, addr);
                instrCycles = 8;
                break;
            case 0xC4: // CPY zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->y, val);
                instrCycles = 3;
                break;
            case 0xC5: // CMP zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->a, val);
                instrCycles = 3;
                break;
            case 0xC6: // DEC zpg
                addr = addr_zpg(cpu);
                dec_mem(cpu, addr);
                instrCycles = 5;
                break;
            case 0xC7: // *DCP zpg
                addr = addr_zpg(cpu);
                dcp(cpu, addr);
                instrCycles = 5;
                break;
            case 0xC8: // INY imp
                cpu->y++;
                SET_NZ(cpu->y);
                instrCycles = 2;
                break;
            case 0xC9: // CMP #
                val = fetch8(cpu);
                cmp(cpu, cpu->a, val);
                instrCycles = 2;
                break;
            case 0xCA: // DEX imp
                cpu->x--;
                SET_NZ(cpu->x);
                instrCycles = 2;
                break;
            case 0xCB: // *AXS #
                val = fetch8(cpu);
                t_Mc8 res = cpu->a & cpu->x;
                cmp(cpu, res, val);
                cpu->x = res - val;
                instrCycles = 2;
                break;
            case 0xCC: // CPY abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->y, val);
                instrCycles = 4;
                break;
            case 0xCD: // CMP abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->a, val);
                instrCycles = 4;
                break;
            case 0xCE: // DEC abs
                addr = addr_abs(cpu);
                dec_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0xCF: // *DCP abs
                addr = addr_abs(cpu);
                dcp(cpu, addr);
                instrCycles = 6;
                break;
            case 0xD0: // BNE rel
                addr = addr_rel(cpu);
                if (!(cpu->f & FLAG_Z))
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0xD1: // CMP (zpg),y
                addr = addr_indy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->a, val);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0xD2: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0xD3: // *DCP (zpg),y
                addr = addr_indy(cpu, NULL);
                dcp(cpu, addr);
                instrCycles = 8;
                break;
            case 0xD4: // *NOP zpg,x
                addr = addr_zpgx(cpu);
                instrCycles = 4;
                break;
            case 0xD5: // CMP zpg,x
                addr = addr_zpgx(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->a, val);
                instrCycles = 4;
                break;
            case 0xD6: // DEC zpg,x
                addr = addr_zpgx(cpu);
                dec_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0xD7: // *DCP zpg,x
                addr = addr_zpgx(cpu);
                dcp(cpu, addr);
                instrCycles = 6;
                break;
            case 0xD8: // CLD imp
                cpu->f &= ~FLAG_D;
                instrCycles = 2;
                break;
            case 0xD9: // CMP abs,y
                addr = addr_absy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->a, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xDA: // *NOP imp
                instrCycles = 2;
                break;
            case 0xDB: // *DCP abs,y
                addr = addr_absy(cpu, NULL);
                dcp(cpu, addr);
                instrCycles = 7;
                break;
            case 0xDC: // *NOP abs,x
                addr = addr_absx(cpu, &pageCross);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xDD: // CMP abs,x
                addr = addr_absx(cpu, &pageCross);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->a, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xDE: // DEC abs,x
                addr = addr_absx(cpu, NULL);
                dec_mem(cpu, addr);
                instrCycles = 7;
                break;
            case 0xDF: // *DCP abs,x
                addr = addr_absx(cpu, NULL);
                dcp(cpu, addr);
                instrCycles = 7;
                break;
            case 0xE0: // CPX #
                val = fetch8(cpu);
                cmp(cpu, cpu->x, val);
                instrCycles = 2;
                break;
            case 0xE1: // SBC (zpg,x)
                addr = addr_indx(cpu);
                val = mem_read(cpu, addr);
                sbc(cpu, val);
                instrCycles = 6;
                break;
            case 0xE2: // *NOP #
                fetch8(cpu);
                instrCycles = 2;
                break;
            case 0xE3: // *ISC (zpg,x)
                addr = addr_indx(cpu);
                isc(cpu, addr);
                instrCycles = 8;
                break;
            case 0xE4: // CPX zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->x, val);
                instrCycles = 3;
                break;
            case 0xE5: // SBC zpg
                addr = addr_zpg(cpu);
                val = mem_read(cpu, addr);
                sbc(cpu, val);
                instrCycles = 3;
                break;
            case 0xE6: // INC zpg
                addr = addr_zpg(cpu);
                inc_mem(cpu, addr);
                instrCycles = 5;
                break;
            case 0xE7: // *ISC zpg
                addr = addr_zpg(cpu);
                isc(cpu, addr);
                instrCycles = 5;
                break;
            case 0xE8: // INX imp
                cpu->x++;
                SET_NZ(cpu->x);
                instrCycles = 2;
                break;
            case 0xE9: // SBC #
                val = fetch8(cpu);
                sbc(cpu, val);
                instrCycles = 2;
                break;
            case 0xEA: // NOP imp
                instrCycles = 2;
                break;
            case 0xEB: // *SBC #
                val = fetch8(cpu);
                sbc(cpu, val);
                instrCycles = 2;
                break;
            case 0xEC: // CPX abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                cmp(cpu, cpu->x, val);
                instrCycles = 4;
                break;
            case 0xED: // SBC abs
                addr = addr_abs(cpu);
                val = mem_read(cpu, addr);
                sbc(cpu, val);
                instrCycles = 4;
                break;
            case 0xEE: // INC abs
                addr = addr_abs(cpu);
                inc_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0xEF: // *ISC abs
                addr = addr_abs(cpu);
                isc(cpu, addr);
                instrCycles = 6;
                break;
            case 0xF0: // BEQ rel
                addr = addr_rel(cpu);
                if (cpu->f & FLAG_Z)
                {
                    pageCross = (addr & 0xFF00) != (cpu->pc & 0xFF00);
                    cpu->pc = addr;
                    instrCycles = pageCross ? 4 : 3;
                }
                else
                {
                    instrCycles = 2;
                }
                break;
            case 0xF1: // SBC (zpg),y
                addr = addr_indy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                sbc(cpu, val);
                instrCycles = pageCross ? 6 : 5;
                break;
            case 0xF2: // *KIL imp
                kil(cpu);
                instrCycles = 2;
                break;
            case 0xF3: // *ISC (zpg),y
                addr = addr_indy(cpu, NULL);
                isc(cpu, addr);
                instrCycles = 8;
                break;
            case 0xF4: // *NOP zpg,x
                addr = addr_zpgx(cpu);
                instrCycles = 4;
                break;
            case 0xF5: // SBC zpg,x
                addr = addr_zpgx(cpu);
                val = mem_read(cpu, addr);
                sbc(cpu, val);
                instrCycles = 4;
                break;
            case 0xF6: // INC zpg,x
                addr = addr_zpgx(cpu);
                inc_mem(cpu, addr);
                instrCycles = 6;
                break;
            case 0xF7: // *ISC zpg,x
                addr = addr_zpgx(cpu);
                isc(cpu, addr);
                instrCycles = 6;
                break;
            case 0xF8: // SED imp
                cpu->f |= FLAG_D;
                instrCycles = 2;
                break;
            case 0xF9: // SBC abs,y
                addr = addr_absy(cpu, &pageCross);
                val = mem_read(cpu, addr);
                sbc(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xFA: // *NOP imp
                instrCycles = 2;
                break;
            case 0xFB: // *ISC abs,y
                addr = addr_absy(cpu, NULL);
                isc(cpu, addr);
                instrCycles = 7;
                break;
            case 0xFC: // *NOP abs,x
                addr = addr_absx(cpu, &pageCross);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xFD: // SBC abs,x
                addr = addr_absx(cpu, &pageCross);
                val = mem_read(cpu, addr);
                sbc(cpu, val);
                instrCycles = pageCross ? 5 : 4;
                break;
            case 0xFE: // INC abs,x
                addr = addr_absx(cpu, NULL);
                inc_mem(cpu, addr);
                instrCycles = 7;
                break;
            case 0xFF: // *ISC abs,x
                addr = addr_absx(cpu, NULL);
                isc(cpu, addr);
                instrCycles = 7;
                break;
            default:
                // Invalid opcode, treat as NOP
                instrCycles = 2;
                break;
        }
#if M6502_FEAT_CMOS
cmosRetired:;
#endif
        // SAFETY: a still-live operand prefetch here means the table and the executed case
        // disagreed (none known) - collect and discard so the bus engine stays coherent.
        if (cpu->prefetchLive)
        {
            cpu->fetchCollect(cpu->context);
            cpu->prefetchLive = 0;
        }
        // PIPELINED FETCH: put the next opcode fetch on the bus NOW, then do the accounting and
        // the interrupt-line sampling while the bus works - the real 6502's overlap, exactly.
        // (Target builds fetch fused at the loop top instead - serve makes the collect instant,
        // and the burst stream keeps the bus busy without the prefetchLive dance.)
        #ifdef BUILD_SIM
        if (cpu->fetchIssue && !cpu->halted && (t_McsSize)(cpu->cycleLimit - (cpu->cycles + 8)) > 0)
        {
            cpu->fetchIssue(cpu->context, cpu->pc, 1);
            cpu->prefetchLive = 1;
        }
        #else
        // UNKNOWN-MAP FETCH OVERLAP (vanilla-at-37% fix): with no declared I/O window the
        // serve/stream engine is off and every op is a genuine serial bus cycle - so mirror the
        // real 6502 and put the NEXT opcode fetch on the bus NOW; the retire/IRQ-sample/dispatch
        // tail (~500ns, the measured turnaround floor) then runs WHILE the bus works and the
        // loop top collects the byte. Self-modifying code is safe by FIFO order: this issue
        // follows every write this instruction made. Personas with a declared map keep the
        // fused/serve path untouched.
        if (cpu->pipelineFetch && cpu->fetchIssue && !cpu->halted &&
            (t_McsSize)(cpu->cycleLimit - (cpu->cycles + 8)) > 0)
        {
            cpu->fetchIssue(cpu->context, cpu->pc, 1);
            cpu->prefetchLive = 1;
        }
        #endif
        cpu->cycles += instrCycles;
        sliceInstr++;
        #if M6502_FEAT_DEVTIMER
        if (cpu->devDelayAny)                         // either device timer armed (one 32-bit load).
        {
            if (cpu->devDelay)                        // device timer (virtual device byte timing).
            {
                if (cpu->devDelay > instrCycles) cpu->devDelay = (t_Mc16) (cpu->devDelay - instrCycles);
                else                             { cpu->devDelay = 0; if (cpu->devTimer) cpu->devTimer(cpu->context); }
            }
            if (cpu->devDelay2)                       // second device timer slot (Econet ADLC byte pacing).
            {
                if (cpu->devDelay2 > instrCycles) cpu->devDelay2 = (t_Mc16) (cpu->devDelay2 - instrCycles);
                else                              { cpu->devDelay2 = 0; if (cpu->devTimer2) cpu->devTimer2(cpu->context); }
            }
        }
        #endif
    }
    if (cpu->prefetchLive)      // drain before returning: the bus engine must be idle between
    {                           // run slices (harness ops, resets and holds follow immediately).
        cpu->fetchCollect(cpu->context);
        cpu->prefetchLive = 0;
    }
    t_McsSize executed = (t_McsSize)(cpu->cycles - startCycles);
    g_m6502InstrCount += sliceInstr;                 // one flush per run slice, not per instr.
    g_m6502CycleCount += (uint32_t) executed;        // == sum of instrCycles this slice.
    return executed;
}

// Stub for compatibility
t_McsSize m6502_execute(t_M6502 *cpu, t_McsSize cycles)
{
    return m6502_run(cpu, cycles);
}

t_McsSize m6502_execute_instruction(t_M6502 *cpu)
{
    return m6502_run(cpu, 20); // Max cycles approx
}
