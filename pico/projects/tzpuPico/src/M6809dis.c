/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809dis.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Motorola MC6809 / Hitachi HD6309 disassembler and single-line assembler.
//                  Provides the CPU-specific half of the debug shell's 'dis' and 'asm' commands for
//                  the pico6809, matching M6502dis.c in API, behaviour and output style.
//
//                  The opcode map was generated from the tables in XRoar's trace disassemblers
//                  (mc6809_trace.c, hd6309_trace.c), which are the test oracle for this module (see
//                  src/test/M6809/m6809dis_test.c), so the names, addressing modes and lengths agree
//                  with XRoar for every opcode on pages 0, $10 and $11 of both CPUs. It is stored
//                  compactly because it lives in flash:
//                    - page 0 is a dense 256-entry table of 16-bit words (mnemonic index, mode,
//                      undocumented flag) describing the MC6809;
//                    - two rules derive most of the rest: the HD6309 drops the MC6809's
//                      undocumented page-0 opcodes, and on the MC6809 the undocumented page $10/$11
//                      opcodes $00-$0F and $40-$7F mirror page 0;
//                    - a sorted exception list holds everything else (the real page $10/$11
//                      instructions and the HD6309 additions).
//
//                  Undocumented MC6809 opcodes are shown with a leading '*' and XRoar's names
//                  (*NEG, *NGC, *LSRA, *CLA2, *HCF, *STXI, ...), the convention M6502dis.c uses for
//                  the NMOS 6502. Opcodes XRoar leaves unnamed, and everything the HD6309 does not
//                  define (it traps them), are shown as FCB over the bytes XRoar's tracer would
//                  consume. So are instructions the CPU cannot execute as written: an illegal
//                  indexed post-byte (MC6809: [,R+] [,-R] and modes 7/A/E/non-indirect F;
//                  HD6309: [,-R]), a TFR/EXG register code the MC6809 does not have, a TFM register
//                  above S, and bit-operation register code 3.
//
//                  Reads go through a caller-supplied callback rather than a CPU handle, so this
//                  module has no dependency on M6809CPU and can be exercised by the host-side test
//                  suite in src/test/M6809. Only the bytes the instruction occupies are read, so a
//                  physical-bus disassembly never touches the byte after it.
// Credits:         Opcode map and undocumented names: XRoar, (c) 2005-2025 Ciaran Anscomb, GPLv3+.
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

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "M6809dis.h"

// Addressing modes / operand shapes. Every opcode has exactly one; together with the indexed
// post-byte it fixes both the instruction length and how the operand is printed.
enum
{
    MD_INH = 0, // Inherent           — no operand                      (NOP, NEGA)
    MD_IMM8,    // 8-bit immediate    — #$nn                            (LDA #$12)
    MD_IMM16,   // 16-bit immediate   — #$nnnn                          (LDD #$1234)
    MD_IMM32,   // 32-bit immediate   — #$nnnnnnnn, HD6309              (LDQ #$12345678)
    MD_DIR,     // Direct page        — <$nn                            (LDA <$12)
    MD_EXT,     // Extended           — $nnnn                           (LDA $1234)
    MD_IDX,     // Indexed            — post-byte (+0..2 bytes)          (LDA 5,X / [,Y++])
    MD_REL8,    // 8-bit relative     — resolved target                 (BNE $1234)
    MD_REL16,   // 16-bit relative    — resolved target                 (LBRA $1234)
    MD_STKS,    // PSHS/PULS list     — post-byte register mask         (PSHS A,B,X,PC)
    MD_STKU,    // PSHU/PULU list     — as above, bit 6 = S             (PULU D,S)
    MD_REG,     // Register pair      — post-byte hi/lo nibbles         (TFR X,Y / ADDR A,B)
    MD_TFM,     // Block move         — register pair, form = opcode&3  (TFM X+,Y+)
    MD_BIT,     // Bit operation      — post-byte + direct address      (BAND A,1,2,<$12)
    MD_IMDIR,   // Immediate+direct   — HD6309 AIM/OIM/EIM/TIM          (AIM #$12,<$34)
    MD_IMIDX,   // Immediate+indexed                                    (AIM #$12,5,X)
    MD_IMEXT,   // Immediate+extended                                   (AIM #$12,$1234)
    MD_COUNT
};

// Operand bytes after the opcode, before any indexed-mode extension bytes.
static const uint8_t modeOperandLen[MD_COUNT] = {
    [MD_INH] = 0, [MD_IMM8] = 1, [MD_IMM16] = 2, [MD_IMM32] = 4, [MD_DIR] = 1, [MD_EXT] = 2,
    [MD_IDX] = 1, [MD_REL8] = 1, [MD_REL16] = 2, [MD_STKS] = 1, [MD_STKU] = 1, [MD_REG] = 1,
    [MD_TFM] = 1, [MD_BIT] = 2, [MD_IMDIR] = 2, [MD_IMIDX] = 2, [MD_IMEXT] = 3,
};

// A packed opcode entry: bits 0-7 mnemonic index (1-based, 0 = undefined), bits 8-12 mode, bit 13
// undocumented.
#define ENT_MN(e)       ((uint8_t) ((e) & 0xFF))
#define ENT_MODE(e)     ((uint8_t) (((e) >> 8) & 0x1F))
#define ENT_UNDOC       0x2000
#define E(mn, md)       ((uint16_t) ((mn) | (MD_##md << 8)))
#define U(mn, md)       ((uint16_t) (E(mn, md) | ENT_UNDOC))

// Exception list entry: page (0 = unprefixed, 1 = $10, 2 = $11) and the CPUs it applies to.
typedef struct
{
    uint8_t  op;
    uint8_t  pg;    // bits 0-1 page, bit 2 MC6809, bit 3 HD6309
    uint16_t ent;   // packed entry, 0 = undefined on that CPU
} t_M6809Sparse;
#define MODEL_09        1
#define MODEL_63        2
#define MODEL_ANY       3
#define PG(p, m)        ((uint8_t) ((p) | ((m) << 2)))

// ---------------------------------------------------------------------------
// Opcode tables - generated from XRoar's trace disassembler tables by
// src/test/M6809/m6809dis_gentables.py (regenerate rather than hand-edit; the test checks them).
// ---------------------------------------------------------------------------
// The 226 mnemonics, both CPUs, official and undocumented, in alphabetical order.
#define M6809_MNEMONICS \
    X(ABX) X(ADCA) X(ADCB) X(ADCD) X(ADCR) X(ADDA) X(ADDB) X(ADDD) X(ADDE) X(ADDF) \
    X(ADDR) X(ADDW) X(AIM) X(ANDA) X(ANDB) X(ANDCC) X(ANDD) X(ANDR) X(ASR) X(ASRA) \
    X(ASRB) X(ASRD) X(BAND) X(BCC) X(BCS) X(BEOR) X(BEQ) X(BGE) X(BGT) X(BHI) \
    X(BIAND) X(BIEOR) X(BIOR) X(BITA) X(BITB) X(BITD) X(BITMD) X(BLE) X(BLS) X(BLT) \
    X(BMI) X(BNE) X(BOR) X(BPL) X(BRA) X(BRN) X(BSR) X(BVC) X(BVS) X(CLA2) \
    X(CLB2) X(CLR) X(CLRA) X(CLRB) X(CLRD) X(CLRE) X(CLRF) X(CLRW) X(CMPA) X(CMPB) \
    X(CMPD) X(CMPE) X(CMPF) X(CMPR) X(CMPS) X(CMPU) X(CMPW) X(CMPX) X(CMPY) X(COM) \
    X(COMA) X(COMB) X(COMD) X(COME) X(COMF) X(COMW) X(CWAI) X(DAA) X(DEC) X(DECA) \
    X(DECB) X(DECD) X(DECE) X(DECF) X(DECW) X(DIVD) X(DIVQ) X(DSCA) X(DSCB) X(EIM) \
    X(EORA) X(EORB) X(EORD) X(EORR) X(EXG) X(HCF) X(INC) X(INCA) X(INCB) X(INCD) \
    X(INCE) X(INCF) X(INCW) X(JMP) X(JSR) X(LACC) X(LBCC) X(LBCS) X(LBEQ) X(LBGE) \
    X(LBGT) X(LBHI) X(LBLE) X(LBLS) X(LBLT) X(LBMI) X(LBNE) X(LBPL) X(LBRA) X(LBRN) \
    X(LBSR) X(LBVC) X(LBVS) X(LDA) X(LDB) X(LDBT) X(LDD) X(LDE) X(LDF) X(LDMD) \
    X(LDQ) X(LDS) X(LDU) X(LDW) X(LDX) X(LDY) X(LEAS) X(LEAU) X(LEAX) X(LEAY) \
    X(LSL) X(LSLA) X(LSLB) X(LSLD) X(LSR) X(LSRA) X(LSRB) X(LSRD) X(LSRW) X(MUL) \
    X(MULD) X(NEG) X(NEGA) X(NEGB) X(NEGD) X(NGC) X(NGCA) X(NGCB) X(NOP) X(OIM) \
    X(ORA) X(ORB) X(ORCC) X(ORD) X(ORR) X(PSHS) X(PSHSW) X(PSHU) X(PSHUW) X(PULS) \
    X(PULSW) X(PULU) X(PULUW) X(ROL) X(ROLA) X(ROLB) X(ROLD) X(ROLW) X(ROR) X(RORA) \
    X(RORB) X(RORD) X(RORW) X(RTI) X(RTS) X(SBCA) X(SBCB) X(SBCD) X(SBCR) X(SEX) \
    X(SEXW) X(STA) X(STB) X(STBT) X(STD) X(STE) X(STF) X(STQ) X(STS) X(STU) \
    X(STUI) X(STW) X(STX) X(STXI) X(STY) X(SUBA) X(SUBB) X(SUBD) X(SUBE) X(SUBF) \
    X(SUBR) X(SUBW) X(SWI) X(SWI2) X(SWI3) X(SYNC) X(TFM) X(TFR) X(TIM) X(TST) \
    X(TSTA) X(TSTB) X(TSTD) X(TSTE) X(TSTF) X(TSTW)

enum { MN_NONE = 0,
#define X(n) MN_##n,
    M6809_MNEMONICS
#undef X
    MN_COUNT };

// The names themselves, NUL terminated (the longest is five characters).
static const char mnemPool[MN_COUNT - 1][6] = {
#define X(n) #n,
    M6809_MNEMONICS
#undef X
};

