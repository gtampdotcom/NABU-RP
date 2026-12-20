/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            main.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     A Basic vanilla MOS 6502
//                  This file contains the logic, through instantiation of structs, to implement a 6502
//                  processor via a mix of software emulation and hardware actuation, to control the
//                  tzpuPico hardware which in turn replaces a physical 6502 in any host.
//                  This module implements a BASIC 6502 with no additions, RAM, ROM, I/O devices, in fact
//                  just if the tzpuPico is plugged into a host running this software, the host should
//                  be the same as if a physical 6502 was socketed within it.
//
//                  NB: The Heap is stored in PSRAM of which there is 8MB. Variables allocated on the
//                  stack use RP2350 core memory which is limited to 520K.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         July 2025 v1.0 - Initial write of the basic 6502 module.
//                  Aug  2026 v1.9 - Brought onto the picoZ80 support layer: hardware watchdog and
//                                   boot-stage tracking, flash-stored clock/voltage configuration,
//                                   host clock measurement, ESP32 handshake and SPI resync, the
//                                   inter-core service loop and the reverse-command channel.
//
// Notes:           See Makefile to enable/disable conditional components
//
//                  Boot ordering differs deliberately from BaseZ80. The Z80 personas keep their
//                  machine configuration in flash, so Core 1 reads it itself and can be launched
//                  before the ESP32 link is up. The 6502 has no flash config store yet — config.json
//                  is fetched live from the ESP32 SD card on every boot — so the FSPI/ESP link,
//                  the JSON parse, the CPU-variant selection and the bus buffers must all be brought
//                  up on Core 0 BEFORE Core 1 is launched. Everything else follows the Z80 pattern.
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
#include "pico/bootrom.h"
#include "hardware/vreg.h"
#include "hardware/pwm.h"
#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "hardware/pll.h"
#include "hardware/timer.h"
#include "hardware/sync.h"
#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "hardware/regs/powman.h"
#include "hardware/structs/scb.h"  // scb_hw — portable across toolchains; CMSIS SCB is gated out by ARM toolchain v14.
#include "hardware/regs/m33.h"     // M33_SHCSR_*_BITS fault-enable masks.
#include <RP2350.h>
#include "cJSON.h"
#include "M6502.h"
#include "M6502CPU.h"
#include "devices.h"
#ifdef INCLUDE_ACORN_DRIVERS
#include "drivers/Acorn/BBCCMT.h"
#include "drivers/Acorn/BBCFDC.h"   // CHGD floppy image changes.
#include "drivers/Acorn/BBCSCSI.h"  // CHGH Winchester image changes, HDDM deck mode.
#include "drivers/Acorn/BBCPrinter.h" // PRNM printer mode, PRNF end the job.
#include "drivers/Acorn/BBCTeletext.h" // CHGT teletext channel sources.
#include "drivers/Acorn/BBCModelB.h"   // CMW/CMD/CMR/CMC/CMI/CME: the web GUI's Master CMOS page.
#endif
#ifdef INCLUDE_APPLE_DRIVERS
#include "drivers/Apple/AppleACI.h"
#endif
#include "M6502.pio.h"  // Generated from M6502.pio during the build — supplies the M6502_PIN_* map.
#include "FSPI.h"
#include "ESP.h"
#include "rp2350.h"
#include "flash_ram.h"
#include "usb_bridge.h"
#include <unistd.h>  // sbrk() for the pre-alloc heap check in processJSONConfig (config-apply store).
#include "psram.h"
#include "intercore.h"
#ifdef INCLUDE_DBGSH
#include "dbgsh.h"
#endif

// Debug options.
//#define TEST_GPIO                            1         // Flag to enable testing of the GPIO, when not socketed in a host motherboard.

// ---------------------------------------------------------------------------
// Boot progress tracker — uses watchdog scratch registers which survive
// ALL resets except POR (unlike SRAM which is wiped by watchdog reset).
// Mirrors the BaseZ80 implementation so the two products' banners read alike.
// ---------------------------------------------------------------------------
#define BOOTP_MAGIC       0xB00710BE
#define BOOTP_SCR_MAGIC   5            // watchdog_hw->scratch[5] = magic
#define BOOTP_SCR_STAGE   6            // watchdog_hw->scratch[6] = last stage reached
#define BOOTP_SCR_RSTCAUS 7            // watchdog_hw->scratch[7] = reset cause
// scratch[0..3]: boot attempt history — each stores (attempt_count << 28) | (stage << 20) | (resetCause & 0xFFFFF).
// Shifts on each watchdog reset: [0]←[1]←[2]←[3]←current
#define BOOTP_SCR_HIST0   0
#define BOOTP_SCR_HIST1   1
#define BOOTP_SCR_HIST2   2
#define BOOTP_SCR_HIST3   3
#define BOOTP_SCR_SPIDIAG 4            // watchdog_hw->scratch[4] = SPI diagnostics (survives watchdog reset)
// SPIDIAG layout: [31:28]=F/D/R/S FD-load breadcrumb flags, [27:24]=last dequeued msgType,
// [23:18]=T1_to, [17:12]=T3_to, [11:6]=bad, [5:0]=ok. The F/D/R/S flags are cleared on every
// intercore dequeue and set as an FD_LOAD progresses, so a watchdog banner pins how far it got.
// The lower-24-bit counters are written by FSPI.c; the breadcrumbs and msgType are written here.
#define SPIDIAG_BC_F      0x80000000u   // entered the FD_LOAD block
#define SPIDIAG_BC_D      0x40000000u   // past the FD_LOAD debugf
#define SPIDIAG_BC_R      0x20000000u   // entering the readFloppyDiskFile retry loop
#define SPIDIAG_BC_S      0x10000000u   // about to issue the SPI-backed floppy read
#define SPIDIAG_BC_MASK   0xF0000000u   // all four breadcrumb flags

// Boot stage codes — written to scratch[6] at each init milestone.
enum
{
    BOOTP_START        = 0x01,
    BOOTP_CLK_SET      = 0x02,
    BOOTP_PSRAM_INIT   = 0x03,
    BOOTP_PSRAM_OK     = 0x04,
    BOOTP_STDIO_INIT   = 0x05,
    BOOTP_PIO_INIT     = 0x06,
    BOOTP_M6502_INIT   = 0x07,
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
    // 6502-specific configuration stages (Core 0 owns these — see the boot-ordering note above):
    BOOTP_CFG_READ     = 0x18,
    BOOTP_CFG_CPUMODEL = 0x19,
    BOOTP_CFG_BUFFERS  = 0x1A,
    BOOTP_CFG_DRIVERS  = 0x1B,
    // Sub-stages within processInterCoreCommands for fine-grained debugging:
    BOOTP_IC_DEQUEUE   = 0x20,
    BOOTP_IC_FD_LOAD   = 0x21,
    BOOTP_IC_QD_LOAD   = 0x22,
    BOOTP_IC_RF_LOAD   = 0x23,
    BOOTP_IC_FILE_LOAD = 0x24,
    BOOTP_IC_FILE_WRITE= 0x25,
    BOOTP_IC_RESPONSE  = 0x26,
    BOOTP_IC_DONE      = 0x27,
};
#define BOOTP_STAGE_MAX   BOOTP_IC_DONE

// Record the current boot stage in a watchdog scratch register.
static inline void bootStage(uint32_t stage)
{
    watchdog_hw->scratch[BOOTP_SCR_STAGE] = stage;
}

// Constants
#define xstr(s) str(s)
#define str(s) #s
#define ROMID_LICENSE "GPL"
#define ROMID_AUTHOR "Philip D Smart"
// The description names the driver family the way the Z80 builds do ("... (Acorn drivers, dbgsh)"): the web
// GUI reads it (%SK_PERSONA%) to offer only the machine drivers this build carries.
#if defined(TARGET_MODEL_BBC)
  #define ROMID_DRIVERS "Acorn drivers"
#elif defined(TARGET_MODEL_APPLE)
  #define ROMID_DRIVERS "Apple drivers"
#elif defined(TARGET_MODEL_OPEN)
  #define ROMID_DRIVERS "Open drivers"
#endif
#if defined(ROMID_DRIVERS) && defined(INCLUDE_DBGSH)
#define ROMID_DESCRIPTION "MOS6502 CPU Emulator (" ROMID_DRIVERS ", dbgsh)"
#elif defined(ROMID_DRIVERS)
#define ROMID_DESCRIPTION "MOS6502 CPU Emulator (" ROMID_DRIVERS ")"
#elif defined(INCLUDE_DBGSH)
#define ROMID_DESCRIPTION "MOS6502 CPU Emulator (dbgsh)"
#else
#define ROMID_DESCRIPTION "MOS6502 CPU Emulator"
#endif
#define ROMID_VERSION xstr(PROJECT_VER)
#define ROMID_VERSION_DATE PROJECT_DATE
#define ROMID_COPYRIGHT "(C) 2018-2026"
#define ROMID_START "ROMIDS="
#define ROMID_END "ROMIDE"
#define CONFIG_FILE "/config.json"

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

// Structure to hold and maintain the identification of the firmware. This struct needs to be within a
// programming frame (FW_FRAME_SIZE), if not, adjust so that compilation changes the location. The reason
// is the programming routines in usb_bridge.c expect to find the structure within the firmware binary but
// within a frame in order to extract the information and write it to the flash header.
// If you see 'unknown' in the flash header fields then this is the root cause.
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

// Address of the flash RAM to access contents.
uint8_t *FLASH_CONTENTS = (uint8_t *) (HW_FLASHADDR_START);

// Flash RAM. Overlay the configuration structures to enable access to elements.
static t_FlashConfigHeader *flashConfigHeader = (t_FlashConfigHeader *) (FLASH_START_CONFIG_ADDR);
static t_FlashPartitionHeader *flashPart = (t_FlashPartitionHeader *) (FLASH_START_PARTITION_TABLE_ADDR);
static t_FlashAppConfigHeader *flashAppConfigHeader;

static t_M6502CPU *m6502CPU = NULL;
size_t psramSize;  // Global — used by ESP.c for the INF payload (same contract as BaseZ80/main.c).

// Max number of pending timed writes (e.g., number of unique files/disks).
#define MAX_PENDING_WRITES 4

// Struct for pending timed writes.
typedef struct
{
    char filename[MAX_IC_FILENAME_LEN];
    uint8_t *buffer;
    uint32_t size;
    int diskNo;
    absolute_time_t time;
    uint32_t timeout;  // In ms
} t_pendingWrites;

// Array for pending writes, static so as to use fast RAM.
static t_pendingWrites pendingWrites[MAX_PENDING_WRITES];
static int numWritesPending = 0;

// Struct for double-value pair
typedef struct
{
    double constant;          // Voltage * 100 to compare against
    enum vreg_voltage value;  // Value to return on match
} t_doubleValuePair;

// Lookup table for core voltages.
static const t_doubleValuePair voltageMap[] = {
    {0.85, VREG_VOLTAGE_0_85},  ///< 0.85 V
    {0.90, VREG_VOLTAGE_0_90},  ///< 0.90 V
    {0.95, VREG_VOLTAGE_0_95},  ///< 0.95 V
    {1.00, VREG_VOLTAGE_1_00},  ///< 1.00 V
    {1.05, VREG_VOLTAGE_1_05},  ///< 1.05 V
    {1.10, VREG_VOLTAGE_1_10},  ///< 1.10 V
    {1.15, VREG_VOLTAGE_1_15},  ///< 1.15 V
    {1.20, VREG_VOLTAGE_1_20},  ///< 1.20 V
    {1.25, VREG_VOLTAGE_1_25},  ///< 1.25 V
    {1.30, VREG_VOLTAGE_1_30},  ///< 1.30 V
    // Overclocking levels, matching the picoZ80. The SDK gates these behind vreg_disable_voltage_limit(),
    // which main() already calls at boot. 330MHz needs ~1.35V+ (1.30V hangs); 1.5V gives full headroom.
    {1.35, VREG_VOLTAGE_1_35},  ///< 1.35 V (overclocking)
    {1.40, VREG_VOLTAGE_1_40},  ///< 1.40 V (overclocking)
    {1.50, VREG_VOLTAGE_1_50},  ///< 1.50 V (overclocking)
};
static const size_t voltageMapSize = sizeof(voltageMap) / sizeof(voltageMap[0]);

