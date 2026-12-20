/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            flash_ram.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Flash RAM control and layout.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the flash ram definition.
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
#ifndef FLASH_RAM_H_
#define FLASH_RAM_H_

// ------------------------------------------------------------------------------------------------------
// FlashRAM (16M) organisation.
//
// - 0x10000000 - 0x1001FFFF   = Bootloader      128K     Bootloader App, boots active application.
// - 0x10020000 - 0x1051FFFF   = App 1             5M     Application 1
// - 0x10520000 - 0x10A1FFFF   = App 2             5M     Application 2
// - 0x10A20000 - 0x10C9FFFF   = App Config 1    2.5M     Config data (ROMS) for Application 1
// - 0x10CA0000 - 0x10F1FFFF   = App Config 2    2.5M     Config data (ROMS) for Application 2
// - 0x10F20000 - 0x10FFEFFF   = Config          892K     General configuration/scratch pad.
// - 0x10FFF000 - 0x11000000   = Partition Table   4K     Partition Table
// ------------------------------------------------------------------------------------------------------

// Application program offset in flash (128*1024). Exclude the physical address as definition is used for Flash manipulation routines.
// This should agree with the linker script for the application program. - See main_memmap.ld FLASH origin/size.
//#define FLASH_APP_PROGRAM_OFFSET                  FW_BOOTLOADER_SIZE

// Number of applications in Flash. App 0 = bootloader.
#define FLASH_APP_MAX_INSTANCES         3
#define FLASH_APP_BOOTLOADER            0
#define FLASH_APP_INSTANCE1             1
#define FLASH_APP_INSTANCE2             2

// Sizes.
#define FLASHHDR_LICENSE_SIZE           10
#define FLASHHDR_AUTHOR_SIZE            30
#define FLASHHDR_DESCRIPTION_SIZE       80
#define FLASHHDR_VERSION_SIZE           10
#define FLASHHDR_VERSIONDATE_SIZE       20
#define FLASHHDR_COPYRIGHT_SIZE         80
#define FLASH_APP_PERSIST_BLOCKS        4
#define FLASH_MAX_ROM_FILENAME_SIZE     256                          // Maximum size of a ROM filename including path.
#define FLASH_MAX_ROM_IMAGES            64                           // Maximum number of ROMS which can be stored in FlashRAM (subject to space).
#define FLASH_MAX_ROM_IMAGE_SIZE        (512 * 1024)                 // Maximum single ROM image size.
#ifndef FLASH_SECTOR_SIZE
#define FLASH_SECTOR_SIZE               (4 * 1024)                   // Same as FW_SECTOR_SIZE but may not be defined in all includes.
#endif
#define FLASH_APP_MAX_JSON_SIZE         (64 * 1024)                  // 64K to store minified JSON configuration.
//
#define FLASH_APP_BOOTLOADER_SIZE       (128 * 1024)                 // 128K Bootloader App.
#define FLASH_APP_SIZE                  (5 * 1024 * 1024)            // 5MB per App.
#define FLASH_APP_CONFIG_SIZE           ((2 * 1024 * 1024) + \
                                         (512 * 1024))               // 2.5MB configuration storage per App.
#define FLASH_CONFIG_HEADER_SIZE        FLASH_SECTOR_SIZE + \
                                        (FLASH_APP_PERSIST_BLOCKS * FLASH_SECTOR_SIZE)
#define FLASH_CONFIG_SIZE               (892 * 1024)                 // 892K Config, Spare or Scratch space.
#define FLASH_APP_CONFIG_HEADER_SIZE    FLASH_SECTOR_SIZE + \
                                        FLASH_APP_MAX_JSON_SIZE + \
                                        (FLASH_MAX_ROM_IMAGES * FLASH_MAX_ROM_FILENAME_SIZE) + \
                                        (FLASH_APP_PERSIST_BLOCKS * FLASH_SECTOR_SIZE)
#define FLASH_PARTITION_SIZE            (4 * 1024)                   // 4K partition.
#define FLASH_APP_PARTITION_SIZE        (4 * 1024)                   // 4K partition for each application config.
/*
#define FLASH_APP_DATA_SIZE                       FLASH_APP_CONFIG_SIZE - (FLASH_APP_MAX_JSON_SIZE - \
                                                                           (FLASH_APP_PERSIST_BLOCKS * FLASH_SECTOR_SIZE)\
                                                                          )
*/

