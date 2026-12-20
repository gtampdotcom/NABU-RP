/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6502dis.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Public interface to the MOS 6502 disassembler and single-line assembler used by
//                  the debug shell.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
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

#ifndef M6502DIS_H
#define M6502DIS_H

#include <stdbool.h>
#include <stdint.h>

// Longest source line the assembler will accept. Matches DBGSH_LINE_MAX so the debug shell can pass
// an input line straight through.
#define M6502DIS_LINE_MAX 128

// Longest text the disassembler will produce for one instruction, terminator included.
#define M6502DIS_TEXT_MAX 32

// Memory read callback. ctx is passed through untouched, so the caller can supply a CPU handle, a
// plain buffer, or anything else.
typedef uint8_t (*t_M6502DisRead)(void *ctx, uint16_t addr);

// Disassemble the instruction at addr into buf. Returns the instruction length in bytes (1-3), or 0
// if buf/rd were invalid. Every one of the 256 opcodes decodes; the undocumented ones are prefixed
// with '*'. Branch targets are printed resolved, as absolute addresses.
int m6502DisasmOne(void *ctx, uint16_t addr, t_M6502DisRead rd, char *buf, int bufLen);
const char *m6502MnemonicDesc(const char *mnem);   // one-line description, NULL if unknown.

// Length in bytes of the instruction with this opcode (1-3). Useful for stepping over instructions
// without formatting them.
int m6502InstrLen(uint8_t opcode);

// True if the opcode is a subroutine call (JSR) — used by the shell's step-over command.
bool m6502IsSubroutineCall(uint8_t opcode);

// Assemble one 6502 mnemonic line into out[] (at most 3 bytes). curAddr is the address the
// instruction will be placed at, needed to turn a branch's absolute target into a displacement.
// Returns the number of bytes emitted, or -1 if the line could not be assembled.
//
// Accepts the disassembler's own output verbatim, including the '*' undocumented marker, plus the
// usual numeric conventions: $hex, %binary, decimal, and the Z80 shell's trailing-h and 0x forms.
int m6502AsmOneLine(const char *line, uint8_t *out, uint16_t curAddr);

#endif  // M6502DIS_H