// Which flash partition's configuration to use.
//
// The partition table is blank on a freshly flashed board, and in the simulator, where the flash
// image is never built (the 6502 reads config.json from the card instead). activeApp is then 0 or
// garbage - which would index the app-config array at -1, and select no persona at all because
// there is no "6502"[0] machine definition. Fall back to partition 1, the first real app slot,
// rather than silently coming up unconfigured.
static uint8_t activePartition(void)
{
    uint8_t app = flashPart->activeApp;

    if (app < 1 || app >= FLASH_APP_MAX_INSTANCES)
    {
        return (1);
    }
    return (app);
}

// Simple method to calculate a 32bit addition checksum for validating images.
uint32_t calcCheckSum(uint32_t addr, uint32_t size)
{
    uint32_t chksum = 0;

    for (uint32_t idx = 0; idx < size; idx++)
    {
        chksum += FLASH_CONTENTS[addr + idx];
    }

    return chksum;
}

// ESP_readFile streaming callback. The signature is fixed by ESP.h — filepos is the offset of
// this chunk within the file, which removes the need for a running counter.
void readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
{
    int addr = filepos;

    for (int idx = 0; idx < len; idx++, addr++)
    {
        if (addr % 32 == 0)
        {
            debugf("\r\n%04x: ", addr);
        }
        debugf("%02x ", buf[idx]);
    }
}

// Simple method to output the current partition table information.
void printVersionInfo(void)
{
    debugf("MOS 6502 CPU Ready %s\r\n", romID.version);
    debugf("  configured   = %s\r\n", flashPart->configured == FLASH_APP_CONFIGURED_FLAG ? "yes" : "no");
    debugf("  flash size   = %0lx\r\n", PICO_FLASH_SIZE_BYTES);
    debugf("  psram size   = %0lx\r\n", psramSize);
    debugf("  cpu freq     = %dKHz\r\n", frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS));
    debugf("  activeApp    = %d (using partition %d)\r\n", flashPart->activeApp, activePartition());
    // The per-partition instance table (addr/size/chksum/signature/rom metadata) is off by default -
    // it is available in the web GUI and from the bootloader, so it just clutters the boot log here.
    // Define SHOW_PARTITION_TABLE to restore it.
    #ifdef SHOW_PARTITION_TABLE
    uint32_t chksum = 0;
    for (int idx = 0; idx < FLASH_APP_MAX_INSTANCES; idx++)
    {
        // Skip uninitialised partition table entries.
        if (flashPart->config[idx].addr < 0x10000000 || flashPart->config[idx].addr > 0x10FFFFFF)
            continue;

        chksum = calcCheckSum(flashPart->config[idx].addr - HW_FLASHADDR_START, flashPart->config[idx].size);
        debugf("   Instance[%d]:\r\n", idx);
        debugf("      addr        = %0lx\r\n", flashPart->config[idx].addr);
        debugf("      size        = %0lx/%0lx\r\n", flashPart->config[idx].size,
               (idx == FLASH_APP_BOOTLOADER ? FLASH_APP_BOOTLOADER_SIZE : FLASH_APP_SIZE));
        debugf("      chksum      = %0lx/%0lx\r\n", flashPart->config[idx].chksum, chksum);
        debugf("      signature   = %02x%02x%02x%02x\r\n",
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 0],
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 1],
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 2],
               FLASH_CONTENTS[flashPart->config[idx].addr - HW_FLASHADDR_START + FLASH_APP_SIG_POS + 3]);

        // Application?
        if (idx != FLASH_APP_BOOTLOADER)
        {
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
    #endif  // SHOW_PARTITION_TABLE
}

// Debug method for dumping out the internal or external memory contents.
// When dumping large amounts of data, pollUSBtoUART() must be called regularly, otherwise once the
// debugf buffer is full all subsequent additions are discarded.
// physical: true = read through the 6502 socket, false = read the PSRAM emulation RAM.
void dumpMemory(bool physical, uint32_t baseAddr, uint32_t len)
{
    // Suspend Core 1 while reading physical memory — both cores driving the bus would collide.
    if (physical)
    {
        m6502CPU->hold = true;
        for (int holdTimeoutMs = 3000; !m6502CPU->holdAck && holdTimeoutMs > 0; holdTimeoutMs--)
        {
            sleep_ms(1);
            if ((holdTimeoutMs % 1000) == 0)
                watchdog_update();
        }
    }

    debugf("Dumping%s memory %08lx:%08lx:", (physical ? " physical" : ""), baseAddr, baseAddr + len);
    for (uint32_t addr = baseAddr; addr <= baseAddr + len; addr++)
    {
        if ((addr) % 32 == 0)
        {
            for (uint32_t idx2 = (addr >= 32 ? addr - 32 : 0); idx2 < addr; idx2++)
            {
                uint8_t memChr = (physical ? M6502CPU_readPhysicalMem(m6502CPU, idx2) : m6502CPU->_PSRAM->RAM[idx2]);
                debugf("%c", memChr < 32 || memChr > 126 ? ' ' : memChr);
            }
            if (addr < baseAddr + len)
                debugf("\r\n%04lx ", addr);
        }
        if (addr < baseAddr + len)
        {
            uint8_t memChr = (physical ? M6502CPU_readPhysicalMem(m6502CPU, addr) : m6502CPU->_PSRAM->RAM[addr]);
            debugf("%02x ", memChr);
        }
        for (int flush = 0; flush < 100; flush++)
            pollUSBtoUART();
    }
    debugf("\r\n");

    if (physical)
    {
        m6502CPU->hold = false;
    }
}

// Method to configure core parameters according to the JSON parameter values.
// The rp2350->core array in the JSON config file is used.
//
// NB: this applies the values immediately. The clock and voltage were already brought up from the
// flash-stored configuration before PSRAM init, so this only takes effect when config.json asks for
// something different to what is stored.
void configCoreFromJSON(cJSON *coreObj)
{
    // Extract fields
    cJSON *voltage = cJSON_GetObjectItem(coreObj, "voltage");
    // Clock: the web GUI writes "cpufreq" in Hz (e.g. 330000000); older/hand-written configs used
    // "frequency" in KHz (e.g. 150000). Accept either — preferring cpufreq — so the GUI's value is
    // honoured. (This mismatch was the "config not processed" bug: the parser only knew 'frequency'.)
    cJSON *cpufreq   = cJSON_GetObjectItem(coreObj, "cpufreq");
    cJSON *frequency = cJSON_GetObjectItem(coreObj, "frequency");

    // Validate fields
    if (cJSON_IsNull(voltage) || !cJSON_IsNumber(voltage))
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
                vreg_set_voltage(voltageMap[i].value);
                debugf("Setting voltage (%zu) to %f -> %d\r\n", i, voltage->valuedouble, voltageMap[i].value);
                sleep_ms(10);  // Short delay for voltage to settle.
                break;
            }
        }
        if (i == voltageMapSize)
        {
            debugf("'voltage' (%f) outside of allowed values (0.85 -> 1.50: 0.05 steps to 1.30, then 1.35/1.40/1.50), skipping\r\n", voltage->valuedouble);
        }
    }
    // Normalise the requested clock to KHz from whichever field is present (cpufreq=Hz wins).
    uint32_t freqKHz = 0;
    if (cJSON_IsNumber(cpufreq))
        freqKHz = (uint32_t) (cpufreq->valuedouble / 1000.0);   // Hz -> KHz
    else if (cJSON_IsNumber(frequency))
        freqKHz = (uint32_t) frequency->valueint;               // already KHz

    if (freqKHz == 0)
    {
        debugf("Warning: no valid 'cpufreq' (Hz) or 'frequency' (KHz) field, skipping clock change\r\n");
    }
    else if (freqKHz >= 100000 && freqKHz <= 600000)
    {
        // Flash QMI timing must be set for the target frequency BEFORE the clock is raised, otherwise
        // the flash SPI clock exceeds its 133MHz spec above ~266MHz sys_clk and the chip hangs on the
        // next XIP fetch.
        psram_set_flash_timing_for_freq(freqKHz * 1000);   // Hz
        set_sys_clock_khz(freqKHz, true);
        psram_set_qmi_timing();
        // The bus SMs run at f_sys (clkdiv=1.0), so the read-settle cycle count must track the new
        // clock to preserve its ~ns skew compensation (else reads corrupt again at the higher clock).
        M6502CPU_applyReadTiming();
        debugf("Setting cpu clock to %lu KHz (%lu MHz)\r\n",
               (unsigned long) freqKHz, (unsigned long) (freqKHz / 1000));
    }
    else
    {
        debugf("'cpufreq/frequency' (%lu KHz) outside allowed range 100MHz-600MHz (100000-600000), skipping\r\n",
               (unsigned long) freqKHz);
    }
    return;
}

// Core 1 is dedicated to the emulated CPU.
extern volatile uint8_t g_servicesReady;   // 6502 reset-hold release (M6502CPU.c).

void core1Main(void)
{
    // Enable fault handling (UsageFault, BusFault, MemManage) so a bad access on this core is
    // captured by the fault handler rather than silently escalating.
    // Use the Pico SDK scb_hw pointer + M33 register bit definitions rather than the CMSIS SCB
    // macro, which the ARM toolchain v14 gates out via __CMSIS_GENERIC.
    scb_hw->shcsr |= M33_SHCSR_USGFAULTENA_BITS |  // Enable UsageFault
                     M33_SHCSR_BUSFAULTENA_BITS |  // Enable BusFault
                     M33_SHCSR_MEMFAULTENA_BITS;   // Enable MemManage Fault

    // Core-1 init (read config from FLASH, select 6502/6512 clock, init drivers, reset host) then the
    // CPU loop. Mirrors BaseZ80 core1Main -> Z80CPU_cpu_init -> Z80CPU_cpu. M6502CPU_cpu pushes the FIFO
    // 'up' word that Core 0 waits on before bringing up FSPI.
    M6502CPU_cpu_init(m6502CPU);
    M6502CPU_cpu(m6502CPU);

    #ifdef BUILD_SIM
    // ...except in the simulator, where a firmware reboot asks the emulation loop to return so this
    // thread can end before the firmware main() is re-entered. Returning normally lets the Core 1
    // thread unwind; __builtin_unreachable() here would be undefined behaviour.
    return;
    #else
    __builtin_unreachable();
    #endif
}

// Read the configuration file, setup run state and upload ROM files as needed.
bool readJSONConfig(void)
{
    // Read the JSON config file
    cJSON *root = ESP_readConfig(CONFIG_FILE);
    if (!root)
    {
        debugf("CFG: Failed to load configuration from %s\r\n", CONFIG_FILE);
        return (false);
    }

    // Navigate to rp2350 object.
    cJSON *rp2350 = cJSON_GetObjectItem(root, "rp2350");
    if (!cJSON_IsObject(rp2350))
    {
        debugf("CFG: Error — 'rp2350' is not an object\r\n");
        cJSON_Delete(root);
        return (false);
    }

    // Parse any parameters for the MOS6502 Processor.
    // Each flash partition carries its own machine definition, as on the Z80 side. The partition
    // table says which one is active.
    M6502CPU_configFromParsedRoot(m6502CPU, rp2350, activePartition());

    // Get core object.
    cJSON *core = cJSON_GetObjectItem(rp2350, "core");
    if (!cJSON_IsObject(core))
    {
        debugf("CFG: Error — 'core' is not an object\r\n");
        cJSON_Delete(root);
        return (false);
    }

    // Configure the core from the JSON parameters.
    configCoreFromJSON(core);

    // Clean up
    cJSON_Delete(root);

    return (true);
}

