/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            CommandProcessor.cpp
// Created:         Jan 2025
// Version:         v1.1
// Author(s):       Philip Smart
// Description:     Command processor — receives binary IPC commands from the RP2350 over SPI
//                  and dispatches to the appropriate handler.
//                  v1.1: Binary SPI IPC replaces UART ASCII command/response round-trips.
//                        vTaskDelay(1) polling loop eliminated; SPI slave receive blocks
//                        (CMD_SPI_POLL_TICKS timeout) — no wasted tick delays on idle bus.
//                        UART path retained for OOB handling by IO_stdinReaderTask.
//                        Binary opcode dispatch (O(1) switch) replaces std::map lookup.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
//            v1.10 Mar 2026 - Binary SPI IPC, opcode dispatch, semaphore-free blocking wait.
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
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_slave.h"
#include "esp_system.h"
#include "esp_log.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_vfs_fat.h"
#include <string>
#include <sys/stat.h>      // cmdStat: file size query.
#include <ctime>
#include <unordered_map>
#include <vector>
#include <functional>
#include "IO.h"
#include "CommandProcessor.h"
#ifndef BUILD_SIM
    #include "lwip/udp.h"   // udp_pcbs: the bind-failure diagnostic lists the bound UDP ports (ESP32 only; the sim has no lwIP).
#endif
#include "ipc_protocol.h"
#include "esp_attr.h"  // RTC_NOINIT_ATTR
#include "esp_timer.h"
#include "esp_rom_crc.h"  // esp_rom_crc32_le for network payload CRC

// Declared in IO.cpp — set before esp_restart() in the OOB handler so we know
// this SW reset was clean (no mid-transaction state) and can use the fast path.
#define OOB_RESTART_MAGIC 0xAA55CC33u

// Declared in IO.cpp — set by OOB handler to request SPI slave reinitalization.
extern volatile bool g_spi_clear_requested;

// ---------------------------------------------------------------------------
// ESP32→RP2350 reverse command queue.
//
// Commands are delivered to the RP2350 via the NOP poll T3 response filename
// field.  Two dispatch modes are supported:
//
//   CP_queueCmd(cmd)              — async: push and return immediately.
//                                   Use when the result is not needed.
//
//   CP_sendCmd(cmd, timeoutMs)    — sync: push and block until the NOP poll
//                                   has delivered the command to the RP2350
//                                   (i.e. it appeared in a T3 response).
//                                   Returns true if delivered within timeout;
//                                   false = still queued, delivered later
//                                   exactly once (never re-queue it).
//
// Multiple commands can be queued simultaneously up to CP_CMD_QUEUE_DEPTH.
// Async commands beyond the queue depth are silently dropped (non-blocking
// xQueueSend with timeout 0).  Sync commands wait up to 100 ms to enqueue.
// ---------------------------------------------------------------------------
#define CP_CMD_QUEUE_DEPTH 8

// SYNC-DELIVERY SLOTS. A sync sender waits on one of a small pool of PERMANENT binary semaphores;
// the queued entry carries the slot index and a generation number instead of a semaphore handle.
// The old design created a semaphore per call and deleted it on timeout while the entry - still
// queued, still holding the handle - was delivered later: cmdNop then gave a DELETED semaphore
// (heap corruption that could wedge this task, so the SPI slave never re-armed and every later
// command, a config reload included, waited for a power cycle). Now a timed-out command simply
// stays queued and is delivered once; the late "done" signal lands on a generation that no longer
// matches and is ignored.
#define CP_SYNC_SLOTS 4

typedef struct
{
    char     cmd[IPCF_FILENAME_LEN];
    int8_t   slot;              // -1 = async; else the sync slot to signal on delivery.
    uint32_t gen;               // the slot's generation when the entry was queued.
} t_CpCmd;

static QueueHandle_t      s_cmdQueue = NULL;
static t_CpCmd            s_pendingCmd = {};   // Command currently being delivered to RP2350 via NOP
static uint8_t            s_pendingSeq = 0;    // seqNum of the NOP whose response last carried it.
static bool               s_rpAcks     = false;  // the RP2350's NOPs carry IPCF_NOP_ACKCAP (learnt per NOP).
static SemaphoreHandle_t  s_syncSem[CP_SYNC_SLOTS];
static uint32_t           s_syncGen[CP_SYNC_SLOTS];    // guarded by s_syncMux.
static uint8_t            s_syncBusy[CP_SYNC_SLOTS];   // guarded by s_syncMux.
static portMUX_TYPE       s_syncMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t            s_cfgOutstanding = 0;  // CFG<n> entries queued or pending: a second one is not queued (see cpQueueDup).

// A config reload (CFG<n>) tells the RP2350 to read the saved config.json, apply it and reboot: one
// outstanding request covers every save made before it is delivered, and a second one is applied
// after the reboot - the whole apply (ROM reads, flash commit, reboot) done twice, which is what a
// save clicked again because the first looked stuck used to cause. Counted under s_syncMux (HTTP
// task queues, the SPI task retires).
static bool cpQueueDup(const char *cmd)
{
    if (strncmp(cmd, "CFG", 3) != 0)
        return false;
    bool dup;
    portENTER_CRITICAL(&s_syncMux);
    dup = (s_cfgOutstanding != 0);
    if (!dup)
        s_cfgOutstanding++;
    portEXIT_CRITICAL(&s_syncMux);
    if (dup)
        ESP_LOGW("CMDPROC", "'%s' already queued for the RP2350 - not queued again (it is applied once, after the next poll)", cmd);
    return dup;
}

// Delivery confirmed (the RP2350 proved it received the frame): wake the sync sender, if it is
// still waiting for exactly this entry.
static void cpRetirePending(void)
{
    int8_t   slot = s_pendingCmd.slot;
    uint32_t gen  = s_pendingCmd.gen;
    if (slot >= 0 && slot < CP_SYNC_SLOTS && s_syncSem[slot])
    {
        bool live;
        portENTER_CRITICAL(&s_syncMux);
        live = s_syncBusy[slot] && s_syncGen[slot] == gen;
        portEXIT_CRITICAL(&s_syncMux);
        if (live)
            xSemaphoreGive(s_syncSem[slot]);
    }
    if (strncmp(s_pendingCmd.cmd, "CFG", 3) == 0)
    {
        portENTER_CRITICAL(&s_syncMux);
        if (s_cfgOutstanding) s_cfgOutstanding--;
        portEXIT_CRITICAL(&s_syncMux);
    }
    memset(&s_pendingCmd, 0, sizeof(s_pendingCmd));
    s_pendingCmd.slot = -1;
}

