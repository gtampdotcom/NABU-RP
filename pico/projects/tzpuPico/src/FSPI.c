/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            FSPI.c
// Created:         Jan 2025
// Version:         v1.1
// Author(s):       Philip Smart
// Description:     Function definitions to encapsulate the SPI interface using the RP SDK.
//                  v1.1: Binary IPC frame protocol.  DMA channels pre-allocated at init to avoid
//                        per-transfer claim/unclaim overhead and race risk.  GPIO interrupt on
//                        PIN_ESP_HS eliminates busy-poll delayMs() calls.  CRC32 replaces XOR.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
//            v1.10 Mar 2026 - Binary IPC, pre-alloc DMA, HS interrupt, CRC32, burst support.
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
#include "pico/mutex.h"
#include "hardware/spi.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "rp2350.h"
#include "FSPI.h"
#include "flash_ram.h"
#include "usb_bridge.h"
#include "ipc_protocol.h"

// ---------------------------------------------------------------------------
// Module-level state
// ---------------------------------------------------------------------------
static t_FSPI *fspi = NULL;

// Pre-allocated DMA channels — claimed once in FSPI_init(), never unclaimed.
static int gDmaTx = -1;
static int gDmaRx = -1;

// Cross-core mutex — protects the SPI peripheral, DMA channels, and ipcCmdBuf/ipcRespBuf
// from concurrent access by Core 0 (NOP polling, inter-core message handlers) and Core 1
// (RFS driver direct ESP_readSector/ESP_writeSector calls from Z80 emulator I/O handlers).
static mutex_t gFspiMutex;

// Handshake interrupt flag — set by GPIO IRQ callback when PIN_ESP_HS rises.
static volatile bool gHsReady = false;

// All-FF response frames with the handshake line high are the ESP32 with its pins at their reset
// defaults (10K pull-ups on HS and MISO): the chip is held in reset or sitting in its ROM download
// mode, where nothing on the ESP32 can reboot it (seen on the MZ-2500, 7 Nov 2026, after a USB CDC
// line-state change released its reset with BOOT still low - see tud_cdc_line_state_cb). After
// FSPI_FF_STORM_MS of it the link is declared dead and the ESP32 is reset into a normal boot by
// FSPI_resetESP32(); any good frame clears the run.
#define FSPI_FF_STORM_MS           30000u   // continuous all-FF before the ESP32 is reset
#define FSPI_FF_RESET_HOLDOFF_MS   60000u   // at most one reset per this interval
static uint32_t s_ffRunCount    = 0;       // consecutive all-FF frames (0 = none)
static uint32_t s_badRunCount   = 0;       // other bad frames in the current run (a 2 s quiet gap ends it)
static uint32_t s_badRunLastMs  = 0;
static uint32_t s_ffRunStartMs  = 0;       // when the current run began
static uint32_t s_ffLastResetMs = 0;       // last FSPI_resetESP32() from the storm detector
static uint32_t s_ffResets      = 0;       // storm-triggered resets since boot

// Reset the ESP32 into a normal boot: BOOT (GPIO 39) driven high, CHIP_PU (GPIO 40) pulsed low, then both
// released to their pull-ups with BOOT held through the strapping window. Core 0 or Core 1; ~70 ms.
void FSPI_resetESP32(void)
{
    gpio_put(PIN_ESP_MODE, 1);
    gpio_set_dir(PIN_ESP_MODE, GPIO_OUT);
    gpio_put(PIN_ESP_RST, 0);
    gpio_set_dir(PIN_ESP_RST, GPIO_OUT);
    sleep_ms(20);
    gpio_set_dir(PIN_ESP_RST, GPIO_IN);
    gpio_pull_up(PIN_ESP_RST);
    sleep_ms(50);                                   // BOOT must hold past the ESP32's strapping sample
    gpio_set_dir(PIN_ESP_MODE, GPIO_IN);
    gpio_pull_up(PIN_ESP_MODE);
    watchdog_update();
}

uint32_t FSPI_espResetCount(void)
{
    return s_ffResets;
}

// A response frame that is not IPCF_TYPE_RESPONSE. Cold path kept OUT of RAM (FSPI_sendBinaryCmd runs from RAM
// and on-chip RAM is full on the BBC personas): the all-FF-with-HS-high run is counted here, logged for the
// first few and then every 200th, and after FSPI_FF_STORM_MS the ESP32 is reset. Any other bad frame is
// logged as before and ends the run.
static void __attribute__((noinline)) fspiBadFrame(uint8_t opcode, const uint8_t *buf)
{
    bool allFF = (buf[0] == 0xFF) && gpio_get(PIN_ESP_HS);
    for (int i = 1; allFF && i < 8; i++)
        allFF = (buf[i] == 0xFF);
    if (!allFF)
    {
        // An ESP32 reboot (web GUI update, a power glitch) answers every poll with zeros until it is back:
        // log the first three of a run and then every 50th rather than one line per poll.
        uint32_t badNowMs = time_us_32() / 1000u;
        s_ffRunCount = 0;
        if ((badNowMs - s_badRunLastMs) > 2000u)
            s_badRunCount = 0;
        s_badRunLastMs = badNowMs;
        s_badRunCount++;
        if (s_badRunCount <= 3 || (s_badRunCount % 50) == 0)
            debugf("SPI: bad frameType=%02X cmd=%02X resp[0..7]=%02X%02X%02X%02X%02X%02X%02X%02X (%lu in a row)\r\n",
                   buf[0], opcode, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7],
                   (unsigned long) s_badRunCount);
        return;
    }

    // ESP32 pins at their pull-up defaults: in reset or in the ROM download mode (see the notes above).
    uint32_t nowMs = time_us_32() / 1000u;
    if (s_ffRunCount++ == 0)
        s_ffRunStartMs = nowMs;
    if (s_ffRunCount <= 3 || (s_ffRunCount % 200) == 0)
        debugf("SPI: all-FF frame with HS high (cmd=%02X, %lu in a row over %lu s) - ESP32 in reset or ROM download mode\r\n",
               opcode, (unsigned long) s_ffRunCount, (unsigned long) ((nowMs - s_ffRunStartMs) / 1000u));
    if ((nowMs - s_ffRunStartMs) >= FSPI_FF_STORM_MS &&
        (s_ffLastResetMs == 0 || (nowMs - s_ffLastResetMs) >= FSPI_FF_RESET_HOLDOFF_MS))
    {
        s_ffLastResetMs = nowMs;
        s_ffResets++;
        debugf("SPI: ESP32 unresponsive for %lu s - resetting it into a normal boot (reset %lu)\r\n",
               (unsigned long) ((nowMs - s_ffRunStartMs) / 1000u), (unsigned long) s_ffResets);
        FSPI_resetESP32();
        s_ffRunCount = 0;
    }
}