// Addresses in the FlashRAM according to above memory map. Values are coded as this header is shared with the ESP32 which has no
// knowledge of the rp2350.h configurations.
#define FLASH_RAM_BASE                   0x10000000
#define FLASH_APP_BOOTLOADER_ADDR        FLASH_RAM_BASE
#define FLASH_APP_START_ADDR             0x10020000
#define FLASH_APP_START_CONFIG_ADDR      0x10A20000
#define FLASH_START_CONFIG_ADDR          0x10F20000
#define FLASH_START_PARTITION_TABLE_ADDR 0x10FFF000

// Addresses in the FlashRAM relative to the FlashRAM base at 0.
#define FLASH_APP_BOOTLOADER_POS         0
#define FLASH_APP_START_POS              (FLASH_APP_START_ADDR - FLASH_APP_BOOTLOADER_ADDR)
#define FLASH_APP_START_CONFIG_POS       (FLASH_APP_START_CONFIG_ADDR - FLASH_APP_BOOTLOADER_ADDR)
#define FLASH_START_CONFIG_POS           (FLASH_START_CONFIG_ADDR - FLASH_APP_BOOTLOADER_ADDR)
#define FLASH_START_PARTITION_TABLE_POS  (FLASH_START_PARTITION_TABLE_ADDR - FLASH_APP_BOOTLOADER_ADDR)
 
// BBC driver non-volatile region: CMOS + sideways-RAM images persisted IN FLASH (config option
// "persist":"flash" - the battery-backed-Master experience: content is XIP-readable at driver
// init, before the host CPU runs, so no async load and no restore reboot). ONE REGION PER APP
// PARTITION (indexed by t_FlashPartitionHeader.activeApp, 1..MAX-1), carved from the TAIL of
// the spare config region directly below the partition table: partition 1's region sits lowest,
// the last partition's ends at the table. Each region: 1 meta sector (magic, valid mask,
// 64-byte CMOS) + 16 x 16K sideways-RAM slots = 260K; two regions = 520K, against ~872K spare
// (the global t_FlashConfigHeader at the region's head is only 20K).
#define FLASH_BBC_NV_SECTORS             (1 + (16 * 4))
#define FLASH_BBC_NV_SIZE                (FLASH_BBC_NV_SECTORS * FLASH_SECTOR_SIZE)
#define FLASH_BBC_NV_ADDR(app)           (FLASH_START_PARTITION_TABLE_ADDR - \
                                          ((FLASH_APP_MAX_INSTANCES - (app)) * FLASH_BBC_NV_SIZE))
#define FLASH_BBC_NV_POS(app)            (FLASH_BBC_NV_ADDR(app) - FLASH_RAM_BASE)
// The union of all per-partition NV regions - the write handler's validity window.
#define FLASH_BBC_NV_POS_FIRST           FLASH_BBC_NV_POS(FLASH_APP_INSTANCE1)
#define FLASH_BBC_NV_POS_END             (FLASH_START_PARTITION_TABLE_ADDR - FLASH_RAM_BASE)

// Flash header offset in flash - last sector in FlashRAM.
#define FLASH_HEADER_OFFSET              (PICO_FLASH_SIZE_BYTES - FLASH_PARTITION_SIZE)

// Boot mode flag indicator.
#define FLASH_APP_BOOT_MODE_BOOTLOADER   0x00
#define FLASH_APP_BOOT_MODE_APPLICATION  0xF7

// Position of the application signature in the Flash binary image.
#define FLASH_APP_CONFIGURED_FLAG        0xAAFF5500
#define FLASH_APP_SIG_POS                0x124
#define FLASH_APP_SIG_BYTE_1             0xF2
#define FLASH_APP_SIG_BYTE_2             0xEB
#define FLASH_APP_SIG_BYTE_3             0x88
#define FLASH_APP_SIG_BYTE_4             0x71

// ------------------------------------------------------------------------------------------------------
// FlashRAM (16M) organisation.
//
// - 0x10000000 - 0x1001FFFF   = Bootloader      128K     Bootloader App, boots active application.
// - 0x10020000 - 0x1051FFFF   = App 1             5M     Application 1
// - 0x10520000 - 0x10A1FFFF   = App 2             5M     Application 2
// - 0x10A20000 - 0x10C9FFFF   = App Config 1    2.5M     Config data for Application 1
// - 0x10CA0000 - 0x10F1FFFF   = App Config 2    2.5M     Config data for Application 2
// - 0x10F20000 - 0x10FFEFFF   = Config          892K     General configuration/scratch pad.
// - 0x10FFF000 - 0x11000000   = Partition Table   4K     Partition Table
// ------------------------------------------------------------------------------------------------------

