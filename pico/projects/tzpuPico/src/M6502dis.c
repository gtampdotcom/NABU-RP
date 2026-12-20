/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6502dis.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     MOS 6502 disassembler and single-line assembler.
//                  Provides the CPU-specific half of the debug shell's 'dis' and 'asm' commands,
//                  matching the Z80 implementations in dbgsh.c in behaviour and output style.
//
//                  The opcode table covers all 256 opcodes including the undocumented ones, and was
//                  generated from the case labels in M6502.c so that what the disassembler prints is
//                  always what the emulator actually executes. Undocumented opcodes are flagged with
//                  a leading '*', the convention used by the M6502.c comments and by most 6502
//                  disassemblers.
//
//                  Reads go through a caller-supplied callback rather than a CPU handle, so this
//                  module has no dependency on M6502CPU and can be exercised by the host-side test
//                  suite in src/test/M6502.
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

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "M6502dis.h"

// Addressing modes. The 6502 has thirteen, and every opcode uses exactly one of them, so the mode
// alone determines both the operand length and how it is printed.
typedef enum
{
    M_IMP = 0,  // Implied            — no operand              (CLC)
    M_ACC,      // Accumulator        — operates on A           (ASL A)
    M_IMM,      // Immediate          — #$nn                    (LDA #$12)
    M_ZP,       // Zero page          — $nn                     (LDA $12)
    M_ZPX,      // Zero page,X        — $nn,X                   (LDA $12,X)
    M_ZPY,      // Zero page,Y        — $nn,Y                   (LDX $12,Y)
    M_IZX,      // Indexed indirect   — ($nn,X)                 (LDA ($12,X))
    M_IZY,      // Indirect indexed   — ($nn),Y                 (LDA ($12),Y)
    M_ABS,      // Absolute           — $nnnn                   (LDA $1234)
    M_ABX,      // Absolute,X         — $nnnn,X                 (LDA $1234,X)
    M_ABY,      // Absolute,Y         — $nnnn,Y                 (LDA $1234,Y)
    M_IND,      // Indirect           — ($nnnn)                 (JMP ($1234))
    M_REL,      // Relative           — signed 8-bit branch     (BNE $1234)
    M_MODE_COUNT
} t_M6502AddrMode;

// Total instruction length in bytes for each addressing mode, opcode included.
static const uint8_t modeLen[M_MODE_COUNT] = {
    [M_IMP] = 1, [M_ACC] = 1, [M_IMM] = 2, [M_ZP] = 2, [M_ZPX] = 2, [M_ZPY] = 2, [M_IZX] = 2,
    [M_IZY] = 2, [M_ABS] = 3, [M_ABX] = 3, [M_ABY] = 3, [M_IND] = 3, [M_REL] = 2,
};

// One entry per opcode.
typedef struct t_M6502OpcodeS
{
    const char     *mnemonic;
    t_M6502AddrMode mode;
    bool            undocumented;  // True for the unofficial opcodes — printed with a leading '*'.
} t_M6502Opcode;

