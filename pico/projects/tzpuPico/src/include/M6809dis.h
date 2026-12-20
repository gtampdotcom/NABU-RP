/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809dis.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Public interface to the Motorola MC6809 / Hitachi HD6309 disassembler and
//                  single-line assembler used by the debug shell.
// Credits:         Opcode map and undocumented-opcode names follow XRoar's trace disassemblers
//                  (mc6809_trace.c / hd6309_trace.c, (c) Ciaran Anscomb, GPLv3+).
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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

#ifndef M6809DIS_H
#define M6809DIS_H

#include <stdbool.h>
#include <stdint.h>

// CPU models - the same values as M6809.h, repeated so this module stays independent of the core.
#ifndef M6809_MODEL_MC6809
  #define M6809_MODEL_MC6809   0
  #define M6809_MODEL_HD6309   1
#endif

// Longest source line the assembler will accept. Matches DBGSH_LINE_MAX so the debug shell can pass
// an input line straight through.
#define M6809DIS_LINE_MAX    128

// Longest text the disassembler will produce for one instruction, terminator included.
#define M6809DIS_TEXT_MAX    32

// Longest instruction in bytes: prefix + opcode + post-byte + 16-bit offset (LDY [$1234,X]), or
// opcode + 32-bit immediate (LDQ), or opcode + immediate + post-byte + 16-bit offset (AIM).
#define M6809DIS_MAX_BYTES   5

// m6809InstrLen() and m6809IsSubroutineCall() never look past bytes[M6809DIS_LEN_BYTES - 1]: the
// length is fixed by the prefix, the opcode and (for indexed modes) the post-byte, which is at most
// the third byte.
#define M6809DIS_LEN_BYTES   3

// Memory read callback. ctx is passed through untouched, so the caller can supply a CPU handle, a
// plain buffer, or anything else. Only the bytes the instruction actually occupies are read.
typedef uint8_t (*t_M6809DisRead)(void *ctx, uint16_t addr);

// Disassemble the instruction at addr into buf (Motorola syntax, upper case). Returns the
// instruction length in bytes (1-5), or 0 if buf/rd were invalid.
//   - Undocumented MC6809 opcodes are shown with a leading '*' and XRoar's names (*NEG, *NGC,
//     *HCF, ...); anything the selected CPU does not define (undefined opcode, illegal indexed
//     post-byte, invalid TFR/EXG/TFM register, bit-op register 3) is shown as "FCB $xx,..." over
//     the bytes the instruction would occupy.
//   - Direct page is "<$12", extended "$1234", immediate "#$12" / "#$1234" / "#$12345678".
//   - Branch and PC-relative targets are printed resolved ("BNE $1234", "LDA $1234,PCR").
//   - An encoding longer than the assembler would choose carries a size marker so it re-assembles
//     to the same bytes: "<$05,X" (8-bit offset that fits 5 bits), ">$1234,PCR" (16-bit offset that
//     fits 8). 16-bit offsets are always printed with four hex digits, which forces 16 bits.
int m6809DisasmOne(void *ctx, uint16_t addr, t_M6809DisRead rd, char *buf, int bufLen, uint8_t model);

// One-line plain-English description of a disassembled line (mnemonic plus optional operand, the
// text m6809DisasmOne produces). NULL if the mnemonic is unknown. Returns a static buffer.
const char *m6809MnemonicDesc(const char *mnem);

// Length in bytes of the instruction whose first bytes are given. Reads at most
// bytes[0..M6809DIS_LEN_BYTES-1] (3 bytes).
int m6809InstrLen(const uint8_t *bytes, uint8_t model);

// True if the instruction is a subroutine call that returns to the following instruction (JSR,
// BSR, LBSR) - used by the shell's step-over command. SWI/SWI2/SWI3 are not calls, matching the
// 6502 shell's treatment of BRK: they vector through the interrupt table, and OS-9's SWI2 system
// calls are followed by an in-line function code, so "return address = next instruction" does not
// hold. Reads at most bytes[0..M6809DIS_LEN_BYTES-1].
bool m6809IsSubroutineCall(const uint8_t *bytes, uint8_t model);

// Assemble one line into out[] (at most M6809DIS_MAX_BYTES bytes). curAddr is the address the
// instruction will be placed at, needed for branches and PC-relative operands. Returns the number
// of bytes emitted, or -1 if the line could not be assembled for this model.
//
// Accepts everything the disassembler prints (including '*' and FCB) plus the usual conventions:
//   - numbers: $hex, %binary, decimal, 0x hex, trailing-h hex, optional leading '-'.
//   - '<' forces direct page / an 8-bit offset, '>' forces extended / a 16-bit offset. Without a
//     marker, hex written with more than two digits ("$0012") forces 16 bits, as in the 6502 shell;
//     otherwise the shortest encoding is chosen (direct if the address is $00-$FF; 5-, 8- then
//     16-bit indexed offsets). ",R" is the no-offset form; an explicit "0,R" is the 5-bit one.
//   - "n,PCR" takes a target address, "n,PC" a literal offset.
//   - aliases ASL* (= LSL*), BHS/BLO, LBHS/LBLO; PSHS/PULS accept D; "0" or "Z" for the HD6309 zero
//     register; comments after ';'.
int m6809AsmOneLine(const char *line, uint8_t *out, uint16_t curAddr, uint8_t model);

#endif  // M6809DIS_H
