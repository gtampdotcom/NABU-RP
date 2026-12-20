/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Z80CPU.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU
//                  This file contains the struct and functions used in creating a virtual Z80 which is
//                  realised in physical hardware.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the z80 struct.
//                  May 2026 v1.1 - Updates to the PIO / handler logic.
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

#include "hardware/sync.h"
#include "Z80CPU.h"
#include "pcprof.h"      // Core-1 PC-sampling profiler (dbgsh 'pcprof'): PCPROF_POLL() in the run loop.

// Retire counters (dbgsh 'cpustat', the periodic 'cpu:' line): M1 cycles - a prefixed instruction counts
// its prefix bytes as well - and emulated T-states per run slice. Plain stores on the hot path; readers
// on Core 0 take them as volatile.
uint32_t          g_z80InstrCount = 0;
volatile uint32_t g_z80CycleCount = 0;

#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <unistd.h>             // sbrk() for the pre-alloc heap check in romBufferGet.
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include <pico/multicore.h>
#include <hardware/pio.h>
// #include <hardware/dma.h>  // DMA for PIO reads — disabled pending boot investigation
#include "hardware/vreg.h"
#include "hardware/watchdog.h"
#include "cJSON.h"
#include "intercore.h"
#include "ESP.h"
#include "usb_bridge.h"
#include "devices.h"
#if defined(TARGET_MODEL_AMSTRAD)
#include "z80_amstrad.pio.h"      // The PCW's own copy of the bus engine - PIO timing work for the
                                  // gate array's /WAIT wave stays off the other machines.  Program
                                  // and symbol names match z80.pio, so nothing else changes here.
#else
#include "z80.pio.h"              // File is generated from z80.pio during make.
#endif
#if defined(TARGET_MODEL_AMSTRAD)
#include "drivers/Amstrad/PCW9512.h"  // PCW_busIntAckIM1 - the IM1 INTA cycle lives in the driver.
#endif

// Include Device drivers.
#ifdef INCLUDE_SHARP_DRIVERS
#include "drivers/Sharp/MZ700.h"  // Sharp MZ700 Persona driver.
#include "drivers/Sharp/MZ800.h"  // Sharp MZ-800 Persona driver.
#include "drivers/Sharp/MZ1500.h" // Sharp MZ-1500 Persona driver.
#include "drivers/Sharp/MZ80A.h"  // Sharp MZ80A Persona driver.
#include "drivers/Sharp/MZ80K.h"  // Sharp MZ-80K Persona driver.
#include "drivers/Sharp/MZ80B.h"  // Sharp MZ-80B Persona driver.
#include "drivers/Sharp/MZ2000.h" // Sharp MZ-2000 Persona driver.
#include "drivers/Sharp/MZ2200.h" // Sharp MZ-2200 Persona driver.
#include "drivers/Sharp/MZ2500.h" // Sharp MZ-2500 Persona driver.
#include "drivers/Sharp/X1.h"     // Sharp X1 / X1 Turbo Persona driver.
#endif
#ifdef INCLUDE_AMSTRAD_DRIVERS
#include "drivers/Amstrad/PCW9512.h"  // Amstrad PCW-9512 Persona driver.
#include "drivers/Amstrad/PCW8256.h"  // Amstrad PCW-8256/8512 Persona driver (shares the 9512 core).
#endif
#ifdef INCLUDE_TATUNG_DRIVERS
#include "drivers/Tatung/EinsteinTC01.h"  // Tatung Einstein TC-01 Persona driver.
#endif
#ifdef INCLUDE_NABU_DRIVERS
#include "drivers/NABU/NabuPC.h"           // NABU PC Persona driver.
#endif
#ifdef INCLUDE_OPEN_DRIVERS
#include "drivers/Other/Open.h"  // Open (generic/experimenter) Persona driver.
#endif


//--------------------------------------------
//               .----._.----.                
//     A11 <-01--|1         o|--40-> A10      
//     A12 <-02--|           |--39-> A09      
//     A13 <-03--|           |--38-> A08      
//     A14 <-04--|           |--37-> A07      
//     A15 <-05--|           |--36-> A06      
//     CLK --06->|           |--35-> A05      
//      D4 <-07->|           |--34-> A04      
//      D3 <-08->|.---------.|--33-> A03      
//      D5 <-09->|| ZILOG   ||--32-> A02      
//      D6 <-10->|| Z80     ||--31-> A01      
//     +5V --11--|| CPU     ||--30-> A00      
//      D2 <-12->||         ||--29-- GND      
//      D7 <-13->|'---------'|--28-> RFSH     
//      D0 <-14->|           |--27-> M1       
//      D1 <-15->|           |<-26-- RESET    
//     INT --16->|           |<-25-- BUSREQ   
//     NMI --17->|           |<-24-- WAIT     
//    HALT <-18--|           |--23-> BUSACK   
//    MREQ <-19--|           |--22-> WR       
//    IORQ <-20--|           |--21-> RD       
//               '-----------'                
//--------------------------------------------

// Compile time options.
//#define DEBUG_PIO  1                    // Enable PIO debug logging

// PIO setup
static PIO pio_0 = pio0, pio_1 = pio1, pio_2 = pio2_hw;

#ifdef INCLUDE_DBGSH
    // Instruction capture buffer in SRAM — written by Core 1 callbacks, read by Core 0 dbgsh.
    volatile uint8_t g_dbgInstrBytes[4];
    volatile uint8_t g_dbgInstrLen;
    // Bus address captured from GPIO during M1 fetch (not overwritten by operand reads).
    volatile uint16_t g_dbgBusFetchAddr;
    // Force extra wait state(s) in M1 fetch cycle for diagnostic testing.
    volatile uint8_t g_dbgForceM1Wait;
    // Force extra wait state(s) in IO read/write cycles for diagnostic testing.
    volatile uint8_t g_dbgForceIOWait;
    
    // Early boot trace — captures the first N physical bus operations (M1 fetch + mem read).
    // Written by Core 1 callbacks, read by Core 0 debug shell via 'busdiag log'.
    #define BOOT_TRACE_SIZE 2048
    typedef struct {
        uint16_t addr;
        uint8_t  data;
        uint8_t  flags;   // bit 0: 1=M1 fetch, 0=mem read. bit 1: 1=write. bit 2: 1=IO.
    } t_BootTraceEntry;
    // In PSRAM: the debug build has no SRAM to spare (the plugins' overlay fills it). Not cleared - the count says
    // what is valid - and only written once the Z80, whose memory is PSRAM too, is running.
#ifndef BUILD_SIM
    __attribute__((section(".psram.dbgsh")))
#endif
    volatile t_BootTraceEntry g_bootTrace[BOOT_TRACE_SIZE];
    volatile uint32_t g_bootTraceCount = 0;
    volatile bool g_bootTraceActive = true;  // Auto-stops after bootstrap exit (OUT F8h,0) or buffer full
#endif

// PIO 0 state machines.
//     IRQ 0 - SM0 - ADDRESS LOAD
//     IRQ 1 - SM1 - DATA LOAD
static uint sm_addr = PIO_SM_0;               //  4 words
static uint sm_data = PIO_SM_1;               //  7 words
                                              // 11 total words
// PIO 1 state machines.
//     IRQ 0 - SM0 - CYCLE START
//     IRQ 5 - SM3 - REFRESH
//     IRQ 6 - SM1 - BUSACK
static uint smCycle = PIO_SM_0;               // 21 words
static uint sm_busrq = PIO_SM_1;              // 10 words
                                              // 31 total words

// PIO 2 state machines.
//     IRQ 1 - SM1 - WAIT
//     IRQ 2 - SM2 - SYNC
//     IRQ 3 - SM3 - RESET
//     IRQ 4 - SM0 - NMI
static uint sm_nmi = PIO_SM_0;                //  6 words
static uint sm_wait = PIO_SM_1;               //  6 words
static uint sm_sync = PIO_SM_2;               //  3 words
static uint sm_reset = PIO_SM_3;              //  9 words

// PIO program offsets — non-static when dbgsh is included so the piodbg
// command can display SM PC relative to program base.
#ifdef INCLUDE_DBGSH
    uint offset_addr = 0, offset_data = 0;
    uint offsetCycle = 0, offset_busrq = 0;
    uint offset_nmi  = 0, offset_wait = 0, offset_sync = 0, offset_reset = 0;
#else
    static uint offset_addr = 0, offset_data = 0;
    static uint offsetCycle = 0, offset_busrq = 0;
    static uint offset_nmi = 0, offset_wait = 0, offset_sync = 0, offset_reset = 0;
#endif
                                              // 24 total words

// DMA channel for PIO RX FIFO → memory transfer (disabled — causes boot failure).
// TODO: investigate DMA init timing / conflict with SPI DMA channels.
static int g_dmaReadCh = -1;

// Cycle-engine context for machine-specific bus-cycle variants (see Z80CPU.h).
t_Z80PioCtx g_z80PioCtx;

// z80_cycle PIO program label offsets (relative to offsetCycle).
// These must match the instruction indices in z80.pio's z80_cycle program.
#define CYCLE_WAIT          7                 // cycle_wait: TW wait state loop entry
#define CYCLE_WAIT_EVAL     9                 // cycle_wait_eval: /WAIT pin check
#define CYCLE_DATA         11                 // cycle_data: T3 data sampling
#define CYCLE_REFRESH      15                 // cycle_refresh: T3/T4 refresh phase
#define CYCLE_END          21                 // cycle_end: cleanup / signal done

//-------------------------------------------------------------------------------------------------
// JSON configration helper tables.
//-------------------------------------------------------------------------------------------------

// Lookup table for core voltages.
const t_doubleValuePair voltageMap[] = {
    {0.85, VREG_VOLTAGE_0_85},                ///< 0.85 V
    {0.90, VREG_VOLTAGE_0_90},                ///< 0.90 V
    {0.95, VREG_VOLTAGE_0_95},                ///< 0.95 V
    {1.00, VREG_VOLTAGE_1_00},                ///< 1.00 V
    {1.05, VREG_VOLTAGE_1_05},                ///< 1.05 V
    {1.10, VREG_VOLTAGE_1_10},                ///< 1.10 V
    {1.15, VREG_VOLTAGE_1_15},                ///< 1.15 V
    {1.20, VREG_VOLTAGE_1_20},                ///< 1.20 V
    {1.25, VREG_VOLTAGE_1_25},                ///< 1.25 V
    {1.30, VREG_VOLTAGE_1_30},                ///< 1.30 V
    {1.35, VREG_VOLTAGE_1_35},                ///< 1.35 V (overclocking — requires vreg_disable_voltage_limit)
    {1.40, VREG_VOLTAGE_1_40},                ///< 1.40 V (overclocking — requires vreg_disable_voltage_limit)
    {1.50, VREG_VOLTAGE_1_50},                ///< 1.50 V (overclocking — requires vreg_disable_voltage_limit)
};
const size_t voltageMapSize = sizeof(voltageMap) / sizeof(voltageMap[0]);

// Lookup table for memory types.
// This table defines the types of memory an external JSON config can configure.
// Other memory types exist, such as PTR but these are currently left for internal use by drivers or
// virtual persona's.
static const t_StringValuePair memoryTypeMap[] = {
    {"PHYSICAL",     MEMBANK_TYPE_PHYSICAL},
    {"PHYSICALVRAM", MEMBANK_TYPE_PHYSICAL_VRAM},
    {"PHYSICALHW",   MEMBANK_TYPE_PHYSICAL_HW},
    {"RAM",          MEMBANK_TYPE_RAM},
    {"VRAM",         MEMBANK_TYPE_VRAM},
    {"ROM",          MEMBANK_TYPE_ROM},
    {"FUNC",         MEMBANK_TYPE_FUNC},
};
static const size_t memoryTypeMapSize = sizeof(memoryTypeMap) / sizeof(memoryTypeMap[0]);

// Lookup table for function mappings.
// Functions are used as replacement to memory/IO blocks or single addresses for read/write, ie. inbyte = func(addr, outbyte),
// OR as additions which are executed in tandem to an internal memory access (not IO) but any returned inbyte is discarded.
// This table allows JSON configuration to specify a function by giving a text name which is then mapped to the actual
// internal function.
static const t_FuncMap funcMap[] = {
    {"DRAMREFRESH", (t_MemoryFunc) Z80CPU_refreshDRAM},                         // This function is intended to perform dummy M1 Fetch cycles in order
                                                                                // to refresh host DRAM during internal RAM access.
};
static const size_t funcMapSize = sizeof(funcMap) / sizeof(funcMap[0]);

// Lookup table for task mappings.
// This table defines a set of selectable tasks to perform post memory block configuration. They are specified
// in the JSON setup of 'memory' address space and executed after the internal configuration has been set according
// to the JSON properties.
// ie. Copy host motherboard ROM to internal RAM based ROM (CPPTORAM).
static const t_TaskMap taskMap[] = {
    {"COPYTOPHYSICAL", (t_MemoryTask) Z80CPU_taskMirrorInternalRAMToPhysical},  // This task copies internal RAM to host motherboard memory.
    {"COPYTORAM", (t_MemoryTask) Z80CPU_taskMirrorPhysicalToInternalRAM},       // This task copies host motherboard memory into internal RAM.
};
static const size_t taskMapSize = sizeof(taskMap) / sizeof(taskMap[0]);

// Lookup table for Device driver or Persona function mappings.
// This table defines a set of functions which implements a virtual device driver, ie. a RAM disk
// or installs a complete persona, such as an MZ700, where memory banking, virtual devices such as cassette (from SD image),
// Ramdisk etc are configured.
//
// In the JSON configuration, the virtual device driver or persona is referenced by a text name, many such entries can
// exist according to requirements.
static const t_VirtualFuncMap virtualFuncMap[] = {

    // Drivers included with the Base Z80 model.
#ifdef INCLUDE_SHARP_DRIVERS
    {"MZ700", (t_VirtualFunc) MZ700_Init},                                      // This virtual function creates a Sharp MZ700 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ700 logic.
    {"MZ800", (t_VirtualFunc) MZ800_Init},                                      // This virtual function creates a Sharp MZ-800 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ-800 logic.
    {"MZ1500", (t_VirtualFunc) MZ1500_Init},                                    // This virtual function creates a Sharp MZ-1500 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ-1500 logic.
    {"MZ80A", (t_VirtualFunc) MZ80A_Init},                                      // This virtual function creates a Sharp MZ80A 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ80A logic.
    {"MZ80K", (t_VirtualFunc) MZ80K_Init},                                      // This virtual function creates a Sharp MZ-80K 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ-80K logic.
    {"MZ80B", (t_VirtualFunc) MZ80B_Init},                                      // This virtual function creates a Sharp MZ-80B 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ-80B logic.
    {"MZ2000", (t_VirtualFunc) MZ2000_Init},                                    // This virtual function creates a Sharp MZ-2000 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ-2000 logic.
    {"MZ2200", (t_VirtualFunc) MZ2200_Init},                                    // This virtual function creates a Sharp MZ-2200 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ-2200 logic.
    {"MZ2500", (t_VirtualFunc) MZ2500_Init},                                    // This virtual function creates a Sharp MZ-2500 'persona' whereby
                                                                                // it sets up devices and memory structure to replicate the MZ-2500 logic.
    {"X1", (t_VirtualFunc) X1_Init},                                            // This virtual function creates a Sharp X1 / X1 Turbo 'persona': the real X1
                                                                                // runs in physical mode; this wires the virtual interface cards (built-in FDC, CMT).
#endif

    // Drivers included with the Base Z80 model.
#ifdef INCLUDE_AMSTRAD_DRIVERS
    {"PCW9512", (t_VirtualFunc) PCW9512_Init},                                  // This virtual function creates an Amstrad PCW-9512 'persona'.
    {"PCW8256", (t_VirtualFunc) PCW8256_Init},                                  // This virtual function creates an Amstrad PCW-8256/8512 'persona' —
                                                                                // the same machine as the 9512 bar the dot matrix printer.
#endif

#ifdef INCLUDE_TATUNG_DRIVERS
    {"EinsteinTC01", (t_VirtualFunc) EinsteinTC01_Init},                        // This virtual function creates a Tatung Einstein TC-01 'persona'.
#endif

#ifdef INCLUDE_NABU_DRIVERS
    {"NabuPC", (t_VirtualFunc) NabuPC_Init},                                    // This virtual function creates a NABU PC 'persona'.
#endif

#ifdef INCLUDE_OPEN_DRIVERS
    {"Open", (t_VirtualFunc) Open_Init},                                        // This virtual function creates a generic/experimenter Z80 'persona' which
                                                                                // exposes only the machine-agnostic virtual interface cards.
#endif

#ifdef INCLUDE_OTHER_DRIVERS
#endif
};
static const size_t virtualFuncMapSize = sizeof(virtualFuncMap) / sizeof(virtualFuncMap[0]);

// Function to compare a string to an array of constants (case-insensitive) and return a value
uint8_t Z80CPU_getMemoryType(const char *input)
{
    // Locals.

    if (!input)
    {
        return (MEMBANK_TYPE_UNKNOWN);
    }

    // Iterate through the lookup table
    for (size_t i = 0; i < memoryTypeMapSize; i++)
    {
        const char *constant = memoryTypeMap[i].constant;
        size_t constantLen = strlen(constant);
        // Compare case-insensitively and ensure exact match
        if (strncasecmp(input, constant, constantLen) == 0 && strlen(input) == constantLen)
        {
            return (memoryTypeMap[i].value);
        }
    }

    return (MEMBANK_TYPE_UNKNOWN);
}

// Function to map a function name to a function pointer (case-insensitive)
t_MemoryFunc Z80CPU_getMemoryFunc(const char *funcName)
{
    // Locals.

    if (!funcName)
    {
        return NULL;
    }

    // Loop through looking for a function name match and if found return the address of the internal function.
    for (size_t i = 0; i < funcMapSize; i++)
    {
        const char *constant = funcMap[i].funcName;
        size_t constantLen = strlen(constant);
        if (strncasecmp(funcName, constant, constantLen) == 0 && strlen(funcName) == constantLen)
        {
            return funcMap[i].funcPtr;
        }
    }

    return NULL;
}

// Function to map a task name to a function pointer (case-insensitive)
t_MemoryTask Z80CPU_getMemoryTask(const char *taskName)
{
    // Locals.

    // Exit if no name provided!
    if (!taskName)
    {
        return NULL;
    }

    // Loop through looking for a function name match and if found return the address of the internal function.
    for (size_t i = 0; i < taskMapSize; i++)
    {
        const char *constant = taskMap[i].taskName;
        size_t constantLen = strlen(constant);
        if (strncasecmp(taskName, constant, constantLen) == 0 && strlen(taskName) == constantLen)
        {
            return taskMap[i].taskPtr;
        }
    }

    return NULL;
}

// Function to map a virtual function name to a function pointer (case-insensitive)
t_VirtualFunc Z80CPU_getVirtualFunc(const char *funcName)
{
    // Locals.

    if (!funcName)
    {
        return NULL;
    }

    // Loop through looking for a function name match and if found return the address of the internal function.
    for (size_t i = 0; i < virtualFuncMapSize; i++)
    {
        const char *constant = virtualFuncMap[i].virtualFuncName;
        size_t constantLen = strlen(constant);
        if (strncasecmp(funcName, constant, constantLen) == 0 && strlen(funcName) == constantLen)
        {
            return virtualFuncMap[i].virtualFuncPtr;
        }
    }

    return NULL;
}

// Method to copy a file stored in FlashRAM into a Z80 Banked RAM.
//
uint32_t Z80CPU_ReadROM(t_FlashAppConfigHeader *appConfig,
                        const char *fileName,
                        void *ctx,
                        void *cfg,
                        void (*cb)(void *ctx, void *cfg, char *buf, int len),
                        uint8_t *memLocation,
                        int maxLen,
                        int startFilePos)
{
    // Locals.
    int maxCopyLen = 0;

    // Scan through list of stored ROMS looking for a match on filename. The filename includes the original SD card path to make it unique.
    for (int idx = 0; idx < appConfig->s.romCount; idx++)
    {
        // Found ROM?
        if (strcmp(fileName, appConfig->s.ROMS[idx].filename) == 0)
        {
            // If a callback is provided, call it to handle the ROM otherwise manually copy.
            if (cb != NULL)
            {
                cb(ctx, cfg, (char *) (FLASH_RAM_BASE + appConfig->s.ROMS[idx].addr), (int) appConfig->s.ROMS[idx].size);
            }
            else
            {
                // Adjust the max copy length according to start of file position and ROM size.
                maxCopyLen = (((int) appConfig->s.ROMS[idx].size - startFilePos) >= maxLen) ? maxLen : ((int) appConfig->s.ROMS[idx].size - startFilePos);

                // Only copy if start of file pos is less than the total size of the ROM.
                if (appConfig->s.ROMS[idx].size > startFilePos && maxCopyLen > 0)
                {
                    // Copy data out of FlashRAM to RAM, starting at startFilePos
                    memcpy(memLocation, (uint8_t *) (FLASH_RAM_BASE + appConfig->s.ROMS[idx].addr + startFilePos), maxCopyLen);
                }
            }
        }
    }

    // Return number of bytes copied.
    return (maxCopyLen > 0 ? (uint32_t) maxCopyLen : 0);
}

// Helper function for parsing the JSON configuration and setting up the memory configuration.
bool Z80CPU_configMemoryFromJSON(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, cJSON *memorymap, size_t items)
{
    // Locals.
    bool result = true;

    // Iterate over memory array
    for (size_t i = 0; i < items; i++)
    {
        cJSON *memoryItem = cJSON_GetArrayItem(memorymap, i);
        if (!cJSON_IsObject(memoryItem))
        {
            continue;
        }

        // Extract fields
        cJSON *jenable = cJSON_GetObjectItem(memoryItem, "enable");
        cJSON *jload = cJSON_GetObjectItem(memoryItem, "load");
        cJSON *jaddr = cJSON_GetObjectItem(memoryItem, "addr");
        cJSON *jsize = cJSON_GetObjectItem(memoryItem, "size");
        cJSON *jtype = cJSON_GetObjectItem(memoryItem, "type");
        cJSON *jfunc = cJSON_GetObjectItem(memoryItem, "func");
        cJSON *jtcycwait = cJSON_GetObjectItem(memoryItem, "tcycwait");
        cJSON *jtcycsync = cJSON_GetObjectItem(memoryItem, "tcycsync");
        cJSON *jbank = cJSON_GetObjectItem(memoryItem, "bank");
        cJSON *jtask = cJSON_GetObjectItem(memoryItem, "task");
        cJSON *jfile = cJSON_GetObjectItem(memoryItem, "file");
        cJSON *jfileofs = cJSON_GetObjectItem(memoryItem, "fileofs");

        bool enabled = !(cJSON_IsNumber(jenable) && jenable->valueint != 1);
        // "load" controls whether the ROM file is loaded into PSRAM.
        // enable:1 always implies load:1 (override).  If not specified, defaults to enable value.
        bool loadRom = enabled ? true : (cJSON_IsNumber(jload) && jload->valueint == 1);

        // Skip entries which are neither enabled nor load-only.
        if (!enabled && !loadRom)
        {
            continue;
        }

        // Validate fields, first mandatory fields.
        if (!cJSON_IsNumber(jaddr) || !cJSON_IsNumber(jsize) || !cJSON_IsString(jtype) || !cJSON_IsNumber(jbank) || (int32_t) jaddr->valuedouble < 0 ||
            (uint32_t) jaddr->valuedouble >= 0x10000 || (int32_t) jsize->valuedouble < MEMORY_BLOCK_SIZE || (uint32_t) jsize->valuedouble >= 0x10000 ||
            (int16_t) jbank->valueint < 0 || (uint16_t) jbank->valueint >= MEMORY_ATTR_BANKS)
        {
            continue;
        }

        // Setup the primary memory pointer according to the parameters provided. JSON currently only configures
        // per memory block, any finer granularity is done via a virtual driver function setup in the 'virtual' array.
        uint16_t block = (uint32_t) jaddr->valuedouble / MEMORY_BLOCK_SIZE;
        uint8_t bank = (uint8_t) jbank->valueint;
        uint16_t blockAddr = (block * MEMORY_BLOCK_SIZE);
        uint16_t blockBankAddr = blockAddr + ((uint16_t) jbank->valuedouble * MEMORY_PAGE_SIZE);
        uint16_t blockSize = (uint16_t) jsize->valuedouble < MEMORY_BLOCK_SIZE ? MEMORY_BLOCK_SIZE : ((uint16_t) jsize->valuedouble / MEMORY_BLOCK_SIZE) * MEMORY_BLOCK_SIZE;
        uint8_t memType = Z80CPU_getMemoryType(jtype->valuestring);

        // If a function is provided, store address.
        t_MemoryFunc thisFunc = NULL;
        if (!cJSON_IsNull(jfunc) && cJSON_IsString(jfunc))
        {
            thisFunc = Z80CPU_getMemoryFunc(jfunc->valuestring);
        }

        // If wait states are required, store.
        uint8_t tcycwait = 0;
        if (!cJSON_IsNull(jtcycwait) && cJSON_IsNumber(jtcycwait) && jtcycwait->valueint <= 255)
        {
            tcycwait = (uint8_t) jtcycwait->valueint;
        }

        // If T cycle synchronisation is required for internal ROM/RAM, store.
        uint8_t tcycsync = false;
        if (!cJSON_IsNull(jtcycsync) && cJSON_IsNumber(jtcycsync) && jtcycsync->valueint <= 1)
        {
            tcycsync = (uint8_t) jtcycsync->valueint == 1 ? true : false;
        }

        // Only configure memory map and function pointers if the entry is enabled.
        // Load-only entries (load:1, enable:0) skip this — they just load the file into PSRAM.
        if (enabled)
        {
            // Setup an associated function or NULL if none (or PHYSICAL) for all regions in the block.
            // PHYSICAL_VRAM can have a function associated as it may be prudent to render in internal RAM and then copy to
            // physical VRAM and vis-a-viz.
            for (uint16_t idx = 0; idx < blockSize; idx++)
            {
                t_MemoryFunc func = ((memType == MEMBANK_TYPE_PHYSICAL || memType == MEMBANK_TYPE_PHYSICAL_HW) ? NULL : thisFunc);
                MEMIO_SET(cpu, blockAddr + idx, func);
            }
            switch (memType)
            {
                case MEMBANK_TYPE_PHYSICAL:
                case MEMBANK_TYPE_PHYSICAL_VRAM:
                case MEMBANK_TYPE_PHYSICAL_HW:
                case MEMBANK_TYPE_VRAM:
                    for (uint16_t idx = 0; idx < blockSize / MEMORY_BLOCK_SIZE; idx++)
                    {
                        cpu->_membankPtr[block + idx] = (memType << 24) | (bank << 16) | (blockAddr + (idx * MEMORY_BLOCK_SIZE));
                    }
                    break;
                case MEMBANK_TYPE_RAM:
                case MEMBANK_TYPE_ROM:
                    for (uint16_t idx = 0; idx < blockSize / MEMORY_BLOCK_SIZE; idx++)
                    {
                        cpu->_membankPtr[block + idx] = (memType << 24) | (bank << 16) | (blockAddr + (idx * MEMORY_BLOCK_SIZE));
                        cpu->_memAttr[bank][block + idx].waitStates = tcycwait;
                        cpu->_memAttr[bank][block + idx].tCycSync = tcycsync;
                    }
                    break;
                case MEMBANK_TYPE_FUNC:
                    for (uint16_t idx = 0; idx < blockSize / MEMORY_BLOCK_SIZE; idx++)
                    {
                        cpu->_membankPtr[block + idx] = (memType << 24) | (bank << 16) | (blockAddr + (idx * MEMORY_BLOCK_SIZE));
                    }
                    break;
                case MEMBANK_TYPE_UNKNOWN:
                default:
                    break;
            }
        }

        // File offset, ie. start of ROM image to copy from.
        uint32_t fileofs = 0;
        if (!cJSON_IsNumber(jfileofs))
        {
            fileofs = jfileofs->valueint;
        }

        // Load ROM file and execute tasks only if load flag is set.
        if (loadRom)
        {
            // If a filename is provided then we need to read a file and load it into internal RAM addressed by the given
            // address + Bank offset for size bytes (regardless of ROM size). This allows the loading of RAM Banks if needed.
            if (jfile->valuestring != NULL && jfile->valuestring[0] != 0x00)
            {
                // Read the file from ESP32.
                result = Z80CPU_ReadROM(appConfig, jfile->valuestring, NULL, NULL, NULL, &cpu->_z80PSRAM->RAM[blockBankAddr], blockSize, fileofs);
            }
        }

        // Execute any requested task, ie. Mirror hardware ROM to internal RAM.
        // Task is run last in case reverse loading of a file to physical memory is required.
        // Tasks run if either enabled or load is set (tasks may copy data between physical and virtual).
        if (enabled || loadRom)
        {
            if (!cJSON_IsNull(jtask) && cJSON_IsString(jtask))
            {
                // Only run on block boundaries.
                t_MemoryTask thisTask = Z80CPU_getMemoryTask(jtask->valuestring);
                if (thisTask != NULL)
                    thisTask(cpu, blockBankAddr, blockAddr, blockSize);
            }
        }
    }

    return (result);
}