// The full 256-entry opcode map, generated from the case labels in M6502.c. Every opcode is
// present, so the disassembler never has to fall back to a "db" pseudo-instruction.
static const t_M6502Opcode opcodeTable[256] = {
    {"BRK", M_IMP, false}, {"ORA", M_IZX, false}, {"KIL", M_IMP, true }, {"SLO", M_IZX, true },   // 00-03
    {"NOP", M_ZP , true }, {"ORA", M_ZP , false}, {"ASL", M_ZP , false}, {"SLO", M_ZP , true },   // 04-07
    {"PHP", M_IMP, false}, {"ORA", M_IMM, false}, {"ASL", M_ACC, false}, {"ANC", M_IMM, true },   // 08-0B
    {"NOP", M_ABS, true }, {"ORA", M_ABS, false}, {"ASL", M_ABS, false}, {"SLO", M_ABS, true },   // 0C-0F
    {"BPL", M_REL, false}, {"ORA", M_IZY, false}, {"KIL", M_IMP, true }, {"SLO", M_IZY, true },   // 10-13
    {"NOP", M_ZPX, true }, {"ORA", M_ZPX, false}, {"ASL", M_ZPX, false}, {"SLO", M_ZPX, true },   // 14-17
    {"CLC", M_IMP, false}, {"ORA", M_ABY, false}, {"NOP", M_IMP, true }, {"SLO", M_ABY, true },   // 18-1B
    {"NOP", M_ABX, true }, {"ORA", M_ABX, false}, {"ASL", M_ABX, false}, {"SLO", M_ABX, true },   // 1C-1F
    {"JSR", M_ABS, false}, {"AND", M_IZX, false}, {"KIL", M_IMP, true }, {"RLA", M_IZX, true },   // 20-23
    {"BIT", M_ZP , false}, {"AND", M_ZP , false}, {"ROL", M_ZP , false}, {"RLA", M_ZP , true },   // 24-27
    {"PLP", M_IMP, false}, {"AND", M_IMM, false}, {"ROL", M_ACC, false}, {"ANC", M_IMM, true },   // 28-2B
    {"BIT", M_ABS, false}, {"AND", M_ABS, false}, {"ROL", M_ABS, false}, {"RLA", M_ABS, true },   // 2C-2F
    {"BMI", M_REL, false}, {"AND", M_IZY, false}, {"KIL", M_IMP, true }, {"RLA", M_IZY, true },   // 30-33
    {"NOP", M_ZPX, true }, {"AND", M_ZPX, false}, {"ROL", M_ZPX, false}, {"RLA", M_ZPX, true },   // 34-37
    {"SEC", M_IMP, false}, {"AND", M_ABY, false}, {"NOP", M_IMP, true }, {"RLA", M_ABY, true },   // 38-3B
    {"NOP", M_ABX, true }, {"AND", M_ABX, false}, {"ROL", M_ABX, false}, {"RLA", M_ABX, true },   // 3C-3F
    {"RTI", M_IMP, false}, {"EOR", M_IZX, false}, {"KIL", M_IMP, true }, {"SRE", M_IZX, true },   // 40-43
    {"NOP", M_ZP , true }, {"EOR", M_ZP , false}, {"LSR", M_ZP , false}, {"SRE", M_ZP , true },   // 44-47
    {"PHA", M_IMP, false}, {"EOR", M_IMM, false}, {"LSR", M_ACC, false}, {"ALR", M_IMM, true },   // 48-4B
    {"JMP", M_ABS, false}, {"EOR", M_ABS, false}, {"LSR", M_ABS, false}, {"SRE", M_ABS, true },   // 4C-4F
    {"BVC", M_REL, false}, {"EOR", M_IZY, false}, {"KIL", M_IMP, true }, {"SRE", M_IZY, true },   // 50-53
    {"NOP", M_ZPX, true }, {"EOR", M_ZPX, false}, {"LSR", M_ZPX, false}, {"SRE", M_ZPX, true },   // 54-57
    {"CLI", M_IMP, false}, {"EOR", M_ABY, false}, {"NOP", M_IMP, true }, {"SRE", M_ABY, true },   // 58-5B
    {"NOP", M_ABX, true }, {"EOR", M_ABX, false}, {"LSR", M_ABX, false}, {"SRE", M_ABX, true },   // 5C-5F
    {"RTS", M_IMP, false}, {"ADC", M_IZX, false}, {"KIL", M_IMP, true }, {"RRA", M_IZX, true },   // 60-63
    {"NOP", M_ZP , true }, {"ADC", M_ZP , false}, {"ROR", M_ZP , false}, {"RRA", M_ZP , true },   // 64-67
    {"PLA", M_IMP, false}, {"ADC", M_IMM, false}, {"ROR", M_ACC, false}, {"ARR", M_IMM, true },   // 68-6B
    {"JMP", M_IND, false}, {"ADC", M_ABS, false}, {"ROR", M_ABS, false}, {"RRA", M_ABS, true },   // 6C-6F
    {"BVS", M_REL, false}, {"ADC", M_IZY, false}, {"KIL", M_IMP, true }, {"RRA", M_IZY, true },   // 70-73
    {"NOP", M_ZPX, true }, {"ADC", M_ZPX, false}, {"ROR", M_ZPX, false}, {"RRA", M_ZPX, true },   // 74-77
    {"SEI", M_IMP, false}, {"ADC", M_ABY, false}, {"NOP", M_IMP, true }, {"RRA", M_ABY, true },   // 78-7B
    {"NOP", M_ABX, true }, {"ADC", M_ABX, false}, {"ROR", M_ABX, false}, {"RRA", M_ABX, true },   // 7C-7F
    {"NOP", M_IMM, true }, {"STA", M_IZX, false}, {"NOP", M_IMM, true }, {"SAX", M_IZX, true },   // 80-83
    {"STY", M_ZP , false}, {"STA", M_ZP , false}, {"STX", M_ZP , false}, {"SAX", M_ZP , true },   // 84-87
    {"DEY", M_IMP, false}, {"NOP", M_IMM, true }, {"TXA", M_IMP, false}, {"XAA", M_IMM, true },   // 88-8B
    {"STY", M_ABS, false}, {"STA", M_ABS, false}, {"STX", M_ABS, false}, {"SAX", M_ABS, true },   // 8C-8F
    {"BCC", M_REL, false}, {"STA", M_IZY, false}, {"KIL", M_IMP, true }, {"AHX", M_IZY, true },   // 90-93
    {"STY", M_ZPX, false}, {"STA", M_ZPX, false}, {"STX", M_ZPY, false}, {"SAX", M_ZPY, true },   // 94-97
    {"TYA", M_IMP, false}, {"STA", M_ABY, false}, {"TXS", M_IMP, false}, {"TAS", M_ABY, true },   // 98-9B
    {"SHY", M_ABX, true }, {"STA", M_ABX, false}, {"SHX", M_ABY, true }, {"AHX", M_ABY, true },   // 9C-9F
    {"LDY", M_IMM, false}, {"LDA", M_IZX, false}, {"LDX", M_IMM, false}, {"LAX", M_IZX, true },   // A0-A3
    {"LDY", M_ZP , false}, {"LDA", M_ZP , false}, {"LDX", M_ZP , false}, {"LAX", M_ZP , true },   // A4-A7
    {"TAY", M_IMP, false}, {"LDA", M_IMM, false}, {"TAX", M_IMP, false}, {"LAX", M_IMM, true },   // A8-AB
    {"LDY", M_ABS, false}, {"LDA", M_ABS, false}, {"LDX", M_ABS, false}, {"LAX", M_ABS, true },   // AC-AF
    {"BCS", M_REL, false}, {"LDA", M_IZY, false}, {"KIL", M_IMP, true }, {"LAX", M_IZY, true },   // B0-B3
    {"LDY", M_ZPX, false}, {"LDA", M_ZPX, false}, {"LDX", M_ZPY, false}, {"LAX", M_ZPY, true },   // B4-B7
    {"CLV", M_IMP, false}, {"LDA", M_ABY, false}, {"TSX", M_IMP, false}, {"LAS", M_ABY, true },   // B8-BB
    {"LDY", M_ABX, false}, {"LDA", M_ABX, false}, {"LDX", M_ABY, false}, {"LAX", M_ABY, true },   // BC-BF
    {"CPY", M_IMM, false}, {"CMP", M_IZX, false}, {"NOP", M_IMM, true }, {"DCP", M_IZX, true },   // C0-C3
    {"CPY", M_ZP , false}, {"CMP", M_ZP , false}, {"DEC", M_ZP , false}, {"DCP", M_ZP , true },   // C4-C7
    {"INY", M_IMP, false}, {"CMP", M_IMM, false}, {"DEX", M_IMP, false}, {"AXS", M_IMM, true },   // C8-CB
    {"CPY", M_ABS, false}, {"CMP", M_ABS, false}, {"DEC", M_ABS, false}, {"DCP", M_ABS, true },   // CC-CF
    {"BNE", M_REL, false}, {"CMP", M_IZY, false}, {"KIL", M_IMP, true }, {"DCP", M_IZY, true },   // D0-D3
    {"NOP", M_ZPX, true }, {"CMP", M_ZPX, false}, {"DEC", M_ZPX, false}, {"DCP", M_ZPX, true },   // D4-D7
    {"CLD", M_IMP, false}, {"CMP", M_ABY, false}, {"NOP", M_IMP, true }, {"DCP", M_ABY, true },   // D8-DB
    {"NOP", M_ABX, true }, {"CMP", M_ABX, false}, {"DEC", M_ABX, false}, {"DCP", M_ABX, true },   // DC-DF
    {"CPX", M_IMM, false}, {"SBC", M_IZX, false}, {"NOP", M_IMM, true }, {"ISC", M_IZX, true },   // E0-E3
    {"CPX", M_ZP , false}, {"SBC", M_ZP , false}, {"INC", M_ZP , false}, {"ISC", M_ZP , true },   // E4-E7
    {"INX", M_IMP, false}, {"SBC", M_IMM, false}, {"NOP", M_IMP, false}, {"SBC", M_IMM, true },   // E8-EB
    {"CPX", M_ABS, false}, {"SBC", M_ABS, false}, {"INC", M_ABS, false}, {"ISC", M_ABS, true },   // EC-EF
    {"BEQ", M_REL, false}, {"SBC", M_IZY, false}, {"KIL", M_IMP, true }, {"ISC", M_IZY, true },   // F0-F3
    {"NOP", M_ZPX, true }, {"SBC", M_ZPX, false}, {"INC", M_ZPX, false}, {"ISC", M_ZPX, true },   // F4-F7
    {"SED", M_IMP, false}, {"SBC", M_ABY, false}, {"NOP", M_IMP, true }, {"ISC", M_ABY, true },   // F8-FB
    {"NOP", M_ABX, true }, {"SBC", M_ABX, false}, {"INC", M_ABX, false}, {"ISC", M_ABX, true },   // FC-FF
};

