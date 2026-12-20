/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            main.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     A Basic vanilla Z80
//                  This file contains the logic, through instantiation of structs, to implement a Z80
//                  processor via a mix of software emulation and hardware actuation, to control the
//                  pZ80 hardware which in turn replaces a physical Z80 in any host.
//                  This module implements a BASIC Z80 with no additions, RAM, ROM, I/O devices, in fact
//                  just if the pZ80 is plugged into a host running this software, the host should
//                  be the same as if a physical Z80 was socketed within it.
//
//                  NB: The Heap is stored in PSRAM of which there is 4MB, 4MB used for the Z80 virtual
//                  environment. Variables allocated on the stack use RP2350 core memory which is limited
//                  to 520K.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the basic z80 module.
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
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "hardware/vreg.h"
#include "hardware/pwm.h"
#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "hardware/pll.h"
#include "hardware/timer.h"
#include "hardware/sync.h"
#include "hardware/gpio.h"
#include "hardware/regs/powman.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "hardware/structs/qmi.h"         // For qmiHw pointer and struct definitions (m[0/1], direct_csr, etc.)
#include "hardware/regs/qmi.h"            // For bitfield constants like QMI_DIRECT_CSR_BUSY_BITS, QMI_DIRECT_CSR_EN_BITS, etc.
#include "hardware/resets.h"              // Already likely included via stdlib, but ensure for resets_reset() etc.
#include "hardware/structs/scb.h"         // For scb_hw pointer (portable across toolchains; CMSIS SCB is gated out by ARM toolchain v14)
#include "hardware/regs/m33.h"            // For M33_SHCSR_*_BITS fault-enable masks
#include <RP2350.h>
#include "cJSON.h"
#include "Z80CPU.h"
#include "FSPI.h"
#include "ESP.h"
#if defined(INCLUDE_SHARP_DRIVERS) || defined(INCLUDE_OPEN_DRIVERS)
#include "drivers/Sharp/Celestite.h"
extern t_Celestite *celestiteCtrl;  // Defined in Celestite.c, used for direct shared results.
#else
// Stub for non-Sharp builds — all celestiteCtrl usage is already null-guarded.
typedef struct { uint8_t dummy; } t_Celestite;
static t_Celestite *celestiteCtrl = NULL;
#endif
#if defined(INCLUDE_SHARP_DRIVERS)
#include "drivers/Sharp/TZFS.h"  // TZFS virtual-K64F service handler (run on Core 0 via MSG_TZFS_SVCREQ, Sharp-only).
#endif
#include "rp2350.h"
#include <unistd.h>
#include "flash_ram.h"
#include "usb_bridge.h"
#include "psram.h"
#include "intercore.h"
#include "devices.h"
#ifdef INCLUDE_DBGSH
#include "dbgsh.h"
#endif

// ---------------------------------------------------------------------------
// Boot progress tracker — uses watchdog scratch registers which survive
// ALL resets except POR (unlike SRAM which is wiped by watchdog reset).
// scratch[4] is used by the Pico SDK. We use scratch[5] for progress,
// scratch[6] for the reset cause, scratch[7] for a magic marker.
// ---------------------------------------------------------------------------
#define BOOTP_MAGIC       0xB00710BE
#define BOOTP_SCR_MAGIC   5            // watchdog_hw->scratch[5] = magic
#define BOOTP_SCR_STAGE   6            // watchdog_hw->scratch[6] = last stage reached
#define BOOTP_SCR_RSTCAUS 7            // watchdog_hw->scratch[7] = reset cause
// scratch[0..3]: boot attempt history — each stores (attempt_count << 24) | (stage << 16) | (resetCause & 0xFFFF)
// Shifts on each watchdog reset: [0]←[1]←[2]←[3]←current
#define BOOTP_SCR_HIST0   0
#define BOOTP_SCR_HIST1   1
#define BOOTP_SCR_HIST2   2
#define BOOTP_SCR_HIST3   3
#define BOOTP_SCR_SPIDIAG 4            // watchdog_hw->scratch[4] = SPI diagnostics (survives watchdog reset)
// SPIDIAG layout: [31:28]=F/D/R/S FD-load breadcrumb flags, [27:24]=last dequeued msgType,
// [23:18]=T1_to, [17:12]=T3_to, [11:6]=bad, [5:0]=ok. The F/D/R/S flags are cleared on every
// intercore dequeue and set as an FD_LOAD progresses, so a watchdog banner pins how far it got.
#define SPIDIAG_BC_F      0x80000000u   // entered the FD_LOAD block
#define SPIDIAG_BC_D      0x40000000u   // past the FD_LOAD debugf
#define SPIDIAG_BC_R      0x20000000u   // entering the readFloppyDiskFile retry loop
#define SPIDIAG_BC_S      0x10000000u   // about to issue the SPI-backed floppy read
#define SPIDIAG_BC_MASK   0xF0000000u   // all four breadcrumb flags

// Boot stage codes — written to scratch[6] at each init milestone.
enum {
    BOOTP_START        = 0x01,
    BOOTP_CLK_SET      = 0x02,
    BOOTP_PSRAM_INIT   = 0x03,
    BOOTP_PSRAM_OK     = 0x04,
    BOOTP_STDIO_INIT   = 0x05,
    BOOTP_PIO_INIT     = 0x06,
    BOOTP_Z80_INIT     = 0x07,
    BOOTP_USB_INIT     = 0x08,
    BOOTP_USB_POLL     = 0x09,
    BOOTP_ESP_HS_SYNC  = 0x0A,
    BOOTP_CORE1_LAUNCH = 0x0B,
    BOOTP_CORE1_WAIT   = 0x0C,
    BOOTP_FSPI_INIT    = 0x0D,
    BOOTP_ESP_INIT     = 0x0E,
    BOOTP_OOB_SEND     = 0x0F,
    BOOTP_MAIN_LOOP    = 0x10,
    // Sub-stages within the main loop for debugging hangs:
    BOOTP_ML_POLL_USB  = 0x11,
    BOOTP_ML_INTERCORE = 0x12,
    BOOTP_ML_SPI_NOP   = 0x13,
    BOOTP_ML_SPI_CMD   = 0x14,
    BOOTP_ML_INF       = 0x15,
    BOOTP_ML_TASKS     = 0x16,
    BOOTP_ML_LOOP_END  = 0x17,
    // Sub-stages within processInterCoreCommands for fine-grained debugging:
    BOOTP_IC_DEQUEUE   = 0x20,
    BOOTP_IC_FD_LOAD   = 0x21,
    BOOTP_IC_QD_LOAD   = 0x22,
    BOOTP_IC_RF_LOAD   = 0x23,
    BOOTP_IC_FILE_LOAD = 0x24,
    BOOTP_IC_FILE_WRITE= 0x25,
    BOOTP_IC_RESPONSE  = 0x26,
    BOOTP_IC_DONE      = 0x27,
    BOOTP_IC_TZFS_SVC  = 0x28,  // inside TZFS_processServiceRequest (CP/M/TZFS virtual-K64F service).
};

// Record the current boot stage in a watchdog scratch register.
static inline void bootStage(uint32_t stage)
{
    watchdog_hw->scratch[BOOTP_SCR_STAGE] = stage;
}


// Constants
#define xstr(s)            str(s)
#define str(s)             #s
#define ROMID_LICENSE      "GPL"
#define ROMID_AUTHOR       "Philip D Smart, GTAMP"
#if defined(TARGET_MODEL_AMSTRAD)
  #ifdef INCLUDE_DBGSH
    #define ROMID_DESCRIPTION  "Z80 CPU (Amstrad drivers, dbgsh)"
  #else
    #define ROMID_DESCRIPTION  "Z80 CPU (Amstrad drivers)"
  #endif
#elif defined(TARGET_MODEL_SHARP)
  #ifdef INCLUDE_DBGSH
    #define ROMID_DESCRIPTION  "Z80 CPU (Sharp drivers, dbgsh)"
  #else
    #define ROMID_DESCRIPTION  "Z80 CPU (Sharp drivers)"
  #endif
#elif defined(TARGET_MODEL_TATUNG)
  #ifdef INCLUDE_DBGSH
    #define ROMID_DESCRIPTION  "Z80 CPU (Tatung drivers, dbgsh)"
  #else
    #define ROMID_DESCRIPTION  "Z80 CPU (Tatung drivers)"
  #endif
#elif defined(TARGET_MODEL_NABU)
  #ifdef INCLUDE_DBGSH
    #define ROMID_DESCRIPTION  "Z80 CPU (NABU drivers, dbgsh)"
  #else
    #define ROMID_DESCRIPTION  "Z80 CPU (NABU drivers)"
  #endif
#elif defined(TARGET_MODEL_OPEN)
  #ifdef INCLUDE_DBGSH
    #define ROMID_DESCRIPTION  "Z80 CPU (Open drivers, dbgsh)"
  #else
    #define ROMID_DESCRIPTION  "Z80 CPU (Open drivers)"
  #endif
#else
  #ifdef INCLUDE_DBGSH
    #define ROMID_DESCRIPTION  "Z80 CPU (dbgsh)"
  #else
    #define ROMID_DESCRIPTION  "Z80 CPU"
  #endif
#endif
#define ROMID_VERSION      xstr(PROJECT_VER)
#define ROMID_VERSION_DATE PROJECT_DATE
#define ROMID_COPYRIGHT    "(C) 2018-2026"

// Build stamp generated on every build (see src/model/gen_build_info.cmake). Guarded so the file
// still compiles if the header was not generated (e.g. an out-of-tree compile of this TU).
#if defined(__has_include)
#  if __has_include("build_info.h")
#    include "build_info.h"
#  endif
#endif
#ifndef BUILD_TIMESTAMP
#  define BUILD_TIMESTAMP "unknown"
#endif
#ifndef BUILD_GITHASH
#  define BUILD_GITHASH "unknown"
#endif
#define ROMID_START        "ROMIDS="
#define ROMID_END          "ROMIDE"
#define CONFIG_FILE_NAME   "/config.json"

// Structure to hold and maintain the identification of the firmware. This struct needs to be within a
// programming frame (FW_FRAME_SIZE), if not, adjust so that compilation changes the location. The reason
// is the programming routines in usb_bridge.c expect to find the structure within the firmware binary but
// within a frame in order to extract the information and write it to the flash partition table.
// If you see 'unknown' in the flash partition fields then this is the root cause.
typedef struct
{
    char startMarker[sizeof(ROMID_START) - 1];
    uint8_t idRecordSize;
    char license[sizeof(ROMID_LICENSE)];
    char author[sizeof(ROMID_AUTHOR)];
    char description[sizeof(ROMID_DESCRIPTION)];
    char version[sizeof(ROMID_VERSION)];
    char versionDate[sizeof(ROMID_VERSION_DATE)];
    char copyright[sizeof(ROMID_COPYRIGHT)];
    char endMarker[sizeof(ROMID_END)];
} t_romID;

volatile const t_romID romID __attribute__((used)) = {
    .startMarker = ROMID_START,
    .idRecordSize = (uint8_t) sizeof(t_romID),
    .license = ROMID_LICENSE,
    .author = ROMID_AUTHOR,
    .description = ROMID_DESCRIPTION,
    .version = ROMID_VERSION,
    .versionDate = ROMID_VERSION_DATE,
    .copyright = ROMID_COPYRIGHT,
    .endMarker = ROMID_END,
};

// Mapping tables located in the Z80CPU module.
extern size_t voltageMapSize;
extern t_doubleValuePair voltageMap[];

// Address of the flash RAM to access contents.
uint8_t *FLASH_CONTENTS = (uint8_t *) (HW_FLASHADDR_START);

// Flash RAM. Overlay the configuration structure to enable access to elements.
static t_FlashLayout *flashLayout __attribute__((unused)) = (t_FlashLayout *) (HW_FLASHADDR_START);
static t_FlashConfigHeader *flashConfigHeader = (t_FlashConfigHeader *) (FLASH_START_CONFIG_ADDR);
static t_FlashPartitionHeader *flashPart = (t_FlashPartitionHeader *) (FLASH_START_PARTITION_TABLE_ADDR);
static t_FlashAppConfigHeader *flashAppConfigHeader;

//struct semaphore core1StartSem;
static t_Z80CPU *z80CPU = NULL;
size_t psramSize;  // Global — used by ESP.c for INF payload

// Queue definitions (global, shared by ALL devices — referenced via z80CPU->requestQueue/responseQueue)
static queue_t requestQueue __attribute__((unused));
static queue_t responseQueue __attribute__((unused));

// Max number of pending writes (e.g., number of unique files/disks)
#define MAX_PENDING_WRITES 4

// Struct for pending timed writes (userData for alarm callback)
typedef struct
{
    char filename[MAX_IC_FILENAME_LEN];
    uint8_t *buffer;  // Cast from void* in msg
    uint32_t size;
    int diskNo;
    absolute_time_t time;
    uint32_t timeout;  // In ms
} t_pendingWrites;

// Array for pending writes, static so as to use fast RAM.
static t_pendingWrites pendingWrites[MAX_PENDING_WRITES];
static int numWritesPending = 0;

// Simple method to calculate a 32bit addition1G checksum for validating images.
uint32_t calcCheckSum(uint32_t addr, uint32_t size)
{
    uint32_t chksum = 0;

    for (uint32_t idx = 0; idx < size; idx++)
    {
        chksum += FLASH_CONTENTS[addr + idx];
    }

    return chksum;
}