// Helper function for parsing the JSON configuration and setting up the IO configuration.
bool Z80CPU_configIOFromJSON(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, cJSON *iomap, size_t items)
{
    // Locals.
    bool result = true;

    // Iterate over IO array
    for (size_t i = 0; i < items; i++)
    {
        cJSON *ioItem = cJSON_GetArrayItem(iomap, i);
        if (!cJSON_IsObject(ioItem))
        {
            continue;
        }

        // Extract fields
        cJSON *jenable = cJSON_GetObjectItem(ioItem, "enable");
        cJSON *jaddr = cJSON_GetObjectItem(ioItem, "addr");
        cJSON *jsize = cJSON_GetObjectItem(ioItem, "size");
        cJSON *jtype = cJSON_GetObjectItem(ioItem, "type");
        cJSON *jfunc = cJSON_GetObjectItem(ioItem, "func");

        // Skip entries which arent enabled.
        if (cJSON_IsNumber(jenable) && jenable->valueint != 1)
        {
            continue;
        }

        // Validate fields
        if (!cJSON_IsNumber(jaddr) || !cJSON_IsNumber(jsize) || !cJSON_IsString(jtype) || !cJSON_IsString(jfunc) || (int32_t) jaddr->valuedouble < 0 ||
            (uint32_t) jaddr->valuedouble >= 0x10000 || (int32_t) jsize->valuedouble < 0 || (uint32_t) jsize->valuedouble > 0x10000 ||
            ((uint32_t) jaddr->valuedouble + (uint32_t) jsize->valuedouble) > 0x10000)
        {
            continue;
        }

        // IO can either be a physical location or a function to return a value, ie. virtual device. Pointers are
        // allocated 1 per IO location. The Z80 can address 64K IO locations with the BC register, so
        // we ensure all can be configured even though most implementations only use the lower 256 locations.
        if (strcasecmp(jtype->valuestring, "PHYSICAL") == 0)
        {
            for (uint32_t idx = 0; idx < (uint32_t) jsize->valuedouble; idx++)
            {
                cpu->_z80PSRAM->ioPtr[(uint16_t) jaddr->valuedouble + idx] = NULL;
            }
        }
        else if (strcasecmp(jtype->valuestring, "FUNC") == 0)
        {
            t_MemoryFunc thisFunc = Z80CPU_getMemoryFunc(jfunc->valuestring);
            for (uint32_t idx = 0; idx < (uint32_t) jsize->valuedouble; idx++)
            {
                cpu->_z80PSRAM->ioPtr[(uint16_t) jaddr->valuedouble + idx] = thisFunc;
            }
        }
    }

    return (result);
}

// Helper function for parsing the JSON configuration and setting up the Driver configuration struct used by drivers to
// initialise.
bool Z80CPU_configDriversFromJSON(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, cJSON *drvMap, size_t drvCount)
{
    // Locals.
    bool result = true;

    // Allocate memory for the array of driver configurations.
    if (!cpu->_drivers.driver)
        cpu->_drivers.driver = (t_drvConfig *) calloc(drvCount, sizeof(t_drvConfig));
    if (!cpu->_drivers.driver)
    {
        return (false);
    }

    // Iterate over Drivers array and extract devices and drivers information.
    int validDrivers = 0;
    for (size_t drvConfig = 0; drvConfig < drvCount; drvConfig++)
    {
        cJSON *driver = cJSON_GetArrayItem(drvMap, drvConfig);
        if (!cJSON_IsObject(driver))
        {
            continue;
        }

        // Skip drivers which arent enabled.
        cJSON *enableDriver = cJSON_GetObjectItem(driver, "enable");
        if (cJSON_IsNumber(enableDriver) && enableDriver->valueint != 1)
        {
            continue;
        }

        // Extract fields.
        // Name of driver, must also have an associated function mapped to it.
        cJSON *driverName = cJSON_GetObjectItem(driver, "name");
        if (!cJSON_IsString(driverName))
        {
            continue;
        }
        if (Z80CPU_getVirtualFunc(driverName->valuestring) == NULL)
        {
            continue;
        }

        // Should this driver be setup as a Physical driver (ie. RAM, ROM, I/O go to underlying host hardware) or
        // should it be set as virtual (ROM, RAM, I/O go to virtual internal resources)?
        cJSON *driverIsPhysical = cJSON_GetObjectItem(driver, "type");
        if (!cJSON_IsString(driverIsPhysical))
        {
            continue;
        }

        /////////////////////////////
        // Driver-level "rom" array
        /////////////////////////////

        // Optional ROM files at the driver level (not interface level).
        // These are system ROMs where the driver knows the load layout (no loadaddr needed).
        cJSON *drvROMArr = cJSON_GetObjectItem(driver, "rom");
        if (cJSON_IsArray(drvROMArr))
        {
            size_t drvROMCnt = cJSON_GetArraySize(drvROMArr);
            if (drvROMCnt > 0)
            {
                if (!cpu->_drivers.driver[validDrivers].romConfig)
                    cpu->_drivers.driver[validDrivers].romConfig = (t_drvROMConfig *) calloc(drvROMCnt, sizeof(t_drvROMConfig));
                if (cpu->_drivers.driver[validDrivers].romConfig)
                {
                    int validDrvROMs = 0;
                    for (size_t ri = 0; ri < drvROMCnt; ri++)
                    {
                        cJSON *romItem = cJSON_GetArrayItem(drvROMArr, ri);
                        if (!cJSON_IsObject(romItem))
                            continue;
                        cJSON *romEnable = cJSON_GetObjectItem(romItem, "enable");
                        if (!cJSON_IsNumber(romEnable) || romEnable->valueint != 1)
                            continue;
                        cJSON *romFile = cJSON_GetObjectItem(romItem, "file");
                        if (!cJSON_IsString(romFile) || strlen(romFile->valuestring) == 0)
                            continue;
                        cpu->_drivers.driver[validDrivers].romConfig[validDrvROMs].romFile = strdup(romFile->valuestring);
                        cpu->_drivers.driver[validDrivers].romConfig[validDrvROMs].romAddrCount = 0;
                        cpu->_drivers.driver[validDrivers].romConfig[validDrvROMs].romAddr = NULL;
                        validDrvROMs++;
                    }
                    cpu->_drivers.driver[validDrivers].romCount = validDrvROMs;
                    debugf("Z80 Drivers ROM: Driver ROM Maps(%d)\r\n", validDrvROMs);
                }
            }
        }

        //////////////
        // "if" array
        //////////////

        // Array of interfaces this driver supports.
        cJSON *drvIF = cJSON_GetObjectItem(driver, "if");
        if (!cJSON_IsArray(drvIF))
        {
            continue;
        }

        // Could be 0 or more defined interfaces, loop if none are defined.
        size_t drvIFCount = cJSON_GetArraySize(drvIF);
        if (drvIFCount == 0)
        {
            continue;
        }

        // Allocate memory for the IF configurations.
        if (!cpu->_drivers.driver[validDrivers].ifConfig)
            cpu->_drivers.driver[validDrivers].ifConfig = (t_drvIFConfig *) calloc(drvIFCount, sizeof(t_drvIFConfig));
        if (!cpu->_drivers.driver[validDrivers].ifConfig)
        {
            continue;
        }

        // Iterate over the list of Interfaces for this driver, gather details and load.
        int validDriverIF = 0;
        for (size_t ifcnt = 0; ifcnt < drvIFCount; ifcnt++)
        {
            // Get interface from array.
            cJSON *drvIFobj = cJSON_GetArrayItem(drvIF, ifcnt);
            if (!cJSON_IsObject(drvIFobj))
            {
                continue;
            }

            // Skip interfaces which arent enabled.
            cJSON *enableDriverIF = cJSON_GetObjectItem(drvIFobj, "enable");
            if (!cJSON_IsNumber(enableDriverIF) || enableDriverIF->valueint != 1)
            {
                continue;
            }

            // Verify the interface has a name, it can be used within the driver for specific logic.
            cJSON *drvIFName = cJSON_GetObjectItem(drvIFobj, "name");
            if (!cJSON_IsString(drvIFName))
            {
                continue;
            }

            // Extract the interface type, PHYSICAL or VIRTUAL.
            cJSON *ifIsPhysical = cJSON_GetObjectItem(drvIFobj, "type");
            if (!cJSON_IsString(ifIsPhysical))
            {
                continue;
            }

            ///////////////
            // "rom" array.
            ///////////////

            // Array of ROM parameters. One Binary ROM File can be split into many locations within the internal RAM.
            cJSON *drvROM = cJSON_GetObjectItem(drvIFobj, "rom");
            if (cJSON_IsArray(drvROM))
            {
                // Can be 0 or more ROM's in the array, interface dependent.
                size_t drvROMCount = cJSON_GetArraySize(drvROM);
                if (drvROMCount == 0)
                {
                    continue;
                }

                // Allocate memory for the rom configurations.
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig)
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig = (t_drvROMConfig *) calloc(drvROMCount, sizeof(t_drvROMConfig));
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig)
                {
                    continue;
                }

                // Iterate over the list of ROMs for this driver, gather details and load.
                int validROMConfigs = 0;
                for (size_t i3 = 0; i3 < drvROMCount; i3++)
                {
                    cJSON *ROMitem = cJSON_GetArrayItem(drvROM, i3);
                    if (!cJSON_IsObject(ROMitem))
                    {
                        continue;
                    }

                    // Skip ROMs which arent enabled.
                    cJSON *enableROM = cJSON_GetObjectItem(ROMitem, "enable");
                    if (!cJSON_IsNumber(enableROM) || enableROM->valueint != 1)
                    {
                        continue;
                    }

                    // Get file name of ROM file.
                    cJSON *drvROMFile = cJSON_GetObjectItem(ROMitem, "file");
                    if (!cJSON_IsString(drvROMFile) || strlen(drvROMFile->valuestring) == 0)
                    {
                        continue;
                    }

                    cJSON *drvROMLoadAddr = cJSON_GetObjectItem(ROMitem, "loadaddr");
                    if (!cJSON_IsArray(drvROMLoadAddr))
                    {
                        continue;
                    }

                    // The ROM can be loaded into a single location or split across addresses/banks.
                    size_t drvROMLoadAddrCount = cJSON_GetArraySize(drvROMLoadAddr);
                    if (drvROMLoadAddrCount == 0)
                    {
                        continue;
                    }

                    // Allocate memory for the set of positions and load address records.
                    if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr)
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr =
                            (t_drvROMLoadAddr *) calloc(drvROMLoadAddrCount, sizeof(t_drvROMLoadAddr));
                    if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr)
                    {
                        continue;
                    }

                    // Go through list of addresses where this ROM file should be loaded. It can be split into chunks, each
                    // chunk at a different BANK:Addr. Build a structure of postion->bank:addr@size and then read the file
                    // from the ESP32 SD Card, procesing in the callback which will correctly allocate data to address.
                    int validLoadAddrConfigs = 0;
                    for (size_t i4 = 0; i4 < drvROMLoadAddrCount; i4++)
                    {
                        cJSON *loadAddrItem = cJSON_GetArrayItem(drvROMLoadAddr, i4);
                        if (!cJSON_IsObject(loadAddrItem))
                        {
                            continue;
                        }

                        // Extract fields
                        cJSON *jenable = cJSON_GetObjectItem(loadAddrItem, "enable");
                        cJSON *jposition = cJSON_GetObjectItem(loadAddrItem, "position");
                        cJSON *jaddr = cJSON_GetObjectItem(loadAddrItem, "addr");
                        cJSON *jbank = cJSON_GetObjectItem(loadAddrItem, "bank");
                        cJSON *jsize = cJSON_GetObjectItem(loadAddrItem, "size");
                        cJSON *jwait = cJSON_GetObjectItem(loadAddrItem, "tcycwait");
                        cJSON *jsync = cJSON_GetObjectItem(loadAddrItem, "tcycsync");

                        // Skip load entries which arent enabled.
                        if (cJSON_IsNumber(jenable) && jenable->valueint != 1)
                        {
                            continue;
                        }

                        if (!cJSON_IsNumber(jposition) || !cJSON_IsNumber(jaddr) || !cJSON_IsNumber(jbank) || !cJSON_IsNumber(jsize) ||
                            !cJSON_IsNumber(jwait) || !cJSON_IsNumber(jsync))
                        {
                            continue;
                        }
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].position =
                            jposition->valueint;
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].addr =
                            jaddr->valueint;
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].bank =
                            jbank->valueint;
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].size =
                            jsize->valueint;
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].wait =
                            jwait->valueint;
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddr[validLoadAddrConfigs].sync =
                            jsync->valueint;
                        validLoadAddrConfigs++;
                    }

                    // Always store the ROM file entry — drivers with port-based ROM access
                    // (e.g. MZ-1E30 SASI) need the filename even with no loadaddr mappings.
                    // romAddrCount=0 tells the standard loader "nothing to map into Z80 space."
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romFile = strdup(drvROMFile->valuestring);
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romConfig[validROMConfigs].romAddrCount = validLoadAddrConfigs;
                    validROMConfigs++;
                }
                cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].romCount = validROMConfigs;
            }

            /////////////////////////////
            // "addrmap" remapping array.
            /////////////////////////////

            // Array of Address Remapping parameters.
            cJSON *addrMap = cJSON_GetObjectItem(drvIFobj, "addrmap");
            if (cJSON_IsArray(addrMap))
            {
                // Can be 0 or more remaps in the array.
                size_t addrMapCount = cJSON_GetArraySize(addrMap);
                if (addrMapCount == 0)
                {
                    continue;
                }

                // Allocate memory for the address remap configurations.
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].addrMap)
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].addrMap = (t_addrReMap *) calloc(addrMapCount, sizeof(t_addrReMap));
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].addrMap)
                {
                    continue;
                }

                // Iterate over the list of address remaps for this interface, gather details and load.
                int validAddrReMaps = 0;
                for (size_t i5 = 0; i5 < addrMapCount; i5++)
                {
                    cJSON *addrMapObj = cJSON_GetArrayItem(addrMap, i5);
                    if (!cJSON_IsObject(addrMapObj))
                    {
                        continue;
                    }

                    // Skip address maps which arent enabled.
                    cJSON *enableAddrMap = cJSON_GetObjectItem(addrMapObj, "enable");
                    if (cJSON_IsNumber(enableAddrMap) && enableAddrMap->valueint != 1)
                    {
                        continue;
                    }

                    // Extract fields
                    cJSON *srcAddr = cJSON_GetObjectItem(addrMapObj, "srcaddr");
                    cJSON *size = cJSON_GetObjectItem(addrMapObj, "size");
                    cJSON *dstAddr = cJSON_GetObjectItem(addrMapObj, "dstaddr");

                    if (!cJSON_IsNumber(srcAddr) || !cJSON_IsNumber(size) || !cJSON_IsNumber(dstAddr))
                    {
                        continue;
                    }
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].addrMap[validAddrReMaps].srcAddr = srcAddr->valueint;
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].addrMap[validAddrReMaps].size = size->valueint;
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].addrMap[validAddrReMaps].dstAddr = dstAddr->valueint;
                    validAddrReMaps++;
                }
                cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].addrMapCount = validAddrReMaps;
            }

            /////////////////////////////
            // End of "addrmap" array.
            /////////////////////////////

            /////////////////////////////
            // "iomap" remapping array.
            /////////////////////////////

            // Array of IO Remapping parameters.
            cJSON *ioMap = cJSON_GetObjectItem(drvIFobj, "iomap");
            if (cJSON_IsArray(ioMap))
            {
                // Can be 0 or more remaps in the array.
                size_t ioMapCount = cJSON_GetArraySize(ioMap);
                if (ioMapCount == 0)
                {
                    continue;
                }

                // Allocate memory for the IO remap configurations.
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMap)
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMap = (t_ioReMap *) calloc(ioMapCount, sizeof(t_ioReMap));
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMap)
                {
                    continue;
                }

                // Iterate over the list of IO remaps for this interface, gather details and load.
                int validIOReMaps = 0;
                for (size_t i6 = 0; i6 < ioMapCount; i6++)
                {
                    cJSON *ioMapObj = cJSON_GetArrayItem(ioMap, i6);
                    if (!cJSON_IsObject(ioMapObj))
                    {
                        continue;
                    }

                    // Skip IO maps which arent enabled.
                    cJSON *enableIOMap = cJSON_GetObjectItem(ioMapObj, "enable");
                    if (cJSON_IsNumber(enableIOMap) && enableIOMap->valueint != 1)
                    {
                        continue;
                    }

                    // Extract fields
                    cJSON *srcAddr = cJSON_GetObjectItem(ioMapObj, "srcaddr");
                    cJSON *size = cJSON_GetObjectItem(ioMapObj, "size");
                    cJSON *width = cJSON_GetObjectItem(ioMapObj, "16bit");
                    cJSON *dstAddr = cJSON_GetObjectItem(ioMapObj, "dstaddr");

                    if (!cJSON_IsNumber(srcAddr) || !cJSON_IsNumber(size) || !cJSON_IsNumber(width) || !cJSON_IsNumber(dstAddr))
                    {
                        continue;
                    }
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMap[validIOReMaps].srcAddr = srcAddr->valueint;
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMap[validIOReMaps].size = size->valueint;
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMap[validIOReMaps].width = (width->valueint == 0 ? false : true);
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMap[validIOReMaps].dstAddr = dstAddr->valueint;
                    validIOReMaps++;
                }
                cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ioMapCount = validIOReMaps;
            }

            /////////////////////////////
            // End of "iomap" array.
            /////////////////////////////

            ///////////////////////////////////////////////////
            // "param" interface configuration parameterarray.
            ///////////////////////////////////////////////////

            // Array of interface parameters.
            cJSON *paramArray = cJSON_GetObjectItem(drvIFobj, "param");
            if (cJSON_IsArray(paramArray))
            {
                // Can be 0 or more parameters in the array.
                size_t paramCount = cJSON_GetArraySize(paramArray);
                if (paramCount == 0)
                {
                    continue;
                }

                // Allocate memory for the parameter configurations.
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ifParam)
                    cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ifParam = (t_ifParam *) calloc(paramCount, sizeof(t_ifParam));
                if (!cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ifParam)
                {
                    continue;
                }

                // Iterate over the list of IO remaps for this interface, gather details and load.
                int validParams = 0;
                for (size_t i7 = 0; i7 < paramCount; i7++)
                {
                    cJSON *paramObj = cJSON_GetArrayItem(paramArray, i7);
                    if (!cJSON_IsObject(paramObj))
                    {
                        continue;
                    }

                    // Skip parameters which arent enabled.
                    cJSON *enableParam = cJSON_GetObjectItem(paramObj, "enable");
                    if (cJSON_IsNumber(enableParam) && enableParam->valueint != 1)
                    {
                        continue;
                    }

                    // Extract known key/value pairs. Each param entry has one key
                    // that identifies the parameter type ("file", "ip", etc.).
                    cJSON *file = cJSON_GetObjectItem(paramObj, "file");
                    cJSON *ip = cJSON_GetObjectItem(paramObj, "ip");
                    cJSON *port = cJSON_GetObjectItem(paramObj, "port");

                    bool hasValue = false;
                    if (cJSON_IsString(file) && strlen(file->valuestring) > 0)
                    {
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ifParam[validParams].file = strdup(file->valuestring);
                        hasValue = true;
                    }
                    if (cJSON_IsString(ip) && strlen(ip->valuestring) > 0)
                    {
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ifParam[validParams].ip = strdup(ip->valuestring);
                        hasValue = true;
                    }
                    if (cJSON_IsNumber(port))
                    {
                        cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ifParam[validParams].port = port->valueint;
                        hasValue = true;
                    }
                    if (!hasValue)
                        continue;
                    validParams++;
                }
                cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].ifParamCount = validParams;
            }

            /////////////////////////////
            // End of "param" array.
            /////////////////////////////

            // Start saving data into our struct.
            cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].name = strdup(drvIFName->valuestring);
            cpu->_drivers.driver[validDrivers].ifConfig[validDriverIF].isPhysical = (strcasecmp(ifIsPhysical->valuestring, "PHYSICAL") == 0) ? true : false;
            validDriverIF++;
        }

        // Save driver configuration. A driver (persona) is always instantiated even if no
        // interfaces are enabled — the driver itself sets up the core memory map and I/O handlers.
        cpu->_drivers.driver[validDrivers].name = strdup(driverName->valuestring);
        cpu->_drivers.driver[validDrivers].isPhysical = (strcasecmp(driverIsPhysical->valuestring, "PHYSICAL") == 0) ? true : false;
        // Optional "vblank":"IGNORE" - lets a driver short-circuit a ROM's video-blanking wait
        // (e.g. the MZ-80K SP-1002 monitor's SYNC loop on 8255 port C). Default off.
        cJSON *driverVBlank = cJSON_GetObjectItem(driver, "vblank");
        cpu->_drivers.driver[validDrivers].vblankIgnore =
            (cJSON_IsString(driverVBlank) && strcasecmp(driverVBlank->valuestring, "IGNORE") == 0) ? true : false;
        cpu->_drivers.driver[validDrivers].ifCount = validDriverIF;
        validDrivers++;
        ////////////////////
        // End of"if" array
        ////////////////////
    }
    cpu->_drivers.drvCount = validDrivers;

    // Verify the drivers have been loaded and execute in the order presented in the config file.
    if (cpu->_drivers.drvCount)
    {
        // If driver configurations were loaded, instantiate them.
        for (int driverNo = 0; driverNo < cpu->_drivers.drvCount; driverNo++)
        {
            // Virtual functions basically run a function which sets up the memory, io and virtual drivers to
            // provide features, virtually, to the host in which the picoZ80 is running.
            t_VirtualFunc thisFunc = Z80CPU_getVirtualFunc(cpu->_drivers.driver[driverNo].name);

            // Run the function to setup and configure memory, IO, virtual devices etc.
            // Pass in the config array which the driver may use at anytime to re-initialise.
            thisFunc(cpu, appConfig, (t_drvConfig *) &cpu->_drivers.driver[driverNo], NULL);
        }
    }

    return (result);
}

// Configure the emulation module from the JSON parameter file stored in FlashRAM if it exists otherwise use defaults.
bool Z80CPU_configFromJSON(t_Z80CPU *cpu, int cfgAppNo)
{
    // Locals.
    bool result = true;
    t_FlashAppConfigHeader *appConfig = (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR + ((cfgAppNo - 1) * FLASH_APP_CONFIG_SIZE));
    cJSON *jsonRoot = NULL;

    // Parse the JSON data
    jsonRoot = cJSON_Parse(appConfig->s.configJSON);
    if (!jsonRoot)
    {
        return (false);
    }

    // Extract the rp2350 object.
    cJSON *rp2350 = cJSON_GetObjectItem(jsonRoot, "rp2350");
    if (!cJSON_IsObject(rp2350))
    {
        cJSON_Delete(jsonRoot);
        return (false);
    }

    // Get the Z80 array.
    cJSON *z80_array = cJSON_GetObjectItem(rp2350, "z80");
    if (!cJSON_IsArray(z80_array))
    {
        return (false);
    }

    // Get the Z80 object for the provided config.
    cJSON *z80_obj = cJSON_GetArrayItem(z80_array, cfgAppNo);
    if (!cJSON_IsObject(z80_obj))
    {
        return (false);
    }

    // Extract core object for runtime parameters.
    cJSON *core = cJSON_GetObjectItem(z80_obj, "core");
    if (cJSON_IsObject(core))
    {
        // "z80refresh": 1 enables Z80 DRAM refresh during virtual memory opcode fetches.
        // When the Z80 runs from virtual ROM/RAM, physical DRAM doesn't get refreshed.
        // Enable this when mixing virtual ROM with physical DRAM (e.g., RFS on MZ-80A).
        // "z80refresh" is an interval: 0 = off, 1 = every virtual opcode fetch (full refresh, legacy),
        // N>1 = one physical refresh/M1 cycle every N fetches ("targeted" - keeps peripherals like the
        // MZ-800 Z80-PIO IM2 interrupt clocked without running every fetch at physical speed).
        cJSON *z80refresh = cJSON_GetObjectItem(core, "z80refresh");
        int refreshVal = cJSON_IsNumber(z80refresh) ? z80refresh->valueint : 0;
        cpu->refreshEnable   = (refreshVal > 0);
        cpu->refreshInterval = (refreshVal > 1) ? (uint16_t) refreshVal : 1;
        cpu->refreshCounter  = 0;
        debugf("Z80 Core: z80refresh(%d) interval(%u)\r\n", cpu->refreshEnable, (unsigned) cpu->refreshInterval);

        // GPIO drive strength per pin group: 0=2mA, 1=4mA, 2=8mA, 3=12mA.
        // Default 0 (2mA) matches real Z80.  Set higher if bus is heavily loaded.
        cJSON *addrDrive = cJSON_GetObjectItem(core, "addrDrive");
        cpu->addrDrive = (cJSON_IsNumber(addrDrive) && addrDrive->valueint >= 0 && addrDrive->valueint <= 3)
                         ? (uint8_t)addrDrive->valueint : 0;
        cJSON *dataDrive = cJSON_GetObjectItem(core, "dataDrive");
        cpu->dataDrive = (cJSON_IsNumber(dataDrive) && dataDrive->valueint >= 0 && dataDrive->valueint <= 3)
                         ? (uint8_t)dataDrive->valueint : 0;
        cJSON *ctrlDrive = cJSON_GetObjectItem(core, "ctrlDrive");
        cpu->ctrlDrive = (cJSON_IsNumber(ctrlDrive) && ctrlDrive->valueint >= 0 && ctrlDrive->valueint <= 3)
                         ? (uint8_t)ctrlDrive->valueint : 0;

        // GPIO slew rate per pin group: 0=slow, 1=fast. Default 0 (slow) reduces EMI.
        cJSON *addrSlew = cJSON_GetObjectItem(core, "addrSlew");
        cpu->addrSlew = (cJSON_IsNumber(addrSlew) && addrSlew->valueint == 1) ? 1 : 0;
        cJSON *dataSlew = cJSON_GetObjectItem(core, "dataSlew");
        cpu->dataSlew = (cJSON_IsNumber(dataSlew) && dataSlew->valueint == 1) ? 1 : 0;
        cJSON *ctrlSlew = cJSON_GetObjectItem(core, "ctrlSlew");
        cpu->ctrlSlew = (cJSON_IsNumber(ctrlSlew) && ctrlSlew->valueint == 1) ? 1 : 0;

        // Schmitt trigger per pin group: 0=off, 1=on. Default 0 (off).
        cJSON *addrSchmitt = cJSON_GetObjectItem(core, "addrSchmitt");
        cpu->addrSchmitt = (cJSON_IsNumber(addrSchmitt) && addrSchmitt->valueint == 1) ? 1 : 0;
        cJSON *dataSchmitt = cJSON_GetObjectItem(core, "dataSchmitt");
        cpu->dataSchmitt = (cJSON_IsNumber(dataSchmitt) && dataSchmitt->valueint == 1) ? 1 : 0;
        cJSON *ctrlSchmitt = cJSON_GetObjectItem(core, "ctrlSchmitt");
        cpu->ctrlSchmitt = (cJSON_IsNumber(ctrlSchmitt) && ctrlSchmitt->valueint == 1) ? 1 : 0;

        // Pull resistor per pin group: 0=float, 1=pull-up, 2=pull-down. Default 0 (float).
        cJSON *addrPull = cJSON_GetObjectItem(core, "addrPull");
        cpu->addrPull = (cJSON_IsNumber(addrPull) && addrPull->valueint >= 0 && addrPull->valueint <= 2)
                        ? (uint8_t)addrPull->valueint : 0;
        cJSON *dataPull = cJSON_GetObjectItem(core, "dataPull");
        cpu->dataPull = (cJSON_IsNumber(dataPull) && dataPull->valueint >= 0 && dataPull->valueint <= 2)
                        ? (uint8_t)dataPull->valueint : 0;
        cJSON *ctrlPull = cJSON_GetObjectItem(core, "ctrlPull");
        cpu->ctrlPull = (cJSON_IsNumber(ctrlPull) && ctrlPull->valueint >= 0 && ctrlPull->valueint <= 2)
                        ? (uint8_t)ctrlPull->valueint : 0;

        debugf("Z80 Core: drive(addr=%d data=%d ctrl=%d) slew(addr=%d data=%d ctrl=%d) schmitt(addr=%d data=%d ctrl=%d) pull(addr=%d data=%d ctrl=%d)\r\n",
               cpu->addrDrive, cpu->dataDrive, cpu->ctrlDrive,
               cpu->addrSlew, cpu->dataSlew, cpu->ctrlSlew,
               cpu->addrSchmitt, cpu->dataSchmitt, cpu->ctrlSchmitt,
               cpu->addrPull, cpu->dataPull, cpu->ctrlPull);

        // Per-pin overrides: JSON array "pinOverrides" with objects {pin, drive, slew, schmitt, pull}.
        // Pin names: A0-A15, D0-D7, outputs (RD..IORQ), inputs (BUSRQ..RESET).
        static const struct { const char *name; uint8_t gpio; } pinNameMap[] = {
            // Address bus (outputs, GPIO 0-15)
            {"A0",Z80_PIN_ADDR_0},{"A1",1},{"A2",2},{"A3",3},{"A4",4},{"A5",5},
            {"A6",6},{"A7",7},{"A8",8},{"A9",9},{"A10",10},{"A11",11},
            {"A12",12},{"A13",13},{"A14",14},{"A15",Z80_PIN_ADDR_15},
            // Data bus (bidirectional, GPIO 16-23)
            {"D0",Z80_PIN_DATA_0},{"D1",17},{"D2",18},{"D3",19},
            {"D4",20},{"D5",21},{"D6",22},{"D7",Z80_PIN_DATA_7},
            // Control outputs (GPIO 24-31)
            {"RD",Z80_PIN_RD},{"WR",Z80_PIN_WR},{"BUSACK",Z80_PIN_BUSACK},
            {"HALT",Z80_PIN_HALT},{"M1",Z80_PIN_M1},{"RFSH",Z80_PIN_RFSH},
            {"MREQ",Z80_PIN_MREQ},{"IORQ",Z80_PIN_IORQ},
            // Input pins (GPIO 32-38) — Schmitt trigger most useful here
            {"BUSRQ",Z80_PIN_BUSRQ},{"INT",Z80_PIN_INT},{"WAIT",Z80_PIN_WAIT},
            {"CLK",Z80_PIN_CLK},{"NMI",Z80_PIN_NMI},{"RESET",Z80_PIN_RESET},
            {NULL,0}
        };

        cpu->pinOverrideCount = 0;
        cJSON *overrides = cJSON_GetObjectItem(core, "pinOverrides");
        if (cJSON_IsArray(overrides))
        {
            cJSON *item = NULL;
            cJSON_ArrayForEach(item, overrides)
            {
                if (cpu->pinOverrideCount >= GPIO_PIN_OVERRIDE_MAX) break;

                cJSON *pinName = cJSON_GetObjectItem(item, "pin");
                if (!cJSON_IsString(pinName)) continue;

                // Look up pin name → GPIO number.
                uint8_t gpio = 0xFF;
                for (int p = 0; pinNameMap[p].name != NULL; p++)
                {
                    if (strcasecmp(pinName->valuestring, pinNameMap[p].name) == 0)
                    {
                        gpio = pinNameMap[p].gpio;
                        break;
                    }
                }
                if (gpio == 0xFF)
                {
                    debugf("Warning: unknown pin override '%s', skipping\r\n", pinName->valuestring);
                    continue;
                }

                cJSON *drv = cJSON_GetObjectItem(item, "drive");
                cJSON *slw = cJSON_GetObjectItem(item, "slew");
                cJSON *sch = cJSON_GetObjectItem(item, "schmitt");
                cJSON *pul = cJSON_GetObjectItem(item, "pull");

                uint8_t idx = cpu->pinOverrideCount++;
                cpu->pinOverride[idx].gpio    = gpio;
                cpu->pinOverride[idx].drive   = (cJSON_IsNumber(drv) && drv->valueint >= 0 && drv->valueint <= 3)
                                                ? (uint8_t)drv->valueint : 0xFF;
                cpu->pinOverride[idx].slew    = (cJSON_IsNumber(slw) && (slw->valueint == 0 || slw->valueint == 1))
                                                ? (uint8_t)slw->valueint : 0xFF;
                cpu->pinOverride[idx].schmitt = (cJSON_IsNumber(sch) && (sch->valueint == 0 || sch->valueint == 1))
                                                ? (uint8_t)sch->valueint : 0xFF;
                cpu->pinOverride[idx].pull    = (cJSON_IsNumber(pul) && pul->valueint >= 0 && pul->valueint <= 2)
                                                ? (uint8_t)pul->valueint : 0xFF;

                debugf("  Pin override: %s (GPIO%d) drive=%d slew=%d schmitt=%d pull=%d\r\n",
                       pinName->valuestring, gpio,
                       cpu->pinOverride[idx].drive, cpu->pinOverride[idx].slew,
                       cpu->pinOverride[idx].schmitt, cpu->pinOverride[idx].pull);
            }
        }
    }

    // Get the memory array
    cJSON *memorymap = cJSON_GetObjectItem(z80_obj, "memory");
    if (!cJSON_IsArray(memorymap))
    {
        return false;
    }

    // Get the io array
    cJSON *iomap = cJSON_GetObjectItem(z80_obj, "io");
    if (!cJSON_IsArray(iomap))
    {
        return false;
    }

    // Get the virtual driver array
    cJSON *drvMap = cJSON_GetObjectItem(z80_obj, "drivers");
    if (!cJSON_IsArray(drvMap))
    {
        return false;
    }

    // Get the number of memory configurations
    size_t memCount = cJSON_GetArraySize(memorymap);

    // Get the number of io configurations
    size_t ioCount = cJSON_GetArraySize(iomap);

    // Get the number of virtual driver configurations
    size_t drvCount = cJSON_GetArraySize(drvMap);

    // Configure Drivers setup first, this allows the Memory and IO blocks to override driver configuration as needed.
    result |= Z80CPU_configDriversFromJSON(cpu, appConfig, drvMap, drvCount);

    // Configure memory setup.
    result |= Z80CPU_configMemoryFromJSON(cpu, appConfig, memorymap, memCount);

    // Configure IO setup.
    result |= Z80CPU_configIOFromJSON(cpu, appConfig, iomap, ioCount);

    // Configure virtual devices and the signal interlink.  Applied last so a device's decode is
    // authoritative over a blanket memory/IO region, and because the interlink references instances
    // by id so they must already exist.
    devicesConfigFromJSON(cpu, z80_obj);

    return (result);
}

