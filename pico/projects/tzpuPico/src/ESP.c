/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            ESP.c
// Created:         Jan 2025
// Version:         v1.1
// Author(s):       Philip Smart
// Description:     Function definitions to encapsulate service requests made to the ESP co-processor.
//                  v1.1: All disk I/O commands now use the binary SPI IPC protocol (IPCF_CMD_*).
//                        Burst sector read/write added for CPM/RFS multi-sector track operations.
//                        CRC32 integrity check on all transfers.
//                        UART path retained only for ESP_sendVersionInfo (INF command).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
//            v1.10 Mar 2026 - Binary SPI IPC for all disk operations, burst support, CRC32.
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
#include "pico/binary_info.h"
#include "hardware/spi.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "debug.h"
#include "cJSON.h"
#include "rp2350.h"
#include "FSPI.h"
#include "cpu.h"      // Selects t_CPU: t_Z80CPU for picoZ80, t_M6502CPU for pico6502.
#include "ESP.h"
#ifdef INCLUDE_ACORN_DRIVERS
#include "drivers/Acorn/BBCCMT.h"
#endif
#ifdef INCLUDE_APPLE_DRIVERS
#include "drivers/Apple/AppleACI.h"
#endif
#ifdef INCLUDE_DRAGON6809_DRIVERS
#include "drivers/Dragon/Dragon.h"   // DragonCMT queue string for the web GUI cassette menu.
#endif
#include "flash_ram.h"
#ifdef TARGET_MODEL_SHARP
#include "drivers/Sharp/CMT.h"    // CMT_getQueueString:   MZ-series virtual-tape queue for the INF web-GUI payload.
#include "drivers/Sharp/X1CMT.h"  // X1CMT_getQueueString: the same, for the X1's own cassette engine.
#endif
#include "usb_bridge.h"
#ifdef INCLUDE_NABU_DRIVERS
#include "drivers/NABU/NabuNet.h"
#endif
#include "ipc_protocol.h"

static t_ESP *esp;

// Sequence counter for binary IPC frames — incremented per command for retry detection.
static uint8_t gIpcSeq = 0;

// PSRAM size from main.c — populated by psram_init() at boot.
extern size_t psramSize;

// Source was originally C++, so this is the destructor.
void ESP_deinit(void)
{
    if (esp)
    {
        free(esp);
    }
}

// Source was originally C++, so this is the constructor.
bool ESP_init(void)
{
    bool result = false;
    esp = (t_ESP *) calloc(1, sizeof(t_ESP));
    if (esp)
    {
        result = true;
    }
    return (result);
}

// ---------------------------------------------------------------------------
// ESP_pollNop — send a NOP command to ESP32, copy any embedded reverse command
// into cmdBuf (null-terminated, up to cmdBufLen-1 chars), and return.
// Dispatch is the caller's responsibility — keeps ESP.c free of application logic.
// Call every ~100 ms from the main loop.
// ---------------------------------------------------------------------------
// Delivery is acknowledged (IPCF_NOP_ACK): the ESP32 retires a command only once a NOP acknowledges
// it, else it sends it again. The acknowledgement goes out IMMEDIATELY - before the caller acts on the
// command - because some commands never return to poll again (CFG applies the config and reboots); an
// unacknowledged CFG would be re-delivered after the reboot and applied twice. A failed ack NOP is
// retried; should every try fail the command is still run (the ESP32 may then deliver it once more).
// The ack NOP's own response may carry the NEXT command: it is ignored, unacknowledged, so the ESP32
// sends it again on the following poll.
// The ack NOP's own response may carry the NEXT queued command (an ESP32 that retires on the next
// NOP puts it there). It is kept here and returned by the following call, acknowledged in its turn -
// otherwise an older ESP32 would count it delivered and it would be lost.
static char    s_nopHeld[IPCF_FILENAME_LEN] = "";
static uint8_t s_nopHeldSeq = 0;

// Acknowledge the command carried by the NOP with sequence number 'seq'. Any command the ack's own
// response carries is held for the next poll. Returns false when every try failed.
static bool __not_in_flash_func(espNopAck)(uint8_t seq)
{
    for (int tries = 0; tries < 3; tries++)
    {
        uint32_t payloadLen = 0;
        uint8_t  ackSeq     = gIpcSeq++;
        uint8_t *payload    = FSPI_sendBinaryCmd(IPCF_CMD_NOP, "", IPCF_NOP_ACKCAP | IPCF_NOP_ACK | seq, 0, 0, ackSeq, NULL, 0, &payloadLen);
        if (payload == NULL)
            continue;
        t_IpcFrameHdr *resp = (t_IpcFrameHdr *) (payload - IPCF_HEADER_SIZE);
        if (resp->filename[0] != '\0' && s_nopHeld[0] == '\0')
        {
            strncpy(s_nopHeld, resp->filename, sizeof(s_nopHeld) - 1);
            s_nopHeld[sizeof(s_nopHeld) - 1] = '\0';
            s_nopHeldSeq = ackSeq;
        }
        return true;
    }
    return false;
}

bool __not_in_flash_func(ESP_pollNop)(char *cmdBuf, size_t cmdBufLen)
{
    if (cmdBuf && cmdBufLen > 0)
        cmdBuf[0] = '\0';

    if (!gpio_get(PIN_ESP_HS))
        return false;  // ESP32 not ready, skip silently

    // A command held from the last acknowledgement goes first - no poll needed.
    if (s_nopHeld[0] != '\0' && cmdBuf && cmdBufLen > 0)
    {
        strncpy(cmdBuf, s_nopHeld, cmdBufLen - 1);
        cmdBuf[cmdBufLen - 1] = '\0';
        s_nopHeld[0] = '\0';
        debugf("ESP32->RP2350 SPI cmd: %s\r\n", cmdBuf);
        espNopAck(s_nopHeldSeq);
        return true;
    }

    uint32_t payloadLen = 0;
    uint8_t  seq        = gIpcSeq++;
    uint8_t *payload    = FSPI_sendBinaryCmd(IPCF_CMD_NOP, "", IPCF_NOP_ACKCAP, 0, 0, seq, NULL, 0, &payloadLen);

    if (payload == NULL)
        return false;

    // Copy any embedded reverse command into caller's buffer, and acknowledge it.
    t_IpcFrameHdr *resp = (t_IpcFrameHdr *) (payload - IPCF_HEADER_SIZE);
    if (resp->filename[0] != '\0' && cmdBuf && cmdBufLen > 0)
    {
        strncpy(cmdBuf, resp->filename, cmdBufLen - 1);
        cmdBuf[cmdBufLen - 1] = '\0';
        debugf("ESP32->RP2350 SPI cmd: %s\r\n", cmdBuf);
        espNopAck(seq);
    }
    return true;
}

