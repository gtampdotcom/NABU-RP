/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            FaultHandlers.c
// Created:         Jan 2025
// Version:         v1.0
// Author(s):       Philip Smart
// Description:     Functions to output ARM fault conditions to debug memory. If debug is offline then
//                  values will be output on next successful boot.
//                  
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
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
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/structs/scb.h"  // Pico SDK SCB — provides scb_hw pointer
#include <RP2350.h>
#include "debug.h"

// Portable SCB register access macros.
// When the CMSIS SCB macro is available (Linux, older ARM toolchains), use it.
// When it's not (ARM toolchain v14 on Windows defines __CMSIS_GENERIC which
// gates out the CMSIS SCB macro from core_cm33.h), fall back to the Pico SDK's
// scb_hw pointer which is always available.
#ifdef SCB
#define SCB_CFSR  (SCB->CFSR)
#define SCB_HFSR  (SCB->HFSR)
#define SCB_BFAR  (SCB->BFAR)
#define SCB_MMFAR (SCB->MMFAR)
#define SCB_DFSR  (SCB->DFSR)
#define SCB_AFSR  (SCB->AFSR)
#else
#define SCB_CFSR  (scb_hw->cfsr)
#define SCB_HFSR  (scb_hw->hfsr)
#define SCB_BFAR  (scb_hw->bfar)
#define SCB_MMFAR (scb_hw->mmfar)
#define SCB_DFSR  (scb_hw->dfsr)
#define SCB_AFSR  (*(io_rw_32 *)(PPB_BASE + 0x0d3cUL))  // AFSR not in SDK struct
#endif

// PSRAM diagnostic area — last 256 bytes of 8MB PSRAM.
// Survives watchdog resets (external memory not affected by PSM).
// Heap allocator grows from bottom, won't reach here.
// Through the uncached alias (0x117FFF00 + 0x04000000): the XIP cache is write-back, and a watchdog reset loses
// what is only in it.
#define PSRAM_DIAG_ADDR  0x157FFF00
#define PSRAM_DIAG_MAGIC 0xFA017000  // "FAULT" marker

typedef struct {
    uint32_t magic;       // PSRAM_DIAG_MAGIC if valid
    uint32_t faultType;   // 1=hard, 2=mem, 3=bus, 4=usage
    uint32_t pc;          // Program counter at fault
    uint32_t lr;          // Link register
    uint32_t sp;          // Stack pointer (from stacked frame)
    uint32_t r0;
    uint32_t r1;
    uint32_t r2;
    uint32_t r3;
    uint32_t r12;
    uint32_t psr;
    uint32_t cfsr;
    uint32_t hfsr;
    uint32_t bfar;
    uint32_t mmfar;
    uint32_t coreId;      // Which core faulted
    // Raw window of the faulting stack ABOVE the exception frame - the call history that led
    // to the fault (return addresses etc.). 40 words fits the 256-byte diag area.
    uint32_t stackWin[40];
} t_PsramFaultDiag;
_Static_assert(sizeof(t_PsramFaultDiag) <= 256, "PSRAM diag area is 256 bytes");

// Write fault info to PSRAM so it survives the watchdog reset.
static void save_fault_to_psram(unsigned int *stack, uint32_t faultType)
{
    volatile t_PsramFaultDiag *diag = (volatile t_PsramFaultDiag *) PSRAM_DIAG_ADDR;
    diag->magic = PSRAM_DIAG_MAGIC;
    diag->faultType = faultType;
    diag->r0 = stack[0];
    diag->r1 = stack[1];
    diag->r2 = stack[2];
    diag->r3 = stack[3];
    diag->r12 = stack[4];
    diag->lr = stack[5];
    diag->pc = stack[6];
    diag->psr = stack[7];
    diag->cfsr = SCB_CFSR;
    diag->hfsr = SCB_HFSR;
    diag->bfar = SCB_BFAR;
    diag->mmfar = SCB_MMFAR;
    diag->sp = (uint32_t) stack;
    diag->coreId = get_core_num();
    // Stack window: the words above the exception frame (frame = 8 words) hold the caller
    // history. Bounded to stay inside SRAM.
    for (int i = 0; i < 40; i++)
    {
        uint32_t a2 = (uint32_t) &stack[8 + i];
        diag->stackWin[i] = (a2 >= 0x20000000u && a2 < 0x20082000u) ? stack[8 + i] : 0xDEADBEEFu;
    }
}

// Function prototypes for the C handlers
void HardFault_Handler_c(unsigned int *stack);
void MemManager_Handler_c(unsigned int *stack, unsigned int mmfar, unsigned int cfsr);
void BusFault_Handler_c(unsigned int *stack, unsigned int bfar, unsigned int cfsr);
void UsageFault_Handler_c(unsigned int *stack, unsigned int cfsr);