// Method to parse the given JSON for specific items such as ROM filenames which it then reads and stores into
// FlashRAM in the current App FlashRAM storage, ready for use at power on.
// Shares a lot of logic with the configFromJSON method adding validation debug messages. The configFromJSON
// method though just assumes the JSON is correct in order to gain speed as it runs at power up.
// Obtain the ROM staging buffer, allocating it the first time a ROM image is actually read.  Returns NULL
// if the heap cannot take it, which the caller must treat as a config error - never as a reason to panic.
static uint8_t *romBufferGet(uint8_t **romBuffer)
{
    extern char  __HeapLimit;
    char        *heapBrk;
    size_t       freeHeap;

    if (*romBuffer != NULL)
        return (*romBuffer);

    heapBrk  = (char *) sbrk(0);
    freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;
    if (freeHeap < FLASH_MAX_ROM_IMAGE_SIZE + (8u * 1024u))
    {
        debugf("Error: %uKB heap free, a ROM image needs %uKB to stage - config NOT stored.\r\n",
               (unsigned) (freeHeap / 1024u), (unsigned) (FLASH_MAX_ROM_IMAGE_SIZE / 1024u));
        return (NULL);
    }

    *romBuffer = (uint8_t *) calloc(1, FLASH_MAX_ROM_IMAGE_SIZE);
    debugf("CFG: ROM staging buffer %uKB allocated\r\n", (unsigned) (FLASH_MAX_ROM_IMAGE_SIZE / 1024u));
    return (*romBuffer);
}

bool Z80CPU_parseJSONStore(t_Z80CPU *cpu, cJSON *configRoot, uint8_t cfgApp, char *json)
{
    // Locals.
    bool result = true;
    t_FlashAppConfigHeader *appConfig = NULL;

    // Step markers.  This function has hung with no output at all on an X1 apply, and the only way to tell
    // an allocation failure from a fault from a blocked log write is to see which marker was the last out.
    debugf("CFG: store entry, app %d, header %u bytes\r\n", cfgApp, (unsigned) sizeof(t_FlashAppConfigHeader));

    // Allocate and clear memory for the appConfig header. Used to control what is stored in the Application Config
    // area.
    //
    // Check the heap FIRST: calloc() panics rather than returning NULL under the SDK default
    // PICO_MALLOC_PANIC=1, so the NULL test below can never fire and an out-of-memory apply presents as a
    // silent hang - no output, watchdog reset 30 seconds later, config never committed, and the machine
    // rebooting happily on the PREVIOUS config.  That is a very expensive symptom to diagnose; say it
    // plainly instead.
    {
        extern char  __HeapLimit;
        char        *heapBrk  = (char *) sbrk(0);
        size_t       freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;

        if (freeHeap < sizeof(t_FlashAppConfigHeader) + (8u * 1024u))
        {
            debugf("Error: %uKB heap free, the config header needs %uKB - config NOT stored. This persona's "
                   "drivers have taken too much heap (see the buffer sizes logged at boot).\r\n",
                   (unsigned) (freeHeap / 1024u),
                   (unsigned) (sizeof(t_FlashAppConfigHeader) / 1024u));
            return (false);
        }
    }
    // Split the allocation from the zeroing.  calloc() of 100KB is the last thing seen before a hang on the
    // X1, and malloc+memset says which half is at fault - the allocator, or writing 100KB of PSRAM while
    // the other core is held.
    debugf("CFG: store malloc %u bytes\r\n", (unsigned) sizeof(t_FlashAppConfigHeader));
    appConfig = (t_FlashAppConfigHeader *) malloc(sizeof(t_FlashAppConfigHeader));
    debugf("CFG: store malloc returned %08lX\r\n", (unsigned long) appConfig);
    if (appConfig != NULL)
    {
        // Clear in chunks, reporting as it goes.  A plain memset of this block hangs on the X1 at an
        // address the allocator says is ours, so the useful question is WHERE it stops - the last address
        // logged is the last one successfully written.  Kicking the watchdog per chunk also separates a
        // genuine fault from a write that is merely slow.
        const size_t chunk = 16u * 1024u;
        uint8_t     *p     = (uint8_t *) appConfig;

        for (size_t done = 0; done < sizeof(t_FlashAppConfigHeader); done += chunk)
        {
            size_t n = sizeof(t_FlashAppConfigHeader) - done;
            if (n > chunk)
                n = chunk;
            debugf("CFG: clearing %08lX +%u\r\n", (unsigned long) (p + done), (unsigned) n);
            memset(p + done, 0, n);
            watchdog_update();
        }
        debugf("CFG: store header cleared\r\n");
    }
    if (appConfig == NULL)
    {
        debugf("Failed to allocate %d bytes for the appConfig struct.\r\n", sizeof(t_FlashAppConfigHeader));
        return (false);
    }

    // Check JSON size, if within size, save in Configuration header.
    if (strlen(json) >= FLASH_APP_MAX_JSON_SIZE)
    {
        debugf("Error: JSON is > %d bytes, reduce size.\r\n", FLASH_APP_MAX_JSON_SIZE);
        if (appConfig)
            free(appConfig);
        return (false);
    }
    strcpy(appConfig->s.configJSON, json);
    debugf("CFG: app %d JSON accepted, %u bytes minified\r\n", cfgApp, (unsigned) strlen(json));

    // Get the Z80 array.
    cJSON *z80_array = cJSON_GetObjectItem(configRoot, "z80");
    if (!cJSON_IsArray(z80_array))
    {
        debugf("Error: 'Z80' is not an array, should be 1 array item per app.\n");
        if (appConfig)
            free(appConfig);
        return (false);
    }

    // Get the Z80 object for the provided config.
    cJSON *z80_obj = cJSON_GetArrayItem(z80_array, cfgApp);
    if (!cJSON_IsObject(z80_obj))
    {
        debugf("Error: 'Z80' array, index %zu is not a valid object\n", cfgApp);
        if (appConfig)
            free(appConfig);
        return (false);
    }

    //////////////////////
    // Core object "core"
    //////////////////////

    // Get the core object.
    cJSON *core = cJSON_GetObjectItem(z80_obj, "core");
    if (!cJSON_IsObject(core))
    {
        debugf("Error: 'core' is not an object\n");
        if (appConfig)
            free(appConfig);
        return (false);
    }

    // Ensure the core parameters are initialised.
    appConfig->s.configured = FLASH_APP_CONFIGURED_FLAG;
    appConfig->s.cpufreq = 0;
    appConfig->s.psramfreq = 0;
    appConfig->s.voltage = 0;
    appConfig->s.romCount = 0;

    // Extract fields
    cJSON *voltage = cJSON_GetObjectItem(core, "voltage");
    cJSON *cpufreq = cJSON_GetObjectItem(core, "cpufreq");
    cJSON *psramfreq = cJSON_GetObjectItem(core, "psramfreq");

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
                    appConfig->s.voltage = voltageMap[i].value;
                    break;
                }
            }
            if (i == voltageMapSize)
            {
                debugf("'voltage' (%f) outside of allowed values (0.85 -> 1.30 in 0.05 increments), skipping\r\n", voltage->valuedouble);
            }
            else
            {
                debugf("Z80 Core: voltage(%f)\r\n", voltage->valuedouble);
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
                appConfig->s.psramfreq = psramfreq->valueint;
                debugf("Z80 Core: psramfreq(%d)\r\n", psramfreq->valueint);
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
                appConfig->s.cpufreq = cpufreq->valueint;
                debugf("Z80 Core: cpufreq(%d)\r\n", cpufreq->valueint);
            }
            else
            {
                debugf("'cpufreq' outside of allowed range, 50MHz - 600MHz (100000 - 600000), skipping\r\n");
            }
        }
    }
    /////////////////////////////
    // End of Core object "core"
    /////////////////////////////

    // Setup control for Flashing ROMs to FlashRAM. Location is governed by the app number.
    //
    // Allocated ON DEMAND - see romBufferGet() - rather than up front.  This is a 512KB buffer, and taking
    // it unconditionally means a config with no ROM images at all (every X1 persona: the machine's own ROMs
    // are physical, only disk and tape files are named) still has to find half a megabyte on top of the
    // 100KB config header.  On a persona whose drivers hold most of the heap it cannot, and because calloc()
    // PANICS instead of returning NULL under PICO_MALLOC_PANIC=1 the apply just stops dead, taking the whole
    // config with it.
    uint8_t *romBuffer = NULL;
    //                    Position in FlashRAM         Shift to the correct App Config Pos  + Shift past the header.
    uint32_t romNextPos = FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_HEADER_SIZE;

    ///////////////////////////////////////
    // Memory configuration array "memory"
    ///////////////////////////////////////

    // Get the memory array
    cJSON *memorymap = cJSON_GetObjectItem(z80_obj, "memory");
    if (!cJSON_IsArray(memorymap))
    {
        debugf("Error: 'memory' is not an array\n");
        if (appConfig)
            free(appConfig);
        if (romBuffer)
            free(romBuffer);
        return (false);
    }

    // Get the number of memory configurations
    size_t memCount = cJSON_GetArraySize(memorymap);
    if (memCount == 0)
    {
        debugf("Warning: 'memory' array is empty\r\n");
    }
    debugf("Z80 Memory: Memory Maps(%d)\r\n", memCount);

    // Iterate over memory array and validate.
    for (size_t i = 0; i < memCount; i++)
    {
        cJSON *memoryItem = cJSON_GetArrayItem(memorymap, i);
        if (!cJSON_IsObject(memoryItem))
        {
            debugf("Warning: Memory item %zu is not an object, skipping\r\n", i);
            continue;
        }

        // Extract fields as we need to validate them, pointless storing the config if it isnt correct.
        cJSON *enable = cJSON_GetObjectItem(memoryItem, "enable");
        cJSON *load = cJSON_GetObjectItem(memoryItem, "load");
        cJSON *addr = cJSON_GetObjectItem(memoryItem, "addr");
        cJSON *size = cJSON_GetObjectItem(memoryItem, "size");
        cJSON *type = cJSON_GetObjectItem(memoryItem, "type");
        cJSON *func = cJSON_GetObjectItem(memoryItem, "func");
        cJSON *tcycwait = cJSON_GetObjectItem(memoryItem, "tcycwait");
        cJSON *bank = cJSON_GetObjectItem(memoryItem, "bank");
        cJSON *task = cJSON_GetObjectItem(memoryItem, "task");
        cJSON *file = cJSON_GetObjectItem(memoryItem, "file");
        cJSON *fileofs = cJSON_GetObjectItem(memoryItem, "fileofs");

        // Skip entries which are neither enabled nor load-only.
        bool itemEnabled = !(cJSON_IsNumber(enable) && enable->valueint != 1);
        bool itemLoad = itemEnabled ? true : (cJSON_IsNumber(load) && load->valueint == 1);
        if (!itemEnabled && !itemLoad)
        {
            debugf("Warning: Memory item %zu is not enabled, skipping\r\n", i);
            continue;
        }

        // Validate fields
        if (!cJSON_IsNumber(addr) || !cJSON_IsNumber(size) || !cJSON_IsString(type) || !cJSON_IsString(func) || !cJSON_IsNumber(tcycwait) ||
            !cJSON_IsNumber(bank) || !cJSON_IsString(task) || !cJSON_IsString(file) || !cJSON_IsNumber(fileofs) || (int32_t) addr->valuedouble < 0 ||
            (uint32_t) addr->valuedouble >= 0x10000 || (int32_t) size->valuedouble < MEMORY_BLOCK_SIZE || (uint32_t) size->valuedouble >= 0x10000 ||
            (int16_t) bank->valueint < 0 || (uint16_t) bank->valueint >= MEMORY_PAGE_BANKS)
        {
            debugf("Warning: Invalid or missing fields in memory item %zu, skipping\r\n", i);
            debugf("enable=%d,addr=%x,size=%x,type=%s,func=%s,tcycwait=%d,bank=%d,task=%s,file=%s,fileofs=%d\r\n",
                   (uint32_t) enable->valueint,
                   (uint32_t) addr->valuedouble,
                   (uint32_t) size->valuedouble,
                   type->valuestring,
                   func->valuestring,
                   (uint32_t) tcycwait->valueint,
                   (uint32_t) bank->valuedouble,
                   task->valuestring,
                   file->valuestring,
                   (uint32_t) fileofs->valueint);
            continue;
        }
        debugf("Z80 Memory: enable(%d) addr(%x) size(%x) type(%s) func(%s) tcycwait(%d) bank(%d) task(%s) file(%s) fileofs(%d)\r\n",
               enable == NULL ? 0 : (uint32_t) enable->valueint,
               addr == NULL ? 0 : (uint32_t) addr->valuedouble,
               size == NULL ? 0 : (uint32_t) size->valuedouble,
               type == NULL ? 0 : type->valuestring,
               func == NULL ? "" : func->valuestring,
               tcycwait == NULL ? 0 : (uint32_t) tcycwait->valueint,
               bank == NULL ? 0 : (uint32_t) bank->valuedouble,
               task == NULL ? "" : task->valuestring,
               file == NULL ? "" : file->valuestring,
               fileofs == NULL ? 0 : (uint32_t) fileofs->valueint);

        // Setup the primary memory pointer according to the parameters provided. JSON currently only configures
        // per memory block, any finer granularity is done via a virtual driver function setup in the 'virtual' array.
        uint16_t block = (uint32_t) addr->valuedouble / MEMORY_BLOCK_SIZE;
        uint16_t blockAddr = (block * MEMORY_BLOCK_SIZE);
        uint16_t blockBankAddr = blockAddr + ((uint16_t) bank->valuedouble * MEMORY_PAGE_SIZE);
        uint16_t blockSize =
            (uint16_t) size->valuedouble < MEMORY_BLOCK_SIZE ? MEMORY_BLOCK_SIZE : ((uint16_t) size->valuedouble / MEMORY_BLOCK_SIZE) * MEMORY_BLOCK_SIZE;
        uint8_t memType = Z80CPU_getMemoryType(type->valuestring);
        t_MemoryFunc thisFunc = Z80CPU_getMemoryFunc(func->valuestring);
        debugf("Z80 Memory: block(%0x) blockAddr(%0x) blockBankAddr(%0x) blockSize(%0x) memType(%0x)\r\n", block, blockAddr, blockBankAddr, blockSize, memType);

        if (thisFunc == NULL && strlen(func->valuestring) > 0)
        {
            debugf("Warning: Unknown function '%s' in config file item %zu, memory range %04x->%04x will not be serviced.\r\n",
                   func->valuestring,
                   i,
                   addr->valuedouble,
                   (uint16_t) (addr->valuedouble + size->valuedouble));
        }

        // Skip inactive file fields.
        if (strlen(file->valuestring) == 0)
        {
            debugf("Warning: No file specified, skipping ROM load.\r\n");
            continue;
        }

        // Verify there is a free slot in the header for this file.
        if (appConfig->s.romCount >= (FLASH_MAX_ROM_IMAGES - 1))
        {
            debugf("Error: No free slots in ROM Header for file:%s, cannot store in FlashRAM\r\n", file->valuestring);
            result = false;
            continue;
        }

        // Dont store duplicates.
        int found = -1;
        for (int idx = 0; idx < appConfig->s.romCount; idx++)
        {
            if (strcmp(appConfig->s.ROMS[idx].filename, file->valuestring) == 0)
                found = idx;
        }
        if (found >= 0)
        {
            debugf("Warning: ROM (file=%s) already stored in slot %d, skipping.\r\n", file->valuestring, found);
            continue;
        }

        // Read the file from ESP32, zero out the buffer first so that FlashRAM writes end in zero's to sector boundary.
        // If the ROM file is larger than FLASH_MAX_ROM_IMAGE_SIZE bytes, it will be truncated and fileSize will be reported as FLASH_MAX_ROM_IMAGE_SIZE.
        // Fileoffset isnt used as we need to store the whole ROM as multiple instances may reference chunks of this ROM. Fileoffset is used at startup
        // when copying the ROM to RAM.
        if (romBufferGet(&romBuffer) == NULL)
        {
            // Same exit the other allocation failures take: nothing is committed, so the previous config
            // stays in flash and the reason has just been logged.
            if (appConfig)
                free(appConfig);
            if (romBuffer)
                free(romBuffer);
            return (false);
        }
        memset((uint8_t *) romBuffer, 0, FLASH_MAX_ROM_IMAGE_SIZE);
        watchdog_update();
        debugf("Reading file:%s\r\n", file->valuestring);
        int fileSize = ESP_readFile(file->valuestring, NULL, NULL, NULL, &romBuffer, FLASH_MAX_ROM_IMAGE_SIZE, false, 0);
        watchdog_update();
        if (fileSize == 0)
        {
            debugf("Error: Failed to read file %s\r\n", file->valuestring);
            result = false;
        }
        else
        {
            if ((romNextPos + fileSize) > (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE))
            {
                debugf("Error: ROM Image (%s, %dbytes) exceeds available FlashRAM storage by %d bytes\r\n",
                       file->valuestring,
                       fileSize,
                       (romNextPos + fileSize) - (FLASH_APP_START_CONFIG_ADDR + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE));
                result = false;
            }
            else
            {
                // Write the ROM image into FlashRAM, ensure write chunk is padded to sector size.
                uint32_t flashSize = ((fileSize % FLASH_SECTOR_SIZE) == 0) ? fileSize : ((fileSize / FLASH_SECTOR_SIZE) + 1) * FLASH_SECTOR_SIZE;
                if ((romNextPos + flashSize) > (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE))
                {
                    debugf("Error: ROM Image (%s, %dbytes) rounded up to next sector size exceeds available FlashRAM storage by %d bytes\r\n",
                           file->valuestring,
                           flashSize,
                           (romNextPos + flashSize) - (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE));
                    result = false;
                }
                else
                {
                    // Validated location and size, now write to FlashRAM.
                    updateFlashBytes(romNextPos, (uint8_t *) romBuffer, flashSize);

                    // Insert the details of this ROM into the header record.
                    appConfig->s.ROMS[appConfig->s.romCount].size = fileSize;
                    appConfig->s.ROMS[appConfig->s.romCount].addr = romNextPos;
                    strcpy(appConfig->s.ROMS[appConfig->s.romCount].filename, file->valuestring);

                    romNextPos += flashSize;
                    appConfig->s.romCount++;
                }
            }
        }
    }

    ////////////////////////////////
    // End of memory array "memory"
    ////////////////////////////////

    //////////////////
    // I/O Array "io"
    //////////////////

    // Get the io array
    cJSON *iomap = cJSON_GetObjectItem(z80_obj, "io");
    if (!cJSON_IsArray(iomap))
    {
        debugf("Error: 'io' is not an array\n");
        if (appConfig)
            free(appConfig);
        if (romBuffer)
            free(romBuffer);
        return (false);
    }

    // Get the number of io configurations
    size_t ioCount = cJSON_GetArraySize(iomap);
    if (ioCount == 0)
    {
        debugf("Warning: 'io' array is empty\r\n");
    }
    debugf("Z80 IO: IO Maps(%d)\r\n", ioCount);

    // Iterate over IO array and validate.
    for (size_t i = 0; i < ioCount; i++)
    {
        cJSON *ioItem = cJSON_GetArrayItem(iomap, i);
        if (!cJSON_IsObject(ioItem))
        {
            debugf("Warning:IO item %zu is not an object, skipping\r\n", i);
            continue;
        }

        // Extract fields
        cJSON *enable = cJSON_GetObjectItem(ioItem, "enable");
        cJSON *addr = cJSON_GetObjectItem(ioItem, "addr");
        cJSON *size = cJSON_GetObjectItem(ioItem, "size");
        cJSON *type = cJSON_GetObjectItem(ioItem, "type");
        cJSON *func = cJSON_GetObjectItem(ioItem, "func");

        // Skip entries which arent enabled.
        if (cJSON_IsNumber(enable) && enable->valueint != 1)
        {
            debugf("Warning: IO item %zu is not enabled, skipping\r\n", i);
            continue;
        }

        // Validate fields
        if (!cJSON_IsNumber(addr) || !cJSON_IsNumber(size) || !cJSON_IsString(type) || !cJSON_IsString(func) || (int32_t) addr->valuedouble < 0 ||
            (uint32_t) addr->valuedouble >= 0x10000 || (int32_t) size->valuedouble < 0 || (uint32_t) size->valuedouble > 0x10000 ||
            ((uint32_t) addr->valuedouble + (uint32_t) size->valuedouble) > 0x10000)
        {
            debugf("Warning: Invalid or missing fields in IO item %zu, skipping\r\n", i);
            debugf("addr=%d,size=%d,type=%d,func=%d\r\n", addr == NULL ? 0 : 1, size == NULL ? 0 : 1, type == NULL ? 0 : 1, func == NULL ? 0 : 1);
            if (addr != NULL && size != NULL && type != NULL && func != NULL)
            {
                debugf("addr=%x,size=%x,type=%s,func=%s\r\n", (uint32_t) addr->valuedouble, (uint32_t) size->valuedouble, type->valuestring, func->valuestring);
            }
            continue;
        }
        debugf("Z80 IO: addr(%x) size(%x) type(%x) func(%s)\r\n",
               addr == NULL ? 0 : (uint32_t) addr->valuedouble,
               size == NULL ? 0 : (uint32_t) size->valuedouble,
               type == NULL ? 0 : type->valuestring,
               func == NULL ? "" : func->valuestring);

        // IO can either be a physical location or a function to return a value, ie. virtual device. Pointers are
        // allocated 1 per IO location. The Z80 can address 64K IO locations with the BC register, so
        // we ensure all can be configured even though most implementations only use the lower 256 locations.
        if (strcasecmp(type->valuestring, "PHYSICAL") != 0 && strcasecmp(type->valuestring, "FUNC") != 0)
        {
            debugf("Warning: Invalid type '%s' for IO item %zu, skipping\r\n", type->valuestring, i);
        }
    }

    /////////////////////
    // End of "io" array
    /////////////////////

    ///////////////////////////
    // Driver array "drivers"
    ///////////////////////////

    // Get the virtual driver array
    cJSON *drvMap = cJSON_GetObjectItem(z80_obj, "drivers");
    if (!cJSON_IsArray(drvMap))
    {
        debugf("Error: 'drivers' is not an array\n");
        if (appConfig)
            free(appConfig);
        if (romBuffer)
            free(romBuffer);
        return (false);
    }

    // Get the number of virtual driver configurations
    size_t drvCount = cJSON_GetArraySize(drvMap);
    if (drvCount == 0)
    {
        debugf("Warning: 'drivers' array is empty\r\n");
    }
    debugf("Z80 Drivers: Driver Maps(%d)\r\n", drvCount);

    // Iterate over Drivers array and validate devices and drivers.
    for (size_t drvConfig = 0; drvConfig < drvCount; drvConfig++)
    {
        cJSON *driver = cJSON_GetArrayItem(drvMap, drvConfig);
        if (!cJSON_IsObject(driver))
        {
            debugf("Warning: Virtual driver %zu is not an object, skipping\r\n", drvConfig);
            continue;
        }

        // Skip drivers which arent enabled.
        cJSON *enableDriver = cJSON_GetObjectItem(driver, "enable");
        if (cJSON_IsNumber(enableDriver) && enableDriver->valueint != 1)
        {
            debugf("Warning: Virtual driver %zu is not enabled, skipping\r\n", drvConfig);
            continue;
        }

        // Extract fields. "name" is name of driver.
        // "if" is a list of possible interfaces the driver can use.
        // Name of driver, must also have an associated function mapped to it.
        cJSON *driverName = cJSON_GetObjectItem(driver, "name");
        if (!cJSON_IsString(driverName))
        {
            debugf("Error: 'driver' %zu is missing name\r\n", drvConfig);
            result = false;
            continue;
        }
        // Lookup and verify this is a known and supported driver.
        t_VirtualFunc driverInitFunc = Z80CPU_getVirtualFunc(driverName->valuestring);
        if (driverInitFunc == NULL)
        {
            debugf("Error: 'driver' name:%s, id %zu is not recognised.\r\n", driverName->valuestring, drvConfig);
            result = false;
            continue;
        }

        // Should this driver be setup as a Physical driver (ie. RAM, ROM, I/O go to underlying host hardware) or
        // should it be set as virtual (ROM, RAM, I/O go to virtual internal resources)?
        cJSON *driverIsPhysical = cJSON_GetObjectItem(driver, "type");
        if (!cJSON_IsString(driverIsPhysical))
        {
            debugf("Error: 'driver' %zu is missing type\r\n", drvConfig);
            result = false;
            continue;
        }
        debugf("Z80 Drivers: enable(%d) name(%s) physical(%s)\r\n", enableDriver->valueint, driverName->valuestring, driverIsPhysical->valuestring);

        /////////////////////////////
        // Driver-level "rom" array
        /////////////////////////////

        // Driver-level ROM files (no loadaddr — the driver knows the layout).
        // Parse and store to flash so Z80CPU_ReadROM can find them at startup.
        cJSON *drvROMDrv = cJSON_GetObjectItem(driver, "rom");
        if (cJSON_IsArray(drvROMDrv))
        {
            size_t drvROMDrvCount = cJSON_GetArraySize(drvROMDrv);
            for (size_t ri = 0; ri < drvROMDrvCount; ri++)
            {
                cJSON *romItem = cJSON_GetArrayItem(drvROMDrv, ri);
                if (!cJSON_IsObject(romItem))
                    continue;
                cJSON *romEnable = cJSON_GetObjectItem(romItem, "enable");
                if (cJSON_IsNumber(romEnable) && romEnable->valueint != 1)
                    continue;
                cJSON *romFile = cJSON_GetObjectItem(romItem, "file");
                if (!cJSON_IsString(romFile) || strlen(romFile->valuestring) == 0)
                    continue;

                debugf("Z80 Drivers ROM: file(%s)\r\n", romFile->valuestring);

                // Store to flash (same pattern as interface ROMs).
                if (appConfig->s.romCount >= (FLASH_MAX_ROM_IMAGES - 1))
                {
                    debugf("Error: No free slots in ROM Header for file:%s\r\n", romFile->valuestring);
                    continue;
                }
                int found = -1;
                for (int idx = 0; idx < appConfig->s.romCount; idx++)
                {
                    if (strcmp(appConfig->s.ROMS[idx].filename, romFile->valuestring) == 0)
                        found = idx;
                }
                if (found >= 0)
                {
                    debugf("Warning: ROM (file=%s) already stored in slot %d, skipping.\r\n", romFile->valuestring, found);
                    continue;
                }

                if (romBufferGet(&romBuffer) == NULL)
        {
            // Same exit the other allocation failures take: nothing is committed, so the previous config
            // stays in flash and the reason has just been logged.
            if (appConfig)
                free(appConfig);
            if (romBuffer)
                free(romBuffer);
            return (false);
        }
        memset((uint8_t *) romBuffer, 0, FLASH_MAX_ROM_IMAGE_SIZE);
                watchdog_update();
                debugf("Reading driver ROM file:%s\r\n", romFile->valuestring);
                int fileSize = ESP_readFile(romFile->valuestring, NULL, NULL, NULL, &romBuffer, FLASH_MAX_ROM_IMAGE_SIZE, false, 0);
                watchdog_update();
                if (fileSize <= 0)
                {
                    debugf("Error: ROM file '%s' not found or empty\r\n", romFile->valuestring);
                    continue;
                }
                if ((romNextPos + fileSize) > (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE))
                {
                    debugf("Error: ROM Image (%s, %dbytes) exceeds available FlashRAM storage\r\n", romFile->valuestring, fileSize);
                    continue;
                }
                uint32_t flashSize = ((fileSize % FLASH_SECTOR_SIZE) == 0) ? fileSize : ((fileSize / FLASH_SECTOR_SIZE) + 1) * FLASH_SECTOR_SIZE;
                if ((romNextPos + flashSize) > (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE))
                {
                    debugf("Error: ROM Image (%s) rounded up to sector exceeds FlashRAM\r\n", romFile->valuestring);
                    continue;
                }
                updateFlashBytes(romNextPos, (uint8_t *) romBuffer, flashSize);
                appConfig->s.ROMS[appConfig->s.romCount].size = fileSize;
                appConfig->s.ROMS[appConfig->s.romCount].addr = romNextPos;
                strcpy(appConfig->s.ROMS[appConfig->s.romCount].filename, romFile->valuestring);
                romNextPos += flashSize;
                appConfig->s.romCount++;
                debugf("Z80 Drivers ROM: stored %d bytes to flash slot %d\r\n", fileSize, appConfig->s.romCount - 1);
            }
        }

        ////////////////
        // "if" array
        ////////////////

        // Array of interfaces this driver supports.
        cJSON *drvIF = cJSON_GetObjectItem(driver, "if");
        if (!cJSON_IsArray(drvIF))
        {
            debugf("Error: 'driver IF' %zu is not an array, skipping\r\n", drvConfig);
            result = false;
            continue;
        }

        // Could be 0 or more defined interfaces, loop if none are defined.
        size_t drvIFCount = cJSON_GetArraySize(drvIF);
        if (drvIFCount == 0)
        {
            debugf("Warning: 'if' array is empty\n");
            continue;
        }
        debugf("Z80 Drivers IF: IF Maps(%d)\r\n", drvIFCount);

        // Iterate over the list of Interfaces for this driver, gather details and load.
        for (size_t ifcnt = 0; ifcnt < drvIFCount; ifcnt++)
        {
            // Get interface from array.
            cJSON *drvIFobj = cJSON_GetArrayItem(drvIF, ifcnt);
            if (!cJSON_IsObject(drvIFobj))
            {
                debugf("Warning: Virtual driver \"if\" array entry %zu is not an object, skipping\r\n", ifcnt);
                continue;
            }

            // Skip interfaces which arent enabled.
            cJSON *enableDriverIF = cJSON_GetObjectItem(drvIFobj, "enable");
            if (cJSON_IsNumber(enableDriverIF) && enableDriverIF->valueint != 1)
            {
                debugf("Warning: Virtual driver \"if\" array entry %zu is not enabled, skipping\r\n", ifcnt);
                continue;
            }

            // Verify the interface has a name, it can be used within the driver for specific logic.
            cJSON *drvIFName = cJSON_GetObjectItem(drvIFobj, "name");
            if (!cJSON_IsString(drvIFName))
            {
                debugf("Error: Virtual driver \"if\" array entry %zu is missing name\r\n", ifcnt);
                result = false;
                continue;
            }

            // Call the driver function to verify if this is a recognised interface.
            if (!driverInitFunc(cpu, appConfig, NULL, drvIFName->valuestring))
            {
                debugf("Error: Virtual driver \"if\" array entry %zu has unsupported interface name\r\n", ifcnt);
                result = false;
                continue;
            }

            // Extract the interface type, PHYSICAL or VIRTUAL.
            cJSON *ifIsPhysical = cJSON_GetObjectItem(drvIFobj, "type");
            if (!cJSON_IsString(ifIsPhysical) ||
                (strcasecmp(ifIsPhysical->valuestring, "PHYSICAL") != 0 && strcasecmp(ifIsPhysical->valuestring, "VIRTUAL") != 0))
            {
                debugf("Error: Virtual driver \"if\" array entry %zu has unsupported interface type\r\n", ifcnt);
                result = false;
                continue;
            }
            debugf("Z80 Drivers IF: name(%s) physical(%s)\r\n", drvIFName->valuestring, ifIsPhysical->valuestring);

            ///////////////
            // "rom" array.
            ///////////////

            // Array of ROM parameters. One Binary ROM File can be split into many locations within the internal RAM.
            cJSON *drvROM = cJSON_GetObjectItem(drvIFobj, "rom");
            size_t drvROMCount = cJSON_GetArraySize(drvROM);
            debugf("Z80 Drivers IF ROM: ROM Maps(%d)\r\n", drvROMCount);
            if (cJSON_IsArray(drvROM) && drvROMCount > 0)
            {
                // Iterate over the list of ROMs for this driver interface, gather details and load.
                for (size_t i3 = 0; i3 < drvROMCount; i3++)
                {
                    cJSON *ROMitem = cJSON_GetArrayItem(drvROM, i3);
                    if (!cJSON_IsObject(ROMitem))
                    {
                        debugf("Error: Virtual driver \"rom\" item %zu, driver %zu is not valid, skipping\r\n", i3, drvConfig);
                        result = false;
                        continue;
                    }

                    // Skip ROMs which arent enabled.
                    cJSON *enableROM = cJSON_GetObjectItem(ROMitem, "enable");
                    if (cJSON_IsNumber(enableROM) && enableROM->valueint != 1)
                    {
                        debugf("Warning: Virtual driver \"rom\" item %zu is not enabled, skipping\r\n", i3);
                        continue;
                    }

                    // Get file name of ROM file.
                    cJSON *drvROMFile = cJSON_GetObjectItem(ROMitem, "file");
                    if (!cJSON_IsString(drvROMFile) || strlen(drvROMFile->valuestring) == 0)
                    {
                        debugf("Error: Virtual driver \"rom\" item %zu, driver %zu, \"file\" (%s) is not valid, skipping\r\n",
                               i3,
                               drvConfig,
                               drvROMFile == NULL ? "" : drvROMFile->valuestring);
                        result = false;
                        continue;
                    }

                    cJSON *drvROMLoadAddr = cJSON_GetObjectItem(ROMitem, "loadaddr");
                    if (!cJSON_IsArray(drvROMLoadAddr))
                    {
                        debugf("Error: Virtual driver \"rom\", item %zu, driver %zu, \"loadaddr\" is not an array, skipping\r\n", i3, drvConfig);
                        result = false;
                        continue;
                    }

                    // The ROM can be loaded into a single location or split across addresses/banks.
                    size_t drvROMLoadAddrCount = cJSON_GetArraySize(drvROMLoadAddr);
                    if (drvROMLoadAddrCount == 0)
                    {
                        debugf("Warning: Virtual driver \"rom\", item %zu, driver %zu, \"loadaddr\" array is empty, skipping\r\n", i3, drvConfig);
                        continue;
                    }
                    debugf("Z80 Drivers IF ROM: file(%s) loadaddrmaps(%d)\r\n", drvROMFile->valuestring, drvROMLoadAddrCount);

                    // Go through list of addresses where this ROM file should be loaded. It can be split into chunks, each
                    // chunk at a different BANK:Addr. Build a structure of postion->bank:addr@size and then read the file
                    // from the ESP32 SD Card, procesing in the callback which will correctly allocate data to address.
                    for (size_t i4 = 0; i4 < drvROMLoadAddrCount; i4++)
                    {
                        cJSON *loadAddrItem = cJSON_GetArrayItem(drvROMLoadAddr, i4);
                        if (!cJSON_IsObject(loadAddrItem))
                        {
                            debugf("Error: Virtual driver \"rom\" item %zu, driver %zu, \"loadaddr\" is not valid, skipping\r\n", i4, drvConfig);
                            result = false;
                            continue;
                        }

                        // Extract fields
                        cJSON *jenable = cJSON_GetObjectItem(loadAddrItem, "enable");
                        cJSON *jposition = cJSON_GetObjectItem(loadAddrItem, "position");
                        cJSON *jaddr = cJSON_GetObjectItem(loadAddrItem, "addr");
                        cJSON *jbank = cJSON_GetObjectItem(loadAddrItem, "bank");
                        cJSON *jsize = cJSON_GetObjectItem(loadAddrItem, "size");
                        cJSON *jwait = cJSON_GetObjectItem(loadAddrItem, "tcycwait");
                        cJSON *jsync = cJSON_GetObjectItem(loadAddrItem, "tcycsync");

                        // Skip load entries which arent enabled.
                        if (cJSON_IsNumber(jenable) && jenable->valueint != 1)
                        {
                            debugf("Warning: Virtual driver \"rom\" item %zu of rom array %zu, driver %zu is not enabled, skipping\r\n", i4, i3, drvConfig);
                            continue;
                        }

                        if (!cJSON_IsNumber(jposition) || !cJSON_IsNumber(jaddr) || !cJSON_IsNumber(jbank) || !cJSON_IsNumber(jsize) ||
                            !cJSON_IsNumber(jwait) || !cJSON_IsNumber(jsync))
                        {
                            debugf("Error: Virtual driver \"rom\" item %zu of rom array %zu, driver %zu invalid, skipping\r\n", i4, i3, drvConfig);
                            result = false;
                            continue;
                        }
                        debugf("Z80 Drivers IF ROM Loadaddr: enable(%d) position(%x) addr(%x) bank(%x) size(%x) tcycwait(%d) tcycsync(%d)\r\n",
                               jenable->valueint,
                               jposition->valueint,
                               jaddr->valueint,
                               jbank->valueint,
                               jsize->valueint,
                               jwait->valueint,
                               jsync->valueint);
                    }

                    // Skip inactive file fields.
                    if (strlen(drvROMFile->valuestring) == 0)
                    {
                        debugf("Warning: No ROM file given, skipping\r\n");
                        continue;
                    }

                    // Verify there is a free slot in the header for this file.
                    if (appConfig->s.romCount >= (FLASH_MAX_ROM_IMAGES - 1))
                    {
                        debugf("Error: No free slots in ROM Header for file:%s, cannot store in FlashRAM\r\n", drvROMFile->valuestring);
                        result = false;
                        continue;
                    }

                    // Dont store duplicates.
                    int found = -1;
                    for (int idx = 0; idx < appConfig->s.romCount; idx++)
                    {
                        if (strcmp(appConfig->s.ROMS[idx].filename, drvROMFile->valuestring) == 0)
                            found = idx;
                    }
                    if (found >= 0)
                    {
                        debugf("Warning: ROM (file=%s) already stored in slot %d, skipping.\r\n", drvROMFile->valuestring, found);
                        continue;
                    }

                    // Read the file from ESP32, zero out the buffer first so that FlashRAM writes end in zero's to sector boundary.
                    // If the ROM file is larger than FLASH_MAX_ROM_IMAGE_SIZE bytes, it will be truncated and fileSize will be reported as FLASH_MAX_ROM_IMAGE_SIZE.
                    if (romBufferGet(&romBuffer) == NULL)
        {
            // Same exit the other allocation failures take: nothing is committed, so the previous config
            // stays in flash and the reason has just been logged.
            if (appConfig)
                free(appConfig);
            if (romBuffer)
                free(romBuffer);
            return (false);
        }
        memset((uint8_t *) romBuffer, 0, FLASH_MAX_ROM_IMAGE_SIZE);
                    watchdog_update();
                    debugf("Reading file:%s\r\n", drvROMFile->valuestring);
                    int fileSize = ESP_readFile(drvROMFile->valuestring, NULL, NULL, NULL, &romBuffer, FLASH_MAX_ROM_IMAGE_SIZE, false, 0);
                    watchdog_update();
                    if (fileSize == 0)
                    {
                        debugf("Error: Failed to read file %s\r\n", drvROMFile->valuestring);
                        result = false;
                    }
                    else
                    {
                        if ((romNextPos + fileSize) > (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE))
                        {
                            debugf("Error: ROM Image (%s, %dbytes) exceeds available FlashRAM storage by %d bytes\r\n",
                                   drvROMFile->valuestring,
                                   fileSize,
                                   (romNextPos + fileSize) - (FLASH_APP_START_CONFIG_ADDR + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE));
                            result = false;
                        }
                        else
                        {
                            // Write the ROM image into FlashRAM, ensure write chunk is padded to sector size.
                            uint32_t flashSize = ((fileSize % FLASH_SECTOR_SIZE) == 0) ? fileSize : ((fileSize / FLASH_SECTOR_SIZE) + 1) * FLASH_SECTOR_SIZE;
                            if ((romNextPos + flashSize) > (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE))
                            {
                                debugf("Error: ROM Image (%s, %dbytes) rounded up to next sector size exceeds available FlashRAM storage by %d bytes\r\n",
                                       drvROMFile->valuestring,
                                       flashSize,
                                       (romNextPos + flashSize) -
                                           (FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE));
                                result = false;
                            }
                            else
                            {
                                // Validated location and size, now write to FlashRAM.
                                updateFlashBytes(romNextPos, (uint8_t *) romBuffer, flashSize);

                                // Insert the details of this ROM into the header record.
                                appConfig->s.ROMS[appConfig->s.romCount].size = fileSize;
                                appConfig->s.ROMS[appConfig->s.romCount].addr = romNextPos;
                                strcpy(appConfig->s.ROMS[appConfig->s.romCount].filename, drvROMFile->valuestring);

                                romNextPos += flashSize;
                                appConfig->s.romCount++;
                            }
                        }
                    }
                }
            }

            ///////////////////////
            // End of "rom" array.
            ///////////////////////

            /////////////////////////////
            // "addrmap" remapping array.
            /////////////////////////////

            // Array of Address Remapping parameters.
            cJSON *addrMap = cJSON_GetObjectItem(drvIFobj, "addrmap");
            size_t addrMapCount = cJSON_GetArraySize(addrMap);
            debugf("Z80 Drivers IF AddrMap: Addr Maps(%d)\r\n", addrMapCount);
            if (cJSON_IsArray(addrMap) && addrMapCount > 0)
            {
                // Iterate over the list of address remaps for this interface, gather details and load.
                for (size_t i5 = 0; i5 < addrMapCount; i5++)
                {
                    cJSON *addrMapObj = cJSON_GetArrayItem(addrMap, i5);
                    if (!cJSON_IsObject(addrMapObj))
                    {
                        debugf("Error: Virtual driver \"addrmap\" item %zu, driver %zu is not valid, skipping\r\n", i5, drvConfig);
                        result = false;
                        continue;
                    }

                    // Skip address maps which arent enabled.
                    cJSON *enableAddrMap = cJSON_GetObjectItem(addrMapObj, "enable");
                    if (cJSON_IsNumber(enableAddrMap) && enableAddrMap->valueint != 1)
                    {
                        debugf("Warning: Virtual driver \"addrmap\" item %zu is not enabled, skipping\r\n", i5);
                        continue;
                    }

                    // Extract fields
                    cJSON *srcAddr = cJSON_GetObjectItem(addrMapObj, "srcaddr");
                    cJSON *size = cJSON_GetObjectItem(addrMapObj, "size");
                    cJSON *dstAddr = cJSON_GetObjectItem(addrMapObj, "dstaddr");

                    if (!cJSON_IsNumber(srcAddr) || !cJSON_IsNumber(size) || !cJSON_IsNumber(dstAddr))
                    {
                        debugf("Error: Virtual driver \"addrmap\" item %zu, driver %zu invalid, skipping\r\n", i5, drvConfig);
                        result = false;
                        continue;
                    }
                    debugf("Z80 Drivers IF AddrMap: srcaddr(%x) size(%x) dstaddr(%x)\r\n", srcAddr->valueint, size->valueint, dstAddr->valueint);
                }
            }

            /////////////////////////////
            // End of "addrmap" array.
            /////////////////////////////

            /////////////////////////////
            // "iomap" remapping array.
            /////////////////////////////

            // Array of IO Remapping parameters.
            cJSON *ioMap = cJSON_GetObjectItem(drvIFobj, "iomap");
            size_t ioMapCount = cJSON_GetArraySize(ioMap);
            debugf("Z80 Drivers IF IOMap: IO Maps(%d)\r\n", ioMapCount);
            if (cJSON_IsArray(ioMap) && ioMapCount > 0)
            {
                // Iterate over the list of IO remaps for this interface, gather details and load.
                for (size_t i6 = 0; i6 < ioMapCount; i6++)
                {
                    cJSON *ioMapObj = cJSON_GetArrayItem(ioMap, i6);
                    if (!cJSON_IsObject(ioMapObj))
                    {
                        debugf("Error: Virtual driver \"iomap\" item %zu, driver %zu is not valid, skipping\r\n", i6, drvConfig);
                        result = false;
                        continue;
                    }

                    // Skip IO maps which arent enabled.
                    cJSON *enableIOMap = cJSON_GetObjectItem(ioMapObj, "enable");
                    if (cJSON_IsNumber(enableIOMap) && enableIOMap->valueint != 1)
                    {
                        debugf("Warning: Virtual driver \"iomap\" item %zu is not enabled, skipping\r\n", i6);
                        continue;
                    }

                    // Extract fields
                    cJSON *srcAddr = cJSON_GetObjectItem(ioMapObj, "srcaddr");
                    cJSON *size = cJSON_GetObjectItem(ioMapObj, "size");
                    cJSON *width = cJSON_GetObjectItem(ioMapObj, "16bit");
                    cJSON *dstAddr = cJSON_GetObjectItem(ioMapObj, "dstaddr");

                    if (!cJSON_IsNumber(srcAddr) || !cJSON_IsNumber(size) || !cJSON_IsNumber(width) || !cJSON_IsNumber(dstAddr))
                    {
                        debugf("Error: Virtual driver \"iomap\" item %zu, driver %zu invalid, skipping\r\n", i6, drvConfig);
                        result = false;
                        continue;
                    }
                    debugf("Z80 Drivers IF IOMap: srcaddr(%x) size(%x) width(%d) dstaddr(%x)\r\n",
                           srcAddr->valueint,
                           size->valueint,
                           width->valueint,
                           dstAddr->valueint);
                }
            }

            /////////////////////////////
            // End of"iomap" array.
            /////////////////////////////

            /////////////////////////////
            // "param" parameter array.
            /////////////////////////////

            // Array of interface parameters.
            cJSON *paramArray = cJSON_GetObjectItem(drvIFobj, "param");
            size_t paramCount = cJSON_GetArraySize(paramArray);
            debugf("Z80 Drivers IF Params: Param Maps(%d)\r\n", paramCount);
            if (cJSON_IsArray(paramArray) && paramCount > 0)
            {
                // Iterate over the list of parameters for this interface, gather details and load.
                for (size_t i7 = 0; i7 < paramCount; i7++)
                {
                    cJSON *paramObj = cJSON_GetArrayItem(paramArray, i7);
                    if (!cJSON_IsObject(paramObj))
                    {
                        debugf("Error: Virtual driver \"param\" item %zu, driver %zu is not valid, skipping\r\n", i7, drvConfig);
                        result = false;
                        continue;
                    }

                    // Skip parameters which arent enabled.
                    cJSON *enableParam = cJSON_GetObjectItem(paramObj, "enable");
                    if (cJSON_IsNumber(enableParam) && enableParam->valueint != 1)
                    {
                        debugf("Warning: Virtual driver \"param\" item %zu is not enabled, skipping\r\n", i7);
                        continue;
                    }

                    // Extract known key/value pairs.
                    cJSON *file = cJSON_GetObjectItem(paramObj, "file");
                    cJSON *ip = cJSON_GetObjectItem(paramObj, "ip");
                    cJSON *port = cJSON_GetObjectItem(paramObj, "port");

                    if (cJSON_IsString(file) && strlen(file->valuestring) > 0)
                    {
                        debugf("Z80 Drivers IF Params: file(%s)\r\n", file->valuestring);
                    }
                    else if (cJSON_IsString(ip) && strlen(ip->valuestring) > 0)
                    {
                        debugf("Z80 Drivers IF Params: ip(%s)\r\n", ip->valuestring);
                    }
                    else if (cJSON_IsNumber(port))
                    {
                        debugf("Z80 Drivers IF Params: port(%d)\r\n", port->valueint);
                    }
                    else
                    {
                        // An enabled param with no file/ip value is benign — e.g. an unused drive
                        // slot, or an interface such as RFS that uses ROMs rather than a param file.
                        // Skip it WITHOUT failing the whole config (the apply-phase parser also just
                        // skips empty params). Treating it as fatal here rejected otherwise-valid
                        // configs (the GUI defaults new params to enabled with an empty file).
                        debugf("Warning: Virtual driver \"param\" item %zu, driver %zu has no value, skipping\r\n", i7, drvConfig);
                        continue;
                    }
                }
            }

            /////////////////////////////
            // End of"param" array.
            /////////////////////////////
        }
        debugf("End of IF\r\n");
        /////////////////////
        // End of "if" array
        /////////////////////
    }
    debugf("End of drivers\r\n");
    //////////////////////////
    // End of "drivers" array
    //////////////////////////

    // Finally, if we encountered no errors, write out the header. Any errors then this config wont be marked active.
    // Say which way this went.  A skipped commit leaves the PREVIOUS config in flash and the machine boots
    // on happily with it, so the only symptom is an edit that appears to have had no effect - with the
    // reason scrolled far up the log, or lost if the apply was cut short.
    watchdog_update();
    if (result == true)
    {
        updateFlashBytes(FLASH_APP_START_CONFIG_POS + (FLASH_APP_CONFIG_SIZE * (cfgApp - 1)), (uint8_t *) appConfig, sizeof(t_FlashAppConfigHeader));
        debugf("CFG: app %d COMMITTED to flash - %u bytes of JSON, %d ROM(s)\r\n", cfgApp,
               (unsigned) strlen(appConfig->s.configJSON), appConfig->s.romCount);
    }
    else
    {
        debugf("CFG: app %d NOT COMMITTED - an error above rejected the config; flash keeps the PREVIOUS "
               "one, so this apply changed nothing\r\n", cfgApp);
    }

    // Tidy up before exit.
    if (appConfig)
        free(appConfig);
    if (romBuffer)
        free(romBuffer);

    // Return result.
    return (result);
}