// ---------------------------------------------------------------------------
// ESP_sendVersionInfo — sends the flash partition header to ESP32.
// Uses the binary SPI IPC protocol (IPCF_CMD_INF).
// ---------------------------------------------------------------------------
void (*g_floppyNameHook)(int slot, char *buf, int len) = NULL;
void (*g_cartInfoHook)(int32_t *slots, char *buf, int len) = NULL;
void (*g_hdNameHook)(int slot, char *buf, int len) = NULL;
int32_t g_hdDrives = 0, g_hdMode = 0, g_hdChip = 0;
int32_t (*g_ramDiscCountHook)(void) = NULL;
int32_t (*g_prnInfoHook)(int32_t *jobs) = NULL;
void    (*g_cmosInfoHook)(int32_t *mode, int32_t *clockSrc, uint32_t *epoch, int32_t *learned, uint8_t *regs64) = NULL;
void    (*g_ttxNameHook)(int chan, char *buf, int len) = NULL;
int32_t (*g_ttxSelHook)(void) = NULL;
int32_t g_ttxChannels = 0;

bool ESP_sendVersionInfo(const void *cpuPtr)
{
    uint32_t payloadLen = 0;
    const t_CPU *cpu = (const t_CPU *) cpuPtr;
    const t_drivers *drivers = cpu ? &cpu->_drivers : NULL;

    // Build extended INF payload: partition header + runtime core config.
    static t_FlashInfoPayload infPayload;
    memcpy(&infPayload.header, (uint8_t *) FLASH_START_PARTITION_TABLE_ADDR, sizeof(t_FlashPartitionHeader));

    // Append runtime core config.  Try the per-app config first, then fall
    // back to the global config.  Always report the actual running CPU frequency.
    infPayload.cpufreq = (int32_t) clock_get_hz(clk_sys);
    infPayload.psramfreq = 0;
    infPayload.voltage = 0;

    t_FlashAppConfigHeader *appCfg = (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR +
                                      (FLASH_APP_CONFIG_SIZE * (infPayload.header.activeApp - 1)));
    if (appCfg->s.configured == FLASH_APP_CONFIGURED_FLAG)
    {
        infPayload.psramfreq = appCfg->s.psramfreq;
        infPayload.voltage = appCfg->s.voltage;
    }
    else
    {
        // Per-app config not set — fall back to global config.
        const t_FlashConfigHeader *globalCfg = (const t_FlashConfigHeader *) FLASH_START_CONFIG_ADDR;
        if (globalCfg->s.core.s.configured == FLASH_APP_CONFIGURED_FLAG)
        {
            infPayload.psramfreq = globalCfg->s.core.s.psramfreq;
            infPayload.voltage = globalCfg->s.core.s.voltage;
        }
    }

    // Hardware sizes — always available regardless of config.
    infPayload.flashSize = PICO_FLASH_SIZE_BYTES;
    infPayload.psramSize = psramSize;  // Set during psram_init() at boot
    infPayload.hostClkHz = cpu ? cpu->hostClkHz : 0;
    infPayload.emulSpeedHz = cpu ? cpu->emulSpeedHz : 0;
    infPayload.floppyDrives = cpu ? cpu->floppyDriveCount : 0;  // 0 = unknown -> web GUI shows all drive slots.
    infPayload.quickDiskDrives = cpu ? cpu->quickDiskDriveCount : 0;  // Virtual QD drives (0 -> web GUI hides QD menu).
    infPayload.cmtActive = (cpu && cpu->cmtActive) ? 1 : 0;           // Virtual CMT present (0 -> web GUI hides CMT menu).
    infPayload.fddMode = (cpu && cpu->floppyReal) ? 1 : 0;            // FDC runtime deck mode (0 virtual / 1 real).
    infPayload.qdMode = (cpu && cpu->qdReal) ? 1 : 0;                 // QD runtime deck mode (0 virtual / 1 real).
    infPayload.floppySides = (cpu && cpu->floppySides == 2) ? 2 : 1;  // 2 -> web GUI shows Side A/B per drive.
    infPayload.floppyNamesValid = (g_floppyNameHook != NULL) ? 1 : 0;
#ifdef TARGET_CPU_M6502
    infPayload.cpuFamily = 2;                                         // pico6502 (web GUI wording).
    infPayload.dbeOverride = cpu ? (cpu->dbeOverride ? 1 : 0) : -1;   // the ESP32 drives DBE_OVR from this.
#elif defined(TARGET_CPU_M6809)
    infPayload.cpuFamily = 3;                                         // pico6809.
    infPayload.dbeOverride = -1;                                      // the ESP32's override pin is unconnected on the PICO6809.
#else
    infPayload.cpuFamily = 1;                                         // picoZ80.
    infPayload.dbeOverride = -1;                                      // no DBE on a Z80 board.
#endif
    for (int s = 0; s < 4; s++)
    {
        infPayload.floppyFile[s][0] = '\0';
        if (g_floppyNameHook)
            g_floppyNameHook(s, infPayload.floppyFile[s], FLASHHDR_FLOPPY_NAME_SIZE);
        infPayload.floppyFile[s][FLASHHDR_FLOPPY_NAME_SIZE - 1] = '\0';
    }
    // Virtual Winchester (web GUI "Hard Disc" menu): slot count, deck mode, controller, image names.
    infPayload.hdDrives = g_hdDrives;
    infPayload.hdMode   = g_hdMode;
    infPayload.hdChip   = g_hdChip;
    for (int s = 0; s < 4; s++)
    {
        infPayload.hdFile[s][0] = '\0';
        if (g_hdNameHook && g_hdDrives > 0)
            g_hdNameHook(s, infPayload.hdFile[s], FLASHHDR_FLOPPY_NAME_SIZE);
        infPayload.hdFile[s][FLASHHDR_FLOPPY_NAME_SIZE - 1] = '\0';
    }
    infPayload.ramDiscs = g_ramDiscCountHook ? g_ramDiscCountHook() : 0;
    infPayload.prnJobs  = 0;
    infPayload.prnMode  = g_prnInfoHook ? g_prnInfoHook(&infPayload.prnJobs) : 0;
    // Virtual teletext adapter (web GUI "Teletext" menu): channel count, the tuned channel, a source per channel.
    infPayload.ttxChannels = g_ttxChannels;
    infPayload.ttxChannel  = (g_ttxSelHook && g_ttxChannels > 0) ? g_ttxSelHook() : 0;
    for (int s = 0; s < 4; s++)
    {
        infPayload.ttxFile[s][0] = '\0';
        if (g_ttxNameHook && g_ttxChannels > 0)
            g_ttxNameHook(s, infPayload.ttxFile[s], FLASHHDR_FLOPPY_NAME_SIZE);
        infPayload.ttxFile[s][FLASHHDR_FLOPPY_NAME_SIZE - 1] = '\0';
    }
    // Virtual Master CMOS/RTC (web GUI "Master CMOS" page).
    infPayload.cmosMode = 0; infPayload.cmosClockSrc = 0; infPayload.cmosEpoch = 0; infPayload.cmosLearned = 0;
    memset(infPayload.cmos, 0, sizeof(infPayload.cmos));
    if (g_cmosInfoHook)
        g_cmosInfoHook(&infPayload.cmosMode, &infPayload.cmosClockSrc, &infPayload.cmosEpoch, &infPayload.cmosLearned, infPayload.cmos);

    // Virtual ROM cartridge slot (web GUI "Cartridge" menu).
    infPayload.cartSlots   = 0;
    infPayload.cartFile[0] = '\0';
    if (g_cartInfoHook)
        g_cartInfoHook(&infPayload.cartSlots, infPayload.cartFile, FLASHHDR_FLOPPY_NAME_SIZE);
    infPayload.cartFile[FLASHHDR_FLOPPY_NAME_SIZE - 1] = '\0';

    // Build active driver summary string: "Driver(V/P) IF1(V/P) IF2(V/P), ..."
    infPayload.driverSummary[0] = '\0';
    if (drivers && drivers->drvCount > 0)
    {
        char *p = infPayload.driverSummary;
        size_t remain = sizeof(infPayload.driverSummary);

        for (int d = 0; d < drivers->drvCount && remain > 1; d++)
        {
            const t_drvConfig *drv = &drivers->driver[d];
            if (!drv->name)
                continue;

            // Add separator between drivers.
            // NB: snprintf returns the length it WOULD have written, which can exceed
            // `remain`; advancing p/remain by that unclamped value overflows the static
            // buffer (remain is size_t → underflows to a huge value → subsequent writes
            // run off the end). Clamp every advance to the space actually consumed.
            if (p != infPayload.driverSummary)
            {
                int n = snprintf(p, remain, ", ");
                if (n < 0 || (size_t) n >= remain) break;
                p += n; remain -= n;
            }

            // Driver name with type indicator.
            int n = snprintf(p, remain, "%s(%s)", drv->name, drv->isPhysical ? "P" : "V");
            if (n < 0 || (size_t) n >= remain) break;
            p += n; remain -= n;

            // Append enabled interfaces.
            for (int i = 0; i < drv->ifCount && remain > 1; i++)
            {
                const t_drvIFConfig *ifc = &drv->ifConfig[i];
                if (!ifc->name)
                    continue;
                n = snprintf(p, remain, " %s(%s)", ifc->name, ifc->isPhysical ? "P" : "V");
                if (n < 0 || (size_t) n >= remain) { remain = 1; break; }
                p += n; remain -= n;
            }
        }
    }

    // CMT virtual-tape queue for the web GUI cassette dropdown (empty string if no CMT interface is active).
    // The CMT driver is Sharp-only; on non-Sharp models leave the queue field empty (the ESP32 shows "no CMT").
#ifdef TARGET_MODEL_SHARP
    // Two cassette engines can be present in a Sharp build: the MZ-series MZF/waveform deck (CMT.c) and the
    // X1's sampled .tap deck (X1CMT.c). Only one can be active on any given persona, so ask the MZ one first
    // and fall back to the X1 one - each returns an empty string when it is not the installed deck.
    CMT_getQueueString(infPayload.cmtQueue, sizeof(infPayload.cmtQueue));
    if (infPayload.cmtQueue[0] == '\0')
        X1CMT_getQueueString(infPayload.cmtQueue, sizeof(infPayload.cmtQueue));
#elif defined(INCLUDE_ACORN_DRIVERS) || defined(INCLUDE_APPLE_DRIVERS)
    // The BBC UEF cassette deck and the Apple I ACI deck (each an empty string when not enabled).
    infPayload.cmtQueue[0] = '\0';
#ifdef INCLUDE_ACORN_DRIVERS
    BBCCMT_GetQueueString(infPayload.cmtQueue, sizeof(infPayload.cmtQueue));
#endif
#ifdef INCLUDE_APPLE_DRIVERS
    if (infPayload.cmtQueue[0] == '\0')
        AppleACI_GetQueueString(infPayload.cmtQueue, sizeof(infPayload.cmtQueue));
#endif
#elif defined(INCLUDE_DRAGON6809_DRIVERS)
    // The Dragon persona's .cas deck (an empty string when not enabled).
    DragonCMT_GetQueueString(infPayload.cmtQueue, sizeof(infPayload.cmtQueue));
#else
    infPayload.cmtQueue[0] = '\0';
#endif

    // Send INF command — payload is the extended flash info.
    // Only attempt if ESP32 HS is already HIGH (CommandProcessor ready).
    // INF is non-critical (web interface version display only); the Z80
    // runs fine without it.
    uint8_t *resp = NULL;
    if (gpio_get(PIN_ESP_HS))
    {
        payloadLen = 0;
        resp = FSPI_sendBinaryCmd(IPCF_CMD_INF, "", 0, 0, 0, gIpcSeq++, (uint8_t *) &infPayload, sizeof(t_FlashInfoPayload), &payloadLen);
    }

    if (resp == NULL)
    {
        debugf("ESP_sendVersionInfo-> Failed to send INF command (HS=%d)\r\n", gpio_get(PIN_ESP_HS));
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// ESP_readFloppyDiskFile — read a floppy disk image identified by diskNo.
// ---------------------------------------------------------------------------
int ESP_readFloppyDiskFile(const char *fileName,
                           void *ctx,
                           void *cfg,
                           void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                           uint8_t **memLocation,
                           int maxLen,
                           bool adjustBufSize,
                           int startFilePos,
                           int diskNo)
{
    return ESP_readFile_(fileName, ctx, cfg, cb, memLocation, maxLen, adjustBufSize, startFilePos, IPCF_CMD_RFD, (uint8_t) diskNo);
}

// ---------------------------------------------------------------------------
// ESP_readQuickDiskFile — read a quick-disk image.
// ---------------------------------------------------------------------------
int ESP_readQuickDiskFile(const char *fileName,
                          void *ctx,
                          void *cfg,
                          void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                          uint8_t **memLocation,
                          int maxLen,
                          bool adjustBufSize,
                          int startFilePos)
{
    return ESP_readFile_(fileName, ctx, cfg, cb, memLocation, maxLen, adjustBufSize, startFilePos, IPCF_CMD_RQD, 0);
}

// ---------------------------------------------------------------------------
// ESP_readRamFile — read a RAM-file backup image.
// ---------------------------------------------------------------------------
int ESP_readRamFile(const char *fileName,
                    void *ctx,
                    void *cfg,
                    void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                    uint8_t **memLocation,
                    int maxLen,
                    bool adjustBufSize,
                    int startFilePos)
{
    return ESP_readFile_(fileName, ctx, cfg, cb, memLocation, maxLen, adjustBufSize, startFilePos, IPCF_CMD_RRF, 0);
}

// ---------------------------------------------------------------------------
// ESP_readFile — read an arbitrary file.
// ---------------------------------------------------------------------------
int ESP_readFile(const char *fileName,
                 void *ctx,
                 void *cfg,
                 void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                 uint8_t **memLocation,
                 int maxLen,
                 bool adjustBufSize,
                 int startFilePos)
{
    return ESP_readFile_(fileName, ctx, cfg, cb, memLocation, maxLen, adjustBufSize, startFilePos, IPCF_CMD_RFILE, 0);
}

// ---------------------------------------------------------------------------
// ESP_readFile_ — generic file read using binary IPC SPI protocol.
//
// The file is received in chunks of up to IPCF_MAX_SECTORS × 512 bytes
// per SPI transaction.  The response header carries fileSize and the partial
// payload; IPCF_FLAG_LAST_CHUNK indicates the final chunk.
//
// Parameters (same as legacy version):
//   opcode   - IPCF_CMD_RFILE / IPCF_CMD_RFD / IPCF_CMD_RQD / IPCF_CMD_RRF
//   diskNo   - Drive number for floppy/QD; 0 otherwise.
// ---------------------------------------------------------------------------
int ESP_readFile_(const char *fileName,
                  void *ctx,
                  void *cfg,
                  void (*cb)(void *ctx, void *cfg, int filepos, char *buf, int len),
                  uint8_t **memLocation,
                  int maxLen,
                  bool adjustBufSize,
                  int startFilePos,
                  uint8_t opcode,
                  uint8_t diskNo)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    uint32_t       netSize = 0;
    const uint8_t *netData = opcode == IPCF_CMD_RFILE ? NabuNet_Find(fileName, &netSize) : NULL;
    if (netData != NULL && (cb != NULL || (memLocation != NULL && *memLocation != NULL)))
    {
        uint32_t from = startFilePos > 0 ? (uint32_t) startFilePos : 0;
        if (cb == NULL)
            NabuNet_Read(fileName, from, *memLocation, maxLen > 0 ? (uint32_t) maxLen : 0);
        for (uint32_t at = from; cb != NULL && at < netSize && (maxLen <= 0 || at - from < (uint32_t) maxLen); at += 8192)
        {
            watchdog_update();
            cb(ctx, cfg, (int) at, (char *) netData + at, (int) (netSize - at < 8192 ? netSize - at : 8192));
        }
        return (int) netSize;
    }
#endif
    int fileSize = 0;
    int filepos = 0;
    uint32_t payloadLen = 0;
    bool done = false;

    // First chunk: sectorCount = IPCF_MAX_SECTORS to request as much as possible.
    // The response header tells us the total fileSize.
    plogf("RF[");
    while (!done)
    {
        // Kick watchdog during large file transfers (floppy images ~360K can take
        // several seconds). Without this, the 8s watchdog fires mid-transfer.
        watchdog_update();

        uint8_t *payload = NULL;
        for (int retry = 0; retry < 5; retry++)
        {
            payloadLen = 0;
            plogf("S");
            payload = FSPI_sendBinaryCmd(opcode, fileName, (uint32_t) filepos, IPCF_MAX_SECTORS, diskNo, gIpcSeq++, NULL, 0, &payloadLen);
            if (payload != NULL)
            {
                plogf("+");
                break;
            }
            plogf("-");
            debugf("SPI: readFile retry %d failed (ofs=%d)\r\n", retry, filepos);
            if (g_fspiLastStatus == IPCF_STATUS_NOTFOUND)
            {
                debugf("SPI: file not found — not retrying (%s)\r\n", fileName);
                break;   // Permanent failure — retrying can't help.
            }
        }

        if (payload == NULL)
        {
            debugf("Readfile_-> Binary cmd failed at offset %d (file:%s)\r\n", filepos, fileName);
            return 0;
        }

        // On first chunk, extract file size from response header.
        t_IpcFrameHdr *resp = (t_IpcFrameHdr *) (payload - IPCF_HEADER_SIZE);
        if (filepos == 0)
        {
            // fileOffset in response carries total file size.
            fileSize = (int) resp->fileOffset;
#ifdef ESP_DEBUG
            debugf("Readfile_->%s fileSize:%d\r\n", fileName, fileSize);
#endif

            // Allocate the destination buffer if the caller passed none, or GROW it only if the file won't fit. We must
            // NOT shrink a caller-owned buffer to the exact file size: callers that keep a long-lived fixed buffer (the
            // CMT 64K tape buffer, RAM-board SRAM images) hold their own pointer, and a realloc that relocates the block
            // orphans that pointer (they'd then stream/read freed memory) - and shrinking also destroys a RAM board's
            // pre-filled tail. Only enlarge when genuinely too small; a big-enough buffer is filled in place.
            if (memLocation && (*memLocation == NULL || (maxLen < fileSize && adjustBufSize)))
            {
                uint8_t *newBuffer = (*memLocation == NULL) ? (uint8_t *) calloc(1, fileSize) : (uint8_t *) realloc((void *) *memLocation, fileSize);
                if (newBuffer && *memLocation != NULL)
                    memset(newBuffer, 0, fileSize);
                *memLocation = newBuffer;
                maxLen = fileSize;
            }
        }

        // Consume the received chunk.
        if (payloadLen > 0)
        {
            int chunkLen = (int) payloadLen;

            if (cb != NULL)
            {
                cb(ctx, cfg, filepos, (char *) payload, chunkLen);
            }
            else if (memLocation && *memLocation)
            {
                int copyStart = filepos - startFilePos;
                if (copyStart < 0)
                    copyStart = 0;
                int destOffset = (copyStart < maxLen) ? copyStart : maxLen;
                int copyBytes = chunkLen;
                if (destOffset + copyBytes > maxLen)
                    copyBytes = maxLen - destOffset;
                if (copyBytes > 0)
                    memcpy((*memLocation) + destOffset, payload, copyBytes);
            }

            filepos += chunkLen;
        }

        // Check for end-of-file. Also stop once the caller's maxLen has been satisfied: ESP_readFile otherwise transfers
        // the whole file even when the caller only wants a prefix (e.g. a 32/128-byte header), which is slow and — for
        // many small reads — enough SPI traffic to trigger CRC faults. Only the copy was bounded before, not the transfer.
        done = (resp->flags & IPCF_FLAG_LAST_CHUNK) || (fileSize > 0 && filepos >= fileSize) || (payloadLen == 0) ||
               (maxLen > 0 && (filepos - startFilePos) >= maxLen);
    }

#ifdef ESP_DEBUG
    debugf("Readfile_-> Done, fileSize:%d\r\n", fileSize);
#endif
    plogf("]%d", fileSize);
    return fileSize;
}

// ---------------------------------------------------------------------------
// ESP_readSector — read a single 512-byte sector using binary SPI IPC.
// Retries up to 5 times to handle the SPI slave warmup transient that can
// affect the first 1-2 transactions after a cold boot or OOB restart.
// No sleep between retries — each T1+T3 at 10 MHz takes ~530 µs, so 5
// retries cost at most ~2.7 ms.  A sleep_ms() here blocks Core-0 while the
// Z80 on Core-1 spins on loadPending, making the system feel sluggish.
// ---------------------------------------------------------------------------
int ESP_readSector(const char *fileName, int filePos, uint8_t *memLocation, int secLen)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Has(fileName))
        return NabuNet_Read(fileName, (uint32_t) filePos, memLocation, (uint32_t) secLen);