// Boot table entry description for one application.
typedef struct
{
    uint32_t addr;                                // Execution address of application.
    uint32_t size;                                // Size of application in bytes.
    uint32_t chksum;                              // Checksum of application image.
    uint32_t cfgAddr;                             // Storage address of instance configuration data.
    uint32_t cfgSize;                             // Size of instance configuration data.
    char license[FLASHHDR_LICENSE_SIZE];          // License string of application.
    char author[FLASHHDR_AUTHOR_SIZE];            // Author string of application.
    char description[FLASHHDR_DESCRIPTION_SIZE];  // Description string of application.
    char version[FLASHHDR_VERSION_SIZE];          // Version string of application.
    char versionDate[FLASHHDR_VERSIONDATE_SIZE];  // Version Date String of application.
    char copyright[FLASHHDR_COPYRIGHT_SIZE];      // Copyright string of application.
} t_FlashPartitionInstance;

// Flash partition table.
typedef struct
{
    uint32_t configured;  // ID = 0xAAFF5500
    uint8_t bootMode;     // F7 - Boot application, /= F7 - Bootloader.
    uint8_t activeApp;    // Active application.
    t_FlashPartitionInstance config[FLASH_APP_MAX_INSTANCES];
} t_FlashPartitionHeader;

// Maximum size of the active driver summary string sent via INF IPC.
// Format: "DriverName(V/P) InterfaceName(V/P) ..."  e.g. "MZ700(V) RFS(V)"
#define FLASHHDR_DRIVER_SUMMARY_SIZE    128

// Max size of the CMT virtual-tape queue string sent via INF IPC (web GUI cassette dropdown).
// Format: "<active>|<count>|<file0>|<file1>|..."  (empty if no CMT interface active).
#define FLASHHDR_CMT_QUEUE_SIZE         512
#define FLASHHDR_FLOPPY_NAME_SIZE       64     // INF: mounted floppy image name per GUI slot.