void readFileData(void *ctx, void *cfg, char *buf, int len)
{
    static int addr = 0;
    //  for(uint32_t idx=0; idx < len; idx++)
    //  {
    //      debugf("%c", buf[idx]);
    //  }
    for (uint16_t idx = 0x0000; idx < len; idx++, addr++)
    {
        if (addr % 32 == 0)
        {
            debugf("\r\n%04x: ", addr);
        }
        debugf("%02x ", buf[idx]);
    }
    // debugf("\r\n");
}

// Simple method to output the current partition table information.
void printVersionInfo(void)
{
    // Locals.
    uint32_t chksum = 0;

    debugf("Z80 CPU Ready %s\r\n", romID.version);
    debugf("  configured   = %s\r\n", flashPart->configured == FLASH_APP_CONFIGURED_FLAG ? "yes" : "no");
    debugf("  flash size   = %0lx\r\n", PICO_FLASH_SIZE_BYTES);
    debugf("  psram size   = %0lx\r\n", psramSize);
    debugf("  cpu freq     = %dKHz\r\n", frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS));
    debugf("  activeApp    = %d\r\n", flashPart->activeApp);
    for (int idx = 0; idx < FLASH_APP_MAX_INSTANCES; idx++)
    {
        // Skip uninitialised partion table entries.
        if (flashPart->config[idx].addr < 0x10000000 || flashPart->config[idx].addr > 0x10FFFFFF)
            continue;

        chksum = calcCheckSum(flashPart->config[idx].addr - HW_FLASHADDR_START, flashPart->config[idx].size);
        debugf("   Instance[%d]:\r\n", idx);
        debugf("      addr        = %0lx\r\n", flashPart->config[idx].addr);
        debugf("      size        = %0lx/%0lx\r\n", flashPart->config[idx].size, (idx == FLASH_APP_BOOTLOADER ? FLASH_APP_BOOTLOADER_SIZE : FLASH_APP_SIZE));
        debugf("      chksum      = %0lx/%0lx\r\n", flashPart->config[idx].chksum, chksum);
        debugf("      signature   = %02x%02x%02x%02x\r\n",
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 0],
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 1],
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 2],
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 3]);

        // Application?
        if (idx != FLASH_APP_BOOTLOADER)
        {
            // App installed in the partition?
            if (flashPart->config[idx].size > 0)
            {
                // App header for this instance.
                flashAppConfigHeader = (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR + (FLASH_APP_CONFIG_SIZE * (idx - 1)));

                debugf("      cpu freq    = %dHz\r\n", flashAppConfigHeader->s.cpufreq);
                debugf("      psram freq  = %dHz\r\n", flashAppConfigHeader->s.psramfreq);
                debugf("      voltage     = %d\r\n", flashAppConfigHeader->s.voltage);
                debugf("      stored roms = %d\r\n", flashAppConfigHeader->s.romCount);
            }
            debugf("      cfgAddr     = %0lx\r\n", flashPart->config[idx].cfgAddr);
            debugf("      cfgSize     = %0lx\r\n", flashPart->config[idx].cfgSize);
        }
        debugf("      license     = %s\r\n", flashPart->config[idx].license);
        debugf("      author      = %s\r\n", flashPart->config[idx].author);
        debugf("      description = %s\r\n", flashPart->config[idx].description);
        debugf("      version     = %s\r\n", flashPart->config[idx].version);
        debugf("      versionDate = %s\r\n", flashPart->config[idx].versionDate);
        debugf("      copyright   = %s\r\n", flashPart->config[idx].copyright);
    }

    // Restore the current App Config Header.
    flashAppConfigHeader = (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR + (FLASH_APP_CONFIG_SIZE * (flashPart->activeApp - 1)));
}

// Debug method for dumping out the internal or external memory contents.
// When dumping large amounts of data, need to call pollUSBtoUART() regularly
// otherwise if the debugf buffer becomes full all subsequent additions will
// be discarded.
// memoryType: 0 = physical. 1 = virtual RAM, 2 = physical address
void dumpMemory(t_Z80CPU *cpu, int memoryType, uint32_t baseAddr, uint32_t len)
{
    // Suspend CPU processing if dumping physical memory.
    if (memoryType == 0)
    {
        cpu->hold = true;
        int holdTimeoutMs = 3000;
        while (cpu->holdAck == false && holdTimeoutMs > 0)
        {
            sleep_ms(1);
            holdTimeoutMs--;
        }
    }

#ifdef NOTUSED
    int a = 0;
    int idx = 0;
    while (true)
    {
        for (uint16_t idx = 0xd000; idx < 0xe000; idx++)
        {
            uint8_t data0 = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) 0);
            sleep_ms(1);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) 0, (uint8_t) a);
            sleep_ms(1);

            uint8_t data0a = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) 0x1000);
            sleep_ms(1);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) 0x1000, (uint8_t) a);
            sleep_ms(1);

            uint8_t data0b = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) idx);
            sleep_ms(1);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) idx, (uint8_t) a);
            sleep_ms(1);

            uint8_t data0c = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) 0);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) 0, (uint8_t) a);
            uint8_t data0d = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) 0x1000);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) 0x1000, (uint8_t) a);
            uint8_t data0e = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) idx);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) idx, (uint8_t) a);
            sleep_ms(1);


            uint8_t fetch = Z80CPU_fetchPhysicalMem(z80CPU, (uint16_t) 0);
            sleep_ms(1);
            uint8_t fetch2 = Z80CPU_fetchPhysicalMem(z80CPU, (uint16_t) 0);
            uint8_t data1 = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) idx);
            uint8_t data2 = Z80CPU_readPhysicalMem(z80CPU, (uint16_t) idx + 1);
            sleep_ms(1);
            uint8_t fetch3 = Z80CPU_fetchPhysicalMem(z80CPU, (uint16_t) 0);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) idx, (uint8_t) a);
            Z80CPU_writePhysicalMem(z80CPU, (uint16_t) idx + 1, (uint8_t) a);
            sleep_ms(2);
            a++;
        }
        a++;
    }

    int badCount = 0;
    for (int a = 0; a < 500; a++)
    {
        for (uint16_t idx = 0xd000; idx < 0xd400; idx++)
        {
            Z80CPU_writePhysicalMem(z80CPU, idx, (uint8_t) a);
            /*
        //    for(volatile int c=0; c < 10000; c++);
            //for(volatile int c=0; c < 10000; c++);
            uint8_t data=Z80CPU_readPhysicalMem(z80CPU, idx);
            if((uint8_t)a != data)
            {
                debugf("%04x:%02x->%02x ", idx, (uint8_t)a, data);
                if(badCount++ == 5)
                {
                    badCount = 0;
                    debugf("\r\n");
                }
            }
            pollUSBtoUART();
            */
        }

        for (uint16_t idx = 0xd000; idx < 0xd400; idx++)
        {
            uint8_t data = Z80CPU_readPhysicalMem(z80CPU, idx);
            uint8_t data2 = Z80CPU_readPhysicalMem(z80CPU, idx);
            if ((uint8_t) a != data)
            //if((uint8_t)data2 != data)
            {
                //debugf("%04x:%02x->%02x ", idx, (uint8_t)a, data);
                debugf("%04x:%02x %02x->%02x ", idx, (uint8_t) a, (uint8_t) data2, data);
                if (badCount++ == 5)
                {
                    badCount = 0;
                    debugf("\r\n");
                }
            }
            pollUSBtoUART();
        }

        /*
        for(uint16_t idx=0x0000; idx < 0x1000; idx++)
        {
            uint8_t data=Z80CPU_fetchPhysicalMem(z80CPU, idx);
            uint8_t data2=Z80CPU_readPhysicalMem(z80CPU, idx);
            //if((uint8_t)a != data)
            if((uint8_t)data2 != data)
            {
                //debugf("%04x:%02x->%02x ", idx, (uint8_t)a, data);
                debugf("%04x:%02x->%02x ", idx, (uint8_t)data2, data);
                if(badCount++ == 5)
                {
                    badCount = 0;
                    debugf("\r\n");
                }
            }
            pollUSBtoUART();
        }
        */
    }
    for (uint16_t idx = 0xd000; idx < 0xd800; idx++)
    {
        Z80CPU_writePhysicalMem(z80CPU, idx, 0);
    }
#endif

    debugf("Dumping%s memory %08x:%08x:", (memoryType == 0 ? " physical" : ""), baseAddr, baseAddr + len);
    for (uint32_t addr = baseAddr; addr <= baseAddr + len; addr++)
    {
        if ((addr) % 32 == 0)
        {
            for (uint32_t idx2 = (addr >= 32 ? addr - 32 : 0); idx2 < addr; idx2++)
            {
                uint8_t memChr = (memoryType == 0 ? Z80CPU_readPhysicalMem(z80CPU, idx2) : memoryType == 1 ? z80CPU->_z80PSRAM->RAM[idx2] : *(uint8_t *) idx2);
                debugf("%c", memChr < 32 || memChr > 126 ? ' ' : memChr);
            }
            if (addr < baseAddr + len)
                debugf("\r\n%04lx ", addr);
        }
        if (addr < baseAddr + len)
        {
            uint8_t memChr = (memoryType == 0 ? Z80CPU_readPhysicalMem(z80CPU, addr) : memoryType == 1 ? z80CPU->_z80PSRAM->RAM[addr] : *(uint8_t *) addr);
            debugf("%02x ", memChr);
        }
        for (int flush = 0; flush < 100; flush++)
            pollUSBtoUART();
    }
    debugf("\r\n", debugBufferSize);

    // Release CPU processing after dumping physical memory.
    if (memoryType == 0)
    {
        cpu->hold = false;
    }
}

// Debug method for dumping out the memory structures.
// When dumping large amounts of data, need to call pollUSBtoUART() regularly
// otherwise if the debugf buffer becomes full all subsequent additions will
// be discarded.
void dumpStructs(t_Z80CPU *cpu, int whichStruct)
{
    // Locals.

    if (whichStruct == 0 || whichStruct == 1)
    {
        debugf("\r\nDumping SRAM Memory Pointers:");
        for (uint32_t addr = 0; addr < MEMORY_PAGE_BLOCKS; addr++)
        {
            if ((addr) % 16 == 0)
            {
                if (addr < MEMORY_PAGE_BLOCKS)
                    debugf("\r\n%04lx ", addr * MEMORY_PAGE_BLOCKS);
            }
            if (addr < MEMORY_PAGE_BLOCKS)
            {
                uint32_t memPtr = z80CPU->_membankPtr[addr];
                debugf("%08x ", memPtr);
            }
            for (int flush = 0; flush < 100; flush++)
                pollUSBtoUART();
        }
        debugf("\r\n");
    }

    if (whichStruct == 0 || whichStruct == 2)
    {
        debugf("\r\nDumping PSRAM Memory Pointers:");
        for (uint32_t addr = 0; addr < MEMORY_PAGE_SIZE; addr++)
        {
            if ((addr) % 16 == 0)
            {
                if (addr < MEMORY_PAGE_SIZE)
                    debugf("\r\n%04lx ", addr);
            }
            if (addr < MEMORY_PAGE_SIZE)
            {
                uint32_t memPtr = z80CPU->_z80PSRAM->memPtr[addr];
                debugf("%08x ", memPtr);
            }
            for (int flush = 0; flush < 100; flush++)
                pollUSBtoUART();
        }
        debugf("\r\n");
    }

    if (whichStruct == 0 || whichStruct == 3)
    {
        debugf("\r\nDumping PSRAM Memory IO Pointers:");
        for (uint32_t addr = 0; addr < MEMORY_PAGE_SIZE; addr++)
        {
            if ((addr) % 16 == 0)
            {
                if (addr < MEMORY_PAGE_SIZE)
                    debugf("\r\n%04lx ", addr);
            }
            if (addr < MEMORY_PAGE_SIZE)
            {
                uintptr_t memPtr = (uintptr_t)z80CPU->_z80PSRAM->memioPtr[addr];
                debugf("%08x ", (uint32_t)memPtr);
            }
            for (int flush = 0; flush < 100; flush++)
                pollUSBtoUART();
        }
        debugf("\r\n");
    }

    if (whichStruct == 0 || whichStruct == 3)
    {
        debugf("\r\nDumping PSRAM IO Pointers:");
        for (uint32_t addr = 0; addr < IO_PAGE_SIZE; addr++)
        {
            if ((addr) % 16 == 0)
            {
                if (addr < IO_PAGE_SIZE)
                    debugf("\r\n%04lx ", addr);
            }
            if (addr < IO_PAGE_SIZE)
            {
                uintptr_t memPtr = (uintptr_t)z80CPU->_z80PSRAM->ioPtr[addr];
                debugf("%08x ", (uint32_t)memPtr);
            }
            for (int flush = 0; flush < 100; flush++)
                pollUSBtoUART();
        }
        debugf("\r\n");
    }
    return;
}