#endif
    uint32_t payloadLen = 0;
    uint8_t *payload = NULL;

    for (int retry = 0; retry < 5; retry++)
    {
        watchdog_update();
        payloadLen = 0;
        payload = FSPI_sendBinaryCmd(IPCF_CMD_RDS, fileName, (uint32_t) filePos, 1, 0, gIpcSeq++, NULL, 0, &payloadLen);
        if (payload != NULL)
            break;
        // No sleep — retries are cheap at 10 MHz; sleeping blocks Core-0 and
        // starves the Z80 emulation of its intercore queue responses.
    }

    if (payload == NULL || payloadLen == 0)
    {
        debugf("ReadSector-> Failed (file:%s pos:%d)\r\n", fileName, filePos);
        return 0;
    }

    int copyLen = (int) payloadLen < secLen ? (int) payloadLen : secLen;
    memcpy(memLocation, payload, copyLen);

#ifdef ESP_DEBUG
    debugf("ReadSector-> OK, pos:%d got:%d\r\n", filePos, copyLen);
#endif
    return copyLen;
}

// ---------------------------------------------------------------------------
// ESP_readFileAt — read up to len bytes from filePos onward (the ESP32 seeks to each chunk's offset).
// For streaming a file larger than any buffer through one, a window at a time. Returns the bytes
// read (0 = not found / at or past EOF / failure).
// ---------------------------------------------------------------------------
int ESP_readFileAt(const char *fileName, uint32_t filePos, uint8_t *memLocation, uint32_t len)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Has(fileName))
        return NabuNet_Read(fileName, filePos, memLocation, len);
