/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            main.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     RP2350 bootloader
//                  This file contains the logic to allow a remote update of the primary app via
//                  uart. The ESP32 is connected to the RP2350 via uart and it will initiate a connection
//                  for firmware update when a web request comes in.
// Credits:
// Copyright:       (c) 2018-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Nov 2024 v1.0 - Initial write of the basic bootloader.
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
#include "pico/multicore.h"
#include "hardware/vreg.h"
#include "hardware/pwm.h"
#include "hardware/pio.h"
#include <hardware/flash.h>
#include "hardware/clocks.h"
#include "hardware/resets.h"
#include "hardware/watchdog.h"
#include "hardware/xip_cache.h"
#include <pico/printf.h>
#include "rp2350.h"
#include "flash_ram.h"
#include "usb_bridge.h"

// Constants.
#define xstr(s) str(s)
#define str(s) #s
#define BOOTLOADER_LICENSE            "GPL"
#define BOOTLOADER_AUTHOR             "Philip D Smart"
#define BOOTLOADER_DESCRIPTION        "RP2350 Bootloader"
#define BOOTLOADER_VERSION            xstr(PROJECT_VER)
#define BOOTLOADER_VERSION_DATE       PROJECT_DATE
#define BOOTLOADER_COPYRIGHT          "(C) 2018-2026"

// Address of binary information header
uint8_t *APP_FLASH_CONTENTS = (uint8_t *) (HW_FLASHADDR_START);

// Flash RAM. Overlay the configuration structure to enable access to elements.
t_FlashLayout *flash = (t_FlashLayout *) (HW_FLASHADDR_START);

struct semaphore core1StartSem;

__attribute__((used)) void HardFault_Handler(void)
{
    while (1)
        __asm("bkpt #0");
}
__attribute__((used)) void UsageFault_Handler(void)
{
    while (1)
        __asm("bkpt #0");
}
__attribute__((used)) void BusFault_Handler(void)
{
    while (1)
        __asm("bkpt #0");
}
__attribute__((used)) void Default_Handler(void)
{
    while (1)
        __asm("bkpt #0");
}

// Override weak defaults for all
void NMI_Handler(void) __attribute__((weak, alias("Default_Handler")));
void SVCall_Handler(void) __attribute__((weak, alias("Default_Handler")));
void PendSV_Handler(void) __attribute__((weak, alias("Default_Handler")));
void SysTick_Handler(void) __attribute__((weak, alias("Default_Handler")));

// Simple method to calculate a 32bit addition checksum for validating images.
uint32_t calcCheckSum(uint32_t addr, uint32_t size)
{
    // Locals.
    uint32_t chksum = 0;

    for (uint32_t idx = 0; idx < size; idx++)
    {
        chksum += APP_FLASH_CONTENTS[addr + idx];
    }

    return (chksum);
}