// Method to extract core parameters from the JSON parameter key/values and save to FlashRAM.
// The rp2350->core array in the JSON config file is used.
void parseJSONStore(cJSON *coreObj)
{
    // Locals.
    t_FlashConfigHeader configHeader;

    // Ensure the configHeader is initialised. The unusual naming is to ensure flash sector size consistency. 's' stands for struct which is padded
    // via a union to the correct sector size.
    configHeader.s.core.s.configured = FLASH_APP_CONFIGURED_FLAG;
    configHeader.s.core.s.cpufreq = 0;
    configHeader.s.core.s.psramfreq = 0;
    configHeader.s.core.s.voltage = 0;

    // Extract fields
    cJSON *voltage = cJSON_GetObjectItem(coreObj, "voltage");
    cJSON *cpufreq = cJSON_GetObjectItem(coreObj, "cpufreq");
    cJSON *psramfreq = cJSON_GetObjectItem(coreObj, "psramfreq");

    // Validate fields
    if (!cJSON_IsNull(voltage))
    {
        if (!cJSON_IsNumber(voltage))
        {
            debugf("Warning: Invalid 'voltage' field, needs to be in float format, ie. 1.10, skipping\r\n");
        }
        else
        {
            size_t i;
            for (i = 0; i < voltageMapSize; i++)
            {
                if (voltage->valuedouble == voltageMap[i].constant)
                {
                    configHeader.s.core.s.voltage = voltageMap[i].value;
                    break;
                }
            }
            if (i == voltageMapSize)
            {
                debugf("'voltage' (%f) outside of allowed values (0.85 -> 1.30 in 0.05 increments), skipping\r\n", voltage->valuedouble);
            }
        }
    }
    if (!cJSON_IsNull(psramfreq))
    {
        if (!cJSON_IsNumber(psramfreq))
        {
            debugf("Warning: Invalid 'psramfreq' field, needs to be a numeric HZ format, ie. 133000000 for 133MHz, skipping\r\n");
        }
        else
        {
            if ((uint32_t) psramfreq->valueint >= 50000000 && (uint32_t) psramfreq->valueint <= 200000000)
            {
                configHeader.s.core.s.psramfreq = psramfreq->valueint;
            }
            else
            {
                debugf("'psramfreq' outside of allowed range, 500MHz - 200MHz, skipping\r\n");
            }
        }
    }
    if (!cJSON_IsNull(cpufreq))
    {
        if (!cJSON_IsNumber(cpufreq))
        {
            debugf("Warning: Invalid 'cpufreq' field, needs to be a numeric HZ format, ie. 150000000 for 150MHz, skipping\r\n");
        }
        else
        {
            if ((uint32_t) cpufreq->valueint >= 50000000 && (uint32_t) cpufreq->valueint <= 600000000)
            {
                configHeader.s.core.s.cpufreq = cpufreq->valueint;
            }
            else
            {
                debugf("'cpufreq' outside of allowed range, 50MHz - 600MHz (100000 - 600000), skipping\r\n");
            }
        }
    }

    // Write out the core configuration to the Flash Configuration partition in the FlashRAM.
    updateFlashBytes(FLASH_START_CONFIG_POS, (uint8_t *) &configHeader, sizeof(t_FlashConfigHeader));

    return;
}

// Core 1 is dedicated to the emulated CPU.
void core1Main(void)
{
    // Enable fault handling (UsageFault, BusFault, MemManage).
    // Use the Pico SDK scb_hw pointer + M33 register bit definitions rather than
    // the CMSIS SCB macro, which the ARM toolchain v14 gates out via __CMSIS_GENERIC.
    scb_hw->shcsr |= M33_SHCSR_USGFAULTENA_BITS |  // Enable UsageFault
                     M33_SHCSR_BUSFAULTENA_BITS |  // Enable BusFault
                     M33_SHCSR_MEMFAULTENA_BITS;   // Enable MemManage Fault

    // Initialise the CPU.
    Z80CPU_cpu_init(z80CPU);

    // CPU Loop entry point, shouldnt return.
    Z80CPU_cpu(z80CPU);

    __builtin_unreachable();
}

// Process the configuration file, extract needed information and store into FlashRAM.
bool processJSONConfig(uint8_t cfgApp)
{
    // Locals.
    uint8_t *jsonBuffer = NULL;
    size_t   jsonBufferSize = 0;
    cJSON *jsonRoot = NULL;
    int fileSize = 0;

    // Allocate buffer for JSON data. The size is governed by the space allocated in Flash RAM
    // which stores the minified JSON text. Allocate twice this size for formatted JSON text
    // coming from the SD card, the minified version, which will be stored in the same buffer
    // will be less than 1/3rd the size.
    //
    // ...but only if the heap can spare it, and calloc() PANICS rather than returning NULL under the SDK
    // default PICO_MALLOC_PANIC=1, so ask BEFORE allocating.  A persona whose drivers take most of the
    // heap - the X1's floppy controller holds a 1.3MB image buffer per drive - leaves too little for the
    // 128KB ideal, and a panic here reads as a silent hang followed by a watchdog reset 30s later, with
    // the config never committed and the machine booting happily on the previous one.
    {
        extern char  __HeapLimit;
        char        *heapBrk  = (char *) sbrk(0);
        size_t       freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;
        size_t       want     = FLASH_APP_MAX_JSON_SIZE * 2;
        size_t       need     = sizeof(t_FlashAppConfigHeader) + (32u * 1024u);   // the store's own header + slack

        if (freeHeap < want + need)
            want = FLASH_APP_MAX_JSON_SIZE + 1;      // enough for any config whose pretty form fits 64KB

        if (freeHeap < want + need)
        {
            debugf("Error: only %uKB heap free - a config apply needs about %uKB. Reduce the number of "
                   "buffered drives or interfaces in this persona.\r\n",
                   (unsigned) (freeHeap / 1024u), (unsigned) ((want + need) / 1024u));
            return (false);
        }
        debugf("CFG: %uKB heap free, JSON buffer %uKB\r\n", (unsigned) (freeHeap / 1024u),
               (unsigned) (want / 1024u));

        jsonBuffer = (uint8_t *) calloc(1, want);
        if (!jsonBuffer)
        {
            debugf("Error: Failed to allocate memory for JSON buffer\n");
            return (false);
        }
        jsonBufferSize = want;
    }

    // Read file from ESP32. Request the json config file for the specified configuration.
    watchdog_update();
    debugf("CFG: Reading %s from ESP32...\r\n", CONFIG_FILE_NAME);
    fileSize = ESP_readFile(CONFIG_FILE_NAME, NULL, NULL, NULL, (uint8_t **) &jsonBuffer, (int) (jsonBufferSize - 1), false, 0);
    if (fileSize == 0)
    {
        debugf("Error: Failed to read file %s\n", CONFIG_FILE_NAME);
        free(jsonBuffer);
        return (false);
    }
    watchdog_update();
    debugf("CFG: Read %d bytes, parsing JSON...\r\n", fileSize);

    if ((size_t) fileSize >= jsonBufferSize)
    {
        debugf("Error: %s is %d bytes, larger than the %u byte buffer - config not applied\r\n",
               CONFIG_FILE_NAME, fileSize, (unsigned) jsonBufferSize);
        free(jsonBuffer);
        return (false);
    }

    // Null-terminate the JSON string
    jsonBuffer[fileSize] = '\0';

    // Minify the string before processing. The minified string will be stored in FlashRAM.
    cJSON_Minify((char *)jsonBuffer);

    // Hand the 128KB read buffer back before the store asks for its own 100KB header: the file is a few KB
    // once minified, so holding a buffer sized for the worst case across the store doubles the peak for no
    // reason.  realloc() down keeps the pointer valid and is a no-op if the allocator cannot shrink.
    {
        size_t   need   = strlen((char *) jsonBuffer) + 1;
        uint8_t *shrunk = (uint8_t *) realloc(jsonBuffer, need);
        if (shrunk != NULL)
        {
            jsonBuffer     = shrunk;
            jsonBufferSize = need;
            debugf("CFG: JSON buffer trimmed to %u bytes\r\n", (unsigned) need);
        }
    }

    // Parse the JSON data
    jsonRoot = cJSON_Parse((const char *)jsonBuffer);
    if (!jsonRoot)
    {
        debugf("Error: JSON parsing failed: %s\n", cJSON_GetErrorPtr());
        free(jsonBuffer);
        return (false);
    }

    // Extract the rp2350 object.
    cJSON *rp2350 = cJSON_GetObjectItem(jsonRoot, "rp2350");
    if (!cJSON_IsObject(rp2350))
    {
        debugf("Error: 'rp2350' object is not valid.\n", cfgApp);
        cJSON_Delete(jsonRoot);
        free(jsonBuffer);
        return (false);
    }

    // Parse the Z80 JSON components and store into FlashRAM.
    // This downloads ROM files (up to 512K each) and writes them to flash.
    watchdog_update();
    debugf("CFG: Storing Z80 config + ROM files...\r\n");
    if (!Z80CPU_parseJSONStore(z80CPU, rp2350, cfgApp, (char *)jsonBuffer))
    {
        debugf("Error: Cannot parse JSON, error in configuration.\r\n");
        cJSON_Delete(jsonRoot);
        free(jsonBuffer);
        return (false);
    }

    // Get core object.
    cJSON *core = cJSON_GetObjectItem(rp2350, "core");
    if (!cJSON_IsObject(core))
    {
        debugf("Error: 'core' is not an object\n");
        cJSON_Delete(jsonRoot);
        free(jsonBuffer);
        return (false);
    }

    // Configure the core from the JSON parameters.
    parseJSONStore(core);

    // Clean up
    cJSON_Delete(jsonRoot);
    free(jsonBuffer);

    return (true);
}