// Page 0: the MC6809 map, all 256 opcodes (0 = undefined, U() = undocumented).
static const uint16_t page0[256] = {
    E(MN_NEG,DIR),     U(MN_NEG,DIR),     U(MN_NGC,DIR),     E(MN_COM,DIR),     // 00-03
    E(MN_LSR,DIR),     U(MN_LSR,DIR),     E(MN_ROR,DIR),     E(MN_ASR,DIR),     // 04-07
    E(MN_LSL,DIR),     E(MN_ROL,DIR),     E(MN_DEC,DIR),     U(MN_DEC,DIR),     // 08-0B
    E(MN_INC,DIR),     E(MN_TST,DIR),     E(MN_JMP,DIR),     E(MN_CLR,DIR),     // 0C-0F
    0,                 0,                 E(MN_NOP,INH),     E(MN_SYNC,INH),    // 10-13
    0,                 0,                 E(MN_LBRA,REL16),  E(MN_LBSR,REL16),  // 14-17
    U(MN_LACC,INH),    E(MN_DAA,INH),     E(MN_ORCC,IMM8),   0,                 // 18-1B
    E(MN_ANDCC,IMM8),  E(MN_SEX,INH),     E(MN_EXG,REG),     E(MN_TFR,REG),     // 1C-1F
    E(MN_BRA,REL8),    E(MN_BRN,REL8),    E(MN_BHI,REL8),    E(MN_BLS,REL8),    // 20-23
    E(MN_BCC,REL8),    E(MN_BCS,REL8),    E(MN_BNE,REL8),    E(MN_BEQ,REL8),    // 24-27
    E(MN_BVC,REL8),    E(MN_BVS,REL8),    E(MN_BPL,REL8),    E(MN_BMI,REL8),    // 28-2B
    E(MN_BGE,REL8),    E(MN_BLT,REL8),    E(MN_BGT,REL8),    E(MN_BLE,REL8),    // 2C-2F
    E(MN_LEAX,IDX),    E(MN_LEAY,IDX),    E(MN_LEAS,IDX),    E(MN_LEAU,IDX),    // 30-33
    E(MN_PSHS,STKS),   E(MN_PULS,STKS),   E(MN_PSHU,STKU),   E(MN_PULU,STKU),   // 34-37
    0,                 E(MN_RTS,INH),     E(MN_ABX,INH),     E(MN_RTI,INH),     // 38-3B
    E(MN_CWAI,IMM8),   E(MN_MUL,INH),     0,                 E(MN_SWI,INH),     // 3C-3F
    E(MN_NEGA,INH),    U(MN_NEGA,INH),    U(MN_NGCA,INH),    E(MN_COMA,INH),    // 40-43
    E(MN_LSRA,INH),    U(MN_LSRA,INH),    E(MN_RORA,INH),    E(MN_ASRA,INH),    // 44-47
    E(MN_LSLA,INH),    E(MN_ROLA,INH),    E(MN_DECA,INH),    U(MN_DECA,INH),    // 48-4B
    E(MN_INCA,INH),    E(MN_TSTA,INH),    U(MN_CLA2,INH),    E(MN_CLRA,INH),    // 4C-4F
    E(MN_NEGB,INH),    U(MN_NEGB,INH),    U(MN_NGCB,INH),    E(MN_COMB,INH),    // 50-53
    E(MN_LSRB,INH),    U(MN_LSRB,INH),    E(MN_RORB,INH),    E(MN_ASRB,INH),    // 54-57
    E(MN_LSLB,INH),    E(MN_ROLB,INH),    E(MN_DECB,INH),    U(MN_DECB,INH),    // 58-5B
    E(MN_INCB,INH),    E(MN_TSTB,INH),    U(MN_CLB2,INH),    E(MN_CLRB,INH),    // 5C-5F
    E(MN_NEG,IDX),     U(MN_NEG,IDX),     U(MN_NGC,IDX),     E(MN_COM,IDX),     // 60-63
    E(MN_LSR,IDX),     U(MN_LSR,IDX),     E(MN_ROR,IDX),     E(MN_ASR,IDX),     // 64-67
    E(MN_LSL,IDX),     E(MN_ROL,IDX),     E(MN_DEC,IDX),     U(MN_DEC,IDX),     // 68-6B
    E(MN_INC,IDX),     E(MN_TST,IDX),     E(MN_JMP,IDX),     E(MN_CLR,IDX),     // 6C-6F
    E(MN_NEG,EXT),     U(MN_NEG,EXT),     U(MN_NGC,EXT),     E(MN_COM,EXT),     // 70-73
    E(MN_LSR,EXT),     U(MN_LSR,EXT),     E(MN_ROR,EXT),     E(MN_ASR,EXT),     // 74-77
    E(MN_LSL,EXT),     E(MN_ROL,EXT),     E(MN_DEC,EXT),     U(MN_DEC,EXT),     // 78-7B
    E(MN_INC,EXT),     E(MN_TST,EXT),     E(MN_JMP,EXT),     E(MN_CLR,EXT),     // 7C-7F
    E(MN_SUBA,IMM8),   E(MN_CMPA,IMM8),   E(MN_SBCA,IMM8),   E(MN_SUBD,IMM16),  // 80-83
    E(MN_ANDA,IMM8),   E(MN_BITA,IMM8),   E(MN_LDA,IMM8),    U(MN_DSCA,IMM8),   // 84-87
    E(MN_EORA,IMM8),   E(MN_ADCA,IMM8),   E(MN_ORA,IMM8),    E(MN_ADDA,IMM8),   // 88-8B
    E(MN_CMPX,IMM16),  E(MN_BSR,REL8),    E(MN_LDX,IMM16),   U(MN_STXI,IMM8),   // 8C-8F
    E(MN_SUBA,DIR),    E(MN_CMPA,DIR),    E(MN_SBCA,DIR),    E(MN_SUBD,DIR),    // 90-93
    E(MN_ANDA,DIR),    E(MN_BITA,DIR),    E(MN_LDA,DIR),     E(MN_STA,DIR),     // 94-97
    E(MN_EORA,DIR),    E(MN_ADCA,DIR),    E(MN_ORA,DIR),     E(MN_ADDA,DIR),    // 98-9B
    E(MN_CMPX,DIR),    E(MN_JSR,DIR),     E(MN_LDX,DIR),     E(MN_STX,DIR),     // 9C-9F
    E(MN_SUBA,IDX),    E(MN_CMPA,IDX),    E(MN_SBCA,IDX),    E(MN_SUBD,IDX),    // A0-A3
    E(MN_ANDA,IDX),    E(MN_BITA,IDX),    E(MN_LDA,IDX),     E(MN_STA,IDX),     // A4-A7
    E(MN_EORA,IDX),    E(MN_ADCA,IDX),    E(MN_ORA,IDX),     E(MN_ADDA,IDX),    // A8-AB
    E(MN_CMPX,IDX),    E(MN_JSR,IDX),     E(MN_LDX,IDX),     E(MN_STX,IDX),     // AC-AF
    E(MN_SUBA,EXT),    E(MN_CMPA,EXT),    E(MN_SBCA,EXT),    E(MN_SUBD,EXT),    // B0-B3
    E(MN_ANDA,EXT),    E(MN_BITA,EXT),    E(MN_LDA,EXT),     E(MN_STA,EXT),     // B4-B7
    E(MN_EORA,EXT),    E(MN_ADCA,EXT),    E(MN_ORA,EXT),     E(MN_ADDA,EXT),    // B8-BB
    E(MN_CMPX,EXT),    E(MN_JSR,EXT),     E(MN_LDX,EXT),     E(MN_STX,EXT),     // BC-BF
    E(MN_SUBB,IMM8),   E(MN_CMPB,IMM8),   E(MN_SBCB,IMM8),   E(MN_ADDD,IMM16),  // C0-C3
    E(MN_ANDB,IMM8),   E(MN_BITB,IMM8),   E(MN_LDB,IMM8),    U(MN_DSCB,IMM8),   // C4-C7
    E(MN_EORB,IMM8),   E(MN_ADCB,IMM8),   E(MN_ORB,IMM8),    E(MN_ADDB,IMM8),   // C8-CB
    E(MN_LDD,IMM16),   U(MN_HCF,INH),     E(MN_LDU,IMM16),   U(MN_STUI,IMM8),   // CC-CF
    E(MN_SUBB,DIR),    E(MN_CMPB,DIR),    E(MN_SBCB,DIR),    E(MN_ADDD,DIR),    // D0-D3
    E(MN_ANDB,DIR),    E(MN_BITB,DIR),    E(MN_LDB,DIR),     E(MN_STB,DIR),     // D4-D7
    E(MN_EORB,DIR),    E(MN_ADCB,DIR),    E(MN_ORB,DIR),     E(MN_ADDB,DIR),    // D8-DB
    E(MN_LDD,DIR),     E(MN_STD,DIR),     E(MN_LDU,DIR),     E(MN_STU,DIR),     // DC-DF
    E(MN_SUBB,IDX),    E(MN_CMPB,IDX),    E(MN_SBCB,IDX),    E(MN_ADDD,IDX),    // E0-E3
    E(MN_ANDB,IDX),    E(MN_BITB,IDX),    E(MN_LDB,IDX),     E(MN_STB,IDX),     // E4-E7
    E(MN_EORB,IDX),    E(MN_ADCB,IDX),    E(MN_ORB,IDX),     E(MN_ADDB,IDX),    // E8-EB
    E(MN_LDD,IDX),     E(MN_STD,IDX),     E(MN_LDU,IDX),     E(MN_STU,IDX),     // EC-EF
    E(MN_SUBB,EXT),    E(MN_CMPB,EXT),    E(MN_SBCB,EXT),    E(MN_ADDD,EXT),    // F0-F3
    E(MN_ANDB,EXT),    E(MN_BITB,EXT),    E(MN_LDB,EXT),     E(MN_STB,EXT),     // F4-F7
    E(MN_EORB,EXT),    E(MN_ADCB,EXT),    E(MN_ORB,EXT),     E(MN_ADDB,EXT),    // F8-FB
    E(MN_LDD,EXT),     E(MN_STD,EXT),     E(MN_LDU,EXT),     E(MN_STU,EXT),     // FC-FF
};