// ---------------------------------------------------------------------------
// Disassembler
// ---------------------------------------------------------------------------

// 65C02/65C12 OVERLAY. Set by the CPU layer when a CMOS cputype is configured: the listed
// opcodes decode as their CMOS meaning instead of the NMOS table's KIL/*NOP entries. Sparse and
// consulted first - a linear scan is fine, disassembly is cold.
uint8_t g_m6502DisCmos = 0;
static int m6502DisasmFmt(void *ctx, uint16_t addr, t_M6502DisRead rd, char *buf, int bufLen,
                          const struct t_M6502OpcodeS *e);
#define M_ZPI 100   // (zp) - CMOS-only mode, handled specially in the decoder.
static const struct { uint8_t op; const char *mnem; uint8_t mode; } cmosOps[] = {
    {0x12,"ORA",M_ZPI},{0x32,"AND",M_ZPI},{0x52,"EOR",M_ZPI},{0x72,"ADC",M_ZPI},
    {0x92,"STA",M_ZPI},{0xB2,"LDA",M_ZPI},{0xD2,"CMP",M_ZPI},{0xF2,"SBC",M_ZPI},
    {0x5A,"PHY",M_IMP},{0x7A,"PLY",M_IMP},{0xDA,"PHX",M_IMP},{0xFA,"PLX",M_IMP},
    {0x1A,"INC",M_ACC},{0x3A,"DEC",M_ACC},
    {0x64,"STZ",M_ZP },{0x74,"STZ",M_ZPX},{0x9C,"STZ",M_ABS},{0x9E,"STZ",M_ABX},
    {0x04,"TSB",M_ZP },{0x0C,"TSB",M_ABS},{0x14,"TRB",M_ZP },{0x1C,"TRB",M_ABS},
    {0x34,"BIT",M_ZPX},{0x3C,"BIT",M_ABX},{0x89,"BIT",M_IMM},
    {0x80,"BRA",M_REL},{0x7C,"JMP",M_ABX},
};