// Extended INF payload — partition header + runtime core config + active drivers.
// Sent by RP2350 ESP_sendVersionInfo, received by ESP32 storeRP2350Info.
typedef struct
{
    t_FlashPartitionHeader header;
    int32_t cpufreq;    // RP2350 CPU frequency in Hz (0 = default)
    int32_t psramfreq;  // PSRAM SPI frequency in Hz (0 = default)
    int32_t voltage;    // Core voltage setting (VREG enum)
    uint32_t flashSize; // RP2350 Flash size in bytes (from PICO_FLASH_SIZE_BYTES)
    uint32_t psramSize; // RP2350 PSRAM size in bytes (from psram_init)
    uint32_t hostClkHz;   // Measured host clock frequency in Hz (GPIO35 at boot)
    uint32_t emulSpeedHz; // Effective Z80 emulation speed in Hz
    char driverSummary[FLASHHDR_DRIVER_SUMMARY_SIZE]; // Active drivers and interfaces (human-readable)
    int32_t floppyDrives; // Floppy drives the active FDC exposes (0 = unknown). ESP32 extracts it by offsetof.
    char cmtQueue[FLASHHDR_CMT_QUEUE_SIZE]; // CMT virtual-tape queue "<active>|<count>|<file0>|..." (empty if no CMT).
    int32_t quickDiskDrives; // Quick Disk (QD) drives the active QD interface exposes when VIRTUAL (0 = none/physical).
    int32_t cmtActive;    // 1 = a virtual CMT interface is present (explicit flag, not derived from cmtQueue), else 0.
    int32_t fddMode;      // Runtime deck mode of the virtual-configured FDC: 0 = virtual, 1 = real passthrough.
    int32_t qdMode;       // Runtime deck mode of the virtual-configured QD unit: 0 = virtual, 1 = real passthrough.
    int32_t floppySides;  // Sides per virtual floppy drive the FDC exposes (1, or 2 = the web GUI offers Side A/B slots).
    // Mounted image per web-GUI floppy slot (0 = drive 0 side A, 1 = drive 1 side A, 2 = drive 0 side B,
    // 3 = drive 1 side B), SD-relative path, empty = no image. Only meaningful when floppyNamesValid is
    // 1: FDCs that stream whole images through the read-floppy command (the picoZ80 hosts) leave it 0
    // and the ESP32 keeps learning the names from that traffic as before.
    int32_t floppyNamesValid;
    char    floppyFile[4][FLASHHDR_FLOPPY_NAME_SIZE];
    int32_t cpuFamily;    // Firmware family: 1 = picoZ80 (Z80), 2 = pico6502 (6502), 3 = pico6809 (6809/6309). 0/absent = unknown (old firmware).
    int32_t dbeOverride;  // pico6502: what the persona's "dbeoverride" resolved to (1 = DBE ignored, the ESP32 asserts
                          // DBE_OVR; 0 = the host's DBE is honoured). -1/absent = not applicable (Z80, old firmware):
                          // the ESP32 leaves DBE_OVR low. The RP2350 keeps the same value in t_M6502CPU.dbeOverride.
    // Virtual Winchester (pico6502 BBC-SCSI / IDE card) for the web GUI "Hard Disc" menu. hdDrives = drive
    // slots the card offers (0 = no card / old firmware -> menu hidden), hdMode 0 = virtual, 1 = real
    // passthrough (the window is left to the host's own hardware), hdChip 0 = Acorn SCSI, 1 = 8-bit IDE.
    // hdFile[n] = SD-relative image path configured for ADFS drive :n ("" = empty slot).
    int32_t hdDrives;
    int32_t hdMode;
    int32_t hdChip;
    char    hdFile[4][FLASHHDR_FLOPPY_NAME_SIZE];
    int32_t ramDiscs;     // RAM discs mounted (floppy + Winchester "ram:" slots): the web GUI offers "Save RAM discs" while > 0.
    int32_t prnMode;      // Virtual printer: 0 = none, 1 = virtual (spooling), 2 = real (the host's own port). Web GUI Printer menu.
    int32_t prnJobs;      // Print jobs spooled since boot.
    // Virtual teletext adapter (pico6502 BBC-TTX) for the web GUI "Teletext" menu: ttxChannels = channels the
    // card offers (0 = no card / old firmware -> menu hidden), ttxChannel = the one the Teletext ROM has tuned
    // (control latch bits 0-1), ttxFile[n] = the source of channel n (SD-relative path or tcp://..., "" = no signal).
    int32_t ttxChannels;
    int32_t ttxChannel;
    char    ttxFile[4][FLASHHDR_FLOPPY_NAME_SIZE];
    // Virtual Master CMOS/RTC (pico6502 BBC-Master "cmos": "virtual") for the web GUI "Master CMOS" page: cmosMode
    // 0 = none (page hidden / old firmware), 1 = virtual on a Model B host (no chip to copy), 2 = virtual on a real
    // Master, 3 = 2 and still learning from the chip; cmosClockSrc 0 = the registers (free-running), 1 = the ESP32,
    // 2 = the MOS (*TIME=); cmosEpoch = the clock now (local time, seconds since 1970, unsigned); cmosLearned =
    // bytes copied from the chip this session; cmos[] = the 64 registers (0-9 clock, 10-13 A-D, 14-63 the settings).
    int32_t  cmosMode;
    int32_t  cmosClockSrc;
    uint32_t cmosEpoch;
    int32_t  cmosLearned;
    uint8_t  cmos[64];
    // Virtual ROM cartridge slot (pico6809 Dragon DragonDOS) for the web GUI "Cartridge" menu: cartSlots
    // 0 = no slot (menu hidden / old firmware), 1 = the persona has one; cartFile = the ROM in it
    // (SD-relative path, "" = empty - the host's own cartridge port is used).
    int32_t  cartSlots;
    char     cartFile[FLASHHDR_FLOPPY_NAME_SIZE];
} t_FlashInfoPayload;

// Structure to describe a single file stored in ROM. Indexed by its filename (matching a filename appearing in JSON including path)
// along with the size of the file (ROM image or program/data) and the address the image can be found within the ROM.
typedef struct
{
    char filename[FLASH_MAX_ROM_FILENAME_SIZE];  // Name of file stored in FlashRAM.
    uint32_t size;                               // Size of the image.
    uint32_t addr;                               // Address in FlashRAM where image is stored.
} t_ROMCfg;

// Definition of an application configuration storage.
// An application configuration is defined by a JSON structure on the SD card. As it takes time for the SD
// card to come online, the configuration is organised into this structure and saved within the FlashRAM.
// On boot up, all the config is immediately available, speeding up the online time of the CPU.
// -----------------------------------------------------------------------------------------------------------
// -
// - CPU Specific Block
// -    SRAM memptr Array
// -    PSRAM memPtr, memioPtr, ioPtr pointer Array
// -    t_Drivers array - this depicts the rom name and where the image is loaded.
// -    Number of ROM Images
// -    Array ROM Name, FlashPositionAddr, Size, RAMPositionAddr (non-driver defined images)
// -
// - Scratch sector
// -----------------------------------------------------------------------------------------------------------
struct s_FlashAppConfig
{
    // Array of Flash Sector blocks used for regular r/w to persist state info as needed.
    uint8_t persistBlock[FLASH_APP_PERSIST_BLOCKS][FLASH_SECTOR_SIZE];