// Exceptions to the rules in opLookup(), sorted by page then opcode.
static const t_M6809Sparse sparse[216] = {
    {0x01, PG(0, MODEL_63), E(MN_OIM,IMDIR)},
    {0x02, PG(0, MODEL_63), E(MN_AIM,IMDIR)},
    {0x05, PG(0, MODEL_63), E(MN_EIM,IMDIR)},
    {0x0B, PG(0, MODEL_63), E(MN_TIM,IMDIR)},
    {0x14, PG(0, MODEL_63), E(MN_SEXW,INH)},
    {0x61, PG(0, MODEL_63), E(MN_OIM,IMIDX)},
    {0x62, PG(0, MODEL_63), E(MN_AIM,IMIDX)},
    {0x65, PG(0, MODEL_63), E(MN_EIM,IMIDX)},
    {0x6B, PG(0, MODEL_63), E(MN_TIM,IMIDX)},
    {0x71, PG(0, MODEL_63), E(MN_OIM,IMEXT)},
    {0x72, PG(0, MODEL_63), E(MN_AIM,IMEXT)},
    {0x75, PG(0, MODEL_63), E(MN_EIM,IMEXT)},
    {0x7B, PG(0, MODEL_63), E(MN_TIM,IMEXT)},
    {0xCD, PG(0, MODEL_63), E(MN_LDQ,IMM32)},
    {0x20, PG(1, MODEL_09), U(MN_LBRA,REL16)},
    {0x21, PG(1, MODEL_ANY), E(MN_LBRN,REL16)},
    {0x22, PG(1, MODEL_ANY), E(MN_LBHI,REL16)},
    {0x23, PG(1, MODEL_ANY), E(MN_LBLS,REL16)},
    {0x24, PG(1, MODEL_ANY), E(MN_LBCC,REL16)},
    {0x25, PG(1, MODEL_ANY), E(MN_LBCS,REL16)},
    {0x26, PG(1, MODEL_ANY), E(MN_LBNE,REL16)},
    {0x27, PG(1, MODEL_ANY), E(MN_LBEQ,REL16)},
    {0x28, PG(1, MODEL_ANY), E(MN_LBVC,REL16)},
    {0x29, PG(1, MODEL_ANY), E(MN_LBVS,REL16)},
    {0x2A, PG(1, MODEL_ANY), E(MN_LBPL,REL16)},
    {0x2B, PG(1, MODEL_ANY), E(MN_LBMI,REL16)},
    {0x2C, PG(1, MODEL_ANY), E(MN_LBGE,REL16)},
    {0x2D, PG(1, MODEL_ANY), E(MN_LBLT,REL16)},
    {0x2E, PG(1, MODEL_ANY), E(MN_LBGT,REL16)},
    {0x2F, PG(1, MODEL_ANY), E(MN_LBLE,REL16)},
    {0x30, PG(1, MODEL_63), E(MN_ADDR,REG)},
    {0x31, PG(1, MODEL_63), E(MN_ADCR,REG)},
    {0x32, PG(1, MODEL_63), E(MN_SUBR,REG)},
    {0x33, PG(1, MODEL_63), E(MN_SBCR,REG)},
    {0x34, PG(1, MODEL_63), E(MN_ANDR,REG)},
    {0x35, PG(1, MODEL_63), E(MN_ORR,REG)},
    {0x36, PG(1, MODEL_63), E(MN_EORR,REG)},
    {0x37, PG(1, MODEL_63), E(MN_CMPR,REG)},
    {0x38, PG(1, MODEL_63), E(MN_PSHSW,INH)},
    {0x39, PG(1, MODEL_63), E(MN_PULSW,INH)},
    {0x3A, PG(1, MODEL_63), E(MN_PSHUW,INH)},
    {0x3B, PG(1, MODEL_63), E(MN_PULUW,INH)},
    {0x3F, PG(1, MODEL_ANY), E(MN_SWI2,INH)},
    {0x40, PG(1, MODEL_63), E(MN_NEGD,INH)},
    {0x43, PG(1, MODEL_63), E(MN_COMD,INH)},
    {0x44, PG(1, MODEL_63), E(MN_LSRD,INH)},
    {0x46, PG(1, MODEL_63), E(MN_RORD,INH)},
    {0x47, PG(1, MODEL_63), E(MN_ASRD,INH)},
    {0x48, PG(1, MODEL_63), E(MN_LSLD,INH)},
    {0x49, PG(1, MODEL_63), E(MN_ROLD,INH)},
    {0x4A, PG(1, MODEL_63), E(MN_DECD,INH)},
    {0x4C, PG(1, MODEL_63), E(MN_INCD,INH)},
    {0x4D, PG(1, MODEL_63), E(MN_TSTD,INH)},
    {0x4F, PG(1, MODEL_63), E(MN_CLRD,INH)},
    {0x53, PG(1, MODEL_63), E(MN_COMW,INH)},
    {0x54, PG(1, MODEL_63), E(MN_LSRW,INH)},
    {0x56, PG(1, MODEL_63), E(MN_RORW,INH)},
    {0x59, PG(1, MODEL_63), E(MN_ROLW,INH)},
    {0x5A, PG(1, MODEL_63), E(MN_DECW,INH)},
    {0x5C, PG(1, MODEL_63), E(MN_INCW,INH)},
    {0x5D, PG(1, MODEL_63), E(MN_TSTW,INH)},
    {0x5F, PG(1, MODEL_63), E(MN_CLRW,INH)},
    {0x80, PG(1, MODEL_63), E(MN_SUBW,IMM16)},
    {0x81, PG(1, MODEL_63), E(MN_CMPW,IMM16)},
    {0x82, PG(1, MODEL_63), E(MN_SBCD,IMM16)},
    {0x83, PG(1, MODEL_ANY), E(MN_CMPD,IMM16)},
    {0x84, PG(1, MODEL_63), E(MN_ANDD,IMM16)},
    {0x85, PG(1, MODEL_63), E(MN_BITD,IMM16)},
    {0x86, PG(1, MODEL_63), E(MN_LDW,IMM16)},
    {0x88, PG(1, MODEL_63), E(MN_EORD,IMM16)},
    {0x89, PG(1, MODEL_63), E(MN_ADCD,IMM16)},
    {0x8A, PG(1, MODEL_63), E(MN_ORD,IMM16)},
    {0x8B, PG(1, MODEL_63), E(MN_ADDW,IMM16)},
    {0x8C, PG(1, MODEL_ANY), E(MN_CMPY,IMM16)},
    {0x8E, PG(1, MODEL_ANY), E(MN_LDY,IMM16)},
    {0x90, PG(1, MODEL_63), E(MN_SUBW,DIR)},
    {0x91, PG(1, MODEL_63), E(MN_CMPW,DIR)},
    {0x92, PG(1, MODEL_63), E(MN_SBCD,DIR)},
    {0x93, PG(1, MODEL_ANY), E(MN_CMPD,DIR)},
    {0x94, PG(1, MODEL_63), E(MN_ANDD,DIR)},
    {0x95, PG(1, MODEL_63), E(MN_BITD,DIR)},
    {0x96, PG(1, MODEL_63), E(MN_LDW,DIR)},
    {0x97, PG(1, MODEL_63), E(MN_STW,DIR)},
    {0x98, PG(1, MODEL_63), E(MN_EORD,DIR)},
    {0x99, PG(1, MODEL_63), E(MN_ADCD,DIR)},
    {0x9A, PG(1, MODEL_63), E(MN_ORD,DIR)},
    {0x9B, PG(1, MODEL_63), E(MN_ADDW,DIR)},
    {0x9C, PG(1, MODEL_ANY), E(MN_CMPY,DIR)},
    {0x9E, PG(1, MODEL_ANY), E(MN_LDY,DIR)},
    {0x9F, PG(1, MODEL_ANY), E(MN_STY,DIR)},
    {0xA0, PG(1, MODEL_63), E(MN_SUBW,IDX)},
    {0xA1, PG(1, MODEL_63), E(MN_CMPW,IDX)},
    {0xA2, PG(1, MODEL_63), E(MN_SBCD,IDX)},
    {0xA3, PG(1, MODEL_ANY), E(MN_CMPD,IDX)},
    {0xA4, PG(1, MODEL_63), E(MN_ANDD,IDX)},
    {0xA5, PG(1, MODEL_63), E(MN_BITD,IDX)},
    {0xA6, PG(1, MODEL_63), E(MN_LDW,IDX)},
    {0xA7, PG(1, MODEL_63), E(MN_STW,IDX)},
    {0xA8, PG(1, MODEL_63), E(MN_EORD,IDX)},
    {0xA9, PG(1, MODEL_63), E(MN_ADCD,IDX)},
    {0xAA, PG(1, MODEL_63), E(MN_ORD,IDX)},
    {0xAB, PG(1, MODEL_63), E(MN_ADDW,IDX)},
    {0xAC, PG(1, MODEL_ANY), E(MN_CMPY,IDX)},
    {0xAE, PG(1, MODEL_ANY), E(MN_LDY,IDX)},
    {0xAF, PG(1, MODEL_ANY), E(MN_STY,IDX)},
    {0xB0, PG(1, MODEL_63), E(MN_SUBW,EXT)},
    {0xB1, PG(1, MODEL_63), E(MN_CMPW,EXT)},
    {0xB2, PG(1, MODEL_63), E(MN_SBCD,EXT)},
    {0xB3, PG(1, MODEL_ANY), E(MN_CMPD,EXT)},
    {0xB4, PG(1, MODEL_63), E(MN_ANDD,EXT)},
    {0xB5, PG(1, MODEL_63), E(MN_BITD,EXT)},
    {0xB6, PG(1, MODEL_63), E(MN_LDW,EXT)},
    {0xB7, PG(1, MODEL_63), E(MN_STW,EXT)},
    {0xB8, PG(1, MODEL_63), E(MN_EORD,EXT)},
    {0xB9, PG(1, MODEL_63), E(MN_ADCD,EXT)},
    {0xBA, PG(1, MODEL_63), E(MN_ORD,EXT)},
    {0xBB, PG(1, MODEL_63), E(MN_ADDW,EXT)},
    {0xBC, PG(1, MODEL_ANY), E(MN_CMPY,EXT)},
    {0xBE, PG(1, MODEL_ANY), E(MN_LDY,EXT)},
    {0xBF, PG(1, MODEL_ANY), E(MN_STY,EXT)},
    {0xCE, PG(1, MODEL_ANY), E(MN_LDS,IMM16)},
    {0xDC, PG(1, MODEL_63), E(MN_LDQ,DIR)},
    {0xDD, PG(1, MODEL_63), E(MN_STQ,DIR)},
    {0xDE, PG(1, MODEL_ANY), E(MN_LDS,DIR)},
    {0xDF, PG(1, MODEL_ANY), E(MN_STS,DIR)},
    {0xEC, PG(1, MODEL_63), E(MN_LDQ,IDX)},
    {0xED, PG(1, MODEL_63), E(MN_STQ,IDX)},
    {0xEE, PG(1, MODEL_ANY), E(MN_LDS,IDX)},
    {0xEF, PG(1, MODEL_ANY), E(MN_STS,IDX)},
    {0xFC, PG(1, MODEL_63), E(MN_LDQ,EXT)},
    {0xFD, PG(1, MODEL_63), E(MN_STQ,EXT)},
    {0xFE, PG(1, MODEL_ANY), E(MN_LDS,EXT)},
    {0xFF, PG(1, MODEL_ANY), E(MN_STS,EXT)},
    {0x30, PG(2, MODEL_63), E(MN_BAND,BIT)},
    {0x31, PG(2, MODEL_63), E(MN_BIAND,BIT)},
    {0x32, PG(2, MODEL_63), E(MN_BOR,BIT)},
    {0x33, PG(2, MODEL_63), E(MN_BIOR,BIT)},
    {0x34, PG(2, MODEL_63), E(MN_BEOR,BIT)},
    {0x35, PG(2, MODEL_63), E(MN_BIEOR,BIT)},
    {0x36, PG(2, MODEL_63), E(MN_LDBT,BIT)},
    {0x37, PG(2, MODEL_63), E(MN_STBT,BIT)},
    {0x38, PG(2, MODEL_63), E(MN_TFM,TFM)},
    {0x39, PG(2, MODEL_63), E(MN_TFM,TFM)},
    {0x3A, PG(2, MODEL_63), E(MN_TFM,TFM)},
    {0x3B, PG(2, MODEL_63), E(MN_TFM,TFM)},
    {0x3C, PG(2, MODEL_63), E(MN_BITMD,IMM8)},
    {0x3D, PG(2, MODEL_63), E(MN_LDMD,IMM8)},
    {0x3F, PG(2, MODEL_ANY), E(MN_SWI3,INH)},
    {0x43, PG(2, MODEL_63), E(MN_COME,INH)},
    {0x4A, PG(2, MODEL_63), E(MN_DECE,INH)},
    {0x4C, PG(2, MODEL_63), E(MN_INCE,INH)},
    {0x4D, PG(2, MODEL_63), E(MN_TSTE,INH)},
    {0x4F, PG(2, MODEL_63), E(MN_CLRE,INH)},
    {0x53, PG(2, MODEL_63), E(MN_COMF,INH)},
    {0x5A, PG(2, MODEL_63), E(MN_DECF,INH)},
    {0x5C, PG(2, MODEL_63), E(MN_INCF,INH)},
    {0x5D, PG(2, MODEL_63), E(MN_TSTF,INH)},
    {0x5F, PG(2, MODEL_63), E(MN_CLRF,INH)},
    {0x80, PG(2, MODEL_63), E(MN_SUBE,IMM8)},
    {0x81, PG(2, MODEL_63), E(MN_CMPE,IMM8)},
    {0x83, PG(2, MODEL_ANY), E(MN_CMPU,IMM16)},
    {0x86, PG(2, MODEL_63), E(MN_LDE,IMM8)},
    {0x8B, PG(2, MODEL_63), E(MN_ADDE,IMM8)},
    {0x8C, PG(2, MODEL_ANY), E(MN_CMPS,IMM16)},
    {0x8D, PG(2, MODEL_63), E(MN_DIVD,IMM8)},
    {0x8E, PG(2, MODEL_63), E(MN_DIVQ,IMM16)},
    {0x8F, PG(2, MODEL_63), E(MN_MULD,IMM16)},
    {0x90, PG(2, MODEL_63), E(MN_SUBE,DIR)},
    {0x91, PG(2, MODEL_63), E(MN_CMPE,DIR)},
    {0x93, PG(2, MODEL_ANY), E(MN_CMPU,DIR)},
    {0x96, PG(2, MODEL_63), E(MN_LDE,DIR)},
    {0x97, PG(2, MODEL_63), E(MN_STE,DIR)},
    {0x9B, PG(2, MODEL_63), E(MN_ADDE,DIR)},
    {0x9C, PG(2, MODEL_ANY), E(MN_CMPS,DIR)},
    {0x9D, PG(2, MODEL_63), E(MN_DIVD,DIR)},
    {0x9E, PG(2, MODEL_63), E(MN_DIVQ,DIR)},
    {0x9F, PG(2, MODEL_63), E(MN_MULD,DIR)},
    {0xA0, PG(2, MODEL_63), E(MN_SUBE,IDX)},
    {0xA1, PG(2, MODEL_63), E(MN_CMPE,IDX)},
    {0xA3, PG(2, MODEL_ANY), E(MN_CMPU,IDX)},
    {0xA6, PG(2, MODEL_63), E(MN_LDE,IDX)},
    {0xA7, PG(2, MODEL_63), E(MN_STE,IDX)},
    {0xAB, PG(2, MODEL_63), E(MN_ADDE,IDX)},
    {0xAC, PG(2, MODEL_ANY), E(MN_CMPS,IDX)},
    {0xAD, PG(2, MODEL_63), E(MN_DIVD,IDX)},
    {0xAE, PG(2, MODEL_63), E(MN_DIVQ,IDX)},
    {0xAF, PG(2, MODEL_63), E(MN_MULD,IDX)},
    {0xB0, PG(2, MODEL_63), E(MN_SUBE,EXT)},
    {0xB1, PG(2, MODEL_63), E(MN_CMPE,EXT)},
    {0xB3, PG(2, MODEL_ANY), E(MN_CMPU,EXT)},
    {0xB6, PG(2, MODEL_63), E(MN_LDE,EXT)},
    {0xB7, PG(2, MODEL_63), E(MN_STE,EXT)},
    {0xBB, PG(2, MODEL_63), E(MN_ADDE,EXT)},
    {0xBC, PG(2, MODEL_ANY), E(MN_CMPS,EXT)},
    {0xBD, PG(2, MODEL_63), E(MN_DIVD,EXT)},
    {0xBE, PG(2, MODEL_63), E(MN_DIVQ,EXT)},
    {0xBF, PG(2, MODEL_63), E(MN_MULD,EXT)},
    {0xC0, PG(2, MODEL_63), E(MN_SUBF,IMM8)},
    {0xC1, PG(2, MODEL_63), E(MN_CMPF,IMM8)},
    {0xC6, PG(2, MODEL_63), E(MN_LDF,IMM8)},
    {0xCB, PG(2, MODEL_63), E(MN_ADDF,IMM8)},
    {0xD0, PG(2, MODEL_63), E(MN_SUBF,DIR)},
    {0xD1, PG(2, MODEL_63), E(MN_CMPF,DIR)},
    {0xD6, PG(2, MODEL_63), E(MN_LDF,DIR)},
    {0xD7, PG(2, MODEL_63), E(MN_STF,DIR)},
    {0xDB, PG(2, MODEL_63), E(MN_ADDF,DIR)},
    {0xE0, PG(2, MODEL_63), E(MN_SUBF,IDX)},
    {0xE1, PG(2, MODEL_63), E(MN_CMPF,IDX)},
    {0xE6, PG(2, MODEL_63), E(MN_LDF,IDX)},
    {0xE7, PG(2, MODEL_63), E(MN_STF,IDX)},
    {0xEB, PG(2, MODEL_63), E(MN_ADDF,IDX)},
    {0xF0, PG(2, MODEL_63), E(MN_SUBF,EXT)},
    {0xF1, PG(2, MODEL_63), E(MN_CMPF,EXT)},
    {0xF6, PG(2, MODEL_63), E(MN_LDF,EXT)},
    {0xF7, PG(2, MODEL_63), E(MN_STF,EXT)},
    {0xFB, PG(2, MODEL_63), E(MN_ADDF,EXT)},
};

