/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            pcprof.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Core-1 PC-sampling profiler (debug shell 'pcprof'), shared by the Z80 and 6502 engines.
//
//                  TIMER1 alarm 0 interrupts CORE 1 every PCPROF_PERIOD_US and the ISR records the
//                  interrupted PC (the stacked exception frame) into a histogram of 32-byte code blocks
//                  over on-chip SRAM - map the hot blocks to functions with the build's ELF
//                  (arm-none-eabi-nm / addr2line). Flash (XIP) and other PCs are counted separately.
//                  Opt-in only: idle unless started from the debug shell. The histogram lives in the heap
//                  (PSRAM); Core 1 arms/disarms itself between run slices (the NVIC is per core), so the
//                  request is just a flag the engine's loop polls with PCPROF_POLL().
// Credits:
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

#include <stdint.h>
#include "pico/stdlib.h"
#include "pcprof.h"

#if defined(INCLUDE_DBGSH) && !defined(BUILD_SIM)
#include <hardware/irq.h>
#include <hardware/structs/timer.h>

#define PCPROF_PERIOD_US  50u            // 20kHz.

volatile uint32_t *g_pcProfHist  = NULL;
volatile uint32_t  g_pcProfFlash = 0, g_pcProfOther = 0, g_pcProfTotal = 0;
volatile uint8_t   g_pcProfReq   = 0;
volatile uint8_t   g_pcProfOn    = 0;

// The sample itself: RAM-resident, reached from the naked ISR below with the exception frame pointer.
void __attribute__((used, noinline)) __not_in_flash_func(pcProfSample)(uint32_t *frame)
{
    timer1_hw->intr     = 1u << 0;
    timer1_hw->alarm[0] = timer1_hw->timerawl + PCPROF_PERIOD_US;
    uint32_t pc = frame[6];                      // stacked PC (r0-r3, r12, lr, pc, xpsr).
    g_pcProfTotal++;
    if (pc - PCPROF_RAM_BASE < PCPROF_RAM_SIZE)
        g_pcProfHist[(pc - PCPROF_RAM_BASE) >> PCPROF_SHIFT]++;
    else if ((pc >> 28) == 1u)
        g_pcProfFlash++;
    else
        g_pcProfOther++;
}

static void __attribute__((naked)) __not_in_flash_func(pcProfIsr)(void)
{
    __asm volatile ("tst   lr, #4          \n"
                    "ite   eq              \n"
                    "mrseq r0, msp         \n"
                    "mrsne r0, psp         \n"
                    "b     pcProfSample    \n");
}

// Start/stop on Core 1 (the core whose PC is wanted; the NVIC is per core).
void __attribute__((noinline)) PcProf_apply(void)
{
    uint8_t req = g_pcProfReq;
    g_pcProfReq = 0;
    if (req == 1 && !g_pcProfOn && g_pcProfHist)
    {
        irq_set_exclusive_handler(TIMER1_IRQ_0, pcProfIsr);
        hw_set_bits(&timer1_hw->inte, 1u << 0);
        timer1_hw->alarm[0] = timer1_hw->timerawl + PCPROF_PERIOD_US;
        irq_set_enabled(TIMER1_IRQ_0, true);
        g_pcProfOn = 1;
    }
    else if (req == 2 && g_pcProfOn)
    {
        irq_set_enabled(TIMER1_IRQ_0, false);
        hw_clear_bits(&timer1_hw->inte, 1u << 0);
        timer1_hw->intr = 1u << 0;
        irq_remove_handler(TIMER1_IRQ_0, pcProfIsr);
        g_pcProfOn = 0;
    }
}
#endif  // INCLUDE_DBGSH && !BUILD_SIM
