/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80CPU.inl
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU — Macro versions of physical memory read functions.
//                  These expand directly into the calling function's body (no stack frame,
//                  no function call overhead).  The static inline versions overflowed
//                  Core 1's 8KB SCRATCH_X stack due to always_inline expansion nesting.
//
//                  Macros use the caller's existing variables: pio_0, pio_1, sm_addr,
//                  smCycle, offsetCycle (all globals/statics in Z80CPU.c).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write.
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

// BUILD_SIM: the pZ80sim host simulator has no PIO block, so the inline expansions below - which spin
// on PIO IRQ 0 and the RX FIFO - would never complete.  Route them to the same bus functions the
// simulator supplies in sim/src/bus_sim.c instead.  Preprocessor-only: with BUILD_SIM undefined the
// compiler sees the original text unchanged, so the RP2350 firmware image is unaffected.
//
// These macros exist purely to avoid a function call on the hot path; on a hosted CPU that saving is
// irrelevant, so the call is the right implementation.
#ifdef BUILD_SIM

#define FETCH_PHYSICAL_MEM_INLINE(cpu, addr, result_var)                     \
    do { (result_var) = Z80CPU_fetchPhysicalMem((cpu), (addr)); } while (0)

#define READ_PHYSICAL_MEM_INLINE(cpu, addr, result_var)                      \
    do { (result_var) = Z80CPU_readPhysicalMem((cpu), (addr)); } while (0)

#else

// M1 fetch with embedded refresh cycle.
// Assigns result to 'result_var' (must be a uint8_t/uint32_t lvalue).
#if defined(TARGET_MODEL_AMSTRAD)
// PCW UNDERRUN-PROOF fetch: TEST6/TEST10 analysis showed the rare off-slot strobes ("strays")
// come from mid-stream TX-FIFO underruns - a C-side stall (XIP cache miss) between word pushes
// executes the next strobe LATE, 50ns+ off the CLK grid, and one stray read/fetch derails
// execution.  (A grid-sync prefix also cured it but cost ~27% fetch rate and broke the FDC's 26us
// byte window - TEST10.)  Cure with zero speed cost: the ENTIRE stream (4 words, exactly the FIFO
// depth) is pushed BEFORE the SM is released, so no C-side stall can ever move a strobe; cycle
// start stays CLK-aligned by start_cycle, so every strobe lands on a legal 250ns slot like real
// silicon.  nop[3] places /MREQ//RD at ~T1-fall+46 (real +40/+50).  OSR pairing: jmpWAIT 1st half
// leaves 2093 to execute at wait-exit (= T3 rise wait) - intended.
// M1-MATCH: the real Z80 (PCW8256_Z80_* captures) asserts /M1 at CLKrise+52; stock pico was +24
// (28ns early) - the last measured gap, and it's on the fetch cycle where derails originate.  3x
// nop[0] (~26ns) before the /M1 set delays ONLY /M1 to ~CLKrise+50: the T1 wait right after
// re-aligns to CLK, so /MREQ//RD stay at their matched +46.  /M1 and /MREQ//RD asserts are all in
// the 4 pre-pushed (underrun-proof) words; only the T3-sample + refresh tail is post-release _W32
// (both CLK-aligned/non-critical, so a stall there can't move an assert off-slot).
#define FETCH_PHYSICAL_MEM_INLINE(cpu, addr, result_var) do {                \
    PUSH_FIFO(pio_0, sm_addr, ((addr) << 16) | 0xFFFF);                      \
    PUSH_FIFO(pio_0, sm_addr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);   \
    WAIT_CYCLE_READY();                                                      \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xa042,               /* nop [0] - /M1 assertion delay    */\
                 0xa042);              /* nop [0]                          */\
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xa042,               /* nop [0] - 3 nop0 ~+26ns          */\
                 0xfc0e);              /* set /M1 low ~CLKrise+50 (real +52)*/\
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0x2013,               /* T1 wait 0 gpio CLK (re-aligns)   */\
                 0xa342);              /* nop [3] - /MREQ//RD delay        */\
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xf80a,               /* /M1,/MREQ,/RD low ~Tfall+46      */\
                 (0x0000 + offsetCycle + CYCLE_WAIT));                       \
    CLEAR_IRQ(pio_0, 0);                                                     \
    CLEAR_IRQ(pio_1, 0);                                                     \
    PUSH_INSTR_W32(pio_1, smCycle,                                           \
                 0x2093,               /* (runs at wait-exit) T3 rise      */\
                 0x4008);              /* in pins, 8 - sample at T3 rise   */\
    PUSH_INSTR_W32(pio_1, smCycle,                                           \
                 0xa042,               /* pad (before the refresh jmp)     */\
                 (0x0000 + offsetCycle + CYCLE_REFRESH));                    \
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);                                   \
    CLEAR_IRQ(pio_0, 0);                                                     \
    (result_var) = (uint8_t)POP_FIFO(pio_1, smCycle);                        \
} while (0)
#else
#define FETCH_PHYSICAL_MEM_INLINE(cpu, addr, result_var) do {                \
    PUSH_FIFO(pio_0, sm_addr, ((addr) << 16) | 0xFFFF);                      \
    PUSH_FIFO(pio_0, sm_addr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);   \
    WAIT_CYCLE_READY();                                                      \
    CLEAR_IRQ(pio_1, 0);                                                     \
    CLEAR_IRQ(pio_0, 0);                                                     \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xfc0e,                                                     \
                 0x2013);                                                    \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xf80a,                                                     \
                 (0x0000 + offsetCycle + CYCLE_WAIT));                       \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0x2093,                                                     \
                 0x4008);                                                    \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xa042,                                                     \
                 (0x0000 + offsetCycle + CYCLE_REFRESH));                    \
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);                                   \
    CLEAR_IRQ(pio_0, 0);                                                     \
    (result_var) = (uint8_t)POP_FIFO(pio_1, smCycle);                        \
} while (0)
#endif