#define SPARSE_COUNT    ((int) (sizeof(sparse) / sizeof(sparse[0])))

// Register names by TFR/EXG/inter-register nibble. On the MC6809 codes 6, 7 and C-F do not exist;
// on the HD6309 6 = W, 7 = V, C and D are both the zero register, E = E, F = F.
static const char regNames[16][3] = {
    "D", "X", "Y", "U", "S", "PC", "W", "V", "A", "B", "CC", "DP", "0", "0", "E", "F",
};

// PSHS/PULS/PSHU/PULU post-byte bits, bit 0 first. Bit 6 is U for the S stack and S for the U one.
static const char stackNames[8][3] = { "CC", "A", "B", "DP", "X", "Y", "U", "PC" };

// Index registers by post-byte bits 5-6.
static const char idxRegs[] = "XYUS";

// ---------------------------------------------------------------------------
// Opcode lookup and instruction decode (shared by the disassembler, instrLen and isCall)
// ---------------------------------------------------------------------------

// The undocumented MC6809 page $10/$11 opcodes that behave as their page-0 counterpart: $00-$0F and
// $40-$7F, except the JMP slots $0E, $6E and $7E, which XRoar leaves undefined.
static bool isMirrored(uint8_t op)
{
    return ((op <= 0x0F || (op >= 0x40 && op <= 0x7F)) && op != 0x0E && op != 0x6E && op != 0x7E);
}

// Packed entry for an opcode on a page, or 0 if the CPU does not define it.
static uint16_t opLookup(uint8_t page, uint8_t op, bool h6309)
{
    uint8_t modelBit = h6309 ? MODEL_63 : MODEL_09;

    // The exception list is sorted by page then opcode, so the scan stops as soon as it passes the
    // slot; page-0 lookups touch only the first dozen entries.
    for (int i = 0; i < SPARSE_COUNT; i++)
    {
        uint8_t p = sparse[i].pg & 3;
        if (p > page || (p == page && sparse[i].op > op))
            break;
        if (p == page && sparse[i].op == op && ((sparse[i].pg >> 2) & modelBit))
            return (sparse[i].ent);
    }

    if (page == 0)
    {
        uint16_t e = page0[op];
        return ((h6309 && (e & ENT_UNDOC)) ? 0 : e);
    }
    if (!h6309 && isMirrored(op) && page0[op])
        return ((uint16_t) (page0[op] | ENT_UNDOC));
    return (0);
}

// Extra bytes an indexed post-byte adds after itself.
static int idxExtra(uint8_t pb, bool h6309)
{
    if (!(pb & 0x80))
        return (0);
    if (h6309)
    {
        if (pb == 0xAF || pb == 0xB0)                                   // n16,W  [n16,W]
            return (2);
        if (pb == 0x8F || pb == 0x90 || pb == 0xCF || pb == 0xD0 || pb == 0xEF || pb == 0xF0)
            return (0);                                                 // ,W  ,W++  ,--W  and [ ]
    }
    uint8_t m = pb & 0x0F;
    return ((m == 0x8 || m == 0xC) ? 1 : (m == 0x9 || m == 0xD || m == 0xF) ? 2 : 0);
}

// True if the post-byte is a defined indexed mode on this CPU.
static bool idxLegal(uint8_t pb, bool h6309)
{
    if (!(pb & 0x80))
        return (true);                                                  // 5-bit offset

    uint8_t m   = pb & 0x0F;
    bool    ind = (pb & 0x10) != 0;
    if (h6309)
    {
        // The MC6809's holes are all filled by the W modes and E/F/W accumulator offsets, except
        // [,-R], which is illegal on both.
        return (!(ind && m == 0x2));
    }
    if (ind && (m == 0x0 || m == 0x2))                                  // [,R+]  [,-R]
        return (false);
    if (m == 0x7 || m == 0xA || m == 0xE || (m == 0xF && !ind))
        return (false);
    return (true);
}

// Byte source for the decoder: either a caller array (instrLen/isCall) or the read callback, read
// lazily and only as far as the decode needs.
typedef struct
{
    void            *ctx;
    t_M6809DisRead   rd;
    const uint8_t   *arr;
    uint16_t         addr;
    uint8_t          n;
    uint8_t          b[M6809DIS_MAX_BYTES];
} t_Fetch;

static uint8_t fb(t_Fetch *f, int i)
{
    if (i < 0 || i >= M6809DIS_MAX_BYTES)               // bound for the compiler's range analysis too.
        return (0);
    while (f->n <= i && f->n < M6809DIS_MAX_BYTES)
    {
        f->b[f->n] = f->arr ? f->arr[f->n] : f->rd(f->ctx, (uint16_t) (f->addr + f->n));
        f->n++;
    }
    return (f->b[i]);
}

static uint16_t fw(t_Fetch *f, int i)
{
    return ((uint16_t) ((fb(f, i) << 8) | fb(f, i + 1)));
}

typedef struct
{
    uint16_t ent;       // packed opcode entry, 0 if undefined
    uint8_t  page;      // 0, 1 ($10) or 2 ($11)
    uint8_t  opPos;     // index of the opcode byte (1 after a prefix)
    uint8_t  pbPos;     // index of the first operand byte (the post-byte for indexed modes)
    uint8_t  len;       // instruction length in bytes
    bool     valid;     // false: the CPU does not define this instruction, print as FCB
} t_Dec;