//-------------------------------------------------------------------------------------------------
// Functions, Tasks and Virtual Functions.
//-------------------------------------------------------------------------------------------------

// Method to copy a block of Physical memory (accessed via the Z80/Motherboard) into internal RAM.
// This method is used to mirror a ROM on the host motherboard into RAM and allow execution from RAM rather than
// the slower physical motherboard ROM execution.
void Z80CPU_taskMirrorPhysicalToInternalRAM(t_Z80CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size)
{
    // Locals.
    uint8_t data;

    // Loop through for size bytes copying from an address on the motherboard into internal RAM.
    for (uint32_t idx = 0; idx < size; idx++)
    {
        // Read a byte from the motherboard which hosts the Z80.
        data = Z80CPU_readPhysicalMem(cpu, extAddr + idx);
        // Write it into internal RAM.
        cpu->_z80PSRAM->RAM[intAddr + idx] = data;
    }
    return;
}

// Method to copy a block of internal RAM into Physical memory on the host motherboard.
// This method is used when loading a ROM or application binary image from a file into internal RAM
// with a final destination in RAM on the host motherboard.
void Z80CPU_taskMirrorInternalRAMToPhysical(t_Z80CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size)
{
    // Locals.
    uint8_t data;

    // Loop through for size bytes copying from internal RAM into an address on the motherboard.
    for (uint32_t idx = 0; idx < size; idx++)
    {
        // Read a byte from internal RAM.
        data = cpu->_z80PSRAM->RAM[intAddr + idx];
        // Write the byte into an address on the motherboard which hosts the Z80.
        Z80CPU_writePhysicalMem(cpu, extAddr + idx, data);
    }
    return;
}

//-------------------------------------------------------------------------------------------------

//-------------------------------------------------------------------------------------------------
// Initialisation.
//-------------------------------------------------------------------------------------------------