// ---------------------------------------------------------------------------
// Initial SPI-done flag.
//
// Set to true the first time storeRP2350Info() succeeds (i.e. the RP2350 has
// sent an INF command, which it only does after completing its own startup
// file-load sequence).  app_main() polls this via CP_initialSpiDone() to
// delay WiFi startup until after the RP2350's initial SPI exchanges are
// complete — prevents high-priority WiFi FreeRTOS tasks from preempting the
// CommandProcessor during the critical startup window and causing T3 HS
// timeouts on the INF exchange.
// ---------------------------------------------------------------------------
static volatile bool s_initialSpiDone = false;

bool CP_initialSpiDone(void)
{
    return s_initialSpiDone;
}

void CP_markInitialSpiDone(void)
{
    s_initialSpiDone = true;
}

void CP_queueCmd(const char *cmd)
{
    if (!s_cmdQueue || cpQueueDup(cmd))
    {
        return;
    }
    t_CpCmd entry = {};
    strncpy(entry.cmd, cmd, IPCF_FILENAME_LEN - 1);
    entry.slot = -1;
    if (xQueueSend(s_cmdQueue, &entry, 0) != pdTRUE && strncmp(cmd, "CFG", 3) == 0)   // dropped (queue full): not outstanding.
    {
        portENTER_CRITICAL(&s_syncMux);
        if (s_cfgOutstanding) s_cfgOutstanding--;
        portEXIT_CRITICAL(&s_syncMux);
    }
}

// Returns true if delivered within timeoutMs. False = NOT YET delivered: the command stays queued
// and will still be delivered (exactly once) - callers must not queue it again.
bool CP_sendCmd(const char *cmd, uint32_t timeoutMs)
{
    if (!s_cmdQueue)
    {
        return false;
    }
    if (cpQueueDup(cmd))
        return true;                    // the one already queued does this job.
    int8_t   slot = -1;
    uint32_t gen  = 0;
    portENTER_CRITICAL(&s_syncMux);
    for (int8_t i = 0; i < CP_SYNC_SLOTS; i++)
    {
        if (s_syncSem[i] && !s_syncBusy[i])
        {
            slot = i;
            s_syncBusy[i] = 1;
            gen = ++s_syncGen[i];
            break;
        }
    }
    portEXIT_CRITICAL(&s_syncMux);

    t_CpCmd entry = {};
    strncpy(entry.cmd, cmd, IPCF_FILENAME_LEN - 1);
    entry.slot = slot;                  // no free slot: deliver it async (still exactly once).
    entry.gen  = gen;
    if (slot >= 0)
        xSemaphoreTake(s_syncSem[slot], 0);   // clear any stale signal before waiting on it.

    // Wait up to 100 ms to enqueue (queue full is unlikely but possible).
    bool queued = (xQueueSend(s_cmdQueue, &entry, pdMS_TO_TICKS(100)) == pdTRUE);
    bool delivered = false;
    if (queued && slot >= 0)
        delivered = (xSemaphoreTake(s_syncSem[slot], pdMS_TO_TICKS(timeoutMs)) == pdTRUE);
    if (slot >= 0)
    {
        portENTER_CRITICAL(&s_syncMux);
        s_syncGen[slot]++;              // a late delivery signal no longer matches this entry.
        s_syncBusy[slot] = 0;
        portEXIT_CRITICAL(&s_syncMux);
    }
    if (!queued)
    {
        ESP_LOGW("CMDPROC", "CP_sendCmd: queue full, '%s' dropped", cmd);
        if (strncmp(cmd, "CFG", 3) == 0)
        {
            portENTER_CRITICAL(&s_syncMux);
            if (s_cfgOutstanding) s_cfgOutstanding--;
            portEXIT_CRITICAL(&s_syncMux);
        }
    }
    return delivered;
}
extern uint32_t g_oob_restart_magic;

#define CMDPROCTAG "CMDPROC"

// ---------------------------------------------------------------------------
// String splitter (unchanged — used for legacy / debug paths if needed)
// ---------------------------------------------------------------------------
std::vector<std::string> CommandProcessor::split(const std::string &s, const std::string &delimiter)
{
    size_t posStart = 0, posEnd, delimLen = delimiter.length();
    std::string token;
    std::vector<std::string> retVal;

    while ((posEnd = s.find(delimiter, posStart)) != std::string::npos)
    {
        token = s.substr(posStart, posEnd - posStart);
        posStart = posEnd + delimLen;
        retVal.push_back(token);
    }
    retVal.push_back(s.substr(posStart));
    return (retVal);
}