#endif
    uint32_t got = 0;

    while (got < len)
    {
        uint32_t payloadLen = 0;
        uint8_t *payload    = NULL;

        watchdog_update();
        for (int retry = 0; retry < 5 && payload == NULL; retry++)
        {
            payloadLen = 0;
            payload    = FSPI_sendBinaryCmd(IPCF_CMD_RFILE, fileName, filePos + got, IPCF_MAX_SECTORS, 0, gIpcSeq++, NULL, 0, &payloadLen);
            if (payload == NULL && g_fspiLastStatus == IPCF_STATUS_NOTFOUND)
                break;
        }
        if (payload == NULL || payloadLen == 0)
            break;
        t_IpcFrameHdr *resp = (t_IpcFrameHdr *) (payload - IPCF_HEADER_SIZE);
        uint32_t       n    = (payloadLen < len - got) ? payloadLen : len - got;
        memcpy(memLocation + got, payload, n);
        got += n;
        if (resp->flags & IPCF_FLAG_LAST_CHUNK)
            break;
    }
    return ((int) got);
}

// ---------------------------------------------------------------------------
// ESP_probeSector — single-attempt, silent read used to probe a file's extent (a read beyond EOF is
// the EXPECTED outcome for all but one of the probes: no retries, no error print).
// ---------------------------------------------------------------------------
int ESP_probeSector(const char *fileName, int filePos, uint8_t *memLocation, int secLen)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Has(fileName))
        return NabuNet_Read(fileName, (uint32_t) filePos, memLocation, (uint32_t) secLen);
