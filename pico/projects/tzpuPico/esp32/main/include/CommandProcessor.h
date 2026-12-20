/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            CommandProcessor.h
// Created:         Jan 2025
// Version:         v1.1
// Author(s):       Philip Smart
// Description:     Class definition to encapsulate a command processor, whose purpose is to act as slave
//                  taking commands from the RP2350 and execute them.
//                  v1.1: Command reception moved to binary SPI IPC protocol.
//                        Binary opcode dispatch replaces ASCII string map lookup.
//                        RBURST/WBURST commands added for multi-sector burst I/O.
//                        vTaskDelay(1) polling replaced by SPI blocking wait.
//                        UART path retained for INF and OOB (legacy compatibility).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
//            v1.10 Mar 2026 - Binary SPI dispatch, burst commands, SPI-driven wait loop.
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

#ifndef CMDPROC_H
#define CMDPROC_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <iostream>
#include <vector>
#include <map>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/spi_slave.h"
#include "driver/gpio.h"
#include "esp_system.h"
#include "esp_log.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_vfs_fat.h"
#include <string>
#include <functional>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <errno.h>
#include "lwip/sockets.h"
#include "esp_netif.h"
#include "FSPI.h"
#include "WiFi.h"
#include "cJSON.h"
#include "SDCard.h"
#include "ipc_protocol.h"

// Define Command Processor class.
class CommandProcessor : public WiFi, FSPI, SDCard
{
#define NUMELEM(a)               (sizeof(a) / sizeof(a[0]))
#define COMMANDPROCESSOR_VERSION 1.10
#define CMD_BUF_SIZE             (128)
#define CMD_SIZE                 (3)
#define CMD_SEPERATOR            ':'
#define TASK_STACK_SIZE          (8192)

    // Command loop uses portMAX_DELAY — see CommandProcessor.cpp for rationale.

  public:
    virtual ~CommandProcessor(void) {};
    void processCommand(const t_IpcFrameHdr &frame);
    void waitForCommand(void);
    void start(void);
    void init();