// ---------------------------------------------------------------------------
// waitForCommand — main command receive loop.
//
// The RP2350 now sends all disk I/O commands as binary IPC frames over SPI.
// This loop blocks on fspi.receiveBinaryCmd() with a short timeout
// (CMD_SPI_POLL_TICKS).  On timeout it checks the UART frame queue for
// any legacy frames (OOB echo, debug, etc.) then loops back to SPI receive.
//
// The SPI receive post_setup_cb asserts HS HIGH each time a receive is
// queued, signalling the RP2350 that the ESP32 is ready for a command.
// This replaces the old vTaskDelay(1) polling loop entirely.
// ---------------------------------------------------------------------------
void CommandProcessor::waitForCommand(void)
{
    // Startup delay — behaviour depends on reset reason:
    //
    // POWERON: fresh boot; SPI slave is uninitialised, HS stays LOW, so the
    //   RP2350 simply waits. A short delay is enough to let FreeRTOS settle
    //   before the first spi_slave_transmit() call.
    //
    // PANIC / SW restart: the ESP32 may have crashed mid-transaction while the
    //   RP2350 was blocked in waitForHandShake() for T2/T3 (timeout = 3000 ms).
    //   If we raise HS (via post_setup_cb) before that timeout expires, the
    //   RP2350 mistakes the T1-ready pulse for a T2/T3 HS and sends the wrong
    //   payload into the 64-byte T1 DMA window, breaking frame synchronisation
    //   for the session. 3500 ms gives 500 ms margin beyond the RP2350 timeout.
    {
        // Proven fixed delays — simple and reliable:
        //
        //  POWERON  (2000 ms): Both RP2350 and ESP32 boot from scratch. The delay
        //                     gives the RP2350 time to reach FSPI_init() and drive
        //                     CS HIGH before we register the SPI slave ISR.
        //
        //  SW reset + OOB magic (100 ms): The RP2350 is already running with CS
        //                     firmly driven HIGH. Only used when OOB explicitly
        //                     sent (currently disabled, but kept for future use).
        //
        //  SW reset, no OOB (3500 ms): spihost corruption from RP2350 reset.
        //                     The RP2350 is rebooting — 3500 ms gives it time to
        //                     complete boot + FSPI_init + stabilize SPI bus.
        bool isOobRestart = (esp_reset_reason() != ESP_RST_POWERON) && (g_oob_restart_magic == OOB_RESTART_MAGIC);
        g_oob_restart_magic = 0u;  // consume flag

        uint32_t delayMs;
        if (esp_reset_reason() == ESP_RST_POWERON)
        {
            delayMs = 2000u;
        }
        else if (isOobRestart)
        {
            delayMs = 100u;
        }
        else
        {
            delayMs = 3500u;
        }

        ESP_LOGI(CMDPROCTAG, "Startup delay %lu ms (reset reason %d, oob=%d).", delayMs, (int) esp_reset_reason(), (int) isOobRestart);
        vTaskDelay(pdMS_TO_TICKS(delayMs));
    }

    // Initialize the SPI slave hardware after the delay.
    // By this point the RP2350 has had time to call FSPI_init() which drives
    // CS (GPIO 45) HIGH — no more floating CS noise from SPI pin glitches.
    // HS was configured LOW in setupEarly() so RP2350 knew to wait.
    if (!fspi.init())
    {
        // SPI init failed — log but do NOT restart. The ESP32 must stay online
        // for WiFi/web interface (firmware updates, config). SPI will be retried
        // if/when the RP2350 stabilizes.
        ESP_LOGE(CMDPROCTAG, "SPI slave init failed — SPI disabled, WiFi/web still active.");
    }

    t_IpcFrameHdr cmdFrame;
    int badFrameCount = 0;
    int spiErrorCount = 0;

    for (;;)
    {
        // --- Binary SPI command receive ---
        // Block indefinitely (portMAX_DELAY) waiting for the RP2350 to send a
        // command frame.  Using a finite timeout is UNSAFE: a timed-out call
        // leaves the spi_slave_transaction_t on the stack (which goes out of
        // scope) still referenced by the SPI slave ISR queue.  When a real
        // command later arrives, the ISR processes the stale (now dangling)
        // transaction, puts its result in the queue, and the next call's
        // spi_slave_get_trans_result() gets the wrong pointer → assert failure
        // (spi_slave.c:524 "ret_trans == trans_desc").
        //
        // A secondary symptom: the stale pre-arm fires post_setup_cb (HS HIGH)
        // immediately after a completed transaction's post_trans_cb (HS LOW),
        // so the LOW→HIGH gap is sub-100µs and invisible to the RP2350's 100µs
        // poll in waitForHandShake(false) → T3 starts while ESP32 still has a
        // recv transaction armed → RP2350 receives zeros → bad frameType=00.
        //
        // portMAX_DELAY guarantees exactly one transaction in flight at all times.
        memset(&cmdFrame, 0, IPCF_HEADER_SIZE);
        sdcard.closeIdleFiles();                 // between commands: drop handles unused for SD_OPEN_IDLE_US.

        esp_err_t spiRet = fspi.receiveBinaryCmd((uint8_t *) &cmdFrame, portMAX_DELAY);

        // Check if OOB requested SPI slave reinit. This runs AFTER
        // spi_slave_transmit returns (transaction complete, no pending DMA),
        // so spi_slave_free is safe — no GDMA deadlock risk.
        if (g_spi_clear_requested)
        {
            g_spi_clear_requested = false;
            ESP_LOGW(CMDPROCTAG, "Reinitializing SPI slave (OOB request)...");
            // The RP2350 has rebooted: whatever sockets it had are orphans. Close them, or the AUN
            // port stays bound and the new session's LISTEN fails with EADDRINUSE.
            for (int sIdx = 0; sIdx < 4; sIdx++)
            {
                if (netSockFd[sIdx] >= 0)
                {
                    close(netSockFd[sIdx]);
                    netSockFd[sIdx] = -1;
                    ESP_LOGI("NET", "Socket %d closed (RP2350 reinit)", sIdx);
                }
            }
            spi_slave_free(FSPI_HOST);
            if (fspi.init())
            {
                ESP_LOGI(CMDPROCTAG, "SPI slave reinit OK.");
            }
            else
            {
                ESP_LOGE(CMDPROCTAG, "SPI slave reinit FAILED.");
            }
            badFrameCount = 0;
            spiErrorCount = 0;
            continue;  // Re-arm spi_slave_transmit with fresh state
        }

        if (spiRet == ESP_OK)
        {
            spiErrorCount = 0;  // SPI slave is working — reset error counter
            if (cmdFrame.frameType == IPCF_TYPE_COMMAND)
            {
                // Valid binary command — dispatch immediately.
                badFrameCount = 0;
                processCommand(cmdFrame);
            }
            else if (cmdFrame.frameType == IPCF_TYPE_NOP || cmdFrame.frameType == 0)
            {
                // NOP or zero frame — normal idle. Reset bad frame counter.
                badFrameCount = 0;
            }
            else
            {
                // Unknown/garbage frameType — protocol desync from RP2350 reset.
                // After too many consecutive bad frames, restart to reinit SPI slave.
                badFrameCount++;
                if (badFrameCount <= 10 || (badFrameCount % 100) == 0)
                    ESP_LOGW(CMDPROCTAG, "Bad frameType=0x%02X (count=%d)", cmdFrame.frameType, badFrameCount);
            }
        }
        else
        {
            // SPI slave is in an unrecoverable state (e.g. spihost NULL after a
            // spurious CS/SCK glitch during RP2350 reboot).
            //
            // Call esp_restart() immediately — no spi_slave_free(), no esp_wifi_stop().
            //
            // DO NOT call spi_slave_free() here:
            //   If spihost[FSPI_HOST] is NULL (corrupted by SCK/CS glitches during
            //   RP2350 reset), spi_slave_free() returns ESP_ERR_INVALID_ARG without
            //   deregistering the ISR.  If spihost is non-NULL but GDMA is in a bad
            //   state, spi_slave_free() holds the GDMA spinlock, esp_intr_free()
            //   re-enables interrupts, the SPI ISR fires and tries to acquire the
            //   same spinlock → deadlock → interrupt WDT.
            //
            // DO NOT call esp_wifi_stop() here:
            //   When WiFi is in a connection-retry cycle (as seen in the log), the
            //   WiFi state machine mutex is already held by the WiFi task.
            //   esp_wifi_stop() tries to take that mutex recursively →
            //   assert failed: xQueueTakeMutexRecursive queue.c:821 (pxMutex).
            //   Even outside a retry cycle, calling esp_wifi_stop() during WiFi
            //   driver init (<2 s) blocks on an internal driver lock → IWDT.
            //
            // By the time we reach this error path, the RP2350 has long since
            // completed its own reboot and is driving SCK/CS/MOSI normally —
            // no SPI ISR starvation risk.  esp_restart() (a ROM function) resets
            // the CPU without going through normal FreeRTOS task teardown; it
            // also flushes the UART TX FIFO internally so the log line below is
            // fully emitted before the reset.
            // SPI slave error — likely spihost corruption from RP2350 reset.
            // Do NOT restart — keep the ESP32 online for WiFi/web interface.
            // Just log and keep retrying. If spihost is truly NULL, every call
            // will fail, but WiFi and web interface remain functional for
            // firmware updates and config management.
            spiErrorCount++;
            if (spiErrorCount <= 5 || (spiErrorCount % 100) == 0)
                ESP_LOGE(CMDPROCTAG, "receiveBinaryCmd failed (%s), count=%d — retrying", esp_err_to_name(spiRet), spiErrorCount);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
    }
}


// ---------------------------------------------------------------------------
// Initialisation (called by start()).
// ---------------------------------------------------------------------------
void CommandProcessor::init(void)
{
    s_cmdQueue = xQueueCreate(CP_CMD_QUEUE_DEPTH, sizeof(t_CpCmd));
    for (int i = 0; i < CP_SYNC_SLOTS; i++)
        s_syncSem[i] = xSemaphoreCreateBinary();   // permanent - never deleted (see CP_SYNC_SLOTS).
    s_pendingCmd.slot = -1;
    if (!s_cmdQueue)
    {
        ESP_LOGE(CMDPROCTAG, "Failed to create reverse-command queue.");
    }
}

void CommandProcessor::cmdNop(const t_IpcFrameHdr &frame)
{
    // NOP poll from RP2350 — deliver pending ESP32→RP2350 commands via the
    // T3 response filename field.
    //
    // Reliability: the command is kept in s_pendingCmd, and re-sent on every
    // NOP, until the RP2350 acknowledges it (IPCF_NOP_ACK, below). Only then
    // is the next entry dequeued.

    // --- Retire the previously-sent command once the RP2350 has it ---
    // An acknowledging RP2350 (IPCF_NOP_ACKCAP) names the NOP whose command it accepted: retire only
    // on that, otherwise send the same command again - a response it discarded (CRC, stale sequence,
    // a boot flush/resync NOP) used to lose the command, so a config save needed a second try. An
    // older RP2350 without the flag keeps the original rule: the next NOP retires it.
    s_rpAcks = (frame.fileOffset & IPCF_NOP_ACKCAP) != 0;
    if (s_pendingCmd.cmd[0] != '\0')
    {
        bool acked = (frame.fileOffset & IPCF_NOP_ACK) != 0 && (uint8_t) (frame.fileOffset & 0xFF) == s_pendingSeq;
        if (!s_rpAcks || acked)
            cpRetirePending();             // unblocks a still-waiting CP_sendCmd caller.
    }

    // --- Dequeue the next command (if any) into the pending slot ---
    if (s_cmdQueue && s_pendingCmd.cmd[0] == '\0')
    {
        xQueueReceive(s_cmdQueue, &s_pendingCmd, 0);
    }

    // --- Build NOP response with any pending command embedded ---
    t_IpcFrameHdr hdr = {};
    hdr.frameType = IPCF_TYPE_RESPONSE;
    hdr.seqNum = frame.seqNum;         // echo - the RP2350 discards stale/mismatched responses.
    hdr.command = IPCF_CMD_NOP;
    hdr.status = IPCF_STATUS_OK;
    hdr.payloadLen = 0;
    if (s_pendingCmd.cmd[0] != '\0')
    {
        strncpy(hdr.filename, s_pendingCmd.cmd, IPCF_FILENAME_LEN - 1);
        s_pendingSeq = frame.seqNum;       // the acknowledgement must name this NOP.
    }

    uint32_t respSize = IPCF_HEADER_SIZE + IPCF_CRC_SIZE;
    fspi.sendBinaryResp(&hdr, NULL, 0, respSize, portMAX_DELAY);
}

// ---------------------------------------------------------------------------
// Network command handlers (Celestite W5100 emulation).
// ---------------------------------------------------------------------------

void CommandProcessor::cmdNetCfg(const t_IpcFrameHdr &frame)
{
    // Return ESP32's WiFi STA network configuration.
    t_IpcFrameHdr hdr = {};
    hdr.frameType = IPCF_TYPE_RESPONSE;
    hdr.seqNum = frame.seqNum;         // echo - the RP2350 discards stale/mismatched responses.
    hdr.command = frame.command;

    // Get the default STA interface.
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!netif)
    {
        hdr.status = IPCF_STATUS_ERR;
        hdr.payloadLen = 0;
        fspi.sendBinaryResp(&hdr, NULL, 0, IPCF_HEADER_SIZE + IPCF_SECTOR_SIZE + IPCF_CRC_SIZE, portMAX_DELAY);   // 512-byte window (sectorCount 1).
        return;
    }

    esp_netif_ip_info_t ipInfo;
    esp_netif_get_ip_info(netif, &ipInfo);
    uint8_t mac[6];
    esp_netif_get_mac(netif, mac);

    // Pack: IP[4] + GW[4] + Subnet[4] + MAC[6] = 18 bytes.
    uint8_t payload[18];
    memcpy(payload, &ipInfo.ip.addr, 4);
    memcpy(payload + 4, &ipInfo.gw.addr, 4);
    memcpy(payload + 8, &ipInfo.netmask.addr, 4);
    memcpy(payload + 12, mac, 6);

    hdr.status = IPCF_STATUS_OK;
    hdr.payloadLen = 18;
    uint32_t respSize = IPCF_HEADER_SIZE + IPCF_SECTOR_SIZE + IPCF_CRC_SIZE;   // padded to the 512-byte window the RP2350 clocks.
    fspi.sendBinaryResp(&hdr, payload, 18, respSize, portMAX_DELAY);
}