// Extract core parameters (cpufreq/psramfreq/voltage) from the rp2350->core JSON and store them to the
// GLOBAL core flash header, which early boot reads (see main() flashConfigHeader->s.core.s.cpufreq).
// CPU-neutral — a verbatim copy of the Z80 model's parseJSONStore(core). This is what makes a config
// apply persist a non-default clock/voltage across the reboot.
void parseJSONStore(cJSON *coreObj)
{
    t_FlashConfigHeader configHeader;

    configHeader.s.core.s.configured = FLASH_APP_CONFIGURED_FLAG;
    configHeader.s.core.s.cpufreq = 0;
    configHeader.s.core.s.psramfreq = 0;
    configHeader.s.core.s.voltage = 0;

    cJSON *voltage = cJSON_GetObjectItem(coreObj, "voltage");
    cJSON *cpufreq = cJSON_GetObjectItem(coreObj, "cpufreq");
    cJSON *psramfreq = cJSON_GetObjectItem(coreObj, "psramfreq");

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
                debugf("'voltage' (%f) outside of allowed values, skipping\r\n", voltage->valuedouble);
        }
    }
    if (!cJSON_IsNull(psramfreq))
    {
        if (!cJSON_IsNumber(psramfreq))
            debugf("Warning: Invalid 'psramfreq' field, needs Hz eg 133000000, skipping\r\n");
        else if ((uint32_t) psramfreq->valueint >= 50000000 && (uint32_t) psramfreq->valueint <= 200000000)
            configHeader.s.core.s.psramfreq = psramfreq->valueint;
        else
            debugf("'psramfreq' outside 50MHz-200MHz, skipping\r\n");
    }
    if (!cJSON_IsNull(cpufreq))
    {
        if (!cJSON_IsNumber(cpufreq))
            debugf("Warning: Invalid 'cpufreq' field, needs Hz eg 150000000, skipping\r\n");
        else if ((uint32_t) cpufreq->valueint >= 50000000 && (uint32_t) cpufreq->valueint <= 600000000)
            configHeader.s.core.s.cpufreq = cpufreq->valueint;
        else
            debugf("'cpufreq' outside 50MHz-600MHz, skipping\r\n");
    }

    debugf("CFG: global core store: cpufreq=%lu psramfreq=%lu voltage=%u\r\n",
           (unsigned long) configHeader.s.core.s.cpufreq,
           (unsigned long) configHeader.s.core.s.psramfreq,
           (unsigned) configHeader.s.core.s.voltage);
    updateFlashBytes(FLASH_START_CONFIG_POS, (uint8_t *) &configHeader, sizeof(t_FlashConfigHeader));
}

// Read config.json from the ESP32, minify it, and store it to FLASH: the minified blob + machine
// definition via M6502CPU_parseJSONStore, and the core clock/voltage via parseJSONStore(core). The next
// boot then reads everything from flash (no ESP at boot). Mirrors the Z80 model's processJSONConfig.
bool processJSONConfig(uint8_t cfgApp)
{
    uint8_t *jsonBuffer = NULL;
    size_t   jsonBufferSize = 0;
    cJSON   *jsonRoot = NULL;
    int      fileSize = 0;

    // calloc() PANICS rather than returning NULL under PICO_MALLOC_PANIC=1, so check the heap first.
    {
        extern char  __HeapLimit;
        char        *heapBrk  = (char *) sbrk(0);
        size_t       freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;
        size_t       want     = FLASH_APP_MAX_JSON_SIZE * 2;
        size_t       need     = sizeof(t_FlashAppConfigHeader) + (32u * 1024u);

        if (freeHeap < want + need)
            want = FLASH_APP_MAX_JSON_SIZE + 1;
        if (freeHeap < want + need)
        {
            debugf("Error: only %uKB heap free - a config apply needs about %uKB.\r\n",
                   (unsigned) (freeHeap / 1024u), (unsigned) ((want + need) / 1024u));
            return (false);
        }
        debugf("CFG: %uKB heap free, JSON buffer %uKB\r\n", (unsigned) (freeHeap / 1024u),
               (unsigned) (want / 1024u));
        jsonBuffer = (uint8_t *) calloc(1, want);
        if (!jsonBuffer)
        {
            debugf("Error: Failed to allocate memory for JSON buffer\r\n");
            return (false);
        }
        jsonBufferSize = want;
    }

    watchdog_update();
    debugf("CFG: Reading %s from ESP32...\r\n", CONFIG_FILE);
    fileSize = ESP_readFile(CONFIG_FILE, NULL, NULL, NULL, (uint8_t **) &jsonBuffer, (int) (jsonBufferSize - 1), false, 0);
    if (fileSize == 0)
    {
        debugf("Error: Failed to read file %s\r\n", CONFIG_FILE);
        free(jsonBuffer);
        return (false);
    }
    watchdog_update();
    debugf("CFG: Read %d bytes, parsing JSON...\r\n", fileSize);

    if ((size_t) fileSize >= jsonBufferSize)
    {
        debugf("Error: %s is %d bytes, larger than the %u byte buffer\r\n",
               CONFIG_FILE, fileSize, (unsigned) jsonBufferSize);
        free(jsonBuffer);
        return (false);
    }

    jsonBuffer[fileSize] = '\0';
    cJSON_Minify((char *) jsonBuffer);

    // Shrink the read buffer before the store asks for its own header (mirrors the Z80).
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

    jsonRoot = cJSON_Parse((const char *) jsonBuffer);
    if (!jsonRoot)
    {
        debugf("Error: JSON parsing failed: %s\r\n", cJSON_GetErrorPtr());
        free(jsonBuffer);
        return (false);
    }

    cJSON *rp2350 = cJSON_GetObjectItem(jsonRoot, "rp2350");
    if (!cJSON_IsObject(rp2350))
    {
        debugf("Error: 'rp2350' object is not valid.\r\n");
        cJSON_Delete(jsonRoot);
        free(jsonBuffer);
        return (false);
    }

    watchdog_update();
    debugf("CFG: Storing 6502 config...\r\n");
    if (!M6502CPU_parseJSONStore(m6502CPU, rp2350, cfgApp, (char *) jsonBuffer))
    {
        debugf("Error: Cannot parse JSON, error in configuration.\r\n");
        cJSON_Delete(jsonRoot);
        free(jsonBuffer);
        return (false);
    }

    cJSON *core = cJSON_GetObjectItem(rp2350, "core");
    if (!cJSON_IsObject(core))
    {
        debugf("Error: 'core' is not an object\r\n");
        cJSON_Delete(jsonRoot);
        free(jsonBuffer);
        return (false);
    }
    parseJSONStore(core);

    cJSON_Delete(jsonRoot);
    free(jsonBuffer);
    return (true);
}

