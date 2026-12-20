/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            SDCard.h
// Created:         Jan 2025
// Version:         v1.1
// Author(s):       Philip Smart
// Description:     Class definition to encapsulate the Espressif SD Card MMC Interface.
//                  v1.1: Binary IPC frame protocol for all read/write operations.
//                        Burst sector read/write (up to IPCF_MAX_SECTORS per transaction).
//                        32-sector LRU read cache to accelerate CPM/RFS sequential access.
//                        CRC32 via esp_rom_crc32_le().
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
//            v1.10 Mar 2025 - Binary IPC, burst, sector cache, CRC32.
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

#ifndef SDCARD_H
#define SDCARD_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <iostream>
#include <vector>
#include <map>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/spi_slave.h"
#include "esp_system.h"
#include "esp_log.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_vfs_fat.h"
#include <string>
#include <functional>
#include "FSPI.h"
#include "ipc_protocol.h"
#include "flash_ram.h"

// ---------------------------------------------------------------------------
// Sector read cache — 32 slots, FIFO eviction.
// Eliminates SD card reads for frequently re-read sectors (CPM directory,
// RFS partition table, etc.).
// ---------------------------------------------------------------------------
#define SECTOR_CACHE_SIZE 32
// On a single-sector cache miss, pre-read this many consecutive sectors in one
// fread() call and cache them all.  Sequential access patterns (CPM DIR, file
// loads) then hit the cache for sectors 1..N-1, eliminating per-sector
// file-open + SPI-round-trip overhead.  Must be <= SECTOR_CACHE_SIZE.
#define SECTOR_READAHEAD  8

// ---------------------------------------------------------------------------
// Open-file cache (Nov 2026). On FAT, opening a file walks its directory path and seeking into it walks
// its cluster chain from the first cluster - measured at 50-75 ms per request in a 100 MB MMB or a long
// teletext capture, when every request opened and closed the file. The files the RP2350 is using now
// stay open: read-only, so FAT fast seek (CONFIG_FATFS_USE_FASTSEEK) builds the cluster map once at
// open, until the first write reopens the handle read/write. A handle closes after SD_OPEN_IDLE_US (30 s:
// reopening a 100 MB image rebuilds its cluster map, ~50 ms, so a pause in a boot must not drop it)
// without use, and every handle closes before the web server changes the card (SD_closeCachedFiles()),
// so no file is replaced, renamed or deleted underneath one.
// ---------------------------------------------------------------------------
#define SD_OPEN_FILES     4
#define SD_OPEN_IDLE_US   30000000

struct t_OpenFile
{
    char name[IPCF_FILENAME_LEN];      // SD-relative path as the RP2350 sent it ("" = slot free)
    int fd;                            // POSIX descriptor, -1 = slot free
    bool rw;                           // opened read/write (no fast seek) rather than read-only
    uint32_t size;                     // file size, kept current across writes
    int64_t lastUs;                    // last use (esp_timer_get_time)
};

// Drop every cached open file and the sector cache - call before changing anything on the card.
void SD_closeCachedFiles(void);

struct t_SectorCacheEntry
{
    char filename[IPCF_FILENAME_LEN];  // File the sector belongs to
    uint32_t fileOffset;               // Byte offset (sector-aligned)
    uint8_t data[IPCF_SECTOR_SIZE];    // Cached sector data
    bool valid;                        // Entry is populated
};

// Define SD Card interface as a class to encapsulate all handling and methods.
class SDCard
{
#define NUMELEM(a)        (sizeof(a) / sizeof(a[0]))
#define SDCARD_VERSION    1.10
// The mount point is overridable so the pZ80sim host simulator can point the virtual SD card at a
// directory on the development machine; on the device it is always /sdcard.
#ifndef SD_CARD_MOUNT_POINT
#define SD_CARD_MOUNT_POINT "/sdcard"
#endif

  public:
    // Prototypes.
    SDCard(void);
    virtual ~SDCard(void) {};
    void init();
    bool deleteDir(const std::string &path);

    // Open-file cache upkeep: close handles idle for SD_OPEN_IDLE_US (the command loop), or all of them
    // and the sector cache (before the card is changed - see SD_closeCachedFiles()).
    void closeIdleFiles(void);
    void closeAllFiles(void);

    // ---------------------------------------------------------------------------
    // Binary IPC protocol handlers (v1.1)
    // All methods take the decoded command frame and the FSPI interface reference.
    // ---------------------------------------------------------------------------

    // Read entire file, streaming in IPCF_MAX_PAYLOAD chunks.
    bool readFileViaSPI(const t_IpcFrameHdr &frame, FSPI &fspi);

    // Read one 512-byte sector at frame.fileOffset.
    bool readSectorViaSPI(const t_IpcFrameHdr &frame, FSPI &fspi);

    // Read up to IPCF_MAX_SECTORS sectors in a single SPI transaction.
    bool readBurstViaSPI(const t_IpcFrameHdr &frame, FSPI &fspi);

    // Write entire file supplied by RP2350 (chunked).
    bool writeFileViaSPI(const t_IpcFrameHdr &frame, FSPI &fspi);

    // Write one sector at frame.fileOffset.
    bool writeSectorViaSPI(const t_IpcFrameHdr &frame, FSPI &fspi);

    // Write up to IPCF_MAX_SECTORS sectors in a single SPI transaction.
    bool writeBurstViaSPI(const t_IpcFrameHdr &frame, FSPI &fspi);