#ifndef BUILD_SIM
// Every UDP PCB lwIP holds: local port [r = reuseaddr] -> remote ip:port when connected, and the
// netif index it is bound to, and the receive callback that names its owner against the ELF
// (recv_udp = a BSD socket, dns_recv / sntp_recv / dhcp_recv = that lwIP client). Printed before
// every UDP bind and whenever a bind fails with EADDRINUSE. It found the holder of the AUN port
// 32768 (Oct 2026): the IDF HTTP server's control socket on 127.0.0.1, default ctrl_port 32768,
// bound without SO_REUSEADDR - now moved to 32700 in WiFi::startWebserver.
static void netLogUdpPcbs(const char *why)
{
    char list[320]; int n = 0;
    for (struct udp_pcb *q = udp_pcbs; q != NULL && n < (int) sizeof(list) - 64; q = q->next)
    {
        char rip[IPADDR_STRLEN_MAX];
        ipaddr_ntoa_r(&q->remote_ip, rip, sizeof(rip));
        // The receive callback names the owner (resolve it against the ELF: recv_udp = a BSD socket,
        // dns_recv / sntp_recv / dhcp_recv / dhcps' handler = that lwIP client).
        n += snprintf(list + n, sizeof(list) - n, " %u%s%s%s:%u/if%u@%p", q->local_port,
                      (q->so_options & SOF_REUSEADDR) ? "r" : "", (q->flags & UDP_FLAGS_CONNECTED) ? "->" : "",
                      (q->flags & UDP_FLAGS_CONNECTED) ? rip : "", q->remote_port, (unsigned) q->netif_idx, (void *) q->recv);
    }
    ESP_LOGI("NET", "UDP PCBs in lwIP %s (localport[r]->remote:port/netif@recv):%s", why, list);
}
#endif