// Assembly wrappers to get the stack pointer and call the C handler
void HardFault_Handler(void)
{
    __asm volatile (
        "tst lr, #4 \n"          // Test bit 2 of LR to determine MSP or PSP
        "ite eq \n"              // If equal (MSP)
        "mrseq r0, msp \n"       // Move MSP to R0
        "mrsne r0, psp \n"       // Else move PSP to R0
        "mov r1, lr \n"          // Pass LR as second arg if needed (optional)
        "b HardFault_Handler_c \n"
    );
}

void MemManager_Handler(void)
{
    __asm volatile (
        "tst lr, #4 \n"
        "ite eq \n"
        "mrseq r0, msp \n"
        "mrsne r0, psp \n"
        "mrs r1, CONTROL \n"     // Optional: pass CONTROL reg or others
        "b MemManager_Handler_c_wrapper \n"
    );
}

// Wrapper to fetch fault registers for MemManage
void MemManager_Handler_c_wrapper(unsigned int *stack)
{
    unsigned int mmfar = SCB_MMFAR;  // Memory Management Fault Address Register
    unsigned int cfsr = SCB_CFSR;    // Configurable Fault Status Register
    MemManager_Handler_c(stack, mmfar, cfsr);
}

void BusFault_Handler(void)
{
    __asm volatile (
        "tst lr, #4 \n"
        "ite eq \n"
        "mrseq r0, msp \n"
        "mrsne r0, psp \n"
        "b BusFault_Handler_c_wrapper \n"
    );
}

// Wrapper for BusFault
void BusFault_Handler_c_wrapper(unsigned int *stack)
{
    unsigned int bfar = SCB_BFAR;    // Bus Fault Address Register
    unsigned int cfsr = SCB_CFSR;    // Configurable Fault Status Register
    BusFault_Handler_c(stack, bfar, cfsr);
}

void UsageFault_Handler(void)
{
    __asm volatile (
        "tst lr, #4 \n"
        "ite eq \n"
        "mrseq r0, msp \n"
        "mrsne r0, psp \n"
        "b UsageFault_Handler_c_wrapper \n"
    );
}

// Wrapper for UsageFault
void UsageFault_Handler_c_wrapper(unsigned int *stack)
{
    unsigned int cfsr = SCB_CFSR;    // Configurable Fault Status Register (UsageFault part)
    UsageFault_Handler_c(stack, cfsr);
}

// Common function to print registers (can be called from all handlers)
static void print_registers(unsigned int *stack)
{
    debugf("Fault captured! Register dump:\r\n");
    debugf("R0  = 0x%08x\r\n", stack[0]);
    debugf("R1  = 0x%08x\r\n", stack[1]);
    debugf("R2  = 0x%08x\r\n", stack[2]);
    debugf("R3  = 0x%08x\r\n", stack[3]);
    debugf("R12 = 0x%08x\r\n", stack[4]);
    debugf("LR  = 0x%08x\r\n", stack[5]);
    debugf("PC  = 0x%08x\r\n", stack[6]);
    debugf("PSR = 0x%08x\r\n", stack[7]);
    // You can also print current registers if needed, but stacked ones are key for fault analysis
}

// C handler for HardFault
void HardFault_Handler_c(unsigned int *stack)
{
    save_fault_to_psram(stack, 1);

    unsigned int cfsr = SCB_CFSR;
    unsigned int hfsr = SCB_HFSR;
    unsigned int dfsr = SCB_DFSR;
    unsigned int afsr = SCB_AFSR;

    print_registers(stack);
    debugf("HardFault details:\r\n");
    debugf("CFSR = 0x%08x\r\n", cfsr);
    debugf("HFSR = 0x%08x\r\n", hfsr);
    debugf("DFSR = 0x%08x\r\n", dfsr);
    debugf("AFSR = 0x%08x\r\n", afsr);

    // Loop forever — watchdog will reset
    while (1) {}
}

// C handler for MemManage
void MemManager_Handler_c(unsigned int *stack, unsigned int mmfar, unsigned int cfsr)
{
    save_fault_to_psram(stack, 2);
    print_registers(stack);
    debugf("MemManage Fault details:\r\n");
    debugf("MMFAR = 0x%08x\r\n", mmfar);
    debugf("CFSR  = 0x%08x (MemManage part: 0x%04x)\r\n", cfsr, (cfsr & 0xFF));

    while (1) {}
}

// C handler for BusFault
void BusFault_Handler_c(unsigned int *stack, unsigned int bfar, unsigned int cfsr)
{
    save_fault_to_psram(stack, 3);
    print_registers(stack);
    debugf("BusFault details:\r\n");
    debugf("BFAR = 0x%08x\r\n", bfar);
    debugf("CFSR = 0x%08x (BusFault part: 0x%04x)\r\n", cfsr, ((cfsr >> 8) & 0xFF));

    while (1) {}
}

// C handler for UsageFault
void UsageFault_Handler_c(unsigned int *stack, unsigned int cfsr)
{
    save_fault_to_psram(stack, 4);
    print_registers(stack);
    debugf("UsageFault details:\r\n");
    debugf("CFSR = 0x%08x (UsageFault part: 0x%04x)\r\n", cfsr, ((cfsr >> 16) & 0xFFFF));

    while (1) {}
}