    // Configuration signature - indicates if config is valid.
    uint32_t configured;  // ID = 0xAAFF5500

    // Minified configuration JSON, used on power up to configure the App.
    char configJSON[FLASH_APP_MAX_JSON_SIZE];

    // Core override values, if not 0 then these are used in preference to the core or default values
    // giving the app fine control on system parameters.
    int cpufreq;    // RP2350 Core Frequency
    int psramfreq;  // PSRAM Frequency
    int voltage;    // RP2350 Voltage

    // Store ROM descriptions in this header.
    // The remainder of the Application Config Data space is used for ROM/file data storage.
    int romCount;                         // Number of rom images stored.
    t_ROMCfg ROMS[FLASH_MAX_ROM_IMAGES];  // ROM descriptors, described a ROM image stored in FlashRAM.
};

// Define type as a Union for FlashAppConfigHeader to ensure size is padded to a multiple of FLASH_SECTOR_SIZE
typedef union
{
    struct s_FlashAppConfig s;
    uint8_t pad[FLASH_APP_CONFIG_HEADER_SIZE];
} t_FlashAppConfigHeader;

// Define type as a Union for FlashAppConfig to ensure size is padded to AppConfig block.
typedef union
{
    t_FlashAppConfigHeader t;
    uint8_t pad[FLASH_APP_CONFIG_SIZE];
} t_FlashAppConfig;

// Definition of Core (RP2350) configuration persistence,
struct s_FlashCoreConfig
{
    // Configuration signature - indicates if config is valid.
    uint32_t configured;  // ID = 0xAAFF5500

    int cpufreq;    // RP2350 Core Frequency
    int psramfreq;  // PSRAM Frequency
    int voltage;    // RP2350 Voltage
};

// Define type as a Union for FlashCoreConfig to ensure size is padded to a sector multiple size.
typedef union
{
    struct s_FlashCoreConfig s;
    uint8_t pad[FLASH_SECTOR_SIZE];
} t_FlashCoreConfig;

// Definition of the tzpuPico configuration.
// This structure stores any non-app data which is needed to persist across reboots/power cycles.
struct s_FlashConfigHeader
{
    // Array of Flash Sector blocks used for regular r/w to persist state info as needed.
    uint8_t persistBlock[FLASH_APP_PERSIST_BLOCKS][FLASH_SECTOR_SIZE];

    // Structure containing core configuration.
    t_FlashCoreConfig core;
};

// Define type as a Union for FlashConfigHeader to ensure size is padded to a multiple of FLASH_SECTOR_SIZE
typedef union
{
    struct s_FlashConfigHeader s;
    uint8_t pad[FLASH_CONFIG_HEADER_SIZE];
} t_FlashConfigHeader;

// Define type as a Union for FlashConfig to ensure size is padded to size allocated in Flash.
typedef union
{
    t_FlashConfigHeader t;
    uint8_t pad[FLASH_CONFIG_SIZE];
} t_FlashConfig;

// Definition of the Flash RAM as a structure. This can be overlaid to reference the correct locations in Flash.
typedef struct
{
    uint8_t bootloader[FLASH_APP_BOOTLOADER_SIZE];
    uint8_t app[FLASH_APP_MAX_INSTANCES - 1][FLASH_APP_SIZE];
    t_FlashAppConfig app_config[FLASH_APP_MAX_INSTANCES - 1];
    t_FlashConfig config;
    uint8_t partitionTable[FLASH_PARTITION_SIZE];
} t_FlashLayout;

// Verify sizes as layout is critical.
//char (*__test_struct_size)[sizeof( t_FlashAppConfig )] = 1;
_Static_assert(sizeof(t_FlashAppConfigHeader) <= FLASH_APP_CONFIG_HEADER_SIZE, "Flash App Config Header incorrect size");
_Static_assert(sizeof(t_FlashAppConfig) <= FLASH_APP_CONFIG_SIZE, "Flash App Config Data Region incorrect size");
_Static_assert(sizeof(t_FlashConfigHeader) <= FLASH_CONFIG_HEADER_SIZE, "Flash Config Header incorrect size");
_Static_assert(sizeof(t_FlashConfig) <= FLASH_CONFIG_SIZE, "Flash Config Region incorrect size");
_Static_assert(sizeof(t_FlashLayout) <= PICO_FLASH_SIZE_BYTES, "Flash Layout Region incorrect size");

#endif