#endif
    uint32_t payloadLen = 0;
    watchdog_update();
    g_fspiQuiet = 1;
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_RDS, fileName, (uint32_t) filePos, 1, 0, gIpcSeq++, NULL, 0, &payloadLen);
    g_fspiQuiet = 0;
    if (payload == NULL || payloadLen == 0)
        return 0;
    int copyLen = (int) payloadLen < secLen ? (int) payloadLen : secLen;
    memcpy(memLocation, payload, copyLen);
    return copyLen;
}

// ---------------------------------------------------------------------------
// ESP_readBurstSectors — read up to IPCF_MAX_SECTORS sectors in one SPI
// transaction.  Dramatically reduces per-sector overhead for CPM/RFS track
// reads.
//
// Parameters:
//   fileName    - File to read from.
//   filePos     - Byte offset of the first sector in the file.
//   memLocation - Destination buffer (must be at least numSectors × 512 bytes).
//   numSectors  - Number of sectors to read (clamped to IPCF_MAX_SECTORS).
//
// Returns: bytes placed in memLocation, or 0 on error.
// ---------------------------------------------------------------------------
int ESP_readBurstSectors(const char *fileName, int filePos, uint8_t *memLocation, int numSectors)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Has(fileName))
        return numSectors < 1 ? 0 : NabuNet_Read(fileName, (uint32_t) filePos, memLocation, (uint32_t) numSectors * IPCF_SECTOR_SIZE);
#endif
    if (numSectors > IPCF_MAX_SECTORS)
        numSectors = IPCF_MAX_SECTORS;
    if (numSectors < 1)
        return 0;

    uint32_t payloadLen = 0;

    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_RBURST, fileName, (uint32_t) filePos, (uint16_t) numSectors, 0, gIpcSeq++, NULL, 0, &payloadLen);

    if (payload == NULL || payloadLen == 0)
    {
        debugf("ReadBurst-> Failed (file:%s pos:%d secs:%d)\r\n", fileName, filePos, numSectors);
        return 0;
    }

    memcpy(memLocation, payload, payloadLen);

#ifdef ESP_DEBUG
    debugf("ReadBurst-> OK, pos:%d secs:%d got:%u\r\n", filePos, numSectors, payloadLen);