// Method to output debug information on the configuration held in flash.
void printDebugInfo(void)
{
    // Locals.
    t_FlashPartitionHeader *header;
    uint32_t chksum = 0;
    static uint32_t cnt = 250000;

    if (cnt >= 1)
        cnt--;
    if (cnt == 1)
    {
        // Set access to partition table.
        header = (t_FlashPartitionHeader *) flash->partitionTable;

        // Get the flash header information.
        //memcpy(&header, (const void *)(HW_FLASHADDR_START+FLASH_HEADER_OFFSET), sizeof(t_FlashPartitionHeader));

        debugf("Bootloader Ready\r\n");
        debugf("  configured   = %s\r\n", header->configured == FLASH_APP_CONFIGURED_FLAG ? "yes" : "no");
        debugf("  flash size   = %0lx\r\n", PICO_FLASH_SIZE_BYTES);
        debugf("  bootMode     = %s\r\n", header->bootMode == FLASH_APP_BOOTLOADER ? "Bootloader" : "App");
        debugf("  activeApp    = %d\r\n", header->activeApp);
        for (int idx = 0; idx < FLASH_APP_MAX_INSTANCES; idx++)
        {
            chksum = calcCheckSum(header->config[idx].addr - HW_FLASHADDR_START, header->config[idx].size);
            debugf("   Instance[%d]:\r\n", idx);
            debugf("      addr        = %0lx\r\n", header->config[idx].addr);
            debugf("      size        = %0lx/%0lx\r\n", header->config[idx].size, (idx == FLASH_APP_BOOTLOADER ? FLASH_APP_BOOTLOADER_SIZE : FLASH_APP_SIZE));
            debugf("      chksum      = %0lx/%0lx\r\n", header->config[idx].chksum, chksum);
            debugf("      signature   = %02x%02x%02x%02x\r\n",
                   APP_FLASH_CONTENTS[header->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 0],
                   APP_FLASH_CONTENTS[header->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 1],
                   APP_FLASH_CONTENTS[header->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 2],
                   APP_FLASH_CONTENTS[header->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 3]);
            if (idx != FLASH_APP_BOOTLOADER)
            {
                debugf("      cfgAddr     = %0lx\r\n", header->config[idx].cfgAddr);
                debugf("      cfgSize     = %0lx\r\n", header->config[idx].cfgSize);
            }
            debugf("      license     = %s\r\n", header->config[idx].license);
            debugf("      author      = %s\r\n", header->config[idx].author);
            debugf("      description = %s\r\n", header->config[idx].description);
            debugf("      version     = %s\r\n", header->config[idx].version);
            debugf("      versionDate = %s\r\n", header->config[idx].versionDate);
            debugf("      copyright   = %s\r\n", header->config[idx].copyright);
        }
        cnt = 0;
    }
}

// Core 1 processes the USB/Uart events and also handles incoming firmware updates.
void core1Main()
{
    sem_acquire_blocking(&core1StartSem);

    // Initialise serial and usb devices.
    initUSBBridge();

    // Start UART <-> USB bridge, callback to run other tasks. This is necessary as the usb_bridge partially runs in RAM, and if a firmware update is being received
    // then it will take full control of the core.
    bridgeUSBtoUART(printDebugInfo);

    // Should never get here.
    __builtin_unreachable();
}

// Set VTOR register, set stack pointer, and jump to the reset
// vector in the application.
static inline void branchToApp(int appNo)
{
    // Sanity check.
    if (appNo <= 0 || appNo > FLASH_APP_MAX_INSTANCES)
        return;

    // In an assembly snippet . . .
    // Set VTOR register, set stack pointer, and jump to reset
    asm volatile("mov r0, %[start]\n"    // r0 = 0x10020000 (FLASH_APP_START_ADDR + ((appNo - 1) * FLASH_APP_SIZE)
                 "ldr r1, =%[vtable]\n"  // r1 = 0xe000ed08 (PPB_BASE + M33_VTOR_OFFSET)
                 "str r0, [r1]\n"        // VTOR = 0x10020000
                 "ldmia r0, {r0, r1}\n"  // r0 = [0x10020000] (stack pointer), r1 = [0x10020004] (reset handler)
                 "msr msp, r0\n"         // Set MSP (main stack pointer) to stack pointer
                 "bx r1\n"               // Jump to reset handler
                 :
                 : [start] "r"(FLASH_APP_START_ADDR + ((appNo - 1) * FLASH_APP_SIZE)), [vtable] "X"(PPB_BASE + M33_VTOR_OFFSET)
                 :);
}