void CommandProcessor::cmdNetSocket(const t_IpcFrameHdr &frame)
{
    t_IpcFrameHdr hdr = {};
    hdr.frameType = IPCF_TYPE_RESPONSE;
    hdr.seqNum = frame.seqNum;         // echo - the RP2350 discards stale/mismatched responses.
    hdr.command = frame.command;

    uint8_t sockNum = frame.diskNo;
    uint8_t op = (uint8_t)(frame.sectorCount & 0xFF);
    uint8_t protocol = (uint8_t)frame.filename[2];
    uint16_t port = ((uint8_t)frame.filename[0] << 8) | (uint8_t)frame.filename[1];
    uint32_t ipAddr = frame.fileOffset;

    if (sockNum >= 4)
    {
        hdr.status = IPCF_STATUS_ERR;
        hdr.payloadLen = 0;
        fspi.sendBinaryResp(&hdr, NULL, 0, IPCF_HEADER_SIZE + IPCF_CRC_SIZE, portMAX_DELAY);
        return;
    }

    uint8_t resultStatus = 0x00;  // SOCK_CLOSED by default.

    switch (op)
    {
    case 0x01:  // OPEN
    {
        if (netSockFd[sockNum] >= 0)
        {
            // The RP2350 rebooted (or re-opened) while we still hold the previous socket: release it,
            // or the port it was bound to stays in use and the new LISTEN fails with EADDRINUSE.
            close(netSockFd[sockNum]);
            netSockFd[sockNum] = -1;
        }
        int type = (protocol == 1) ? SOCK_STREAM : SOCK_DGRAM;
        int fd = socket(AF_INET, type, 0);
        if (fd >= 0)
        {
            netSockFd[sockNum] = fd;
            int one = 1;
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));   // re-bind straight after a reboot.
            if (type == SOCK_DGRAM)
                setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));   // UDP: allow broadcast (Econet/AUN broadcasts).
            resultStatus = (protocol == 1) ? 0x13 : 0x22;  // SOCK_INIT or SOCK_UDP.
            ESP_LOGI("NET", "Socket %d opened: fd=%d proto=%d", sockNum, fd, protocol);
        }
        else
        {
            ESP_LOGE("NET", "Socket %d open failed: errno=%d", sockNum, errno);
        }
        break;
    }
    case 0x04:  // CONNECT
    {
        int fd = netSockFd[sockNum];
        if (fd < 0)
            break;

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ipAddr;  // Already in network byte order.
        addr.sin_port = htons(port);

        ESP_LOGI("NET", "Socket %d connecting to %d.%d.%d.%d:%d",
                 (int)sockNum, (int)(ipAddr & 0xFF), (int)((ipAddr >> 8) & 0xFF), (int)((ipAddr >> 16) & 0xFF), (int)((ipAddr >> 24) & 0xFF), (int)port);

        // Non-blocking connect with select() timeout to avoid blocking the SPI command loop.
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int ret = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
        if (ret == 0)
        {
            // Immediate connect (localhost or cached).
            resultStatus = 0x17;  // SOCK_ESTABLISHED.
            ESP_LOGI("NET", "Socket %d connected (immediate)", sockNum);
        }
        else if (errno == EINPROGRESS)
        {
            // Wait for connection with 5-second timeout via select().
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
            int sel = select(fd + 1, NULL, &wfds, NULL, &tv);
            if (sel > 0)
            {
                // Check if connect succeeded.
                int err = 0;
                socklen_t errLen = sizeof(err);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errLen);
                if (err == 0)
                {
                    resultStatus = 0x17;  // SOCK_ESTABLISHED.
                    ESP_LOGI("NET", "Socket %d connected", sockNum);
                }
                else
                {
                    resultStatus = 0x00;
                    ESP_LOGE("NET", "Socket %d connect error: %d", sockNum, err);
                    close(fd);
                    netSockFd[sockNum] = -1;
                }
            }
            else
            {
                resultStatus = 0x00;  // Timeout or error.
                ESP_LOGE("NET", "Socket %d connect timeout", sockNum);
                close(fd);
                netSockFd[sockNum] = -1;
            }
        }
        else
        {
            resultStatus = 0x00;  // SOCK_CLOSED on failure.
            ESP_LOGE("NET", "Socket %d connect failed: errno=%d", sockNum, errno);
            close(fd);
            netSockFd[sockNum] = -1;
        }

        // Restore blocking mode if still open.
        if (netSockFd[sockNum] >= 0)
            fcntl(fd, F_SETFL, flags);
        break;
    }
    case 0x02:  // LISTEN
    {
        int fd = netSockFd[sockNum];
        if (fd < 0)
            break;

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(port);

        int sockType = 0; socklen_t stLen = sizeof(sockType);
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &sockType, &stLen);
#ifndef BUILD_SIM
        // At every UDP bind (rare: one per RP2350 session), not once per boot - the ESP32's first
        // seconds are before any console is attached, so a once-per-boot line is never captured.
        if (sockType == SOCK_DGRAM)
            netLogUdpPcbs("before this UDP bind");
