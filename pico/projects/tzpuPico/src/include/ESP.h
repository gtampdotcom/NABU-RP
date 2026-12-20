/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            ESP.h
// Created:         Jan 2025
// Version:         v1.0
// Author(s):       Philip Smart
// Description:     Struct and function definitions to encapsulate service requests made to the ESP
//                  co-processor.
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

#ifndef ESP_H
#define ESP_H

#include <stdio.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/binary_info.h"
#include "hardware/regs/spi.h"
#include "hardware/dma.h"
#include "cJSON.h"
#include "ipc_protocol.h"
#include "flash_ram.h"

// Constants.
#define ESP_MAX_CMDBUF_LEN       128
#define ESP_SPI_RECEIVE_TIMEOUT  500
#define ESP_MAX_CONFIG_SIZE      16384

// Commands (legacy UART — kept for reference; binary IPC uses IPCF_CMD_* opcodes).
#define ESP_READ_FLOPPYDISK_CMD  "RFD"
#define ESP_READ_QUICKDISK_CMD   "RQD"
#define ESP_READ_RAMFILE_CMD     "RRF"
#define ESP_READ_FILE_CMD        "RDF"
#define ESP_READ_SECTOR_CMD      "RDS"
#define ESP_WRITE_FILE_CMD       "WRF"
#define ESP_WRITE_SECTOR_CMD     "WRS"
#define ESP_SEND_VER_INFO        "INF"

// Macros
#ifndef NUMELEM
#define NUMELEM(a)               sizeof(a) / sizeof(a[0])
#endif
#define ESP_VERSION              1.10

// Struct definition for t_ESP
typedef struct
{
    char cmd[ESP_MAX_CMDBUF_LEN];
} t_ESP;

// Function prototypes
bool ESP_init(void);
void ESP_deinit(void);
bool ESP_pollNop(char *cmdBuf, size_t cmdBufLen);
bool ESP_sendVersionInfo(const void *cpuPtr);
// Optional hook a virtual FDC installs so the INF payload carries its mounted image names (one per
// web-GUI floppy slot 0..3, see t_FlashInfoPayload.floppyFile). NULL = names not reported (the ESP32
// then learns them from the read-floppy traffic, the picoZ80 convention).
extern void (*g_floppyNameHook)(int slot, char *buf, int len);
extern void (*g_cartInfoHook)(int32_t *slots, char *buf, int len);   // virtual cartridge slot (INF payload), NULL = none.
// The virtual Winchester's counterpart (web GUI "Hard Disc" menu): image name per ADFS drive slot 0..3,
// and the card's slot count / deck mode (0 virtual, 1 real passthrough) / controller (0 SCSI, 1 IDE).
// hdDrives 0 = no card: the menu stays hidden.
extern void (*g_hdNameHook)(int slot, char *buf, int len);
extern int32_t g_hdDrives, g_hdMode, g_hdChip;
// RAM discs mounted (the persona sums its drivers'): the web GUI shows "Save RAM discs to SD" while > 0.
extern int32_t (*g_ramDiscCountHook)(void);
// Virtual printer: returns its mode (1 virtual, 2 real) and the jobs spooled since boot; NULL = no printer.
extern int32_t (*g_prnInfoHook)(int32_t *jobs);
// Virtual Master CMOS/RTC (web GUI "Master CMOS" page): the persona fills mode / clock source / epoch / learned
// count / the 64 registers into the INF payload (see t_FlashInfoPayload). NULL = no virtual CMOS.
extern void (*g_cmosInfoHook)(int32_t *mode, int32_t *clockSrc, uint32_t *epoch, int32_t *learned, uint8_t *regs64);
// Virtual teletext adapter (web GUI "Teletext" menu): the source of channel 0..3 (SD path / tcp://, "" = none),
// the channel the Teletext ROM has tuned, and the channel count (0 = no card: the menu stays hidden).
extern void (*g_ttxNameHook)(int chan, char *buf, int len);
extern int32_t (*g_ttxSelHook)(void);
extern int32_t g_ttxChannels;
int ESP_readFloppyDiskFile(const char *fileName,
                           void *ctx,
                           void *cfg,
                           void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                           uint8_t **memLocation,
                           int maxLen,
                           bool adjustBufSize,
                           int startFilePos,
                           int diskNo);