// Plain-English one-liners for every mnemonic in the opcode map, official and undocumented -
// printed after each disassembled line by the debug shell (toggle: 'disdesc'), for readers who
// are not 6502-fluent. Keep each under ~44 chars so a full line fits an 80-column terminal.
static const struct { const char *mnem; const char *desc; } mnemonicDescs[] = {
    {"ADC", "Add memory to A with carry"},
    {"AND", "A = A AND memory"},
    {"ASL", "Shift left one bit (bit7 to C)"},
    {"BCC", "Branch if carry clear"},
    {"BCS", "Branch if carry set"},
    {"BEQ", "Branch if equal (Z=1)"},
    {"BIT", "Test bits: Z=A&M, N=bit7, V=bit6"},
    {"BMI", "Branch if minus (N=1)"},
    {"BNE", "Branch if not equal (Z=0)"},
    {"BPL", "Branch if plus (N=0)"},
    {"BRK", "Software interrupt (IRQ vector)"},
    {"BVC", "Branch if overflow clear"},
    {"BVS", "Branch if overflow set"},
    {"CLC", "Clear carry flag"},
    {"CLD", "Clear decimal mode"},
    {"CLI", "Enable IRQs (clear I)"},
    {"CLV", "Clear overflow flag"},
    {"CMP", "Compare A with memory"},
    {"CPX", "Compare X with memory"},
    {"CPY", "Compare Y with memory"},
    {"DEC", "Decrement memory"},
    {"DEX", "Decrement X"},
    {"DEY", "Decrement Y"},
    {"EOR", "A = A XOR memory"},
    {"INC", "Increment memory"},
    {"INX", "Increment X"},
    {"INY", "Increment Y"},
    {"JMP", "Jump to address"},
    {"JSR", "Call subroutine (push return-1)"},
    {"LDA", "Load A from memory"},
    {"LDX", "Load X from memory"},
    {"LDY", "Load Y from memory"},
    {"LSR", "Shift right one bit (bit0 to C)"},
    {"NOP", "No operation"},
    {"ORA", "A = A OR memory"},
    {"PHA", "Push A on stack"},
    {"PHP", "Push flags on stack"},
    {"PLA", "Pull A from stack"},
    {"PLP", "Pull flags from stack"},
    {"ROL", "Rotate left through carry"},
    {"ROR", "Rotate right through carry"},
    {"RTI", "Return from interrupt"},
    {"RTS", "Return from subroutine"},
    {"SBC", "Subtract memory from A with borrow"},
    {"SEC", "Set carry flag"},
    {"SED", "Set decimal mode"},
    {"SEI", "Disable IRQs (set I)"},
    {"STA", "Store A to memory"},
    {"STX", "Store X to memory"},
    {"STY", "Store Y to memory"},
    {"TAX", "X = A"},
    {"TAY", "Y = A"},
    {"TSX", "X = stack pointer"},
    {"TXA", "A = X"},
    {"TXS", "Stack pointer = X"},
    {"TYA", "A = Y"},
    // 65C02/65C12 additions (shown when a CMOS cputype is configured).
    {"BRA", "Branch always"},
    {"PHX", "Push X on stack"},
    {"PHY", "Push Y on stack"},
    {"PLX", "Pull X from stack"},
    {"PLY", "Pull Y from stack"},
    {"STZ", "Store zero to memory"},
    {"TRB", "Test and reset bits (mem &= ~A)"},
    {"TSB", "Test and set bits (mem |= A)"},
    // Undocumented opcodes (shown with a leading '*').
    {"AHX", "Store A&X&(hi+1) - unstable"},
    {"ALR", "AND operand then LSR A"},
    {"ANC", "AND operand, copy N to carry"},
    {"ARR", "AND operand then ROR A (odd flags)"},
    {"AXS", "X = (A AND X) - operand"},
    {"DCP", "DEC memory then CMP with A"},
    {"ISC", "INC memory then SBC from A"},
    {"KIL", "Jams the CPU until reset"},
    {"LAS", "A,X,SP = memory AND SP"},
    {"LAX", "Load A and X together"},
    {"RLA", "ROL memory then AND into A"},
    {"RRA", "ROR memory then ADC into A"},
    {"SAX", "Store A AND X"},
    {"SHX", "Store X AND (hi+1) - unstable"},
    {"SHY", "Store Y AND (hi+1) - unstable"},
    {"SLO", "ASL memory then ORA into A"},
    {"SRE", "LSR memory then EOR into A"},
    {"TAS", "SP=A&X, store SP&(hi+1) - unstable"},
    {"XAA", "A = X AND operand - unstable"},
};