    // Constructor — sets references and command table.
    CommandProcessor(WiFi &wifi, FSPI &fspi, SDCard &sdcard, cJSON *config) : wifi(wifi), fspi(fspi), sdcard(sdcard)
    {
        (void) config;
        for (int i = 0; i < 4; i++) netSockFd[i] = -1;
    }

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
        return (COMMANDPROCESSOR_VERSION);
    }

  protected:
  private:
    WiFi &wifi;
    FSPI &fspi;
    SDCard &sdcard;

    std::vector<std::string> split(const std::string &s, const std::string &delimiter);

    // ---------------------------------------------------------------------------
    // Binary IPC command dispatch — indexed by IPCF_CMD_* opcode.
    // Each method receives the full decoded command frame.
    // ---------------------------------------------------------------------------

    void cmdNop(const t_IpcFrameHdr &frame);  // defined in CommandProcessor.cpp

    void cmdReadSector(const t_IpcFrameHdr &frame)
    {
        sdcard.readSectorViaSPI(frame, fspi);
    }

    void cmdReadBurst(const t_IpcFrameHdr &frame)
    {
        sdcard.readBurstViaSPI(frame, fspi);
    }

    void cmdWriteSector(const t_IpcFrameHdr &frame)
    {
        sdcard.writeSectorViaSPI(frame, fspi);
    }

    void cmdWriteBurst(const t_IpcFrameHdr &frame)
    {
        sdcard.writeBurstViaSPI(frame, fspi);
    }

    void cmdReadFile(const t_IpcFrameHdr &frame)
    {
        // Handles RFILE, RFD, RQD, RRF — all read file variants.
        // WiFi tracking for floppy/QD:
        if (frame.command == IPCF_CMD_RFD)
            wifi.setFloppyDiskFile(std::string(frame.filename), frame.diskNo);
        else if (frame.command == IPCF_CMD_RQD)
            wifi.setQuickDiskFile(std::string(frame.filename), frame.diskNo);
        else if (frame.command == IPCF_CMD_RRF)
            wifi.setRamFile(std::string(frame.filename), frame.diskNo);
        sdcard.readFileViaSPI(frame, fspi);
    }

    void cmdWriteFile(const t_IpcFrameHdr &frame)
    {
        sdcard.writeFileViaSPI(frame, fspi);
    }

    void cmdReadInfo(const t_IpcFrameHdr &frame)
    {
        extern void CP_markInitialSpiDone(void);
        extern void TP_setDbeOverride(int level);
        extern void TP_autoDetectDevice(WiFi *wifi, int32_t family, uint8_t activeApp);
        if (sdcard.storeRP2350Info(frame, fspi))
        {
            CP_markInitialSpiDone();
            TP_setDbeOverride(sdcard.rp2350DbeOverride);          // U13A override follows the persona (pico6502 v2.3+).
            wifi.setProductName(sdcard.rp2350CpuFamily == 3 ? "pico6809" : (sdcard.rp2350CpuFamily == 2 ? "pico6502" : "picoZ80"));
            // The firmware family decides the processor the web interface is served for (and corrects
            // esp32.core.device in config.json); not reported = keep the configured device.
            if (sdcard.rp2350CpuFamily > 0)
                TP_autoDetectDevice(&wifi, sdcard.rp2350CpuFamily, sdcard.rp2350Header ? sdcard.rp2350Header->activeApp : 0);
            // A virtual FDC that reads by sector (the BBC 8271) never issues the read-floppy command
            // the name tracking below relies on, so it reports its mounted images in the INF payload
            // instead; mirror them (full SD path, as the web picker stores them). Empty = ejected.
            if (sdcard.rp2350FloppyNamesValid)
            {
                for (int s = 0; s < 4; s++)
                {
                    std::string name = sdcard.rp2350FloppyFile[s];
                    if (!name.empty()) name = std::string(SD_CARD_MOUNT_POINT) + "/" + name;
                    wifi.setFloppyDiskFile(name, s);
                }
            }
            // Virtual Winchester (pico6502 BBC-SCSI / IDE card): slot count, deck mode, controller and the
            // image per ADFS drive slot. Names are authoritative (empty = empty slot) whenever a card reports.
            wifi.setHardDiskInfo(sdcard.rp2350HdDrives, sdcard.rp2350HdMode, sdcard.rp2350HdChip);
            wifi.setRamDiscs(sdcard.rp2350RamDiscs);
            wifi.setPrinterInfo(sdcard.rp2350PrnMode, sdcard.rp2350PrnJobs);
            if (sdcard.rp2350HdDrives > 0)
            {
                for (int s = 0; s < 4; s++)
                {
                    std::string name = sdcard.rp2350HdFile[s];
                    if (!name.empty()) name = std::string(SD_CARD_MOUNT_POINT) + "/" + name;
                    wifi.setHardDiskFile(name, s);
                }
            }
            // Virtual teletext adapter (pico6502 BBC-TTX): channel count, the tuned channel and a source per channel
            // (kept SD-relative: a channel may also be a tcp:// packet server).
            wifi.setTeletextInfo(sdcard.rp2350TtxChannels, sdcard.rp2350TtxChannel);
            for (int s = 0; s < 4; s++)
                wifi.setTeletextFile(sdcard.rp2350TtxChannels > 0 ? std::string(sdcard.rp2350TtxFile[s]) : std::string(), s);
            // Virtual Master CMOS/RTC (web GUI "Master CMOS" page).
            wifi.setCmosInfo(sdcard.rp2350CmosMode, sdcard.rp2350CmosClockSrc, sdcard.rp2350CmosEpoch, sdcard.rp2350CmosLearned, sdcard.rp2350Cmos);
            // Virtual ROM cartridge slot (pico6809 DragonDOS).
            wifi.setCartInfo(sdcard.rp2350CartSlots, std::string(sdcard.rp2350CartFile));
        }
    }

    void cmdReadDir(const t_IpcFrameHdr &frame)
    {
        // Build a directory listing as text and send back as payload.
        // The path is in frame.filename (relative to SD card mount point).
        char fullPath[256];
        if (frame.filename[0] == '\0')
            snprintf(fullPath, sizeof(fullPath), "%s", SD_CARD_MOUNT_POINT);
        else
            snprintf(fullPath, sizeof(fullPath), "%s/%s", SD_CARD_MOUNT_POINT, frame.filename);

        // Remove trailing slash if present (except for mount root).
        size_t plen = strlen(fullPath);
        if (plen > strlen(SD_CARD_MOUNT_POINT) && fullPath[plen - 1] == '/')
            fullPath[plen - 1] = '\0';

        ESP_LOGI("CMDPROC", "DIR: '%s' → '%s'", frame.filename, fullPath);
        DIR *dir = opendir(fullPath);
        t_IpcFrameHdr hdr = {};
        hdr.frameType = IPCF_TYPE_RESPONSE;
        hdr.command = frame.command;

        if (!dir)
        {
            hdr.status = IPCF_STATUS_ERR;
            hdr.payloadLen = 0;
            uint32_t respSize = IPCF_HEADER_SIZE + IPCF_CRC_SIZE;
            fspi.sendBinaryResp(&hdr, NULL, 0, respSize, portMAX_DELAY);
            return;
        }

        // Build listing into a buffer.  Use the DMA TX buffer scratch area.
        // PAGED: fileOffset is the index of the first entry wanted (0 = the whole listing from the
        // start, as before). Only whole lines are emitted, so the RP2350 pages a large directory by
        // counting the lines it received and asking again from that index (the pico6502 MMFS card
        // catalogues directories of hundreds of disc images this way).
        static char dirBuf[IPCF_MAX_PAYLOAD];
        int pos = 0;
        uint32_t idx = 0;
        struct dirent *entry;

        while ((entry = readdir(dir)) != NULL)
        {
            if (idx++ < frame.fileOffset)
                continue;
            // Stat the entry for size and type.
            char entryPath[512];
            struct stat st;
            snprintf(entryPath, sizeof(entryPath), "%.255s/%.255s", fullPath, entry->d_name);
            bool isDir = (entry->d_type == DT_DIR);
            long sz = 0;
            if (!isDir && stat(entryPath, &st) == 0)
                sz = (long) st.st_size;

            char line[300];
            int n = isDir ? snprintf(line, sizeof(line), "  <DIR>  %s\n", entry->d_name)
                          : snprintf(line, sizeof(line), "  %7ld %s\n", sz, entry->d_name);
            if (n <= 0 || n >= (int) sizeof(line))
                continue;
            if (pos + n >= (int) sizeof(dirBuf))
                break;                                   // page full - the next request continues from idx-1.
            memcpy(dirBuf + pos, line, (size_t) n);
            pos += n;
        }
        closedir(dir);

        hdr.status = IPCF_STATUS_OK;
        hdr.payloadLen = (uint16_t) pos;
        uint32_t respSize = IPCF_HEADER_SIZE + pos + IPCF_CRC_SIZE;
        fspi.sendBinaryResp(&hdr, (uint8_t *) dirBuf, pos, respSize, portMAX_DELAY);
    }

    // Read a directory as preformatted TZFS records — the ESP32 does every per-file MZF-header read locally, so the
    // RP2350 gets the whole directory in ONE SPI transfer instead of one read per file (which was slow and CRC-prone).
    // Each 72-byte record: [0..31] 32-byte compacted MZF entry (attr/type, Sharp name, size, load/exec addr) — the
    // file's first 32 bytes for MZF, synthesised for subdirs/CAS/BAS; [32] isDir; [33..71] SD filename (for loading).
    void cmdMzfDir(const t_IpcFrameHdr &frame)
    {
        const int REC = 72;
        const int BLOCK = 16;                    // Entries per call — small so each response is quick (opening ~16 MZF
                                                 // files must complete inside the RP2350's response-handshake window;
                                                 // reading a whole large directory in one call overran it -> idle/CRC).
        uint32_t reqBlock = frame.fileOffset;    // Which 16-entry block the RP2350 is asking for.
        int startIdx = (int) reqBlock * BLOCK;

        char fullPath[256];
        if (frame.filename[0] == '\0')
            snprintf(fullPath, sizeof(fullPath), "%s", SD_CARD_MOUNT_POINT);
        else
            snprintf(fullPath, sizeof(fullPath), "%s/%s", SD_CARD_MOUNT_POINT, frame.filename);
        size_t plen = strlen(fullPath);
        if (plen > strlen(SD_CARD_MOUNT_POINT) && fullPath[plen - 1] == '/')
            fullPath[plen - 1] = '\0';

        uint8_t type = frame.diskNo;  // 0=MZF, 2=CAS, 3=BAS.
        const char *ext = (type == 2) ? "CAS" : (type == 3) ? "BAS" : "MZF";

        // Persistent directory cursor. The RP2350 fetches a listing as sequential block calls (0,1,2,...). Rewinding
        // and skip-walking the directory from entry 0 for EVERY block made block k cost O(k) (~+15 ms per block
        // observed), so a large directory scanned as O(N^2) - and on a cold SD cache one block's work could overrun
        // the RP2350's response-handshake window -> CRC fault -> "SD Read error" on the host. Keeping the DIR handle
        // open between calls makes every continuing block a constant ~16 entries of work; any non-sequential request
        // (a new listing, or a retry after a lost response) falls back to reopen + skip-walk.
        static DIR     *curDir = NULL;
        static char     curPath[256] = "";
        static uint8_t  curType = 0xFF;
        static uint32_t curNextBlock = 0;
        static int      curMatchIdx = 0;

        t_IpcFrameHdr hdr = {};
        hdr.frameType = IPCF_TYPE_RESPONSE;
        hdr.command = frame.command;

        DIR *dir;
        int matchIdx;  // running index over all included entries (subdirs + type-matching files).
        if (curDir != NULL && curType == type && curNextBlock == reqBlock && strcmp(curPath, fullPath) == 0)
        {
            dir = curDir;            // Continue the open listing from the parked cursor.
            matchIdx = curMatchIdx;
        }
        else
        {
            if (curDir != NULL)
            {
                closedir(curDir);
                curDir = NULL;
            }
            ESP_LOGI("CMDPROC", "MZFDIR: '%s' → '%s' type=%d block=%u", frame.filename, fullPath, type, (unsigned) reqBlock);
            dir = opendir(fullPath);
            matchIdx = 0;
            if (!dir)
            {
                hdr.status = IPCF_STATUS_NOTFOUND;
                hdr.payloadLen = 0;
                fspi.sendBinaryResp(&hdr, NULL, 0, IPCF_HEADER_SIZE + IPCF_CRC_SIZE, portMAX_DELAY);
                return;
            }
        }

        static uint8_t buf[BLOCK * REC];
        int count = 0;     // records emitted for this block.
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL && count < BLOCK)
        {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                continue;
            bool isDir = (entry->d_type == DT_DIR);

            // Filter to included entries (subdirs are always included; files must match the type extension). Do this
            // BEFORE opening anything so skipped entries cost nothing.
            if (!isDir)
            {
                const char *dot = strrchr(entry->d_name, '.');
                if (!dot || strcasecmp(dot + 1, ext) != 0)
                    continue;  // wrong type — not an included entry.
            }

            // Only build (and, for MZF, open the file to read its header) for the 16 entries in the requested block.
            if (matchIdx >= startIdx)
            {
                uint8_t *rec = &buf[count * REC];
                memset(rec, 0, REC);
                if (isDir)
                {
                    rec[0] = 0x0F;  // non-zero attr (0 == end-of-directory to the Z80) + generic marker.
                    char nm[18];
                    int j = 0;
                    nm[j++] = '<';
                    for (const char *s = entry->d_name; *s && j < 16; s++)
                        nm[j++] = (char) toupper((unsigned char) *s);
                    nm[j++] = '>';
                    memcpy(&rec[1], nm, j);
                    rec[32] = 1;
                }
                else if (type == 0)  // MZF: use the file's first 32 bytes (its header prefix) verbatim.
                {
                    char fp[512];
                    snprintf(fp, sizeof(fp), "%s/%s", fullPath, entry->d_name);
                    FILE *f = fopen(fp, "r");
                    size_t got = 0;
                    if (f)
                    {
                        got = fread(rec, 1, 32, f);
                        fclose(f);
                    }
                    if (got < 32)  // unreadable/short — mark as a generic entry rather than skipping (keeps indices stable).
                    {
                        memset(rec, 0, REC);
                        rec[0] = 0x01;
                    }
                }
                else  // CAS/BAS: synthesise from the uppercased filename (extension dropped).
                {
                    rec[0] = 0xFF;
                    char nm[18];
                    int j = 0;
                    for (const char *s = entry->d_name; *s && *s != '.' && j < 17; s++)
                        nm[j++] = (char) toupper((unsigned char) *s);
                    memcpy(&rec[1], nm, j);
                }
                rec[32] = isDir ? 1 : 0;
                strncpy((char *) &rec[33], entry->d_name, 38);
                count++;
            }
            matchIdx++;
        }

        // Park or close the cursor: a full block means the listing likely continues - keep the handle open so the
        // next sequential call resumes right here; a short block is end-of-directory.
        if (count == BLOCK)
        {
            curDir = dir;
            strncpy(curPath, fullPath, sizeof(curPath) - 1);
            curPath[sizeof(curPath) - 1] = '\0';
            curType = type;
            curNextBlock = reqBlock + 1;
            curMatchIdx = matchIdx;
        }
        else
        {
            closedir(dir);
            curDir = NULL;
        }

        hdr.status = IPCF_STATUS_OK;
        hdr.payloadLen = (uint16_t)(count * REC);
        hdr.sectorCount = (uint16_t) count;
        uint32_t respSize = IPCF_HEADER_SIZE + (uint32_t)(count * REC) + IPCF_CRC_SIZE;
        fspi.sendBinaryResp(&hdr, buf, count * REC, respSize, portMAX_DELAY);
    }

    void cmdUnknown(const t_IpcFrameHdr &frame)
    {
        ESP_LOGE("CMDPROC", "Unknown binary cmd opcode: %02X", frame.command);
        // Send error response.
        t_IpcFrameHdr hdr = {};
        hdr.frameType = IPCF_TYPE_RESPONSE;
        hdr.command = frame.command;
        hdr.status = IPCF_STATUS_ERR;
        hdr.payloadLen = 0;
        uint32_t respSize = IPCF_HEADER_SIZE + IPCF_CRC_SIZE;
        fspi.sendBinaryResp(&hdr, NULL, 0, respSize, portMAX_DELAY);
    }

    // Network command handlers (Celestite W5100 emulation).
    void cmdNetCfg(const t_IpcFrameHdr &frame);
    void cmdNetSocket(const t_IpcFrameHdr &frame);
    void cmdNetSend(const t_IpcFrameHdr &frame);
    void cmdNetRecv(const t_IpcFrameHdr &frame);
    void cmdNetPing(const t_IpcFrameHdr &frame);

    // Wall-clock fetch for the RP2350's real-time-clock devices.
    void cmdTime(const t_IpcFrameHdr &frame);

    // File size query (IPCF_CMD_STAT): a driver sizing a disc image or a spool file without reading it.
    void cmdStat(const t_IpcFrameHdr &frame);

    int netSockFd[4];  // BSD socket file descriptors, one per W5100 socket.
    bool netSockListen[4] = {false, false, false, false};   // TCP: listening, not yet accepted (op 0x20 accepts).
};
#endif  // CMDPROC_H