#endif
    return (int) payloadLen;
}

// ---------------------------------------------------------------------------
// ESP_readDir — read a directory listing from the ESP32 SD card.
// path: directory path relative to /sdcard/ (e.g., "roms" or "dsk/MZ2000")
// buf:  output buffer for null-terminated text listing
// bufLen: size of buf
// Returns: bytes written to buf (excluding null), or -1 on error.
// ---------------------------------------------------------------------------
int ESP_readDir(const char *path, char *buf, int bufLen)
{
    uint32_t payloadLen = 0;
    // Pass path as filename — empty string sends "/" for root.
    const char *sendPath = (path && path[0]) ? path : "/";

    // Retry up to 3 times — first SPI command after idle can fail.
    uint8_t *payload = NULL;
    for (int retry = 0; retry < 3 && !payload; retry++)
    {
        payloadLen = 0;
        payload = FSPI_sendBinaryCmd(
            IPCF_CMD_DIR, sendPath, 0, 0, 0, (uint8_t) retry, NULL, 0, &payloadLen);
    }

    if (!payload || payloadLen == 0)
        return -1;

    t_IpcFrameHdr *resp = (t_IpcFrameHdr *)(payload - IPCF_HEADER_SIZE);
    if (resp->status != IPCF_STATUS_OK)
        return -1;

    int copyLen = ((int) payloadLen < (bufLen - 1))
                ? (int) payloadLen : (bufLen - 1);
    memcpy(buf, payload, copyLen);
    buf[copyLen] = '\0';
    return copyLen;
}

// ---------------------------------------------------------------------------
// ESP_readDirAt — one page of a directory listing, starting at entry index 'start'.
// The ESP32 writes whole lines only ("  <DIR>  name" / "  %7ld name", one per entry), so the caller
// pages by counting the lines it received and asking again from start + lines. An ESP32 without the
// paging (older firmware) ignores 'start' and returns the first page again - callers detect that by
// the repeated first line. Same return convention as ESP_readDir.
// ---------------------------------------------------------------------------
int ESP_readDirAt(const char *path, uint32_t start, char *buf, int bufLen)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    int netGot = NabuNet_Dir(path, start, buf, bufLen);
    if (netGot >= 0)
        return netGot;
#endif
    uint32_t payloadLen = 0;
    const char *sendPath = (path && path[0]) ? path : "/";
    uint8_t *payload = NULL;
    for (int retry = 0; retry < 3 && !payload; retry++)
    {
        payloadLen = 0;
        payload = FSPI_sendBinaryCmd(IPCF_CMD_DIR, sendPath, start, 0, 0, (uint8_t) retry, NULL, 0, &payloadLen);
    }
    if (!payload)
        return -1;
    t_IpcFrameHdr *resp = (t_IpcFrameHdr *)(payload - IPCF_HEADER_SIZE);
    if (resp->status != IPCF_STATUS_OK)
        return -1;
    int copyLen = ((int) payloadLen < (bufLen - 1)) ? (int) payloadLen : (bufLen - 1);
    memcpy(buf, payload, copyLen);
    buf[copyLen] = '\0';
    return copyLen;
}

// ---------------------------------------------------------------------------
// ESP_readMzfDir — read a directory as preformatted TZFS records (IPCF_CMD_MZFDIR).
// The ESP32 lists the directory and reads each MZF header LOCALLY, returning 72-byte records
// [32-byte compacted MZF entry][1 isDir][39 SD filename] — one SPI transfer for the whole directory instead of one
// read per file. fileType: 0=MZF, 2=CAS, 3=BAS (passed in diskNo). Returns the number of records, or -1 on error.
// ---------------------------------------------------------------------------
int ESP_readMzfDir(const char *path, uint8_t fileType, int block, uint8_t *buf, int bufLen)
{
    uint32_t payloadLen = 0;
    const char *sendPath = (path && path[0]) ? path : "/";

    uint8_t *payload = NULL;
    for (int retry = 0; retry < 3 && !payload; retry++)
    {
        payloadLen = 0;
        payload = FSPI_sendBinaryCmd(
            IPCF_CMD_MZFDIR, sendPath, (uint32_t) block, 0, fileType, gIpcSeq++, NULL, 0, &payloadLen);
    }

    if (!payload)
        return -1;

    t_IpcFrameHdr *resp = (t_IpcFrameHdr *)(payload - IPCF_HEADER_SIZE);
    if (resp->status != IPCF_STATUS_OK)
        return -1;

    int copyLen = ((int) payloadLen < bufLen) ? (int) payloadLen : bufLen;
    memcpy(buf, payload, copyLen);
    return (int) resp->sectorCount;  // number of 72-byte records.
}

// ---------------------------------------------------------------------------
// ESP_writeFile — write an entire buffer to a file on the ESP32 SD card.
// ---------------------------------------------------------------------------
bool ESP_writeFile(const char *fileName, uint8_t *memLocation, int maxLen)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Has(fileName) && NabuNet_Write(fileName, 0, memLocation, (uint32_t) maxLen))
        return true;
#endif
    uint32_t payloadLen = 0;

#ifdef ESP_DEBUG
    debugf("WriteFile->%s, len:%d\r\n", fileName, maxLen);
#endif

    // For large files, send in IPCF_MAX_PAYLOAD-byte chunks.
    int offset = 0;
    bool result = true;
    bool lastChunk = false;

    while (!lastChunk && result)
    {
        int chunk = maxLen - offset;
        if (chunk > (int) IPCF_MAX_PAYLOAD)
            chunk = (int) IPCF_MAX_PAYLOAD;
        lastChunk = (offset + chunk >= maxLen);

        watchdog_update();               // A large file (a recorded WAV) is many chunks.
        uint8_t *resp = FSPI_sendBinaryCmd(IPCF_CMD_WFILE, fileName, (uint32_t) offset, 0, 0, gIpcSeq++, memLocation + offset, (uint32_t) chunk, &payloadLen);

        if (resp == NULL)
        {
            debugf("WriteFile-> Chunk failed at offset %d\r\n", offset);
            result = false;
        }
        offset += chunk;
    }

#ifdef ESP_DEBUG
    debugf("WriteFile-> Done, %s\r\n", result ? "OK" : "FAIL");
#endif
    return result;
}

// ---------------------------------------------------------------------------
// ESP_writeSector — write a single sector/block to a file.
// ---------------------------------------------------------------------------
bool ESP_writeSector(const char *fileName, int filePos, uint8_t *memLocation, int secLen)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Has(fileName))
        return NabuNet_Write(fileName, (uint32_t) filePos, memLocation, (uint32_t) secLen);