// Method used to initialise GPIO's used in the Z80 hardware and create/setup PIO's and state machines
// to run programs which will interact with the GPIO's to reproduce the Z80 hardware signals cycles.
// All PIO's are syncronised to the Z80 Clock.
//
// BUILD_SIM: the pZ80sim host simulator has no PIO block - the equivalent bus transactions are issued
// by sim/src/bus_sim.c into the emulated host machine.  This is a preprocessor-only exclusion: with
// BUILD_SIM undefined the compiler sees byte-identical text to before, so the RP2350 firmware image is
// unchanged.  See docs/PICOZ80_SIMULATOR_DESIGN.md section 4.3.
#ifndef BUILD_SIM
int Z80CPU_init_pio(void)
{
    int initResult;

    // Set GPIO base. Each PIO can view a max of 32 pins. As the tzpuPico uses the RP2350B which has 48 GPIO's, the range
    // of the pins per PIO has to be specified. The design orders the address pins 0-15 to GPIO 0-15, and data pins GPIO 16-23,
    // which sees PIO 0 controlling address and data functions. The remaining 2 PIO's are set in range 16-47 in order to use
    // the control pins.
    pio_set_gpio_base(pio_0, 0);   // GPIO 0-31
    pio_set_gpio_base(pio_1, 16);  // GPIO16-47
    pio_set_gpio_base(pio_2, 16);  // GPIO16-47

    // Setup address pins. Normally outputs, switched to input during BUSRQ.
    // Use safe defaults (2mA/slow) here — JSON-configured values applied later
    // in Z80CPU_applyGpioConfig() after config is parsed.
    for (uint i = Z80_PIN_ADDR_0; i <= Z80_PIN_ADDR_15; i++)
    {
        gpio_init(i);
        gpio_set_dir(i, GPIO_OUT);
        gpio_set_function(i, GPIO_FUNC_PIO0);
        gpio_set_drive_strength(i, GPIO_DRIVE_STRENGTH_2MA);
        gpio_set_slew_rate(i, GPIO_SLEW_RATE_SLOW);
    }

    // Setup data pins. Normally input, switched to output under PIO control.
    for (uint i = Z80_PIN_DATA_0; i <= Z80_PIN_DATA_7; i++)
    {
        gpio_init(i);
        gpio_set_dir(i, GPIO_IN);
        gpio_set_function(i, GPIO_FUNC_PIO0);
        gpio_set_drive_strength(i, GPIO_DRIVE_STRENGTH_2MA);
        gpio_set_slew_rate(i, GPIO_SLEW_RATE_SLOW);
    }

    // Setup output pins. FUNCSEL routes the output driver to the pin for a given PIO.
    // Drive HIGH (inactive) before setting direction to output — prevents a LOW
    // glitch on /RD, /M1, /MREQ, /IORQ that host hardware (e.g. PCW ASIC) could
    // interpret as a spurious bus cycle during RP2350 startup.
    for (uint i = Z80_PIN_RD; i <= Z80_PIN_IORQ; i++)
    {
        gpio_init(i);
        gpio_put(i, 1);
        gpio_set_dir(i, GPIO_OUT);
        pio_gpio_init(pio_1, i);
        gpio_set_function(i, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
        gpio_set_drive_strength(i, GPIO_DRIVE_STRENGTH_2MA);
        gpio_set_slew_rate(i, GPIO_SLEW_RATE_SLOW);
    }

    // /BUSRQ input.
    gpio_init(Z80_PIN_BUSRQ);
    gpio_set_dir(Z80_PIN_BUSRQ, GPIO_IN);
    gpio_pull_up(Z80_PIN_BUSRQ);
    gpio_set_function(Z80_PIN_BUSRQ, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
    pio_gpio_init(pio_1, Z80_PIN_BUSRQ);

    // /INT input (active LOW — pull HIGH when inactive).
    gpio_init(Z80_PIN_INT);
    gpio_set_dir(Z80_PIN_INT, GPIO_IN);
    gpio_pull_up(Z80_PIN_INT);
    /*
    gpio_set_function(Z80_PIN_INT, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
    pio_gpio_init(pio_1, Z80_PIN_INT);
    */

    // /WAIT input.
    gpio_init(Z80_PIN_WAIT);
    gpio_set_dir(Z80_PIN_WAIT, GPIO_IN);
    gpio_pull_up(Z80_PIN_WAIT);
    pio_gpio_init(pio_1, Z80_PIN_WAIT);
    gpio_set_function(Z80_PIN_WAIT, GPIO_FUNC_PIO1);

    // Z80 CLK input.
    gpio_init(Z80_PIN_CLK);
    gpio_set_dir(Z80_PIN_CLK, GPIO_IN);
    gpio_pull_up(Z80_PIN_CLK);
    gpio_set_function(Z80_PIN_CLK, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
    pio_gpio_init(pio_1, Z80_PIN_CLK);

    // HALT output — managed by C code (gpio_put in HALT callback), so stays on GPIO.
    gpio_init(Z80_PIN_HALT);
    gpio_set_dir(Z80_PIN_HALT, GPIO_OUT);
    gpio_put(Z80_PIN_HALT, 1);

    // BUSACK — managed by the busrq PIO SM via `out pins`.  Must stay on PIO1
    // (assigned in the loop above).  Do NOT gpio_init here — that would reassign
    // the pin to SIO and the busrq SM could never drive /BUSACK LOW to acknowledge.

    // NMI input.
    gpio_init(Z80_PIN_NMI);
    gpio_set_dir(Z80_PIN_NMI, GPIO_IN);
    gpio_pull_up(Z80_PIN_NMI);
    gpio_set_function(Z80_PIN_NMI, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
    pio_gpio_init(pio_1, Z80_PIN_NMI);

    // RESET input.
    gpio_init(Z80_PIN_RESET);
    gpio_set_dir(Z80_PIN_RESET, GPIO_IN);
    gpio_pull_up(Z80_PIN_RESET);
    gpio_set_function(Z80_PIN_RESET, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
    pio_gpio_init(pio_1, Z80_PIN_RESET);

    // Clear PIO state machines
    pio_clear_instruction_memory(pio_0);
    pio_clear_instruction_memory(pio_1);
    pio_clear_instruction_memory(pio_2);

    // Configure state machines
    // Address Bus - Setup address on the bus, tri-state on BUSACK.
    offset_addr = pio_add_program(pio_0, &z80_addr_program);
    pio_sm_config c_addr = z80_addr_program_get_default_config(offset_addr);
    sm_config_set_out_pins(&c_addr, Z80_PIN_ADDR_0, 16);
    sm_config_set_in_pins(&c_addr, Z80_PIN_BUSACK);
    sm_config_set_out_shift(&c_addr, true, true, 32);  // Shift right, auto pull 16 bits direction, 16bits address.
    pio_sm_set_consecutive_pindirs(pio_0, sm_addr, Z80_PIN_ADDR_0, 16, true);
    pio_sm_set_consecutive_pindirs(pio_0, sm_addr, Z80_PIN_BUSACK, 1, false);
    sm_config_set_clkdiv(&c_addr, 1.0f);
    pio_sm_clear_fifos(pio_0, sm_addr);
    pio_sm_restart(pio_0, sm_addr);
    initResult = pio_sm_init(pio_0, sm_addr, offset_addr, &c_addr);
    if (initResult != 0)
    {
        return (initResult);
    }
    pio_sm_set_enabled(pio_0, sm_addr, true);

    // Data Bus - Setup data on the bus, tristate after /WR completes.
    // After driving data, the SM waits for /WR low then high, ensuring the
    // data bus is held for the entire write cycle (including wait states),
    // then tristates. This prevents stale data persisting on the physical
    // bus in virtual mode where no subsequent bus cycle would clear it.
    offset_data = pio_add_program(pio_0, &z80_data_program);
    pio_sm_config c_data = z80_data_program_get_default_config(offset_data);
    sm_config_set_out_pins(&c_data, Z80_PIN_DATA_0, 8);
    sm_config_set_in_pins(&c_data, Z80_PIN_BUSACK);
    sm_config_set_out_shift(&c_data, true, true, 24);                          // Shift right, auto pull 24 bits (8 final direction, 8 data, 8 start direction).
    pio_sm_set_consecutive_pindirs(pio_0, sm_data, Z80_PIN_DATA_0, 8, false);  // Set as input initially.
    pio_sm_set_consecutive_pindirs(pio_0, sm_data, Z80_PIN_BUSACK, 1, false);
    // Enable internal pull-ups on D0-D7. A real Z80 has weak internal pull-ups
    // on its data bus; when no device is driving, the bus drifts to 0xFF.
    // Without pull-ups the RP2350 GPIOs are true high-Z — bus capacitance holds
    // the last driven value indefinitely, causing false device detection in
    // virtual mode (e.g. IPL FDC probe writes 0xA5, reads it back after 80µs).
    for (uint i = Z80_PIN_DATA_0; i < Z80_PIN_DATA_0 + 8; i++)
        gpio_pull_up(i);
    sm_config_set_clkdiv(&c_data, 1.0f);
    pio_sm_clear_fifos(pio_0, sm_data);
    pio_sm_restart(pio_0, sm_data);
    initResult = pio_sm_init(pio_0, sm_data, offset_data, &c_data);
    if (initResult != 0)
    {
        return (initResult);
    }
    pio_sm_set_enabled(pio_0, sm_data, true);

    // BUSRQ/BUSACK - Process BUSRQ requests.
    // Enable pull-up on /BUSRQ early so the pin is stable HIGH before the SM starts.
    gpio_pull_up(Z80_PIN_BUSRQ);

    offset_busrq = pio_add_program(pio_1, &z80_busrq_program);
    pio_sm_config c_busrq = z80_busrq_program_get_default_config(offset_busrq);
    sm_config_set_out_pins(&c_busrq, Z80_PIN_RD, 8);                          // /RD = 0, /WR = 1, /BUSACK = 2, /HALT = 3, /M1 = 4, /RFSH = 5, /MREQ = 6, /IORQ = 7
    sm_config_set_in_pins(&c_busrq, Z80_PIN_BUSRQ);                           // IN pin base = /BUSRQ for `wait pin` instructions.
    sm_config_set_out_shift(&c_busrq, true, false, 32);                       // Shift right, NO autopull (scratch registers supply data via mov osr).
    pio_sm_set_consecutive_pindirs(pio_1, sm_busrq, Z80_PIN_BUSRQ, 1, false);
    sm_config_set_clkdiv(&c_busrq, 1.0f);
    pio_sm_clear_fifos(pio_1, sm_busrq);
    pio_sm_restart(pio_1, sm_busrq);
    initResult = pio_sm_init(pio_1, sm_busrq, offset_busrq, &c_busrq);
    if (initResult != 0)
    {
        return (initResult);
    }
    // Set /BUSACK HIGH (inactive) in the busrq SM's output register and pindir
    // BEFORE enabling.  /BUSACK is on PIO1 (not GPIO), so the busrq SM owns it.
    // Without this, the PIO output latch defaults to 0 after pio_sm_init, which
    // would drive /BUSACK LOW (false bus acknowledge) as soon as the SM is enabled.
    // pio_sm_set_pins_with_mask takes ABSOLUTE GPIO numbers (SDK subtracts gpio_base
    // internally when PICO_PIO_USE_GPIO_BASE=1 on RP2350B).
    pio_sm_set_pins_with_mask(pio_1, sm_busrq, (1u << Z80_PIN_BUSACK), (1u << Z80_PIN_BUSACK));
    pio_sm_set_consecutive_pindirs(pio_1, sm_busrq, Z80_PIN_BUSACK, 1, true);

    // Load scratch registers X (start state) and Y (end state) for BUSRQ handling.
    // The SM uses `mov osr, x` / `mov osr, y` instead of FIFO pulls, so it never
    // stalls on an empty FIFO regardless of how many /BUSRQ glitches occur at startup.
    pio_sm_put(pio_1, sm_busrq, BUSRQ_START_STATE);
    pio_sm_exec(pio_1, sm_busrq, pio_encode_pull(false, true));
    pio_sm_exec(pio_1, sm_busrq, pio_encode_mov(pio_x, pio_osr));
    pio_sm_put(pio_1, sm_busrq, BUSRQ_END_STATE);
    pio_sm_exec(pio_1, sm_busrq, pio_encode_pull(false, true));
    pio_sm_exec(pio_1, sm_busrq, pio_encode_mov(pio_y, pio_osr));
    // Do NOT enable busrq SM here — deferred until after all PIO init so the
    // /BUSRQ pull-up has time to stabilize.  If enabled now, spurious /BUSRQ
    // LOW glitches cause the SM to consume IRQ 0 (via `wait 1 irq 0`), which
    // lets the cycle SM race past `wait 0 irq 0` to stall at `out exec, 16`.

    // NMI - Process non-maskable NMI interrupt requests.
    offset_nmi = pio_add_program(pio_2, &z80_nmi_program);
    pio_sm_config c_nmi = z80_nmi_program_get_default_config(offset_nmi);
    sm_config_set_jmp_pin(&c_nmi, Z80_PIN_NMI);                               // /NMI for JMP
    pio_sm_set_consecutive_pindirs(pio_2, sm_nmi, Z80_PIN_NMI, 1, false);
    sm_config_set_clkdiv(&c_nmi, 1.0f);
    pio_sm_clear_fifos(pio_2, sm_nmi);
    pio_sm_restart(pio_2, sm_nmi);
    initResult = pio_sm_init(pio_2, sm_nmi, offset_nmi, &c_nmi);
    if (initResult != 0)
    {
        return (initResult);
    }
    pio_sm_set_enabled(pio_2, sm_nmi, true);

    // RESET - Process host reset requests.
    offset_reset = pio_add_program(pio_2, &z80_reset_program);
    pio_sm_config c_reset = z80_reset_program_get_default_config(offset_reset);
    sm_config_set_jmp_pin(&c_reset, Z80_PIN_RESET);  // for JMP
    pio_sm_set_consecutive_pindirs(pio_2, sm_reset, Z80_PIN_RESET, 1, false);
    sm_config_set_clkdiv(&c_reset, 1.0f);
    pio_sm_clear_fifos(pio_2, sm_reset);
    pio_sm_restart(pio_2, sm_reset);
    initResult = pio_sm_init(pio_2, sm_reset, offset_reset, &c_reset);
    if (initResult != 0)
    {
        return (initResult);
    }
    // Push the T-cycle count for reset detection into the TX FIFO.  The PIO program
    // pulls it once at startup and stores in Y.  ie. Value 3 = 4 T-cycles (jmp x-- counts
    // 3→2→1→0 then falls through).
    // Value 0 = instant detection (no T-cycle counting) — needed for z80_run's
    // instruction boundary check to see IRQ 3 before the next instruction executes.
    pio_sm_put(pio_2, sm_reset, 0);
    pio_sm_set_enabled(pio_2, sm_reset, true);

    // Bus Cycle State Machine. Performs Z80 Bus cycles (ie. fetch, read/write Memory, read/write IO etc).
    offsetCycle = pio_add_program(pio_1, &z80_cycle_program);

    // Export the cycle-engine context for machine-specific bus-cycle variants - the PCW's
    // timing-matched streams live in its driver (PCW9512.c), keeping this core identical for
    // every other host.
    g_z80PioCtx.smAddr        = sm_addr;
    g_z80PioCtx.smData        = sm_data;
    g_z80PioCtx.smCycle       = smCycle;
    g_z80PioCtx.offsetCycle   = offsetCycle;
    g_z80PioCtx.cycleWait     = offsetCycle + CYCLE_WAIT;
    g_z80PioCtx.cycleWaitEval = offsetCycle + CYCLE_WAIT_EVAL;
    g_z80PioCtx.cycleData     = offsetCycle + CYCLE_DATA;
    g_z80PioCtx.cycleRefresh  = offsetCycle + CYCLE_REFRESH;
    g_z80PioCtx.cycleEnd      = offsetCycle + CYCLE_END;
    pio_sm_config c_cycle = z80_cycle_program_get_default_config(offsetCycle);
    sm_config_set_in_pins(&c_cycle, Z80_PIN_DATA_0);
    sm_config_set_jmp_pin(&c_cycle, Z80_PIN_WAIT);                            // for JMP
    sm_config_set_set_pins(&c_cycle, Z80_PIN_M1, 4);                          // /M1, /RFSH, /MREQ, /IORQ
    sm_config_set_sideset_pins(&c_cycle, Z80_PIN_RD);                         // /RD, /WR
    sm_config_set_out_shift(&c_cycle, true, true, 32);                        // Shift right, auto pull 32 bits.
    sm_config_set_in_shift(&c_cycle, false, true, 8);                         // Shift left, auto push 8 bits.
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, Z80_PIN_RD,     2, true);  // /RD=0, /WR=1
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, Z80_PIN_M1,     4, true);  // /M1=0, /RFSH=1, /MREQ=2, /IORQ=3
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, Z80_PIN_DATA_0, 8, false); // D0-D7 = input default
    pio_sm_set_consecutive_pindirs(pio_1, smCycle, Z80_PIN_WAIT,   1, false); // /WAIT = input
    sm_config_set_clkdiv(&c_cycle, 1.0f);
    pio_sm_clear_fifos(pio_1, smCycle);
    pio_sm_restart(pio_1, smCycle);
    initResult = pio_sm_init(pio_1, smCycle, offsetCycle, &c_cycle);
    if (initResult != 0)
    {
        return (initResult);
    }
    // Set cycle SM control outputs HIGH (inactive) in the PIO output register
    // before enabling the SM.  pio_sm_init/restart resets the output latch to 0
    // which would drive /RD, /WR, /M1, /RFSH, /MREQ, /IORQ LOW when the SM is
    // enabled — host hardware may interpret this as a spurious bus cycle.
    // IMPORTANT: exclude /BUSACK(26) and /HALT(27) — these are managed by the
    // busrq SM.  PIO OR's output values across all SMs; if the cycle SM latches
    // a 1 for /BUSACK, the busrq SM can never drive it LOW to acknowledge BUSRQ.
    // pio_sm_set_pins_with_mask takes ABSOLUTE GPIO numbers (SDK subtracts
    // gpio_base internally when PICO_PIO_USE_GPIO_BASE=1 on RP2350B).
    // /RD=24, /WR=25, /M1=28, /RFSH=29, /MREQ=30, /IORQ=31
    #define CYCLE_CTRL_MASK ((1u<<24)|(1u<<25)|(1u<<28)|(1u<<29)|(1u<<30)|(1u<<31))
    pio_sm_set_pins_with_mask(pio_1, smCycle, CYCLE_CTRL_MASK, CYCLE_CTRL_MASK);
    pio_sm_set_enabled(pio_1, smCycle, true);

    // Wait state generator sm.
    offset_wait = pio_add_program(pio_2, &z80_wait_program);
    pio_sm_config c_wait = z80_data_program_get_default_config(offset_wait);
    sm_config_set_out_shift(&c_wait, true, true, 32);  // Shift right, auto pull 32 bits.
    sm_config_set_clkdiv(&c_wait, 1.0f);
    pio_sm_clear_fifos(pio_2, sm_wait);
    pio_sm_restart(pio_2, sm_wait);
    initResult = pio_sm_init(pio_2, sm_wait, offset_wait, &c_wait);
    if (initResult != 0)
    {
        return (initResult);
    }
    pio_sm_set_enabled(pio_2, sm_wait, true);

    // Sync detect (T1) sm.
    offset_sync = pio_add_program(pio_2, &z80_sync_program);
    pio_sm_config c_sync = z80_sync_program_get_default_config(offset_sync);
    sm_config_set_clkdiv(&c_sync, 1.0f);
    pio_sm_clear_fifos(pio_2, sm_sync);
    pio_sm_restart(pio_2, sm_sync);
    initResult = pio_sm_init(pio_2, sm_sync, offset_sync, &c_sync);
    if (initResult != 0)
    {
        return (initResult);
    }
    pio_sm_set_enabled(pio_2, sm_sync, true);

    // Final cleanup: clear any spurious IRQ flags from PIO init.
    // IRQ 4 (NMI) can be set if /NMI floated LOW during startup.
    CLEAR_IRQ(pio_2, 4);

    // BUSRQ SM: disabled for now.  The PCW-9512 has /BUSRQ held LOW
    // (originally for the Cirtech Sprinter board to tri-state the socketed Z80).
    // Enabling the busrq SM causes it to immediately assert /BUSACK and block
    // the cycle SM via IRQ 6, preventing any bus cycles.  Until the PCW's
    // /BUSRQ usage is fully understood, leave the SM disabled.  IRQ 6 stays
    // clear so the cycle SM's `wait 0 irq 6` always passes.
    // TODO: make this configurable per-driver (busrqEnable flag).
    CLEAR_IRQ(pio_1, 6);
    pio_1->sm[smCycle].instr = pio_encode_jmp(offsetCycle);
    //pio_sm_set_enabled(pio_1, sm_busrq, true);

    // DMA for PIO reads disabled — causes boot failure. Using polling fallback.
    // TODO: investigate DMA init on RP2350 (may conflict with SPI DMA or boot sequence).
    g_dmaReadCh = -1;

    return (0);
}
#endif  // !BUILD_SIM

// For completeness, destructor.
void Z80CPU_deinit(t_Z80CPU *cpu)
{
    if (cpu)
    {
        if (cpu->_z80PSRAM)
        {
            free(cpu->_z80PSRAM);
        }
        free(cpu);
    }
}

// Method to initialise the Z80 CPU module. This involves allocating ram within the PSRAM and internal FAST RAM,
// setup and register of callbacks in the Z80 Emulation, optionally perform RAM tests.
t_Z80CPU *Z80CPU_init(void)
{
    // Locals.
    static t_Z80CPU cpu;
    uint8_t loBank, hiBank;
    (void) loBank;
    (void) hiBank;

    // Initialise the control structure of the z80 emulation, register all callbacks.
    z80_power(&cpu._Z80, true);
    cpu._Z80.context = &cpu;
    cpu._Z80.options = Z80_MODEL_ZILOG_NMOS;
    cpu._Z80.read = Z80CPU_readByte;
    cpu._Z80.fetch = Z80CPU_fetchByte;
    cpu._Z80.fetch_opcode = Z80CPU_fetchOpcode;
    cpu._Z80.write = Z80CPU_writeByte;
/*
    cpu->_Z80.read         = Z80CPU_readPhysicalMem;
    cpu->_Z80.fetch        = Z80CPU_readPhysicalMem;
    cpu->_Z80.fetch_opcode = Z80CPU_fetchPhysicalMem;
    cpu->_Z80.write        = Z80CPU_writePhysicalMem;
*/
    // RESET detection via z80_run's Z80_WITH_RESET_SIGNAL (reads PIO2 IRQ register).
#ifdef Z80_WITH_RESET_SIGNAL
    cpu._Z80.reset_signal      = (zuint32 volatile const *)&pio2_hw->irq;
    cpu._Z80.reset_signal_mask = (1u << 3);
#endif

    cpu._Z80.in = (Z80Read) Z80CPU_readIO;
    cpu._Z80.out = (Z80Write) Z80CPU_writeIO;
    cpu._Z80.inta = Z80CPU_readIntAck;
    cpu._Z80.int_fetch = Z80CPU_fetchIntAckIM0;  // Special handler for IM0 opcode fetch.
    cpu._Z80.nmia = Z80CPU_nmia;
    cpu._Z80.nop = Z80CPU_nop;
    cpu._Z80.halt = (Z80Halt) Z80CPU_halt;
    cpu._Z80.reti = Z80CPU_reti;
    cpu._Z80.retn = Z80CPU_retn;
    cpu._Z80.ld_i_a = Z80CPU_ldia;
    cpu._Z80.ld_r_a = Z80CPU_ldra;
    cpu._Z80.illegal = (Z80Illegal) Z80CPU_illegal;

    // No software interrupt source registered until a virtual device (e.g. an emulated SIO on an
    // expansion card) installs one in its Init.
    cpu.swIntAssert    = false;
    cpu.swIntAckVector = NULL;
    cpu.swIntReti      = NULL;

    cpu._z80PSRAM = NULL;
    cpu._drivers.driver = NULL;
    cpu.halt = false;
    cpu.refreshEnable = false;
    cpu.refreshInterval = 1;
    cpu.refreshCounter = 0;
    cpu.virtualIOWait = false;
    cpu.hold = false;
    cpu.forceReset = false;

#ifdef INCLUDE_DBGSH
    // Debug / ICE state.
    cpu.dbgBpActive = false;
    cpu.dbgBpHit = false;
    cpu.dbgBpHitAddr = 0;
    cpu.dbgBpCount = 0;
    for (int i = 0; i < DBG_MAX_BP; i++)
    {
        cpu.dbgBpAddr[i] = 0;
        cpu.dbgBpUsed[i] = false;
    }
    cpu.dbgStepCount = 0;
    cpu.dbgCaptureInstr = false;
    g_dbgInstrLen = 0;
    memset((void *)g_dbgInstrBytes, 0, sizeof(g_dbgInstrBytes));
    g_bootTraceCount = 0;
    g_bootTraceActive = true;
    cpu.dbgTraceEnabled = false;
    cpu.dbgTraceHead = 0;
    cpu.dbgTraceCount = 0;
    cpu.dbgVerifyEnabled = false;
    cpu.dbgCorruptCount = 0;
    cpu.dbgCorruptHead = 0;
    memset(&cpu.dbgHooks, 0, sizeof(cpu.dbgHooks));
#endif

    // Request Queue: Core 1 → Core 0 (Commands from ALL devices)
    queue_init(&cpu.requestQueue, sizeof(t_CoreMsg), MAX_INTERCORE_QUEUE_SIZE);

    // Response Queue: Core 0 → Core 1 (Responses to ALL devices)
    queue_init(&cpu.responseQueue, sizeof(t_CoreMsg), MAX_INTERCORE_QUEUE_SIZE);

    // Reset CPU emulation.
    //Z80CPU_reset(&cpu);

    // Allocate memory to be used as the Z80 RAM.
    cpu._z80PSRAM = (t_Z80PSRAM *) calloc(1, sizeof(t_Z80PSRAM));
    if (!cpu._z80PSRAM)
    {
        return (NULL);
    }

    for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        //                                 31:24        23:16        15:0
        // Initialise fast RAM pointers. <Memory Type>  <Bank> <16bit Z80 Address>
        cpu._membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL << 24) | (0 << 16) | (idx * MEMORY_BLOCK_SIZE);

        // Initialise block attributes for the entire RAM array.
        for (int bank = 0; bank < MEMORY_ATTR_BANKS; bank++)
        {
            cpu._memAttr[bank][idx].waitStates = 0;
            cpu._memAttr[bank][idx].tCycSync = false;
        }
    }
    // Clear the memioPtr bitmap and arrays.
    memset(cpu.memioMap, 0, sizeof(cpu.memioMap));
    for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
    {
        cpu._z80PSRAM->memPtr[idx] = 0x00000000;
        cpu._z80PSRAM->memioPtr[idx] = 0x00000000;
    }
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        cpu._z80PSRAM->ioPtr[idx] = 0x00000000;
    }

    // Return struct to be used in future calls.
    return (&cpu);
}

// Method to force the host reset line low in order to force a host reset.
// Use this method with caution, depending on host. Most hosts uses an RC circuit with a
// switch, so this method is fine, but if a host is using an active reset generator then dont
// use.
#ifndef BUILD_SIM
void __func_in_RAM(Z80CPU_ForceHostResetActive)(t_Z80CPU *cpu, bool resetHardware)
{
    // Locals.

    // Reset the PIO.
    //reset_block(RESETS_RESET_PIO0_BITS);
    //reset_block(RESETS_RESET_PIO1_BITS);
    //reset_block(RESETS_RESET_PIO2_BITS);

    // If the reset hardware flag is set, perform a physical I/O, otherwise we set a flag and the main CPU
    // core will call hardware reset. This method is structured this way as Core 0 can request a reset, so it would
    // only set the flag and Core 1 would act on it.
    if (resetHardware)
    {
        // Disable the z80_reset PIO SM before driving /RESET — prevents the SM
        // from detecting our own reset pulse and re-triggering IRQ 3 (which would
        // cause a cascading reset loop that corrupts PIO FIFO state).
        pio_sm_set_enabled(pio_2, sm_reset, false);

        // RESET to output.
        gpio_init(Z80_PIN_RESET);
        gpio_set_dir(Z80_PIN_RESET, GPIO_OUT);

        // Force the reset line active and also reset internal CPU.
        gpio_put(Z80_PIN_RESET, 0);
        sleep_ms(250);

        // RESET back to PIO input.
        gpio_init(Z80_PIN_RESET);
        gpio_set_dir(Z80_PIN_RESET, GPIO_IN);
        gpio_pull_up(Z80_PIN_RESET);
        gpio_set_function(Z80_PIN_RESET, PIO_FUNCSEL_NUM(pio_1, GPIO_FUNC_PIO1));
        pio_gpio_init(pio_1, Z80_PIN_RESET);

        // Flush all PIO 1 FIFOs — any in-progress bus cycle was abandoned by the reset.
        for (uint sm = 0; sm < 4; sm++)
            pio_sm_clear_fifos(pio_1, sm);

        // Clear stale IRQs and re-enable the reset PIO SM.
        CLEAR_IRQ(pio_1, 6);
        CLEAR_IRQ(pio_2, 3);
        pio_sm_set_enabled(pio_2, sm_reset, true);

        // Restart cycle SM at start_cycle so it re-sets IRQ 0 and blocks at
        // `wait 0 irq 0`.  Without this, a startup /BUSRQ glitch or race
        // condition during the reset period can consume IRQ 0 (via the busrq
        // SM's `wait 1 irq 0`), causing the cycle SM to advance past
        // `irq set 0` and stall at `out exec, 16` with nobody to re-set IRQ 0.
        pio_1->sm[smCycle].instr = pio_encode_jmp(offsetCycle);

        cpu->forceReset = false;
    }
    else
    {
        cpu->forceReset = true;
    }

    return;
}
#endif  // !BUILD_SIM

// Method to allow external requests to run a task within the CPU, either to affect the CPU flow or parameters
// or the virtual environment attached to the CPU.
void __func_in_RAM(Z80CPU_task)(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.

    // Go through all registered drivers and send the task request to them.
    for (int idx = 0; idx < cpu->_drivers.drvCount; idx++)
    {
        if (cpu->_drivers.driver[idx].taskPtr != NULL)
        {
            cpu->_drivers.driver[idx].taskPtr(cpu, task, param);
        }
    }
}

//-------------------------------------------------------------------------------------------------
// Z80 Emulator methods/callbacks.
//-------------------------------------------------------------------------------------------------

// Method to reset the Z80 CPU.
// This method is directly invoked to reset the Z80 Emulation or invoked via the hardware reset line going active low.
// Z80CPU_softReset: a driver that goes back to its own start and sets the host's chips up itself (the NABU's menu) wants
// no /RESET pulse, which costs 250 ms and clears the host's registers.
volatile bool Z80CPU_softReset;

void __func_in_RAM(Z80CPU_reset)(t_Z80CPU *cpu, bool physicalReset)
{
#ifdef DEBUG_PIO
    debugf("Resetting Z80\n");
#endif

    // Physical RESET-switch settle window. The manual reset switch drives the real /RESET line through an RC
    // debounce and simultaneously resets on-board peripherals (e.g. the MZ-800 GDG + 8255) as well as the Z80.
    // If the firmware runs its reset sequence and re-initialises the video hardware immediately, that init lands
    // mid hardware-reset and does not take - leaving a blank/hung screen after the switch releases. A brief settle
    // delay before proceeding fixes it. (A diagnostic debugf that previously sat here was unintentionally providing
    // this delay; this makes it explicit and deterministic.) Software/web resets never assert the real /RESET, so
    // they do not need it.
    if (physicalReset)
        sleep_ms(10);

    // Reset the CPU emulation.
    z80_instant_reset(&cpu->_Z80);

    // Force A=0 after reset.  The Z80's post-reset A value is officially undefined
    // (NMOS Z80 leaves it at 0xFF).  The Amstrad PCW's bootstrap stream starts with
    // XOR A (AF) to clear A, but the picoZ80 misses this first byte because the
    // ASIC clocks it out during the RP2350's bootrom phase (~400ms window) before
    // PIO is ready.  With A=0 the missed XOR A is harmless — the subsequent
    // OUT (F0h),A maps bank 0 correctly and OUT (F8h),A exits bootstrap mode.
    // The LDI data stream is identical regardless of whether AF is captured.
    // Safe for all machines: no Z80 software should depend on A's post-reset value.
    Z80_A(cpu->_Z80) = 0x00;

    // Call driver reset handlers to reset driver state.  For physical resets,
    // drivers return 1 to allow hardware reset or 0 to suppress it (e.g., MZ-2000
    // in physical mode returns 0 because the gate array manages /RESET for
    // NST/BST transitions).  For software resets (web page reboot, dbgsh reset
    // command), always drive /RESET regardless of driver opinion.
    uint8_t doHwReset = physicalReset || Z80CPU_softReset ? 0 : 1;
    Z80CPU_softReset  = false;
    for (int idx = 0; idx < cpu->_drivers.drvCount; idx++)
    {
        if (cpu->_drivers.driver[idx].resetPtr != NULL)
        {
            uint8_t drvResult = cpu->_drivers.driver[idx].resetPtr(cpu);
            if (physicalReset)
                doHwReset |= drvResult;  // OR: any driver requesting HW reset enables it
        }
    }

    // Drive /RESET on the bus for software resets, or if a driver requests it
    // for physical resets.
    if (doHwReset)
        Z80CPU_ForceHostResetActive(cpu, true);

    // Read 4 bytes at physical 0x0000 to show BST (ROM: 18 04 3E 03) vs NST (RAM).
/*    {
        uint8_t b0 = Z80CPU_readPhysicalMem(cpu, 0x0000);
        uint8_t b1 = Z80CPU_readPhysicalMem(cpu, 0x0001);
        uint8_t b2 = Z80CPU_readPhysicalMem(cpu, 0x0002);
        uint8_t b3 = Z80CPU_readPhysicalMem(cpu, 0x0003);
        debugf("RST[%02X %02X %02X %02X]%s\r\n", b0, b1, b2, b3,
               (b0 == 0x18 && b1 == 0x04) ? " BST" : " NST");
    }*/
}

// Initialisation of the main cpu run loop. Set up the memory configuration, load ROM images, configure drivers.
//
void __func_in_RAM(Z80CPU_cpu_init)(t_Z80CPU *cpu)
{
    // Locals.
    t_FlashPartitionHeader *flashPart = (t_FlashPartitionHeader *) (FLASH_START_PARTITION_TABLE_ADDR);

    // Parse any parameters for the Z80 Processor.
    Z80CPU_configFromJSON(cpu, flashPart->activeApp);

    // Apply GPIO drive strength and slew rate from JSON config (defaults are
    // set in init_pio; this overrides with user-configured values).
    Z80CPU_applyGpioConfig(cpu);

    // Always perform a physical host reset before starting Z80 emulation.
    // On power cycle the host hardware resets naturally, but on RP2350 soft reset the host
    // may retain stale hardware state (PPI mode, PIT config, memory banking flip-flops)
    // that causes QL and other boot sequences to hang.
    Z80CPU_ForceHostResetActive(cpu, true);
}