// An operand in words, from the form the decoder prints: "#$12" immediate, "$12" zero page, "$12,x",
// "($12,x)" indexed indirect, "($12),y" indirect indexed, "($12)" (CMOS) indirect, "$1234" absolute,
// "$1234,x/y", "($1234)" indirect, "a" the accumulator.
static void m6502OperandText(const char *opIn, char *out, int outLen)
{
    // The shell prints the operand in upper case ("$0200,Y"); match on a lower-case copy.
    char   op[24];
    size_t n = 0;
    for (; opIn[n] && n < sizeof(op) - 1; n++)
        op[n] = (char) ((opIn[n] >= 'A' && opIn[n] <= 'Z') ? opIn[n] + ('a' - 'A') : opIn[n]);
    op[n] = '\0';
    if (n == 0)                                  { out[0] = '\0'; return; }
    if (strcmp(op, "a") == 0)                    { snprintf(out, (size_t) outLen, "A"); return; }
    if (op[0] == '#')                            { snprintf(out, (size_t) outLen, "the value %s", opIn + 1); return; }
    if (op[0] == '(')
    {
        if (strstr(op, ",x)"))
            snprintf(out, (size_t) outLen, "the byte whose address is at zero-page %.*s+X", (int) n - 4, opIn + 1);
        else if (strstr(op, "),y"))
            snprintf(out, (size_t) outLen, "the byte at (the address at zero-page %.*s) + Y", (int) n - 4, opIn + 1);
        else
            snprintf(out, (size_t) outLen, "the byte whose address is at zero-page %.*s", (int) n - 2, opIn + 1);
        return;
    }
    {
        const char *idx = strchr(op, ',');
        int         len = idx ? (int) (idx - op) : (int) n;
        const char *kind = (len <= 3) ? "zero-page " : "memory ";      // "$12" = 3 chars, "$1234" = 5.
        if (idx)
            snprintf(out, (size_t) outLen, "%s%.*s + %c", kind, len, opIn, (idx[1] == 'x') ? 'X' : 'Y');
        else
            snprintf(out, (size_t) outLen, "%s%.*s", kind, len, opIn);
    }
}

// The description for a disassembled line - written for a reader who does not know the 6502: the
// operand is read as well as the mnemonic, so a load says what goes where and a branch names the
// condition and its flag. A leading '*' (undocumented opcode) is skipped. Falls back to the table
// above for the instructions that carry no operand. NULL when unknown. Cold path - display only.
const char *m6502MnemonicDesc(const char *line)
{
    static char out[128];
    char mnem[4], op[24], t[64];
    int  n = 0;

    if (line == NULL)
        return (NULL);
    while (*line == ' ')
        line++;
    if (*line == '*')
        line++;
    while (((*line >= 'A' && *line <= 'Z') || (*line >= 'a' && *line <= 'z')) && n < 3)
        mnem[n++] = (char) ((*line >= 'a' && *line <= 'z') ? *line++ - ('a' - 'A') : *line++);
    mnem[n] = '\0';
    if (n != 3)
        return (NULL);
    while (*line == ' ')
        line++;
    snprintf(op, sizeof(op), "%s", line);
    for (char *p = op + strlen(op); p > op && (p[-1] == ' ' || p[-1] == '\r' || p[-1] == '\n'); p--)
        p[-1] = '\0';
    m6502OperandText(op, t, sizeof(t));

    #define DESC(...) do { snprintf(out, sizeof(out), __VA_ARGS__); return (out); } while (0)
    #define IS(m) (strcmp(mnem, m) == 0)
    if (op[0])
    {
        if (IS("LDA") || IS("LDX") || IS("LDY"))  DESC("Load %c with %s", mnem[2], t);
        if (IS("STA") || IS("STX") || IS("STY"))  DESC("Store %c into %s", mnem[2], t);
        if (IS("STZ"))                            DESC("Store zero into %s", t);
        if (IS("ADC"))                            DESC("Add %s plus carry to A", t);
        if (IS("SBC"))                            DESC("Subtract %s from A, borrowing if carry is clear", t);
        if (IS("CMP") || IS("CPX") || IS("CPY"))
        {
            char r = (mnem[1] == 'M') ? 'A' : mnem[2];                     // CMP = A, CPX = X, CPY = Y.
            DESC("Compare %c with %s (flags only: Z = equal, C = %c >= it)", r, t, r);
        }
        if (IS("AND"))                            DESC("A = A AND %s (bitwise)", t);
        if (IS("ORA"))                            DESC("A = A OR %s (bitwise)", t);
        if (IS("EOR"))                            DESC("A = A XOR %s (bitwise)", t);
        if (IS("BIT"))                            DESC("Test A AND %s: Z = no bits in common%s", t, op[0] == '#' ? "" : "; N,V = bits 7,6 of it");
        if (IS("TSB"))                            DESC("Set in %s the bits that are set in A (Z = none were)", t);
        if (IS("TRB"))                            DESC("Clear in %s the bits that are set in A (Z = none were)", t);
        if (IS("INC"))                            DESC("Increment %s by 1", t);
        if (IS("DEC"))                            DESC("Decrement %s by 1", t);
        if (IS("ASL"))                            DESC("Shift %s left one bit (bit 7 into carry, 0 into bit 0)", t);
        if (IS("LSR"))                            DESC("Shift %s right one bit (bit 0 into carry, 0 into bit 7)", t);
        if (IS("ROL"))                            DESC("Rotate %s left through carry", t);
        if (IS("ROR"))                            DESC("Rotate %s right through carry", t);
        if (IS("JMP"))
        {
            if (op[0] == '(' && (strstr(op, ",x") || strstr(op, ",X")))
                DESC("Jump to the address in the table at %.*s + X", (int) strlen(op) - 4, op + 1);
            if (op[0] == '(')                      DESC("Jump to the address stored at %.*s", (int) strlen(op) - 2, op + 1);
            DESC("Jump to %s", op);
        }
        if (IS("JSR"))                            DESC("Call subroutine at %s (pushes return address - 1)", op);
        if (IS("BEQ"))                            DESC("Branch to %s if equal / zero (Z set)", op);
        if (IS("BNE"))                            DESC("Branch to %s if not equal / not zero (Z clear)", op);
        if (IS("BCS"))                            DESC("Branch to %s if carry set (C=1: unsigned >=)", op);
        if (IS("BCC"))                            DESC("Branch to %s if carry clear (C=0: unsigned <)", op);
        if (IS("BMI"))                            DESC("Branch to %s if negative (N set)", op);
        if (IS("BPL"))                            DESC("Branch to %s if positive (N clear)", op);
        if (IS("BVS"))                            DESC("Branch to %s if overflow set (V=1)", op);
        if (IS("BVC"))                            DESC("Branch to %s if overflow clear (V=0)", op);
        if (IS("BRA"))                            DESC("Branch to %s", op);
    }
    else
    {
        if (IS("INC"))                            DESC("Increment A by 1");
        if (IS("DEC"))                            DESC("Decrement A by 1");
    }
    #undef IS
    #undef DESC
    for (unsigned i = 0; i < sizeof(mnemonicDescs) / sizeof(mnemonicDescs[0]); i++)
        if (strcmp(mnemonicDescs[i].mnem, mnem) == 0)
        {
            // Undocumented ops keep their table text; an operand is appended so the target shows.
            if (op[0] && t[0])
            {
                snprintf(out, sizeof(out), "%s (on %s)", mnemonicDescs[i].desc, t);
                return (out);
            }
            return (mnemonicDescs[i].desc);
        }
    return (NULL);
}
int m6502DisasmOne(void *ctx, uint16_t addr, t_M6502DisRead rd, char *buf, int bufLen)
{
    if (g_m6502DisCmos)
    {
        uint8_t op0 = rd(ctx, addr);
        for (unsigned ci = 0; ci < sizeof(cmosOps) / sizeof(cmosOps[0]); ci++)
        {
            if (cmosOps[ci].op != op0)
                continue;
            if (cmosOps[ci].mode == M_ZPI)
            {
                snprintf(buf, bufLen, "%s ($%02X)", cmosOps[ci].mnem, rd(ctx, (uint16_t)(addr + 1)));
                return (2);
            }
            // Reuse the standard formatter through a stack-local table entry.
            t_M6502Opcode e2 = { cmosOps[ci].mnem, (t_M6502AddrMode) cmosOps[ci].mode, false };
            (void) e2;
            return (m6502DisasmFmt(ctx, addr, rd, buf, bufLen, &e2));
        }
    }
    if (!buf || bufLen <= 0 || !rd)
        return (0);

    uint8_t op = rd(ctx, addr);
    return (m6502DisasmFmt(ctx, addr, rd, buf, bufLen, &opcodeTable[op]));
}