#endif
        if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
            (sockType == SOCK_DGRAM || listen(fd, 1) == 0))   // UDP: bound is "listening" - listen() is TCP-only in lwIP.
        {
            resultStatus = (sockType == SOCK_DGRAM) ? 0x22 : 0x14;  // SOCK_UDP stays / SOCK_LISTEN.
            netSockListen[sockNum] = (sockType != SOCK_DGRAM);
            ESP_LOGI("NET", "Socket %d %s on port %d", sockNum, sockType == SOCK_DGRAM ? "bound (UDP)" : "listening", port);
        }
        else
        {
            int err = errno;
            ESP_LOGE("NET", "Socket %d listen failed: errno=%d", sockNum, err);
#ifndef BUILD_SIM
            if (sockType == SOCK_DGRAM && err == EADDRINUSE)
                netLogUdpPcbs("- the port is held by one of these");
#endif
        }
        break;
    }
    case 0x10:  // CLOSE
    case 0x08:  // DISCON
    {
        int fd = netSockFd[sockNum];
        if (fd >= 0)
        {
            if (op == 0x08)
                shutdown(fd, SHUT_WR);
            close(fd);
            netSockFd[sockNum] = -1;
            netSockListen[sockNum] = false;
            ESP_LOGI("NET", "Socket %d closed", sockNum);
        }
        resultStatus = 0x00;  // SOCK_CLOSED.
        break;
    }
    case 0x20:  // STATUS - and, on a listening TCP socket, the accept: a waiting client takes the socket over
    {           // (listening fd closed, one client per socket, as a W5100 does). 0x14 listening, 0x17 up, 0x00 closed.
        int fd = netSockFd[sockNum];
        if (fd < 0) { resultStatus = 0x00; break; }
        if (netSockListen[sockNum])
        {
            int flags = fcntl(fd, F_GETFL, 0);
            fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            struct sockaddr_in from = {};
            socklen_t fromLen = sizeof(from);
            int cfd = accept(fd, (struct sockaddr *)&from, &fromLen);
            if (cfd >= 0)
            {
                close(fd);
                netSockFd[sockNum] = cfd;
                netSockListen[sockNum] = false;
                resultStatus = 0x17;
                ESP_LOGI("NET", "Socket %d accepted a client", sockNum);
            }
            else
                resultStatus = 0x14;
        }
        else
            resultStatus = 0x17;
        break;
    }
    default:
        ESP_LOGW("NET", "Unknown socket op: 0x%02X", op);
        break;
    }

    // Send 1-byte response with new socket status.
    hdr.status = IPCF_STATUS_OK;
    hdr.payloadLen = 1;
    uint32_t respSize = IPCF_HEADER_SIZE + 1 + IPCF_CRC_SIZE;
    fspi.sendBinaryResp(&hdr, &resultStatus, 1, respSize, portMAX_DELAY);
}

void CommandProcessor::cmdNetSend(const t_IpcFrameHdr &frameRef)
{
    // Private copy of the request header: the destination (fileOffset, filename[0..1]) is read after
    // the T2 payload transaction, which reuses the SPI buffers.
    const t_IpcFrameHdr frame = frameRef;
    t_IpcFrameHdr hdr = {};
    hdr.frameType = IPCF_TYPE_RESPONSE;
    hdr.seqNum = frame.seqNum;         // echo - the RP2350 discards stale/mismatched responses.
    hdr.command = frame.command;

    uint8_t sockNum = frame.diskNo;
    if (sockNum >= 4 || netSockFd[sockNum] < 0)
    {
        hdr.status = IPCF_STATUS_ERR;
        hdr.payloadLen = 0;
        fspi.sendBinaryResp(&hdr, NULL, 0, IPCF_HEADER_SIZE + IPCF_CRC_SIZE, portMAX_DELAY);
        return;
    }

    // Receive the T2 write payload (data to send over network).
    // Inline T2 receive: same logic as SDCard::receiveWritePayload but without private access.
    uint32_t txLen = frame.payloadLen;
    bool gotPayload = false;
    if (txLen > 0 && txLen <= IPCF_MAX_PAYLOAD)
    {
        uint32_t frameLen = (txLen + IPCF_CRC_SIZE + 3u) & ~3u;
        spi_slave_transaction_t t2 = {};
        t2.length = frameLen * 8;
        t2.rx_buffer = fspi.ipcCmdBuf;
        t2.tx_buffer = fspi.ipcRespBuf;
        if (spi_slave_transmit(FSPI_HOST, &t2, portMAX_DELAY) == ESP_OK)
        {
            // Verify CRC32.
            uint32_t recvCrc, calcCrc;
            memcpy(&recvCrc, fspi.ipcCmdBuf + txLen, IPCF_CRC_SIZE);
            calcCrc = esp_rom_crc32_le(0, fspi.ipcCmdBuf, txLen);
            if (calcCrc == recvCrc)
                gotPayload = true;
            else
                ESP_LOGE("NET", "Send payload CRC mismatch: calc=%08lx recv=%08lx", (unsigned long)calcCrc, (unsigned long)recvCrc);
        }
    }

    int32_t sent = 0;
    if (gotPayload && txLen > 0 && frame.fileOffset != 0)
    {
        // Addressed datagram (UDP): destination ip in fileOffset (network order), port in filename[0..1].
        struct sockaddr_in to = {};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = frame.fileOffset;
        to.sin_port = htons((uint16_t)(((uint8_t)frame.filename[0] << 8) | (uint8_t)frame.filename[1]));
        sent = sendto(netSockFd[sockNum], fspi.ipcCmdBuf, txLen, 0, (struct sockaddr *)&to, sizeof(to));
        if (sent < 0)
        {
            ESP_LOGE("NET", "Socket %d sendto failed: errno=%d", sockNum, errno);
            sent = 0;
        }
    }
    else if (gotPayload && txLen > 0)
    {
        sent = send(netSockFd[sockNum], fspi.ipcCmdBuf, txLen, 0);
        if (sent < 0)
        {
            ESP_LOGE("NET", "Socket %d send failed: errno=%d", sockNum, errno);
            sent = 0;
        }
        else
        {
            ESP_LOGI("NET", "Socket %d sent %d bytes", sockNum, (int)sent);
        }
    }

    // Response: header + CRC only (no payload).
    // FSPI_sendBinaryCmd expects write-command responses to have no payload
    // (it calculates T3 size as IPCF_HEADER_SIZE + CRC_SIZE for write ops).
    // Including a payload causes CRC offset mismatch.
    hdr.status = (sent > 0) ? IPCF_STATUS_OK : IPCF_STATUS_ERR;
    hdr.payloadLen = 0;
    uint32_t respSize = IPCF_HEADER_SIZE + IPCF_CRC_SIZE;
    fspi.sendBinaryResp(&hdr, NULL, 0, respSize, portMAX_DELAY);
}