// Basic CPU entry point, monitor reset signals and then let the CPU run unblocked for a fixed number of cycles.
// Tradeoff between speed of CPU and response time to external events.
//
// BUILD_SIM: the pZ80sim host simulator cannot own the thread here - the emulated host machine calls the
// picoZ80 once per opcode, so Core 1's work must run inline on the caller's thread rather than in a loop
// of its own.  sim/src/core1_step.c provides both Z80CPU_cpu() (which publishes the CPU handle and
// parks) and sim_core1Step() (one pass of the loop body below).  Keep the two in step when editing this
// function.
#ifndef BUILD_SIM
void __func_in_RAM(Z80CPU_cpu)(t_Z80CPU *cpu)
{
    // Locals.
    static int pollCnt = 0;
    int        pollLimit = (int)((0.250 * (double)cpu->hostClkHz) / T_STATES_PER_LOOP);
    if (pollLimit < 1) pollLimit = 1;

    // Notify core 0 than we are configured and running.
    multicore_fifo_push_blocking(1);

    // This is a setup delay, basically to allow the ESP32 to come online and serve any floppy/qd images. If 
    // immediate Z80 start is required and your not worried about the Floppy/QD being available immediately, 
    // remote this delay.
    //sleep_ms(150);

    // Loop forever, running Z80 instructions and processing external signals.
    while (1)
    {
        // Check for Core 0 holding CPU, wait until released.
        if (cpu->hold == true)
        {
            // Flush Core 1's write buffer so all memory writes (including
            // g_dbgInstrBytes capture) are visible to Core 0 before holdAck.
            __dsb();
            cpu->holdAck = true;
            while (cpu->hold == true) ;
            cpu->holdAck = false;

            // Clear any stale hardware reset IRQ that accumulated while held.
            // Without this, a single-step after a physical reset would
            // see IRQ 3 still set and call Z80CPU_reset (250ms!) inside
            // the step, crashing the debug session.
            // Note: only clear the PIO IRQ, NOT forceReset — a software reset
            // from cmdReset sets forceReset intentionally and it must survive
            // until the reset check in the emulation loop processes it.
            CLEAR_IRQ(pio_2, 3);
        }

        // Call any driver poll handler periodically (approx 250ms).
        if(pollCnt++ > pollLimit)
        {
            pollCnt = 0;
            for (int idx = 0; idx < cpu->_drivers.drvCount; idx++)
            {
                if (cpu->_drivers.driver[idx].pollPtr != NULL)
                {
                    cpu->_drivers.driver[idx].pollPtr(cpu);
                }
            }

            // Virtual devices with asynchronous work of their own (the floppy controller's SD card
            // path) get the same background slot.
            devicesPoll(cpu);
        }

        // Step the CPU, giving a break to check signals.
#ifdef INCLUDE_DBGSH
        // When single-stepping, breakpoints active, or trace recording, execute one
        // instruction at a time so we can check PC precisely and record accurate trace
        // entries.  When all are inactive, the flag test is the only overhead.
        if (cpu->dbgStepCount > 0 || cpu->dbgBpActive || cpu->dbgTraceEnabled)
        {
            // Capture PC BEFORE execution for accurate trace recording.
            uint16_t prePc = cpu->_Z80.pc.uint16_value;

            // Single-step: suppress interrupt processing so each step is exactly
            // one instruction.  Save and clear int_line, restore after the step.
            // Breakpoint/trace mode uses z80_run normally so interrupts fire during 'go'.
            if (cpu->dbgStepCount > 0)
            {
                zuint8 savedIntLine = cpu->_Z80.int_line;
                cpu->_Z80.int_line = 0;
                z80_run(&cpu->_Z80, 1);
                cpu->_Z80.int_line = savedIntLine;
            }
            else
                z80_run(&cpu->_Z80, 1);
            cpu->emulLoopCount++;

            // Trace: record the instruction that was just executed.
            // prePc = address of the instruction, data[0] = its opcode, flags = result.
            if (cpu->dbgTraceEnabled)
            {
                uint8_t  op = cpu->_Z80.data.uint8_array[0];
                uint8_t  f  = cpu->_Z80.af.uint8_values.at_0;
                cpu->dbgTrace[cpu->dbgTraceHead] = ((uint32_t)prePc << 16) | ((uint32_t)op << 8) | f;
                cpu->dbgTraceHead = (cpu->dbgTraceHead + 1) % DBG_TRACE_SZ;
                cpu->dbgTraceCount++;

                // Corruption detection: re-read from physical memory and compare.
                // dbgVerifyEnabled: check EVERY opcode (doubles bus traffic).
                // Otherwise: only check 0x00/0xFF opcodes (low overhead).
                if (cpu->dbgVerifyEnabled || op == 0x00 || op == 0xFF)
                {
                    uint32_t mbp = cpu->_membankPtr[prePc / MEMORY_BLOCK_SIZE];
                    if ((mbp >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
                    {
                        uint8_t verified = Z80CPU_readPhysicalMem(cpu, prePc);
                        if (verified != op)
                        {
                            cpu->dbgCorrupt[cpu->dbgCorruptHead] =
                                ((uint32_t)prePc << 16) | ((uint32_t)op << 8) | verified;
                            cpu->dbgCorruptHead = (cpu->dbgCorruptHead + 1) % DBG_CORRUPT_SZ;
                            cpu->dbgCorruptCount++;
                        }
                    }
                }
            }

            // Single-step: decrement counter, auto-hold when done.
            if (cpu->dbgStepCount > 0)
            {
                cpu->dbgStepCount--;
                if (cpu->dbgStepCount == 0)
                    cpu->hold = true;
            }

            // Breakpoint check: scan table for PC match.
            if (cpu->dbgBpActive)
            {
                uint16_t pc = cpu->_Z80.pc.uint16_value;
                for (int bp = 0; bp < DBG_MAX_BP; bp++)
                {
                    if (cpu->dbgBpUsed[bp] && cpu->dbgBpAddr[bp] == pc)
                    {
                        cpu->dbgBpHit = true;
                        cpu->dbgBpHitAddr = pc;
                        cpu->hold = true;
                        break;
                    }
                }
            }

            // If we're about to re-hold (step completed or breakpoint hit),
            // clear any reset IRQ that fired during this instruction's bus
            // activity.  Without this, the reset handler below fires a full
            // 250ms hardware reset during the step→hold transition.
            // When NOT re-holding (free-running with bp/trace via 'go'),
            // don't clear — physical IPL switch resets must still work.
            if (cpu->hold)
            {
                CLEAR_IRQ(pio_2, 3);
            }
        }
        else
#endif // INCLUDE_DBGSH
        {
            g_z80CycleCount += (uint32_t) z80_run(&cpu->_Z80, T_STATES_PER_LOOP);   // retire counter (cpustat).
            cpu->emulLoopCount++;
            PCPROF_POLL();
        }

        // Check for hardware reset, if enabled, process and clear.
        if (cpu->forceReset || (pio_2->irq & (1u << 3)) != 0)
        {
            bool physicalReset = (pio_2->irq & (1u << 3)) != 0;
            CLEAR_IRQ(pio_2, 3);

#ifdef DEBUG_RESET
            debugf("%s PC=%04X AF=%04X BC=%04X HL=%04X SP=%04X\r\n",
                   physicalReset ? "PHY_RST" : "SW_RST",
                   cpu->_Z80.pc.uint16_value,
                   cpu->_Z80.af.uint16_value,
                   cpu->_Z80.bc.uint16_value,
                   cpu->_Z80.hl.uint16_value,
                   cpu->_Z80.sp.uint16_value);
#endif

            Z80CPU_reset(cpu, physicalReset);
            cpu->forceReset = false;

            if (physicalReset)
            {
                // Wait for /RESET to go HIGH — a real Z80 stays in reset while
                // /RESET is LOW.  Z80 state is already reset above so execution
                // commences immediately when /RESET releases.
                while (!gpio_get(Z80_PIN_RESET))
                    tight_loop_contents();

#ifdef DEBUG_RESET
                uint8_t b0 = Z80CPU_readPhysicalMem(cpu, 0x0000);
                uint8_t b1 = Z80CPU_readPhysicalMem(cpu, 0x0001);
                debugf("RST[%02X %02X]%s\r\n", b0, b1,
                       (b0 == 0x18 && b1 == 0x04) ? " BST" : " NST");
#endif
            }
        }

        // Check for pending task from Core 0 (e.g., floppy disk change from web UI).
        // Process on Core 1 to avoid cross-core race conditions with driver state.
        // Clear any stale PIO reset IRQ before AND after task processing — prevent
        // false resets from bus transients during driver state changes.
        if (cpu->pendingTaskReady)
        {
            __dmb();
            Z80CPU_task(cpu, cpu->pendingTask, cpu->pendingTaskParam);
            cpu->pendingTaskReady = false;
        }
    }
    __builtin_unreachable();
}
#endif  // !BUILD_SIM

#if MEMORY_ATTR_BANKS < MEMORY_PAGE_BANKS
t_memAttr z80NoAttr = {0, false};                     // Z80_MEMATTR: the banks without attributes.
#endif

// Method to read a single byte from physical, internal or virtual memory/device.
// Please read the comments in Z80CPU.h to understand the concept of mapping 64K Z80 address and I/O space into
// 4MB PSRAM, Physical hardware on the motherboard and virtual device drivers.
uint8_t __func_in_RAM(Z80CPU_readMem)(t_Z80CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t waitStates)
{
    // Locals.
    uint16_t blockaddr = (addr & (MEMORY_BLOCK_SIZE - 1));  // Isolate the lower 10bit of the address.
    uint32_t RAMaddr   = (membankptr & 0x7fffff);           // Isolate the full RAM address.
    uint16_t block     = (membankptr << 10);                // Shift by MEMORY_BLOCK_SIZE to obtain the block number.
    uint8_t  bank      = (membankptr >> 16);
    uint8_t  data      = 0x00;

    switch (membankptr >> 24)  // Top 6 bits stores the memory type.
    {
        // Underlying is a physical device on the motherboard, probably RAM/ROM.
        case MEMBANK_TYPE_PHYSICAL:
        case MEMBANK_TYPE_PHYSICAL_VRAM:
        case MEMBANK_TYPE_PHYSICAL_HW:
            data = Z80CPU_readPhysicalMem(cpu, addr);
            break;

        // Underlying is a space within the PSRAM allocated area (4MB).
        case MEMBANK_TYPE_RAM:
        case MEMBANK_TYPE_VRAM:
        case MEMBANK_TYPE_ROM:
            if (MEMIO_BIT_TEST(cpu, addr) && cpu->_z80PSRAM->memioPtr[addr])
            {
                data = (uint8_t)(uintptr_t) cpu->_z80PSRAM->memioPtr[addr](cpu, true, addr, cpu->_z80PSRAM->RAM[RAMaddr + blockaddr]);
            }
            else
            {
                data = cpu->_z80PSRAM->RAM[RAMaddr + blockaddr];
            }

            // If T-Cycle sync enabled for this memory block, wait for the rising edge of T1.
            if(Z80_MEMATTR(cpu, bank, block)->tCycSync && waitStates == 0)
            {
                Z80CPU_syncPhysical(cpu);
            } else
            // Sync to host clock with wait states.
            if(Z80_MEMATTR(cpu, bank, block)->tCycSync && waitStates > 0)
            {
                Z80CPU_syncPhysicalStates(cpu, waitStates);
            } else
            // Any wait states setup, wait given number of T cycles.
            if (waitStates)
                Z80CPU_waitPhysicalStates(cpu, (uint32_t) waitStates);
            break;

        // Underlying is provided by execution of a function which returns a byte.
        case MEMBANK_TYPE_FUNC:
            if (MEMIO_BIT_TEST(cpu, addr) && cpu->_z80PSRAM->memioPtr[addr])
            {
                data = (uint8_t)(uintptr_t) cpu->_z80PSRAM->memioPtr[addr](cpu, true, addr, 0);
            }
            break;

        // Underlying is a pointer which re-indexes back into this function ultimately ending up in a Physical, internal RAM or virtual device.
        case MEMBANK_TYPE_PTR:
            // Recursion to follow the pointer to the actual RAM bank.
            //data = Z80CPU_readMem(cpu, addr, cpu->_z80PSRAM->memPtr[block | blockaddr], waitStates);
            data = Z80CPU_readMem(cpu, addr, cpu->_z80PSRAM->memPtr[addr], waitStates);
            break;
    }

    // Return the byte deduced from resolution of the <Memory Type>.
    return (data);
}

// Method to write a single byte to physical, internal or virtual memory/device.
// The address is looked up in the membankPtr array and according to the <Memory type>, a write is performed
// to Physical, Internal RAM or a Virtual Function.
bool __func_in_RAM(Z80CPU_writeMem)(t_Z80CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t waitStates, uint8_t data)
{
    // Locals.
    uint16_t blockaddr = (addr & (MEMORY_BLOCK_SIZE - 1));
    uint32_t RAMaddr = (membankptr & 0x7fffff);
    bool result = true;

    // TEMP TRACE (8253 channel-2 timer): log writes to 0xE004-0xE007 with the map type so we can see
    // (a) the exact CBIOS programming values (Counter1=0xE005, Counter2=0xE006, control=0xE007) and
    // (b) whether they reach the real chip (type=4 PHYSICAL_HW) or hit shadow RAM (other). Rate-limited
    // so the RST-38H flood doesn't swamp the log.
    //if (addr >= 0xE004 && addr <= 0xE007)
    //{
    //    static int trc8253 = 0;
    //    if (trc8253 < 48) { debugf("8253w %04x=%02x type=%lu\r\n", addr, data, (unsigned long)(membankptr >> 24)); trc8253++; }
    //}

    switch (membankptr >> 24)
    {
        case MEMBANK_TYPE_PHYSICAL:
        case MEMBANK_TYPE_PHYSICAL_VRAM:
        case MEMBANK_TYPE_PHYSICAL_HW:
            result = Z80CPU_writePhysicalMem(cpu, addr, data);
            break;

        case MEMBANK_TYPE_RAM:
        case MEMBANK_TYPE_VRAM:
            if (MEMIO_BIT_TEST(cpu, addr) && cpu->_z80PSRAM->memioPtr[addr])
            {
                data = (uint8_t)(uintptr_t) cpu->_z80PSRAM->memioPtr[addr](cpu, false, addr, data);
            }
            else
            {
                cpu->_z80PSRAM->RAM[RAMaddr + blockaddr] = data;
            }

            // Any wait states setup, wait given number of T cycles.
            if (waitStates)
                Z80CPU_waitPhysicalStates(cpu, (uint32_t) waitStates);
            break;

        // Underlying resolves to ROM which isnt writable, just call any attached memio handler.
        case MEMBANK_TYPE_ROM:
            if (MEMIO_BIT_TEST(cpu, addr) && cpu->_z80PSRAM->memioPtr[addr])
            {
                data = (uint8_t)(uintptr_t) cpu->_z80PSRAM->memioPtr[addr](cpu, false, addr, data);
            }
            result = false;
            break;

        // Underlying is provided by execution of a function which returns a byte.
        case MEMBANK_TYPE_FUNC:
            if (MEMIO_BIT_TEST(cpu, addr) && cpu->_z80PSRAM->memioPtr[addr])
            {
                //data = cpu->_z80PSRAM->memioPtr[block | blockaddr](cpu, false, addr, data);
                data = (uint8_t)(uintptr_t) cpu->_z80PSRAM->memioPtr[addr](cpu, false, addr, data);
            }
            else
            {
                result = false;
            }
            break;

        // Underlying is a pointer which re-indexes back into this function ultimately ending up in a Physical, internal RAM or virtual device.
        case MEMBANK_TYPE_PTR:
            // Recursion to follow the pointer to the actual RAM bank.
            //result = Z80CPU_writeMem(cpu, addr, cpu->_z80PSRAM->memPtr[block | blockaddr], waitStates, data);
            result = Z80CPU_writeMem(cpu, addr, cpu->_z80PSRAM->memPtr[addr], waitStates, data);
            break;
    }

    // Return success code.
    return (result);
}

// Callback to read a single byte from a physical or virtual IO memory/device.
// This method uses an array resolving to functions. If a function isnt set for a given IO address then a physical
// read takes place.
uint8_t __func_in_RAM(Z80CPU_readIO)(t_Z80CPU *cpu, uint16_t addr)
{
    // Locals.
    uint8_t data = 0x00;

    if (cpu->_z80PSRAM->ioPtr[addr])
    {
        data = (uint8_t)(uintptr_t) cpu->_z80PSRAM->ioPtr[addr](cpu, true, addr, 0);
    }
    else
    {
        data = Z80CPU_readPhysicalIO(cpu, addr);
    }

    return data;
}

// Callback to write a single byte to a physical or virtual IO memory/device.
// This method uses an array resolving to functions. If a function isnt set for a given IO address then a physical
// write takes place.
bool __func_in_RAM(Z80CPU_writeIO)(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    // Locals.
    bool result = true;

    if (cpu->_z80PSRAM->ioPtr[addr])
    {
        result = (bool)(uintptr_t) cpu->_z80PSRAM->ioPtr[addr](cpu, false, addr, data);
    }
    else
    {
        result = Z80CPU_writePhysicalIO(cpu, addr, data);
    }

    return result;
}

// Macro versions of physical read functions — expand into caller's body
// with no stack frame overhead (unlike always_inline which overflowed 8KB SCRATCH_X).
#include "Z80CPU.inl"

// ---------------------------------------------------------------------------------------------------
// Z80 execution stall monitor.  See t_Z80CPU.stallMon for why this exists.
//
// Runs entirely on Core 0 from a timer, sampling the emulLoopCount that Core 1 already maintains, so
// the emulation hot path is untouched - no timing calls, no markers, nothing.  A gap between counter
// increments is a window in which the Z80 issued no bus cycles, and therefore a window in which a
// machine that refreshes DRAM from /RFSH alone got no refresh.
// ---------------------------------------------------------------------------------------------------
#define STALL_SAMPLE_US     250        // Sampling period.  Fine enough to time a 4ms deadline.

static struct repeating_timer stallTimer;

static bool __not_in_flash_func(stallMonSample)(struct repeating_timer *t)
{
    t_Z80CPU *cpu = (t_Z80CPU *) t->user_data;
    uint32_t  now;
    uint32_t  loop;
    uint32_t  gap;

    if (cpu == NULL || !cpu->stallMon.enabled)
        return (true);

    now  = time_us_32();
    loop = cpu->emulLoopCount;              // Written by Core 1; 32-bit load is atomic on ARM.

    if (loop == cpu->stallMon.lastLoop)
        return (true);                      // Still inside the same slice - the gap is not closed yet.

    gap = now - cpu->stallMon.lastChangeUs; // Wraps correctly at 2^32 us (~71 min).
    cpu->stallMon.lastLoop     = loop;
    cpu->stallMon.lastChangeUs = now;
    cpu->stallMon.gapCount++;

    if (gap > cpu->stallMon.maxGapUs)
    {
        cpu->stallMon.maxGapUs  = gap;
        cpu->stallMon.maxGapAtMs = to_ms_since_boot(get_absolute_time());
    }
    if (gap < cpu->stallMon.minGapUs || cpu->stallMon.minGapUs == 0)
        cpu->stallMon.minGapUs = gap;

    if (gap > 50000)      cpu->stallMon.gapsOver50ms++;
    else if (gap > 10000) cpu->stallMon.gapsOver10ms++;
    else if (gap >  4000) cpu->stallMon.gapsOver4ms++;

    // Per-window tallies.  Reporting ONLY new maxima was a mistake: once an early outlier set the bar
    // (a 16.5ms stall during ESP32 init), every later stall below it went unseen - and a run of 5-15ms
    // stalls is exactly the pattern that starves refresh.  The window summary below reports what
    // actually happened, not just record-breakers.
    cpu->stallMon.windowSlices++;
    if (gap > cpu->stallMon.windowMaxUs)
        cpu->stallMon.windowMaxUs = gap;
    if (gap > 4000)
        cpu->stallMon.windowOver4ms++;

    // A new all-time worst is still worth calling out immediately.  Nothing is logged from here: this
    // is a timer IRQ and debugf takes a mutex the main loop may be holding.
    if (gap > 4000 && gap >= cpu->stallMon.maxGapUs)
        cpu->stallMon.reportGapUs = gap;

    return (true);
}

void Z80CPU_stallMonReset(t_Z80CPU *cpu)
{
    if (cpu == NULL)
        return;

    bool wasEnabled = cpu->stallMon.enabled;
    memset(&cpu->stallMon, 0, sizeof(cpu->stallMon));
    cpu->stallMon.enabled      = wasEnabled;
    cpu->stallMon.lastLoop     = cpu->emulLoopCount;
    cpu->stallMon.lastChangeUs = time_us_32();
    cpu->stallMon.startMs      = to_ms_since_boot(get_absolute_time());
}

// Core 0 main loop.  Announces what the sampler found, and - the important one for a hang - whether
// the emulated Z80 has stopped executing ALTOGETHER.  That single fact splits the two explanations for
// a dead machine: if execution has stopped, the fault is ours; if it is still running, the Z80 is
// executing corrupted code and the fault is on the machine side.  Without it both look identical.

#if defined(TARGET_MODEL_AMSTRAD)
// INT-derail forensics (PCW): shared between the accept recorder (readIntAck), the illegal-opcode
// handler and the frozen monitor.  Definitions live near readIntAck below.
typedef struct { uint16_t pc; uint16_t sp; uint8_t r; uint32_t n; } t_intAccept;
extern volatile t_intAccept g_intRing[8];
extern volatile uint8_t     g_intRingIdx;
extern uint32_t             intAckCount;
#endif

void Z80CPU_stallMonPoll(t_Z80CPU *cpu)
{
    uint32_t openGap;

    if (cpu == NULL || !cpu->stallMon.enabled)
        return;

    if (cpu->stallMon.reportGapUs != 0)
    {
        uint32_t gap = cpu->stallMon.reportGapUs;
        cpu->stallMon.reportGapUs = 0;
        // Careful with the wording: emulLoopCount advances once per z80_run() call, which is ONE
        // INSTRUCTION in the debug-shell build but T_STATES_PER_LOOP (~2ms of machine time) in the
        // release build.  So a gap here means "this slice took longer than usual", NOT "the Z80 stopped"
        // - bus cycles and refresh continue throughout a slow slice.  Quote the baseline so the number
        // can be read correctly.
        debugf("Z80 SLOW SLICE: %lu us (baseline %lu us) - execution slower than usual, not halted\r\n",
               (unsigned long) gap, (unsigned long) cpu->stallMon.minGapUs);
    }

    // Window summary.  Emitted only when something happened, so a healthy machine stays silent.
    {
        uint32_t nowMs = to_ms_since_boot(get_absolute_time());

        if (cpu->stallMon.windowStartMs == 0)
            cpu->stallMon.windowStartMs = nowMs;

        if ((nowMs - cpu->stallMon.windowStartMs) >= 30000)
        {
            uint32_t elapsedMs = nowMs - cpu->stallMon.windowStartMs;

            if (cpu->stallMon.windowOver4ms != 0)
                debugf("Z80 SLOW SLICE: %lu over 4ms in %lus, worst %lu us (baseline %lu us)\r\n",
                       (unsigned long) cpu->stallMon.windowOver4ms,
                       (unsigned long) (elapsedMs / 1000),
                       (unsigned long) cpu->stallMon.windowMaxUs,
                       (unsigned long) cpu->stallMon.minGapUs);

            cpu->stallMon.windowOver4ms  = 0;
            cpu->stallMon.windowMaxUs    = 0;
            cpu->stallMon.windowSlices   = 0;
            cpu->stallMon.windowStartMs  = nowMs;
        }
    }

    // Load the baseline BEFORE reading the clock: the sampling timer IRQ can advance lastChangeUs between
    // the two reads, and now - (a later stamp) wraps to ~4294967 ms - a bogus FROZEN report.
    {
        uint32_t lastUs = cpu->stallMon.lastChangeUs;
        openGap = time_us_32() - lastUs;
        if ((int32_t) openGap < 0)
            openGap = 0;
    }
    if (openGap > 1000000 && !cpu->stallMon.frozenReported)
    {
        cpu->stallMon.frozenReported = true;
        debugf("Z80 FROZEN: no execution for %lu ms - emulation has stopped, the machine has not\r\n",
               (unsigned long) (openGap / 1000));
#if defined(TARGET_MODEL_AMSTRAD)
        {
            // Forensics for the silent derail (no illegal opcode): where was the program at the
            // last interrupt accepts, and where is it stuck now.
            debugf("INT forensics: PC=%04x SP=%04x IFF1=%u acks=%lu; last accepts (pc/sp):",
                   Z80_PC(cpu->_Z80), Z80_SP(cpu->_Z80), (unsigned) cpu->_Z80.iff1,
                   (unsigned long) intAckCount);
            for (int k = 1; k <= 4; k++)
            {
                volatile t_intAccept *e = &g_intRing[(g_intRingIdx - k) & 7];
                debugf(" %04x/%04x", e->pc, e->sp);
            }
            debugf("\r\n");
        }
#endif
    }
    else if (openGap < 100000)
    {
        cpu->stallMon.frozenReported = false;   // Running again; re-arm for the next freeze.
    }

}

void Z80CPU_stallMonStart(t_Z80CPU *cpu)
{
    if (cpu == NULL || cpu->stallMon.enabled)
        return;

    Z80CPU_stallMonReset(cpu);
    cpu->stallMon.enabled = true;
    add_repeating_timer_us(-STALL_SAMPLE_US, stallMonSample, cpu, &stallTimer);
    debugf("Z80 Core: execution stall monitor sampling every %dus\r\n", STALL_SAMPLE_US);
}

// Callback from the Z80 Emulator to fetch an opcode from memory. If config indicates use hardware then call directly
// otherwise call the generic read method to decide where the opcode should be read from.
volatile uint8_t Z80CPU_fetchTail = 0;
volatile uint8_t Z80CPU_writeTail = 0;
volatile bool Z80CPU_refreshRead = false;
uint8_t __func_in_RAM(Z80CPU_fetchOpcode)(void *context, uint16_t address)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint8_t data;

    g_z80InstrCount++;                   // retire counter (cpustat): one per M1 cycle.

    uint8_t block = address / MEMORY_BLOCK_SIZE;
    uint32_t membankptr = cpu->_membankPtr[block];

    // __builtin_expect hints physical path is likely — compiler keeps it inline
    // (no taken-branch penalty) and moves virtual path to cold section.
    if (__builtin_expect((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM), 1))
    {
        // DMA version: SERVICE_REQUESTS checked in the wait loop inside the macro.
        if (__builtin_expect(Z80CPU_fetchTail != 0, 0))
            data = Z80CPU_fetchTailed(cpu, address, Z80CPU_fetchTail);
        else
            FETCH_PHYSICAL_MEM_INLINE(cpu, address, data);
    }
    else
    {
        uint8_t bank = (membankptr >> 16);
        data = Z80CPU_readMem(cpu, address, membankptr, Z80_MEMATTR(cpu, bank, block)->waitStates);

        if (Z80_MEMATTR(cpu, bank, block)->tCycSync && Z80_MEMATTR(cpu, bank, block)->waitStates > 0)
            Z80CPU_waitPhysicalStates(cpu, 1);

        if (cpu->refreshEnable && (++cpu->refreshCounter >= cpu->refreshInterval))
        {
            cpu->refreshCounter = 0;
            if (Z80CPU_refreshRead)
                Z80CPU_readPhysicalMem(cpu, (uint16_t)(0x8000 | (uint8_t)cpu->_Z80.r));
            else
                Z80CPU_fetchPhysicalMem(cpu, address);        // Periodic physical refresh/M1 cycle (keeps peripherals clocked).
        }

        SERVICE_REQUESTS();  // Virtual path: no DMA, still need signal check.
    }

#ifdef INCLUDE_DBGSH
    g_dbgInstrBytes[0] = data;
    g_dbgInstrLen = 1;
#endif

    return (data);
}

// Callback from the Z80 Emulator to fetch a byte from memory relating to an opcode.
uint8_t __func_in_RAM(Z80CPU_fetchByte)(void *context, uint16_t address)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint8_t data;

    uint8_t block = address / MEMORY_BLOCK_SIZE;
    uint32_t membankptr = cpu->_membankPtr[block];

    if (__builtin_expect((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW), 1))
    {
        READ_PHYSICAL_MEM_INLINE(cpu, address, data);
    }
    else
    {
        uint8_t bank = (membankptr >> 16);
        data = Z80CPU_readMem(cpu, address, membankptr, Z80_MEMATTR(cpu, bank, block)->waitStates);
    }

#ifdef INCLUDE_DBGSH
    if (g_dbgInstrLen < 4)
        g_dbgInstrBytes[g_dbgInstrLen++] = data;
#endif

    Z80_INLINE_INT(&cpu->_Z80, ((((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0) || cpu->swIntAssert);
    SERVICE_REQUESTS();

    return (data);
}

// Callback from the Z80 Emulator to read a byte from memory. If config indicates use hardware then call directly
// otherwise call the generic read method to decide where the byte should be read from.
uint8_t __func_in_RAM(Z80CPU_readByte)(void *context, uint16_t address)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint8_t data;

    uint8_t block = address / MEMORY_BLOCK_SIZE;
    uint32_t membankptr = cpu->_membankPtr[block];

    if (__builtin_expect((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW), 1))
    {
        if (MEMIO_BIT_TEST(cpu, address) && cpu->_z80PSRAM->memioPtr[address])
            data = (uint8_t)(uintptr_t) cpu->_z80PSRAM->memioPtr[address](cpu, true, address, 0);
        else
            READ_PHYSICAL_MEM_INLINE(cpu, address, data);
    }
    else
    {
        uint8_t bank = (membankptr >> 16);
        data = Z80CPU_readMem(cpu, address, membankptr, Z80_MEMATTR(cpu, bank, block)->waitStates);
    }

#ifdef INCLUDE_DBGSH
    if (g_dbgInstrLen < 4)
        g_dbgInstrBytes[g_dbgInstrLen++] = data;
#endif

    SERVICE_REQUESTS();

    return (data);
}

// Callback from the Z80 Emulator to write a byte to memory. If config indicates use hardware then call directly
// otherwise call the generic write method to decide where the byte should be written.
void __func_in_RAM(Z80CPU_writeByte)(void *context, uint16_t address, uint8_t value)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) context;

    uint8_t block = address / MEMORY_BLOCK_SIZE;
    uint32_t membankptr = cpu->_membankPtr[block];

    if (__builtin_expect((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW), 1))
    {
        if (MEMIO_BIT_TEST(cpu, address) && cpu->_z80PSRAM->memioPtr[address])
            cpu->_z80PSRAM->memioPtr[address](cpu, false, address, value);
        else
            Z80CPU_writePhysicalMem(cpu, address, value);
    }
    else
    {
        uint8_t bank = (membankptr >> 16);
        Z80CPU_writeMem(cpu, address, membankptr, Z80_MEMATTR(cpu, bank, block)->waitStates, value);
    }

    // BUSRQ/BUSACK State, NMI.  Required for machines with DMA (MZ2500 uses BUSRQ).
    SERVICE_REQUESTS();
    return;
}