// Shared formatter: renders one instruction from an opcode-table entry (the CMOS overlay above
// feeds it stack-local entries for the opcodes it redefines).
static int m6502DisasmFmt(void *ctx, uint16_t addr, t_M6502DisRead rd, char *buf, int bufLen,
                          const t_M6502Opcode *e)
{
    const char *flag = e->undocumented ? "*" : "";
    uint8_t lo = rd(ctx, (uint16_t) (addr + 1));
    uint8_t hi = rd(ctx, (uint16_t) (addr + 2));
    uint16_t nn = (uint16_t) (lo | (hi << 8));

    switch (e->mode)
    {
    case M_IMP:
        snprintf(buf, bufLen, "%s%s", flag, e->mnemonic);
        break;

    case M_ACC:
        // The accumulator form is written with an explicit A operand so it is distinguishable from
        // the memory forms when re-assembled.
        snprintf(buf, bufLen, "%s%s a", flag, e->mnemonic);
        break;

    case M_IMM:
        snprintf(buf, bufLen, "%s%s #$%02X", flag, e->mnemonic, lo);
        break;

    case M_ZP:
        snprintf(buf, bufLen, "%s%s $%02X", flag, e->mnemonic, lo);
        break;

    case M_ZPX:
        snprintf(buf, bufLen, "%s%s $%02X,x", flag, e->mnemonic, lo);
        break;

    case M_ZPY:
        snprintf(buf, bufLen, "%s%s $%02X,y", flag, e->mnemonic, lo);
        break;

    case M_IZX:
        snprintf(buf, bufLen, "%s%s ($%02X,x)", flag, e->mnemonic, lo);
        break;

    case M_IZY:
        snprintf(buf, bufLen, "%s%s ($%02X),y", flag, e->mnemonic, lo);
        break;

    case M_ABS:
        snprintf(buf, bufLen, "%s%s $%04X", flag, e->mnemonic, nn);
        break;

    case M_ABX:
        snprintf(buf, bufLen, "%s%s $%04X,x", flag, e->mnemonic, nn);
        break;

    case M_ABY:
        snprintf(buf, bufLen, "%s%s $%04X,y", flag, e->mnemonic, nn);
        break;

    case M_IND:
        snprintf(buf, bufLen, "%s%s ($%04X)", flag, e->mnemonic, nn);
        break;

    case M_REL:
        // The branch displacement is relative to the address of the NEXT instruction, so the target
        // is addr + 2 + signed displacement. Print the resolved target — that is what a reader
        // wants, and the assembler below accepts it back in the same form.
        snprintf(buf, bufLen, "%s%s $%04X", flag, e->mnemonic, (uint16_t) (addr + 2 + (int8_t) lo));
        break;

    default:
        snprintf(buf, bufLen, "???");
        break;
    }

    return (modeLen[e->mode]);
}