// SPI diagnostic counters — written to watchdog scratch[4] so they survive
// watchdog resets and can be displayed on the next successful boot.
// SPI diagnostic counters — written to watchdog scratch[4]:
// bits[31:28]=breadcrumbs(main.c), [27:24]=msgType(main.c),
// [23:18]=T1_timeout(6b), [17:12]=T3_timeout(6b), [11:6]=bad_frame(6b), [5:0]=ok(6b)
// Main.c writes the high byte; FSPI.c writes the low 24 bits.
static uint8_t gSpiDiagT1Timeout = 0;
static uint8_t gSpiDiagT3Timeout = 0;
static uint8_t gSpiDiagBadFrame = 0;
static uint8_t gSpiDiagOkCount = 0;

static inline void spiDiagUpdate(void)
{
    // Preserve high byte (breadcrumbs + msgType from main.c)
    watchdog_hw->scratch[4] = (watchdog_hw->scratch[4] & 0xFF000000) |
                               ((uint32_t) (gSpiDiagT1Timeout & 0x3F) << 18) |
                               ((uint32_t) (gSpiDiagT3Timeout & 0x3F) << 12) |
                               ((uint32_t) (gSpiDiagBadFrame & 0x3F) << 6) |
                               (uint32_t) (gSpiDiagOkCount & 0x3F);
}

// ---------------------------------------------------------------------------
// Handshake GPIO interrupt callback
// ---------------------------------------------------------------------------
static void hsIrqHandler(uint gpio, uint32_t events)
{
    if (gpio == PIN_ESP_HS && (events & GPIO_IRQ_EDGE_RISE))
    {
        gHsReady = true;
    }
}

// ---------------------------------------------------------------------------
// FSPI_init / FSPI_deinit
// ---------------------------------------------------------------------------
void FSPI_deinit(void)
{
    if (gDmaTx >= 0)
    {
        dma_channel_unclaim(gDmaTx);
        gDmaTx = -1;
    }
    if (gDmaRx >= 0)
    {
        dma_channel_unclaim(gDmaRx);
        gDmaRx = -1;
    }
    if (fspi)
    {
        free(fspi);
        fspi = NULL;
    }
}