// The signal-servicing tail of the wrappers above, callable WITHOUT a bus cycle.  For drivers that
// serve a memory access from local shadow RAM (PCW DRAM mirror): /INT is sampled nowhere but these
// tails, so a hook that skips the bus MUST call this in place of the wrapper - losing it silences
// interrupts entirely (the PCW's interrupt-driven keyboard died exactly that way once).
void __func_in_RAM(Z80CPU_serviceSignals)(t_Z80CPU *cpu)
{
    Z80_INLINE_INT(&cpu->_Z80, ((((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0) || cpu->swIntAssert);
    SERVICE_REQUESTS();
}

// Interrupt acknowledge.
// IM0 - Read opcode/operands from the data bus.
// IM1 - Nothing to do, CPU will jump to 0038H
// IM2 - Read vector from data bus, return vector and emulation will process to run correct service routine.
uint32_t intAckCount = 0;

#if defined(TARGET_MODEL_AMSTRAD)
// INT-derail forensics (PCW): ring of the last 8 interrupt accepts.  The crash PCs cluster in the
// ISR region (f5xx), so the misread likely lands in the bus cycles just after the INTA (GA re-phase
// window).  R increments once per M1, so (Rnow - Rat_accept) & 0x7F = fetches since the interrupt -
// small deltas at the illegal-opcode point confirm the derail is interrupt-adjacent.
volatile t_intAccept g_intRing[8];
volatile uint8_t     g_intRingIdx = 0;
#endif

// Method to perform an Interrupt Acknowledge and in IM0/IM2 read data from the bus.
#if Z80_IM1_INTA
// Generic IM1 interrupt-acknowledge M-cycle for ALL machines - CLOCK-INDEPENDENT.  Every timing point
// here is a `wait gpio CLK` (0x2013 = wait CLK low, 0x2093 = wait CLK high), which synchronises to
// the HOST's clock edges regardless of the RP2350 core clock - so this needs NO per-frequency
// recalibration (unlike the Amstrad's sub-nanosecond-centred PCW_busIntAckIM1, which uses tuned
// nop delays).  Emits the special M1 + /IORQ acknowledge with one automatic wait state plus a live
// /WAIT loop (the host may stretch it).  In IM1 the CPU vectors to 0x0038 and ignores the bus
// vector, so this only needs to produce the acknowledge the host watches for.  Set-pin values are
// the shared z80.pio pin layout (all machines mirror it), so they are portable.  Default OFF
// (Z80_IM1_INTA); enable + TEST per machine.
uint8_t __func_in_RAM(Z80CPU_busIntAckIM1)(t_Z80CPU *cpu)
{
    uint16_t pc = cpu->_Z80.pc.uint16_value;

    PUSH_FIFO(pio_0, sm_addr, ((uint32_t) pc << 16) | 0xFFFF);
    WAIT_CYCLE_READY();
    CLEAR_IRQ(pio_0, 0);
    CLEAR_IRQ(pio_1, 0);

    PUSH_INSTR32(pio_1, smCycle,
                 0xfc0e,                                  // set /M1 low (T1).
                 0x2013);                                 // T1 fall.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2093,                                  // T2 rise.
                 0x2013);                                 // T2 fall.
    PUSH_INSTR32(pio_1, smCycle,
                 0xfc06,                                  // set /M1 + /IORQ low (acknowledge).
                 0x2093);                                 // TW1 rise (automatic wait state).
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                                  // TW1 fall.
                 (0x0000 + offsetCycle + CYCLE_WAIT));    // TW2+ via the live /WAIT loop.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xfc0f,                                  // deassert /M1 + /IORQ (all inactive).
                 (0x0000 + offsetCycle + CYCLE_END));     // cleanup / signal cycle done.

    return (0xFF);                                        // IM1 ignores the vector.
}
#endif

uint8_t __func_in_RAM(Z80CPU_readIntAck)(void *context, uint16_t address)
{
    // Locals.
    uint8_t vector = 0xFF;
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    Z80_INLINE_INT(&cpu->_Z80, false);

#if defined(TARGET_MODEL_AMSTRAD)
    {
        volatile t_intAccept *e = &g_intRing[g_intRingIdx++ & 7];
        e->pc = Z80_PC(cpu->_Z80);
        e->sp = Z80_SP(cpu->_Z80);
        e->r  = cpu->_Z80.r;
        e->n  = intAckCount;
    }
#endif

    switch (cpu->_Z80.im)
    {
        // Interrupt Mode 0 - Fetch instruction opcode from the data bus via INTA cycle.
        // The interrupting device places an instruction byte on the bus during /M1+/IORQ.
        // For multi-byte instructions, the Z80 library calls inta again for prefix bytes
        // (CB/ED/DD/FD) and int_fetch for operand bytes (addresses, displacements).
        case 0:
            // A software interrupt source (e.g. emulated SIO) owns the interrupt if it is asserting
            // /INT — supply its instruction/vector byte directly, with no physical bus cycle.
            if (cpu->swIntAssert && cpu->swIntAckVector != NULL)
                vector = cpu->swIntAckVector(cpu);
            else
                vector = Z80CPU_fetchPhysicalIntVectorIM02(cpu, address);
            break;

        // Interrupt Mode 2 - Fetch the address to branch to from the bus.
        case 2:
            if (cpu->swIntAssert && cpu->swIntAckVector != NULL)
                vector = cpu->swIntAckVector(cpu);
            else
                vector = Z80CPU_fetchPhysicalIntVectorIM02(cpu, address);
            break;

        // Interrupt Mode 1 - Basic branch to 0x0038.
        // IM1 generates a fetch like cycle as acknowledgement but the data is discarded and
        // there are 3 extra T-States added for internal logic.
        case 1:
        default:
#if defined(TARGET_MODEL_AMSTRAD) && PCW_IM1_INTA
            // The PCW's gate array watches the M1+IORQ acknowledge - emit the real cycle the
            // silicon always produces.  Amstrad uses its own bench-tuned version.  Software
            // interrupts have no bus presence.
            if (!cpu->swIntAssert)
                (void) PCW_busIntAckIM1(cpu);
#elif Z80_IM1_INTA
            // Generic clock-independent INTA for any machine that enables Z80_IM1_INTA.
            if (!cpu->swIntAssert)
                (void) Z80CPU_busIntAckIM1(cpu);
#endif
            break;
    }

    intAckCount++;

    return (vector);
}

// IM0 fetch for subsequent bytes of multi-byte instructions injected onto the data bus.
// Called by the Z80 library's im0_fetch trampoline for operand bytes (e.g. the 16-bit
// address in CALL/JP, displacement in JR/DJNZ). On real hardware these are memory read
// M-cycles, but the interrupting device (e.g. Amstrad PCW MPU) drives the data bus
// regardless of cycle type. Using INTA bus cycles here is safe and matches the device
// behaviour — it reads whatever the device puts on the bus.
uint8_t __func_in_RAM(Z80CPU_fetchIntAckIM0)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *)context;
    return Z80CPU_fetchPhysicalIntVectorIM02(cpu, address);
}

// Callback for an NMI acknowledge. Called when the Z80 accepts an NMI request.
uint8_t __func_in_RAM(Z80CPU_nmia)(void *context, uint16_t address)
{
    t_Z80CPU   *cpu = (t_Z80CPU *)context;
//    static int  nmiaCount = 0;

    (void)Z80CPU_fetchPhysicalNMIAck(cpu, address);
//    if (nmiaCount < 30)
//    {
//        debugf("NMIA pc=%04X (#%d)\r\n", address, nmiaCount);
//        nmiaCount++;
//    }
    return 0x00;
}

// Notification of a Load of the I (interrupt) register from A.
void __func_in_RAM(Z80CPU_ldia)(void *context)
{
    Z_UNUSED(context)
    // I register changed (LD I,A). Don't reset m1DelayCount here — some
    // software (CP/M) changes I frequently during normal operation, and
    // resetting the delay each time permanently blocks interrupts.
    // The delay is one-shot: it protects the initial boot sequence, then
    // interrupts are allowed forever regardless of I changes.
}

// Load of R register from A notification.
void __func_in_RAM(Z80CPU_ldra)(void *context)
{
    // Locals.
    Z_UNUSED(context)
}

// Z80 RETI instruction, ie. return from interrupt.
// This is the DEFAULT handler. Drivers that need custom RETI behaviour (e.g.
// physical bus RETI sequence for gate array in_service tracking) directly
// overwrite cpu->_Z80.reti with their own handler in Init.
void __func_in_RAM(Z80CPU_reti)(void *context)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;

    // Notify any software interrupt source so it can clear its highest in-service latch (daisy-chain
    // EOI) and re-evaluate /INT before we re-sample the line below.
    if (cpu->swIntReti != NULL)
        cpu->swIntReti(cpu);

    // Update the Z80 INT line — INT is level-sensitive, if the line is still
    // active after RETI the interrupt will be re-taken immediately.
    Z80_INLINE_INT(&cpu->_Z80, ((((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0) || cpu->swIntAssert);
}

// Z80 RETN instruction, ie. return from nmi interrupt.
void __func_in_RAM(Z80CPU_retn)(void *context)
{
    Z_UNUSED(context)
}

// Illegal unrecognised opcode. Normally such operations are due to a program
// being corrupted.
uint8_t __func_in_RAM(Z80CPU_illegal)(void *context, uint8_t opcode)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) context;

    // Only report each unique opcode+PC combination once to avoid flooding
    // the debug UART and blocking the debug shell.
    static uint8_t  lastOpcode = 0xFF;
    static uint16_t lastPC = 0xFFFF;
    uint16_t pc = Z80_PC(cpu->_Z80);
    if (opcode != lastOpcode || pc != lastPC)
    {
        debugf("Illegal Opcode:%02x PC:%04x\r\n", opcode, pc);
#if defined(TARGET_MODEL_AMSTRAD)
        {
            // Fetches since each recent interrupt accept: small dR = derail is interrupt-adjacent.
            uint8_t rNow = cpu->_Z80.r;
            debugf("INT forensics: acks=%lu SP=%04x IFF1=%u; last accepts (pc/sp/dR):", 
                   (unsigned long) intAckCount, Z80_SP(cpu->_Z80), (unsigned) cpu->_Z80.iff1);
            for (int k = 1; k <= 4; k++)
            {
                volatile t_intAccept *e = &g_intRing[(g_intRingIdx - k) & 7];
                debugf(" %04x/%04x/%u", e->pc, e->sp, (unsigned) ((rNow - e->r) & 0x7F));
            }
            debugf("\r\n");
        }
#endif
        lastOpcode = opcode;
        lastPC = pc;
    }

    // As a Z80 does: ED and the opcode are two NOPs. PC is still at the ED, so without this it was executed for ever
    // (Nextor and others look for an R800 by its MULUW, ED F9).
    Z80_PC(cpu->_Z80) = (uint16_t)(pc + 2);
    return 8;
}

// NOP - called by the Z80 library during HALT for each NOP M1 cycle (4 T-states).
// The real Z80 performs a full M1 fetch (with refresh) during each HALT NOP, reading
// the byte after HALT and discarding it.  We reproduce this on the physical bus so
// that host motherboard DRAM stays alive.  The Z80 library handles R increment and
// cycle counting; we just need to generate the bus cycle and return 0.
//
// We also sample /INT and service NMI/BUSRQ so the Z80 library's REQUEST flag
// gets set promptly — without this, physical interrupts (keyboard NMI, etc.)
// are only detected at z80_run boundaries, causing delayed HALT exit and
// stale bus activity gaps.
uint8_t __func_in_RAM(Z80CPU_nop)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint8_t block = address / MEMORY_BLOCK_SIZE;
    uint32_t membankptr = cpu->_membankPtr[block];

    if ((membankptr >> 24) & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM))
    {
        if (Z80CPU_fetchTail != 0)
            Z80CPU_fetchTailed(cpu, address, Z80CPU_fetchTail);
        else
            Z80CPU_fetchPhysicalMem(cpu, address);
    }
    else if (cpu->refreshEnable && (++cpu->refreshCounter >= cpu->refreshInterval))
    {
        cpu->refreshCounter = 0;
        if (Z80CPU_refreshRead)
            Z80CPU_readPhysicalMem(cpu, (uint16_t)(0x8000 | (uint8_t)cpu->_Z80.r));
        else
            Z80CPU_fetchPhysicalMem(cpu, address);        // Periodic physical refresh/M1 cycle.
    }

    // Sample /INT and service NMI/BUSRQ — same as fetchOpcode/fetchByte.
    Z80_INLINE_INT(&cpu->_Z80, ((((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0) || cpu->swIntAssert);
    SERVICE_REQUESTS();

    return 0x00;
}

// HALT - CPU executes a HALT instruction which results in the HALT line going active low and then it enters
// a state executing NOP instructions to ensure DRAM refresh until a reset or INT event.
void __func_in_RAM(Z80CPU_halt)(void *context, zboolean state)
{
    Z_UNUSED(context) Z_UNUSED(state) gpio_put(Z80_PIN_HALT, 0);
}

//-------------------------------------------------------------------------------------------------

//--------------------------------------------------------------------------------------------------------------------
// PHYSICAL (HARDWARE) Methods.
//
// These methods utilise GPIO's and PIO's to physically recreate the Z80 hardware cycles, reproducing the signals
// within the hardware.
//--------------------------------------------------------------------------------------------------------------------


// Method to request the PIO state machine program to perform a  Z80 Fetch Cycle with embedded Refresh
// and return a byte at the given 'addr' address.
// BUILD_SIM: everything from here to Z80CPU_refreshDRAM is the PIO-level physical bus layer.  In the
// pZ80sim host simulator these same symbols are supplied by sim/src/bus_sim.c, which issues the
// equivalent transaction into the emulated host machine.  Preprocessor-only exclusion - see the note
// above Z80CPU_init_pio.
#ifndef BUILD_SIM
uint8_t __func_in_RAM(Z80CPU_fetchPhysicalMem)(t_Z80CPU *cpu, uint16_t addr)
{
    // Locals.
    uint32_t data;


    // NB: Offset jumps are relative to the cycle_program.

    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);                      // Preload Fifo with address.
    PUSH_FIFO(pio_0, sm_addr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);  // pre-load refresh address.
    WAIT_CYCLE_READY();  // Wait until state machine at start of sequence.

    // Enable read state machine.
    CLEAR_IRQ(pio_1, 0);

    // Enable address load.
    CLEAR_IRQ(pio_0, 0);

#if defined(TARGET_MODEL_AMSTRAD)
    // PCW timing-match (physical mode): /M1 and /MREQ//RD asserted ~30ns early vs the gate array's
    // expectation (the corruption vector; PIP capture measured /M1 rise+20, /RD +20 vs real +50).
    // A nop[3] before /M1 and another before the /MREQ//RD set (in both the DBGSH-forced and normal
    // paths below, which consume 0xf80a next) lands them ~+38/+48 - the SAME deltas proven in the
    // driver's virtual pcwBus* streams, now given to PHYSICAL mode.  The extra word uses _W32 so the
    // 4-deep FIFO never overflows.  Model-gated: every other host keeps the stock stream verbatim.
    PUSH_INSTR32(pio_1, smCycle,
                 0xa342,                           // nop [3] - /M1 assertion delay.
                 0xfc0e);                          // set pins, 14 side 3 Set /M1 low.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                           // T1 wait 0 gpio, 35.
                 0xa342);                          // nop [3].
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa342,                           // nop [3].
                 0xa342);                          // nop [3] - 3 total: /MREQ//RD set (0xf80a below,
                                                   // consumed next by both paths) now ~T-fall+50.
#else
    PUSH_INSTR32(pio_1, smCycle,
                 0xfc0e,                           // set pins, 14 side 3 Set /M1 low
                 0x2013);                          // T1 wait   0 gpio, 35
#endif

#ifdef INCLUDE_DBGSH
    if (g_dbgForceM1Wait)
    {
        // Force N extra T-states before /WAIT check — diagnostic for wait state testing.
        PUSH_INSTR32(pio_1, smCycle,
                     0xf80a,                       // set pins, 10 side 2 Set /M1 low, /MREQ low, /RD low
                     0x2093);                      // wait 1 gpio, 35  (forced TW↑)
        for (uint8_t tw = 1; tw < g_dbgForceM1Wait; tw++)
        {
            PUSH_INSTR_W32(pio_1, smCycle,
                     0x2013,                       // wait 0 gpio, 35  (TW↓)
                     0x2093);                      // wait 1 gpio, 35  (TW↑)
        }
        PUSH_INSTR_W32(pio_1, smCycle,
                     0x2013,                       // wait 0 gpio, 35  (TW↓)
                     (0x0000 + offsetCycle + CYCLE_WAIT));  // jmp cycle_wait (+ host /WAIT check)

        // Ensure at least 1 free FIFO slot before the non-blocking push below.
        while (pio_1->fstat & (1u << (PIO_FSTAT_TXFULL_LSB + smCycle)))
            tight_loop_contents();
    }
    else
#endif
    {
        PUSH_INSTR32(pio_1, smCycle,
                     0xf80a,                       // set pins, 10 Set /M1 low, /MREQ low, side 2 /RD low
                     (0x0000 + offsetCycle + CYCLE_WAIT));  // jmp offset+6, wait state loop (T2 + Wait Cycles). Adds TW which is T2.

        PUSH_INSTR32(pio_1, smCycle,
                     0x2093,                       // T3 wait 1 gpio, 35
                     0x4008);                      // in pins, 8
    }

    // Prepare Refresh cycle.
    PUSH_INSTR32(pio_1, smCycle,
                 0xa042,                           // NOP
                 (0x0000 + offsetCycle + CYCLE_REFRESH));     // jmp offset+14 - Refresh

    // Wait for the data to arrive before changing to the Refresh address.
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);

#ifdef INCLUDE_DBGSH
    // Capture the M1 fetch address from GPIO while z80_addr SM is still driving
    // it (before refresh address load overwrites it).  Only written here,
    // not in readPhysicalMem, so it always reflects the opcode fetch address.
    g_dbgBusFetchAddr = (uint16_t)(sio_hw->gpio_in & 0xFFFF);
#endif

    CLEAR_IRQ(pio_0, 0);                           // Enable refresh address load.

    // Retrieve opcode during lull period.
    data = POP_FIFO(pio_1, smCycle);

#ifdef INCLUDE_DBGSH
    // Boot trace: capture early physical M1 fetches.
    if (g_bootTraceActive)
    {
        uint32_t idx = g_bootTraceCount;
        if (idx < BOOT_TRACE_SIZE)
        {
            g_bootTrace[idx].addr = addr;
            g_bootTrace[idx].data = (uint8_t)data;
            g_bootTrace[idx].flags = 0x01;  // M1 fetch
            g_bootTraceCount = idx + 1;
        }
        else
            g_bootTraceActive = false;
    }
#endif

    // Return opcode read from z80 bus.
    return ((uint8_t) data);
}

// Method to request the z80_mem_read PIO state machine program to perform a
// Z80 Read Cycle and return a byte at the given 'addr' address.
uint8_t __func_in_RAM(Z80CPU_readPhysicalMem)(t_Z80CPU *cpu, uint16_t addr)
{
    // Locals.
    uint32_t data;

    // NB: Offset jumps are relative to the cycle_program.

    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);  // Preload Fifo with address.

    // Wait until state machine at start of sequence.
    WAIT_CYCLE_READY();

    // Enable address load.
    CLEAR_IRQ(pio_0, 0);

    // Enable read state machine.
    CLEAR_IRQ(pio_1, 0);

    // Instructions to implement Read Physical.
    // Data is sampled at T3 rising edge + 3 PIO cycles settle time,
    // matching the Z80 datasheet (data latched at T3↑) and the
    // fetchPhysicalMem timing.  Previously sampled at T3↓ which was
    // too late — memory chips may have started releasing the data bus.
#if defined(TARGET_MODEL_AMSTRAD)
    // PCW timing-match (physical mode): the real gate array expects /MREQ//RD asserted ~50ns after
    // T1-fall; the stock stream fired at ~+20 (30ns early), the measured corruption vector.  A
    // nop[3] before the assert lands it ~+48.  Same delta already proven in the driver's virtual
    // pcwBus* streams - here it gives PHYSICAL mode the identical edge quality.  Model-gated: other
    // hosts keep the stock stream verbatim.
    // 3x nop[3] delay: measured ~10ns each at 348MHz; stock RD//MREQ asserted at T1-fall+20, target
    // +50 (real card), so +30 = 3 nops.  ARMED_PHYSICAL1 confirmed 1 nop gave +30; tune this count
    // from the next kvdat capture.  _W32 on the extra word keeps the 4-deep FIFO safe.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                      // T1 wait   0 gpio, 35
                 0xa342);                     // nop [3].
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa342,                      // nop [3].
                 0xa342);                     // nop [3] - /MREQ//RD assert now ~T1-fall+50.
    PUSH_INSTR32(pio_1, smCycle,
                 0xf80b,                      // set pins, 11 /MREQ=0 side 2 /RD=0
                 (0x0000 + offsetCycle + CYCLE_WAIT));  // T2 + optional TW wait loop.
    PUSH_INSTR_W32(pio_1, smCycle,
                 (0x0000 + offsetCycle + CYCLE_DATA),// jmp T3, sample data + disable signals.
                 0xa042);                     // NOP (never executed - after the jmp; parity filler).
#else
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                      // T1 wait   0 gpio, 35
                 0xf80b);                     // set pins, 11 /MREQ=0 side 2 /RD=0

    PUSH_INSTR32(pio_1, smCycle,
                 (0x0000 + offsetCycle + CYCLE_WAIT),  // T2 High/Low + Optional TW jmp offset+6, wait state loop.
                 (0x0000 + offsetCycle + CYCLE_DATA));// jmp T3 High/T3 Low, Sample data and disable signals.
#endif

    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);    // Wait until last instruction flushed.
    data = POP_FIFO(pio_1, smCycle);          // Grab input data from FIFO

#ifdef INCLUDE_DBGSH
    // Boot trace: capture early physical memory reads.
    if (g_bootTraceActive)
    {
        uint32_t idx = g_bootTraceCount;
        if (idx < BOOT_TRACE_SIZE)
        {
            g_bootTrace[idx].addr = addr;
            g_bootTrace[idx].data = (uint8_t)data;
            g_bootTrace[idx].flags = 0x00;  // Memory read (not M1)
            g_bootTraceCount = idx + 1;
        }
        else
            g_bootTraceActive = false;
    }
#endif

    // Return byte read from z80 bus.
    return ((uint8_t) data);
}

// Method to request the z80_mem_write PIO state machine program to perform a
// Z80 Write Cycle and write the given 'data' byte at the given 'addr' address.
bool __func_in_RAM(Z80CPU_writePhysicalMem)(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    // Locals.
    bool result = true;

    // NB: Offset jumps are relative to the cycle_program.
    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);            // Preload Fifo with address.
    PUSH_FIFO(pio_0, sm_data, 0x000000 | (data << 8) | 0x00FF);  // Load Fifo with data ready to be loaded.

    WAIT_CYCLE_READY();  // T1 - Wait until state machine at start of sequence.

    // Enable address load.
    CLEAR_IRQ(pio_0, 0);

#if !defined(TARGET_MODEL_AMSTRAD)
    // Enable read state machine.  (Amstrad releases AFTER pre-pushing the stream - see below.)
    CLEAR_IRQ(pio_1, 0);
#endif

#if defined(TARGET_MODEL_AMSTRAD)
    // PCW UNDERRUN-PROOF write (see FETCH_PHYSICAL_MEM_INLINE): the old stream interleaved pushes
    // with an IRQ handshake, so a C-side stall (XIP miss) mid-stream executed /WR late - measured
    // 1.8% of writes landing on grid slots real silicon never produces = latent DRAM row damage.
    // Cure: handshakes done BEFORE release, first 4 words pre-pushed (FIFO depth), SM released, and
    // the 2 tail words pushed immediately (SM needs them ~500ns later - ample margin).  nop[3]s
    // place /MREQ ~T1-fall+40 and /WR ~T2-fall+46 (real +40/+35).  A grid-sync prefix also cured
    // the strays but cost ~27% throughput and broke the FDC 26us window (TEST10) - reverted.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                     // T1 wait 0 gpio CLK.
                 0xa342);                    // nop [3] - /MREQ assertion delay.
    PUSH_INSTR32(pio_1, smCycle,
                 0xfc0b,                     // set pins, 11 side 3: /MREQ low ~T1fall+40.
                 0x2093);                    // T2 wait 1 gpio CLK.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                     // T2 wait 0 gpio CLK.
                 0xa342);                    // nop [3] - /WR assertion delay.
    PUSH_INSTR32(pio_1, smCycle,
                 0xf40b,                     // set pins, 11 side 1: /WR low ~T2fall+46.
                 (0x0000 + offsetCycle + CYCLE_WAIT_EVAL));

    WAIT_IRQ_SET(pio_0, 1);                  // Wait until data SM is ready.
    CLEAR_IRQ(pio_0, 1);                     // Enable data load (data driven from T1, as real).
    CLEAR_IRQ(pio_1, 0);                     // Release the cycle SM - stream already buffered.

    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2093,                     // T3 wait 1 gpio CLK (pulled at wait-exit).
                 0x2013);                    // T3 wait 0 gpio CLK.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa342,                     // nop [3] - deassert delay (/WR rise ~T3fall+40).
                 (0x0000 + offsetCycle + CYCLE_END));
#else
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                     // T1 wait   0 gpio, 35
                 0xfc0b);                    // set pins, 11 /MREQ=0 side 3 /RD=1,/WR=1

    WAIT_IRQ_SET(pio_0, 1);                  // Wait until data SM is ready.
    CLEAR_IRQ(pio_0, 1);                     // Enable data load.

    // Instructions to implement Write Physical.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2093,                     // T2 wait   1 gpio, 35
                 0x2013);                    // T2 wait   0 gpio, 35
    PUSH_INSTR32(pio_1, smCycle,
                 0xf40b,                     // set pins, 11 /MREQ=0 side 1 /WR=0
                 (0x0000 + offsetCycle + CYCLE_WAIT_EVAL));// jmp offset+8, wait state loop eval WAIT stage.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2093,                     // T3 wait   1 gpio, 35
                 0x2013);                    // T3 wait   0 gpio, 35
    // cycle_end is ready for the next cycle, and so for another address, within a few ns of /WR and /MREQ going high.
    // Z80CPU_writeTail: the address stays for 1 some 50 ns more, 2 half a clock (a clock longer), 3 as 1, and /WR goes
    // high some 15 ns before /MREQ.
    if (__builtin_expect(Z80CPU_writeTail != 0, 0))
    {
        if (Z80CPU_writeTail == 3)
            PUSH_INSTR_W32(pio_1, smCycle, 0xa342, 0xfc0b);
        PUSH_INSTR_W32(pio_1, smCycle, 0xa342, 0xfc0f);
        if (Z80CPU_writeTail != 2)
            PUSH_INSTR_W32(pio_1, smCycle, 0xa342, 0xa342);
        PUSH_INSTR_W32(pio_1, smCycle, (Z80CPU_writeTail == 2 ? 0x2093 : 0xa342), (0x0000 + offsetCycle + CYCLE_END));
    }
    else
        PUSH_INSTR_W32(pio_1, smCycle,
                     0xa342,                     // NOP [3]
                     (0x0000 + offsetCycle + CYCLE_END)); // jmp cycle end.
#endif

#ifdef INCLUDE_DBGSH
    // Boot trace: capture early physical memory writes.
    if (g_bootTraceActive)
    {
        uint32_t idx = g_bootTraceCount;
        if (idx < BOOT_TRACE_SIZE)
        {
            g_bootTrace[idx].addr = addr;
            g_bootTrace[idx].data = data;
            g_bootTrace[idx].flags = 0x02;  // Memory write
            g_bootTraceCount = idx + 1;
        }
        else
            g_bootTraceActive = false;
    }
#endif

    // Return success (no fail at moment).
    return (result);
}

// Method to perform a Physical read from an IO device. This method recreates the Z80 IO Read cycle
// using the PIO.
uint8_t __func_in_RAM(Z80CPU_readPhysicalIO)(t_Z80CPU *cpu, uint16_t addr)
{
    // Locals.
    uint32_t data;
    uint32_t irqs = save_and_disable_interrupts();     // Whole: an interrupt may use the bus too (NABU SCI's samples).

    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);  // Preload Fifo with address.

    WAIT_CYCLE_READY();  // Wait until state machine at start of sequence.
    CLEAR_IRQ(pio_0, 0);     // Enable address load.
    CLEAR_IRQ(pio_1, 0);     // Enable read state machine.

    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                        // T1 wait   0 gpio, 35
                 0x2093);                       // T2 wait   1 gpio, 35
    PUSH_INSTR32(pio_1, smCycle,
                 0xf807,                        // set    pins, 7  side 2 Set /IORQ low, /RD low
                 0x2013);                       // T2 wait   0 gpio, 35
#ifdef INCLUDE_DBGSH
    if (g_dbgForceIOWait)
    {
        // Force N extra T-states with /IORQ+/RD still low before sampling — diagnostic.
        for (uint8_t tw = 0; tw < g_dbgForceIOWait; tw++)
        {
            PUSH_INSTR_W32(pio_1, smCycle,
                         0x2093,                // wait 1 gpio, 35  (TW↑)
                         0x2013);               // wait 0 gpio, 35  (TW↓)
        }
        PUSH_INSTR32(pio_1, smCycle,
                     (0x0000 + offsetCycle + CYCLE_WAIT),// jmp offset+6, TW wait state loop.
                     (0x0000 + offsetCycle + CYCLE_DATA));// jmp T3 High/T3 Low, Sample data and disable signals.
    }
    else
#endif
    {
        PUSH_INSTR32(pio_1, smCycle,
                     (0x0000 + offsetCycle + CYCLE_WAIT),// jmp offset+6, TW wait state loop.
                     (0x0000 + offsetCycle + CYCLE_DATA));// jmp T3 High/T3 Low, Sample data and disable signals.
    }

    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);
    data = POP_FIFO(pio_1, smCycle);

    // BUSRQ/BUSACK State, INT, NMI? Inline single test for speed expanding if any IRQ is set.
    SERVICE_REQUESTS();

#ifdef INCLUDE_DBGSH
    // Boot trace: capture physical I/O reads.
    if (g_bootTraceActive)
    {
        uint32_t idx = g_bootTraceCount;
        if (idx < BOOT_TRACE_SIZE)
        {
            g_bootTrace[idx].addr = addr;
            g_bootTrace[idx].data = (uint8_t)data;
            g_bootTrace[idx].flags = 0x04;  // IO read (bit 2=IO)
            g_bootTraceCount = idx + 1;
        }
        else
            g_bootTraceActive = false;
    }
#endif

    restore_interrupts(irqs);

    // Return byte read from z80 bus.
    return ((uint8_t) data);
}

// Method to perform a Physical write to an IO device. This method recreates the Z80 IO Write cycle
// using the PIO.
bool __func_in_RAM(Z80CPU_writePhysicalIO)(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    // Locals.
    bool result = true;
    uint32_t irqs = save_and_disable_interrupts();     // Whole: an interrupt may use the bus too (NABU SCI's samples).

    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);            // Preload Fifo with address.
    PUSH_FIFO(pio_0, sm_data, 0x000000 | (data << 8) | 0x00FF);  // Load Fifo with data ready to be loaded.

    WAIT_CYCLE_READY();                                          // Wait until state machine at start of sequence.
    CLEAR_IRQ(pio_0, 0);                                         // Enable address load.
    CLEAR_IRQ(pio_1, 0);                                         // Enable read state machine.

    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                                         // T1  wait   0 gpio, 35
                 0x2093);                                        // T2  wait   1 gpio, 35

    WAIT_IRQ_SET(pio_0, 1);                                      // Wait until data SM is ready.
    CLEAR_IRQ(pio_0, 1);                                         // Enable data load.

    PUSH_INSTR32(pio_1, smCycle,
                 0xf407,                                         // set pins, 7 side 1 Set /IORQ low, /WR low
                 0x2013);                                        // T2  wait   0 gpio, 35