// Work out what the instruction is and how long it is. Reads at most three bytes (prefix, opcode,
// post-byte), which is what lets m6809InstrLen() work from the first three.
static void decode(t_Fetch *f, bool h6309, t_Dec *d)
{
    uint8_t b0 = fb(f, 0);

    d->page  = 0;
    d->opPos = 0;
    d->valid = true;
    if (b0 == 0x10 || b0 == 0x11)
    {
        uint8_t b1 = fb(f, 1);
        if (b1 == 0x10 || b1 == 0x11)
        {
            // A chained prefix: the CPU just carries on to the next byte (the last prefix wins), so
            // the redundant one is shown on its own and the listing resumes at the real prefix.
            d->ent   = 0;
            d->len   = 1;
            d->valid = false;
            return;
        }
        d->page  = (uint8_t) (b0 - 0x0F);
        d->opPos = 1;
    }

    d->ent = opLookup(d->page, fb(f, d->opPos), h6309);
    if (!d->ent)
    {
        d->len   = (uint8_t) (d->opPos + 1);
        d->valid = false;
        return;
    }

    uint8_t md = ENT_MODE(d->ent);
    d->pbPos = (uint8_t) (d->opPos + 1);
    d->len   = (uint8_t) (d->pbPos + modeOperandLen[md]);

    switch (md)
    {
    case MD_IDX:
    case MD_IMIDX:
        {
            int     at = d->pbPos + (md == MD_IMIDX ? 1 : 0);
            uint8_t pb = fb(f, at);
            d->len   = (uint8_t) (d->len + idxExtra(pb, h6309));
            d->valid = idxLegal(pb, h6309);
        }
        break;

    case MD_REG:
        if (!h6309)
        {
            uint8_t pb = fb(f, d->pbPos);
            uint8_t hi = pb >> 4, lo = pb & 0x0F;
            d->valid = ((hi <= 5 || (hi >= 8 && hi <= 11)) && (lo <= 5 || (lo >= 8 && lo <= 11)));
        }
        break;

    case MD_TFM:
        {
            uint8_t pb = fb(f, d->pbPos);
            d->valid = ((pb >> 4) <= 4 && (pb & 0x0F) <= 4);
        }
        break;

    case MD_BIT:
        d->valid = ((fb(f, d->pbPos) >> 6) != 3);
        break;

    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// Disassembler
// ---------------------------------------------------------------------------

// Indexed operand text. pbPos is the post-byte's index, end the address after the instruction
// (the base of a PC-relative offset).
static void fmtIndexed(char *o, size_t n, t_Fetch *f, int pbPos, uint16_t end, bool h6309)
{
    uint8_t     pb   = fb(f, pbPos);
    char        r    = idxRegs[(pb >> 5) & 3];
    bool        ind  = (pb & 0x10) != 0;
    const char *pre  = ind ? "[" : "";
    const char *post = ind ? "]" : "";

    if (!(pb & 0x80))
    {
        // 5-bit offset, printed in decimal. "0,X" is this form; the no-offset form is ",X".
        snprintf(o, n, "%d,%c", (int) (pb & 0x0F) - (int) (pb & 0x10), r);
        return;
    }

    if (h6309)
    {
        switch (pb)
        {
        case 0x8F: snprintf(o, n, ",W");                           return;
        case 0x90: snprintf(o, n, "[,W]");                         return;
        case 0xAF: snprintf(o, n, "$%04X,W", fw(f, pbPos + 1));    return;
        case 0xB0: snprintf(o, n, "[$%04X,W]", fw(f, pbPos + 1));  return;
        case 0xCF: snprintf(o, n, ",W++");                         return;
        case 0xD0: snprintf(o, n, "[,W++]");                       return;
        case 0xEF: snprintf(o, n, ",--W");                         return;
        case 0xF0: snprintf(o, n, "[,--W]");                       return;
        default:   break;
        }
    }

    switch (pb & 0x0F)
    {
    case 0x0: snprintf(o, n, "%s,%c+%s",   pre, r, post); break;
    case 0x1: snprintf(o, n, "%s,%c++%s",  pre, r, post); break;
    case 0x2: snprintf(o, n, "%s,-%c%s",   pre, r, post); break;
    case 0x3: snprintf(o, n, "%s,--%c%s",  pre, r, post); break;
    case 0x4: snprintf(o, n, "%s,%c%s",    pre, r, post); break;
    case 0x5: snprintf(o, n, "%sB,%c%s",   pre, r, post); break;
    case 0x6: snprintf(o, n, "%sA,%c%s",   pre, r, post); break;
    case 0x7: snprintf(o, n, "%sE,%c%s",   pre, r, post); break;
    case 0xA: snprintf(o, n, "%sF,%c%s",   pre, r, post); break;
    case 0xB: snprintf(o, n, "%sD,%c%s",   pre, r, post); break;
    case 0xE: snprintf(o, n, "%sW,%c%s",   pre, r, post); break;

    case 0x8:
        {
            // 8-bit offset, signed hex. When it would fit the 5-bit form (which has no indirect
            // version) it is marked '<' so the assembler keeps the 8-bit encoding.
            int v = (int8_t) fb(f, pbPos + 1);
            snprintf(o, n, "%s%s%s$%02X,%c%s", pre, (!ind && v >= -16 && v <= 15) ? "<" : "",
                     v < 0 ? "-" : "", (unsigned) (v < 0 ? -v : v), r, post);
        }
        break;

    case 0x9:
        // 16-bit offset: four hex digits, which the assembler takes as "16 bits" whatever the value.
        snprintf(o, n, "%s$%04X,%c%s", pre, fw(f, pbPos + 1), r, post);
        break;

    case 0xC:
        snprintf(o, n, "%s$%04X,PCR%s", pre, (uint16_t) (end + (int8_t) fb(f, pbPos + 1)), post);
        break;

    case 0xD:
        {
            // Marked '>' when the target is also reachable from the one-byte-shorter 8-bit form.
            uint16_t tgt = (uint16_t) (end + fw(f, pbPos + 1));
            int16_t  alt = (int16_t) (uint16_t) (tgt - (uint16_t) (end - 1));
            snprintf(o, n, "%s%s$%04X,PCR%s", pre, (alt >= -128 && alt <= 127) ? ">" : "", tgt, post);
        }
        break;

    case 0xF:
    default:
        snprintf(o, n, "[$%04X]", fw(f, pbPos + 1));
        break;
    }
}

int m6809DisasmOne(void *ctx, uint16_t addr, t_M6809DisRead rd, char *buf, int bufLen, uint8_t model)
{
    if (!buf || bufLen <= 0 || !rd)
        return (0);

    bool    h6309 = (model == M6809_MODEL_HD6309);
    t_Fetch f     = { ctx, rd, NULL, addr, 0, { 0 } };
    t_Dec   d;
    char    txt[M6809DIS_TEXT_MAX + 16];
    char    opd[M6809DIS_TEXT_MAX];

    decode(&f, h6309, &d);

    if (!d.valid)
    {
        int k = snprintf(txt, sizeof(txt), "FCB $%02X", fb(&f, 0));
        for (int i = 1; i < d.len; i++)
            k += snprintf(txt + k, sizeof(txt) - (size_t) k, ",$%02X", fb(&f, i));
        snprintf(buf, (size_t) bufLen, "%s", txt);
        return (d.len);
    }

    uint8_t  md  = ENT_MODE(d.ent);
    int      p   = d.pbPos;
    uint16_t end = (uint16_t) (addr + d.len);
    opd[0] = '\0';

    switch (md)
    {
    case MD_INH:
        break;
    case MD_IMM8:
        snprintf(opd, sizeof(opd), "#$%02X", fb(&f, p));
        break;
    case MD_IMM16:
        snprintf(opd, sizeof(opd), "#$%04X", fw(&f, p));
        break;
    case MD_IMM32:
        snprintf(opd, sizeof(opd), "#$%04X%04X", fw(&f, p), fw(&f, p + 2));
        break;
    case MD_DIR:
        snprintf(opd, sizeof(opd), "<$%02X", fb(&f, p));
        break;
    case MD_EXT:
        snprintf(opd, sizeof(opd), "$%04X", fw(&f, p));
        break;
    case MD_IDX:
        fmtIndexed(opd, sizeof(opd), &f, p, end, h6309);
        break;
    case MD_REL8:
        snprintf(opd, sizeof(opd), "$%04X", (uint16_t) (end + (int8_t) fb(&f, p)));
        break;
    case MD_REL16:
        snprintf(opd, sizeof(opd), "$%04X", (uint16_t) (end + fw(&f, p)));
        break;

    case MD_STKS:
    case MD_STKU:
        {
            // Pushed order, CC first. An empty mask prints as a bare mnemonic.
            uint8_t pb = fb(&f, p);
            int     k  = 0;
            for (int i = 0; i < 8; i++)
            {
                if (!(pb & (1 << i)))
                    continue;
                const char *nm = (i == 6 && md == MD_STKU) ? "S" : stackNames[i];
                k += snprintf(opd + k, sizeof(opd) - (size_t) k, "%s%s", k ? "," : "", nm);
            }
        }
        break;

    case MD_REG:
        {
            uint8_t pb = fb(&f, p);
            snprintf(opd, sizeof(opd), "%s,%s", regNames[pb >> 4], regNames[pb & 0x0F]);
        }
        break;

    case MD_TFM:
        {
            // $1138 R+,R+   $1139 R-,R-   $113A R+,R   $113B R,R+
            static const char srcInc[4] = { '+', '-', '+', 0 };
            static const char dstInc[4] = { '+', '-', 0, '+' };
            uint8_t pb  = fb(&f, p);
            uint8_t v   = fb(&f, d.opPos) & 3;
            char    s[2] = { srcInc[v], 0 }, t[2] = { dstInc[v], 0 };
            snprintf(opd, sizeof(opd), "%s%s,%s%s", regNames[pb >> 4], s, regNames[pb & 0x0F], t);
        }
        break;

    case MD_BIT:
        {
            // register, memory bit (post-byte bits 5-3), register bit (bits 2-0), direct address -
            // XRoar's operand order.
            static const char bitRegs[3][3] = { "CC", "A", "B" };
            uint8_t pb = fb(&f, p);
            snprintf(opd, sizeof(opd), "%s,%u,%u,<$%02X", bitRegs[pb >> 6], (unsigned) ((pb >> 3) & 7),
                     (unsigned) (pb & 7), fb(&f, p + 1));
        }
        break;

    case MD_IMDIR:
        snprintf(opd, sizeof(opd), "#$%02X,<$%02X", fb(&f, p), fb(&f, p + 1));
        break;
    case MD_IMEXT:
        snprintf(opd, sizeof(opd), "#$%02X,$%04X", fb(&f, p), fw(&f, p + 1));
        break;
    case MD_IMIDX:
        {
            int k = snprintf(opd, sizeof(opd), "#$%02X,", fb(&f, p));
            fmtIndexed(opd + k, sizeof(opd) - (size_t) k, &f, p + 1, end, h6309);
        }
        break;

    default:
        break;
    }

    snprintf(txt, sizeof(txt), "%s%s%s%s", (d.ent & ENT_UNDOC) ? "*" : "", mnemPool[ENT_MN(d.ent) - 1],
             opd[0] ? " " : "", opd);
    snprintf(buf, (size_t) bufLen, "%s", txt);
    return (d.len);
}

int m6809InstrLen(const uint8_t *bytes, uint8_t model)
{
    if (!bytes)
        return (0);
    t_Fetch f = { NULL, NULL, bytes, 0, 0, { 0 } };
    t_Dec   d;
    decode(&f, model == M6809_MODEL_HD6309, &d);
    return (d.len);
}

bool m6809IsSubroutineCall(const uint8_t *bytes, uint8_t model)
{
    if (!bytes)
        return (false);
    t_Fetch f = { NULL, NULL, bytes, 0, 0, { 0 } };
    t_Dec   d;
    decode(&f, model == M6809_MODEL_HD6309, &d);
    if (!d.valid || d.page != 0)
        return (false);
    // LBSR, BSR, JSR <dp, JSR indexed, JSR extended. SWI/SWI2/SWI3 are deliberately not calls (see
    // M6809dis.h).
    uint8_t op = bytes[0];
    return (op == 0x17 || op == 0x8D || op == 0x9D || op == 0xAD || op == 0xBD);
}

// ---------------------------------------------------------------------------
// Mnemonic descriptions
// ---------------------------------------------------------------------------

// Templates: %r = the register named by the mnemonic's suffix (or, for the unary memory forms,
// the operand), %o = the operand in words, %a = the operand as written.
//
// Families: base mnemonic + register suffix (LDA, LDX, LDQ, NEGA, NEG <$12, ...).
static const struct { char base[4]; uint8_t unary; const char *tmpl; } descFamilies[] = {
    {"LD",  0, "Load %r from %o"},
    {"ST",  0, "Store %r into %o"},
    {"CMP", 0, "Compare %r with %o (flags only)"},
    {"SUB", 0, "%r = %r - %o"},
    {"SBC", 0, "%r = %r - %o - carry"},
    {"ADD", 0, "%r = %r + %o"},
    {"ADC", 0, "%r = %r + %o + carry"},
    {"AND", 0, "%r = %r AND %o"},
    {"OR",  0, "%r = %r OR %o"},
    {"EOR", 0, "%r = %r XOR %o"},
    {"BIT", 0, "Test %r AND %o (flags only)"},
    {"LEA", 0, "%r = the address %a (no memory access)"},
    {"NEG", 1, "Negate %r (two's complement)"},
    {"NGC", 1, "Negate %r with carry (undocumented)"},
    {"COM", 1, "Invert all bits of %r"},
    {"LSR", 1, "Shift %r right, 0 into the top bit, bit 0 to carry"},
    {"ROR", 1, "Rotate %r right through carry"},
    {"ASR", 1, "Shift %r right keeping the sign, bit 0 to carry"},
    {"LSL", 1, "Shift %r left, 0 into bit 0, top bit to carry"},
    {"ROL", 1, "Rotate %r left through carry"},
    {"DEC", 1, "Decrement %r"},
    {"INC", 1, "Increment %r"},
    {"TST", 1, "Test %r: set N and Z, clear V"},
    {"CLR", 1, "Clear %r to zero"},
};

// Everything else, by exact mnemonic.
static const struct { char mnem[6]; const char *tmpl; } descExact[] = {
    {"ABX",   "X = X + B (unsigned)"},
    {"ANDCC", "CC = CC AND %o (clears flags)"},
    {"ORCC",  "CC = CC OR %o (sets flags)"},
    {"CWAI",  "CC = CC AND %o, stack everything, wait for an interrupt"},
    {"DAA",   "Decimal-adjust A after a BCD add"},
    {"MUL",   "D = A * B (unsigned)"},
    {"NOP",   "No operation"},
    {"SYNC",  "Stop until an interrupt line goes active"},
    {"SEX",   "Sign-extend B into A (D = B)"},
    {"SEXW",  "Sign-extend W into D (Q = W)"},
    {"EXG",   "Exchange registers %a"},
    {"TFR",   "Copy register (first to second): %a"},
    {"JMP",   "Jump to %a"},
    {"JSR",   "Call subroutine at %a"},
    {"BSR",   "Call subroutine at %a (8-bit relative)"},
    {"LBSR",  "Call subroutine at %a (16-bit relative)"},
    {"RTS",   "Return from subroutine"},
    {"RTI",   "Return from interrupt (unstack the saved registers)"},
    {"SWI",   "Software interrupt (stack all, vector $FFFA)"},
    {"SWI2",  "Software interrupt 2 (stack all, vector $FFF4)"},
    {"SWI3",  "Software interrupt 3 (stack all, vector $FFF2)"},
    {"PSHS",  "Push %a onto the S stack"},
    {"PULS",  "Pull %a from the S stack"},
    {"PSHU",  "Push %a onto the U stack"},
    {"PULU",  "Pull %a from the U stack"},
    {"PSHSW", "Push W onto the S stack"},
    {"PULSW", "Pull W from the S stack"},
    {"PSHUW", "Push W onto the U stack"},
    {"PULUW", "Pull W from the U stack"},
    {"ADDR",  "Register add, second += first: %a"},
    {"ADCR",  "Register add with carry, second += first + C: %a"},
    {"SUBR",  "Register subtract, second -= first: %a"},
    {"SBCR",  "Register subtract with borrow, second -= first + C: %a"},
    {"ANDR",  "Register AND, second &= first: %a"},
    {"ORR",   "Register OR, second |= first: %a"},
    {"EORR",  "Register XOR, second ^= first: %a"},
    {"CMPR",  "Compare registers, second - first (flags only): %a"},
    {"TFM",   "Block move W bytes: %a"},
    {"BAND",  "Register bit = register bit AND memory bit: %a"},
    {"BIAND", "Register bit = register bit AND NOT memory bit: %a"},
    {"BOR",   "Register bit = register bit OR memory bit: %a"},
    {"BIOR",  "Register bit = register bit OR NOT memory bit: %a"},
    {"BEOR",  "Register bit = register bit XOR memory bit: %a"},
    {"BIEOR", "Register bit = register bit XOR NOT memory bit: %a"},
    {"LDBT",  "Load register bit from memory bit: %a"},
    {"STBT",  "Store register bit into memory bit: %a"},
    {"LDMD",  "MD = %o (bit 0 native mode, bit 1 FIRQ stacks all)"},
    {"BITMD", "Test MD trap flags against %o, then clear them"},
    {"DIVD",  "Signed D / %o: B = quotient, A = remainder"},
    {"DIVQ",  "Signed Q / %o: W = quotient, D = remainder"},
    {"MULD",  "Q = D * %o (signed)"},
    {"OIM",   "OR immediate into memory: %a"},
    {"AIM",   "AND immediate into memory: %a"},
    {"EIM",   "XOR immediate into memory: %a"},
    {"TIM",   "Test memory AND immediate (flags only): %a"},
    {"LACC",  "Undocumented: shift CC left under a mask"},
    {"CLA2",  "Clear A (undocumented duplicate of CLRA)"},
    {"CLB2",  "Clear B (undocumented duplicate of CLRB)"},
    {"DSCA",  "Undocumented: A op %o, result discarded"},
    {"DSCB",  "Undocumented: B op %o, result discarded"},
    {"STXI",  "Undocumented: store X over the next bytes"},
    {"STUI",  "Undocumented: store U over the next bytes"},
    {"HCF",   "Halt and catch fire: lock up until reset"},
    {"FCB",   "Data bytes - not an instruction on this CPU"},
};

// Branch conditions, by the two letters after B / LB.
static const struct { char cc[3]; const char *text; } descConds[] = {
    {"RA", "always"},                       {"RN", "never (a no-op)"},
    {"HI", "if higher (unsigned >)"},       {"LS", "if lower or same (unsigned <=)"},
    {"CC", "if carry clear (unsigned >=)"}, {"CS", "if carry set (unsigned <)"},
    {"NE", "if not equal (Z=0)"},           {"EQ", "if equal (Z=1)"},
    {"VC", "if no overflow (V=0)"},         {"VS", "if overflow (V=1)"},
    {"PL", "if plus (N=0)"},                {"MI", "if minus (N=1)"},
    {"GE", "if >= (signed)"},               {"LT", "if < (signed)"},
    {"GT", "if > (signed)"},                {"LE", "if <= (signed)"},
};

// The operand in words: "#$12" -> "the value $12", "<$12" -> "direct-page $12", "[...]" -> "the
// memory pointed to by ...", anything with a comma -> "memory at 5,X", else "memory $1234".
static void descOperand(const char *op, char *out, size_t n)
{
    size_t len = strlen(op);
    if (len == 0)
        out[0] = '\0';
    else if (op[0] == '#')
        snprintf(out, n, "the value %s", op + 1);
    else if (op[0] == '[' && len >= 2)
        snprintf(out, n, "the memory pointed to by %.*s", (int) len - 2, op + 1);
    else if (strchr(op, ','))
        snprintf(out, n, "memory at %s", op);
    else if (op[0] == '<')
        snprintf(out, n, "direct-page %s", op + 1);
    else
        snprintf(out, n, "memory %s", op);
}

static void descExpand(char *out, size_t n, const char *tmpl, const char *r, const char *o, const char *a)
{
    size_t k = 0;
    for (; *tmpl && k + 1 < n; tmpl++)
    {
        const char *ins = NULL;
        if (tmpl[0] == '%' && (tmpl[1] == 'r' || tmpl[1] == 'o' || tmpl[1] == 'a'))
        {
            ins = (tmpl[1] == 'r') ? r : (tmpl[1] == 'o') ? o : a;
            tmpl++;
        }
        if (ins)
            while (*ins && k + 1 < n)
                out[k++] = *ins++;
        else
            out[k++] = *tmpl;
    }
    out[k] = '\0';
}

// The description for a disassembled line - the mnemonic and the operand are both read, so a load
// says what goes where and a branch names its condition. A leading '*' (undocumented) is skipped.
// NULL when the mnemonic is unknown. Cold path - display only.
const char *m6809MnemonicDesc(const char *line)
{
    static char out[128];
    char        mnem[6], op[40], o[64];
    int         n = 0;

    if (line == NULL)
        return (NULL);
    while (*line == ' ' || *line == '\t')
        line++;
    if (*line == '*')
        line++;
    while (isalnum((unsigned char) *line) && n < 5)
        mnem[n++] = (char) toupper((unsigned char) *line++);
    mnem[n] = '\0';
    if (n == 0 || isalnum((unsigned char) *line))
        return (NULL);
    while (*line == ' ' || *line == '\t')
        line++;
    snprintf(op, sizeof(op), "%s", line);
    for (char *p = op + strlen(op); p > op && (p[-1] == ' ' || p[-1] == '\r' || p[-1] == '\n'); p--)
        p[-1] = '\0';
    descOperand(op, o, sizeof(o));

    for (unsigned i = 0; i < sizeof(descExact) / sizeof(descExact[0]); i++)
        if (strcmp(descExact[i].mnem, mnem) == 0)
        {
            descExpand(out, sizeof(out), descExact[i].tmpl, "", o, op);
            return (out);
        }

    // Branches: B<cc> and LB<cc>.
    {
        const char *cc = (mnem[0] == 'B') ? mnem + 1 : (mnem[0] == 'L' && mnem[1] == 'B') ? mnem + 2 : NULL;
        if (cc && strlen(cc) == 2)
            for (unsigned i = 0; i < sizeof(descConds) / sizeof(descConds[0]); i++)
                if (strcmp(descConds[i].cc, cc) == 0)
                {
                    snprintf(out, sizeof(out), "%sranch to %s %s", (cc == mnem + 2) ? "Long b" : "B", op,
                             descConds[i].text);
                    return (out);
                }
    }

    // Base + register suffix.
    for (unsigned i = 0; i < sizeof(descFamilies) / sizeof(descFamilies[0]); i++)
    {
        size_t bl = strlen(descFamilies[i].base);
        if (strncmp(mnem, descFamilies[i].base, bl) != 0)
            continue;
        const char *sfx = mnem + bl;
        char        reg[2] = { sfx[0], '\0' };
        if (sfx[0] && (sfx[1] || !strchr("ABDEFWXYUSQ", sfx[0])))
            continue;
        if (!sfx[0] && !(descFamilies[i].unary && op[0]))
            continue;
        descExpand(out, sizeof(out), descFamilies[i].tmpl, sfx[0] ? reg : o, o, op);
        // Capitalise a sentence that starts with a substituted operand ("memory at ..." -> "Memory").
        out[0] = (char) toupper((unsigned char) out[0]);
        return (out);
    }
    return (NULL);
}

// ---------------------------------------------------------------------------
// Assembler
// ---------------------------------------------------------------------------

// Parse a number: optional sign, then $hex, %binary, 0x hex, trailing-h hex or decimal. *wide is
// set when hex was written with more than two digits (or binary with more than eight), which the
// assembler takes as a request for a 16-bit operand - "$0012" is extended, "$12" direct.
static bool asmParseNum(const char *s, int64_t *val, bool *wide)
{
    bool   neg  = false;
    int    base = 10;
    size_t n;

    if (*s == '-' || *s == '+')
        neg = (*s++ == '-');
    n = strlen(s);
    if (n == 0)
        return (false);
    if (*s == '$')
        base = 16, s++, n--;
    else if (*s == '%')
        base = 2, s++, n--;
    else if (n > 2 && s[0] == '0' && s[1] == 'X')
        base = 16, s += 2, n -= 2;
    else if (n > 1 && s[n - 1] == 'H')
        base = 16, n--;
    if (n == 0)
        return (false);

    uint64_t v = 0;
    for (size_t i = 0; i < n; i++)
    {
        int c  = s[i];
        int dv = (c >= '0' && c <= '9') ? c - '0' : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : 99;
        if (dv >= base)
            return (false);
        v = v * (uint64_t) base + (uint64_t) dv;
        if (v > 0xFFFFFFFFull)
            return (false);
    }
    *val = neg ? -(int64_t) v : (int64_t) v;
    if (wide)
        *wide = (base == 16 && n > 2) || (base == 2 && n > 8);
    return (true);
}

// TFR/EXG/inter-register code for a register name, -1 if not a register on this CPU.
static int asmRegCode(const char *s, bool h6309)
{
    for (int i = 0; i < 16; i++)
    {
        if ((i == 6 || i == 7 || i >= 12) && !h6309)
            continue;
        if (strcmp(s, regNames[i]) == 0)
            return (i);
    }
    if (strcmp(s, "CCR") == 0)
        return (0xA);
    if (strcmp(s, "DPR") == 0)
        return (0xB);
    if (h6309 && strcmp(s, "Z") == 0)
        return (0xC);
    return (-1);
}

// Split s at commas into at most max tokens, in place. Returns the count, -1 if there are more.
static int asmSplit(char *s, char **tok, int max)
{
    int n = 0;
    for (;;)
    {
        if (n == max)
            return (-1);
        tok[n++] = s;
        char *c = strchr(s, ',');
        if (!c)
            return (n);
        *c = '\0';
        s = c + 1;
    }
}

// Direct or extended address. '<' forces direct (low byte taken), '>' forces extended; otherwise
// "$0012" (wide) is extended and a value of $00-$FF is direct, with *byDefault set so a mnemonic
// without a direct form can fall back to extended.
static bool asmAddr(const char *s, bool *direct, uint16_t *val, bool *byDefault)
{
    int     force = 0;
    int64_t v;
    bool    wide;

    if (*s == '<')
        force = 8, s++;
    else if (*s == '>')
        force = 16, s++;
    if (!asmParseNum(s, &v, &wide) || v < 0 || v > 0xFFFF)
        return (false);
    *byDefault = false;
    if (force == 8)
        *direct = true;
    else if (force == 16 || wide || v > 0xFF)
        *direct = false;
    else
        *direct = *byDefault = true;
    *val = (uint16_t) v;
    return (true);
}

// Indexed operand into post-byte + offset bytes at out[]. preLen is the number of instruction bytes
// before the post-byte, needed to resolve PCR targets. Returns the bytes written, or -1.
static int asmIndexed(const char *opIn, bool h6309, uint16_t curAddr, int preLen, uint8_t *out)
{
    char    t[M6809DIS_LINE_MAX];
    bool    ind = false;
    int64_t v;
    bool    wide;

    snprintf(t, sizeof(t), "%s", opIn);
    size_t len = strlen(t);
    if (t[0] == '[')
    {
        if (len < 3 || t[len - 1] != ']')
            return (-1);
        t[len - 1] = '\0';
        memmove(t, t + 1, len - 1);
        ind = true;
    }

    char *comma = strrchr(t, ',');
    if (!comma)
    {
        // [n16] - extended indirect.
        const char *s = t;
        if (!ind)
            return (-1);
        if (*s == '>')
            s++;
        if (!asmParseNum(s, &v, NULL) || v < -32768 || v > 0xFFFF)
            return (-1);
        out[0] = 0x9F;
        out[1] = (uint8_t) ((uint16_t) v >> 8);
        out[2] = (uint8_t) v;
        return (3);
    }
    *comma = '\0';
    char *lhs = t, *rhs = comma + 1;

    // Right side: X Y U S W PCR PC, with -, --, + or ++ for the auto modes.
    int pre = 0, post = 0;
    while (*rhs == '-' && pre < 3)
        pre++, rhs++;
    size_t rl = strlen(rhs);
    while (rl && rhs[rl - 1] == '+')
        post++, rhs[--rl] = '\0';
    if (pre > 2 || post > 2 || (pre && post))
        return (-1);

    int  rr    = -1;
    bool isW   = false, isPCR = false, isPC = false;
    if (strlen(rhs) == 1 && strchr("XYUS", rhs[0]))
        rr = (int) (strchr(idxRegs, rhs[0]) - idxRegs);
    else if (strcmp(rhs, "W") == 0 && h6309)
        isW = true;
    else if (strcmp(rhs, "PCR") == 0)
        isPCR = true;
    else if (strcmp(rhs, "PC") == 0)
        isPC = true;
    else
        return (-1);
    if ((isPCR || isPC) && (pre || post))
        return (-1);

    uint8_t pb;
    if (lhs[0] == '\0')
    {
        // No offset: ,R  ,R+  ,R++  ,-R  ,--R  and the W forms.
        if (isPCR || isPC)
            return (-1);
        if (isW)
        {
            pb = (!pre && !post) ? 0x8F : (post == 2) ? 0xCF : (pre == 2) ? 0xEF : 0;
            if (!pb)
                return (-1);
            out[0] = (uint8_t) (pb + (ind ? 1 : 0));
            return (1);
        }
        int code = (post == 1) ? 0 : (post == 2) ? 1 : (pre == 1) ? 2 : (pre == 2) ? 3 : 4;
        if (ind && (code == 0 || code == 2))
            return (-1);                                // [,R+] [,-R] do not exist
        out[0] = (uint8_t) (0x80 | (rr << 5) | code | (ind ? 0x10 : 0));
        return (1);
    }
    if (pre || post)
        return (-1);

    // Accumulator offsets.
    static const struct { char r; uint8_t code; bool h6309; } accs[] = {
        {'A', 0x6, false}, {'B', 0x5, false}, {'D', 0xB, false},
        {'E', 0x7, true},  {'F', 0xA, true},  {'W', 0xE, true},
    };
    if (lhs[1] == '\0')
        for (unsigned i = 0; i < sizeof(accs) / sizeof(accs[0]); i++)
            if (lhs[0] == accs[i].r && (!accs[i].h6309 || h6309))
            {
                if (rr < 0)
                    return (-1);
                out[0] = (uint8_t) (0x80 | (rr << 5) | accs[i].code | (ind ? 0x10 : 0));
                return (1);
            }

    // Numeric offsets, with an optional size marker.
    const char *s     = lhs;
    int         force = 0;
    if (*s == '<')
        force = 8, s++;
    else if (*s == '>')
        force = 16, s++;
    if (!asmParseNum(s, &v, &wide) || v < -32768 || v > 0xFFFF)
        return (-1);

    if (isPCR)
    {
        // A target address: the offset is from the end of the instruction, which depends on its size.
        if (v < 0)
            return (-1);
        int16_t d8 = (int16_t) (uint16_t) (v - (uint16_t) (curAddr + preLen + 2));
        if (force != 16 && d8 >= -128 && d8 <= 127)
        {
            out[0] = (uint8_t) (0x8C | (ind ? 0x10 : 0));
            out[1] = (uint8_t) d8;
            return (2);
        }
        if (force == 8)
            return (-1);
        uint16_t d16 = (uint16_t) (v - (uint16_t) (curAddr + preLen + 3));
        out[0] = (uint8_t) (0x8D | (ind ? 0x10 : 0));
        out[1] = (uint8_t) (d16 >> 8);
        out[2] = (uint8_t) d16;
        return (3);
    }
    if (isW)
    {
        if (force == 8)
            return (-1);
        out[0] = ind ? 0xB0 : 0xAF;
        out[1] = (uint8_t) ((uint16_t) v >> 8);
        out[2] = (uint8_t) v;
        return (3);
    }

    // X/Y/U/S (or a literal PC offset): 5-bit, then 8-bit, then 16-bit, unless a size was forced.
    if (force == 8 && (v < -128 || v > 255))
        return (-1);
    if (!isPC && !ind && !force && !wide && v >= -16 && v <= 15)
    {
        out[0] = (uint8_t) ((rr << 5) | (v & 0x1F));
        return (1);
    }
    uint8_t base = isPC ? 0x8C : (uint8_t) (0x88 | (rr << 5));
    if (force == 8 || (force != 16 && !wide && v >= -128 && v <= 127))
    {
        out[0] = (uint8_t) (base | (ind ? 0x10 : 0));
        out[1] = (uint8_t) v;
        return (2);
    }
    out[0] = (uint8_t) ((base + 1) | (ind ? 0x10 : 0));
    out[1] = (uint8_t) ((uint16_t) v >> 8);
    out[2] = (uint8_t) v;
    return (3);
}

// True if the operand has the shape of an indexed one (it has a comma or is bracketed).
static bool asmIsIndexed(const char *s)
{
    return (s[0] == '[' || strchr(s, ',') != NULL);
}

// Memory operand for a DIR / EXT / IDX entry at out[n]. Returns the new length, or -1.
static int asmMemory(uint8_t md, const char *op, bool h6309, uint16_t curAddr, uint8_t *out, int n,
                     bool dirAsExt)
{
    bool     direct, byDefault;
    uint16_t v;

    if (md == MD_IDX)
    {
        if (!asmIsIndexed(op))
            return (-1);
        int k = asmIndexed(op, h6309, curAddr, n, out + n);
        return (k < 0 ? -1 : n + k);
    }
    if (asmIsIndexed(op) || !asmAddr(op, &direct, &v, &byDefault))
        return (-1);
    if (md == MD_DIR && direct)
    {
        out[n] = (uint8_t) v;
        return (n + 1);
    }
    if (md == MD_EXT && (!direct || (byDefault && dirAsExt)))
    {
        out[n]     = (uint8_t) (v >> 8);
        out[n + 1] = (uint8_t) v;
        return (n + 2);
    }
    return (-1);
}

// Try to encode the operand with one opcode entry. Returns the length, or -1 if it does not fit.
static int asmEncode(uint16_t ent, uint8_t page, uint8_t opcode, const char *op, bool h6309, uint16_t curAddr,
                     uint8_t *out, bool dirAsExt)
{
    uint8_t md = ENT_MODE(ent);
    int     n  = 0;
    int64_t v;
    char    t[M6809DIS_LINE_MAX];
    char   *tok[4];

    if (page)
        out[n++] = (uint8_t) (0x0F + page);
    out[n++] = opcode;

    switch (md)
    {
    case MD_INH:
        return (op[0] ? -1 : n);

    case MD_IMM8:
    case MD_IMM16:
    case MD_IMM32:
        {
            static const int64_t lo[] = { -128, -32768, -2147483647LL - 1 };
            static const int64_t hi[] = { 0xFF, 0xFFFF, 0xFFFFFFFFLL };
            int                  sz   = md - MD_IMM8;                      // 0, 1, 2 = 1, 2, 4 bytes
            int                  nb   = 1 << sz;
            if (op[0] != '#' || !asmParseNum(op + 1, &v, NULL) || v < lo[sz] || v > hi[sz])
                return (-1);
            for (int i = nb - 1; i >= 0; i--)
                out[n++] = (uint8_t) ((uint64_t) v >> (8 * i));
            return (n);
        }

    case MD_DIR:
    case MD_EXT:
    case MD_IDX:
        return (asmMemory(md, op, h6309, curAddr, out, n, dirAsExt));

    case MD_REL8:
    case MD_REL16:
        {
            if (!asmParseNum(op, &v, NULL) || v < 0 || v > 0xFFFF)
                return (-1);
            int     nb  = (md == MD_REL8) ? 1 : 2;
            int16_t d   = (int16_t) (uint16_t) (v - (uint16_t) (curAddr + n + nb));
            if (nb == 1)
            {
                // Out of range is an error, not a silent wrap.
                if (d < -128 || d > 127)
                    return (-1);
                out[n++] = (uint8_t) d;
            }
            else
            {
                out[n++] = (uint8_t) ((uint16_t) d >> 8);
                out[n++] = (uint8_t) d;
            }
            return (n);
        }

    case MD_STKS:
    case MD_STKU:
        {
            uint8_t pb = 0;
            if (op[0] == '#')
            {
                if (!asmParseNum(op + 1, &v, NULL) || v < 0 || v > 0xFF)
                    return (-1);
                pb = (uint8_t) v;
            }
            else if (op[0])
            {
                char *list[12];
                snprintf(t, sizeof(t), "%s", op);
                int cnt = asmSplit(t, list, 12);
                if (cnt < 0)
                    return (-1);
                for (int i = 0; i < cnt; i++)
                {
                    const char *r   = list[i];
                    const char *own = (md == MD_STKS) ? "U" : "S";      // the other stack pointer
                    int         bit = -1;
                    if (strcmp(r, "D") == 0)
                    {
                        pb |= 0x06;
                        continue;
                    }
                    if (strcmp(r, "CCR") == 0)
                        r = "CC";
                    else if (strcmp(r, "DPR") == 0)
                        r = "DP";
                    for (int b = 0; b < 8; b++)
                        if (strcmp(r, b == 6 ? own : stackNames[b]) == 0)
                            bit = b;
                    if (bit < 0)
                        return (-1);
                    pb |= (uint8_t) (1 << bit);
                }
            }
            out[n++] = pb;
            return (n);
        }

    case MD_REG:
        {
            snprintf(t, sizeof(t), "%s", op);
            if (asmSplit(t, tok, 2) != 2)
                return (-1);
            int r1 = asmRegCode(tok[0], h6309), r2 = asmRegCode(tok[1], h6309);
            if (r1 < 0 || r2 < 0)
                return (-1);
            out[n++] = (uint8_t) ((r1 << 4) | r2);
            return (n);
        }

    case MD_TFM:
        {
            // The opcode's low bits pick the form; the operand must match it exactly.
            static const char srcInc[4] = { '+', '-', '+', 0 };
            static const char dstInc[4] = { '+', '-', 0, '+' };
            int               form      = opcode & 3;
            int               r[2];
            snprintf(t, sizeof(t), "%s", op);
            if (asmSplit(t, tok, 2) != 2)
                return (-1);
            for (int i = 0; i < 2; i++)
            {
                char   want = i ? dstInc[form] : srcInc[form];
                size_t l    = strlen(tok[i]);
                char   last = l ? tok[i][l - 1] : 0;
                if (last == '+' || last == '-')
                    tok[i][--l] = '\0';
                else
                    last = 0;
                if (last != want)
                    return (-1);
                r[i] = asmRegCode(tok[i], h6309);
                if (r[i] < 0 || r[i] > 4)
                    return (-1);
            }
            out[n++] = (uint8_t) ((r[0] << 4) | r[1]);
            return (n);
        }

    case MD_BIT:
        {
            int64_t sb, db;
            snprintf(t, sizeof(t), "%s", op);
            if (asmSplit(t, tok, 4) != 4)
                return (-1);
            int rc = (strcmp(tok[0], "CC") == 0 || strcmp(tok[0], "CCR") == 0) ? 0
                   : (strcmp(tok[0], "A") == 0) ? 1 : (strcmp(tok[0], "B") == 0) ? 2 : -1;
            const char *a = tok[3];
            bool        forced = (*a == '<');
            if (forced)
                a++;
            if (rc < 0 || !asmParseNum(tok[1], &sb, NULL) || !asmParseNum(tok[2], &db, NULL) || sb < 0 || sb > 7 ||
                db < 0 || db > 7 || !asmParseNum(a, &v, NULL) || v < 0 || v > (forced ? 0xFFFF : 0xFF))
                return (-1);
            out[n++] = (uint8_t) ((rc << 6) | (sb << 3) | db);
            out[n++] = (uint8_t) v;
            return (n);
        }

    case MD_IMDIR:
    case MD_IMIDX:
    case MD_IMEXT:
        {
            // #imm,<memory operand>
            const char *c = strchr(op, ',');
            if (op[0] != '#' || !c || (size_t) (c - op) >= sizeof(t))
                return (-1);
            memcpy(t, op + 1, (size_t) (c - op - 1));
            t[c - op - 1] = '\0';
            if (!asmParseNum(t, &v, NULL) || v < -128 || v > 0xFF)
                return (-1);
            out[n++] = (uint8_t) v;
            return (asmMemory((uint8_t) (md == MD_IMDIR ? MD_DIR : md == MD_IMEXT ? MD_EXT : MD_IDX), c + 1, h6309,
                              curAddr, out, n, false));
        }

    default:
        return (-1);
    }
}

int m6809AsmOneLine(const char *line, uint8_t *out, uint16_t curAddr, uint8_t model)
{
    char buf[M6809DIS_LINE_MAX];
    char mnem[8];
    char op[M6809DIS_LINE_MAX];
    bool h6309 = (model == M6809_MODEL_HD6309);

    if (!line || !out)
        return (-1);

    snprintf(buf, sizeof(buf), "%s", line);
    char *sc = strchr(buf, ';');
    if (sc)
        *sc = '\0';

    // Mnemonic (dropping the disassembler's '*' undocumented marker), then the operand with all
    // whitespace removed and folded to upper case.
    char *src = buf;
    int   mi  = 0, oi = 0;
    while (*src == ' ' || *src == '\t')
        src++;
    if (*src == '*')
        src++;
    while (*src && *src != ' ' && *src != '\t')
    {
        if (mi >= (int) sizeof(mnem) - 1)
            return (-1);
        mnem[mi++] = (char) toupper((unsigned char) *src++);
    }
    mnem[mi] = '\0';
    for (; *src; src++)
        if (*src != ' ' && *src != '\t')
            op[oi++] = (char) toupper((unsigned char) *src);
    op[oi] = '\0';
    if (mi == 0)
        return (-1);

    // FCB: raw bytes, as the disassembler prints for anything the CPU does not define.
    if (strcmp(mnem, "FCB") == 0 || strcmp(mnem, "DB") == 0)
    {
        char   *tok[M6809DIS_MAX_BYTES];
        int64_t v;
        int     cnt = op[0] ? asmSplit(op, tok, M6809DIS_MAX_BYTES) : -1;
        if (cnt < 0)
            return (-1);
        for (int i = 0; i < cnt; i++)
        {
            if (!asmParseNum(tok[i], &v, NULL) || v < -128 || v > 0xFF)
                return (-1);
            out[i] = (uint8_t) v;
        }
        return (cnt);
    }

    // Aliases: ASL* = LSL*, BHS/BLO = BCC/BCS (and the long forms).
    if (strncmp(mnem, "ASL", 3) == 0)
        mnem[0] = 'L';
    else if (strcmp(mnem, "BHS") == 0 || strcmp(mnem, "LBHS") == 0)
        memcpy(mnem + mi - 2, "CC", 2);
    else if (strcmp(mnem, "BLO") == 0 || strcmp(mnem, "LBLO") == 0)
        memcpy(mnem + mi - 2, "CS", 2);

    int mn = 0;
    for (int i = 0; i < MN_COUNT - 1; i++)
        if (strcmp(mnemPool[i], mnem) == 0)
            mn = i + 1;
    if (!mn)
        return (-1);

    // Try every opcode carrying this mnemonic on this CPU. The operand's shape picks the mode;
    // documented encodings win over undocumented duplicates. The MC6809's page $10/$11 mirrors are
    // never chosen (each has a page-0 twin). A second pass lets "$12" fall back to extended for a
    // mnemonic with no direct form.
    uint8_t tmp[M6809DIS_MAX_BYTES + 2];
    for (int pass = 0; pass < 2; pass++)
    {
        int undocLen = -1;
        for (int i = -256; i < SPARSE_COUNT; i++)
        {
            uint8_t  page, opcode;
            uint16_t ent;
            if (i < 0)
            {
                opcode = (uint8_t) (i + 256);
                page   = 0;
                if (opcode == 0x10 || opcode == 0x11)
                    continue;
                ent = opLookup(0, opcode, h6309);
            }
            else
            {
                page   = sparse[i].pg & 3;
                opcode = sparse[i].op;
                if (page == 0 || !((sparse[i].pg >> 2) & (h6309 ? MODEL_63 : MODEL_09)))
                    continue;
                ent = sparse[i].ent;
            }
            if (!ent || ENT_MN(ent) != mn)
                continue;
            int len = asmEncode(ent, page, opcode, op, h6309, curAddr, tmp, pass == 1);
            if (len < 0)
                continue;
            if (!(ent & ENT_UNDOC))
            {
                memcpy(out, tmp, (size_t) len);
                return (len);
            }
            if (undocLen < 0)
            {
                memcpy(out, tmp, (size_t) len);
                undocLen = len;
            }
        }
        if (undocLen >= 0)
            return (undocLen);
    }
    return (-1);
}