// Basic bootloader to enable remote updates from the ESP32.
// This bootloader uses 64K of Flash RAM and takes initial control of the MCU at startup. If it detects an installed application and it is valid, it executes
// it, otherwise enters a loop waiting for a firmware update.
int main()
{
    // Locals.
    t_FlashPartitionHeader *header;
    uint32_t chksum = 0;

    //resets_hw->reset = (1u << 10) | (1u << 8);  // Reset clocks/pll if needed (clear bits)
    //resets_hw->reset = 0;
    //while (!(resets_hw->reset_done & ((1u << 10) | (1u << 8)))) ;

    //clock_configure(clk_sys,
    //                CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX,
    //                0,  // No aux
    //                12 * MHZ,  // Input freq (XOSC)
    //                12 * MHZ); // Output freq initial
    //// Add PLL setup if higher clock needed

    // Setup voltage regulator, wait for it to settle.
    vreg_set_voltage(VREG_VSEL);
    sleep_ms(10);

    // Initialise I/O
    stdio_init_all();

    // Initialise the BOOT pin from the rp2350, we will force this low if bootloader mode is required.
    gpio_init(PIN_ESP_BOOT);
    gpio_set_dir(PIN_ESP_BOOT, GPIO_IN);

    // Set access to partition table.
    header = (t_FlashPartitionHeader *) flash->partitionTable;

    // If the flash header is configured, calculate the checksum to validate it.
    if (header->configured == FLASH_APP_CONFIGURED_FLAG && header->config[FLASH_APP_BOOTLOADER].addr >= HW_FLASHADDR_START &&
        header->config[FLASH_APP_BOOTLOADER].addr <= HW_FLASHADDR_END && header->config[FLASH_APP_BOOTLOADER].size >= 0 &&
        header->config[FLASH_APP_BOOTLOADER].size < HW_FLASHADDR_SIZE)
    {
        chksum = calcCheckSum(header->config[FLASH_APP_BOOTLOADER].addr - HW_FLASHADDR_START, header->config[FLASH_APP_BOOTLOADER].size);
    }

    // If the header hasnt been configured or the checksum is invalid, or we are using a new version of the bootloader, set it up to defaults
    // due to being new or corrupted due to changes.
    if (header->configured != FLASH_APP_CONFIGURED_FLAG || chksum == 0 || (chksum != 0 && header->config[FLASH_APP_BOOTLOADER].chksum != chksum) ||
        (strcmp(header->config[FLASH_APP_BOOTLOADER].version, BOOTLOADER_VERSION) != 0 && gpio_get(PIN_ESP_BOOT) == 0))
    {
        // Create a new header in RAM and store in FlashRAM.
        t_FlashPartitionHeader headerInRAM;

        headerInRAM.configured = FLASH_APP_CONFIGURED_FLAG;
        headerInRAM.bootMode = FLASH_APP_BOOT_MODE_BOOTLOADER;
        headerInRAM.activeApp = FLASH_APP_BOOTLOADER;
        headerInRAM.config[FLASH_APP_BOOTLOADER].addr = FLASH_APP_BOOTLOADER_ADDR;
        headerInRAM.config[FLASH_APP_BOOTLOADER].size = FLASH_APP_BOOTLOADER_SIZE;
        chksum = calcCheckSum(headerInRAM.config[FLASH_APP_BOOTLOADER].addr - HW_FLASHADDR_START, headerInRAM.config[FLASH_APP_BOOTLOADER].size);
        headerInRAM.config[FLASH_APP_BOOTLOADER].chksum = chksum;
        strcpy(headerInRAM.config[FLASH_APP_BOOTLOADER].license, BOOTLOADER_LICENSE);
        strcpy(headerInRAM.config[FLASH_APP_BOOTLOADER].author, BOOTLOADER_AUTHOR);
        strcpy(headerInRAM.config[FLASH_APP_BOOTLOADER].description, BOOTLOADER_DESCRIPTION);
        strcpy(headerInRAM.config[FLASH_APP_BOOTLOADER].version, BOOTLOADER_VERSION);
        strcpy(headerInRAM.config[FLASH_APP_BOOTLOADER].versionDate, BOOTLOADER_VERSION_DATE);
        strcpy(headerInRAM.config[FLASH_APP_BOOTLOADER].copyright, BOOTLOADER_COPYRIGHT);
        for (int idx = FLASH_APP_INSTANCE1; idx < FLASH_APP_MAX_INSTANCES; idx++)
        {
            headerInRAM.config[idx].addr = FLASH_APP_START_ADDR + ((idx - 1) * FLASH_APP_SIZE);
            headerInRAM.config[idx].size = 0;
            headerInRAM.config[idx].chksum = 0;
            headerInRAM.config[idx].cfgAddr = FLASH_APP_START_CONFIG_ADDR + ((idx - 1) * FLASH_APP_CONFIG_SIZE);
            headerInRAM.config[idx].cfgSize = 0;
            strcpy(headerInRAM.config[idx].license, "Undefined");
            strcpy(headerInRAM.config[idx].author, "undefined");
            strcpy(headerInRAM.config[idx].description, "Undefined");
            strcpy(headerInRAM.config[idx].version, "Undefined");
            strcpy(headerInRAM.config[idx].versionDate, "Undefined");
            strcpy(headerInRAM.config[idx].copyright, "Undefined");
        }

        // Update the flash header with latest config changes.
        updateFlashPartitionHeader(&headerInRAM);
    }
    else

        // Check if BOOT signal is high and consistency of header and if within bounds, calculate checksum and validate image. If BOOT signal is low,
        // enter bootloader ignoring valid application.
        if (gpio_get(PIN_ESP_BOOT) && header->activeApp != FLASH_APP_BOOTLOADER && header->config[header->activeApp].addr >= HW_FLASHADDR_START &&
            header->config[header->activeApp].addr <= HW_FLASHADDR_END && header->config[header->activeApp].size >= 0 &&
            header->config[header->activeApp].size < HW_FLASHADDR_SIZE)
        {
            // Calculate checksum of the image for verification.
            uint32_t chksum = calcCheckSum(header->config[header->activeApp].addr - HW_FLASHADDR_START, header->config[header->activeApp].size);

            // If the flash header indicates boot mode to an active application and there is a valid signature, then boot to app.
            if (header->bootMode == FLASH_APP_BOOT_MODE_APPLICATION && chksum == header->config[header->activeApp].chksum &&
                ((APP_FLASH_CONTENTS[header->config[header->activeApp].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 0] == FLASH_APP_SIG_BYTE_1) &&
                 (APP_FLASH_CONTENTS[header->config[header->activeApp].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 1] == FLASH_APP_SIG_BYTE_2) &&
                 (APP_FLASH_CONTENTS[header->config[header->activeApp].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 2] == FLASH_APP_SIG_BYTE_3) &&
                 (APP_FLASH_CONTENTS[header->config[header->activeApp].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 3] == FLASH_APP_SIG_BYTE_4)))
            {
                // Record boot decision in scratch[4] — survives watchdog resets.
                watchdog_hw->scratch[4] = 0xB0070000 | header->activeApp;

                // Enable watchdog BEFORE branchToApp — if the app crashes during
                // CRT startup (before its own watchdog_enable in main()), this ensures
                // automatic recovery instead of a permanent hang.
                watchdog_enable(30000, true);

                // Invalidate XIP cache before branching — the bootloader ran from
                // 0x10000000 and the cache holds entries from that range. Without
                // invalidation, cache aliasing or stale prefetch state can cause
                // the app at a different flash address (e.g. 0x10520000) to hang
                // during CRT startup. This was the root cause of partition 2 boot
                // failures — GDB's reset cleared the cache, which is why loading
                // via GDB "fixed" it.
                xip_cache_invalidate_all();

                branchToApp(header->activeApp);
            }
            else
            {
                // Validation failed.
                watchdog_hw->scratch[4] = 0xFA110000 | header->activeApp;
            }
        }
        else
        {
            // Pre-validation check failed.
            watchdog_hw->scratch[4] = 0xBAD00000 | header->activeApp;
        }

    // Initialise debug output buffers.
    initDebug();

    // Initialise serial and usb devices.
    initUSBBridge();

    // Start UART <-> USB bridge, callback to run other tasks. This is necessary as the usb_bridge partially runs in RAM, and if a
    // firmware update is being received then it will take full control of the core.
    bridgeUSBtoUART(printDebugInfo);

    // From this point on debugf is useable as the USB device is setup in core1.
    __builtin_unreachable();
}