// Initialisation of the SPI hardware and control structures.
bool FSPI_init(void)
{
    bool result = false;

    // Allocate the control / buffer structure. NOTE: the heap on this board is PSRAM, so the
    // struct body lands in PSRAM — that is fine for the legacy/bookkeeping fields but the DMA
    // buffers below MUST NOT be. See the t_FSPI comment in FSPI.h.
    fspi = (t_FSPI *) calloc(1, sizeof(t_FSPI));
    if (fspi)
    {
        // Bind the binary-IPC DMA buffers to statically-allocated SRAM (never on the QMI/AHB).
        // Keeping the SPI RX DMA destination in SRAM stops it stalling behind Core-1 Z80 PSRAM
        // bursts — which was overflowing the RX FIFO (CRC faults) and, under sustained load such
        // as a 1.44MB CP/M floppy load while the ESP serves the web GUI, wedging both cores on the
        // QMI long enough to trip the 30s watchdog (observed as resets at FSPI stage 0xA6/0xAF).
        static uint8_t s_ipcCmdBuf[IPCF_MAX_FRAME_SIZE]  __attribute__((aligned(4)));
        static uint8_t s_ipcRespBuf[IPCF_MAX_FRAME_SIZE] __attribute__((aligned(4)));
        fspi->ipcCmdBuf  = s_ipcCmdBuf;
        fspi->ipcRespBuf = s_ipcRespBuf;
        result = true;
    }

    // Initialise SPI peripheral.
    spi_init(FSPI_PERIPHERAL, FSPI_CLK_FREQ);
    spi_set_format(FSPI_PERIPHERAL, FSPI_DATABITS_PER_XFER, FSPI_DATA_POLARITY, FSPI_DATA_PHASE, FSPI_DATA_FORMAT);

    // Setup SPI GPIO pins.
    gpio_set_function(PIN_FSPI_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_FSPI_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(PIN_FSPI_MISO, GPIO_FUNC_SPI);
    gpio_set_function(PIN_FSPI_CS, GPIO_FUNC_SPI);

    bi_decl(bi_4pins_with_func(PIN_FSPI_MISO, PIN_FSPI_MOSI, PIN_FSPI_SCK, PIN_FSPI_CS, GPIO_FUNC_SPI));

    // CS as output, deasserted (high).
    // IMPORTANT: set the output register HIGH *before* enabling the output
    // direction.  gpio_init() resets the output register to 0 (LOW); if
    // gpio_set_dir(GPIO_OUT) were called first the pin would briefly drive CS
    // LOW (active), creating a spurious chip-select pulse visible to the
    // ESP32 SPI slave and triggering its ISR with garbage data.
    gpio_init(PIN_FSPI_CS);
    gpio_put(PIN_FSPI_CS, 1);             // set output register HIGH first
    gpio_set_dir(PIN_FSPI_CS, GPIO_OUT);  // then enable output (already HIGH)

    // Handshake line — input with pull-up.  Interrupt on rising edge.
    gpio_init(PIN_ESP_HS);
    gpio_pull_up(PIN_ESP_HS);
    gpio_set_dir(PIN_ESP_HS, GPIO_IN);
    gpio_set_irq_enabled_with_callback(PIN_ESP_HS, GPIO_IRQ_EDGE_RISE, true, hsIrqHandler);

    // Pre-allocate DMA channels — kept for the lifetime of the driver.
    gDmaTx = dma_claim_unused_channel(true);
    gDmaRx = dma_claim_unused_channel(true);

    // Initialize the cross-core mutex for SPI bus arbitration.
    mutex_init(&gFspiMutex);

    return (result);
}

// ---------------------------------------------------------------------------
// Timing helpers
// ---------------------------------------------------------------------------
void delayMs(int ms)
{
    sleep_ms(ms);
}

// ---------------------------------------------------------------------------
// waitForHandShake — wait for PIN_ESP_HS to reach the requested level.
// Uses the GPIO IRQ flag for rising-edge detection (much lower latency than
// the previous delayMs(1) polling loop).
// Returns true if the wait timed out, false if the level was reached.
// ---------------------------------------------------------------------------
bool waitForHandShake(bool level)
{
    // Maximum total wait: ESP_HANDSHAKE_TIMEOUT ms, polled at 100 µs intervals.
    int timeoutTicks = ESP_HANDSHAKE_TIMEOUT * 10;  // 10 × 100 µs = 1 ms per count

    if (level)
    {
        // Waiting for HIGH (rising edge).
        gHsReady = false;
        // If already high, no need to wait.
        if (gpio_get(PIN_ESP_HS))
            return false;

        // Poll the level as well as the edge flag.  The interrupt is the fast path, but an edge that
        // arrives in the window between clearing gHsReady and the gpio_get() above - or one lost to
        // coalescing - would otherwise never be seen, and this loop would run its full timeout with
        // the handshake line sitting high the whole time.
        while (!gHsReady && !gpio_get(PIN_ESP_HS) && timeoutTicks-- > 0)
        {
            sleep_us(100);
            if ((timeoutTicks % 1000) == 0) watchdog_update();  // Kick watchdog every 100ms (was once at 1s)
        }
        return (!gHsReady && !gpio_get(PIN_ESP_HS));
    }
    else
    {
        // Waiting for LOW (polling only — falling edge is less time-critical).
        while (gpio_get(PIN_ESP_HS) && timeoutTicks-- > 0)
        {
            sleep_us(100);
            if ((timeoutTicks % 1000) == 0) watchdog_update();  // Kick watchdog every 100ms (was once at 1s)
        }
        return (timeoutTicks <= 0);
    }
}

// Between the phases of one command the slave drops HS at the end of a transfer (post-transaction
// callback, microseconds) and raises it again as soon as its next transfer is queued. A fast handler
// (NET_SEND: parse, queue T2) re-raises it before this side has even looked, and a plain wait-for-LOW
// then sits out the whole ESP_HANDSHAKE_TIMEOUT with the slave ready - one second per datagram on the
// board, two per write in the simulator. So the inter-phase low wait is short: the drop always comes
// within microseconds, and if it is already over we simply go on to wait for HIGH.
static void __not_in_flash_func(waitForHandShakeLowBrief)(uint32_t maxUs)
{
    uint32_t t0 = time_us_32();
    while (gpio_get(PIN_ESP_HS) && (time_us_32() - t0) < maxUs)
        tight_loop_contents();
}

// ---------------------------------------------------------------------------
// CRC32 — standard IEEE 802.3 / Ethernet, reflected polynomial 0xEDB88320.
// Both sides (RP2350 and ESP32) must produce the same result for the same data.
// On ESP32: esp_rom_crc32_le(0, data, len) gives an identical CRC32.
// ---------------------------------------------------------------------------
uint32_t __not_in_flash_func(FSPI_crc32)(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFF;
    while (len--)
    {
        uint8_t b = *data++;
        for (int i = 0; i < 8; i++)
        {
            if ((crc ^ b) & 1u)
                crc = (crc >> 1) ^ 0xEDB88320u;
            else
                crc >>= 1;
            b >>= 1;
        }
    }
    return ~crc;
}

// ---------------------------------------------------------------------------
// DMA helpers — use pre-allocated channels (no claim/unclaim per transfer).
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// FSPI_dmaAbortSafe — abort a DMA channel that may be stalled on a wedged SPI FIFO.
//
// The pico-sdk dma_channel_abort() ends with `while (ctrl_trig & BUSY);` — an
// UNBOUNDED spin with NO watchdog kick. Per RP2040 errata RP2040-E13 (the same
// hazard exists on RP2350), a channel that is stalled waiting on a peripheral
// DREQ that never re-asserts (here: the SPI TX/RX FIFO frozen after the ESP32
// resets its SPI slave mid-frame) will keep BUSY set forever, so that spin never
// returns. Core 0 then stops feeding the watchdog and the ~30 s timer fires — the
// intermittent (~5-6 min) reset observed at boot stage ML:INF, the payload-heavy
// INF transfer being the one most likely to collide with an ESP32 SPI reinit.
//
// The E13 workaround: before aborting, repoint the channel's TREQ_SEL to the
// unpaced value (0x3f) via the non-triggering AL1_CTRL alias. The stalled AHB
// transfer then completes immediately instead of waiting on the dead DREQ, so the
// abort actually finishes. A bounded, watchdog-fed guard is kept as a backstop so
// this can never hang even if BUSY somehow lingers.
// ---------------------------------------------------------------------------
// BUILD_SIM: the six transfer primitives below drive the RP2350's SPI peripheral through DMA at the
// register level.  The pZ80sim host simulator has neither, so sim/src/vspi.c supplies the same symbols
// and hands each transfer to the virtual ESP32's SPI slave instead - the real ipc_protocol frames, and
// the CRC32 on both sides, still cross the link.  Preprocessor-only: with BUILD_SIM undefined the
// compiler sees the original text, so the RP2350 firmware image is unchanged.
#ifndef BUILD_SIM
static void __not_in_flash_func(FSPI_dmaAbortSafe)(uint chan)
{
    hw_clear_bits(&dma_hw->inte0, 1u << chan);        // mask IRQ (as the SDK does)
    hw_write_masked(&dma_hw->ch[chan].al1_ctrl,       // unpace: TREQ_SEL = 0x3f (RP2040-E13)
                    (0x3fu << DMA_CH0_CTRL_TRIG_TREQ_SEL_LSB),
                    DMA_CH0_CTRL_TRIG_TREQ_SEL_BITS);
    dma_hw->abort = 1u << chan;
    for (int guard = 200000;
         (dma_hw->ch[chan].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS) && guard > 0;
         guard--)
    {
        tight_loop_contents();
        if ((guard % 50000) == 0) watchdog_update();  // never stall the watchdog here
    }
}

// Full-duplex: send txData while simultaneously receiving into rxData.
// Both buffers must be at least `length` bytes.
void __not_in_flash_func(FSPI_spi_transfer_dma)(uint8_t *txData, uint8_t *rxData, size_t length)
{
    // TX channel.
    dma_channel_config cTx = dma_channel_get_default_config(gDmaTx);
    channel_config_set_transfer_data_size(&cTx, DMA_SIZE_8);
    channel_config_set_dreq(&cTx, spi_get_dreq(FSPI_PERIPHERAL, true));
    channel_config_set_read_increment(&cTx, true);
    channel_config_set_write_increment(&cTx, false);
    dma_channel_configure(gDmaTx, &cTx, &spi_get_hw(FSPI_PERIPHERAL)->dr, txData, length, false);

    // RX channel — elevated to HIGH PRIORITY so the SPI RX FIFO (4-byte deep)
    // is drained before core-1's PSRAM QMI accesses can stall the AHB crossbar
    // and cause FIFO overflow / dropped bytes mid-transfer.
    dma_channel_config cRx = dma_channel_get_default_config(gDmaRx);
    channel_config_set_transfer_data_size(&cRx, DMA_SIZE_8);
    channel_config_set_dreq(&cRx, spi_get_dreq(FSPI_PERIPHERAL, false));
    channel_config_set_read_increment(&cRx, false);
    channel_config_set_write_increment(&cRx, true);
    channel_config_set_high_priority(&cRx, true);  // preempt lower-priority DMA
    dma_channel_configure(gDmaRx, &cRx, rxData, &spi_get_hw(FSPI_PERIPHERAL)->dr, length, false);

    gpio_put(PIN_FSPI_CS, 0);
    dma_start_channel_mask((1u << gDmaTx) | (1u << gDmaRx));

    // Wait for DMA with timeout + watchdog kicks. The original
    // dma_channel_wait_for_finish_blocking had NO timeout — if DMA hung
    // (e.g., AHB bus contention with Core 1 PSRAM QMI), it blocked forever
    // without kicking the watchdog, causing repeated watchdog resets.
    {
        int dmaWaitUs = 2000000;  // 2 second max (8KB at 10MHz SPI = ~6.6ms)
        while ((dma_channel_is_busy(gDmaTx) || dma_channel_is_busy(gDmaRx)) && dmaWaitUs > 0)
        {
            tight_loop_contents();
            dmaWaitUs--;
            if ((dmaWaitUs % 1000000) == 0)
                watchdog_update();
        }
        if (dmaWaitUs <= 0)
        {
            // DMA hung — errata-safe abort (bounded + watchdog-fed; the SDK's
            // dma_channel_abort() would spin forever here on a stalled DREQ) and
            // release CS.
            FSPI_dmaAbortSafe(gDmaTx);
            FSPI_dmaAbortSafe(gDmaRx);
            gpio_put(PIN_FSPI_CS, 1);
            // Flush the PL022's stuck FIFO/state machine so the NEXT transfer starts
            // clean: clearing SSE empties both FIFOs; re-setting it re-enables the
            // peripheral with its baud/format config intact. Without this a single
            // wedged frame would fail every subsequent transfer.
            hw_clear_bits(&spi_get_hw(FSPI_PERIPHERAL)->cr1, SPI_SSPCR1_SSE_BITS);
            hw_set_bits(&spi_get_hw(FSPI_PERIPHERAL)->cr1, SPI_SSPCR1_SSE_BITS);
            plogf("DMA!");
            return;
        }
    }

    // DMB: ensure DMA writes to rxData are visible to the CPU before we read them.
    // Required on Cortex-M33 when DMA and CPU share the same AHB-Lite fabric.
    __dmb();
    gpio_put(PIN_FSPI_CS, 1);
}

void __not_in_flash_func(FSPI_spi_send_data_dma)(uint8_t *data, size_t length)
{
    dma_channel_config cTx = dma_channel_get_default_config(gDmaTx);
    channel_config_set_transfer_data_size(&cTx, DMA_SIZE_8);
    channel_config_set_dreq(&cTx, spi_get_dreq(FSPI_PERIPHERAL, true));
    channel_config_set_read_increment(&cTx, true);
    channel_config_set_write_increment(&cTx, false);
    dma_channel_configure(gDmaTx, &cTx, &spi_get_hw(FSPI_PERIPHERAL)->dr, data, length, false);

    gpio_put(PIN_FSPI_CS, 0);
    dma_start_channel_mask(1u << gDmaTx);
    dma_channel_wait_for_finish_blocking(gDmaTx);
    gpio_put(PIN_FSPI_CS, 1);
}

size_t __not_in_flash_func(FSPI_spi_send_data)(uint8_t *data, size_t length)
{
    size_t result = 0;
    bool timeExpired;

    uint32_t ints = save_and_disable_interrupts();
    timeExpired = waitForHandShake(true);
    if (!timeExpired)
    {
        gpio_put(PIN_FSPI_CS, 0);
        result = spi_write_blocking(FSPI_PERIPHERAL, data, length);
        gpio_put(PIN_FSPI_CS, 1);
        sleep_ms(1);
    }
    restore_interrupts(ints);

    return (result);
}

size_t __not_in_flash_func(FSPI_spi_receive_data)(uint8_t *data, size_t length)
{
    size_t result = 0;
    bool timeExpired;

    uint32_t ints = save_and_disable_interrupts();
    timeExpired = waitForHandShake(true);
    if (!timeExpired)
    {
        gpio_put(PIN_FSPI_CS, 0);
        result = spi_read_blocking(FSPI_PERIPHERAL, 0x00, data, length);
        gpio_put(PIN_FSPI_CS, 1);
    }
    restore_interrupts(ints);

    return (result);
}

size_t __not_in_flash_func(FSPI_spi_receive_data_dma)(uint8_t *data, size_t length)
{
    bool timeExpired = waitForHandShake(true);
    if (timeExpired)
        return 0;

    dma_channel_config cRx = dma_channel_get_default_config(gDmaRx);
    channel_config_set_transfer_data_size(&cRx, DMA_SIZE_8);
    channel_config_set_dreq(&cRx, spi_get_dreq(FSPI_PERIPHERAL, false));
    channel_config_set_read_increment(&cRx, false);
    channel_config_set_write_increment(&cRx, true);
    dma_channel_configure(gDmaRx, &cRx, data, &spi_get_hw(FSPI_PERIPHERAL)->dr, length, false);

    gpio_put(PIN_FSPI_CS, 0);
    dma_start_channel_mask(1u << gDmaRx);
    dma_channel_wait_for_finish_blocking(gDmaRx);
    gpio_put(PIN_FSPI_CS, 1);

    waitForHandShake(false);
    return length;
}
#endif  // !BUILD_SIM

// ---------------------------------------------------------------------------
// Last IPC response status from FSPI_sendBinaryCmd (set on the error path). Callers read it after a
// NULL return to distinguish a permanent failure (IPCF_STATUS_NOTFOUND) from a transient SPI error.
volatile uint8_t g_fspiLastStatus = IPCF_STATUS_OK;

// FSPI_sendBinaryCmd — Binary IPC SPI command protocol.
//
// Transaction sequence:
//   1. [TX 64B command header]   RP2350 → ESP32   (HS must be HIGH first)
//   2. [TX write payload + CRC]  RP2350 → ESP32   (write cmds only; HS HIGH again)
//   3. [RX response frame]       ESP32  → RP2350  (HS HIGH; RP2350 clocks with zeros)
//
// Returns pointer into ipcRespBuf at start of payload (after 64-byte header),
// or NULL on timeout / bad response / CRC mismatch.
// *outPayloadLen is set to the number of valid bytes in the payload region.
// ---------------------------------------------------------------------------
// RAM-RESIDENT (2026-09-30): third distinct flash-resident function on the core-0 SPI service
// path to take an UNDEFINSTR on a valid instruction (after tu_fifo_write_n and
// processInterCoreCommands - the latter never faulted again once moved to RAM). The whole SPI
// hot path now runs from RAM so a corrupted XIP instruction refill cannot land here.
volatile uint8_t g_fspiQuiet = 0;    // set by callers probing for an expected failure (e.g. a read beyond EOF).

// Per-opcode timing (dbgsh 'ipcstat'). The inner transaction stamps its phases; the wrapper below files
// them: mutex wait, ESP32 service (command sent -> the ESP32 raises HS for the response, i.e. its whole
// processing time including any SD access) and the SPI transfers. All on Core 0 under gFspiMutex.
t_FspiStat g_fspiStat[FSPI_STAT_OPS];
static uint32_t s_tLocked, s_tSent, s_tReady;
static uint8_t  s_respCached;

void FSPI_statClear(void)
{
    memset(g_fspiStat, 0, sizeof(g_fspiStat));
}

static uint8_t *__not_in_flash_func(fspiSendBinaryCmd)(uint8_t opcode,
                            const char *filename,
                            uint32_t fileOffset,
                            uint16_t sectorCount,
                            uint8_t diskNo,
                            uint8_t seq,
                            uint8_t *writeData,
                            uint32_t writeLen,
                            uint32_t *outPayloadLen)
{
    // Reset the per-call IPC status. On a NULL return the caller can read g_fspiLastStatus to tell a
    // permanent failure (IPCF_STATUS_NOTFOUND — file/sector missing) from a transient SPI error, and
    // skip pointless retries.
    g_fspiLastStatus = IPCF_STATUS_OK;

    // Increment combined ok+error counters as a call tracker (sum = total calls).
    // The high byte of scratch[4] is managed by main.c (breadcrumbs + msgType).

    // Try to acquire SPI mutex with timeout.
    {
        int mutexWaitMs = 10000;  // 10s max wait
        watchdog_hw->scratch[6] = 0xA0;  // FSPI phase: mutex acquire
        while (!mutex_try_enter(&gFspiMutex, NULL) && mutexWaitMs > 0)
        {
            sleep_ms(1);
            mutexWaitMs--;
            if ((mutexWaitMs % 1000) == 0)
                watchdog_update();
        }
        if (mutexWaitMs <= 0)
        {
            debugf("SPI: mutex timeout cmd=%02X\r\n", opcode);
            return NULL;
        }
    }
    s_tLocked = time_us_32();

    // --- Build command header ---
    t_IpcFrameHdr *cmd = (t_IpcFrameHdr *) fspi->ipcCmdBuf;
    memset(cmd, 0, IPCF_HEADER_SIZE);
    cmd->frameType = IPCF_TYPE_COMMAND;
    cmd->command = opcode;
    cmd->seqNum = seq;
    cmd->sectorCount = sectorCount;
    cmd->fileOffset = fileOffset;
    cmd->diskNo = diskNo;
    cmd->payloadLen = (uint16_t) (writeData ? writeLen : 0);
    if (filename)
        memcpy(cmd->filename, filename, IPCF_FILENAME_LEN);

    // === Transaction 1: Send 64-byte command header ===
    // Flush any stale RX FIFO bytes left by a previous failed transaction. BOUNDED: the FIFO is only 4-8 deep, but if
    // the ESP32 reset mid-transfer the peripheral can be left with RNE stuck set — an unbounded drain would then spin
    // here forever without kicking the watchdog (observed as a periodic ~5-min watchdog reset at stage ML:INF, the
    // payload-heavy transfer most likely to collide with an ESP32 SPI-slave reinit). Cap it and move on.
    for (int drainGuard = 256; drainGuard > 0 && spi_is_readable(FSPI_PERIPHERAL); drainGuard--)
        (void) spi_get_hw(FSPI_PERIPHERAL)->dr;

    watchdog_hw->scratch[6] = 0xA1;  // FSPI phase: T1 handshake wait
    if (waitForHandShake(true))
    {
        if (gSpiDiagT1Timeout < 255) gSpiDiagT1Timeout++;
        spiDiagUpdate();
        plogf("h");  // T1 HS timeout
        debugf("SPI: T1 HS timeout cmd=%02X HS=%d\r\n", opcode, gpio_get(PIN_ESP_HS));
        watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
        return NULL;
    }
    plogf("1");  // T1 HS ok, starting DMA
    {
        uint32_t ints = save_and_disable_interrupts();
        watchdog_hw->scratch[6] = 0xA2;  // FSPI phase: T1 DMA
        FSPI_spi_transfer_dma(fspi->ipcCmdBuf, fspi->ipcRespBuf, IPCF_HEADER_SIZE);
        restore_interrupts(ints);
    }
    plogf(".");  // T1 DMA done
    // Wait for HS to go LOW — ESP32 post_trans_cb clears HS after T1 completes.
    watchdog_hw->scratch[6] = 0xA3;  // FSPI phase: T1 handshake-low wait
    waitForHandShakeLowBrief(3000);
    plogf(",");  // T1 HS LOW ok

    // === Transaction 2 (write commands only): Send data payload + CRC32 ===
    if (writeData && writeLen > 0)
    {
        // Build: payload | CRC32 into ipcCmdBuf (SRAM). ipcCmdBuf is IPCF_MAX_FRAME_SIZE bytes —
        // safely holds writeLen + 4.
        // writeData is typically a PSRAM pointer (emulation RAM: CMT / RAM-file / scheduled sector
        // writes). The single bulk memcpy below is the ONE unavoidable PSRAM read to stage the payload;
        // the CRC is then computed over the SRAM copy (fspi->ipcCmdBuf), NOT re-read byte-by-byte from
        // PSRAM. That halves this path's Core-0 PSRAM traffic and keeps the CRC loop off the QMI, where
        // it would otherwise contend with the Core-1 Z80's PSRAM bursts (same rationale as the SRAM
        // DMA-buffer move — belt-and-braces against QMI/AHB contention wedging Core 0 mid-transfer).
        memcpy(fspi->ipcCmdBuf, writeData, writeLen);
        uint32_t wCrc = FSPI_crc32(fspi->ipcCmdBuf, writeLen);
        memcpy(fspi->ipcCmdBuf + writeLen, &wCrc, IPCF_CRC_SIZE);

        watchdog_hw->scratch[6] = 0xA4;  // FSPI phase: T2 handshake wait
        if (waitForHandShake(true))
        {
            debugf("SPI: T2 HS timeout cmd=%02X HS=%d\r\n", opcode, gpio_get(PIN_ESP_HS));
            watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
            return NULL;
        }
        {
            // Round T2 frame up to a 4-byte boundary.
            // ESP32 SPI slave DMA requires transaction sizes to be multiples of 4 bytes;
            // if not, the DMA silently truncates received data, potentially dropping the
            // last CRC byte(s).  Zero-pad ipcCmdBuf after the CRC so the ESP32 receives
            // the same rounded-up length without seeing garbage bytes.
            uint32_t t2Raw = writeLen + IPCF_CRC_SIZE;
            uint32_t t2Wire = (t2Raw + 3u) & ~3u;
            if (t2Wire > t2Raw)
                memset(fspi->ipcCmdBuf + t2Raw, 0, t2Wire - t2Raw);

            uint32_t ints = save_and_disable_interrupts();
            watchdog_hw->scratch[6] = 0xA5;  // FSPI phase: T2 DMA
            FSPI_spi_transfer_dma(fspi->ipcCmdBuf, fspi->ipcRespBuf, t2Wire);
            restore_interrupts(ints);
        }
        // Wait for HS LOW after T2 before watching for T3 HIGH (brief: see waitForHandShakeLowBrief).
        waitForHandShakeLowBrief(3000);
    }

    s_tSent = time_us_32();

    // === Transaction 3: Receive response (header + payload + CRC32) ===
    // Calculate expected response frame size:
    //   read commands:  header + sectorCount × 512 + CRC32
    //   write commands: header + CRC32 (just status, no payload returned)
    //   INF command:    header + CRC32
    //   DIR command:    header + variable payload + CRC32 (use max frame size)
    uint32_t respPayload;
    if (opcode == IPCF_CMD_DIR || opcode == IPCF_CMD_MZFDIR)
        respPayload = IPCF_MAX_PAYLOAD;  // variable-length — allocate max so the whole payload + CRC gets clocked
    else
        respPayload = (writeData == NULL && sectorCount > 0) ? (uint32_t) sectorCount * IPCF_SECTOR_SIZE : 0;
    uint32_t respSize = IPCF_HEADER_SIZE + respPayload + IPCF_CRC_SIZE;
    if (respSize > IPCF_MAX_FRAME_SIZE)
        respSize = IPCF_MAX_FRAME_SIZE;

    // Zero the TX side so we send a clean NOP frame.
    memset(fspi->ipcCmdBuf, 0, respSize);

    // Drain any stale bytes left in the SPI RX FIFO from prior transactions. BOUNDED (see T1 drain above) so a stuck
    // peripheral can't spin here forever without kicking the watchdog.
    for (int drainGuard = 256; drainGuard > 0 && spi_is_readable(FSPI_PERIPHERAL); drainGuard--)
        (void) spi_get_hw(FSPI_PERIPHERAL)->dr;

    watchdog_hw->scratch[6] = 0xA6;  // FSPI phase: T3 handshake wait
    // A page of a folder with thousands of files takes the ESP32 seconds: it looks up each file from the folder's start.
    int  waits   = opcode == IPCF_CMD_DIR ? 20 : 1;
    bool timeout = true;
    while (timeout && waits-- > 0)
        timeout = waitForHandShake(true);
    if (timeout)
    {
        if (gSpiDiagT3Timeout < 255) gSpiDiagT3Timeout++;
        spiDiagUpdate();
        plogf("H");  // T3 HS timeout
        debugf("SPI: T3 HS timeout cmd=%02X HS=%d\r\n", opcode, gpio_get(PIN_ESP_HS));
        watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
        return NULL;
    }
    plogf("3");  // T3 HS ok, starting DMA
    s_tReady = time_us_32();
    {
        uint32_t ints = save_and_disable_interrupts();
        watchdog_hw->scratch[6] = 0xA7;  // FSPI phase: T3 DMA
        FSPI_spi_transfer_dma(fspi->ipcCmdBuf, fspi->ipcRespBuf, respSize);
        restore_interrupts(ints);
    }
    plogf(".");  // T3 DMA done

    // --- Validate response header ---
    t_IpcFrameHdr *resp = (t_IpcFrameHdr *) fspi->ipcRespBuf;
    if (resp->frameType != IPCF_TYPE_RESPONSE)
    {
        if (gSpiDiagBadFrame < 255) gSpiDiagBadFrame++;
        spiDiagUpdate();
        fspiBadFrame(opcode, fspi->ipcRespBuf);   // logging + the all-FF storm detector, out of RAM
        watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
        return NULL;
    }
    s_ffRunCount = 0;   // a real frame: the ESP32 is alive
    // --- SEQUENCE + OPCODE VALIDATION (2026-09-30: the CMT-era core-0 corruption saga) ---
    // seqNum was stamped on every command and NEVER checked on responses. After a T1/T3
    // timeout the ESP32 can deliver the TIMED-OUT command's response in the NEXT transaction:
    // valid frameType, valid CRC - and the wrong answer. From then on every response belongs
    // to the PREVIOUS request (a NOP poller parsing a file-chunk frame, a chunk loop parsing
    // an INF frame) until a resync - the source of the delayed wild-pointer crashes. A late
    // frame is DISCARDED here like any bad frame; the caller's retry re-aligns the stream.
    // (seq tolerated as 0 for ESP32 firmware that predates the echo - opcode still guards.)
    if (resp->command != opcode || (resp->seqNum != 0 && resp->seqNum != seq))
    {
        if (gSpiDiagBadFrame < 255) gSpiDiagBadFrame++;
        spiDiagUpdate();
        debugf("SPI: stale response seq=%u/%u cmd=%02X/%02X - discarded\r\n",
               resp->seqNum, seq, resp->command, opcode);
        watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
        return NULL;
    }
    if (resp->status != IPCF_STATUS_OK)
    {
        g_fspiLastStatus = resp->status;   // Let callers fail fast on NOTFOUND (no retries).
        if (!g_fspiQuiet)
            debugf("SPI: error status=%02X cmd=%02X\r\n", resp->status, opcode);
        watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
        return NULL;
    }

    // --- Bounds-check payloadLen BEFORE using it as an index ---
    // resp->payloadLen is a raw uint16 straight off the wire (0..65535). If the ESP32
    // returns a garbage frame whose frameType/status bytes happen to pass the two checks
    // above — which occurs while it is mid OOB SPI-slave reinit — an out-of-range
    // payloadLen would drive the memcpy/CRC below to read tens of KB past the ~8 KB
    // ipcRespBuf into unmapped RAM, hard-faulting Core 0 (no Core-0 fault handler → spin
    // → 30 s watchdog, observed as the intermittent ML:INF reset). Only respSize bytes were
    // actually clocked in, so the payload cannot legitimately exceed that frame.
    uint32_t maxPayload = (respSize > IPCF_HEADER_SIZE + IPCF_CRC_SIZE)
                              ? (respSize - IPCF_HEADER_SIZE - IPCF_CRC_SIZE) : 0;
    if (resp->payloadLen > maxPayload)
    {
        if (gSpiDiagBadFrame < 255) gSpiDiagBadFrame++;
        spiDiagUpdate();
        debugf("SPI: bad payloadLen=%u max=%lu cmd=%02X\r\n",
               (unsigned) resp->payloadLen, (unsigned long) maxPayload, opcode);
        watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
        return NULL;
    }

    watchdog_hw->scratch[6] = 0xA8;  // FSPI phase: T3 CRC/validate
    // --- Verify CRC32 of received frame (header + payload) ---
    uint32_t rxCrc;
    memcpy(&rxCrc, fspi->ipcRespBuf + IPCF_HEADER_SIZE + resp->payloadLen, IPCF_CRC_SIZE);
    uint32_t calcCrc = FSPI_crc32(fspi->ipcRespBuf, IPCF_HEADER_SIZE + resp->payloadLen);
    if (calcCrc != rxCrc)
    {
        debugf("SPI: CRC mismatch calc=%08X rx=%08X cmd=%02X len=%u\r\n", calcCrc, rxCrc, opcode, resp->payloadLen);
        watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
        return NULL;
    }

    if (outPayloadLen)
        *outPayloadLen = resp->payloadLen;
    s_respCached = (resp->flags & IPCF_FLAG_CACHED) ? 1 : 0;
    if (gSpiDiagOkCount < 255) gSpiDiagOkCount++;
    spiDiagUpdate();
    watchdog_hw->scratch[6] = 0xAF; /* FSPI exited */ mutex_exit(&gFspiMutex);
    return fspi->ipcRespBuf + IPCF_HEADER_SIZE;
}

uint8_t *__not_in_flash_func(FSPI_sendBinaryCmd)(uint8_t opcode,
                            const char *filename,
                            uint32_t fileOffset,
                            uint16_t sectorCount,
                            uint8_t diskNo,
                            uint8_t seq,
                            uint8_t *writeData,
                            uint32_t writeLen,
                            uint32_t *outPayloadLen)
{
    uint32_t t0 = time_us_32();
    s_tLocked = s_tSent = s_tReady = 0;
    s_respCached = 0;
    uint8_t *p = fspiSendBinaryCmd(opcode, filename, fileOffset, sectorCount, diskNo, seq, writeData, writeLen, outPayloadLen);
    uint32_t tEnd = time_us_32();

    t_FspiStat *st = &g_fspiStat[opcode < FSPI_STAT_OPS - 1 ? opcode : FSPI_STAT_OPS - 1];
    uint32_t tot = tEnd - t0;
    st->calls++;
    st->totUs += tot;
    if (tot > st->maxUs) st->maxUs = tot;
    if (p == NULL)
        st->fails++;
    if (s_tLocked)
        st->mtxUs += s_tLocked - t0;
    if (s_tSent && s_tReady)
    {
        uint32_t svc = s_tReady - s_tSent;
        st->svcN++;
        st->xferUs += (s_tSent - s_tLocked) + (tEnd - s_tReady);
        if (s_respCached) { st->cached++; st->svcCachedUs += svc; }
        else              { st->svcUs += svc; if (svc > st->maxSvcUs) st->maxSvcUs = svc; }
    }
    return p;
}

// ---------------------------------------------------------------------------
// Legacy UART command path — kept for INF and OOB use.
// ---------------------------------------------------------------------------

bool FSPI_decodeResponse(const char *respStr, int count)
{
    fspi->respCount = 0;
    char *token = strtok((char *) respStr, ",");
    while (token && fspi->respCount < FSPI_MAX_RESPONSES)
    {
        while (*token == ' ' || *token == '\t')
            token++;
        size_t len = strlen(token);
        while (len > 0 && (token[len - 1] == ' ' || token[len - 1] == '\t'))
            len--;

        size_t cpLen = (len >= FSPI_MAX_RESP_SIZE) ? FSPI_MAX_RESP_SIZE : len;
        strncpy(fspi->respArray[fspi->respCount], token, cpLen);
        fspi->respArray[fspi->respCount][cpLen] = '\0';
        fspi->respCount++;

        token = strtok(NULL, ",");
    }
    return true;
}

t_FSPI *FSPI_sendCommand(const char *cmd)
{
    int cmdRetries = ESP_CMD_MAX_RETRIES;
    int cmdRespSize = 0;
    bool result = false;

    while (!result && cmdRetries-- > 0)
    {
#ifdef FSPI_DEBUG
        debugf("Send Command:%s\r\n", cmd);
#endif
        result = uartWriteFrame(cmd, strlen(cmd));
        if (result)
        {
            for (volatile int cmdRespTimeout = ESP_CMD_RESP_TIMEOUT; cmdRespTimeout > 0 && (cmdRespSize = uartReadFrame((char *) fspi->dataBuf)) == 0;
                 cmdRespTimeout--)
            {
                sleep_ms(1);
            }
#ifdef FSPI_DEBUG
            for (int idx = 0; idx < cmdRespSize; idx++)
                debugf("%c", fspi->dataBuf[idx]);
            debugf("\r\n");
#endif
            if (cmdRespSize > 0)
                result = FSPI_decodeResponse((char *) fspi->dataBuf, cmdRespSize);
            else
            {
                debugf("No Response:%s,%d\r\n", fspi->dataBuf, cmdRespSize);
                result = false;
            }
        }
        else
        {
            debugf("Failed to write cmd frame:%s\r\n", cmd);
        }

        if (!result)
            FSPI_sendOOB(FSPI_OOB_CMD_RESET_INPUT);
    }

    return (result == true ? fspi : NULL);
}

bool FSPI_sendOOB(uint32_t cmd)
{
    int cmdRetries = ESP_CMD_MAX_RETRIES;
    bool result = false;
    while (!result && cmdRetries-- > 0)
        result = uartWriteOOB(cmd);
    return result;
}

bool FSPI_getResponse(void)
{
    int cmdRespSize = 0;
    bool result = false;

    for (int cmdRespTimeout = ESP_CMD_RESP_TIMEOUT; cmdRespTimeout > 0 && (cmdRespSize = uartReadFrame((char *) fspi->dataBuf)) == 0; cmdRespTimeout--)
    {
        sleep_ms(1);
    }
#ifdef FSPI_DEBUG
    for (int idx = 0; idx < cmdRespSize; idx++)
        debugf("%c", fspi->dataBuf[idx]);
    debugf("\r\n");
#endif
    if (cmdRespSize > 0)
        result = FSPI_decodeResponse((char *) fspi->dataBuf, cmdRespSize);

    return result;
}

// Legacy blocking single-block SPI data transfer (still used by INF path).
bool FSPI_sendData(uint8_t *data, size_t length)
{
    return (FSPI_spi_send_data(data, length) == length);
}

int FSPI_receiveData(uint8_t *buffer, size_t length, size_t timeout)
{
    int rcvdCnt = 0;
    size_t timeOut = (timeout == 0 ? 0xFFFFFFFF : timeout);

    while (timeOut > 0 && (rcvdCnt = FSPI_spi_receive_data(buffer, length)) == 0)
    {
        sleep_ms(1);
        timeOut--;
    }
    return rcvdCnt;
}

// ---------------------------------------------------------------------------
// Utility functions
// ---------------------------------------------------------------------------

uint8_t FSPI_calculateChecksum(uint8_t *data, size_t length)
{
    uint8_t checksum = 0;
    for (size_t i = 0; i < length; i++)
        checksum ^= data[i];
    return checksum;
}

const char *FSPI_getClassName(void)
{
    return "FSPI";
}

void FSPI_replaceExt(char *fileName, size_t fileNameLen, const char *newExt)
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

float FSPI_version(void)
{
    return FSPI_VERSION;
}