    // Store RP2350 firmware / partition info received via INF command.
    bool storeRP2350Info(const t_IpcFrameHdr &frame, FSPI &fspi);

    // Helper method to identify the sub class.
    const char *getClassName(const std::string &prettyFunction)
    {
        size_t colons = prettyFunction.find("::");
        if (colons == std::string::npos)
            return "::";
        size_t begin = prettyFunction.substr(0, colons).rfind(" ") + 1;
        size_t end = colons - begin;
        return (prettyFunction.substr(begin, end).c_str());
    }

    void replaceExt(std::string &fileName, const std::string &newExt)
    {
        std::string::size_type extPos = fileName.rfind('.', fileName.length());
        if (extPos != std::string::npos)
            fileName.replace(extPos + 1, newExt.length(), newExt);
    }

    template <typename E> constexpr typename std::underlying_type<E>::type to_underlying(E e) noexcept
    {
        return static_cast<typename std::underlying_type<E>::type>(e);
    }

    virtual float version(void)
    {
        return (SDCARD_VERSION);
    }

  protected:
  public:
    // Pointer to the WiFi object's rp2350FlashHeader — set after WiFi init so
    // storeRP2350Info() can write the INF payload directly there.
    t_FlashPartitionHeader *rp2350Header;
    // Mounted floppy image names from the last INF payload (SD-relative, per web-GUI slot) and
    // whether the firmware reported them at all (0 for hosts whose FDC streams whole images).
    bool rp2350FloppyNamesValid = false;
    char rp2350FloppyFile[4][64] = {};
    int32_t rp2350CpuFamily = 0;        // From INF: 1 = picoZ80, 2 = pico6502, 0 = not reported.
    int32_t rp2350DbeOverride = -1;     // From INF: 1 = assert DBE_OVR, 0 = release it, -1 = not reported (leave it low).
    int32_t rp2350HdDrives = 0;         // From INF: virtual Winchester slots (0 = no card -> web GUI hides the Hard Disc menu).
    int32_t rp2350HdMode = 0;           // From INF: Winchester deck mode, 0 = virtual, 1 = real passthrough.
    int32_t rp2350HdChip = 0;           // From INF: Winchester controller, 0 = Acorn SCSI, 1 = 8-bit IDE.
    char rp2350HdFile[4][64] = {};      // From INF: image per ADFS drive slot (SD-relative, "" = empty).
    int32_t rp2350RamDiscs = 0;         // From INF: RAM discs mounted (web GUI "Save RAM discs" while > 0).
    int32_t rp2350PrnMode = 0;          // From INF: virtual printer 0 none / 1 virtual / 2 real.
    int32_t rp2350PrnJobs = 0;          // From INF: print jobs spooled since boot.
    int32_t rp2350TtxChannels = 0;      // From INF: teletext adapter channels (0 = no card -> web GUI hides the Teletext menu).
    int32_t rp2350TtxChannel = 0;       // From INF: the channel the Teletext ROM has tuned.
    char rp2350TtxFile[4][64] = {};     // From INF: source per channel (SD-relative path or tcp://..., "" = no signal).
    int32_t  rp2350CmosMode = 0;        // From INF: virtual Master CMOS/RTC: 0 none, 1 virtual (Model B host), 2 virtual on a real Master, 3 = 2 + learning.
    int32_t  rp2350CmosClockSrc = 0;    // From INF: 0 registers, 1 ESP32, 2 the MOS.
    uint32_t rp2350CmosEpoch = 0;       // From INF: the Master's clock (local time, seconds since 1970).
    int32_t  rp2350CmosLearned = 0;     // From INF: bytes copied from the host's chip.
    int32_t  rp2350CartSlots = 0;       // From INF: virtual ROM cartridge slot (0 = none -> web GUI hides the Cartridge menu).
    char     rp2350CartFile[64] = {};   // From INF: the ROM in it (SD-relative path, "" = empty).
    uint8_t  rp2350Cmos[64] = {};       // From INF: the 64 registers.

  private:
    sdmmc_card_t *sdCard;
    char *ioBuf;
    const std::string sdCardMountPoint = SD_CARD_MOUNT_POINT;

    // 32-sector read cache.
    t_SectorCacheEntry sectorCache[SECTOR_CACHE_SIZE];
    int cacheHead;  // Next slot to evict (FIFO)

    // Open-file cache; ofLock (recursive mutex) covers it and the sector cache - the web server's
    // closeAllFiles() runs on another task. Held for the file work only, never across an SPI wait.
    t_OpenFile openFiles[SD_OPEN_FILES];
    SemaphoreHandle_t ofLock;
    int ofGet(const char *filename, bool write, uint32_t *size);
    void ofClose(const char *filename);
    void ofDrop(int slot);

    // Cache helpers.
    int cacheLookup(const char *filename, uint32_t fileOffset);
    void cacheInsert(const char *filename, uint32_t fileOffset, const uint8_t *data);
    void cacheInvalidate(const char *filename, uint32_t fileOffset);

    // Internal helpers.
    void sendErrResp(FSPI &fspi, uint8_t status, uint8_t command, TickType_t timeout = portMAX_DELAY);
    esp_err_t receiveWritePayload(FSPI &fspi, uint8_t *buf, uint32_t len, uint32_t expectedCrc);
};
#endif  // SDCARD_H