void CommandProcessor::cmdNetRecv(const t_IpcFrameHdr &frame)
{
    t_IpcFrameHdr hdr = {};
    hdr.frameType = IPCF_TYPE_RESPONSE;
    hdr.seqNum = frame.seqNum;         // echo - the RP2350 discards stale/mismatched responses.
    hdr.command = frame.command;

    uint8_t sockNum = frame.diskNo;
    uint32_t earlyWindow = (uint32_t) frame.sectorCount * IPCF_SECTOR_SIZE;
    if (earlyWindow == 0 || earlyWindow > IPCF_MAX_PAYLOAD) earlyWindow = IPCF_MAX_PAYLOAD;
    if (sockNum >= 4 || netSockFd[sockNum] < 0)
    {
        hdr.status = IPCF_STATUS_OK;
        hdr.payloadLen = 0;
        fspi.sendBinaryResp(&hdr, NULL, 0, IPCF_HEADER_SIZE + earlyWindow + IPCF_CRC_SIZE, portMAX_DELAY);
        return;
    }

    // Set non-blocking for poll.
    int flags = fcntl(netSockFd[sockNum], F_GETFL, 0);
    fcntl(netSockFd[sockNum], F_SETFL, flags | O_NONBLOCK);

    static uint8_t recvBuf[IPCF_MAX_PAYLOAD];
    bool withSource = (frame.fileOffset == 0xFFFFFFFFu);   // recvfrom(): 6-byte source prefix (ip, port BE).
    // The RP2350 clocks a response of sectorCount x 512 payload bytes (its read-command rule); every
    // response below is padded to that window so the two ends stay in step. Addressed receives pass
    // the window in sectors; the legacy connected receive passes a byte count (x512, capped).
    uint32_t window = (uint32_t) frame.sectorCount * IPCF_SECTOR_SIZE;
    if (window == 0 || window > IPCF_MAX_PAYLOAD)
        window = IPCF_MAX_PAYLOAD;
    uint16_t reqSize = (uint16_t) window;
    uint32_t paddedResp = IPCF_HEADER_SIZE + window + IPCF_CRC_SIZE;

    int recvd;
    if (withSource)
    {
        struct sockaddr_in from = {};
        socklen_t fromLen = sizeof(from);
        uint16_t room = (uint16_t)(reqSize > 6 ? reqSize - 6 : 0);
        recvd = recvfrom(netSockFd[sockNum], recvBuf + 6, room, 0, (struct sockaddr *)&from, &fromLen);
        if (recvd > 0)
        {
            memcpy(recvBuf, &from.sin_addr.s_addr, 4);
            uint16_t sp = ntohs(from.sin_port);
            recvBuf[4] = (uint8_t)(sp >> 8);
            recvBuf[5] = (uint8_t)(sp & 0xFF);
            recvd += 6;
        }
    }
    else
        recvd = recv(netSockFd[sockNum], recvBuf, reqSize, 0);

    // Restore blocking mode.
    fcntl(netSockFd[sockNum], F_SETFL, flags);

    if (recvd <= 0)
    {
        // No data or error — return empty response.
        // Check if connection was closed by peer.
        if (recvd == 0)
        {
            ESP_LOGI("NET", "Socket %d: peer closed connection", sockNum);
            close(netSockFd[sockNum]);                // the status query then reads closed and the RP2350 starts again.
            netSockFd[sockNum] = -1;
            netSockListen[sockNum] = false;
        }
        hdr.status = IPCF_STATUS_OK;
        hdr.payloadLen = 0;
        // Use flags to signal peer close: flags bit 0 = peer disconnected.
        if (recvd == 0)
            hdr.flags = 0x04;  // Signal peer close.
        fspi.sendBinaryResp(&hdr, NULL, 0, paddedResp, portMAX_DELAY);
        return;
    }

    ESP_LOGI("NET", "Socket %d recv %d bytes", sockNum, recvd);
    hdr.status = IPCF_STATUS_OK;
    hdr.payloadLen = (uint16_t)recvd;
    fspi.sendBinaryResp(&hdr, recvBuf, recvd, paddedResp, portMAX_DELAY);
}

void CommandProcessor::cmdNetPing(const t_IpcFrameHdr &frame)
{
    t_IpcFrameHdr hdr = {};
    hdr.frameType = IPCF_TYPE_RESPONSE;
    hdr.seqNum = frame.seqNum;         // echo - the RP2350 discards stale/mismatched responses.
    hdr.command = frame.command;

    uint32_t targetIp = frame.fileOffset;

    // Use lwIP raw socket for ICMP echo.
    int sock = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    uint32_t rtt = 0xFFFFFFFF;  // Timeout sentinel.

    if (sock >= 0)
    {
        struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = targetIp;

        // Build ICMP echo request.
        uint8_t icmpPkt[64];
        memset(icmpPkt, 0, sizeof(icmpPkt));
        icmpPkt[0] = 8;   // Type: Echo Request.
        icmpPkt[1] = 0;   // Code: 0.
        icmpPkt[4] = 0x12; // ID high.
        icmpPkt[5] = 0x34; // ID low.
        icmpPkt[6] = 0;    // Seq high.
        icmpPkt[7] = 1;    // Seq low.
        // Checksum.
        uint32_t sum = 0;
        for (int i = 0; i < 64; i += 2)
            sum += (icmpPkt[i] << 8) | icmpPkt[i + 1];
        while (sum >> 16)
            sum = (sum & 0xFFFF) + (sum >> 16);
        uint16_t cksum = ~sum;
        icmpPkt[2] = (uint8_t)(cksum >> 8);
        icmpPkt[3] = (uint8_t)(cksum & 0xFF);

        int64_t t0 = esp_timer_get_time();
        int sent = sendto(sock, icmpPkt, 64, 0, (struct sockaddr *)&addr, sizeof(addr));
        if (sent > 0)
        {
            uint8_t pingRecvBuf[128];
            struct sockaddr_in from;
            socklen_t fromLen = sizeof(from);
            int pingRecvd = recvfrom(sock, pingRecvBuf, sizeof(pingRecvBuf), 0, (struct sockaddr *)&from, &fromLen);
            if (pingRecvd > 0)
            {
                int64_t t1 = esp_timer_get_time();
                rtt = (uint32_t)((t1 - t0) / 1000);  // Convert us to ms.
                ESP_LOGI("NET", "Ping %d.%d.%d.%d: RTT=%d ms",
                         (int)(targetIp & 0xFF), (int)((targetIp >> 8) & 0xFF), (int)((targetIp >> 16) & 0xFF), (int)((targetIp >> 24) & 0xFF), (int)rtt);
            }
            else
            {
                ESP_LOGW("NET", "Ping timeout");
            }
        }
        close(sock);
    }
    else
    {
        ESP_LOGE("NET", "Cannot create ICMP socket: errno=%d", errno);
    }

    // Response: no payload (FSPI expects write-style response for non-sector commands).
    // RTT encoded in sectorCount field (16-bit, ms). 0xFFFF = timeout.
    hdr.status = (rtt < 0xFFFFFFFF) ? IPCF_STATUS_OK : IPCF_STATUS_ERR;
    hdr.payloadLen = 0;
    hdr.sectorCount = (uint16_t)(rtt < 0xFFFF ? rtt : 0xFFFF);
    uint32_t respSize = IPCF_HEADER_SIZE + IPCF_CRC_SIZE;
    fspi.sendBinaryResp(&hdr, NULL, 0, respSize, portMAX_DELAY);
}