int m6502InstrLen(uint8_t opcode)
{
    return (modeLen[opcodeTable[opcode].mode]);
}

bool m6502IsSubroutineCall(uint8_t opcode)
{
    return (opcode == 0x20);  // JSR abs — the only call instruction the 6502 has.
}

// ---------------------------------------------------------------------------
// Assembler
// ---------------------------------------------------------------------------

// Parse a numeric operand. Accepts the 6502 conventions ($ prefix for hex, % for binary) as well as
// the Z80-style trailing 'h' and C-style 0x that the Z80 assembler in dbgsh.c takes, so a user
// moving between the two shells does not have to change habits.
static bool asmParseNum(const char *s, uint16_t *val)
{
    if (!s || !*s)
        return (false);

    char *end;
    unsigned long v;

    if (*s == '$')
    {
        if (!s[1])
            return (false);
        v = strtoul(s + 1, &end, 16);
        if (*end != '\0')
            return (false);
        *val = (uint16_t) v;
        return (true);
    }

    if (*s == '%')
    {
        if (!s[1])
            return (false);
        v = strtoul(s + 1, &end, 2);
        if (*end != '\0')
            return (false);
        *val = (uint16_t) v;
        return (true);
    }

    // Trailing 'h' hex: strip it and parse as hex.
    int len = (int) strlen(s);
    if (len > 1 && tolower((unsigned char) s[len - 1]) == 'h')
    {
        char tmp[16];
        if (len - 1 >= (int) sizeof(tmp))
            return (false);
        memcpy(tmp, s, len - 1);
        tmp[len - 1] = '\0';
        v = strtoul(tmp, &end, 16);
        if (*end != '\0')
            return (false);
        *val = (uint16_t) v;
        return (true);
    }

    // 0x prefix or plain decimal via strtoul auto-detect.
    v = strtoul(s, &end, 0);
    if (*end != '\0')
        return (false);
    *val = (uint16_t) v;
    return (true);
}

// True when the operand text was written in a form that forces a 16-bit (absolute) operand even
// though the value fits in a byte, i.e. "$0012" rather than "$12". Without this, "lda $0012" would
// silently assemble as zero page and change the instruction's length and timing.
static bool operandForcesAbsolute(const char *s)
{
    if (*s == '$')
        return (strlen(s + 1) > 2);
    if (*s == '%')
        return (strlen(s + 1) > 8);

    int len = (int) strlen(s);
    if (len > 1 && tolower((unsigned char) s[len - 1]) == 'h')
        return (len - 1 > 2);
    if (len > 2 && s[0] == '0' && tolower((unsigned char) s[1]) == 'x')
        return (len - 2 > 2);

    return (false);  // Decimal — size is chosen from the value.
}

// Find the opcode implementing mnemonic+mode. Returns -1 if that combination does not exist.
// Documented encodings are preferred: several mnemonics (NOP, SBC) have both a documented and an
// undocumented opcode for the same mode, and the assembler must emit the documented one.
static int findOpcode(const char *mnemonic, t_M6502AddrMode mode)
{
    int undocMatch = -1;

    for (int op = 0; op < 256; op++)
    {
        if (opcodeTable[op].mode != mode)
            continue;
        if (strcasecmp(opcodeTable[op].mnemonic, mnemonic) != 0)
            continue;

        if (!opcodeTable[op].undocumented)
            return (op);
        if (undocMatch < 0)
            undocMatch = op;
    }

    return (undocMatch);
}

// True if this mnemonic exists only as a relative branch — used to decide whether "$nnnn" after a
// branch mnemonic is a target to convert to a displacement.
static bool mnemonicIsBranch(const char *mnemonic)
{
    for (int op = 0; op < 256; op++)
    {
        if (opcodeTable[op].mode == M_REL && strcasecmp(opcodeTable[op].mnemonic, mnemonic) == 0)
            return (true);
    }
    return (false);
}