int ESP_readQuickDiskFile(const char *fileName,
                          void *ctx,
                          void *cfg,
                          void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                          uint8_t **memLocation,
                          int maxLen,
                          bool adjustBufSize,
                          int startFilePos);
int ESP_readRamFile(const char *fileName,
                    void *ctx,
                    void *cfg,
                    void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                    uint8_t **memLocation,
                    int maxLen,
                    bool adjustBufSize,
                    int startFilePos);
int ESP_readFile(const char *fileName,
                 void *ctx,
                 void *cfg,
                 void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                 uint8_t **memLocation,
                 int maxLen,
                 bool adjustBufSize,
                 int startFilePos);
int ESP_readFile_(const char *fileName,
                  void *ctx,
                  void *cfg,
                  void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                  uint8_t **memLocation,
                  int maxLen,
                  bool adjustBufSize,
                  int startFilePos,
                  uint8_t opcode,
                  uint8_t diskNo);
int ESP_readSector(const char *fileName, int filePos, uint8_t *memLocation, int secLen);
int ESP_probeSector(const char *fileName, int filePos, uint8_t *memLocation, int secLen);   // single try, silent (EOF probes).
int ESP_readFileAt(const char *fileName, uint32_t filePos, uint8_t *memLocation, uint32_t len); // a span from any offset.
bool ESP_writeFile(const char *fileName, uint8_t *memLocation, int maxLen);
bool ESP_writeSector(const char *fileName, int filePos, uint8_t *memLocation, int secLen);
int ESP_readDir(const char *path, char *buf, int bufLen);
int ESP_readDirAt(const char *path, uint32_t start, char *buf, int bufLen);   // paged: entries from index 'start' (the ESP32 listing format).
int ESP_readMzfDir(const char *path, uint8_t fileType, int block, uint8_t *buf, int bufLen);

// Burst sector I/O — transfers up to IPCF_MAX_SECTORS sectors in a single SPI transaction.
// Returns bytes copied into memLocation (numSectors × IPCF_SECTOR_SIZE on success, 0 on error).
int ESP_readBurstSectors(const char *fileName, int filePos, uint8_t *memLocation, int numSectors);
// Returns true on success.
bool ESP_writeBurstSectors(const char *fileName, int filePos, uint8_t *memLocation, int numSectors);

// Network functions (Celestite W5100 emulation — Phase 2).
bool ESP_netCfg(uint8_t *ipOut, uint8_t *gwOut, uint8_t *subnetOut, uint8_t *macOut);
bool ESP_netSocket(uint8_t sockNum, uint8_t operation, uint8_t protocol, uint32_t ipAddr, uint16_t port, uint8_t *statusOut);
bool ESP_netSend(uint8_t sockNum, uint8_t *data, uint32_t len, uint32_t *sentOut);
bool ESP_netRecv(uint8_t sockNum, uint8_t *buf, uint32_t bufSize, uint32_t *recvdOut);
// UDP with explicit addressing (AUN/Econet): send a datagram to ip:port; receive one datagram with its
// source address (ip network byte order, port host order). *recvdOut = 0 when nothing was waiting.
bool ESP_netSendTo(uint8_t sockNum, uint32_t ipAddr, uint16_t port, const uint8_t *data, uint32_t len, uint32_t *sentOut);
bool ESP_netRecvFrom(uint8_t sockNum, uint8_t *buf, uint32_t bufSize, uint32_t *ipOut, uint16_t *portOut, uint32_t *recvdOut);
bool ESP_netPing(uint32_t ipAddr, uint32_t *rttOut);

// Wall-clock fetch (real time clock devices). epochOut = ESP32 local time as epoch seconds;
// syncedOut = the ESP32's clock has genuinely been set (browser or gateway SNTP), not free-running
// from its boot epoch. Returns false on link error or an old ESP32 firmware without the command.
bool ESP_getTime(uint64_t *epochOut, bool *syncedOut);
bool ESP_fileSize(const char *fileName, uint32_t *sizeOut, bool *isDirOut);   // IPCF_CMD_STAT: false when absent.

cJSON *ESP_readConfig(const char *fileName);
const char *ESP_getClassName(void);
void ESP_replaceExt(char *fileName, size_t fileNameLen, const char *newExt);
float ESP_version(void);

// Private function prototypes

#endif  // ESP_H