void CommandProcessor::cmdTime(const t_IpcFrameHdr &frame)
{
    // Return the wall clock for the RP2350's real-time-clock devices: local-time epoch seconds
    // plus a flag saying whether the clock has genuinely been set (browser POST or gateway SNTP).
    // Unset, the ESP32 free-runs from its boot epoch and the RP2350 should not copy it.
    t_IpcFrameHdr hdr = {};
    hdr.frameType = IPCF_TYPE_RESPONSE;
    hdr.seqNum = frame.seqNum;         // echo - the RP2350 discards stale/mismatched responses.
    hdr.command = frame.command;

    time_t    now    = time(nullptr);
    bool      synced = (now > (time_t)1600000000);   // Plausibly past 2020-09 = actually set.
    struct tm lt, gt;
    localtime_r(&now, &lt);
    gmtime_r(&now, &gt);

    // Local-time offset from the two decompositions (portable - no tm_gmtoff dependency).
    // The year-day difference is clamped to the day-boundary cases so a year wrap reads as ±1 day.
    int yd = lt.tm_yday - gt.tm_yday;
    if (yd > 1) yd = -1; else if (yd < -1) yd = 1;
    long offSec = (((long)yd * 24) + lt.tm_hour - gt.tm_hour) * 3600L + (lt.tm_min - gt.tm_min) * 60L;

    uint64_t epoch = (uint64_t)((int64_t)now + offSec);

    // Pack: epoch seconds u64 LE + synced flag = 9 bytes.
    uint8_t payload[9];
    for (int i = 0; i < 8; i++)
        payload[i] = (uint8_t)(epoch >> (8 * i));
    payload[8] = synced ? 1 : 0;

    hdr.status = IPCF_STATUS_OK;
    hdr.payloadLen = 9;
    fspi.sendBinaryResp(&hdr, payload, 9, IPCF_HEADER_SIZE + 9 + IPCF_CRC_SIZE, portMAX_DELAY);
}

// ---------------------------------------------------------------------------
// cmdStat — file size query. The RP2350 has no other way to size a file than reading at guessed
// offsets (the floppy driver's probe); a hard disc image of any size, a spool file or a teletext
// recording wants the number. Response: u32 LE size + u8 isDir; NOTFOUND when the path is absent.
// ---------------------------------------------------------------------------
void CommandProcessor::cmdStat(const t_IpcFrameHdr &frame)
{
    std::string filepath = SD_CARD_MOUNT_POINT "/";
    filepath.append(frame.filename);
    struct stat st;
    t_IpcFrameHdr hdr = {};
    hdr.frameType  = IPCF_TYPE_RESPONSE;
    hdr.seqNum     = frame.seqNum;
    hdr.command    = frame.command;
    if (stat(filepath.c_str(), &st) != 0)
    {
        hdr.status     = IPCF_STATUS_NOTFOUND;
        hdr.payloadLen = 0;
        fspi.sendBinaryResp(&hdr, NULL, 0, IPCF_HEADER_SIZE + IPCF_CRC_SIZE, portMAX_DELAY);
        return;
    }
    hdr.status     = IPCF_STATUS_OK;
    hdr.payloadLen = 5;
    uint8_t payload[5];
    uint32_t size = (uint32_t) st.st_size;
    for (int i = 0; i < 4; i++)
        payload[i] = (uint8_t) (size >> (8 * i));
    payload[4] = S_ISDIR(st.st_mode) ? 1 : 0;
    fspi.sendBinaryResp(&hdr, payload, 5, IPCF_HEADER_SIZE + 5 + IPCF_CRC_SIZE, portMAX_DELAY);
}

// ---------------------------------------------------------------------------
// start — spawn the waitForCommand task.
// ---------------------------------------------------------------------------
void CommandProcessor::start(void)
{
    init();
    xTaskCreate([](void *param) { static_cast<CommandProcessor *>(param)->waitForCommand(); }, "waitForCommand", TASK_STACK_SIZE, this, 12, NULL);
}

// ---------------------------------------------------------------------------
// processCommand — binary opcode dispatch.
//
// O(1) switch dispatch on frame.command (uint8_t), replacing the previous
// O(log n) std::map lookup on 3-char ASCII strings.
// ---------------------------------------------------------------------------
// Sequence number of the command currently being processed. Command handling is strictly
// serialized (one frame per SPI transaction), so a single global is safe. Response builders
// that don't receive the frame (SDCard.cpp) echo this - the RP2350 discards stale responses.
volatile uint8_t g_ipcRespSeq = 0;

void CommandProcessor::processCommand(const t_IpcFrameHdr &frame)
{
    ESP_LOGD(CMDPROCTAG, "CMD opcode=%02X seq=%u file=%.32s", frame.command, frame.seqNum, frame.filename);
    g_ipcRespSeq = frame.seqNum;

    // An RP2350 that does not acknowledge: any non-NOP command proves it is alive and has moved past
    // the last NOP exchange - retire any pending reverse command. One that acknowledges is only ever
    // retired by its acknowledgement: the boot flush NOPs ignore a command, and the INF that follows
    // them used to retire it unseen (a config save sent during the apply/reboot was lost).
    if (frame.command != IPCF_CMD_NOP && s_pendingCmd.cmd[0] != '\0' && !s_rpAcks)
        cpRetirePending();

    switch (frame.command)
    {
    case IPCF_CMD_NOP:
        cmdNop(frame);
        break;
    case IPCF_CMD_RDS:
        cmdReadSector(frame);
        break;
    case IPCF_CMD_RBURST:
        cmdReadBurst(frame);
        break;
    case IPCF_CMD_WRS:
        cmdWriteSector(frame);
        break;
    case IPCF_CMD_WBURST:
        cmdWriteBurst(frame);
        break;
    case IPCF_CMD_RFILE:
    case IPCF_CMD_RFD:
    case IPCF_CMD_RQD:
    case IPCF_CMD_RRF:
        cmdReadFile(frame);
        break;
    case IPCF_CMD_WFILE:
        cmdWriteFile(frame);
        break;
    case IPCF_CMD_INF:
        cmdReadInfo(frame);
        break;
    case IPCF_CMD_DIR:
        cmdReadDir(frame);
        break;
    case IPCF_CMD_MZFDIR:
        cmdMzfDir(frame);
        break;
    case IPCF_CMD_NET_CFG:
        cmdNetCfg(frame);
        break;
    case IPCF_CMD_NET_SOCK:
        cmdNetSocket(frame);
        break;
    case IPCF_CMD_NET_SEND:
        cmdNetSend(frame);
        break;
    case IPCF_CMD_NET_RECV:
        cmdNetRecv(frame);
        break;
    case IPCF_CMD_NET_PING:
        cmdNetPing(frame);
        break;
    case IPCF_CMD_TIME:
        cmdTime(frame);
        break;
    case IPCF_CMD_STAT:
        cmdStat(frame);
        break;
    default:
        cmdUnknown(frame);
        break;
    }
}