#endif
    uint32_t payloadLen = 0;

#ifdef ESP_DEBUG
    debugf("WriteSector->%s pos:%d len:%d\r\n", fileName, filePos, secLen);
#endif

    watchdog_update();
    uint8_t *resp = FSPI_sendBinaryCmd(IPCF_CMD_WRS, fileName, (uint32_t) filePos, 1, 0, gIpcSeq++, memLocation, (uint32_t) secLen, &payloadLen);

    if (resp == NULL)
    {
        debugf("WriteSector-> Failed (file:%s pos:%d)\r\n", fileName, filePos);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// ESP_writeBurstSectors — write up to IPCF_MAX_SECTORS sectors in one
// SPI transaction.
//
// Parameters:
//   fileName    - File to write to (must exist; sectors are overwritten in-place).
//   filePos     - Byte offset of the first sector to write.
//   memLocation - Source buffer (numSectors × IPCF_SECTOR_SIZE bytes).
//   numSectors  - Number of sectors to write (clamped to IPCF_MAX_SECTORS).
// ---------------------------------------------------------------------------
bool ESP_writeBurstSectors(const char *fileName, int filePos, uint8_t *memLocation, int numSectors)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Has(fileName))
        return numSectors >= 1 && NabuNet_Write(fileName, (uint32_t) filePos, memLocation, (uint32_t) numSectors * IPCF_SECTOR_SIZE);
#endif
    if (numSectors > IPCF_MAX_SECTORS)
        numSectors = IPCF_MAX_SECTORS;
    if (numSectors < 1)
        return false;

    uint32_t writeLen = (uint32_t) numSectors * IPCF_SECTOR_SIZE;
    uint32_t payloadLen = 0;

    uint8_t *resp = FSPI_sendBinaryCmd(IPCF_CMD_WBURST, fileName, (uint32_t) filePos, (uint16_t) numSectors, 0, gIpcSeq++, memLocation, writeLen, &payloadLen);

    if (resp == NULL)
    {
        debugf("WriteBurst-> Failed (file:%s pos:%d secs:%d)\r\n", fileName, filePos, numSectors);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// ESP_readConfig — read and parse the JSON configuration file from SD card.
// ---------------------------------------------------------------------------
cJSON *ESP_readConfig(const char *fileName)
{
    char *jsonBuffer = NULL;
    cJSON *jsonRoot = NULL;
    int fileSize = 0;

    jsonBuffer = (char *) calloc(1, ESP_MAX_CONFIG_SIZE);
    if (!jsonBuffer)
    {
        debugf("Error: Failed to allocate memory for JSON buffer\n");
        return NULL;
    }

    fileSize = ESP_readFile(fileName, NULL, NULL, NULL, (uint8_t **) &jsonBuffer, ESP_MAX_CONFIG_SIZE - 1, false, 0);
    if (fileSize == 0)
    {
        debugf("Error: Failed to read file %s\n", fileName);
        free(jsonBuffer);
        return NULL;
    }

    jsonBuffer[ESP_MAX_CONFIG_SIZE - 1] = '\0';

    jsonRoot = cJSON_Parse(jsonBuffer);
    if (!jsonRoot)
    {
        debugf("Error: JSON parsing failed: %s\n", cJSON_GetErrorPtr());
        free(jsonBuffer);
        return NULL;
    }

    free(jsonBuffer);
    return jsonRoot;
}

const char *ESP_getClassName(void)
{
    return "ESP";
}

void ESP_replaceExt(char *fileName, size_t fileNameLen, const char *newExt)
{
    size_t extPos = fileNameLen;
    while (extPos > 0 && fileName[extPos - 1] != '.')
        extPos--;
    if (extPos > 0)
    {
        size_t newExtLen = strlen(newExt);
        if (extPos + newExtLen < fileNameLen)
            strcpy(fileName + extPos, newExt);
    }
}

float ESP_version(void)
{
    return ESP_VERSION;
}

// ---------------------------------------------------------------------------
// Network functions for Celestite W5100 emulation (Phase 2).
// These are called from Core 0 (main loop) to send IPC commands to ESP32.
// ---------------------------------------------------------------------------

bool ESP_netCfg(uint8_t *ipOut, uint8_t *gwOut, uint8_t *subnetOut, uint8_t *macOut)
{
    uint32_t payloadLen = 0;
    // sectorCount 1: the response carries an 18-byte payload, so the SPI layer must clock a 512-byte window.
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_NET_CFG, "", 0, 1, 0, gIpcSeq++, NULL, 0, &payloadLen);
    if (payload == NULL || payloadLen < 18)
        return false;
    // Response payload: IP[4] + GW[4] + Subnet[4] + MAC[6] = 18 bytes.
    if (ipOut)     memcpy(ipOut, payload, 4);
    if (gwOut)     memcpy(gwOut, payload + 4, 4);
    if (subnetOut) memcpy(subnetOut, payload + 8, 4);
    if (macOut)    memcpy(macOut, payload + 12, 6);
    return true;
}

// Fetch the wall clock from the ESP32. The response carries the ESP32's local time as epoch
// seconds plus a flag saying whether the clock has genuinely been set (browser POST or gateway
// SNTP); before that the ESP32 free-runs from its boot epoch and the value is not worth copying.
// An older ESP32 firmware answers the unknown command with an error, which surfaces here as a
// NULL payload - callers just see false and try again later.
bool ESP_getTime(uint64_t *epochOut, bool *syncedOut)
{
    uint32_t payloadLen = 0;
    // sectorCount 1: room for the 9-byte reply - with 0 the link expects header + CRC only and rejects the
    // payload ("bad payloadLen=9 max=0"), so until Oct 23 2026 this never returned a time (the MSM5832 and
    // the printer's dated job names were quietly on their fallbacks).
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_TIME, "", 0, 1, 0, gIpcSeq++, NULL, 0, &payloadLen);
    if (payload == NULL || payloadLen < 9)
        return false;
    // Response payload: epoch seconds u64 LE + synced flag = 9 bytes.
    uint64_t epoch = 0;
    for (int i = 7; i >= 0; i--)
        epoch = (epoch << 8) | payload[i];
    if (epochOut)  *epochOut  = epoch;
    if (syncedOut) *syncedOut = (payload[8] != 0);
    return true;
}