int m6502AsmOneLine(const char *line, uint8_t *out, uint16_t curAddr)
{
    char buf[M6502DIS_LINE_MAX];

    if (!line || !out)
        return (-1);

    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    // Strip a comment, either the 6502 ';' or a C++ style '//'.
    for (char *p = buf; *p; p++)
    {
        if (*p == ';' || (p[0] == '/' && p[1] == '/'))
        {
            *p = '\0';
            break;
        }
    }

    // Drop the leading '*' undocumented marker the disassembler prints, so its output can be fed
    // straight back in.
    char *src = buf;
    while (*src == ' ' || *src == '\t')
        src++;
    if (*src == '*')
        src++;

    // Split into the mnemonic and the (single) operand. The 6502 has at most one operand, so
    // everything after the first whitespace run is the operand, with all internal whitespace
    // removed — this lets "lda ( $12 ) , y" parse the same as "lda ($12),y".
    char mnemonic[8];
    char operand[M6502DIS_LINE_MAX];
    int mi = 0;

    while (*src && *src != ' ' && *src != '\t' && mi < (int) sizeof(mnemonic) - 1)
        mnemonic[mi++] = (char) tolower((unsigned char) *src++);
    mnemonic[mi] = '\0';
    if (mi == 0)
        return (-1);

    int oi = 0;
    while (*src && oi < (int) sizeof(operand) - 1)
    {
        if (*src != ' ' && *src != '\t')
            operand[oi++] = (char) tolower((unsigned char) *src);
        src++;
    }
    operand[oi] = '\0';

    t_M6502AddrMode mode;
    uint16_t value = 0;
    bool haveValue = false;
    char numText[M6502DIS_LINE_MAX];

    // Work out the addressing mode from the shape of the operand.
    if (operand[0] == '\0')
    {
        mode = M_IMP;
    }
    else if (strcmp(operand, "a") == 0)
    {
        mode = M_ACC;
    }
    else if (operand[0] == '#')
    {
        mode = M_IMM;
        if (!asmParseNum(operand + 1, &value))
            return (-1);
        if (value > 0xFF)
            return (-1);
        haveValue = true;
    }
    else if (operand[0] == '(')
    {
        // Indirect forms: ($nn,x)  ($nn),y  ($nnnn)
        const char *close = strchr(operand, ')');
        if (!close)
            return (-1);

        size_t inner = (size_t) (close - operand - 1);
        if (inner == 0 || inner >= sizeof(numText))
            return (-1);
        memcpy(numText, operand + 1, inner);
        numText[inner] = '\0';

        if (strcmp(close, "),y") == 0)
        {
            // ($nn),y — indirect indexed. Always a zero page pointer.
            mode = M_IZY;
            if (!asmParseNum(numText, &value) || value > 0xFF)
                return (-1);
        }
        else if (*(close + 1) == '\0')
        {
            // Either ($nn,x) — indexed indirect — or ($nnnn) — the JMP indirect form.
            size_t n = strlen(numText);
            if (n > 2 && strcmp(numText + n - 2, ",x") == 0)
            {
                numText[n - 2] = '\0';
                mode = M_IZX;
                if (!asmParseNum(numText, &value) || value > 0xFF)
                    return (-1);
            }
            else
            {
                mode = M_IND;
                if (!asmParseNum(numText, &value))
                    return (-1);
            }
        }
        else
        {
            return (-1);
        }
        haveValue = true;
    }
    else
    {
        // Direct forms: $nn / $nnnn, optionally ,x or ,y. Whether it is zero page or absolute
        // depends both on the value and on how it was written (see operandForcesAbsolute).
        strncpy(numText, operand, sizeof(numText) - 1);
        numText[sizeof(numText) - 1] = '\0';

        char index = '\0';
        size_t n = strlen(numText);
        if (n > 2 && numText[n - 2] == ',')
        {
            index = numText[n - 1];
            if (index != 'x' && index != 'y')
                return (-1);
            numText[n - 2] = '\0';
        }

        if (!asmParseNum(numText, &value))
            return (-1);
        haveValue = true;

        bool zeroPage = (value <= 0xFF) && !operandForcesAbsolute(numText);

        if (index == 'x')
            mode = zeroPage ? M_ZPX : M_ABX;
        else if (index == 'y')
            mode = zeroPage ? M_ZPY : M_ABY;
        else
            mode = zeroPage ? M_ZP : M_ABS;

        // A branch mnemonic's operand is a target address, not an operand value — the encoding is
        // always relative regardless of how the address was written.
        if (mnemonicIsBranch(mnemonic))
            mode = M_REL;
    }

    // Resolve the encoding, with the fallbacks a 6502 programmer expects.
    int opcode = findOpcode(mnemonic, mode);

    if (opcode < 0 && mode == M_ZP)
        opcode = findOpcode(mnemonic, (mode = M_ABS));   // No zero page form (e.g. JMP, JSR).
    if (opcode < 0 && mode == M_ZPX)
        opcode = findOpcode(mnemonic, (mode = M_ABX));
    if (opcode < 0 && mode == M_ZPY)
        opcode = findOpcode(mnemonic, (mode = M_ABY));
    if (opcode < 0 && mode == M_ACC)
        opcode = findOpcode(mnemonic, (mode = M_IMP));   // Bare "asl" meaning "asl a".
    if (opcode < 0 && mode == M_IMP)
        opcode = findOpcode(mnemonic, (mode = M_ACC));

    if (opcode < 0)
        return (-1);

    // Emit.
    out[0] = (uint8_t) opcode;

    switch (mode)
    {
    case M_IMP:
    case M_ACC:
        return (1);

    case M_IMM:
    case M_ZP:
    case M_ZPX:
    case M_ZPY:
    case M_IZX:
    case M_IZY:
        if (!haveValue)
            return (-1);
        out[1] = (uint8_t) value;
        return (2);

    case M_ABS:
    case M_ABX:
    case M_ABY:
    case M_IND:
        if (!haveValue)
            return (-1);
        out[1] = (uint8_t) (value & 0xFF);
        out[2] = (uint8_t) (value >> 8);
        return (3);

    case M_REL:
        {
            // Convert the absolute target into the signed displacement from the address of the next
            // instruction. Out-of-range targets are an error rather than a silent wrap — a branch
            // that lands somewhere unintended is far worse than a rejected line.
            if (!haveValue)
                return (-1);
            int32_t disp = (int32_t) value - (int32_t) (curAddr + 2);
            if (disp < -128 || disp > 127)
                return (-1);
            out[1] = (uint8_t) (int8_t) disp;
            return (2);
        }

    default:
        return (-1);
    }
}