#ifdef INCLUDE_DBGSH
    if (g_dbgForceIOWait)
    {
        // Force N extra T-states with /IORQ+/WR still low — diagnostic.
        for (uint8_t tw = 0; tw < g_dbgForceIOWait; tw++)
        {
            PUSH_INSTR_W32(pio_1, smCycle,
                         0x2093,                                 // wait 1 gpio, 35  (TW↑)
                         0x2013);                                // wait 0 gpio, 35  (TW↓)
        }
        PUSH_INSTR_W32(pio_1, smCycle,
                     (0x0000 + offsetCycle + CYCLE_WAIT),                 // jmp offset+6, wait state loop to insert TW
                     0x2093);                                    // T3 wait   1 gpio, 35
        PUSH_INSTR_W32(pio_1, smCycle,
                     0x2013,                                     // T3 wait 0 gpio, 35  (final T↓)
                     (0x0000 + offsetCycle + CYCLE_END));               // jmp cleanup
    }
    else
#endif
    {
        PUSH_INSTR32(pio_1, smCycle,
                     (0x0000 + offsetCycle + CYCLE_WAIT),                 // jmp offset+6, wait state loop to insert TW
                     0x2093);                                    // T3 wait   1 gpio, 35
        PUSH_INSTR32(pio_1, smCycle,
                     0x2013,                                     // T3 wait   0 gpio, 35
                     (0x0000 + offsetCycle + CYCLE_END));        // jmp  Set /M1 high, /MREQ high, /RD high, /RFSH high
    }

    // BUSRQ/BUSACK State, INT, NMI? Inline single test for speed expanding if any IRQ is set.
    SERVICE_REQUESTS();

#ifdef INCLUDE_DBGSH
    // Boot trace: capture physical I/O writes.
    // Auto-stop after OUT (F8h), val — this is the PCW bootstrap exit.
    // For other machines this just stops trace after the first I/O write to F8h
    // which is harmless (trace buffer has captured the boot sequence by then).
    if (g_bootTraceActive)
    {
        uint32_t idx = g_bootTraceCount;
        if (idx < BOOT_TRACE_SIZE)
        {
            g_bootTrace[idx].addr = addr;
            g_bootTrace[idx].data = data;
            g_bootTrace[idx].flags = 0x06;  // IO write (bit 2=IO, bit 1=write)
            g_bootTraceCount = idx + 1;
            if ((addr & 0xFF) == 0xF8)
                g_bootTraceActive = false;
        }
        else
            g_bootTraceActive = false;
    }
#endif

    restore_interrupts(irqs);

    // Return success (no fail at moment).
    return (result);
}

// Method to wait a given number of T cycles. Used for pacing internal memory when the physical would normally have wait states.
bool __func_in_RAM(Z80CPU_waitPhysicalStates)(t_Z80CPU *cpu, uint32_t waitTStates)
{
    // Locals.
    bool result = true;

    CLEAR_IRQ(pio_2, 1);                     // Clear any previous count.
    PUSH_FIFO(pio_2, sm_wait, waitTStates);  // Load required number of wait states.
    WAIT_IRQ_SET(pio_2, 1);                  // Wait until number of wait states counted.

    // Return success (no fail at moment).
    return (result);
}

// Method to wait for a start of T-Cycle, generally deemed T1.
bool __func_in_RAM(Z80CPU_syncPhysical)(t_Z80CPU *cpu)
{
    // Locals.
    bool result = true;

    CLEAR_IRQ(pio_2, 2);                     // Clear any previous detection.
    WAIT_IRQ_SET(pio_2, 2);                  // Wait until rising edge of T1 detected.

    // Return success (no fail at moment).
    return (result);
}

// Method to wait for a start of T-Cycle, and then wait a set number of wait states.
bool __func_in_RAM(Z80CPU_syncPhysicalStates)(t_Z80CPU *cpu, uint32_t waitTStates)
{
    // Locals.
    bool result = true;

    CLEAR_IRQ(pio_2, 2);                     // Clear any previous detection.
    CLEAR_IRQ(pio_2, 1);                     // Clear any previous count.
    WAIT_IRQ_SET(pio_2, 2);                  // Wait until rising edge of T1 detected.
    PUSH_FIFO(pio_2, sm_wait, waitTStates);  // Load required number of wait states.
    WAIT_IRQ_SET(pio_2, 1);                  // Wait until number of wait states counted.

    // Return success (no fail at moment).
    return (result);
}

// Interrupt vector (IM0/IM2) fetch routine. This method produces a special M1 cycle using IORQ instead of MREQ
// and no RD signal to obtain a vector from the interrupting device. This vector is combined with the I register
// to build an ISR address.
uint8_t __func_in_RAM(Z80CPU_fetchPhysicalIntVectorIM02)(t_Z80CPU *cpu, uint16_t addr)
{
    // Locals.
    uint32_t data;

    //WAIT_IRQ_CLEAR(pio_1, 6);                            // If BUSRQ asserted, wait until it is cleared.

    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);                      // Preload Fifo with address.
    PUSH_FIFO(pio_0, sm_addr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);  // Pre-load refresh address.

    WAIT_CYCLE_READY();                  // Wait until state machine at start of sequence.
    CLEAR_IRQ(pio_0, 0);                     // Enable address load.
    CLEAR_IRQ(pio_1, 0);                     // Enable read state machine.

    PUSH_INSTR32(pio_1, smCycle,
                 0xfc0e,                     //  set pins, 14 side 3 /M1 low
                 0x2013);                    //  T1 wait   0 gpio, 35
    PUSH_INSTR32(pio_1, smCycle,
                 0x2093,                     //  T2 wait   1 gpio, 35
                 0x2013);                    //  T2 wait   0 gpio, 35
    PUSH_INSTR32(pio_1, smCycle,
                 0x2093,                     //  TW wait   1 gpio, 35
                 0x2013);                    //  TW wait   0 gpio, 35 
    PUSH_INSTR32(pio_1, smCycle,
                 0xfc06,                     //  set pins, 6 side 3 /M1 low /IORQ low
                 (0x0000 + offsetCycle + CYCLE_WAIT));// jmp offset+6, wait state loop to insert TW

    // Fetch vector.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2093,                     //  T3 wait   1 gpio, 35
                 0x4008);                    //  in pins, 8

    PUSH_INSTR_W32(pio_1, smCycle,
                 0xfc0f,                     // set pins, 15 /IORQ=1,/MREQ=1/RFSH=1/M1=1 side 3 /RD=1,/WR=1
                 (0x0000 + offsetCycle + CYCLE_REFRESH)); // jmp refresh

    // Wait for the data to arrive before changing to the Refresh address.
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);

    CLEAR_IRQ(pio_0, 0);                     // Enable refresh address load.

    // Retrieve opcode.
    data = POP_FIFO(pio_1, smCycle);

    // BUSRQ/BUSACK State, INT, NMI? Inline single test for speed expanding if any IRQ is set.
    SERVICE_REQUESTS();

#ifdef DEBUG_PIO
    debugf("Fetch IntVector %04x -> %02x\n", addr, (uint8_t) data);
#endif

    // Return opcode read from z80 bus.
    return ((uint8_t) data);
}

// Physical method to perform a Non Maskable Interrupt Ack. The cycle is very similar to a fetch but has
// an extra T-state internal delay.
// Method, although very similar to fetch is kept distinct to allow tuning and speed.
uint8_t __func_in_RAM(Z80CPU_fetchPhysicalNMIAck)(t_Z80CPU *cpu, uint16_t addr)
{
    // Locals.
    uint32_t data;

    // NB: Offset jumps are relative to the cycle_program.

    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);                      // Preload Fifo with address.
    PUSH_FIFO(pio_0, sm_addr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);  // pre-load refresh address.
    WAIT_CYCLE_READY();  // Wait until state machine at start of sequence.

    // Enable read state machine.
    CLEAR_IRQ(pio_1, 0);

    // Enable address load.
    CLEAR_IRQ(pio_0, 0);

    PUSH_INSTR32(pio_1, smCycle,
                 0xfc0e,                           // set pins, 14 side 3 Set /M1 low
                 0x2013);                          // T1 wait   0 gpio, 35

    PUSH_INSTR32(pio_1, smCycle,
                 0xf80a,                           // set pins, 10 Set /M1 low, /MREQ low, side 2 /RD low
                 (0x0000 + offsetCycle + CYCLE_WAIT));      // jmp offset+6, Adds T2 and TW if /WAIT asserted.

    PUSH_INSTR32(pio_1, smCycle,
                 0x2093,                           // T3 wait 1 gpio, 35
                 0x4008);                          // in pins, 8

    // Prepare Refresh cycle.
    PUSH_INSTR32(pio_1, smCycle,
                 0xa042,                           // NOP
                 (0x0000 + offsetCycle + CYCLE_REFRESH));     // jmp offset+14 - Refresh

    // Wait for the data to arrive before changing to the Refresh address.
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);

    CLEAR_IRQ(pio_0, 0);                           // Enable refresh address load.

    // Retrieve opcode during lull period.
    data = POP_FIFO(pio_1, smCycle);

    // Wait until state machine at start of sequence. This will add an extra T-State.
//    WAIT_CYCLE_READY();

    // Return opcode read from z80 bus.
    return ((uint8_t) data);
}

// Method, called as an optional function to an internal memory fetch, which will activate hardware to ensure
// any motherboard hosted DRAM is refreshed.
// This function can be attached to any Memory region or can be globally enabled (refreshEnabled = 1) for all
// virtual memory opcode fetches.
// Disable the BUSRQ PIO state machine and clear any pending IRQ6.
// Called by drivers for machines that don't use BUSRQ (e.g. PCW9512).
// Prevents spurious IRQ6 from electrical noise hanging WAIT_IRQ_CLEAR.
// Apply GPIO drive strength and slew rate from JSON config.
// Called after Z80CPU_configFromJSON has parsed the settings into the cpu struct.
// Helper: apply pull resistor setting to a GPIO.
static void applyPull(uint gpio, uint8_t pull)
{
    if (pull == 1)      { gpio_pull_up(gpio); }
    else if (pull == 2) { gpio_pull_down(gpio); }
    else                { gpio_disable_pulls(gpio); }
}

// Method to set the default GPIO pin configuration and override it with JSON config
// if provided.
void Z80CPU_applyGpioConfig(t_Z80CPU *cpu)
{
    static const enum gpio_drive_strength driveMap[] = {
        GPIO_DRIVE_STRENGTH_2MA, GPIO_DRIVE_STRENGTH_4MA,
        GPIO_DRIVE_STRENGTH_8MA, GPIO_DRIVE_STRENGTH_12MA
    };
    static const char *driveNames[] = { "2mA", "4mA", "8mA", "12mA" };
    static const char *pullNames[]  = { "float", "up", "down" };

    debugf("GPIO config: addr=%s/%s/%s/%s data=%s/%s/%s/%s ctrl=%s/%s/%s/%s\r\n",
           driveNames[cpu->addrDrive & 3], cpu->addrSlew ? "fast" : "slow",
           cpu->addrSchmitt ? "schmitt" : "noschmitt", pullNames[cpu->addrPull % 3],
           driveNames[cpu->dataDrive & 3], cpu->dataSlew ? "fast" : "slow",
           cpu->dataSchmitt ? "schmitt" : "noschmitt", pullNames[cpu->dataPull % 3],
           driveNames[cpu->ctrlDrive & 3], cpu->ctrlSlew ? "fast" : "slow",
           cpu->ctrlSchmitt ? "schmitt" : "noschmitt", pullNames[cpu->ctrlPull % 3]);

    for (uint i = Z80_PIN_ADDR_0; i <= Z80_PIN_ADDR_15; i++)
    {
        gpio_set_drive_strength(i, driveMap[cpu->addrDrive & 3]);
        gpio_set_slew_rate(i, cpu->addrSlew ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
        gpio_set_input_hysteresis_enabled(i, cpu->addrSchmitt ? true : false);
        applyPull(i, cpu->addrPull);
    }
    for (uint i = Z80_PIN_DATA_0; i <= Z80_PIN_DATA_7; i++)
    {
        gpio_set_drive_strength(i, driveMap[cpu->dataDrive & 3]);
        gpio_set_slew_rate(i, cpu->dataSlew ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
        gpio_set_input_hysteresis_enabled(i, cpu->dataSchmitt ? true : false);
        applyPull(i, cpu->dataPull);
    }
    for (uint i = Z80_PIN_RD; i <= Z80_PIN_IORQ; i++)
    {
        gpio_set_drive_strength(i, driveMap[cpu->ctrlDrive & 3]);
        gpio_set_slew_rate(i, cpu->ctrlSlew ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
        gpio_set_input_hysteresis_enabled(i, cpu->ctrlSchmitt ? true : false);
        applyPull(i, cpu->ctrlPull);
    }

    // Apply per-pin overrides (override group defaults for specific pins).
    for (uint8_t idx = 0; idx < cpu->pinOverrideCount; idx++)
    {
        uint8_t gpio = cpu->pinOverride[idx].gpio;
        if (gpio > Z80_PIN_RESET) continue;  // Allow up to GPIO 38 (/RESET)

        if (cpu->pinOverride[idx].drive <= 3)
            gpio_set_drive_strength(gpio, driveMap[cpu->pinOverride[idx].drive]);
        if (cpu->pinOverride[idx].slew <= 1)
            gpio_set_slew_rate(gpio, cpu->pinOverride[idx].slew ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
        if (cpu->pinOverride[idx].schmitt <= 1)
            gpio_set_input_hysteresis_enabled(gpio, cpu->pinOverride[idx].schmitt ? true : false);
        if (cpu->pinOverride[idx].pull <= 2)
            applyPull(gpio, cpu->pinOverride[idx].pull);
    }
}

// Method to disable the BUSRQ logic. Not normally required but can be enabled from a driver.
// Assert or release /BUSACK on behalf of a virtual bus-master device.
// /BUSACK (GPIO26) is function-selected to PIO1 and driven by the z80_busrq SM, so it cannot be driven
// with gpio_put() — doing so would hand the pin to SIO and the busrq SM could never acknowledge a real
// host /BUSRQ.  pio_sm_set_pins_with_mask() is the same call init_pio uses to park the pin high: it
// temporarily repoints the SM's SET group, execs one `set pins`, and restores PINCTRL.  It does not
// disturb OSR/X/Y and works while the SM is parked at `wait 0 pin 0`.
void __func_in_RAM(Z80CPU_setBusAck)(bool assert)
{
    // Never fight the busrq SM: if a real host /BUSRQ is active it owns the pin.
    if ((pio_1->irq & (1u << 6)) != 0)
        return;

    pio_sm_set_pins_with_mask(pio_1, sm_busrq,
                              assert ? 0 : (1u << Z80_PIN_BUSACK),
                              (1u << Z80_PIN_BUSACK));
}

// True while the busrq SM is signalling an active host /BUSRQ.
bool __func_in_RAM(Z80CPU_hostBusRequested)(void)
{
    return ((pio_1->irq & (1u << 6)) != 0);
}

void Z80CPU_disableBusrq(void)
{
    pio_sm_set_enabled(pio_1, sm_busrq, false);
    CLEAR_IRQ(pio_1, 6);
}

// Method to refresh DRAM using a shortened 2 T-State cycle.
uint8_t __func_in_RAM(Z80CPU_refreshDRAM)(void *context, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint16_t r_reg = 0;
    t_Z80CPU *cpu = (t_Z80CPU *) context;

    // The refresh address is a combination of the I register and the R register.
    r_reg = ((uint8_t)cpu->_Z80.i << 8) | (uint8_t)cpu->_Z80.r;

    // Only need to place the refresh address on the bus, we are not performing T1/T2 M1 cycle.
    PUSH_FIFO(pio_0, sm_addr, (((uint16_t) r_reg) << 16) | 0xFFFF);        // Pre-load refresh address.
 
    // Wait until the previous cycle completes before commencing new cycle.
    WAIT_CYCLE_READY();

    // Push initial instructions to setup pin inactive state then execute the Refresh T3/T4 cycles.
    PUSH_INSTR32(pio_1,
                 smCycle,
                 0xa042,                       // nop
                 (0x0000 + offsetCycle + CYCLE_REFRESH)); // jmp offset+14, execute refresh T3/T4.

    // Enable refresh address load.
    CLEAR_IRQ(pio_0, 0);

    // Enable smcycle state machine.
    CLEAR_IRQ(pio_1, 0);

    // refreshRow already incremented above (post-increment in PUSH_FIFO line).

    return (0);
}

// An M1 cycle as Z80CPU_fetchPhysicalMem's, with another end than cycle_refresh, which lets go of /MREQ and /RFSH
// within a few ns (a Z80 holds /RFSH for half a clock more):
//   1 /RFSH held for some 50 ns, no longer cycle   2 for half a clock (a clock longer)
//   3 as 2, and /RFSH low only some 25 ns after /MREQ has gone high at T3   4 /RFSH, but no /MREQ: no refresh
uint8_t __func_in_RAM(Z80CPU_fetchTailed)(t_Z80CPU *cpu, uint16_t addr, uint8_t tail)
{
    const uint32_t end = 0x0000 + offsetCycle + CYCLE_END;
    uint8_t        data;

    PUSH_FIFO(pio_0, sm_addr, (addr << 16) | 0xFFFF);
    PUSH_FIFO(pio_0, sm_addr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);
    WAIT_CYCLE_READY();
    CLEAR_IRQ(pio_1, 0);
    CLEAR_IRQ(pio_0, 0);
    PUSH_INSTR32(pio_1, smCycle, 0xfc0e, 0x2013);                        // /M1 low; T1 low.
    PUSH_INSTR32(pio_1, smCycle, 0xf80a, (0x0000 + offsetCycle + CYCLE_WAIT));
    PUSH_INSTR32(pio_1, smCycle, 0x2093, 0x4008);                        // T3 high, the opcode.
    if (tail == 3)
        PUSH_INSTR_W32(pio_1, smCycle, 0xfc0f, 0xa342);                  // All high; nop [3].
    PUSH_INSTR_W32(pio_1, smCycle, 0xfc0d, 0x2013);                      // /RFSH low; T3 low.
    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);
    CLEAR_IRQ(pio_0, 0);                                                 // The refresh address.
    data = (uint8_t)POP_FIFO(pio_1, smCycle);
    PUSH_INSTR_W32(pio_1, smCycle, (tail == 4 ? 0xa042 : 0xfc09), 0x2093); // /MREQ low; T4 high.
    PUSH_INSTR_W32(pio_1, smCycle, 0x2013, 0xfc0d);                      // T4 low; /MREQ high.
    if (tail == 1)
    {
        PUSH_INSTR_W32(pio_1, smCycle, 0xa342, 0xa342);
        PUSH_INSTR_W32(pio_1, smCycle, 0xa342, end);
    }
    else if (tail == 4)
    {
        PUSH_INSTR_W32(pio_1, smCycle, 0xa042, end);
    }
    else
    {
        PUSH_INSTR_W32(pio_1, smCycle, 0x2093, end);                     // Clock high.
    }
    return data;
}

// As Z80CPU_refreshDRAM, but /RFSH stays low for half a clock after /MREQ has gone high, as on a Z80 (cycle_refresh lets go
// of both within a few ns). The whole cycle is in the FIFO before it starts.
void __func_in_RAM(Z80CPU_refreshHeld)(t_Z80CPU *cpu)
{
    PUSH_FIFO(pio_0, sm_addr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);
    WAIT_CYCLE_READY();
    PUSH_INSTR32(pio_1, smCycle, 0xfc0d, 0x2013);                        // /RFSH low; T3 low.
    PUSH_INSTR32(pio_1, smCycle, 0xfc09, 0x2093);                        // /MREQ low; T4 high.
    PUSH_INSTR32(pio_1, smCycle, 0x2013, 0xfc0d);                        // T4 low; /MREQ high.
    PUSH_INSTR32(pio_1, smCycle, 0x2093, (0x0000 + offsetCycle + CYCLE_END));  // Clock high; /RFSH high.
    CLEAR_IRQ(pio_0, 0);
    CLEAR_IRQ(pio_1, 0);
}
#endif  // !BUILD_SIM

// Available SDK calls.
//
// static uint pio_get_gpio_base (PIO pio)
//     Return the base GPIO base for the PIO instance.
// static int pio_sm_set_config (PIO pio, uint sm, const pio_sm_config *config)
//     Apply a state machine configuration to a state machine.
// static uint pio_get_index (PIO pio)
//     Return the instance number of a PIO instance.
// static uint pio_get_funcsel (PIO pio)
//     Return the funcsel number of a PIO instance.
// static PIO pio_get_instance (uint instance)
//     Convert PIO instance to hardware instance.
// static void pio_gpio_init (PIO pio, uint pin)
//     Setup the function select for a GPIO to use output from the given PIO instance.
// static uint pio_get_dreq (PIO pio, uint sm, bool is_tx)
//     Return the DREQ to use for pacing transfers to/from a particular state machine FIFO.
// int pio_set_gpio_base (PIO pio, uint gpio_base)
//     Set the base GPIO base for the PIO instance.
// bool pio_can_add_program (PIO pio, const pio_program_t *program)
//     Determine whether the given program can (at the time of the call) be loaded onto the PIO instance.
// bool pio_can_add_program_at_offset (PIO pio, const pio_program_t *program, uint offset)
//     Determine whether the given program can (at the time of the call) be loaded onto the PIO instance startingparticular location.
// int pio_add_program (PIO pio, const pio_program_t *program)
//     Attempt to load the program.
// int pio_add_program_at_offset (PIO pio, const pio_program_t *program, uint offset)
//     Attempt to load the program at the specified instruction memory offset.
// void pio_remove_program (PIO pio, const pio_program_t *program, uint loaded_offset)
//     Remove a program from a PIO instance’s instruction memory.
// void pio_clear_instruction_memory (PIO pio)
//     Clears all of a PIO instance’s instruction memory.
// static void pio_sm_set_enabled (PIO pio, uint sm, bool enabled)
//     Enable or disable a PIO state machine.
// static void pio_set_sm_mask_enabled (PIO pio, uint32_t mask, bool enabled)
//     Enable or disable multiple PIO state machines.
// static void pio_sm_restart (PIO pio, uint sm)
//     Restart a state machine with a known state.
// static void pio_restart_sm_mask (PIO pio, uint32_t mask)
//     Restart multiple state machine with a known state.
// static void pio_sm_clkdiv_restart (PIO pio, uint sm)
//     Restart a state machine’s clock divider from a phase of 0.
// static void pio_clkdiv_restart_sm_mask (PIO pio, uint32_t mask)
//     Restart multiple state machines' clock dividers from a phase of 0.
// static void pio_enable_sm_mask_in_sync (PIO pio, uint32_t mask)
//     Enable multiple PIO state machines synchronizing their clock dividers.
// static void pio_set_irq0_source_enabled (PIO pio, pio_interrupt_source_t source, bool enabled)
//     Enable/Disable a single source on a PIO’s IRQ 0.
// static void pio_set_irq1_source_enabled (PIO pio, pio_interrupt_source_t source, bool enabled)
//     Enable/Disable a single source on a PIO’s IRQ 1.
// static void pio_set_irq0_source_mask_enabled (PIO pio, uint32_t source_mask, bool enabled)
//     Enable/Disable multiple sources on a PIO’s IRQ 0.
// static void pio_set_irq1_source_mask_enabled (PIO pio, uint32_t source_mask, bool enabled)
//     Enable/Disable multiple sources on a PIO’s IRQ 1.
// static void pio_set_irqn_source_enabled (PIO pio, uint irq_index, pio_interrupt_source_t source, bool enabled)
//     Enable/Disable a single source on a PIO’s specified (0/1) IRQ index.
// static void pio_set_irqn_source_mask_enabled (PIO pio, uint irq_index, uint32_t source_mask, bool enabled)
//     Enable/Disable multiple sources on a PIO’s specified (0/1) IRQ index.
// static bool pio_interrupt_get (PIO pio, uint pio_interrupt_num)
//     Determine if a particular PIO interrupt is set.
// static void pio_interrupt_clear (PIO pio, uint pio_interrupt_num)
//     Clear a particular PIO interrupt.
// static uint8_t pio_sm_get_pc (PIO pio, uint sm)
//     Return the current program counter for a state machine.
// static void pio_sm_exec (PIO pio, uint sm, uint instr)
//     Immediately execute an instruction on a state machine.
// static bool pio_sm_is_exec_stalled (PIO pio, uint sm)
//     Determine if an instruction set by pio_sm_exec() is stalled executing.
// static void pio_sm_exec_wait_blocking (PIO pio, uint sm, uint instr)
//     Immediately execute an instruction on a state machine and wait for it to complete.
// static void pio_sm_set_wrap (PIO pio, uint sm, uint wrap_target, uint wrap)
//     Set the current wrap configuration for a state machine.
// static void pio_sm_set_out_pins (PIO pio, uint sm, uint out_base, uint out_count)
//     Set the current 'out' pins for a state machine.
// static void pio_sm_set_set_pins (PIO pio, uint sm, uint set_base, uint set_count)
//     Set the current 'set' pins for a state machine.
// static void pio_sm_set_in_pins (PIO pio, uint sm, uint in_base)
//     Set the current 'in' pins for a state machine.
// static void pio_sm_set_sideset_pins (PIO pio, uint sm, uint sideset_base)
//     Set the current 'sideset' pins for a state machine.
// static void pio_sm_set_jmp_pin (PIO pio, uint sm, uint pin)
//     Set the 'jmp' pin for a state machine.
// static void pio_sm_put (PIO pio, uint sm, uint32_t data)
//     Write a word of data to a state machine’s TX FIFO.
// static uint32_t pio_sm_get (PIO pio, uint sm)
//     Read a word of data from a state machine’s RX FIFO.
// static bool pio_sm_is_rx_fifo_full (PIO pio, uint sm)
//     Determine if a state machine’s RX FIFO is full.
// static bool pio_sm_is_rx_fifo_empty (PIO pio, uint sm)
//     Determine if a state machine’s RX FIFO is empty.
// static uint pio_sm_get_rx_fifo_level (PIO pio, uint sm)
//     Return the number of elements currently in a state machine’s RX FIFO.
// static bool pio_sm_is_tx_fifo_full (PIO pio, uint sm)
//     Determine if a state machine’s TX FIFO is full.
// static bool pio_sm_is_tx_fifo_empty (PIO pio, uint sm)
//     Determine if a state machine’s TX FIFO is empty.
// static uint pio_sm_get_tx_fifo_level (PIO pio, uint sm)
//     Return the number of elements currently in a state machine’s TX FIFO.
// static void pio_sm_put_blocking (PIO pio, uint sm, uint32_t data)
//     Write a word of data to a state machine’s TX FIFO, blocking if the FIFO is full.
// static uint32_t pio_sm_get_blocking (PIO pio, uint sm)
//     Read a word of data from a state machine’s RX FIFO, blocking if the FIFO is empty.
// void pio_sm_drain_tx_fifo (PIO pio, uint sm)
//     Empty out a state machine’s TX FIFO.
// static void pio_sm_set_clkdiv_int_frac (PIO pio, uint sm, uint16_t div_int, uint8_t div_frac)
//     set the current clock divider for a state machine using a 16:8 fraction
// static void pio_sm_set_clkdiv (PIO pio, uint sm, float div)
//     set the current clock divider for a state machine
// static void pio_sm_clear_fifos (PIO pio, uint sm)
//     Clear a state machine’s TX and RX FIFOs.
// void pio_sm_set_pins (PIO pio, uint sm, uint32_t pin_values)
//     Use a state machine to set a value on all pins for the PIO instance.
// void pio_sm_set_pins_with_mask (PIO pio, uint sm, uint32_t pin_values, uint32_t pin_mask)
//     Use a state machine to set a value on multiple pins for the PIO instance.
// void pio_sm_set_pindirs_with_mask (PIO pio, uint sm, uint32_t pin_dirs, uint32_t pin_mask)
//     Use a state machine to set the pin directions for multiple pins for the PIO instance.
// int pio_sm_set_consecutive_pindirs (PIO pio, uint sm, uint pins_base, uint pin_count, bool is_out)
//     Use a state machine to set the same pin direction for multiple consecutive pins for the PIO instance.
// void pio_sm_claim (PIO pio, uint sm)
//     Mark a state machine as used.
// void pio_claim_sm_mask (PIO pio, uint sm_mask)
//     Mark multiple state machines as used.
// void pio_sm_unclaim (PIO pio, uint sm)
//     Mark a state machine as no longer used.
// int pio_claim_unused_sm (PIO pio, bool required)
//     Claim a free state machine on a PIO instance.
// bool pio_sm_is_claimed (PIO pio, uint sm)
//     Determine if a PIO state machine is claimed.
// bool pio_claim_free_sm_and_add_program (const pio_program_t *program, PIO *pio, uint *sm, uint *offset)
//     Finds a PIO and statemachine and adds a program into PIO memory.
// bool pio_claim_free_sm_and_add_program_for_gpio_range (const pio_program_t *program, PIO *pio, uint *sm, uint *offset,
// uint gpio_base, uint gpio_count, bool set_gpio_base)
//     Finds a PIO and statemachine and adds a program into PIO memory.
// void pio_remove_program_and_unclaim_sm (const pio_program_t *program, PIO pio, uint sm, uint offset)
//     Removes a program from PIO memory and unclaims the state machine.
// static int pio_get_irq_num (PIO pio, uint irqn)
//     Return an IRQ for a PIO hardware instance.
// static pio_interrupt_source_t pio_get_tx_fifo_not_full_interrupt_source (uint sm)
//     Return the interrupt source for a state machines TX FIFO not full interrupt.
// static pio_interrupt_source_t pio_get_rx_fifo_not_empty_interrupt_source (uint sm)
//     Return the interrupt source for a state machines RX FIFO not empty interrupt.