// Memory read cycle (non-M1, no refresh).
#if defined(TARGET_MODEL_AMSTRAD)
// PCW UNDERRUN-PROOF read (see the fetch macro comment): full 3-word stream pushed BEFORE the SM
// releases, so a C-side stall can never move a strobe off its CLK slot.  nop[3] places /MREQ//RD
// at ~T1-fall+46 (real +40/+50).
#define READ_PHYSICAL_MEM_INLINE(cpu, addr, result_var) do {                 \
    PUSH_FIFO(pio_0, sm_addr, ((addr) << 16) | 0xFFFF);                      \
    WAIT_CYCLE_READY();                                                      \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0x2013,               /* T1 wait 0 gpio CLK               */\
                 0xa342);              /* nop [3] - /MREQ//RD delay        */\
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xf80b,               /* set /MREQ,/RD low ~Tfall+46      */\
                 (0x0000 + offsetCycle + CYCLE_WAIT));                       \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0xa042,               /* (runs at wait-exit) pad          */\
                 (0x0000 + offsetCycle + CYCLE_DATA));                       \
    CLEAR_IRQ(pio_0, 0);                                                     \
    CLEAR_IRQ(pio_1, 0);                                                     \
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);                                   \
    (result_var) = (uint8_t)POP_FIFO(pio_1, smCycle);                        \
} while (0)
#else
#define READ_PHYSICAL_MEM_INLINE(cpu, addr, result_var) do {                 \
    PUSH_FIFO(pio_0, sm_addr, ((addr) << 16) | 0xFFFF);                      \
    WAIT_CYCLE_READY();                                                      \
    CLEAR_IRQ(pio_0, 0);                                                     \
    CLEAR_IRQ(pio_1, 0);                                                     \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 0x2013,                                                     \
                 0xf80b);                                                    \
    PUSH_INSTR32(pio_1, smCycle,                                             \
                 (0x0000 + offsetCycle + CYCLE_WAIT),                        \
                 (0x0000 + offsetCycle + CYCLE_DATA));                       \
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);                                   \
    (result_var) = (uint8_t)POP_FIFO(pio_1, smCycle);                        \
} while (0)
#endif

#endif  // BUILD_SIM