// ---------------------------------------------------------------------------
// ESP_fileSize - size (and kind) of a file on the SD card without reading it (IPCF_CMD_STAT).
// Returns false when the path does not exist or the link failed.
// ---------------------------------------------------------------------------
bool ESP_fileSize(const char *fileName, uint32_t *sizeOut, bool *isDirOut)
{
#ifdef INCLUDE_NABU_DRIVERS                             // A file fetched from the network adapter.
    if (NabuNet_Stat(fileName, sizeOut, isDirOut))
        return true;
#endif
    uint32_t payloadLen = 0;
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_STAT, fileName, 0, 1, 0, gIpcSeq++, NULL, 0, &payloadLen);   // sectorCount 1: room for the small reply.
    if (payload == NULL || payloadLen < 5)
        return false;
    uint32_t size = 0;
    for (int i = 3; i >= 0; i--)
        size = (size << 8) | payload[i];
    if (sizeOut)  *sizeOut  = size;
    if (isDirOut) *isDirOut = (payload[4] != 0);
    return true;
}

bool ESP_netSocket(uint8_t sockNum, uint8_t operation, uint8_t protocol, uint32_t ipAddr, uint16_t port, uint8_t *statusOut)
{
    // Pack params into IPC frame fields:
    // diskNo=sockNum, sectorCount=operation, fileOffset=ipAddr
    // filename[0..1]=port (big-endian), filename[2]=protocol
    char params[IPCF_FILENAME_LEN];
    memset(params, 0, sizeof(params));
    params[0] = (char)(port >> 8);
    params[1] = (char)(port & 0xFF);
    params[2] = (char)protocol;

    uint32_t payloadLen = 0;
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_NET_SOCK, params, ipAddr, operation, sockNum, gIpcSeq++, NULL, 0, &payloadLen);
    if (payload == NULL)
        return false;
    // Response payload: 1 byte = new socket status.
    if (statusOut && payloadLen >= 1)
        *statusOut = payload[0];
    return true;
}

bool ESP_netSend(uint8_t sockNum, uint8_t *data, uint32_t len, uint32_t *sentOut)
{
    if (data == NULL || len == 0)
        return false;
    // Cap at max payload.
    if (len > IPCF_MAX_PAYLOAD)
        len = IPCF_MAX_PAYLOAD;

    uint32_t payloadLen = 0;
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_NET_SEND, "", 0, 0, sockNum, gIpcSeq++, data, len, &payloadLen);
    if (payload == NULL)
        return false;
    // Response payload: 4 bytes = bytes sent (little-endian).
    if (sentOut && payloadLen >= 4)
    {
        *sentOut = payload[0] | (payload[1] << 8) | (payload[2] << 16) | (payload[3] << 24);
    }
    return true;
}

bool ESP_netRecv(uint8_t sockNum, uint8_t *buf, uint32_t bufSize, uint32_t *recvdOut)
{
    if (buf == NULL || bufSize == 0)
        return false;

    // Request recv: sectorCount = requested size (capped at max payload).
    uint16_t reqSize = (uint16_t)(bufSize > IPCF_MAX_PAYLOAD ? IPCF_MAX_PAYLOAD : bufSize);

    uint32_t payloadLen = 0;
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_NET_RECV, "", 0, reqSize, sockNum, gIpcSeq++, NULL, 0, &payloadLen);
    if (payload == NULL)
        return false;
    // Response payload = received data.
    if (payloadLen > 0 && payloadLen <= bufSize)
    {
        memcpy(buf, payload, payloadLen);
    }
    if (recvdOut)
        *recvdOut = payloadLen;
    return true;
}

// Addressed UDP send: the destination rides in the command frame (fileOffset = ip, filename[0..1] = port,
// as ESP_netSocket packs them); a zero ip is the plain connected send.
bool ESP_netSendTo(uint8_t sockNum, uint32_t ipAddr, uint16_t port, const uint8_t *data, uint32_t len, uint32_t *sentOut)
{
    if (data == NULL || len == 0)
        return false;
    if (len > IPCF_MAX_PAYLOAD)
        len = IPCF_MAX_PAYLOAD;
    char params[IPCF_FILENAME_LEN];
    memset(params, 0, sizeof(params));
    params[0] = (char)(port >> 8);
    params[1] = (char)(port & 0xFF);
    uint32_t payloadLen = 0;
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_NET_SEND, params, ipAddr, 0, sockNum, gIpcSeq++, (uint8_t *) data, len, &payloadLen);
    if (sentOut)
        *sentOut = (payload != NULL) ? len : 0;
    return payload != NULL;
}

// Addressed UDP receive: fileOffset 0xFFFFFFFF asks the ESP32 for recvfrom(); the payload then starts
// with 6 bytes of source address (ip[4] network order, port[2] big-endian) followed by the datagram.
bool ESP_netRecvFrom(uint8_t sockNum, uint8_t *buf, uint32_t bufSize, uint32_t *ipOut, uint16_t *portOut, uint32_t *recvdOut)
{
    if (buf == NULL || bufSize == 0)
        return false;
    // sectorCount = the response WINDOW in 512-byte units (the SPI layer clocks sectorCount x 512 bytes and
    // the ESP32 pads its frame to match): enough for the 6-byte source prefix plus the largest datagram.
    uint32_t want = bufSize + 6;
    if (want > IPCF_MAX_PAYLOAD) want = IPCF_MAX_PAYLOAD;
    uint16_t sectors = (uint16_t)((want + IPCF_SECTOR_SIZE - 1) / IPCF_SECTOR_SIZE);
    uint32_t payloadLen = 0;
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_NET_RECV, "", 0xFFFFFFFFu, sectors, sockNum, gIpcSeq++, NULL, 0, &payloadLen);
    if (recvdOut) *recvdOut = 0;
    if (payload == NULL)
        return false;
    if (payloadLen >= 6)
    {
        uint32_t ip; memcpy(&ip, payload, 4);
        if (ipOut)   *ipOut   = ip;
        if (portOut) *portOut = (uint16_t)(((uint16_t) payload[4] << 8) | payload[5]);
        uint32_t n = payloadLen - 6;
        if (n > bufSize) n = bufSize;
        memcpy(buf, payload + 6, n);
        if (recvdOut) *recvdOut = n;
    }
    return true;
}

bool ESP_netPing(uint32_t ipAddr, uint32_t *rttOut)
{
    uint32_t payloadLen = 0;
    // fileOffset carries the target IP.
    uint8_t *payload = FSPI_sendBinaryCmd(IPCF_CMD_NET_PING, "", ipAddr, 0, 0, gIpcSeq++, NULL, 0, &payloadLen);
    if (payload == NULL)
        return false;
    // RTT encoded in response header sectorCount field (no payload).
    t_IpcFrameHdr *resp = (t_IpcFrameHdr *)(payload - IPCF_HEADER_SIZE);
    if (rttOut)
    {
        *rttOut = resp->sectorCount;  // RTT in ms, 0xFFFF = timeout.
    }
    return true;
}