// ESP32 requests. The ESP32 can send commands for the RP2350 to execute via the
// SPI NOP poll reverse channel. cmd is the command string from ESP_pollNop().
// Empty string = no command pending, return immediately.
void processSPICommands(const char *cmd)
{
    if (!cmd || cmd[0] == '\0')
        return;

    // Send Version information, INF
    if (strcmp(cmd, "INF") == 0)
    {
        // Send the version information to the ESP32.
        ESP_sendVersionInfo(z80CPU);
    }

    // Hardware RESET, HRST
    if (strcmp(cmd, "HRST") == 0)
    {
        // Force the host into reset state.
        Z80CPU_ForceHostResetActive(z80CPU, false);
    }

    // IPL Reset (BST via 8255 PPI PC3), IPLR
    if (strcmp(cmd, "IPLR") == 0)
    {
        debugf("IPL Reset (web GUI)\r\n");

        // Hold CPU.
        z80CPU->hold = true;
        int holdTimeout = 3000;
        while (!z80CPU->holdAck && holdTimeout > 0) { sleep_ms(1); holdTimeout--; }
        if (!z80CPU->holdAck)
        {
            debugf("IPL Reset: CPU hold timeout\r\n");
            z80CPU->hold = false;
        }
        else
        {
            // Determine whether the active persona is the MZ-800, which needs its memory map
            // restored to IPL boot state rather than the MZ-700 BST sequence.
            bool isMZ800 = false;
            for (int i = 0; i < z80CPU->_drivers.drvCount; i++)
            {
                if (z80CPU->_drivers.driver[i].name != NULL &&
                    strcasecmp(z80CPU->_drivers.driver[i].name, "MZ800") == 0)
                {
                    isMZ800 = true;
                    break;
                }
            }

            if (isMZ800)
            {
                // MZ-800: the manual RESET switch feeds the gate array through an RC debounce
                // circuit which we cannot drive directly, and the MZ-700 BST trick does not apply.
                // The memory map is restored to IPL boot state inside MZ800_Reset (driven by the
                // forceReset below) — doing it here, before the CPU hold is released, would race
                // with the application re-banking RAM over 0x0000.
                debugf("IPL Reset: MZ-800 boot-map restore deferred to MZ800_Reset\r\n");
            }
            else
            {
                // MZ-700 / MZ-80A etc.: trigger BST via 8255 PPI Port C bit 3 (PC3).
                Z80CPU_writePhysicalIO(z80CPU, 0xE3, 0x07);   // Set PC3 HIGH
                sleep_ms(1);
                Z80CPU_writePhysicalIO(z80CPU, 0xE3, 0x06);   // Clear PC3 LOW → BST falling edge
                sleep_ms(10);
            }

            // Force Z80 reset and release.
            z80CPU->forceReset = true;
            __dmb();
            z80CPU->holdAck = false;
            __dmb();
            z80CPU->hold = false;
        }
    }

    // Enter ROM UF2 USB boot mode, UF2B
    // Fallback for when the bootloader needs replacing — the running app
    // can still enter UF2 mode directly via the ROM API.
    if (strcmp(cmd, "UF2B") == 0)
    {
        debugf("UF2 Boot (web GUI): entering ROM USB boot mode\r\n");
        reset_usb_boot(0, 0);
        // Does not return.
    }

    // Active partition change. Parameter = 1 or 2.
    if (strncmp(cmd, "APRT,", 5) == 0)
    {
        if (cmd[5] != '1' && cmd[5] != '2')
        {
            debugf("Error: Active Partition Change, invalid partition number:%c\r\n", cmd[5]);
        }
        else
        {
            // Request CPU pause with timeout.
            z80CPU->hold = true;
            {
                int holdTimeoutMs = 3000;
                while (z80CPU->holdAck == false && holdTimeoutMs > 0)
                {
                    sleep_ms(1);
                    holdTimeoutMs--;
                    if ((holdTimeoutMs % 1000) == 0)
                        watchdog_update();
                }
            }

            // Change the partition in the flash.
            changeActivePartition(cmd[5] - '0');

            // As this is a configuration change, we must now reboot.
            debugf("PART: Active partition set to %c, rebooting...\r\n", cmd[5]);

            // Flush debug output so the message reaches the log before reset.
            for (int a = 0; a < 10000; a++)
                pollUSBtoUART();
            sleep_ms(100);

            // Reboot. In the app context the AIRCR SYSRESETREQ below fires
            // immediately (M33 fully configured) — unlike the bootloader FW-update
            // path, where AIRCR does NOT reset and a short watchdog countdown is
            // used instead. Core 1 is held above so nothing re-kicks the watchdog;
            // the while(1) prevents fall-through if the reset takes a few cycles.
            watchdog_reboot(0, 0, 0);
            busy_wait_ms(10);
            *((volatile uint32_t *) (PPB_BASE + 0x0ED0C)) = 0x05FA0004;
            while (1) { tight_loop_contents(); }
        }
    }

    // Change Floppy Disk, CHGD,<disk no>,<path to file>
    // Change Quick Disk, CHGQ,<disk no>,<path to file>
    // Change RAMFILE backing image, CHGR,<ramfile no>,<path to file>
    // These tasks modify driver state owned by Core 1 — must NOT call
    // Z80CPU_task() from Core 0 (causes heap corruption / race conditions).
    // Instead, post the task for Core 1 to pick up in its emulation loop.
    if (strncmp(cmd, "CHGD,", 5) == 0)
    {
        watchdog_update();
        Z80CPU_task(z80CPU, FLOPPY_DISK_CHANGE, (char *) &cmd[5]);
    }
    else if (strncmp(cmd, "CHGQ,", 5) == 0)
    {
        watchdog_update();
        z80CPU->hold = true;
        for (int w = 3000; !z80CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        Z80CPU_task(z80CPU, QUICK_DISK_CHANGE, (char *) &cmd[5]);
        z80CPU->hold = false;
    }
    else if (strncmp(cmd, "CHGR,", 5) == 0)
    {
        watchdog_update();
        z80CPU->hold = true;
        for (int w = 3000; !z80CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        Z80CPU_task(z80CPU, RAMFILE_CHANGE, (char *) &cmd[5]);
        z80CPU->hold = false;
    }

    // Floppy / QD Virtual<->Real deck-mode toggle from the web GUI: FDDM,<0|1> floppy; QDDM,<0|1> QD
    // (0 = virtual emulation, 1 = real physical passthrough). Mutates interface state owned by Core 1 -
    // hold the CPU then broadcast the DRIVE_MODE_CHANGE task ("F:<n>" / "Q:<n>"); the active FDC/QD
    // interface TaskProcessor applies it, all others ignore it.
    if (strncmp(cmd, "FDDM,", 5) == 0 || strncmp(cmd, "QDDM,", 5) == 0)
    {
        char modeParam[8];
        snprintf(modeParam, sizeof(modeParam), "%c:%s", cmd[0] == 'F' ? 'F' : 'Q', &cmd[5]);
        watchdog_update();
        z80CPU->hold = true;
        for (int w = 3000; !z80CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        Z80CPU_task(z80CPU, DRIVE_MODE_CHANGE, modeParam);
        z80CPU->hold = false;
    }

    // CMT virtual-tape queue edits / deck-mode toggle from the web GUI: CMTA,<file> add; CMTD,<idx> delete;
    // CMTS,<idx> seek; CMTM,<0|1> deck mode (0 = virtual, 1 = real).
    // These mutate CMT state owned by Core 1 - hold the CPU (like CHGQ/CHGR) then post the CMT_QUEUE_CHANGE task.
    // The task param is "<op>:<arg>" (e.g. "A:mzf/game.mzf", "D:2", "S:1", "M:1") - op letter is cmd[3], arg is &cmd[5].
    if (strncmp(cmd, "CMTA,", 5) == 0 || strncmp(cmd, "CMTD,", 5) == 0 || strncmp(cmd, "CMTS,", 5) == 0 ||
        strncmp(cmd, "CMTM,", 5) == 0)
    {
        char cmtParam[128];
        snprintf(cmtParam, sizeof(cmtParam), "%c:%s", cmd[3], &cmd[5]);
        watchdog_update();
        z80CPU->hold = true;
        for (int w = 3000; !z80CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        Z80CPU_task(z80CPU, CMT_QUEUE_CHANGE, cmtParam);
        z80CPU->hold = false;
    }

    // Update ConFiGuration, CFG<app number digit>
    if (strncmp(cmd, "CFG", 3) == 0)
    {
        // Get app number to update.
        uint8_t cfgApp = cmd[3] - '0';

        // 0 means update the active app partition.
        if (cfgApp == 0)
            cfgApp = flashPart->activeApp;
        if (cfgApp >= FLASH_APP_MAX_INSTANCES)
        {
            debugf("Error: Update Config, invalid App Number:%d\r\n", (int) cfgApp);
        }
        else
        {
            debugf("CFG: Requesting CPU hold for app %d...\r\n", (int) cfgApp);

            // Request CPU pause (running in RAM in a tight loop).
            // Timeout after 3 seconds — if core 1 is stuck in z80_run or a PIO
            // wait, we still proceed with the reboot rather than hanging forever.
            z80CPU->hold = true;
            {
                int holdTimeoutMs = 3000;
                while (z80CPU->holdAck == false && holdTimeoutMs > 0)
                {
                    sleep_ms(1);
                    holdTimeoutMs--;
                    if ((holdTimeoutMs % 1000) == 0)
                        watchdog_update();
                }
                if (!z80CPU->holdAck)
                {
                    debugf("CFG: Warning — CPU hold ack timeout, force-resetting Core 1\r\n");
                    multicore_reset_core1();
                    sleep_ms(10);
                }
                else
                    debugf("CFG: CPU held OK\r\n");
            }

            // Config download + flash write can take many seconds for large ROM files
            // (512K+ over 10MHz SPI). Disable watchdog during this operation since
            // Keep watchdog active — ESP_readFile_ and waitForHandShake kick it
            // regularly during SPI transfers. If SPI hangs, the watchdog recovers.
            watchdog_update();
            debugf("CFG: Processing JSON config...\r\n");
            if (!processJSONConfig(cfgApp))
            {
                debugf("CFG: Error — Processing JSON config failed\r\n");
            }
            else
            {
                debugf("CFG: JSON config processed OK\r\n");
                // Update the partition table to point to the newly saved config.
                // Without this, the next reboot loads from the OLD activeApp partition.
                if (changeActivePartition(cfgApp) == 0)
                    debugf("CFG: Active partition set to %d\r\n", (int) cfgApp);
                else
                    debugf("CFG: Error — failed to set active partition %d\r\n", (int) cfgApp);
            }
            watchdog_update();

            // Flush out all debug messages prior to reboot.
            debugf("CFG: Rebooting...\r\n");
            for (int a = 0; a < 10000; a++)
            {
                pollUSBtoUART();
            }
            sleep_ms(100);

            // As this is a configuration change, we must now reboot. In the app
            // context the AIRCR SYSRESETREQ below fires immediately; Core 1 was
            // reset via multicore_reset_core1() above so nothing re-kicks the
            // watchdog, and the while(1) prevents fall-through. (The bootloader
            // FW-update path can't use AIRCR and uses a short watchdog countdown.)
            watchdog_reboot(0, 0, 0);
            busy_wait_ms(10);
            *((volatile uint32_t *) (PPB_BASE + 0x0ED0C)) = 0x05FA0004;
            while (1) { tight_loop_contents(); }
        }
    }
}

// Helper to find pending write by filename.
static t_pendingWrites *findPendingWrite(const char *filename)
{
    for (int i = 0; i < numWritesPending; i++)
    {
        if (strcmp(pendingWrites[i].filename, filename) == 0)
        {
            return &pendingWrites[i];
        }
    }
    return NULL;
}

// Method to process intercore requests. Core 1 posts requests and Core 0 services them. Core 1 is dedicated to
// z80 emulation so all requests are asynchronous as it cannot wait for a response.
void processInterCoreCommands(void)
{
    // Locals.
    t_CoreMsg qmsg;
    absolute_time_t currentTime = get_absolute_time();
    uint32_t bytesXfer;
    bool success = false;
    t_MsgType responseType;

    // Go through the list of delayed writes and if any have expired, execute and remove.
    for (int i = 0; i < numWritesPending; i++)
    {
        if (pendingWrites[i].time < currentTime)
        {
            // Call the ESP handler to write the requested file to SD card on the ESP32.
            if (ESP_writeFile(pendingWrites[i].filename, pendingWrites[i].buffer, pendingWrites[i].size))
            {
                success = true;
            }

            // Queue a response message
            t_CoreMsg response = {
                .context = qmsg.context, .type = MSG_WRITE_COMPLETE, .requestId = 0, .response.success = success, .response.size = pendingWrites[i].size};
            queue_try_add(&z80CPU->responseQueue, &response);

            // Remove from pending
            for (int j = 0; j < numWritesPending; j++)
            {
                if (&pendingWrites[j] == &pendingWrites[i])
                {
                    // Free the temp buffer used to buffer file contents.
                    free(pendingWrites[i].buffer);

                    // Shift array (simple, since small size)
                    for (int k = i; k < numWritesPending - 1; k++)
                    {
                        pendingWrites[k] = pendingWrites[k + 1];
                    }
                    numWritesPending--;
                    break;
                }
            }
        }
    }

    // Any processing requests from the CPU?
    bootStage(BOOTP_IC_DEQUEUE);
    while (queue_try_remove(&z80CPU->requestQueue, &qmsg))
    {
        watchdog_update();
        // Store message type in SPI diag bits [27:24], and clear the F/D/R/S breadcrumb flags
        // [31:28] so they reflect only THIS message's progress (they are set again below in FD_LOAD).
        watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] = (watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] & 0x00FFFFFF) |
                                                    (((uint32_t) qmsg.type & 0x0F) << 24);
        plogf("IC:%d ", (int) qmsg.type);
        t_CoreMsg response = {.context = qmsg.context, .requestId = qmsg.requestId, .response.success = false, .response.size = 0};
        bool skipResponse = false;  // Set true for fire-and-forget operations.

        response.requestId = qmsg.requestId;
        response.response.success = false;
        response.response.size = 0;

        // Load a floppy disk image from ESP32 SD card into the Emulations RAM buffer.
        // Retry with delays: ESP32 SD card may not be mounted yet during early boot
        // (SPI slave goes online ~300ms before SD card on OOB restart).
        bootStage(BOOTP_IC_FD_LOAD);
#if defined(INCLUDE_SHARP_DRIVERS)
        if (qmsg.type == MSG_TZFS_SVCREQ)
        {
            // TZFS virtual K64F: the Z80's OUT(0x68) queued this so the SD/SPI work runs here on Core 0. The handler
            // updates svc->result in shared RAM, which the Z80 polls directly — no responseQueue message is needed.
            bootStage(BOOTP_IC_TZFS_SVC);  // breadcrumb: watchdog reset here => stall in a TZFS/CP/M service handler.
            TZFS_processServiceRequest((t_Z80CPU *) qmsg.context);
            skipResponse = true;
        }
        else
#endif
        if (qmsg.type == MSG_CORE0_JOB)
        {
            // A driver's Core-0 job (SD/SPI-backed work that must not run on the emulation core).
            responseType = MSG_JOB_COMPLETE;
            success = false;
            if (qmsg.jobOp.fn)
            {
                qmsg.jobOp.fn(qmsg.jobOp.ctx);
                success = true;
            }
        }
        else if (qmsg.type == MSG_LOAD_FLOPPYDISK)
        {
            responseType = MSG_LOAD_COMPLETE;
            uint8_t *bufBefore = qmsg.fileOp.buffer;
            watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_F;  // bc: entered FD_LOAD
            plogf("FD>");
            debugf("FD_LOAD: file='%s' buf=%p size=%d disk=%d\r\n", qmsg.fileOp.filename, (void *) qmsg.fileOp.buffer, (int) qmsg.fileOp.size, (int) qmsg.fileOp.diskNo);
            watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_D;  // bc: past the FD_LOAD debugf
            plogf("d>");
            watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_R;  // bc: entering the read retry loop
            for (int attempt = 0; attempt < 10; attempt++)
            {
                watchdog_update();
                qmsg.fileOp.buffer = bufBefore;  // Reset in case realloc changed it on a failed partial read.
                plogf("a%d>", attempt);
                watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_S;  // bc: about to issue the SPI-backed floppy read
                bytesXfer = ESP_readFloppyDiskFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **)&qmsg.fileOp.buffer, qmsg.fileOp.size, false, 0, qmsg.fileOp.diskNo);
                plogf("r%lu>", bytesXfer);
                if (bytesXfer > 0)
                    break;
                plogf("F!");
                if (g_fspiLastStatus == IPCF_STATUS_NOTFOUND)
                {
                    debugf("FD_LOAD: file not found — aborting (no retries): %s\r\n", qmsg.fileOp.filename);
                    break;   // Permanent — a missing file won't appear on retry.
                }
                debugf("FD_LOAD: attempt %d failed, retrying in 500ms...\r\n", attempt);
                watchdog_update();
                sleep_ms(500);
            }
            debugf("FD_LOAD: bytesXfer=%lu bufAfter=%p (changed=%d)\r\n", bytesXfer, (void *) qmsg.fileOp.buffer, (qmsg.fileOp.buffer != bufBefore));
            if (bytesXfer > 0)
            {
                success = true;
                response.response.size = bytesXfer;

                // Update the WD1773 filename on Core 0 (safe — no heap contention).
                // This was moved out of wd1773_changeDisk to avoid PSRAM heap races.
                // The context pointer is the WD1773 struct. We access filename directly
                // since the struct layout has filename as the first dynamically allocated field.
                // This is a minimal update — just swap the filename string.
                // Full WD1773 cleanup happens during the init callback (processDeviceResponses).

                // Debug to output a portion of the read in file, re-inverted where applicable.
                /*
                uint8_t *buf = (uint8_t *)qmsg.fileOp.buffer;
                for(uint32_t addr = 0x4fe00; addr <= bytesXfer; addr++) 
                {
                    if((addr) % 32 == 0) 
                    {
                        for(uint32_t idx2=(addr >= 32 ? addr-32 : 0); idx2 < addr; idx2++)
                        {
                            uint8_t memChr = buf[idx2];
                            if(idx2 >= 0x200 && idx2 < 0x1300) memChr = ~memChr;
                            if(idx2 >= 0x1500 && idx2 < 0x2500) memChr = ~memChr;
                            debugf("%c", memChr < 32 || memChr > 126 ? ' ' : memChr);
                        }
                        debugf("\r\n%04lx ", addr);
                    }
                    if(addr % 32 != 0)
                    {
                            uint8_t memChr = buf[addr];
                            if(addr >= 0x200 && addr < 0x1300) memChr = ~memChr;
                            if(addr >= 0x1500 && addr < 0x2500) memChr = ~memChr;
                        debugf("%02x ", memChr);
                    }
                    for(int flush=0; flush < 100; flush++) pollUSBtoUART();
                }
                debugf("\r\n", debugBufferSize);
                */
            }
        }
        else
        {
            // Load a quick disk image from ESP32 SD card into the Emulations RAM buffer.
            // Retry with delays: ESP32 SD card may not be mounted yet during early boot.
            bootStage(BOOTP_IC_QD_LOAD);
            if (qmsg.type == MSG_LOAD_QUICKDISK)
            {
                responseType = MSG_LOAD_COMPLETE;
                uint8_t *bufBefore = qmsg.fileOp.buffer;
                debugf("QD_LOAD: file='%s' buf=%p size=%d\r\n", qmsg.fileOp.filename, (void *) qmsg.fileOp.buffer, (int) qmsg.fileOp.size);
                for (int attempt = 0; attempt < 10; attempt++)
                {
                    qmsg.fileOp.buffer = bufBefore;  // Reset in case realloc changed it on a failed partial read.
                    bytesXfer = ESP_readQuickDiskFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **)&qmsg.fileOp.buffer, qmsg.fileOp.size, true, 0);
                    if (bytesXfer > 0)
                        break;
                    debugf("QD_LOAD: attempt %d failed, retrying in 500ms...\r\n", attempt);
                    watchdog_update();
                    sleep_ms(500);
                }
                debugf("QD_LOAD: bytesXfer=%lu bufAfter=%p (changed=%d)\r\n", bytesXfer, (void *) qmsg.fileOp.buffer, (qmsg.fileOp.buffer != bufBefore));
                if (bytesXfer > 0)
                {
                    success = true;
                    response.response.size = bytesXfer;
                }
            }
            else
            {
                // Load a RAMFILE backup image from ESP32 SD card into the RAMFILE allocated memory buffer.
                // Retry with delays: ESP32 SD card may not be mounted yet during early boot.
                bootStage(BOOTP_IC_RF_LOAD);
                if (qmsg.type == MSG_LOAD_RAMFILE)
                {
                    responseType = MSG_LOAD_COMPLETE;
                    uint8_t *bufBefore = qmsg.fileOp.buffer;
                    for (int attempt = 0; attempt < 3; attempt++)
                    {
                        qmsg.fileOp.buffer = bufBefore;
                        bytesXfer = ESP_readRamFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **)&qmsg.fileOp.buffer, qmsg.fileOp.size, true, 0);
                        if (bytesXfer > 0)
                            break;
                        watchdog_update();
                        sleep_ms(500);
                    }
                    if (bytesXfer > 0)
                    {
                        success = true;
                        response.response.size = bytesXfer;
                    }
                    else
                    {
                        // File doesn't exist — treat as fresh uninitialised RAM board.
                        // Buffer is already pre-filled by the driver (0xFF for Celestite
                        // MZ-1R12, matching empty battery-backed SRAM). The backing file
                        // will be created on first save from the Z80.
                        debugf("RAMFILE: '%s' not found, using pre-filled buffer (%d bytes)\r\n", qmsg.fileOp.filename, (int) qmsg.fileOp.size);
                        success = true;
                        response.response.size = qmsg.fileOp.size;
                    }
                }
                else
                {
                    // Load a file.
                    // Retry with delays: ESP32 SD card may not be mounted yet during early boot.
                    bootStage(BOOTP_IC_FILE_LOAD);
                    if (qmsg.type == MSG_LOAD_FILE)
                    {
                        responseType = MSG_LOAD_COMPLETE;
                        uint8_t *bufBefore = qmsg.fileOp.buffer;
                        for (int attempt = 0; attempt < 10; attempt++)
                        {
                            qmsg.fileOp.buffer = bufBefore;
                            bytesXfer = ESP_readFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **)&qmsg.fileOp.buffer, qmsg.fileOp.size, true, 0);
                            if (bytesXfer > 0)
                                break;
                            watchdog_update();
                            sleep_ms(500);
                        }
                        if (bytesXfer > 0)
                        {
                            success = true;
                            response.response.size = bytesXfer;
                        }
                    }
                    else
                    {
                        // Write an entire file to SD.
                        bootStage(BOOTP_IC_FILE_WRITE);
                        if (qmsg.type == MSG_WRITE_FILE)
                        {
                            responseType = MSG_WRITE_COMPLETE;
                            success = false;

                            // Call the ESP handler to write the requested file to SD card on the ESP32.
                            if (ESP_writeFile(qmsg.fileOp.filename, (uint8_t *) qmsg.fileOp.buffer, qmsg.fileOp.size))
                            {
                                success = true;
                            }
                        }
                        else
                        {
                            // On expiration of timer, Write an entire file to SD.
                            if (qmsg.type == MSG_WRITE_FILE_SCHEDULED)
                            {
                                // Coalesce with any pending for the same file
                                t_pendingWrites *pw = findPendingWrite(qmsg.fileOp.filename);

                                if (pw != NULL)
                                {
                                    // Previously allocated bufffer is expected to remain same size.
                                    memcpy(pw->buffer, qmsg.fileOp.buffer, qmsg.fileOp.size);
                                    pw->size = qmsg.fileOp.size;
                                    pw->diskNo = qmsg.fileOp.diskNo;
                                    pw->time = get_absolute_time() + qmsg.fileOp.timeout;
                                    success = true;
                                }
                                else
                                {
                                    // Add new pending (check space)
                                    if (numWritesPending >= MAX_PENDING_WRITES)
                                    {
                                        // Too many writes, should not occur but if it does, drop the latest write it will be handled by earlier write.
                                    }
                                    else
                                    {
                                        pw = &pendingWrites[numWritesPending];
                                        pw->buffer = (uint8_t *) calloc(1, qmsg.fileOp.size);
                                        if (!pw->buffer)
                                        {
                                            debugf("Could not allocate %dbytes for scheduled write buffer, buffer wont be writted to file:%s\r\n",
                                                   qmsg.fileOp.size,
                                                   qmsg.fileOp.filename);
                                            success = false;
                                        }
                                        else
                                        {
                                            strcpy(pw->filename, qmsg.fileOp.filename);
                                            memcpy(pw->buffer, qmsg.fileOp.buffer, qmsg.fileOp.size);
                                            pw->size = qmsg.fileOp.size;
                                            pw->diskNo = qmsg.fileOp.diskNo;
                                            pw->time = get_absolute_time() + qmsg.fileOp.timeout;
                                            numWritesPending++;
                                            success = true;
                                        }
                                    }
                                }
                            }
                            else
                            {

                                // Write a sector or block of data into a file.
                                if (qmsg.type == MSG_WRITE_SECTOR)
                                {
                                    responseType = MSG_WRITE_COMPLETE;
                                    success = false;

                                    // Call the ESP handler to write a sector to the SD card on the ESP32.
                                    if (ESP_writeSector(qmsg.sectorOp.filename, qmsg.sectorOp.offset, (uint8_t *) qmsg.sectorOp.buffer, qmsg.sectorOp.size))
                                    {
                                        success = true;
                                    }
                                }
                                else
                                {
                                    // Read a sector or block of data from a file.
                                    if (qmsg.type == MSG_READ_SECTOR)
                                    {
                                        responseType = MSG_READ_COMPLETE;
                                        success = false;

                                        // Call the ESP handler to request sector from the given file.
                                        int readBytes =
                                            ESP_readSector(qmsg.fileOp.filename, qmsg.sectorOp.offset, (uint8_t *) qmsg.sectorOp.buffer, qmsg.sectorOp.size);
                                        if (readBytes == qmsg.sectorOp.size)
                                        {
                                            success = true;
                                        }
                                    }
                                    else if (qmsg.type == MSG_LOAD_CONFIG)
                                    {
                                        responseType = MSG_LOAD_COMPLETE;
                                        success = false;
                                    }
                                    else
                                    {
#if defined(INCLUDE_SHARP_DRIVERS) || defined(INCLUDE_OPEN_DRIVERS)
                                        // Network operations (Celestite W5100 emulation).
                                        if (qmsg.type == MSG_NET_CFG)
                                        {
                                            // Write NET_CFG result to shared struct (bypasses responseQueue).
                                            uint8_t ipBuf[4], gwBuf[4], subBuf[4], macBuf[6];
                                            if (celestiteCtrl && ESP_netCfg(ipBuf, gwBuf, subBuf, macBuf))
                                            {
                                                memcpy(celestiteCtrl->netCfgData, ipBuf, 4);
                                                memcpy(celestiteCtrl->netCfgData + 4, gwBuf, 4);
                                                memcpy(celestiteCtrl->netCfgData + 8, subBuf, 4);
                                                memcpy(celestiteCtrl->netCfgData + 12, macBuf, 6);
                                                celestiteCtrl->netCfgSuccess = true;
                                                __dmb();
                                                celestiteCtrl->netCfgReady = true;
                                                debugf("NET_CFG: IP=%d.%d.%d.%d GW=%d.%d.%d.%d\r\n",
                                                       ipBuf[0], ipBuf[1], ipBuf[2], ipBuf[3],
                                                       gwBuf[0], gwBuf[1], gwBuf[2], gwBuf[3]);
                                            }
                                            else if (celestiteCtrl)
                                            {
                                                celestiteCtrl->netCfgSuccess = false;
                                                celestiteCtrl->netCfgReady = true;
                                            }
                                            skipResponse = true;
                                        }
                                        else if (qmsg.type == MSG_NET_SOCKET)
                                        {
                                            uint8_t sockStatus = 0;
                                            uint8_t op = qmsg.netOp.operation;
                                            if (ESP_netSocket(qmsg.netOp.sockNum, op, qmsg.netOp.protocol,
                                                              qmsg.netOp.ipAddr, qmsg.netOp.port, &sockStatus))
                                            {
                                                success = true;
                                            }
                                            debugf("NET_SOCK: s=%d op=%d status=0x%02x\r\n",
                                                   (int)qmsg.netOp.sockNum, (int)op, (int)sockStatus);
                                            // Write result directly to shared struct (bypasses responseQueue).
                                            // Include drivers/Sharp/Celestite.h provides t_Celestite*.
                                            {
                                                if (celestiteCtrl)
                                                {
                                                    celestiteCtrl->netResultSock = qmsg.netOp.sockNum;
                                                    celestiteCtrl->netResultStatus = sockStatus;
                                                    celestiteCtrl->netResultSuccess = success;
                                                    celestiteCtrl->netResultOp = op;
                                                    __dmb();  // Ensure all fields written before setting flag.
                                                    celestiteCtrl->netResultReady = true;
                                                }
                                            }
                                            skipResponse = true;  // Don't also push to queue.
                                        }
                                        else if (qmsg.type == MSG_NET_SEND)
                                        {
                                            uint32_t sent = 0;
                                            ESP_netSend(qmsg.netOp.sockNum, (uint8_t *)qmsg.netOp.buffer,
                                                        qmsg.netOp.size, &sent);
                                            debugf("NET_SEND: s=%d len=%lu sent=%lu\r\n",
                                                   (int)qmsg.netOp.sockNum, (unsigned long)qmsg.netOp.size, (unsigned long)sent);
                                            skipResponse = true;  // Fire-and-forget.
                                        }
                                        else if (qmsg.type == MSG_NET_RECV)
                                        {
                                            uint32_t recvd = 0;
                                            ESP_netRecv(qmsg.netOp.sockNum, (uint8_t *)qmsg.netOp.buffer,
                                                        qmsg.netOp.size, &recvd);
                                            if (celestiteCtrl)
                                            {
                                                if (recvd > 0)
                                                {
                                                    // Data available — signal to IDM handler.
                                                    celestiteCtrl->netRecvLen = recvd;
                                                    celestiteCtrl->netRecvSock = qmsg.netOp.sockNum;
                                                    __dmb();
                                                    celestiteCtrl->netRecvReady = true;
                                                    debugf("NET_RECV: s=%d len=%lu\r\n", (int)qmsg.netOp.sockNum, (unsigned long)recvd);
                                                }
                                                else
                                                {
                                                    // No data yet — clear pending so next RX_RSR poll retries.
                                                    celestiteCtrl->netRecvPending[qmsg.netOp.sockNum] = false;
                                                }
                                            }
                                            skipResponse = true;
                                        }
                                        else if (qmsg.type == MSG_NET_PING)
                                        {
                                            uint32_t rtt = 0xFFFFFFFF;
                                            if (celestiteCtrl && ESP_netPing(qmsg.netOp.ipAddr, &rtt))
                                            {
                                                // Write RTT directly to memoReg (read by Z80 via port 67h).
                                                celestiteCtrl->memoReg = (rtt < 255) ? (uint8_t)rtt : 0xFE;
                                                debugf("PING: RTT=%d ms\r\n", (int)rtt);
                                            }
                                            skipResponse = true;
                                        }
#endif // INCLUDE_SHARP_DRIVERS || INCLUDE_OPEN_DRIVERS
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // No response for scheduled events as they are rapid and many. Scheduled events are for storing
        // data where the host writes adhoc so it cuts down on physical writes, only when the host has stopped
        // writing is the data flushed.
        if (qmsg.type != MSG_WRITE_FILE_SCHEDULED && !skipResponse)
        {
            bootStage(BOOTP_IC_RESPONSE);
            response.type = responseType;
            response.response.success = success;
            if (qmsg.type == MSG_LOAD_QUICKDISK || qmsg.type == MSG_LOAD_FLOPPYDISK)
                debugf("IC_RESP: type=%d success=%d size=%lu ctx=%p\r\n", (int) responseType, (int) success, response.response.size, response.context);
            watchdog_update();
            plogf("Q>");
            {
                int qRetry = 5000;  // ~5 seconds max wait
                while (!queue_try_add(&z80CPU->responseQueue, &response) && qRetry-- > 0)
                {
                    sleep_ms(1);
                    if ((qRetry % 1000) == 0)
                        watchdog_update();
                }
                if (qRetry <= 0)
                {
                    plogf("QF!");
                    debugf("IC_RESP: WARNING — response queue full, dropped!\r\n");
                }
                else
                    plogf("q ");
            }
        }
        bootStage(BOOTP_IC_DEQUEUE);
    }
    bootStage(BOOTP_IC_DONE);
}

// Main entry point
int main(void)
{
    // Enable watchdog for recovery if partition 2 hangs.
    // Do NOT write scratch registers here — they hold the previous boot's
    // diagnostic data which we need to read below.
    watchdog_enable(30000, true);

    // Snapshot the previous boot's last stage BEFORE any bootStage() call clobbers scratch[6]. (Previously prevStage
    // was read only after bootStage(BOOTP_PIO_INIT) below, so it always read back PIO_INIT — masking the real hang.)
    uint32_t prevStage = watchdog_hw->scratch[BOOTP_SCR_STAGE];

    // Locals.
    uint32_t taskCount = 1000000;
    bool     clkInit = false;
    int      cpuFreq = 150000000;
    int      psramFreq = 133000000;
    enum     vreg_voltage voltage = VREG_VOLTAGE_1_10;

    // Stabilise the ESP32 reset/mode pins immediately to prevent
    // floating GPIOs from glitching the ESP32 into reset during RP2350 boot.
    // After POR or watchdog reset, all GPIO pull-ups are cleared and pins float.
    // A floating ESP_RST (GPIO 40) LOW pulse resets the ESP32.
    gpio_init(PIN_ESP_RST);
    gpio_pull_up(PIN_ESP_RST);
    gpio_set_dir(PIN_ESP_RST, GPIO_IN);
    gpio_init(PIN_ESP_MODE);
    gpio_pull_up(PIN_ESP_MODE);
    gpio_set_dir(PIN_ESP_MODE, GPIO_IN);

    // Initialise PIO to perform low level CPU interface.
    bootStage(BOOTP_PIO_INIT);
    int pioInitResult = Z80CPU_init_pio();

    // Use the CHIP_RESET register to determine reset cause. NOTE: the HAD_POR/HAD_BOR/HAD_RUN_LOW
    // bits are READ-ONLY status latches (ACCESS "RO") — they cannot be cleared by writing, and any
    // POWMAN write without the 0x5AFE password is rejected and sets POWMAN_BADPASSWD. The old
    // write-back here did nothing except trip BADPASSWD, and left HAD_POR permanently reading 1
    // (sticky since the last real power-on) — which is why every reset banner showed resetCause
    // 0x00010000 regardless of the true cause. Do NOT write it. The reliable watchdog indicator is
    // watchdog_caused_reboot() + watchdog_hw->reason (captured below), NOT this register.
    io_rw_32 resetCause = *(io_rw_32 *) (POWMAN_BASE + POWMAN_CHIP_RESET_OFFSET);

    // Read previous boot's progress from watchdog scratch registers.
    // These survive watchdog/soft resets (only POR clears them).
    uint32_t prevMagic = watchdog_hw->scratch[BOOTP_SCR_MAGIC];
    // prevStage was captured at the top of main() (before bootStage(BOOTP_PIO_INIT) overwrote scratch[6]).
    uint32_t prevRstCause = watchdog_hw->scratch[BOOTP_SCR_RSTCAUS];
    bool prevWasWatchdog = watchdog_caused_reboot();
    // Real watchdog reason (survives the reset; NOT cleared until read/re-armed): bit0=TIMER (the
    // 30s countdown expired), bit1=FORCE (watchdog_reboot()). This is the trustworthy signal — the
    // POWMAN resetCause above is a sticky POR latch and cannot distinguish watchdog from power-on.
    uint32_t wdReason = watchdog_hw->reason;
    // A TIMER watchdog (bit0) = a real 30s hang. A FORCE watchdog (bit1) with no TIMER = a deliberate
    // watchdog_reboot() (config-apply / IPL-Reset / FW-update) — NOT a hang, so it must not be recorded
    // as a failed boot attempt, must not clear the hang history, and must not print the hang banner.
    bool prevWasForced = prevWasWatchdog && (wdReason & WATCHDOG_REASON_FORCE_BITS) && !(wdReason & WATCHDOG_REASON_TIMER_BITS);

    // Save boot attempt history (up to 4 previous attempts).
    // Each entry: bits[31:28]=attempt# (4b), bits[27:20]=stage (8b), bits[19:0]=resetCause (20b)
    // 20-bit resetCause covers bits 0-19 of POWMAN_CHIP_RESET (includes POR, BOR, RUN, watchdog).
    // On a real (TIMER) watchdog hang: shift history and record the failed attempt.
    // On a deliberate (FORCE) reboot: leave history untouched. On POR: clear all history.
    if (prevWasWatchdog && !prevWasForced && prevMagic == BOOTP_MAGIC)
    {
        // Count consecutive watchdog resets from history.
        uint8_t attemptCount = (uint8_t) (((watchdog_hw->scratch[BOOTP_SCR_HIST3] >> 28) & 0xF) + 1);
        // Shift history: [0]←[1]←[2]←[3]←new
        watchdog_hw->scratch[BOOTP_SCR_HIST0] = watchdog_hw->scratch[BOOTP_SCR_HIST1];
        watchdog_hw->scratch[BOOTP_SCR_HIST1] = watchdog_hw->scratch[BOOTP_SCR_HIST2];
        watchdog_hw->scratch[BOOTP_SCR_HIST2] = watchdog_hw->scratch[BOOTP_SCR_HIST3];
        watchdog_hw->scratch[BOOTP_SCR_HIST3] = ((uint32_t) (attemptCount & 0xF) << 28) |
                                                 ((prevStage & 0xFF) << 20) |
                                                 (prevRstCause & 0xFFFFF);
    }
    else if (prevWasForced)
    {
        // Deliberate reboot — neither a failure nor a power-on; preserve any existing hang history.
    }
    else if (resetCause & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS))
    {
        // POR — clear all history.
        watchdog_hw->scratch[BOOTP_SCR_HIST0] = 0;
        watchdog_hw->scratch[BOOTP_SCR_HIST1] = 0;
        watchdog_hw->scratch[BOOTP_SCR_HIST2] = 0;
        watchdog_hw->scratch[BOOTP_SCR_HIST3] = 0;
    }

    // Start fresh: mark this boot's progress.
    watchdog_hw->scratch[BOOTP_SCR_MAGIC] = BOOTP_MAGIC;
    watchdog_hw->scratch[BOOTP_SCR_STAGE] = BOOTP_START;
    watchdog_hw->scratch[BOOTP_SCR_RSTCAUS] = resetCause;
    watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] = 0;  // Reset SPI diag counters for this boot

    // Enable hardware watchdog — 30 second timeout.
    // Core 0 must call watchdog_update() regularly or the chip resets.
    // This catches random startup hangs (PSRAM/USB/clock instability)
    // and ensures automatic recovery without requiring a power cycle.
    // 30s is large enough for: SPI protocol resync after RP2350 reset
    // (2-3 retry cycles × 3s HS timeout = ~9s), large file transfers
    // (512K ROMs over 10MHz SPI), and flash writes during config downloads.
    watchdog_enable(30000, true);

    // On soft reset (not POR/BOR), the USB controller was active before the reset.
    // The RP2350 reboots so fast (~10ms boot ROM + XIP) that the host PC may not
    // detect the USB disconnect (requires >2.5ms SE0). Hold a delay here so the
    // host sees the gap between the old connection and the new tusb_init().
    if (!(resetCause & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS)))
    {
        busy_wait_ms(50);
    }

    // Initialise PSRAM chip select (ESP32 pins already configured above).
    gpio_set_function(PIN_PSRAM_CS1, GPIO_FUNC_XIP_CS1);

    // Setup active app config pointer.
    flashAppConfigHeader = (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR + (FLASH_APP_CONFIG_SIZE * (flashPart->activeApp - 1)));

    // If Flash Config holds valid data, use the stored values rather than defaults.
    if (flashConfigHeader->s.core.s.configured == FLASH_APP_CONFIGURED_FLAG)
    {
        cpuFreq = flashConfigHeader->s.core.s.cpufreq;
        psramFreq = flashConfigHeader->s.core.s.psramfreq;
        voltage = flashConfigHeader->s.core.s.voltage;
    }

    // Use any overrides set in the running application config.
    if (flashAppConfigHeader->s.configured == FLASH_APP_CONFIGURED_FLAG && flashAppConfigHeader->s.cpufreq != 0)
        cpuFreq = flashAppConfigHeader->s.cpufreq;
    if (flashAppConfigHeader->s.configured == FLASH_APP_CONFIGURED_FLAG && flashAppConfigHeader->s.psramfreq != 0)
        psramFreq = flashAppConfigHeader->s.psramfreq;
    if (flashAppConfigHeader->s.configured == FLASH_APP_CONFIGURED_FLAG && flashAppConfigHeader->s.voltage != 0)
        voltage = flashAppConfigHeader->s.voltage;

    // Guard against psramFreq == 0 from uninitialized or legacy config data.
    if (psramFreq <= 0)
        psramFreq = 133000000;

    // Setup runtime Voltage / Frequency. Overclock to maximise emulation accuracy.
    //voltage = VREG_VOLTAGE_1_25;
    //cpuFreq   = 300000000;
    //psramFreq = 109000000;
    bootStage(BOOTP_CLK_SET);
    vreg_disable_voltage_limit();  // Allow voltages above 1.30V for overclocking
    vreg_set_voltage(voltage);
    sleep_ms(5);
    // Pre-set flash QMI timing for the target CPU frequency BEFORE raising the clock.
    // set_sys_clock_hz() does NOT update QMI M0 timing — without this, the flash SPI
    // clock exceeds 133MHz spec when sys_clk goes above ~266MHz, causing a hang.
    psram_set_flash_timing_for_freq(cpuFreq);
    // The PLL can only produce frequencies that are VCO/(postdiv1*postdiv2) where
    // VCO is 750-1600 MHz and postdiv values are 1-7.  Not all frequencies are
    // achievable.  Search downward in 1 MHz steps from the requested frequency
    // to find the nearest one the PLL can lock to.
    clkInit = false;
    {
        uint32_t tryFreq = cpuFreq;
        uint32_t minFreq = (cpuFreq > 10000000) ? cpuFreq - 10000000 : 50000000;
        while (tryFreq >= minFreq)
        {
            if (set_sys_clock_hz(tryFreq, false))
            {
                psram_set_qmi_timing();  // Optimize flash M0 timing for actual clock — runs from RAM
                clkInit = true;
                cpuFreq = tryFreq;
                break;
            }
            tryFreq -= 1000000;  // Step down 1 MHz
        }
    }
    // clkInit result checked later after debug is online.

    // Initialise the PSRAM - all heap space is stored in PSRAM (see main_memmap.ld).
    // Retry with increasing delays if detection fails — PSRAM chip may need time to stabilize
    // after power-on, or may be stuck in QPI mode from a power glitch.
    uint32_t intrStash = save_and_disable_interrupts();
    psramSize = psram_init(PIN_PSRAM_CS1, psramFreq);
    restore_interrupts(intrStash);
    bootStage(psramSize ? BOOTP_PSRAM_OK : BOOTP_PSRAM_INIT);
    for (int retry = 0; !psramSize && retry < 5; retry++)
    {
        sleep_ms(10 * (retry + 1));
        intrStash = save_and_disable_interrupts();
        psramSize = psram_init(PIN_PSRAM_CS1, psramFreq);
        restore_interrupts(intrStash);
    }

    if (!psramSize)
    {
        // PSRAM not detected — cannot continue. Bring up USB debug so the user can see the error.
        stdio_init_all();
        initDebug();
        initUSBBridge();
        debugf("FATAL: PSRAM not detected (0 bytes). Power cycle required.\r\n");
        while (true)
        {
            watchdog_update();
            pollUSBtoUART();
        }
    }

    // The .psram section is NOLOAD, and the C runtime clears only .bss: its variables held what the chip powered up
    // with, or what the last run left (the NABU menu took such bytes for a path to boot).
    {
        extern uint8_t __psram__[], __data_heap_start[];
        memset(__psram__, 0, (size_t) (__data_heap_start - __psram__));
    }

    // Kick watchdog before stdio init (PSRAM init + retries can take time).
    watchdog_update();
    bootStage(BOOTP_STDIO_INIT);

    // Initialise stdio.
    stdio_init_all();

    // If enabled, initialise debug storage.
    initDebug();

    // Delayed message as debug was not online.
    if (!clkInit)
    {
        // No achievable frequency found within 10 MHz of the requested value.
        set_sys_clock_khz(133000, true);
        debugf("\r\n\n\nSetting cpufreq to %dMHz failed (no PLL solution within 10MHz), defaulting to 133MHz.\r\n", cpuFreq / 1000000);
    }
    else
    {
        debugf("\r\n\n\nCPU clock set to %lu MHz (actual %lu Hz)\r\n",
               (unsigned long)(cpuFreq / 1000000), (unsigned long)clock_get_hz(clk_sys));
    }

    // Measure the host clock frequency on GPIO 35 before PIO takes over the pin.
    // Uses the PWM counter in input mode — the hardware counts rising edges on the
    // GPIO pin while we time a 100ms window.  Accurate and reliable even at MHz rates.
    uint32_t hostClkHz = 0;
    {
        const uint HOST_CLK_PIN = 35;
        const uint32_t MEASURE_US = 100000;  // 100ms measurement window
        uint slice = pwm_gpio_to_slice_num(HOST_CLK_PIN);
        uint chan = pwm_gpio_to_channel(HOST_CLK_PIN);

        // Configure GPIO as PWM input (B channel counts rising edges).
        gpio_set_function(HOST_CLK_PIN, GPIO_FUNC_PWM);
        pwm_config cfg = pwm_get_default_config();
        pwm_config_set_clkdiv_mode(&cfg, PWM_DIV_B_RISING);  // Count rising edges on channel B
        pwm_config_set_clkdiv(&cfg, 1);                       // No clock divider
        pwm_init(slice, &cfg, false);                          // Don't start yet

        // Clear counter then run for the measurement window.
        pwm_set_counter(slice, 0);
        pwm_set_enabled(slice, true);
        uint64_t startUs = time_us_64();
        while ((time_us_64() - startUs) < MEASURE_US)
            tight_loop_contents();
        pwm_set_enabled(slice, false);

        uint16_t count = pwm_get_counter(slice);
        // PWM counter is 16-bit (max 65535).  Use a 10ms window for good accuracy.
        // At 3.5 MHz that's ~35,468 edges (within range).  At 6.5 MHz (max for 16-bit
        // in 10ms) it would be ~65,000.  For clocks > 6.5 MHz use 1ms window instead.
        uint32_t windowUs = 10000;  // 10ms default
        pwm_set_counter(slice, 0);
        pwm_set_enabled(slice, true);
        startUs = time_us_64();
        while ((time_us_64() - startUs) < windowUs)
            tight_loop_contents();
        pwm_set_enabled(slice, false);
        count = pwm_get_counter(slice);

        // If counter is near overflow, reduce window and re-measure.
        if (count > 60000)
        {
            windowUs = 1000;  // 1ms window for higher frequencies
            pwm_set_counter(slice, 0);
            pwm_set_enabled(slice, true);
            startUs = time_us_64();
            while ((time_us_64() - startUs) < windowUs)
                tight_loop_contents();
            pwm_set_enabled(slice, false);
            count = pwm_get_counter(slice);
        }

        hostClkHz = (uint32_t)count * (1000000 / windowUs);
        debugf("Host clock (GPIO35): %u edges in %lums = %lu.%03lu MHz\r\n",
               (unsigned)count, (unsigned long)(windowUs / 1000),
               (unsigned long)(hostClkHz / 1000000),
               (unsigned long)((hostClkHz % 1000000) / 1000));

        // Release the pin — PIO will reconfigure it.
        gpio_deinit(HOST_CLK_PIN);
    }

    // Initialise the Z80 CPU.
    bootStage(BOOTP_Z80_INIT);
    z80CPU = Z80CPU_init();
    if (z80CPU)
        z80CPU->hostClkHz = hostClkHz;

    if (pioInitResult ||  // PIO not initialised?
        !z80CPU)          // If memory allocation or setup issues, no point continuing. Cant send a debug message yet.
    {
        // Bring debug output online.
        initUSBBridge();
        debugf("Failed to initialise IO/CPU.\r\n");

        // Handle allocation failure as needed.
        while (true)
        {
            watchdog_update();
            pollUSBtoUART();
        }
    }

    // Kick watchdog before USB init.
    watchdog_update();
    bootStage(BOOTP_USB_INIT);

    // Initialise serial communications and USB early so the host PC can enumerate
    // the USB device during any subsequent wait loops (ESP_HS sync, Core 1 FIFO).
    initSerial();
    tusb_init();
#ifdef INCLUDE_DBGSH
    dbgshInit();
#endif

    bootStage(BOOTP_ESP_HS_SYNC);
    // On power up, synchronise with the ESP32.
    if (resetCause & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS))
    {
        // Wait for the ESP32 to pull HS LOW (indicates it has booted and configured HS as output LOW).
        // Timeout after 5 seconds to prevent permanent hang if ESP32 is slow or stuck.
        // Call tud_task() during the wait to keep USB responsive for enumeration.
        gpio_init(PIN_ESP_HS);
        gpio_pull_up(PIN_ESP_HS);
        gpio_set_dir(PIN_ESP_HS, GPIO_IN);
        {
            int hsTimeoutMs = 5000;
            while (gpio_get(PIN_ESP_HS) == 1 && hsTimeoutMs > 0)
            {
                tud_task();
                sleep_ms(1);
                hsTimeoutMs--;
                if ((hsTimeoutMs % 1000) == 0)
                    watchdog_update();
            }
        }
    }

    bootStage(BOOTP_CORE1_LAUNCH);
    // Ensure Core 1 is in a clean state before launch. After an AIRCR system
    // reset (used by partition switch and firmware update), Core 1 may not have
    // finished its bootrom parking sequence by the time Core 0 reaches here.
    // multicore_reset_core1 forces Core 1 back to the bootrom wait loop.
    multicore_reset_core1();
    sleep_ms(10);

    // Setup core 1 to run the Z80 CPU.
    multicore_launch_core1(core1Main);

    // Wait until the core comes online (10 second timeout).
    // Core 1 runs Z80CPU_cpu_init() then signals via FIFO. If it crashes (e.g. PSRAM
    // access failure, NULL pointer in driver init), we must not block forever.
    // Poll in short intervals so tud_task() keeps USB responsive during the wait.
    uint32_t coreFlag = 0;
    {
        bootStage(BOOTP_CORE1_WAIT);
        int fifoWaitMs = 10000;
        while (fifoWaitMs > 0)
        {
            if (multicore_fifo_pop_timeout_us(1000ULL, &coreFlag))
                break;
            tud_task();
            fifoWaitMs--;
            if ((fifoWaitMs % 1000) == 0)
                watchdog_update();
        }
        if (fifoWaitMs <= 0)
        {
            debugf("FATAL: Core 1 failed to start within 10 seconds.\r\n");
            while (true)
            {
                watchdog_update();
                pollUSBtoUART();
            }
        }
    }

    // Core 1 is up and running the Z80, so start watching for execution stalls.  Machines that refresh
    // DRAM only from the Z80's /RFSH cycles (the Amstrad PCW) corrupt memory during any pause in
    // emulation, and the resulting stray pixels and crash arrive minutes later with nothing in the log
    // to connect them to the cause.  Costs Core 1 nothing - see t_Z80CPU.stallMon.
    Z80CPU_stallMonStart(z80CPU);

    bootStage(BOOTP_FSPI_INIT);
    // Initialise FSPI/ESP and validate all running.
    bool fspiOk = (coreFlag == 1) && FSPI_init();
    bootStage(BOOTP_ESP_INIT);
    bool espOk = fspiOk && ESP_init();
    bootStage(BOOTP_OOB_SEND);
    if (!fspiOk || !espOk)
    {
        // Indicate issue and enter loop requiring reset.
        //initUSBBridge();
        debugf("Failed to initialise FSPI/ESP.\r\n");

        // Handle allocation failure as needed.
        while (true)
        {
            watchdog_update();
            pollUSBtoUART();
        }
    }

    // Power on exceptions.
    if (resetCause & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS))
    {
    }

    // Reset exceptions.
    if (resetCause & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS)
    {
    }

    bootStage(BOOTP_USB_POLL);
    for (int idx = 0; idx < 10000; idx++)
    {
        pollUSBtoUART();
    }

    // Send OOB on POR/BOR only — this was the original working configuration.
    // The OOB tells the ESP32 to restart with the fast 100ms delay, ensuring
    // Tell ESP32 to reinitialize its SPI slave via OOB (UART), then send NOP
    // flush to unblock ESP32's spi_slave_transmit so it can process the request.
    // This runs on ALL reset types (POR, watchdog, RUN, AIRCR):
    //  - The OOB sets g_spi_clear_requested in the ESP32's IO task
    //  - The NOP flush completes any stuck SPI transaction on the ESP32
    //  - When spi_slave_transmit returns, CommandProcessor sees the flag and
    //    calls spi_slave_free + fspi.init() for a clean SPI slave
    //  - On POR: ESP32 is booting, OOB/NOP timeout harmlessly. The ESP32 boots
    //    with a fresh SPI slave anyway.
    {
        debugf("SPI: Sending OOB SPI clear...\r\n");
        FSPI_sendOOB(FSPI_OOB_CMD_RESET_INPUT);
        sleep_ms(50);  // Give OOB time to arrive via UART
        watchdog_update();

        // NOP flush: completes any stuck ESP32 SPI transaction, unblocking
        // the CommandProcessor to process the SPI clear flag.
        // Only attempt if HS is HIGH (ESP32 SPI armed). If HS is LOW (ESP32
        // still booting or SPI not initialized), skip — no point burning
        // 3s per timeout. On POR, the ESP32 boots fresh with clean SPI anyway.
        for (int flush = 0; flush < 3; flush++)
        {
            watchdog_update();
            if (!gpio_get(PIN_ESP_HS))
            {
                debugf("SPI: flush[%d] HS=0 skipped (ESP32 not ready)\r\n", flush);
                sleep_ms(500);  // Brief wait for ESP32 SPI to come online
                continue;
            }
            uint32_t payloadLen = 0;
            uint8_t *r = FSPI_sendBinaryCmd(IPCF_CMD_NOP, "", IPCF_NOP_ACKCAP, 0, 0, 0, NULL, 0, &payloadLen);   // no ack: a command here is ignored, so it is re-sent.
            debugf("SPI: flush[%d] HS=%d result=%s\r\n", flush, gpio_get(PIN_ESP_HS), r ? "OK" : "FAIL");
            sleep_ms(200);  // Give ESP32 time to reinit SPI slave after flag
        }
    }

    debugf("Freq:%dHz, psramFreq:%d, voltage:%d, ver:%s build:%s %s\r\n",
           cpuFreq, psramFreq, voltage, romID.version, BUILD_TIMESTAMP, BUILD_GITHASH);

    // A deliberate reboot (config-apply / IPL-Reset / FW-update all call watchdog_reboot()) is NOT a
    // hang — report it plainly, with no misleading "hung at stage" / history / SPI-diag dump.
    if (prevWasForced)
    {
        debugf("*** Reboot — forced (config-apply / IPL / FW-update), reason=0x%lX ***\r\n", wdReason);
    }
    // Show previous boot's progress only if this was a real (TIMER) watchdog hang.
    else if (prevWasWatchdog && prevMagic == BOOTP_MAGIC)
    {
        static const char *stageNames[] = {
            [0]                  = "UNKNOWN",
            [BOOTP_START]        = "START",
            [BOOTP_CLK_SET]      = "CLK_SET",
            [BOOTP_PSRAM_INIT]   = "PSRAM_INIT",
            [BOOTP_PSRAM_OK]     = "PSRAM_OK",
            [BOOTP_STDIO_INIT]   = "STDIO_INIT",
            [BOOTP_PIO_INIT]     = "PIO_INIT",
            [BOOTP_Z80_INIT]     = "Z80_INIT",
            [BOOTP_USB_INIT]     = "USB_INIT",
            [BOOTP_USB_POLL]     = "USB_POLL",
            [BOOTP_ESP_HS_SYNC]  = "ESP_HS_SYNC",
            [BOOTP_CORE1_LAUNCH] = "CORE1_LAUNCH",
            [BOOTP_CORE1_WAIT]   = "CORE1_WAIT",
            [BOOTP_FSPI_INIT]    = "FSPI_INIT",
            [BOOTP_ESP_INIT]     = "ESP_INIT",
            [BOOTP_OOB_SEND]     = "OOB_SEND",
            [BOOTP_MAIN_LOOP]    = "MAIN_LOOP",
            [BOOTP_ML_POLL_USB]  = "ML:POLL_USB",
            [BOOTP_ML_INTERCORE] = "ML:INTERCORE",
            [BOOTP_ML_SPI_NOP]   = "ML:SPI_NOP",
            [BOOTP_ML_SPI_CMD]   = "ML:SPI_CMD",
            [BOOTP_ML_INF]       = "ML:INF",
            [BOOTP_ML_TASKS]     = "ML:TASKS",
            [BOOTP_ML_LOOP_END]  = "ML:LOOP_END",
            [BOOTP_IC_DEQUEUE]   = "IC:DEQUEUE",
            [BOOTP_IC_FD_LOAD]   = "IC:FD_LOAD",
            [BOOTP_IC_QD_LOAD]   = "IC:QD_LOAD",
            [BOOTP_IC_RF_LOAD]   = "IC:RF_LOAD",
            [BOOTP_IC_FILE_LOAD] = "IC:FILE_LOAD",
            [BOOTP_IC_FILE_WRITE]= "IC:FILE_WRITE",
            [BOOTP_IC_RESPONSE]  = "IC:RESPONSE",
            [BOOTP_IC_DONE]      = "IC:DONE",
        };
        const char *name = (prevStage <= BOOTP_IC_DONE) ? stageNames[prevStage] : "INVALID";
        // reason bit0=TIMER (30s expiry), bit1=FORCE (watchdog_reboot). resetCause is the sticky POR
        // latch (see the note where it is read) — kept for POR/BOR context only, not the true cause.
        debugf("*** WATCHDOG RESET — previous boot hung at stage 0x%02lX (%s), reason=0x%lX (%s), resetCause=0x%08lX[sticky] ***\r\n",
               prevStage, name, wdReason,
               (wdReason & WATCHDOG_REASON_TIMER_BITS) ? "TIMER" : (wdReason & WATCHDOG_REASON_FORCE_BITS) ? "FORCE" : "?",
               prevRstCause);

        // Dump boot attempt history (oldest first).
        debugf("    Boot attempt history (oldest → newest):\r\n");
        for (int h = 0; h < 4; h++)
        {
            uint32_t hist = watchdog_hw->scratch[BOOTP_SCR_HIST0 + h];
            if (hist == 0)
                continue;
            uint8_t hAttempt = (hist >> 28) & 0xF;
            uint8_t hStage = (hist >> 20) & 0xFF;
            uint32_t hRstCause = hist & 0xFFFFF;
            const char *hName = (hStage <= BOOTP_IC_DONE) ? stageNames[hStage] : "INVALID";
            debugf("    [%d] attempt=%d stage=0x%02X (%s) resetCause=0x%05lX\r\n",
                   h, hAttempt, hStage, hName, hRstCause);
        }
        // Show SPI diagnostics from the last failed boot.
        uint32_t spiDiag = watchdog_hw->scratch[BOOTP_SCR_SPIDIAG];
        if (spiDiag != 0)
        {
            debugf("    SPI diag: T1_to=%d T3_to=%d bad=%d ok=%d msgType=%d bc=%c%c%c%c\r\n",
                   (spiDiag >> 18) & 0x3F, (spiDiag >> 12) & 0x3F,
                   (spiDiag >> 6) & 0x3F, spiDiag & 0x3F,
                   (spiDiag >> 24) & 0x0F,                // last dequeued message type
                   (spiDiag & SPIDIAG_BC_F) ? 'F' : '-',  // F = entered FD_LOAD block
                   (spiDiag & SPIDIAG_BC_D) ? 'D' : '-',  // D = past debugf in FD_LOAD
                   (spiDiag & SPIDIAG_BC_R) ? 'R' : '-',  // R = entering readFloppyDiskFile retry loop
                   (spiDiag & SPIDIAG_BC_S) ? 'S' : '-'); // S = about to issue the SPI-backed floppy read
        }
    }
    else if (prevWasWatchdog)
    {
        debugf("*** WATCHDOG RESET — no valid previous stage (magic=0x%08lX) ***\r\n", prevMagic);
    }

    // Show bootloader's boot decision from scratch[4] (set by bootloader before branchToApp).
    // scratch[4] is SPIDIAG — overwritten later at line ~1347, so read it NOW.
    {
        uint32_t blDecision = watchdog_hw->scratch[BOOTP_SCR_SPIDIAG];
        if ((blDecision & 0xFFFF0000) == 0xB0070000)
            debugf("    Bootloader: BRANCH to app %d\r\n", blDecision & 0xFF);
        else if ((blDecision & 0xFFFF0000) == 0xFA110000)
            debugf("    Bootloader: VALIDATION FAILED for app %d\r\n", blDecision & 0xFF);
        else if ((blDecision & 0xFFFF0000) == 0xBAD00000)
            debugf("    Bootloader: PRE-CHECK FAILED for app %d\r\n", blDecision & 0xFF);
    }

    // Check PSRAM for fault diagnostic data from a previous boot's crash.
    // The fault handler writes to PSRAM_DIAG_ADDR (0x117FFF00) which survives
    // watchdog resets. This captures faults that occur before USB is ready.
    {
        volatile uint32_t *psramDiag = (volatile uint32_t *) 0x157FFF00;   // Uncached, as FaultHandlers.c.
        if (psramDiag[0] == 0xFA017000)  // PSRAM_DIAG_MAGIC
        {
            static const char *faultNames[] = {"?", "HardFault", "MemManage", "BusFault", "UsageFault"};
            uint32_t ftype = psramDiag[1];
            const char *fname = (ftype >= 1 && ftype <= 4) ? faultNames[ftype] : "Unknown";
            debugf("*** PREVIOUS BOOT FAULT (%s on core %lu) ***\r\n", fname, psramDiag[15]);
            debugf("    PC=0x%08lX LR=0x%08lX SP=0x%08lX\r\n", psramDiag[2], psramDiag[3], psramDiag[4]);
            debugf("    R0=0x%08lX R1=0x%08lX R2=0x%08lX R3=0x%08lX\r\n",
                   psramDiag[5], psramDiag[6], psramDiag[7], psramDiag[8]);
            debugf("    R12=0x%08lX PSR=0x%08lX CFSR=0x%08lX HFSR=0x%08lX\r\n",
                   psramDiag[9], psramDiag[10], psramDiag[11], psramDiag[12]);
            debugf("    BFAR=0x%08lX MMFAR=0x%08lX\r\n", psramDiag[13], psramDiag[14]);
            // Clear the diagnostic so we don't show it again
            psramDiag[0] = 0;
        }
    }

    // Dump any PSRAM boot log from a previous failed boot (before USB was ready).
    dump_plog();

    // SPI resync: the boot NOP flush runs before the ESP32 SPI slave is ready
    // (HS=0), and the memory dump / version info takes several seconds.  By now
    // the ESP32 has armed its SPI slave but the first buffer may be stale (all
    // zeros).  Drain it with a few NOP attempts so the main loop starts clean.
    for (int resync = 0; resync < 5; resync++)
    {
        watchdog_update();
        if (!gpio_get(PIN_ESP_HS))
        {
            sleep_ms(200);
            continue;
        }
        uint32_t payloadLen = 0;
        uint8_t *r = FSPI_sendBinaryCmd(IPCF_CMD_NOP, "", IPCF_NOP_ACKCAP, 0, 0, 0, NULL, 0, &payloadLen);   // no ack: a command here is ignored, so it is re-sent.
        debugf("SPI: resync[%d] HS=%d result=%s\r\n", resync, gpio_get(PIN_ESP_HS), r ? "OK" : "FAIL");
        if (r)
            break;  // SPI link is good
        sleep_ms(200);
    }

    // Start the virtual device periodic tick.  This MUST happen on Core 0: it claims a hardware alarm,
    // and the alarm fires on whichever core claimed it.  Free running device work (the CTC prescaler and
    // down counters) then runs here rather than adding load to Core 1's Z80 hot path.  It is a no-op
    // when no such device is configured.
    devicesStartCore0Tick();

    bootStage(BOOTP_MAIN_LOOP);
    plogf("ML>");

    // Permanent loop, servicing USB/UART for debug/message output along with all regular tasks as we dont have a scheduler
    // installed, so it is done manually. Core 1 is permanently dedicated to the Z80, Core 0 is for service tasks.
    while (true)
    {
        // Kick the watchdog to prevent automatic reset.
        watchdog_update();

        // Poll the serial / usb devices, xfer between as necessary and listen out for firmware update request.
        bootStage(BOOTP_ML_POLL_USB);
        pollUSBtoUART();

        // Report anything the execution stall monitor has found.  Done here rather than in its timer
        // callback because that is an IRQ and debugf takes a mutex this loop may be holding.  Present
        // in every build: the release firmware has no debug shell to query, so without this the
        // monitor would collect evidence nobody could read.
        Z80CPU_stallMonPoll(z80CPU);

#ifdef INCLUDE_DBGSH
        // Poll the debug shell on CDC channel 1.
        dbgshPoll(z80CPU);
#endif

        // Process any inter core commands, ie. requests for ESP32 services such as files.
        bootStage(BOOTP_ML_INTERCORE);
        processInterCoreCommands();

        // Poll ESP32 for reverse commands every 100 ms via SPI NOP.
        bootStage(BOOTP_ML_SPI_NOP);
        {
            static uint32_t lastNopMs = 0;
            static uint32_t lastInfoMs = 0;
            static char spiCmd[IPCF_FILENAME_LEN];
            uint32_t nowMs = to_ms_since_boot(get_absolute_time());
            bool infDue = (nowMs - lastInfoMs >= 5000);
            if (nowMs - lastNopMs >= 100 && !infDue)
            {
                lastNopMs = nowMs;
                ESP_pollNop(spiCmd, sizeof(spiCmd));

                // CPU retire rate every 10s - M1 cycles/s, T-states/s and the speed against the measured host
                // clock - so the speed is readable without the debug shell. Counters live in Z80CPU.c; the
                // 6502 model prints the same line. Costs Core 0 a division every 10s, Core 1 nothing.
                {
                    extern uint32_t          g_z80InstrCount;
                    extern volatile uint32_t g_z80CycleCount;
                    static uint32_t tickMs = 0, lastI = 0, lastC = 0;
                    uint32_t nowT = to_ms_since_boot(get_absolute_time());
                    if (tickMs == 0)
                        tickMs = nowT;
                    else if (nowT - tickMs >= 10000)
                    {
                        uint32_t di = *(volatile uint32_t *) &g_z80InstrCount - lastI, dc = g_z80CycleCount - lastC;
                        lastI += di; lastC += dc;
                        uint32_t el = nowT - tickMs; tickMs = nowT;
                        uint32_t ips = (uint32_t) ((uint64_t) di * 1000u / el);
                        uint32_t cps = (uint32_t) ((uint64_t) dc * 1000u / el);
                        uint32_t hostHz = z80CPU ? z80CPU->hostClkHz : 0;
                        if (hostHz > 100000u)
                            debugf("cpu: %lu instr/s, %lu emu-cyc/s, speed=%lu%% of real\r\n", (unsigned long) ips,
                                   (unsigned long) cps, (unsigned long) ((uint64_t) cps * 100u / hostHz));
                        else
                            debugf("cpu: %lu instr/s, %lu emu-cyc/s\r\n", (unsigned long) ips, (unsigned long) cps);
                    }
                }
                bootStage(BOOTP_ML_SPI_CMD);
                processSPICommands(spiCmd);
            }
            if (infDue)
            {
                bootStage(BOOTP_ML_INF);

                // Compute effective Z80 emulation speed from the loop counter.
                // emulLoopCount is a 32-bit counter incremented on Core 1 after each
                // z80_run(T_STATES_PER_LOOP) call — a single aligned 32-bit read is atomic on ARM.
                // Each loop iteration executes ~T_STATES_PER_LOOP Z80 T-states.
                if (z80CPU)
                {
                    static uint32_t prevLoops = 0;
                    static uint32_t prevMs = 0;
                    uint32_t curLoops = z80CPU->emulLoopCount;
                    if (nowMs > prevMs)
                    {
                        uint32_t deltaLoops = curLoops - prevLoops;  // handles 32-bit wrap
                        uint32_t deltaMs = nowMs - prevMs;
                        if (deltaMs > 0)
                            z80CPU->emulSpeedHz = (uint32_t)((uint64_t)deltaLoops * T_STATES_PER_LOOP * 1000ULL / deltaMs);
                    }
                    prevLoops = curLoops;
                    prevMs = nowMs;
                }

                lastInfoMs = nowMs;
                ESP_sendVersionInfo(z80CPU);
            }
        }

        // Run any repeating tasks, sufficiently spaced out.
        bootStage(BOOTP_ML_LOOP_END);
        switch (--taskCount)
        {
            // A single-shot startup can be added at any point in down count
	    // from 1000000 to 101.
            case 101:
		break;

            case 0:
                taskCount = 100;
                break;

            default:
                break;
        }
    }

    // Normally no exit, but for tidyness, tidy up.
    ESP_deinit();
    FSPI_deinit();
    Z80CPU_deinit(z80CPU);

    // Should never reach here.
    __builtin_unreachable();

    //#define AIRCR_Register (*((volatile uint32_t*)(PPB_BASE + 0x0ED0C)))
    //AIRCR_Register = 0x5FA0004;
}