// ESP32 requests. The ESP32 can send commands for the RP2350 to execute via the SPI NOP poll
// reverse channel. cmd is the command string from ESP_pollNop().
// Empty string = no command pending, return immediately.
void processSPICommands(const char *cmd)
{
    if (!cmd || cmd[0] == '\0')
        return;

    // Send Version information, INF
    if (strcmp(cmd, "INF") == 0)
    {
        ESP_sendVersionInfo(m6502CPU);
    }

    // Hardware RESET, HRST. Requested from Core 0, so flag it and let Core 1 (which owns the bus)
    // perform the reset at its next slice boundary.
    if (strcmp(cmd, "HRST") == 0)
    {
        M6502CPU_ForceHostResetActive(m6502CPU, false);
    }

    // IPL Reset, IPLR. The Z80 personas drive a machine-specific boot-strap line here (MZ-700 BST
    // via the 8255 PC3). No 6502 persona defines one yet, so this is a plain forced reset — when a
    // machine driver needs a boot-strap sequence, add it alongside the reset like MZ800/MZ700 do.
    if (strcmp(cmd, "IPLR") == 0)
    {
        debugf("IPL Reset (web GUI)\r\n");
        M6502CPU_ForceHostResetActive(m6502CPU, false);
    }

    // Enter ROM UF2 USB boot mode, UF2B.
    // Fallback for when the bootloader needs replacing — the running app can still enter UF2 mode
    // directly via the ROM API.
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
            // Request CPU pause with timeout so nothing is driving the bus over the reboot.
            m6502CPU->hold = true;
            for (int holdTimeoutMs = 3000; !m6502CPU->holdAck && holdTimeoutMs > 0; holdTimeoutMs--)
            {
                sleep_ms(1);
                if ((holdTimeoutMs % 1000) == 0)
                    watchdog_update();
            }

            // Change the partition in the flash.
            changeActivePartition(cmd[5] - '0');

            debugf("PART: Active partition set to %c, rebooting...\r\n", cmd[5]);

            // Flush debug output so the message reaches the log before reset.
            for (int a = 0; a < 10000; a++)
                pollUSBtoUART();
            sleep_ms(100);

            // Reboot. In the app context the AIRCR SYSRESETREQ below fires immediately (M33 fully
            // configured) — unlike the bootloader FW-update path, where AIRCR does NOT reset and a
            // short watchdog countdown is used instead. Core 1 is held above so nothing re-kicks
            // the watchdog; the while(1) prevents fall-through if the reset takes a few cycles.
            watchdog_reboot(0, 0, 0);
            busy_wait_ms(10);
            *((volatile uint32_t *) (PPB_BASE + 0x0ED0C)) = 0x05FA0004;
            while (1)
            {
                tight_loop_contents();
            }
        }
    }

    #if defined(INCLUDE_ACORN_DRIVERS) || defined(INCLUDE_APPLE_DRIVERS)
    // CMT virtual-tape queue edits from the web GUI deck dropdown: CMTA,<file> add; CMTD,<idx> delete;
    // CMTS,<idx> select; CMTM,<0|1> deck mode (ignored - the BBC and Apple I decks are virtual-only).
    // Mirrors the BaseZ80 dispatch: hold the 6502 core so the deck state can't race the tick, mutate,
    // release. Each deck ignores the edit when it is not the enabled one.
    if (strncmp(cmd, "CMTA,", 5) == 0 || strncmp(cmd, "CMTD,", 5) == 0 || strncmp(cmd, "CMTS,", 5) == 0 ||
        strncmp(cmd, "CMTM,", 5) == 0)
    {
        char cmtParam[128];
        snprintf(cmtParam, sizeof(cmtParam), "%c:%s", cmd[3], &cmd[5]);
        watchdog_update();
        m6502CPU->hold = true;
        for (int w = 3000; !m6502CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        #ifdef INCLUDE_ACORN_DRIVERS
        BBCCMT_QueueChange(m6502CPU, cmtParam);
        #endif
        #ifdef INCLUDE_APPLE_DRIVERS
        AppleACI_QueueChange(m6502CPU, cmtParam);
        #endif
        m6502CPU->hold = false;
    }
    #endif
    #ifdef INCLUDE_ACORN_DRIVERS
    // Floppy image change from the web GUI: CHGD,<drive>,<file> (empty file = eject). Hold the
    // 6502 (the FDC state is Core 1's), then let the driver flush + remount.
    if (strncmp(cmd, "CHGD,", 5) == 0)
    {
        char  chg[160];
        strncpy(chg, &cmd[5], sizeof(chg) - 1); chg[sizeof(chg) - 1] = '\0';
        char *comma = strchr(chg, ',');
        if (comma)
        {
            *comma = '\0';
            int   drive = atoi(chg);
            char *file  = comma + 1;
            int   side  = 0;
            uint8_t kind = BBCFDC_KIND_AUTO;
            // Optional trailing ",<side>,<kind>" (side 0/1, kind auto|ssd|dsd|mmb): recognised only when
            // both fields validate, so a path containing a comma still works in the 3-field form.
            char *c2 = strrchr(file, ',');
            if (c2)
            {
                char *c1 = NULL;
                *c2 = '\0';
                c1 = strrchr(file, ',');
                const char *ks = c2 + 1;
                uint8_t kk = 0xFF;
                if      (strcasecmp(ks, "auto") == 0) kk = BBCFDC_KIND_AUTO;
                else if (strcasecmp(ks, "ssd")  == 0) kk = BBCFDC_KIND_SSD;
                else if (strcasecmp(ks, "dsd")  == 0) kk = BBCFDC_KIND_DSD;
                else if (strcasecmp(ks, "mmb")  == 0) kk = BBCFDC_KIND_MMB;
                else if (strcasecmp(ks, "adf")  == 0) kk = BBCFDC_KIND_ADF;
                else if (strcasecmp(ks, "adl")  == 0) kk = BBCFDC_KIND_ADL;
                else if (strcasecmp(ks, "dds")  == 0) kk = BBCFDC_KIND_DDS;
                else if (strcasecmp(ks, "ddd")  == 0) kk = BBCFDC_KIND_DDD;
                if (c1 && kk != 0xFF && (c1[1] == '0' || c1[1] == '1') && c1[2] == '\0')
                {
                    *c1 = '\0';
                    side = c1[1] - '0';
                    kind = kk;
                }
                else
                    *c2 = ',';                        // not a side/kind suffix: part of the path.
            }
            watchdog_update();
            m6502CPU->hold = true;
            for (int w = 3000; !m6502CPU->holdAck && w > 0; w--)
            {
                sleep_ms(1);
                if ((w % 1000) == 0) watchdog_update();
            }
            BBCFDC_ChangeDisk(m6502CPU, drive, file, side, kind);
            m6502CPU->hold = false;
            ESP_sendVersionInfo(m6502CPU);        // refresh the GUI's mounted-image names at once.
        }
    }
    // Winchester image change from the web GUI: CHGH,<drive>,<file> (empty file = empty slot). Hold the
    // 6502 (the card's state is Core 1's), then let the driver flush, drop its cache and remount.
    if (strncmp(cmd, "CHGH,", 5) == 0)
    {
        char  chg[160];
        strncpy(chg, &cmd[5], sizeof(chg) - 1); chg[sizeof(chg) - 1] = '\0';
        char *comma = strchr(chg, ',');
        if (comma)
        {
            *comma = '\0';
            int   drive = atoi(chg);
            char *file  = comma + 1;
            watchdog_update();
            m6502CPU->hold = true;
            for (int w = 3000; !m6502CPU->holdAck && w > 0; w--)
            {
                sleep_ms(1);
                if ((w % 1000) == 0) watchdog_update();
            }
            BBCSCSI_ChangeDrive(m6502CPU, drive, file);
            m6502CPU->hold = false;
            ESP_sendVersionInfo(m6502CPU);
        }
    }
    // RAM discs to the SD card (web GUI "Save RAM discs", debug shell): RAMS. The 6502 is held while the
    // images stream out so a write cannot land half way through.
    if (strcmp(cmd, "RAMS") == 0)
    {
        watchdog_update();
        m6502CPU->hold = true;
        for (int w = 3000; !m6502CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        int n = BBCFDC_RamSave() + BBCSCSI_RamSave();
        m6502CPU->hold = false;
        debugf("RAM discs: %d image%s written to the SD card\r\n", n, n == 1 ? "" : "s");
    }
    // Printer from the web GUI: PRNM,<0|1> (0 = virtual, spooled; 1 = the host's own port), PRNF = end the open job now.
    if (strncmp(cmd, "PRNM,", 5) == 0)
    {
        watchdog_update();
        m6502CPU->hold = true;
        for (int w = 3000; !m6502CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        BBCPrinter_SetReal(m6502CPU, (uint8_t) (cmd[5] == '1'));
        m6502CPU->hold = false;
        ESP_sendVersionInfo(m6502CPU);
    }
    if (strcmp(cmd, "PRNF") == 0)
    {
        BBCPrinter_Flush();
    }
    // Winchester deck mode from the web GUI: HDDM,<0|1> (0 = virtual SD images, 1 = real passthrough).
    if (strncmp(cmd, "HDDM,", 5) == 0)
    {
        watchdog_update();
        m6502CPU->hold = true;
        for (int w = 3000; !m6502CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        BBCSCSI_SetReal(m6502CPU, (uint8_t) (cmd[5] == '1'));
        m6502CPU->hold = false;
        ESP_sendVersionInfo(m6502CPU);
    }
    // Teletext channel source from the web GUI: CHGT,<channel>,<file> (empty file = no signal). The sources are
    // Core 0's own, so no hold: the card closes the channel if it is on air and reopens it from the new file.
    if (strncmp(cmd, "CHGT,", 5) == 0)
    {
        char  chg[160];
        strncpy(chg, &cmd[5], sizeof(chg) - 1); chg[sizeof(chg) - 1] = '\0';
        char *comma = strchr(chg, ',');
        if (comma)
        {
            *comma = '\0';
            BBCTeletext_ChangeChannel((uint8_t) atoi(chg), comma + 1);
            ESP_sendVersionInfo(m6502CPU);
        }
    }
    // Master CMOS page (virtual CMOS/RTC): CMW,<100 hex> writes the 50 settings bytes; CMD the factory set;
    // CMR resets the host so the MOS re-reads them; CMC,<epoch> sets the clock (0 = re-sync from the ESP32
    // now); CMI / CME copy the 50 bytes from / to the Master's own chip over the System VIA, 6502 held.
    if (strncmp(cmd, "CMW,", 4) == 0)
    {
        uint8_t b[50]; int n = 0;
        const char *h = &cmd[4];
        for (; n < 50 && isxdigit((unsigned char) h[2 * n]) && isxdigit((unsigned char) h[2 * n + 1]); n++)
        {
            char pair[3] = { h[2 * n], h[2 * n + 1], '\0' };
            b[n] = (uint8_t) strtoul(pair, NULL, 16);
        }
        if (n == 50)
            BBCModelB_WebCmosWrite(b);
        ESP_sendVersionInfo(m6502CPU);
    }
    if (strcmp(cmd, "CMD") == 0)
    {
        BBCModelB_WebCmosDefaults();
        ESP_sendVersionInfo(m6502CPU);
    }
    if (strcmp(cmd, "CMR") == 0)
        m6502CPU->forceReset = true;
    if (strncmp(cmd, "CMC,", 4) == 0)
    {
        BBCModelB_WebCmosClock((uint32_t) strtoul(&cmd[4], NULL, 10));   // applied before it returns.
        ESP_sendVersionInfo(m6502CPU);
    }
    if (strcmp(cmd, "CMI") == 0 || strcmp(cmd, "CME") == 0)
    {
        watchdog_update();
        m6502CPU->hold = true;
        for (int w = 3000; !m6502CPU->holdAck && w > 0; w--)
        {
            sleep_ms(1);
            if ((w % 1000) == 0) watchdog_update();
        }
        if (m6502CPU->holdAck)
            BBCModelB_WebCmosChip(m6502CPU, cmd[2] == 'E');
        m6502CPU->hold = false;
        ESP_sendVersionInfo(m6502CPU);
    }
    #endif  // INCLUDE_ACORN_DRIVERS

    // Update ConFiGuration, CFG<app number digit>. Now identical to the Z80: read config.json from the
    // ESP32, STORE it to flash (blob + machine def + core clock/voltage), point the partition table at
    // the app, then reboot — the next boot reads everything from flash with no ESP dependency. This is
    // what persists a non-default cpufreq/voltage (eg 330MHz@1.35V) so the bus timing can be tuned at a
    // finer PIO grid; the old 6502 path just rebooted and re-read the card, so nothing ever persisted.
    if (strncmp(cmd, "CFG", 3) == 0)
    {
        uint8_t cfgApp = cmd[3] - '0';
        if (cfgApp == 0)
            cfgApp = activePartition();

        if (cfgApp >= FLASH_APP_MAX_INSTANCES)
        {
            debugf("Error: Update Config, invalid App Number:%d\r\n", (int) cfgApp);
        }
        else
        {
            #ifdef INCLUDE_ACORN_DRIVERS
            // RAM discs with a persist path go to the card before the config apply reboots the board.
            if (BBCFDC_RamCount() || BBCSCSI_RamCount())
            {
                m6502CPU->hold = true;
                for (int w = 3000; !m6502CPU->holdAck && w > 0; w--) { sleep_ms(1); if ((w % 1000) == 0) watchdog_update(); }
                int n = BBCFDC_RamSave() + BBCSCSI_RamSave();
                m6502CPU->hold = false;
                debugf("CFG: %d RAM disc image%s saved first\r\n", n, n == 1 ? "" : "s");
            }
            #endif
            debugf("CFG: Requesting CPU hold for app %d...\r\n", (int) cfgApp);

            // Hold Core 1 so nothing drives the bus during the store/reboot. Force-reset it if it does
            // not ack (stuck in a PIO wait) rather than hanging forever.
            m6502CPU->hold = true;
            {
                int holdTimeoutMs = 3000;
                while (!m6502CPU->holdAck && holdTimeoutMs > 0)
                {
                    sleep_ms(1);
                    holdTimeoutMs--;
                    if ((holdTimeoutMs % 1000) == 0)
                        watchdog_update();
                }
                if (!m6502CPU->holdAck)
                    debugf("CFG: Warning — CPU hold ack timeout, force-resetting Core 1\r\n");
                else
                    debugf("CFG: CPU held OK\r\n");
                // ALWAYS stop Core 1 before the flash writes below, not just on ack timeout. Held,
                // Core 1 spins in a loop whose code path is (partly) flash-resident; the config store's
                // flash erase/write makes its XIP fetches return garbage, and it branches to 0 —
                // the "Fault captured! PC=0 INVSTATE, SP=0x555..." seen after every CFG apply. CFG
                // always ends in a reboot, so Core 1 does not need to survive; reset it cleanly first.
                // (The bus is already quiesced by the hold; the PIO clock SMs keep PHI1/PHI2 running.)
                multicore_reset_core1();
                sleep_ms(10);
            }

            watchdog_update();
            debugf("CFG: Processing JSON config...\r\n");
            if (!processJSONConfig(cfgApp))
            {
                debugf("CFG: Error — Processing JSON config failed\r\n");
            }
            else
            {
                debugf("CFG: JSON config processed OK\r\n");
                if (changeActivePartition(cfgApp) == 0)
                    debugf("CFG: Active partition set to %d\r\n", (int) cfgApp);
                else
                    debugf("CFG: Error — failed to set active partition %d\r\n", (int) cfgApp);
            }
            watchdog_update();
        }

        debugf("CFG: Rebooting...\r\n");
        for (int a = 0; a < 10000; a++)
            pollUSBtoUART();
        sleep_ms(100);

        watchdog_reboot(0, 0, 0);
        busy_wait_ms(10);
        *((volatile uint32_t *) (PPB_BASE + 0x0ED0C)) = 0x05FA0004;
        while (1)
        {
            tight_loop_contents();
        }
    }
}

// Helper to find a pending write by filename.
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

// Method to process intercore requests. Core 1 posts requests and Core 0 services them. Core 1 is
// dedicated to 6502 emulation so all requests are asynchronous — it cannot wait for a response.
// RAM-RESIDENT (2026-09-30): a core-0 UNDEFINSTR fault was captured at THIS function's
// prologue - a corrupted XIP instruction fetch of valid code. Core-0 service functions on the
// crash path run from RAM so a flash-fetch anomaly cannot take the service loop down.
void __not_in_flash_func(processInterCoreCommands)(void)
{
    // Locals.
    t_CoreMsg qmsg;
    absolute_time_t currentTime = get_absolute_time();
    uint32_t bytesXfer = 0;
    bool success = false;
    t_MsgType responseType = MSG_LOAD_COMPLETE;

    // Go through the list of delayed writes and if any have expired, execute and remove.
    for (int i = 0; i < numWritesPending; i++)
    {
        if (pendingWrites[i].time < currentTime)
        {
            success = ESP_writeFile(pendingWrites[i].filename, pendingWrites[i].buffer, pendingWrites[i].size);

            // Queue a response message.
            t_CoreMsg response = {.context = NULL,
                                  .type = MSG_WRITE_COMPLETE,
                                  .requestId = 0,
                                  .response.success = success,
                                  .response.size = pendingWrites[i].size};
            queue_try_add(&m6502CPU->responseQueue, &response);

            // Free the temp buffer used to buffer file contents and shift the array down.
            free(pendingWrites[i].buffer);
            for (int k = i; k < numWritesPending - 1; k++)
            {
                pendingWrites[k] = pendingWrites[k + 1];
            }
            numWritesPending--;
            i--;  // Re-test the entry that has just been shifted into this slot.
        }
    }

    // Any processing requests from the CPU?
    bootStage(BOOTP_IC_DEQUEUE);
    while (queue_try_remove(&m6502CPU->requestQueue, &qmsg))
    {
        watchdog_update();
        // Store message type in SPI diag bits [27:24], and clear the F/D/R/S breadcrumb flags [31:28]
        // so they reflect only THIS message's progress (they are set again below in FD_LOAD).
        watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] = (watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] & 0x00FFFFFF) |
                                                    (((uint32_t) qmsg.type & 0x0F) << 24);
        plogf("IC:%d ", (int) qmsg.type);

        t_CoreMsg response = {.context = qmsg.context, .requestId = qmsg.requestId, .response.success = false, .response.size = 0};
        bool skipResponse = false;  // Set true for fire-and-forget operations.

        success = false;
        bytesXfer = 0;

        switch (qmsg.type)
        {
        // Load a floppy disk image from the ESP32 SD card into the emulation's RAM buffer.
        // Retry with delays: the ESP32 SD card may not be mounted yet during early boot (the SPI
        // slave comes online ~300ms before the SD card on an OOB restart).
        case MSG_LOAD_FLOPPYDISK:
            bootStage(BOOTP_IC_FD_LOAD);
            responseType = MSG_LOAD_COMPLETE;
            {
                uint8_t *bufBefore = qmsg.fileOp.buffer;
                watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_F;  // bc: entered FD_LOAD
                plogf("FD>");
                debugf("FD_LOAD: file='%s' buf=%p size=%d disk=%d\r\n", qmsg.fileOp.filename, (void *) qmsg.fileOp.buffer,
                       (int) qmsg.fileOp.size, (int) qmsg.fileOp.diskNo);
                watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_D;  // bc: past the FD_LOAD debugf
                plogf("d>");
                watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_R;  // bc: entering the read retry loop
                for (int attempt = 0; attempt < 10; attempt++)
                {
                    watchdog_update();
                    qmsg.fileOp.buffer = bufBefore;  // Reset in case realloc moved it on a failed partial read.
                    plogf("a%d>", attempt);
                    watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] |= SPIDIAG_BC_S;  // bc: about to issue the SPI-backed read
                    bytesXfer = ESP_readFloppyDiskFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **) &qmsg.fileOp.buffer,
                                                       qmsg.fileOp.size, false, 0, qmsg.fileOp.diskNo);
                    plogf("r%lu>", bytesXfer);
                    if (bytesXfer > 0)
                        break;
                    plogf("F!");
                    if (g_fspiLastStatus == IPCF_STATUS_NOTFOUND)
                    {
                        debugf("FD_LOAD: file not found — aborting (no retries): %s\r\n", qmsg.fileOp.filename);
                        break;  // Permanent — a missing file won't appear on retry.
                    }
                    debugf("FD_LOAD: attempt %d failed, retrying in 500ms...\r\n", attempt);
                    watchdog_update();
                    sleep_ms(500);
                }
                if (bytesXfer > 0)
                {
                    success = true;
                    response.response.size = bytesXfer;
                }
            }
            break;

        // Load a quick disk image from the ESP32 SD card into the emulation's RAM buffer.
        case MSG_LOAD_QUICKDISK:
            bootStage(BOOTP_IC_QD_LOAD);
            responseType = MSG_LOAD_COMPLETE;
            {
                uint8_t *bufBefore = qmsg.fileOp.buffer;
                for (int attempt = 0; attempt < 10; attempt++)
                {
                    qmsg.fileOp.buffer = bufBefore;
                    bytesXfer = ESP_readQuickDiskFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **) &qmsg.fileOp.buffer,
                                                      qmsg.fileOp.size, true, 0);
                    if (bytesXfer > 0)
                        break;
                    debugf("QD_LOAD: attempt %d failed, retrying in 500ms...\r\n", attempt);
                    watchdog_update();
                    sleep_ms(500);
                }
                if (bytesXfer > 0)
                {
                    success = true;
                    response.response.size = bytesXfer;
                }
            }
            break;

        // Load a RAMFILE backup image into the driver's allocated buffer.
        case MSG_LOAD_RAMFILE:
            bootStage(BOOTP_IC_RF_LOAD);
            responseType = MSG_LOAD_COMPLETE;
            {
                uint8_t *bufBefore = qmsg.fileOp.buffer;
                for (int attempt = 0; attempt < 3; attempt++)
                {
                    qmsg.fileOp.buffer = bufBefore;
                    bytesXfer = ESP_readRamFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **) &qmsg.fileOp.buffer,
                                                qmsg.fileOp.size, true, 0);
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
                    // File doesn't exist — treat as a fresh, uninitialised RAM board. The buffer is
                    // already pre-filled by the driver; the backing file is created on first save.
                    debugf("RAMFILE: '%s' not found, using pre-filled buffer (%d bytes)\r\n", qmsg.fileOp.filename, (int) qmsg.fileOp.size);
                    success = true;
                    response.response.size = qmsg.fileOp.size;
                }
            }
            break;

        // Load a generic file.
        case MSG_LOAD_FILE:
            bootStage(BOOTP_IC_FILE_LOAD);
            responseType = MSG_LOAD_COMPLETE;
            {
                uint8_t *bufBefore = qmsg.fileOp.buffer;
                for (int attempt = 0; attempt < 10; attempt++)
                {
                    qmsg.fileOp.buffer = bufBefore;
                    // adjustBufSize false: the buffer is the caller's (a PSRAM tape area) - a file larger
                    // than it is truncated to fit, never realloc'd (which would corrupt the heap); the
                    // returned size is the file's, so the caller can tell.
                    bytesXfer = ESP_readFile(qmsg.fileOp.filename, NULL, NULL, NULL, (uint8_t **) &qmsg.fileOp.buffer,
                                             qmsg.fileOp.size, false, 0);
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
            break;

        // Write an entire file to SD.
        case MSG_WRITE_FILE:
            bootStage(BOOTP_IC_FILE_WRITE);
            responseType = MSG_WRITE_COMPLETE;
            success = ESP_writeFile(qmsg.fileOp.filename, (uint8_t *) qmsg.fileOp.buffer, qmsg.fileOp.size);
            break;

        // Deferred write — coalesce repeated writes to the same file and flush once the host has
        // stopped writing, which keeps physical SD writes down.
        case MSG_WRITE_FILE_SCHEDULED:
            {
                t_pendingWrites *pw = findPendingWrite(qmsg.fileOp.filename);

                if (pw != NULL)
                {
                    // The previously allocated buffer is expected to remain the same size.
                    memcpy(pw->buffer, qmsg.fileOp.buffer, qmsg.fileOp.size);
                    pw->size = qmsg.fileOp.size;
                    pw->diskNo = qmsg.fileOp.diskNo;
                    pw->time = get_absolute_time() + qmsg.fileOp.timeout;
                }
                else if (numWritesPending < MAX_PENDING_WRITES)
                {
                    pw = &pendingWrites[numWritesPending];
                    pw->buffer = (uint8_t *) calloc(1, qmsg.fileOp.size);
                    if (!pw->buffer)
                    {
                        debugf("Could not allocate %d bytes for scheduled write buffer, '%s' will not be written\r\n",
                               (int) qmsg.fileOp.size, qmsg.fileOp.filename);
                    }
                    else
                    {
                        strcpy(pw->filename, qmsg.fileOp.filename);
                        memcpy(pw->buffer, qmsg.fileOp.buffer, qmsg.fileOp.size);
                        pw->size = qmsg.fileOp.size;
                        pw->diskNo = qmsg.fileOp.diskNo;
                        pw->time = get_absolute_time() + qmsg.fileOp.timeout;
                        numWritesPending++;
                    }
                }
                // else: too many pending writes. Should not occur, but if it does the latest write
                // is dropped — an earlier pending write for the same file will carry the data.
            }
            break;

        // Write a buffer into FlashRAM (the BBC NV region: CMOS / sideways-RAM persistence).
        // Core 1 is held for the duration - its hold park is RAM-resident (m6502HoldPark), so
        // the XIP-exit inside flash_range_erase/program cannot fetch-fault it. Stall seen by
        // the host machine: ~50ms per 4K sector (erase dominates).
        case MSG_WRITE_NVRAM:
            responseType = MSG_WRITE_COMPLETE;
            {
                uint32_t sectors = qmsg.sectorOp.size / FLASH_SECTOR_SIZE;
                success = false;
                if (sectors >= 1 && (qmsg.sectorOp.size % FLASH_SECTOR_SIZE) == 0 &&
                    qmsg.sectorOp.offset >= FLASH_BBC_NV_POS_FIRST &&
                    qmsg.sectorOp.offset + qmsg.sectorOp.size <= FLASH_BBC_NV_POS_END)
                {
                    m6502CPU->hold = true;
                    int timeout = 3000;
                    while (!m6502CPU->holdAck && timeout-- > 0)
                        sleep_ms(1);
                    if (m6502CPU->holdAck)
                    {
                        updateFlashSectors(qmsg.sectorOp.offset, (uint8_t *) qmsg.sectorOp.buffer, sectors);
                        success = true;
                    }
                    m6502CPU->hold = false;
                }
            }
            break;

        // Write a sector or block of data into a file.
        case MSG_WRITE_SECTOR:
            responseType = MSG_WRITE_COMPLETE;
            success = ESP_writeSector(qmsg.sectorOp.filename, qmsg.sectorOp.offset, (uint8_t *) qmsg.sectorOp.buffer, qmsg.sectorOp.size);
            break;

        // Read a sector or block of data from a file.
        case MSG_READ_SECTOR:
            responseType = MSG_READ_COMPLETE;
            {
                // More than a sector: a span from any offset (streaming a large file through a buffer -
                // the Apple I ACI's long WAV tapes). Success = some data; the size says how much.
                int readBytes;
                if (qmsg.sectorOp.size > IPCF_SECTOR_SIZE)
                {
                    readBytes = ESP_readFileAt(qmsg.sectorOp.filename, qmsg.sectorOp.offset, (uint8_t *) qmsg.sectorOp.buffer, qmsg.sectorOp.size);
                    success   = (readBytes > 0);
                }
                else
                {
                    readBytes = ESP_readSector(qmsg.sectorOp.filename, qmsg.sectorOp.offset, (uint8_t *) qmsg.sectorOp.buffer, qmsg.sectorOp.size);
                    success   = (readBytes == (int) qmsg.sectorOp.size);
                }
                response.response.size = (uint32_t) (readBytes > 0 ? readBytes : 0);
            }
            break;

        // A driver's Core-0 job (SD/SPI-backed work that must not run on the emulation core).
        case MSG_CORE0_JOB:
            responseType = MSG_JOB_COMPLETE;
            if (qmsg.jobOp.fn)
            {
                qmsg.jobOp.fn(qmsg.jobOp.ctx);
                success = true;
            }
            break;

        default:
            // Message types the 6502 side does not implement (network, TZFS service requests).
            // Acknowledge with a failure rather than silently dropping, so a driver waiting on a
            // response is not left hanging.
            debugf("IC: unsupported message type %d\r\n", (int) qmsg.type);
            responseType = MSG_LOAD_COMPLETE;
            break;
        }

        // No response for scheduled events — they are rapid and many, and the driver does not wait.
        if (qmsg.type != MSG_WRITE_FILE_SCHEDULED && !skipResponse)
        {
            bootStage(BOOTP_IC_RESPONSE);
            response.type = responseType;
            response.response.success = success;
            watchdog_update();
            plogf("Q>");
            {
                int qRetry = 5000;  // ~5 seconds max wait
                while (!queue_try_add(&m6502CPU->responseQueue, &response) && qRetry-- > 0)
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

// Measure the frequency of a clock arriving on a GPIO, using the PWM counter in input mode: the
// hardware counts rising edges on the pin while we time the window. Returns Hz, 0 if nothing is
// arriving. The pin is released on exit so PIO can reconfigure it.
//
// NB: edge counting only works on channel B, which is the ODD pin of each PWM slice. Both pins this
// is called with (CLK0 = 35, CLK2_IN = 29) are odd, but an even pin would silently return 0 rather
// than counting, so reject it rather than reporting a dead clock.
static uint32_t measureClockHz(uint pin)
{
    uint slice = pwm_gpio_to_slice_num(pin);
    uint32_t windowUs = 10000;  // 10ms default.
    uint16_t count;

    if (pwm_gpio_to_channel(pin) != PWM_CHAN_B)
    {
        debugf("measureClockHz: GPIO%d is on PWM channel A and cannot count edges\r\n", pin);
        return (0);
    }

    gpio_set_function(pin, GPIO_FUNC_PWM);
    pwm_config cfg = pwm_get_default_config();
    pwm_config_set_clkdiv_mode(&cfg, PWM_DIV_B_RISING);  // Count rising edges on channel B.
    pwm_config_set_clkdiv(&cfg, 1);                      // No clock divider.
    pwm_init(slice, &cfg, false);

    // The PWM counter is 16-bit (max 65535). At 1MHz a 10ms window gives ~10,000 edges; if the
    // count approaches overflow, re-measure over 1ms instead.
    for (int pass = 0; pass < 2; pass++)
    {
        pwm_set_counter(slice, 0);
        pwm_set_enabled(slice, true);
        uint64_t startUs = time_us_64();
        while ((time_us_64() - startUs) < windowUs)
            tight_loop_contents();
        pwm_set_enabled(slice, false);
        count = pwm_get_counter(slice);

        if (count <= 60000)
            break;
        windowUs = 1000;
    }

    gpio_deinit(pin);

    return ((uint32_t) count * (1000000 / windowUs));
}

#ifdef TEST_GPIO
// Simple method to test the board connectivity. All GPIO are treated as outputs so the board
// must not be placed in a host. All pins on the 6502 except RESET will be pulsed at different
// frequencies to verify connectivity and no short circuits.
int test_GPIO(void)
{
    // Locals.
    int testflag = 0;

    // Initialise all ports as outputs.
    static const uint ctrlPins[] = {24, 25, 30, 31, 32, 33, 34, 35, 36};
    for (size_t i = 0; i < sizeof(ctrlPins) / sizeof(ctrlPins[0]); i++)
    {
        gpio_init(ctrlPins[i]);
        gpio_set_dir(ctrlPins[i], GPIO_OUT);
    }
    for (int idx = 0; idx < 24; idx++)
    {
        gpio_init(idx);
        gpio_set_dir(idx, GPIO_OUT);
    }

    // Loop, toggling each output according to a counter bit pattern.
    while (true)
    {
        watchdog_update();
        for (size_t i = 0; i < sizeof(ctrlPins) / sizeof(ctrlPins[0]); i++)
        {
            gpio_put(ctrlPins[i], (testflag >> i) & 0x1);
        }
        for (int idx = 0; idx < 24; idx++)
        {
            gpio_put(idx, (testflag >> idx) & 0x1);
        }
        testflag++;

        // Flush USB to output debug buffers.
        pollUSBtoUART();
    }
}
#endif

// Main entry point
int main(void)
{
    // Enable the watchdog immediately so a hang anywhere in init recovers on its own.
    // Do NOT write scratch registers here — they hold the previous boot's diagnostic data which is
    // read below.
    watchdog_enable(30000, true);

    // Snapshot the previous boot's last stage BEFORE any bootStage() call clobbers scratch[6].
    uint32_t prevStage = watchdog_hw->scratch[BOOTP_SCR_STAGE];

    // Locals.
    uint32_t taskCount = 1000000;
    bool     clkInit = false;
    bool     clkFellBackAfterHang = false;  // set if a stored overclock was dropped to 150MHz after a hang.
    int      cpuFreq = 300000000;  // the minimum seen to run the CPU in testing (150MHz does not).
    int      psramFreq = 133000000;
    enum     vreg_voltage voltage = VREG_VOLTAGE_1_30;  // the voltage that minimum clock needs.

    // Stabilise the ESP32 reset/mode pins immediately to prevent floating GPIOs from glitching the
    // ESP32 into reset during RP2350 boot. After POR or watchdog reset all GPIO pull-ups are
    // cleared and pins float — a floating ESP_RST LOW pulse resets the ESP32.
    gpio_init(PIN_ESP_RST);
    gpio_pull_up(PIN_ESP_RST);
    gpio_set_dir(PIN_ESP_RST, GPIO_IN);
    gpio_init(PIN_ESP_MODE);
    gpio_pull_up(PIN_ESP_MODE);
    gpio_set_dir(PIN_ESP_MODE, GPIO_IN);

    // Initialise PIO to perform the low level CPU interface. Whether the bus buffers drive is the
    // host's decision, not ours: U13A gates them all with ~EN = NOR(DBE, DBE_OVR), and the override
    // starts off. A 6512 host therefore owns the bus from the first cycle; for a 6502 persona
    // M6502CPU_applyCpuModel asserts the override, since pin 36 is not a DBE pin there.
    bootStage(BOOTP_PIO_INIT);
    int pioInitResult = M6502CPU_init_pio();

    // Use the CHIP_RESET register to determine reset cause. NOTE: the HAD_POR/HAD_BOR/HAD_RUN_LOW
    // bits are READ-ONLY status latches — they cannot be cleared by writing, and any POWMAN write
    // without the 0x5AFE password is rejected and sets POWMAN_BADPASSWD. Do NOT write it. The
    // reliable watchdog indicator is watchdog_caused_reboot() + watchdog_hw->reason, NOT this
    // register, which stays sticky from the last real power-on.
    io_rw_32 resetCause = *(io_rw_32 *) (POWMAN_BASE + POWMAN_CHIP_RESET_OFFSET);

    // Read the previous boot's progress from the watchdog scratch registers. These survive
    // watchdog/soft resets — only POR clears them.
    uint32_t prevMagic = watchdog_hw->scratch[BOOTP_SCR_MAGIC];
    uint32_t prevRstCause = watchdog_hw->scratch[BOOTP_SCR_RSTCAUS];
    bool prevWasWatchdog = watchdog_caused_reboot();
    // Real watchdog reason: bit0=TIMER (the 30s countdown expired), bit1=FORCE (watchdog_reboot()).
    uint32_t wdReason = watchdog_hw->reason;
    // A TIMER watchdog is a real hang. A FORCE watchdog with no TIMER is a deliberate
    // watchdog_reboot() (config-apply / partition switch / FW-update) — NOT a hang, so it must not
    // be recorded as a failed boot attempt and must not print the hang banner.
    bool prevWasForced = prevWasWatchdog && (wdReason & WATCHDOG_REASON_FORCE_BITS) && !(wdReason & WATCHDOG_REASON_TIMER_BITS);

    // Save boot attempt history (up to 4 previous attempts).
    // Each entry: bits[31:28]=attempt# (4b), bits[27:20]=stage (8b), bits[19:0]=resetCause (20b).
    if (prevWasWatchdog && !prevWasForced && prevMagic == BOOTP_MAGIC)
    {
        // Count consecutive watchdog resets from history.
        uint8_t attemptCount = (uint8_t) (((watchdog_hw->scratch[BOOTP_SCR_HIST3] >> 28) & 0xF) + 1);
        // Shift history: [0]←[1]←[2]←[3]←new
        watchdog_hw->scratch[BOOTP_SCR_HIST0] = watchdog_hw->scratch[BOOTP_SCR_HIST1];
        watchdog_hw->scratch[BOOTP_SCR_HIST1] = watchdog_hw->scratch[BOOTP_SCR_HIST2];
        watchdog_hw->scratch[BOOTP_SCR_HIST2] = watchdog_hw->scratch[BOOTP_SCR_HIST3];
        watchdog_hw->scratch[BOOTP_SCR_HIST3] = ((uint32_t) (attemptCount & 0xF) << 28) | ((prevStage & 0xFF) << 20) | (prevRstCause & 0xFFFFF);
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

    // On soft reset (not POR/BOR), the USB controller was active before the reset. The RP2350
    // reboots so fast (~10ms boot ROM + XIP) that the host PC may not detect the USB disconnect
    // (which requires >2.5ms SE0). Hold a delay here so the host sees the gap.
    if (!(resetCause & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS)))
    {
        busy_wait_ms(50);
    }

    // Initialise PSRAM chip select (ESP32 pins already configured above).
    gpio_set_function(PIN_PSRAM_CS1, GPIO_FUNC_XIP_CS1);

    // Setup the active app config pointer.
    flashAppConfigHeader = (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR + (FLASH_APP_CONFIG_SIZE * (activePartition() - 1)));

    // If the flash config holds valid data, use the stored values rather than the defaults.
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

    // Guard against zero/invalid values from uninitialised or legacy config data.
    if (psramFreq <= 0)
        psramFreq = 133000000;
    if (cpuFreq <= 0)
        cpuFreq = 300000000;

    // Apply the stored/overridden cpufreq at early boot (voltage is set just below, BEFORE raising the
    // clock). Directive: default 300MHz at 1.30V (the tested minimum - a 6502 does not run at
    // 150MHz; a BBC needs 330MHz/1.40V, which its persona sets), override only from config. The old code clamped to 150 here and
    // re-applied the real clock LATER from config.json via configCoreFromJSON — but config now lives in
    // flash and that late Core-0 path is gone (Stage 1a), so the clamp meant an overclock was NEVER
    // applied (the exact "330MHz not actioned" symptom). Apply it here instead.
    // RECOVERABILITY: if the PREVIOUS boot hung (TIMER watchdog fired), come up at a safe 150MHz THIS
    // boot so an over-ambitious clock/voltage is self-healing — the machine reboots to 150, the user
    // clears/re-loads the config, and tries again (their stated workflow). A hard hang before the
    // watchdog is armed is still recovered by clearing the config. Underclocks are left as-is.
    {
        // Clamp ONLY when OUR app verifiably hung mid-stage (magic valid): a genuine overclock
        // hang writes the magic before the clock is raised, so that protection holds. A TIMER
        // watchdog with magic==0 is some OTHER program's hang - in practice the ESP32
        // flash-receive boot, which runs without watchdog updates - and clamping then forced
        // every post-flash boot into 150MHz safe mode (BBC no-boot until a power cycle).
        bool prevBootHung = prevWasWatchdog && (wdReason & WATCHDOG_REASON_TIMER_BITS) &&
                            (prevMagic == BOOTP_MAGIC);
        if (cpuFreq > 150000000 && prevBootHung)
        {
            cpuFreq = 150000000;  // safe mode after a hang; reported once debug output is online.
            clkFellBackAfterHang = true;
        }
        if (cpuFreq > 600000000)  // absolute sanity cap regardless of config.
            cpuFreq = 600000000;
    }

    // Setup runtime Voltage / Frequency.
    bootStage(BOOTP_CLK_SET);
    vreg_disable_voltage_limit();  // Allow voltages above 1.30V for overclocking.
    vreg_set_voltage(voltage);
    sleep_ms(5);
    // Pre-set flash QMI timing for the target CPU frequency BEFORE raising the clock.
    // set_sys_clock_hz() does NOT update QMI M0 timing — without this the flash SPI clock exceeds
    // its 133MHz spec once sys_clk goes above ~266MHz, and the chip hangs on the next XIP fetch.
    psram_set_flash_timing_for_freq(cpuFreq);
    // The PLL can only produce frequencies of VCO/(postdiv1*postdiv2) where VCO is 750-1600 MHz and
    // the postdiv values are 1-7, so not every frequency is achievable. Search downward in 1 MHz
    // steps from the requested frequency to find the nearest one the PLL can lock to.
    {
        uint32_t tryFreq = cpuFreq;
        uint32_t minFreq = (cpuFreq > 10000000) ? cpuFreq - 10000000 : 50000000;
        while (tryFreq >= minFreq)
        {
            if (set_sys_clock_hz(tryFreq, false))
            {
                psram_set_qmi_timing();  // Optimise flash M0 timing for the actual clock — runs from RAM.
                clkInit = true;
                cpuFreq = tryFreq;
                break;
            }
            tryFreq -= 1000000;  // Step down 1 MHz.
        }
    }
    // clkInit result is reported once debug output is online.

    // Initialise the PSRAM - all heap space is stored in PSRAM (see main_memmap_partition_N.ld).
    // Retry with increasing delays if detection fails — the PSRAM chip may need time to stabilise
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

    // Kick the watchdog before stdio init (PSRAM init + retries can take time).
    watchdog_update();
    bootStage(BOOTP_STDIO_INIT);

    // Initialise stdio.
    stdio_init_all();

    // If enabled, initialise debug storage.
    initDebug();

    // Delayed message as debug was not online when the clock was set.
    if (!clkInit)
    {
        // No achievable frequency found within 10 MHz of the requested value.
        set_sys_clock_khz(133000, true);
        debugf("\r\n\n\nSetting cpufreq to %dMHz failed (no PLL solution within 10MHz), defaulting to 133MHz.\r\n", cpuFreq / 1000000);
    }
    else
    {
        debugf("\r\n\n\nCPU clock set to %lu MHz (actual %lu Hz)\r\n", (unsigned long) (cpuFreq / 1000000), (unsigned long) clock_get_hz(clk_sys));
    }
    if (clkFellBackAfterHang)
        debugf("CPU clock: previous boot hung (watchdog) — forced safe 150MHz this boot. Clear/re-load config to retry the overclock.\r\n");

    // Measure the host clock before PIO takes the pins over.
    //
    // Both a 6502 host (PHI0) and a 6512 host (PHI2 in) deliver the clock on socket pin 37 = CLK0,
    // so that is the host clock. CLK2_IN (the pin-39 return) is measured as well for the log: it
    // carries our generated PHI2 once a 6502 persona runs, and is silent on a 6512 host (pin 39 is
    // unconnected there) - a quick way to tell the two hosts apart from the boot log.
    uint32_t hostClkHz = 0;
    {
        uint32_t clk0Hz = measureClockHz(M6502_PIN_CLK0);
        uint32_t clk2Hz = measureClockHz(M6502_PIN_CLK2_IN);

        hostClkHz = clk0Hz ? clk0Hz : clk2Hz;
        g_phi2ReturnHz = clk2Hz;             // what the pin-39 return carried at boot (the phi2wired guard).
        debugf("Host clock: pin 37 CLK0(GPIO%d)=%lu.%03lu MHz, pin 39 return(GPIO%d)=%lu.%03lu MHz -> using %lu.%03lu MHz\r\n",
               M6502_PIN_CLK0, (unsigned long) (clk0Hz / 1000000), (unsigned long) ((clk0Hz % 1000000) / 1000),
               M6502_PIN_CLK2_IN, (unsigned long) (clk2Hz / 1000000), (unsigned long) ((clk2Hz % 1000000) / 1000),
               (unsigned long) (hostClkHz / 1000000), (unsigned long) ((hostClkHz % 1000000) / 1000));
    }

    // Initialise the MOS6502 CPU.
    bootStage(BOOTP_M6502_INIT);
    #ifndef TEST_GPIO
    m6502CPU = M6502CPU_init();
    if (m6502CPU)
    {
        m6502CPU->hostClkHz = hostClkHz;
        m6502CPU->appConfig = flashAppConfigHeader;
    }
    #endif

    if (pioInitResult ||  // PIO not initialised?
        !m6502CPU)        // Memory allocation or setup issue — no point continuing.
    {
        // Bring debug output online.
        initUSBBridge();
        debugf("Failed to initialise IO/CPU.\r\n");

        while (true)
        {
            watchdog_update();
            pollUSBtoUART();
        }
    }

    // Kick the watchdog before USB init.
    watchdog_update();
    bootStage(BOOTP_USB_INIT);

    // Initialise serial communications and USB early so the host PC can enumerate the USB device
    // during any subsequent wait loops (ESP_HS sync, Core 1 FIFO).
    initSerial();
    tusb_init();
    #ifdef INCLUDE_DBGSH
    dbgshInit();
    #endif

    bootStage(BOOTP_ESP_HS_SYNC);
    // On power up, synchronise with the ESP32: wait for it to pull HS LOW, which indicates it has
    // booted and configured HS as an output. Timeout after 5 seconds to prevent a permanent hang if
    // the ESP32 is slow or stuck. tud_task() is called during the wait to keep USB enumerable.
    if (resetCause & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS))
    {
        gpio_init(PIN_ESP_HS);
        gpio_pull_up(PIN_ESP_HS);
        gpio_set_dir(PIN_ESP_HS, GPIO_IN);
        for (int hsTimeoutMs = 5000; gpio_get(PIN_ESP_HS) == 1 && hsTimeoutMs > 0; hsTimeoutMs--)
        {
            tud_task();
            sleep_ms(1);
            if ((hsTimeoutMs % 1000) == 0)
                watchdog_update();
        }
    }

    // Launch Core 1 FIRST, exactly as BaseZ80 does. Core 1 now reads its machine config from FLASH
    // (M6502CPU_cpu_init -> M6502CPU_configFromJSON) with NO ESP/SD access, so it no longer depends on
    // the ESP link being up — this is the fix for the config-from-SD boot loop. Reset Core 1 to a clean
    // state first (after an AIRCR reset it may not have finished its bootrom parking sequence).
    bootStage(BOOTP_CORE1_LAUNCH);
    multicore_reset_core1();
    sleep_ms(10);
    multicore_launch_core1(core1Main);

    // Wait until Core 1 signals it is up (10s timeout; pump tud_task so USB stays enumerable).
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
            // Keep the USB bridge and the debug shell alive so the fault can be looked at (the
            // 6512 bring-up: Core 1 blocked in its first bus cycle waiting for a clock that was
            // on another pin, and the shell was the only way to see the PIO state).
            while (true)
            {
                watchdog_update();
                pollUSBtoUART();
                #ifdef INCLUDE_DBGSH
                dbgshPoll(m6502CPU);
                #endif
            }
        }
    }

    // Core 1 is up and running the 6502 from flash config — start the execution stall monitor.
    M6502CPU_stallMonStart(m6502CPU);

    // Now bring up the ESP32 link for runtime file services (disk/ROM loads), gated on Core 1 being up,
    // mirroring BaseZ80. Core 1 never touches FSPI.
    bootStage(BOOTP_FSPI_INIT);
    bool fspiOk = (coreFlag == 1) && FSPI_init();
    bootStage(BOOTP_ESP_INIT);
    bool espOk = fspiOk && ESP_init();
    if (!fspiOk || !espOk)
    {
        debugf("Failed to initialise FSPI/ESP.\r\n");

        while (true)
        {
            watchdog_update();
            pollUSBtoUART();
        }
    }

    bootStage(BOOTP_USB_POLL);
    for (int idx = 0; idx < 10000; idx++)
    {
        pollUSBtoUART();
    }

    // Tell the ESP32 to reinitialise its SPI slave via OOB (UART), then send a NOP flush to unblock
    // the ESP32's spi_slave_transmit so it can process the request. This runs on ALL reset types:
    //  - The OOB sets g_spi_clear_requested in the ESP32's IO task.
    //  - The NOP flush completes any stuck SPI transaction on the ESP32.
    //  - When spi_slave_transmit returns, CommandProcessor sees the flag and calls spi_slave_free +
    //    fspi.init() for a clean SPI slave.
    //  - On POR the ESP32 is still booting, so the OOB/NOP time out harmlessly — it boots with a
    //    fresh SPI slave anyway.
    bootStage(BOOTP_OOB_SEND);
    {
        debugf("SPI: Sending OOB SPI clear...\r\n");
        FSPI_sendOOB(FSPI_OOB_CMD_RESET_INPUT);
        sleep_ms(50);  // Give the OOB time to arrive via UART.
        watchdog_update();

        for (int flush = 0; flush < 3; flush++)
        {
            watchdog_update();
            // Only attempt if HS is HIGH (ESP32 SPI armed). If HS is LOW there is no point burning
            // 3s per timeout.
            if (!gpio_get(PIN_ESP_HS))
            {
                debugf("SPI: flush[%d] HS=0 skipped (ESP32 not ready)\r\n", flush);
                sleep_ms(500);
                continue;
            }
            uint32_t payloadLen = 0;
            uint8_t *r = FSPI_sendBinaryCmd(IPCF_CMD_NOP, "", IPCF_NOP_ACKCAP, 0, 0, 0, NULL, 0, &payloadLen);   // no ack: a command here is ignored, so it is re-sent.
            debugf("SPI: flush[%d] HS=%d result=%s\r\n", flush, gpio_get(PIN_ESP_HS), r ? "OK" : "FAIL");
            sleep_ms(200);  // Give the ESP32 time to reinit its SPI slave after the flag.
        }
    }

    debugf("Freq:%dHz, psramFreq:%d, voltage:%d, ver:%s build:%s %s\r\n", cpuFreq, psramFreq, voltage, romID.version, BUILD_TIMESTAMP, BUILD_GITHASH);

    // A deliberate reboot (config-apply / partition switch / FW-update all call watchdog_reboot())
    // is NOT a hang — report it plainly, with no misleading "hung at stage" banner or history dump.
    if (prevWasForced)
    {
        debugf("*** Reboot — forced (config-apply / partition switch / FW-update), reason=0x%lX ***\r\n", wdReason);
    }
    // Show the previous boot's progress only if this was a real (TIMER) watchdog hang.
    else if (prevWasWatchdog && prevMagic == BOOTP_MAGIC)
    {
        static const char *stageNames[] = {
            [0]                   = "UNKNOWN",
            [BOOTP_START]         = "START",
            [BOOTP_CLK_SET]       = "CLK_SET",
            [BOOTP_PSRAM_INIT]    = "PSRAM_INIT",
            [BOOTP_PSRAM_OK]      = "PSRAM_OK",
            [BOOTP_STDIO_INIT]    = "STDIO_INIT",
            [BOOTP_PIO_INIT]      = "PIO_INIT",
            [BOOTP_M6502_INIT]    = "M6502_INIT",
            [BOOTP_USB_INIT]      = "USB_INIT",
            [BOOTP_USB_POLL]      = "USB_POLL",
            [BOOTP_ESP_HS_SYNC]   = "ESP_HS_SYNC",
            [BOOTP_CORE1_LAUNCH]  = "CORE1_LAUNCH",
            [BOOTP_CORE1_WAIT]    = "CORE1_WAIT",
            [BOOTP_FSPI_INIT]     = "FSPI_INIT",
            [BOOTP_ESP_INIT]      = "ESP_INIT",
            [BOOTP_OOB_SEND]      = "OOB_SEND",
            [BOOTP_MAIN_LOOP]     = "MAIN_LOOP",
            [BOOTP_ML_POLL_USB]   = "ML:POLL_USB",
            [BOOTP_ML_INTERCORE]  = "ML:INTERCORE",
            [BOOTP_ML_SPI_NOP]    = "ML:SPI_NOP",
            [BOOTP_ML_SPI_CMD]    = "ML:SPI_CMD",
            [BOOTP_ML_INF]        = "ML:INF",
            [BOOTP_ML_TASKS]      = "ML:TASKS",
            [BOOTP_ML_LOOP_END]   = "ML:LOOP_END",
            [BOOTP_CFG_READ]      = "CFG:READ",
            [BOOTP_CFG_CPUMODEL]  = "CFG:CPUMODEL",
            [BOOTP_CFG_BUFFERS]   = "CFG:BUFFERS",
            [BOOTP_CFG_DRIVERS]   = "CFG:DRIVERS",
            [BOOTP_IC_DEQUEUE]    = "IC:DEQUEUE",
            [BOOTP_IC_FD_LOAD]    = "IC:FD_LOAD",
            [BOOTP_IC_QD_LOAD]    = "IC:QD_LOAD",
            [BOOTP_IC_RF_LOAD]    = "IC:RF_LOAD",
            [BOOTP_IC_FILE_LOAD]  = "IC:FILE_LOAD",
            [BOOTP_IC_FILE_WRITE] = "IC:FILE_WRITE",
            [BOOTP_IC_RESPONSE]   = "IC:RESPONSE",
            [BOOTP_IC_DONE]       = "IC:DONE",
        };
        const char *name = (prevStage <= BOOTP_STAGE_MAX && stageNames[prevStage]) ? stageNames[prevStage] : "INVALID";
        debugf("*** WATCHDOG RESET — previous boot hung at stage 0x%02lX (%s), reason=0x%lX (%s), resetCause=0x%08lX[sticky] ***\r\n",
               prevStage, name, wdReason,
               (wdReason & WATCHDOG_REASON_TIMER_BITS) ? "TIMER" : (wdReason & WATCHDOG_REASON_FORCE_BITS) ? "FORCE" : "?", prevRstCause);

        // Dump the boot attempt history (oldest first).
        debugf("    Boot attempt history (oldest -> newest):\r\n");
        for (int h = 0; h < 4; h++)
        {
            uint32_t hist = watchdog_hw->scratch[BOOTP_SCR_HIST0 + h];
            if (hist == 0)
                continue;
            uint8_t hAttempt = (hist >> 28) & 0xF;
            uint8_t hStage = (hist >> 20) & 0xFF;
            uint32_t hRstCause = hist & 0xFFFFF;
            const char *hName = (hStage <= BOOTP_STAGE_MAX && stageNames[hStage]) ? stageNames[hStage] : "INVALID";
            debugf("    [%d] attempt=%d stage=0x%02X (%s) resetCause=0x%05lX\r\n", h, hAttempt, hStage, hName, hRstCause);
        }
        // Show SPI diagnostics from the last failed boot (counters from FSPI.c, breadcrumbs from the
        // intercore FD_LOAD path). bc=FDRS pins how far a floppy-load got before the watchdog fired.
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

    // Show the bootloader's boot decision from scratch[4] (set by the bootloader before branchToApp).
    {
        uint32_t blDecision = watchdog_hw->scratch[BOOTP_SCR_SPIDIAG];
        if ((blDecision & 0xFFFF0000) == 0xB0070000)
            debugf("    Bootloader: BRANCH to app %d\r\n", blDecision & 0xFF);
        else if ((blDecision & 0xFFFF0000) == 0xFA110000)
            debugf("    Bootloader: VALIDATION FAILED for app %d\r\n", blDecision & 0xFF);
        else if ((blDecision & 0xFFFF0000) == 0xBAD00000)
            debugf("    Bootloader: PRE-CHECK FAILED for app %d\r\n", blDecision & 0xFF);
    }
    watchdog_hw->scratch[BOOTP_SCR_SPIDIAG] = 0;  // Reclaimed for diagnostics from here on.

    // Check PSRAM for fault diagnostic data from a previous boot's crash. The fault handler writes
    // to PSRAM_DIAG_ADDR (0x117FFF00) which survives watchdog resets, so this captures faults that
    // occurred before USB was ready.
    {
        volatile uint32_t *psramDiag = (volatile uint32_t *) 0x157FFF00;   // Uncached, as FaultHandlers.c.
        if (psramDiag[0] == 0xFA017000)  // PSRAM_DIAG_MAGIC
        {
            static const char *faultNames[] = {"?", "HardFault", "MemManage", "BusFault", "UsageFault"};
            uint32_t ftype = psramDiag[1];
            const char *fname = (ftype >= 1 && ftype <= 4) ? faultNames[ftype] : "Unknown";
            debugf("*** PREVIOUS BOOT FAULT (%s on core %lu) ***\r\n", fname, psramDiag[15]);
            debugf("    PC=0x%08lX LR=0x%08lX SP=0x%08lX\r\n", psramDiag[2], psramDiag[3], psramDiag[4]);
            debugf("    R0=0x%08lX R1=0x%08lX R2=0x%08lX R3=0x%08lX\r\n", psramDiag[5], psramDiag[6], psramDiag[7], psramDiag[8]);
            debugf("    R12=0x%08lX PSR=0x%08lX CFSR=0x%08lX HFSR=0x%08lX\r\n", psramDiag[9], psramDiag[10], psramDiag[11], psramDiag[12]);
            debugf("    BFAR=0x%08lX MMFAR=0x%08lX\r\n", psramDiag[13], psramDiag[14]);
            // Stack window (40 words above the exception frame) - the caller history that led
            // to the fault; values in flash/RAM code ranges are return-address candidates.
            for (int sw = 0; sw < 40; sw += 4)
                debugf("    stk[%02d] %08lX %08lX %08lX %08lX\r\n", sw,
                       psramDiag[16 + sw], psramDiag[17 + sw], psramDiag[18 + sw], psramDiag[19 + sw]);
            psramDiag[0] = 0;  // Clear so it is not shown again.
        }
    }

    // Dump any PSRAM boot log from a previous failed boot (before USB was ready).
    dump_plog();

    // (Old sign-on banner printVersionInfo() removed — BaseZ80 does not print it in main(); the
    // "Freq:...ver:..." line below is the common version line.)

    // Send the version information to the ESP32 so the web GUI has it as early as possible.
    ESP_sendVersionInfo(m6502CPU);

    // NOTE: the machine config read, CPU-model (6502/6512) selection, driver init and host reset now all
    // run on Core 1 in M6502CPU_cpu_init() from FLASH (see core1Main), and Core 1 was already launched
    // above — before FSPI — mirroring BaseZ80. The old Core-0 SD config read + Core-1-launched-last block
    // was removed as part of the BaseZ80 re-sync (it was the cause of the config-from-SD boot loop).

    // SPI resync: the boot NOP flush runs before the ESP32 SPI slave is ready (HS=0), and the
    // banner / config read takes several seconds. By now the ESP32 has armed its SPI slave but the
    // first buffer may be stale (all zeros). Drain it with a few NOP attempts so the main loop
    // starts clean.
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
            break;  // SPI link is good.
        sleep_ms(200);
    }

    // Virtual device framework: Core 0 owns the free-running chip work (CTC/8253 counters) through a
    // hardware alarm, so the 6502 hot path carries none of it. A no-op when no such device is configured.
    devicesStartCore0Tick();

    bootStage(BOOTP_MAIN_LOOP);
    // POWER-ON-RESET SUPERVISOR: Core 0's service init (FSPI/ESP/OOB above) is now complete -
    // release Core 1's 6502, which has been holding the host in /RES since cpu_init. At cold
    // power-on the first OS boot used to race this init (ESP resync + config work stalled the
    // core for 100-460ms slices and the boot derailed into a tight loop - LA-proven, no banner
    // until BREAK). A real machine's reset supervisor holds /RES until power/services are stable;
    // this is the same discipline. Warm resets (BREAK) are unaffected - the flag is already set.
    g_servicesReady = 1;
    debugf("Online.\r\n");
    plogf("ML>");
    // (M6502CPU_stallMonStart already called right after Core 1 came online, above.)

    #ifdef TEST_GPIO
    test_GPIO();
    #endif

    // Permanent loop, servicing USB/UART for debug/message output along with all regular tasks as
    // we don't have a scheduler installed, so it is done manually. Core 1 is permanently dedicated
    // to the MOS6502, Core 0 is for service tasks.
    while (true)
    {
        // Kick the watchdog to prevent an automatic reset.
        watchdog_update();

        // Poll the serial / usb devices, xfer between as necessary and listen out for firmware
        // update requests.
        bootStage(BOOTP_ML_POLL_USB);
        pollUSBtoUART();

        // Report anything the execution stall monitor has found. Done here rather than in its timer
        // callback because that is an IRQ and debugf takes a mutex this loop may be holding.
        M6502CPU_stallMonPoll(m6502CPU);

        #ifndef INCLUDE_DBGSH
        // TRUE-SPEED TICKER (non-DBGSH only): this build has no shell, but the retire counters
        // are always-on - print a cpustat-equivalent line every 10s so the LEAN build's real
        // speed is measurable without the debug build's per-instruction instrumentation tax
        // (STAT_INC checks + trace-byte capture, ~4-6% of the run loop). Costs Core 0 a division
        // every 10s and Core 1 nothing.
        {
            extern volatile uint32_t g_m6502InstrCount, g_m6502CycleCount;
            static uint32_t tickMs = 0, lastI = 0, lastC = 0;
            uint32_t nowT = to_ms_since_boot(get_absolute_time());
            if (tickMs == 0)
                tickMs = nowT;
            else if (nowT - tickMs >= 10000)
            {
                uint32_t di = g_m6502InstrCount - lastI, dc = g_m6502CycleCount - lastC;
                lastI += di; lastC += dc;
                uint32_t el = nowT - tickMs; tickMs = nowT;
                uint32_t ips = (uint32_t)((uint64_t) di * 1000u / el);
                uint32_t cps = (uint32_t)((uint64_t) dc * 1000u / el);
                uint32_t hostHz = m6502CPU && m6502CPU->hostClkHz ? m6502CPU->hostClkHz : 2000000u;
                // Mode + pacing: VIRTUAL (a driver's RAM window armed) and its speed setting, so the
                // figure can be read against what was asked for ("real" caps it near 100%).
                static const char *paceName[2] = { "max", "real" };
                debugf("cpu: %lu instr/s, %lu emu-cyc/s, speed=%lu%% of real (%s%s)\r\n",
                       (unsigned long) ips, (unsigned long) cps,
                       (unsigned long) ((uint64_t) cps * 100u / hostHz),
                       g_virtRamHi ? "VIRTUAL, speed " : (g_paceMul ? "PHYSICAL, locked" : "PHYSICAL"),
                       g_virtRamHi ? paceName[g_paceMul ? 1 : 0] : "");
            }
        }
        #endif

        #ifdef INCLUDE_DBGSH
        // Poll the debug shell on CDC channel 1.
        dbgshPoll(m6502CPU);
        #endif

        // Process any inter core commands, ie. requests for ESP32 services such as files.
        bootStage(BOOTP_ML_INTERCORE);
        processInterCoreCommands();
        if (g_core0ServiceHook)
            g_core0ServiceHook();                     // virtual devices with a Core 0 side (Econet UDP).

        // Poll the ESP32 for reverse commands every 100 ms via an SPI NOP, and send the version /
        // status payload every 5 seconds.
        bootStage(BOOTP_ML_SPI_NOP);
        {
            static uint32_t lastNopMs = 0;
            static uint32_t lastInfoMs = 0;
            extern volatile uint8_t g_espPollEnable;   // dbgsh 'esppoll' bisect switch (usb_bridge.c).
            if (!g_espPollEnable)
            {
                lastNopMs = lastInfoMs = to_ms_since_boot(get_absolute_time());
            }
            static char spiCmd[IPCF_FILENAME_LEN];
            uint32_t nowMs = to_ms_since_boot(get_absolute_time());
            bool infDue = (nowMs - lastInfoMs >= 5000);

            if (nowMs - lastNopMs >= 100 && !infDue)
            {
                lastNopMs = nowMs;
                ESP_pollNop(spiCmd, sizeof(spiCmd));
                bootStage(BOOTP_ML_SPI_CMD);
                processSPICommands(spiCmd);
            }
            if (infDue)
            {
                bootStage(BOOTP_ML_INF);

                // Effective 6502 emulation speed from the RETIRED-CYCLE counter (M6502.c, flushed per
                // m6502_run). The old slice counter assumed M6502_CYCLES_PER_LOOP per slice, which a
                // paced VIRTUAL-mode slice does not always run (it ends early for an interrupt), so it
                // overstated. A single aligned 32-bit read is atomic on ARM.
                extern volatile uint32_t g_m6502CycleCount;
                static uint32_t prevCyc = 0;
                static uint32_t prevMs = 0;
                uint32_t curCyc = g_m6502CycleCount;
                if (nowMs > prevMs)
                {
                    uint32_t deltaCyc = curCyc - prevCyc;     // Handles 32-bit wrap.
                    uint32_t deltaMs = nowMs - prevMs;
                    if (deltaMs > 0)
                        m6502CPU->emulSpeedHz = (uint32_t) ((uint64_t) deltaCyc * 1000ULL / deltaMs);
                }
                prevCyc = curCyc;
                prevMs = nowMs;

                lastInfoMs = nowMs;
                ESP_sendVersionInfo(m6502CPU);
            }
        }

        // Run any repeating tasks, sufficiently spaced out.
        bootStage(BOOTP_ML_LOOP_END);
        switch (--taskCount)
        {
        // A single-shot startup task can be added at any point in the count down from 1000000 to 101.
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
    M6502CPU_deinit(m6502CPU);

    // Should never reach here.
    __builtin_unreachable();
}
