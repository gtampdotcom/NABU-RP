/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            usb_bridge.c
// Created:         Sep 2024
// Author(s):       Philip Smart
//                  Based on code from Álvaro Fernández Rojas
// Description:     A USB to UART bridge
//                  This file contains the logic to implement a USB to UART bridge within the RP2350
//                  for remote access to the UART channels. One channel, Serial2 is bridged specifically
//                  to communicate with a connected ESP32 MPU.
//                  The code has 2 main building blocks, BOOTLOADER or normal. BOOTLOADER the code is
//                  assembled to bridge USB->UART0->ESP32 and also to allow ESP32 to program the RP2350
//                  via UART0.
//                  Normal mode is allowing the USB channels to be used for debugging and command control.
// Credits:         Based/using code from Álvaro Fernández Rojas
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//                  (c) 2021 Álvaro Fernández Rojas <noltari@gmail.com>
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

#include <stdlib.h>
#include <stdarg.h>
#include <hardware/irq.h>
#include <hardware/structs/sio.h>
#include <hardware/uart.h>
#include <hardware/flash.h>
#include <hardware/watchdog.h>
#include <pico/multicore.h>
#include <pico/stdlib.h>
#include <pico/bootrom.h>
#include <string.h>
#include "rp2350.h"
#include "flash_ram.h"
#include "usb_bridge.h"

#if defined(DEBUG)
#ifndef BOOTLOADER
// Debug buffer in PSRAM at a fixed address. This survives watchdog resets
// (PSRAM is external, not affected by PSM reset), so debug messages from a
// failed boot are visible on the next successful boot when USB enumerates.
// Location: 0x117F7000 (32KB, below plog at 0x117FF000 and fault at 0x117FFF00).
// The buffer uses a magic marker + length prefix so we can detect/display
// stale data from a previous boot.
#define DEBUG_PSRAM_ADDR     0x117EF000    // 64KB + header, below plog at 0x117FF000
#define DEBUG_PSRAM_MAGIC    0x44424746    // "DBGF"
#define DEBUG_PSRAM_BUF_SIZE (MAX_DEBUG_BUFFER_SIZE)

typedef struct {
    uint32_t magic;
    uint32_t len;
    char     buf[DEBUG_PSRAM_BUF_SIZE];
} t_PsramDebugBuf;

char *debugBuffer = ((t_PsramDebugBuf *) DEBUG_PSRAM_ADDR)->buf;
#else
char debugBuffer[MAX_STATIC_DEBUG_BUFFER_SIZE];
#endif
int debugBufferSize = 0;

// ---------------------------------------------------------------------------------------------------
// Core 1 debug log.
//
// Core 1 must never block: it is executing the emulated Z80, and on machines whose DRAM is refreshed
// solely by the Z80's own /RFSH cycles (the Amstrad PCW - its ASIC has no refresh generator) every
// pause is a pause in refresh.  DRAM wants all 256 rows inside ~4ms.
//
// The blocking was never the formatting - an snprintf is tens of microseconds, comfortably inside the
// budget.  It was the LOCK.  Core 0 holds debugMutex across debugWrite() in pollUSBtoUART(), a USB
// write, so one debugf on Core 1 could stall the Z80 for as long as USB took.  The symptom was stray
// pixels and a crash minutes later, much sooner in the debug-shell build.
//
// So Core 1 formats as it always did, but into its OWN lock-free byte ring in internal SRAM (not
// PSRAM - no XIP, no contention with the display), and Core 0 folds that into the main debug buffer.
// Single producer, single consumer, no mutex on the Core 1 side at all.
//
// An earlier attempt had Core 1 store the format pointer and four arguments for Core 0 to format
// later.  It was cheaper still and completely wrong: call sites like the GPIO config line pass twelve
// arguments, so everything past the fourth printed stack garbage, and a "%s" whose pointer had gone
// out of scope printed the format string.  Formatting where the arguments live is the only correct
// place to do it.
// ---------------------------------------------------------------------------------------------------
#define DBG_CORE1_RING      8192                // Power of two.  Bytes of formatted text.
#define DBG_CORE1_LINE      256                 // Longest single line Core 1 can emit.

#if !defined(BUILD_SIM) && !defined(BOOTLOADER)
// No build has SRAM to spare (the plugins' overlay fills it): the ring is in PSRAM. Core 1 only writes it once it
// runs, after PSRAM is up; head and tail say what is valid, so it need not be cleared.
__attribute__((section(".psram.dbgsh")))
#endif
static char              dbgCore1Ring[DBG_CORE1_RING];
static volatile uint32_t dbgCore1Head = 0;      // Written by Core 1 only.
static volatile uint32_t dbgCore1Tail = 0;      // Written by Core 0 only.
volatile uint32_t        dbgCore1Dropped = 0;   // Bytes lost to a full ring; reported by Core 0.

// Core 1 producer.  Formats, then copies into the ring.  No mutex, ever.
void __not_in_flash_func(dbgCore1Push)(const char *fmt, ...)
{
    char     line[DBG_CORE1_LINE];
    va_list  ap;
    int      len;
    uint32_t head, space;

    va_start(ap, fmt);
    len = dbg_vsnprintf_pub(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (len <= 0)
        return;
    if (len > (int)sizeof(line) - 1)
        len = (int)sizeof(line) - 1;            // Truncated rather than dropped.

    head  = dbgCore1Head;
    space = DBG_CORE1_RING - (head - dbgCore1Tail) - 1;
    if ((uint32_t)len > space)
    {
        dbgCore1Dropped += (uint32_t)len;       // Core 0 is behind; losing a line beats stalling.
        return;
    }

    for (int i = 0; i < len; i++)
        dbgCore1Ring[(head + i) & (DBG_CORE1_RING - 1)] = line[i];

    __dmb();                                    // Text committed before it becomes visible.
    dbgCore1Head = head + (uint32_t)len;
}

// Core 0 consumer.  Takes the mutex ONCE for the whole batch, not per line.
void __not_in_flash_func(dbgCore1Drain)(void)
{
    uint32_t head = dbgCore1Head;               // Snapshot; Core 1 may add more while we work.
    uint32_t lost;

    if (dbgCore1Tail == head)
    {
        if ((lost = dbgCore1Dropped) != 0)
        {
            dbgCore1Dropped = 0;
            debugf("Core1 log: %lu byte(s) dropped - ring full\r\n", (unsigned long) lost);
        }
        return;
    }

    {
        bool locked = debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, 100) : false;

        while (dbgCore1Tail != head)
        {
            char c = dbgCore1Ring[dbgCore1Tail & (DBG_CORE1_RING - 1)];

            if (debugBuffer != NULL && (debugBufferSize + 1) < MAX_DEBUG_BUFFER_SIZE - 2)
                debugBuffer[debugBufferSize++] = c;
            dbgCore1Tail++;
        }
#ifndef BOOTLOADER
        ((volatile uint32_t *) 0x117EF004)[0] = (uint32_t) debugBufferSize;
#endif
        if (locked)
            mutex_exit(&debugMutex);
    }

    if ((lost = dbgCore1Dropped) != 0)
    {
        dbgCore1Dropped = 0;
        debugf("Core1 log: %lu byte(s) dropped - ring full\r\n", (unsigned long) lost);
    }
}

// dbgsh 'esppoll <on|off>' crash-bisect switch: gates the periodic NOP/INF SPI traffic in the
// model main loops. Lives here (common code) so every model - with or without DBGSH - links it.
volatile uint8_t g_espPollEnable = 1;

mutex_t debugMutex;
// Set once mutex_init() has run.  plogf() is used on the boot path before that point, where only core 0
// is alive and locking would be both impossible and unnecessary.
volatile bool debugMutexReady = false;
#endif

const t_UartId UART_ID[CFG_TUD_CDC] = {
    {
#if defined(USE_UART0)
        .inst = uart0,
        .irq = UART0_IRQ,
        .irq_fn = &irqUART0,
        .tx_pin = PIN_UART0_TX,
        .rx_pin = PIN_UART0_RX,
#else
        .inst = NULL,
        .irq = 0,
        .irq_fn = NULL,
        .tx_pin = 0,
        .rx_pin = 0,
#endif
    },

    // 2nd channel can be used to connect with the UART0, if used,
    // else (DEBUG_CHANNEL) is used for debug information.
    {
        .inst = uart1,
        .irq = UART1_IRQ,
        .irq_fn = &irqUART1,
        .tx_pin = PIN_UART1_TX,
        .rx_pin = PIN_UART1_RX,
    },

    // 3rd channel (CDC 2) — virtual RS-232C serial card channel A. No physical UART.
    {
        .inst = NULL,
        .irq = 0,
        .irq_fn = NULL,
        .tx_pin = 0,
        .rx_pin = 0,
    },

    // 4th channel (CDC 3) — virtual RS-232C serial card channel B. No physical UART.
    {
        .inst = NULL,
        .irq = 0,
        .irq_fn = NULL,
        .tx_pin = 0,
        .rx_pin = 0,
    },
};

// Optional hook installed by a virtual serial card (MZ-8BIO3 / MZ-1E24): it pumps that card's SIO
// Tx/Rx rings against the USB CDC FIFO for the extra CDC channels (index >= 2). NULL when no such card
// is active. Keeps usb_bridge.c free of any compile-time dependency on the Sharp SIO driver.
void (*g_usbSerialPump)(int cdcItf) = NULL;

static t_UartData UART_DATA[CFG_TUD_CDC];
#ifndef BOOTLOADER
static t_UartFrame uartFrame;
#endif

static inline uint databits_usb2uart(uint8_t data_bits)
{
    switch (data_bits)
    {
    case 5:
        return 5;
    case 6:
        return 6;
    case 7:
        return 7;
    default:
        return 8;
    }
}

static inline uart_parity_t parity_usb2uart(uint8_t usb_parity)
{
    switch (usb_parity)
    {
    case 1:
        return UART_PARITY_ODD;
    case 2:
        return UART_PARITY_EVEN;
    default:
        return UART_PARITY_NONE;
    }
}

static inline uint stopbits_usb2uart(uint8_t stop_bits)
{
    switch (stop_bits)
    {
    case 2:
        return 2;
    default:
        return 1;
    }
}

void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding)
{
    if (coding->bit_rate != DEF_BIT_RATE)
    {
        //  // flush and change baudrate to ESP8285/ESP32-C3/ESP32-C6
        //  ESP_SERIAL_PORT.begin(coding->bit_rate);
        //  baud_rate = coding->bit_rate;
    }
}

// Last DTR/RTS event that reached the ESP32 pins, reported from pollUSBtoUART() (main-loop context;
// this callback runs inside tud_task() and must not take the debug mutex itself).
static volatile struct
{
    bool    pending;
    uint8_t itf;
    bool    dtr, rts, resetLow, bootLow;
} s_espLineState = {0};

// This overrides the stack functionality to capture cdc line state
// changes.
//
// RTS and DTR let esptool reset the ESP32 and put it into its ROM download mode: GPIO 40 is wired
// straight to the ESP32's CHIP_PU and GPIO 39 to its BOOT (GPIO0) pin, each with a 10K pull-up.
//
// Until Nov 2026 every CDC interface's line state drove both pins directly (RTS -> CHIP_PU,
// DTR -> BOOT). That held the ESP32 in reset whenever a terminal closed with both lines dropped,
// and on the next open the two pins were released in the order CHIP_PU then BOOT, a few hundred
// nanoseconds apart, inside the ESP32's strapping hold window. Depending on where that landed the
// ESP32 came up normally or sat in the ROM download mode: web GUI gone, SPI reading all-FF with the
// handshake line high (its pins at their pull-up defaults), no panic and no reboot to recover it.
// The debug shell (CDC 1 in the DBGSH build) and the RS-232C card channels (CDC 2-4) were the
// terminals most often opened and closed, which is how it surfaced on the MZ-2500 (7 Nov 2026).
//
// Now: only the ESP32 channel's line state is honoured, never the debug shell's, and the two lines
// are combined the way the standard ESP dev-board auto-reset circuit does - reset only for
// RTS && !DTR, BOOT low only for DTR && !RTS, both released (inputs, pull-up) whenever the two lines
// are equal. A terminal opening or closing (both lines together) then cannot touch the ESP32, while
// esptool's reset-into-download sequence, which is written for that circuit, still works. BOOT is
// always settled before CHIP_PU moves, so a reset release never samples a stale BOOT level.
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
    if (itf != ESP_CHANNEL)
        return;
#ifdef INCLUDE_DBGSH
    // CDC 1 is the debug shell here: it does not bridge to the ESP32 UART, so there is no esptool
    // path through it and nothing its line state should do to the ESP32.
    return;
#else
    bool resetLow = rts && !dtr;
    bool bootLow  = dtr && !rts;

    if (bootLow)
    {
        gpio_put(PIN_ESP_MODE, 0);
        gpio_set_dir(PIN_ESP_MODE, GPIO_OUT);
    }
    else
    {
        gpio_set_dir(PIN_ESP_MODE, GPIO_IN);
        gpio_pull_up(PIN_ESP_MODE);
    }

    if (resetLow)
    {
        gpio_put(PIN_ESP_RST, 0);
        gpio_set_dir(PIN_ESP_RST, GPIO_OUT);
    }
    else
    {
        gpio_set_dir(PIN_ESP_RST, GPIO_IN);
        gpio_pull_up(PIN_ESP_RST);
    }

    s_espLineState.itf      = itf;
    s_espLineState.dtr      = dtr;
    s_espLineState.rts      = rts;
    s_espLineState.resetLow = resetLow;
    s_espLineState.bootLow  = bootLow;
    s_espLineState.pending  = true;
#endif
}

// Report a line-state event that moved the ESP32 pins. Main-loop context (pollUSBtoUART), so debugf is safe.
// noinline: pollUSBtoUART runs from RAM and this is a cold path (the BBC personas have no RAM to spare).
static void __attribute__((noinline)) reportEspLineState(void)
{
    if (!s_espLineState.pending)
        return;
    s_espLineState.pending = false;
#if !defined(BOOTLOADER)
    debugf("USB CDC%u line state DTR=%u RTS=%u -> ESP32 %s%s\r\n",
           (unsigned) s_espLineState.itf, (unsigned) s_espLineState.dtr, (unsigned) s_espLineState.rts,
           s_espLineState.resetLow ? "RESET held" : (s_espLineState.bootLow ? "BOOT low" : "released"),
           (!s_espLineState.resetLow && s_espLineState.bootLow) ? " (download mode if reset follows)" : "");
#endif
}

// Method to reconfigure the UART according to updated line configuration values.
//
void updateUARTConfig(uint8_t itf)
{
    // Check value.
    if (itf >= CFG_TUD_CDC)
        return;

    const t_UartId *ui = &UART_ID[itf];
    t_UartData *ud = &UART_DATA[itf];

    // Only configure real hardware.
    if (ui->inst == NULL)
        return;

    // Ensure IRQ for this channel is disabled.
    //irq_set_enabled(ui->irq, false);

    // Ensure only this thread is making the update.
    mutex_enter_blocking(&ud->mutexLineCoding);

    if (ud->usbLineCoding.bit_rate != ud->uartLineCoding.bit_rate)
    {
        uart_set_baudrate(ui->inst, ud->usbLineCoding.bit_rate);
        ud->uartLineCoding.bit_rate = ud->usbLineCoding.bit_rate;
    }

    if ((ud->usbLineCoding.stop_bits != ud->uartLineCoding.stop_bits) || (ud->usbLineCoding.parity != ud->uartLineCoding.parity) ||
        (ud->usbLineCoding.data_bits != ud->uartLineCoding.data_bits))
    {
        uart_set_format(ui->inst,
                        databits_usb2uart(ud->usbLineCoding.data_bits),
                        stopbits_usb2uart(ud->usbLineCoding.stop_bits),
                        parity_usb2uart(ud->usbLineCoding.parity));
        ud->uartLineCoding.data_bits = ud->usbLineCoding.data_bits;
        ud->uartLineCoding.parity = ud->usbLineCoding.parity;
        ud->uartLineCoding.stop_bits = ud->usbLineCoding.stop_bits;
    }

    // Release mutex and re-enable IRQ's.
    mutex_exit(&ud->mutexLineCoding);
    //irq_set_enabled(ui->irq, true);
}

void initUART(uint8_t itf)
{
    // Check value.
    if (itf >= CFG_TUD_CDC)
        return;

    const t_UartId *ui = &UART_ID[itf];
    t_UartData *ud = &UART_DATA[itf];

    // Only configure real hardware.
    if (ui->inst)
    {
        /* Pinmux */
        gpio_set_function(ui->tx_pin, UART_FUNCSEL_NUM(ui->inst, ui->tx_pin));
        gpio_set_function(ui->rx_pin, UART_FUNCSEL_NUM(ui->inst, ui->rx_pin));

        /* USB CDC LC */
        ud->usbLineCoding.bit_rate = DEF_BIT_RATE;
        ud->usbLineCoding.data_bits = DEF_DATA_BITS;
        ud->usbLineCoding.parity = DEF_PARITY;
        ud->usbLineCoding.stop_bits = DEF_STOP_BITS;

        /* UART LC */
        ud->uartLineCoding.bit_rate = DEF_BIT_RATE;
        ud->uartLineCoding.data_bits = DEF_DATA_BITS;
        ud->uartLineCoding.parity = DEF_PARITY;
        ud->uartLineCoding.stop_bits = DEF_STOP_BITS;
    }

    /* Buffer */
    ud->fromUartBuffer = (uint8_t *) calloc(1, UART_BUFFER_SIZE);
    ud->fromUsbBuffer = (uint8_t *) calloc(1, USB_BUFFER_SIZE);
    ud->uartPos = 0;
    ud->usbPos = 0;

#if defined(BOOTLOADER)
    /* Firmware update ID - trigger which indicates a firmware update is being requested. */
    ud->fwUpdateID = 0x00000000;
    ud->fwCfgClearID = 0x00000000;
    ud->fwHdrClearID = 0x00000000;
    ud->fwUf2BootID = 0x00000000;
    ud->fwUpdateMode = false;
    ud->fwCfgClearMode = false;
    ud->fwHdrClearMode = false;
    ud->fwFirstFrame = false;
    ud->fwFrameRcvd = false;
    ud->fwTimeout = 0;
    ud->fwTimeoutCnt = 0;
#endif

    /* Mutex */
    mutex_init(&ud->mutexLineCoding);
    mutex_init(&ud->uartMutex);
    mutex_init(&ud->usbMutex);

    /* UART start */
    if (ui->inst)
    {
        uart_init(ui->inst, ud->usbLineCoding.bit_rate);
        uart_set_hw_flow(ui->inst, false, false);
        uart_set_format(ui->inst,
                        databits_usb2uart(ud->usbLineCoding.data_bits),
                        stopbits_usb2uart(ud->usbLineCoding.stop_bits),
                        parity_usb2uart(ud->usbLineCoding.parity));
        uart_set_fifo_enabled(ui->inst, false);

        /* UART RX Interrupt */
        irq_set_exclusive_handler(ui->irq, ui->irq_fn);
        irq_set_enabled(ui->irq, true);
        uart_set_irq_enables(ui->inst, true, false);
    }
}

// Initialise memory and control for debug storage and output.
void initDebug(void)
{
#if defined(DEBUG)

#ifndef BOOTLOADER
    // Debug buffer is in PSRAM at a fixed address. Check if it has data from
    // a previous boot (survives watchdog reset). If so, preserve it — it will
    // be flushed to USB on the first pollUSBtoUART call.
    volatile t_PsramDebugBuf *pdb = (volatile t_PsramDebugBuf *) DEBUG_PSRAM_ADDR;
    if (pdb->magic == DEBUG_PSRAM_MAGIC && pdb->len > 0 && pdb->len < DEBUG_PSRAM_BUF_SIZE)
    {
        // Previous boot's debug data is valid — keep it. The pollUSBtoUART
        // loop will flush it when USB enumerates.
        debugBufferSize = (int) pdb->len;
    }
    else
    {
        // No valid previous data — start fresh.
        pdb->magic = DEBUG_PSRAM_MAGIC;
        pdb->len = 0;
        debugBuffer[0] = '\0';
        debugBufferSize = 0;
    }
#endif

    mutex_init(&debugMutex);
    debugMutexReady = true;

#endif
}

void initSerial(void)
{
    usbdSerialInit();

    for (int itf = 0; itf < CFG_TUD_CDC; itf++)
    {
        initUART(itf);
    }

#ifndef BOOTLOADER
    uartFrame.respPos = 0;
    uartFrame.embeddedResponse = false;
    uartFrame.respFrameBuffer = (uint8_t *) calloc(1, RESP_BUFFER_SIZE);
#ifdef EMBEDDED_LOG
    uartFrame.logPos = 0;
    uartFrame.embeddedLog = false;
    uartFrame.logBuffer = (uint8_t *) calloc(1, LOG_BUFFER_SIZE);
#endif
    uartFrame.embeddedCmd = false;
    uartFrame.cmdBuffer = (uint8_t *) calloc(1, CMD_BUFFER_SIZE);
#endif

    return;
}

int initUSB(void)
{
    // Locals.
    int result = tusb_inited();

    if (result == false)
    {
        // Init USB.
        result = tusb_init();
    }

    return (result);
}

int initUSBBridge(void)
{
    usbdSerialInit();

    for (int itf = 0; itf < CFG_TUD_CDC; itf++)
    {
        initUART(itf);
    }

#ifndef BOOTLOADER
    uartFrame.respPos = 0;
    uartFrame.embeddedResponse = false;
    uartFrame.respFrameBuffer = (uint8_t *) calloc(1, RESP_BUFFER_SIZE);
#ifdef EMBEDDED_LOG
    uartFrame.logPos = 0;
    uartFrame.embeddedLog = false;
    uartFrame.logBuffer = (uint8_t *) calloc(1, LOG_BUFFER_SIZE);
#endif
    uartFrame.embeddedCmd = false;
    uartFrame.cmdBuffer = (uint8_t *) calloc(1, CMD_BUFFER_SIZE);
#endif

    // Hardware pins to control programming and reset of ESP32.
    gpio_init(PIN_ESP_RST);
    gpio_pull_up(PIN_ESP_RST);
    gpio_set_dir(PIN_ESP_RST, GPIO_IN);
    gpio_init(PIN_ESP_MODE);
    gpio_pull_up(PIN_ESP_MODE);
    gpio_set_dir(PIN_ESP_MODE, GPIO_IN);

    while (tusb_inited() == false)
    {
        tusb_init();
    }

    return 0;
}

// Read from the USB channel (itf) and store any data into the fromUsbBuffer. This data is then extracted as needed and sent on
// the UART channel.
void __not_in_flash_func(readUSB)(uint8_t itf)
{
    // Check value.
    if (itf >= CFG_TUD_CDC)
        return;

    t_UartData *ud = &UART_DATA[itf];
    uint32_t len = tud_cdc_n_available(itf);

    if (len && mutex_try_enter(&ud->usbMutex, NULL))
    {
        len = MIN(len, USB_BUFFER_SIZE - ud->usbPos);
        if (len)
        {
            uint32_t count;

            count = tud_cdc_n_read(itf, &ud->fromUsbBuffer[ud->usbPos], len);
            ud->usbPos += count;
        }
        mutex_exit(&ud->usbMutex);
    }
}

// Data sent over UART to pico for forwarding to USB.
// Data is stored in fromUartBuffer for channel (itf) and is written directly to the USB handle for this channel.
// Pointer in fromUartBuffer is updated by number of bytes written.
void __not_in_flash_func(writeUSB)(uint8_t itf)
{
    // Locals.
    t_UartData *ud = &UART_DATA[itf];
    const t_UartId *ui = &UART_ID[itf];
    (void)ui;

#if defined(BOOTLOADER)
    if (itf != ESP_CHANNEL || (itf == ESP_CHANNEL && ud->fwUpdateMode == false))
    {
#endif
        // Ensure IRQ for this channel is disabled.
        //irq_set_enabled(ui->irq, false);

        if (ud->uartPos && mutex_try_enter(&ud->uartMutex, NULL))
        {
            uint32_t count;
            count = tud_cdc_n_write(itf, ud->fromUartBuffer, ud->uartPos);
            if (count < ud->uartPos)
            {
                for (int idx = 0; idx < (ud->uartPos - count); idx++)
                {
                    ud->fromUartBuffer[idx] = ud->fromUartBuffer[count + idx];
                }
                //memmove(ud->fromUartBuffer, &ud->fromUartBuffer[count], ud->uartPos - count);
            }
            ud->uartPos -= count;

            mutex_exit(&ud->uartMutex);

            if (count)
                tud_cdc_n_write_flush(itf);
        }

        // Ensure IRQ for this channel is enabled.
        //irq_set_enabled(ui->irq, true);
#if defined(BOOTLOADER)
    }
#endif
}

// ---------------------------------------------------------------------------
// RAM-resident sprintf — avoids XIP flash stalls when called from debugf on
// Core 1.  Supports the format specifiers actually used in this project:
//   %d %i %u %x %X %s %c %p %% %f  with 0/-/width, l/ll/z length modifiers.
// ~1.5 KB compiled — much smaller than pulling pico_printf into RAM.
// ---------------------------------------------------------------------------
#if defined(DEBUG)
static void __not_in_flash_func(dbg_out_char)(char **dst, char *end, char c)
{
    if (*dst < end) *(*dst)++ = c;
}

static void __not_in_flash_func(dbg_out_str)(char **dst, char *end, const char *s)
{
    while (*s && *dst < end) *(*dst)++ = *s++;
}

static int __not_in_flash_func(dbg_out_int)(char **dst, char *end, unsigned long long val, int base, int upper, int width, char pad, int neg)
{
    char buf[24];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int pos = 0;
    int written = 0;

    if (val == 0) buf[pos++] = '0';
    while (val) { buf[pos++] = digits[val % base]; val /= base; }
    if (neg) buf[pos++] = '-';

    int fill = width - pos;
    while (fill-- > 0) { dbg_out_char(dst, end, pad); written++; }
    while (pos-- > 0)  { dbg_out_char(dst, end, buf[pos]); written++; }
    return written;
}

// Core formatter.  Takes the REAL size of the destination: the old dbg_sprintf() assumed every caller
// handed it a full MAX_DEBUG_BUFFER_SIZE buffer, which is untrue for debugf() (it writes at an offset
// into the buffer) and wildly untrue for plogf() (a 3.8KB PSRAM block).  Nothing but the caller's own
// slack check stood between a long line and a write past the end.
static int __not_in_flash_func(dbg_vsnprintf)(char *buf, size_t size, const char *fmt, va_list ap)
{
    char *dst = buf;
    char *end = buf + (size ? size : 1);

    while (*fmt && dst < end)
    {
        if (*fmt != '%') { *dst++ = *fmt++; continue; }
        fmt++;  // skip '%'

        // Flags
        char pad = ' ';
        bool leftAlign = false;
        while (*fmt == '0' || *fmt == '-') {
            if (*fmt == '0') pad = '0';
            if (*fmt == '-') leftAlign = true;
            fmt++;
        }
        // NOT IMPLEMENTED: '-' is parsed so it does not corrupt the rest of the conversion, but the
        // field is still right-aligned.  Only a handful of debugf() calls use it (X1FDC probe output)
        // and the effect is cosmetic.  The debug shell, whose tables genuinely depend on left-aligned
        // columns, deliberately keeps the libc vsnprintf - see shPrintf().  Implementing it here means
        // threading the flag through both the number and string emitters.
        (void)leftAlign;

        // Width
        int width = 0;
        if (*fmt == '*') { width = va_arg(ap, int); fmt++; }
        else while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt++ - '0'); }

        // Precision (consume but only apply to %s and %f)
        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; }
            else while (*fmt >= '0' && *fmt <= '9') { prec = prec * 10 + (*fmt++ - '0'); }
        }

        // Length modifier
        int len = 0;  // 0=int, 1=long, 2=long long, 3=size_t
        if (*fmt == 'l') { len = 1; fmt++; if (*fmt == 'l') { len = 2; fmt++; } }
        else if (*fmt == 'z') { len = 3; fmt++; }
        else if (*fmt == 'h') { fmt++; if (*fmt == 'h') fmt++; }  // consume hh/h

        // Conversion
        switch (*fmt)
        {
        case 'd': case 'i': {
            long long v;
            if (len == 2) v = va_arg(ap, long long);
            else if (len >= 1) v = va_arg(ap, long);
            else v = va_arg(ap, int);
            bool neg = (v < 0);
            unsigned long long uv = neg ? (unsigned long long)(-v) : (unsigned long long)v;
            dbg_out_int(&dst, end, uv, 10, 0, width, pad, neg);
            break;
        }
        case 'u': {
            unsigned long long v;
            if (len == 2) v = va_arg(ap, unsigned long long);
            else if (len >= 1) v = va_arg(ap, unsigned long);
            else v = va_arg(ap, unsigned int);
            dbg_out_int(&dst, end, v, 10, 0, width, pad, 0);
            break;
        }
        case 'x': case 'X': {
            unsigned long long v;
            if (len == 2) v = va_arg(ap, unsigned long long);
            else if (len >= 1) v = va_arg(ap, unsigned long);
            else v = va_arg(ap, unsigned int);
            dbg_out_int(&dst, end, v, 16, (*fmt == 'X'), width, pad, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            if (prec >= 0) {
                int n = 0;
                while (n < prec && s[n]) { dbg_out_char(&dst, end, s[n]); n++; }
            } else {
                dbg_out_str(&dst, end, s);
            }
            break;
        }
        case 'c':
            dbg_out_char(&dst, end, (char)va_arg(ap, int));
            break;
        case 'p': {
            uintptr_t v = (uintptr_t)va_arg(ap, void *);
            dbg_out_int(&dst, end, v, 16, 0, 8, '0', 0);
            break;
        }
        case 'f': {
            double v = va_arg(ap, double);
            if (v < 0) { dbg_out_char(&dst, end, '-'); v = -v; }
            unsigned long ipart = (unsigned long)v;
            dbg_out_int(&dst, end, ipart, 10, 0, 0, ' ', 0);
            dbg_out_char(&dst, end, '.');
            int dp = (prec >= 0) ? prec : 6;
            double frac = v - (double)ipart;
            for (int i = 0; i < dp; i++) {
                frac *= 10.0;
                int digit = (int)frac;
                dbg_out_char(&dst, end, '0' + digit);
                frac -= digit;
            }
            break;
        }
        case '%':
            *dst++ = '%';
            break;
        case '\0':
            goto done;
        default:
            dbg_out_char(&dst, end, '%');
            dbg_out_char(&dst, end, *fmt);
            break;
        }
        fmt++;
    }
done:
    if (dst < end) *dst = '\0';
    else *(end - 1) = '\0';

    return (int)(dst - buf);
}

// va_list entry point, for callers that already have one (the debug shell).
int __not_in_flash_func(dbg_vsnprintf_pub)(char *buf, size_t size, const char *fmt, va_list ap)
{
    return (dbg_vsnprintf(buf, size, fmt, ap));
}

// Bounded formatter - use this everywhere.  Deliberately our own and not the SDK's snprintf: the SDK
// routine is pico_printf, whose _ntoa_long() is where the core 0 HardFault landed when plogf() called
// the libc sprintf from the SPI error path while the other core was logging.
int __not_in_flash_func(dbg_snprintf)(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    int     n;

    va_start(ap, fmt);
    n = dbg_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return (n);
}

// Retained for callers that genuinely own a full-size buffer.  Prefer dbg_snprintf().
int __not_in_flash_func(dbg_sprintf)(char *buf, const char *fmt, ...)
{
    va_list ap;
    int     n;

    va_start(ap, fmt);
    n = dbg_vsnprintf(buf, MAX_DEBUG_BUFFER_SIZE, fmt, ap);
    va_end(ap);
    return (n);
}
#endif

// Debug channel - read data from the USB device purely for debugging.
#if defined(DEBUG)
int __not_in_flash_func(debugRead)(char *buf, int max_len)
{
    t_UartData *ud = &UART_DATA[DEBUG_CHANNEL];
    uint32_t len = tud_cdc_n_available(DEBUG_CHANNEL);
    int usb_rx_len;

    if (len && mutex_try_enter(&ud->usbMutex, NULL))
    {
        usb_rx_len = tud_cdc_n_read(DEBUG_CHANNEL, buf, max_len);
        mutex_exit(&ud->usbMutex);
    }

    return (usb_rx_len);
}
#endif

// Forward declaration.
void __not_in_flash_func(usb_cdc_process)(uint8_t itf);

// Debug channel - a channel within the USB device purely for sending debug information.
//
#if defined(DEBUG)
int __not_in_flash_func(debugWrite)(char *dbgMsg, int len)
{
    // Locals.
    static int syncCnt = 1;
    int maxLen = 0;
    t_UartData *ud = &UART_DATA[DEBUG_CHANNEL];
    const t_UartId *ui = &UART_ID[DEBUG_CHANNEL];
    (void)ui;

    // Only log if there is actually a message?
    if (len > 0)
    {
        // Disable interrupts to prevent uart tx from corrupting pointers.
        //irq_set_enabled(ui->irq, false);
        // Bounded, watchdog-fed mutex acquire. The old mutex_enter_blocking() had NO timeout and did
        // NOT feed the watchdog: during an SPI-error debug flood (repeated "SPI: T1/T3 HS timeout"
        // messages while the ESP32 is busy serving the web GUI) a contended uartMutex could stall the
        // caller — including FSPI_sendBinaryCmd's T3-timeout debugf on Core 0 — long enough to trip the
        // 30s watchdog (observed as a hang at FSPI phase 0xA6). Drop the message rather than ever hang.
        {
            int spin = 500000;                              // ~ few ms bounded spin
            while (!mutex_try_enter(&ud->uartMutex, NULL))
            {
                if (--spin <= 0)
                    return 0;                               // couldn't acquire — drop this debug line
                if ((spin & 0x3FFF) == 0)
                    watchdog_update();
                tight_loop_contents();
            }
        }

        // At startup, tusb takes time to connect and wastes initial characters. Send NUL to sync the
        // connection prior to any meaningful data.
        if (syncCnt > 0)
        {
            memset(ud->fromUartBuffer, 0x00, UART_BUFFER_SIZE);
            ud->uartPos = UART_BUFFER_SIZE;
            syncCnt--;
        }
        else
        {
            // Place the debug message into the usb output buffer if there is space.
            if (ud->uartPos < UART_BUFFER_SIZE)
            {
                maxLen = MIN(len, UART_BUFFER_SIZE - ud->uartPos);
                if (maxLen)
                {
                    //for(int idx=0; idx < maxLen; idx++)
                    //{
                    //    ud->fromUartBuffer[ud->uartPos++] = dbgMsg[idx];
                    //}
                    memmove(&ud->fromUartBuffer[ud->uartPos], dbgMsg, maxLen);
                    ud->uartPos += maxLen;
                    dbgMsg[0] = 0x00;
                }

                // If we werent able to write the complete debug buffer into uart buffer stream, then truncate the debug buffer
                // keeping those bytes not scheduled for transmission. These bytes will be flushed on next debugf call.
                if (maxLen < len)
                {
                    //for(int idx=0; idx < (len - maxLen); idx++)
                    //{
                    //    dbgMsg[idx] = dbgMsg[maxLen+idx];
                    //}
                    memmove(dbgMsg, &dbgMsg[maxLen], (len - maxLen));
                    dbgMsg[(len - maxLen)] = 0x00;
                }
            }
        }
        mutex_exit(&ud->uartMutex);

        // Ensure IRQ for this channel is enabled.
        //irq_set_enabled(ui->irq, true);
    }

#if defined(BOOTLOADER_DEBUG)
    // Flush out straight to USB, being debug we need the messages as soon as possible.
    usb_cdc_process(DEBUG_CHANNEL);
    tud_task();
    readUSB(DEBUG_CHANNEL);
    writeUART(DEBUG_CHANNEL);
#endif

    // Return number of bytes written.
    return (maxLen);
}
#endif

#ifndef BOOTLOADER
#ifdef EMBEDDED_LOG
// Method to route a log message received from the ESP_CHANNEL to any other channel for output.
// If a log message isnt routed and another arrives, it will be wasted.
void __not_in_flash_func(logRoute)(int channel)
{
    // Locals.
    t_UartData *ud = &UART_DATA[channel];
    t_UartId *ui = &UART_ID[channel];

    // Frame available? ie. embeddedLog is not true, which means assembling a log and logPos > 0.
    if (uartFrame.logPos > 0 && uartFrame.embeddedLog == false)
    {
        // Ensure IRQ for this channel is disabled.
        //irq_set_enabled(ui->irq, false);

        // Take complete control of the uart struct.
        mutex_enter_blocking(&ud->uartMutex);

        // Place the log message into the usb output buffer.
        int maxLen = MIN(uartFrame.logPos, UART_BUFFER_SIZE - ud->uartPos);
        if (maxLen)
        {
            for (int idx = 0; idx < maxLen; idx++)
            {
                ud->fromUartBuffer[ud->uartPos++] = uartFrame.logBuffer[idx];
            }
            //memmove(&ud->fromUartBuffer[ud->uartPos], uartFrame.logBuffer, maxLen);
            //ud->uartPos += maxLen;
        }

        // If we werent able to write the complete debug buffer then shift upwards for write on next call.
        if (maxLen < uartFrame.logPos)
        {
            for (int idx = 0; idx < (uartFrame.logPos - maxLen); idx++)
            {
                uartFrame.logBuffer[idx] = uartFrame.logBuffer[maxLen + idx];
            }
            //memmove(uartFrame.logBuffer, &uartFrame.logBuffer[maxLen], (uartFrame.logPos - maxLen));
            uartFrame.logPos -= maxLen;
        }
        else
        {
            uartFrame.logPos = 0;
        }

        mutex_exit(&ud->uartMutex);

        // Ensure IRQ for this channel is enabled.
        //irq_set_enabled(ui->irq, true);
    }
}
#endif
#endif

// Method to read a received embedded frame, used by the ESP32 to send responses, which it embeds
// within log/console messages, as responses to previously issued commands.
int __not_in_flash_func(uartReadFrame)(char *msg)
{
    // Locals.
    int result = 0;
#ifndef BOOTLOADER
    t_UartData *ud = &UART_DATA[ESP_CHANNEL];
    const t_UartId *ui = &UART_ID[ESP_CHANNEL];
    (void)ui;

    // Ensure IRQ for this channel is disabled.
    //irq_set_enabled(ui->irq, false);

    // If no embedded response is being received and there is a response in the buffer, extract and return.
    if (!uartFrame.embeddedResponse && uartFrame.respPos > 0 && mutex_try_enter(&ud->uartMutex, NULL))
    {
        // Debug code to view frames.
        //sprintf(&ud->fromUartBuffer[ud->uartPos], "STX"); ud->uartPos+=3;
        //for(int ab=0; ab < uartFrame.respPos; ab++)
        //{
        //    sprintf(&ud->fromUartBuffer[ud->uartPos], "%02x,", uartFrame.respFrameBuffer[ab]); ud->uartPos+=3;
        //}
        //sprintf(&ud->fromUartBuffer[ud->uartPos], "   "); ud->uartPos+=3;
        //for(int ab=0; ab < uartFrame.respPos; ab++)
        //{
        //    sprintf(&ud->fromUartBuffer[ud->uartPos], "%c", uartFrame.respFrameBuffer[ab]); ud->uartPos+=1;
        //}
        //sprintf(&ud->fromUartBuffer[ud->uartPos], " ETX\r\n"); ud->uartPos+=6;

        // Place the frame into the provided message buffer then clear frame so another may be assembled.
        //memmove(msg, uartFrame.respFrameBuffer, uartFrame.respPos);
        for (int idx = 0; idx < uartFrame.respPos; idx++)
        {
            msg[idx] = uartFrame.respFrameBuffer[idx];
        }
        result = uartFrame.respPos;
        uartFrame.respFrameBuffer[0] = 0x00;
        uartFrame.respPos = 0;
        msg[result] = 0x00;
        mutex_exit(&ud->uartMutex);
    }

    // Ensure IRQ for this channel is enabled.
//irq_set_enabled(ui->irq, true);
#endif

    return (result);
}

// Method to write a command frame into the data stream being sent to the ESP32.
//
bool __not_in_flash_func(uartWriteFrame)(const char *msg, int len)
{
    // Locals.
    bool result = false;
#ifndef BOOTLOADER
    int sent = 0;
    int waitTimer;
    char charToSend;
    const t_UartId *ui = &UART_ID[ESP_CHANNEL];
    t_UartData *ud = &UART_DATA[ESP_CHANNEL];
    (void)ud;

    //if(ui->inst != NULL && mutex_try_enter(&ud->uartMutex, NULL))
    if (ui->inst != NULL)
    {
        //for(uint32_t idx=0; idx < cmdLen+2; idx++)
        //{
        //    if((idx) % 40 == 0) debugf("\r\n%04lx ", idx);
        //    debugf("%02x ", cmdToSend[idx]);
        //}
        //debugf("\r\n");

        // Transmit directly as we are inserting an out of band message into the normal stream.
        while (uart_is_writable(ui->inst) && sent < len + 2)
        {
            // Work out char to send, <STX><data><ETX>
            charToSend = (sent == 0 ? FRAME_CMD_STX : sent == len + 1 ? FRAME_ETX : msg[sent - 1]);

            // Debug output as needed, to view sent message.
            //if((sent) % 40 == 0) debugf("\r\n%04lx ", sent);
            //debugf("%02x ", charToSend);

            // Send character.
            uart_putc_raw(ui->inst, charToSend);
            sent++;

            // Once uart tx buffer is full, we may need to wait for the next char.
            waitTimer = MAX_UART_TX_WAIT_TIME;
            while (!uart_is_writable(ui->inst) && waitTimer-- > 0)
            {
                sleep_ms(1);
            }
        }
        //debugf("\r\n");
        if (sent == len + 2)
            result = true;
        //mutex_exit(&ud->uartMutex);
    }
#endif

    return (result);
}

// Method to write an out of band command into the data stream being sent to the ESP32.
//
bool uartWriteOOB(uint32_t oobCmd)
{
    // Locals.
    bool result = false;
#ifndef BOOTLOADER
    int sent = 0;
    int waitTimer;
    char charToSend;
    const t_UartId *ui = &UART_ID[ESP_CHANNEL];
    t_UartData *ud = &UART_DATA[ESP_CHANNEL];
    (void)ud;

    //if(ui->inst != NULL && mutex_try_enter(&ud->uartMutex, NULL))
    if (ui->inst != NULL)
    {
        // Transmit directly as we are inserting an out of band message into the normal stream.
        while (uart_is_writable(ui->inst) && sent < 4)
        {
            // Split the 32bit into MSB..LSB bytes
            if (sent == 0)
                charToSend = (char) ((oobCmd & 0xff000000UL) >> 24);
            if (sent == 1)
                charToSend = (char) ((oobCmd & 0x00ff0000UL) >> 16);
            if (sent == 2)
                charToSend = (char) ((oobCmd & 0x0000ff00UL) >> 8);
            if (sent == 3)
                charToSend = (char) ((oobCmd & 0x000000ffUL));

            // Send character.
            uart_putc_raw(ui->inst, charToSend);
            sent++;

            // Once uart tx buffer is full, we may need to wait for the next char.
            waitTimer = MAX_UART_TX_WAIT_TIME;
            while (!uart_is_writable(ui->inst) && waitTimer-- > 0)
            {
                sleep_ms(1);
            }
        }
        if (sent == 4)
            result = true;
        //mutex_exit(&ud->usbMutex);
    }
#endif

    return (result);
}

// Method to return a command sent by the ESP32 which was embedded within the UART data flow.
int __not_in_flash_func(uartReadCmd)(char *msg)
{
    // Locals.
    int result = 0;
#ifndef BOOTLOADER
    t_UartData *ud = &UART_DATA[ESP_CHANNEL];
    const t_UartId *ui = &UART_ID[ESP_CHANNEL];
    (void)ui;

    // Ensure IRQ for this channel is disabled.
    //irq_set_enabled(ui->irq, false);

    // If no embedded response is being received and there is a response in the buffer, extract and return.
    if (!uartFrame.embeddedCmd && uartFrame.cmdPos > 0 && mutex_try_enter(&ud->uartMutex, NULL))
    {
        // Place the command into the provided message buffer then clear cmd so another may be assembled.
        //memmove(msg, uartFrame.cmdBuffer, uartFrame.cmdPos);
        for (int idx = 0; idx < uartFrame.cmdPos; idx++)
        {
            msg[idx] = uartFrame.cmdBuffer[idx];
        }
        result = uartFrame.cmdPos;
        uartFrame.cmdBuffer[0] = 0x00;
        uartFrame.cmdPos = 0;
        msg[result] = 0x00;
        mutex_exit(&ud->uartMutex);
    }

    // Ensure IRQ for this channel is enabled.
//irq_set_enabled(ui->irq, true);
#endif

    return (result);
}

void __not_in_flash_func(usb_cdc_process)(uint8_t itf)
{
    t_UartData *ud = &UART_DATA[itf];

    mutex_enter_blocking(&ud->mutexLineCoding);
    tud_cdc_n_get_line_coding(itf, &ud->usbLineCoding);
    mutex_exit(&ud->mutexLineCoding);

    readUSB(itf);
    writeUSB(itf);
}

void __not_in_flash_func(readUART)(uint8_t itf)
{
    t_UartData *ud = &UART_DATA[itf];
    uint8_t rxChar;
    const t_UartId *ui = &UART_ID[itf];

    // Ensure we have complete control of the buffers.
    //mutex_enter_blocking(&ud->uartMutex);

    if (ui->inst != NULL && uart_is_readable(ui->inst) && mutex_try_enter(&ud->uartMutex, NULL))
    {
#if defined(BOOTLOADER)
        while (ud->fwUpdateMode == false && uart_is_readable(ui->inst) && (ud->uartPos < UART_BUFFER_SIZE))
#else
        while (uart_is_readable(ui->inst) && (ud->uartPos < UART_BUFFER_SIZE))
#endif
        {
            rxChar = uart_getc(ui->inst);

            // Channel 1 connects the RP2350 with the ESP32 log/console port. It is used for log messages and console
            // interaction. The channel is also used for firmware upload and issuing of commands to the ESP32.
            // When a command is sent to the ESP32 it responds with a frame embedded within the console/log output.
            // This code extracts that frame and stores for retrieval by the process using it.
#ifndef BOOTLOADER
            if (itf == ESP_CHANNEL)
            {
                // Start of embedded response frame?
                if (rxChar == FRAME_RESP_STX &&
#ifdef EMBEDDED_LOG
                    !uartFrame.embeddedLog &&
#endif
                    !uartFrame.embeddedCmd)
                {
                    uartFrame.respPos = 0;
                    uartFrame.embeddedResponse = true;
                }
                if (uartFrame.embeddedResponse && rxChar != FRAME_RESP_STX && rxChar != FRAME_ETX && uartFrame.respPos < RESP_BUFFER_SIZE - 1)
                {
                    uartFrame.respFrameBuffer[uartFrame.respPos++] = rxChar;
                }
#ifdef EMBEDDED_LOG
                // Start of embedded log message? If this is not the first, then it will be appended onto the last.
                if (rxChar == FRAME_LOG_STX && !uartFrame.embeddedResponse && !uartFrame.embeddedCmd)
                {
                    //uartFrame.logPos = 0;
                    uartFrame.embeddedLog = true;
                }
                if (uartFrame.embeddedLog && rxChar != FRAME_LOG_STX && rxChar != FRAME_ETX && uartFrame.logPos < LOG_BUFFER_SIZE)
                {
                    uartFrame.logBuffer[uartFrame.logPos++] = rxChar;
                }
#endif

                // Start of an embedded command message? If the ESP32 needs to request something from the RP2350,
                // the RP2350 being master, it sends an OOB command via UART which we detect here and store.
                if (rxChar == FRAME_CMD_STX &&
#ifdef EMBEDDED_LOG
                    !uartFrame
                         .embeddedLog
#endif
                     !uartFrame.embeddedResponse)
                {
                    uartFrame.cmdPos = 0;
                    uartFrame.embeddedCmd = true;
                }
                if (uartFrame.embeddedCmd && rxChar != FRAME_CMD_STX && rxChar != FRAME_ETX && uartFrame.cmdPos < CMD_BUFFER_SIZE)
                {
                    uartFrame.cmdBuffer[uartFrame.cmdPos++] = rxChar;
                }

                // If where not receiving a frame, store the character unmodified into the standard uart buffer.
                if (!uartFrame.embeddedResponse &&
#ifdef EMBEDDED_LOG
                    !uartFrame.embeddedLog &&
#endif
                    !uartFrame.embeddedCmd)
                {
                    ud->fromUartBuffer[ud->uartPos++] = rxChar;
                }

                // If we are receiving a frame and we encounter the ETX char, then close the frame.
                if (uartFrame.embeddedResponse && (rxChar == FRAME_ETX || uartFrame.respPos >= RESP_BUFFER_SIZE))
                {
                    uartFrame.embeddedResponse = false;
                    if (uartFrame.respPos >= RESP_BUFFER_SIZE)
                        uartFrame.respFrameBuffer[uartFrame.respPos - 1] = 0x00;
                }
#ifdef EMBEDDED_LOG
                if (uartFrame.embeddedLog && (rxChar == FRAME_ETX || uartFrame.logPos >= LOG_BUFFER_SIZE))
                {
                    uartFrame.embeddedLog = false;
                    if (uartFrame.logPos >= LOG_BUFFER_SIZE - 2)
                        uartFrame.logBuffer[uartFrame.logPos - 1] = 0x00;
                    else
                    {
                        uartFrame.logBuffer[uartFrame.logPos++] = 0x0a;
                        uartFrame.logBuffer[uartFrame.logPos++] = 0x0d;
                    }
                }
#endif
                if (uartFrame.embeddedCmd && (rxChar == FRAME_ETX || uartFrame.cmdPos >= CMD_BUFFER_SIZE))
                {
                    uartFrame.embeddedCmd = false;
                }
            }
            else
            {
                ud->fromUartBuffer[ud->uartPos++] = rxChar;
            }
#else
            ud->fromUartBuffer[ud->uartPos++] = rxChar;
#endif

#if defined(BOOTLOADER)
            if (itf == ESP_CHANNEL)
            {
                ud->fwUpdateID = ud->fwUpdateID << 8 | rxChar;
                ud->fwCfgClearID = ud->fwCfgClearID << 8 | rxChar;
                ud->fwHdrClearID = ud->fwHdrClearID << 8 | rxChar;
                ud->fwUf2BootID = ud->fwUf2BootID << 8 | rxChar;

                // If UF2 boot ID received, immediately enter ROM USB boot mode.
                // This allows recovery when the main app is broken (bad clock/voltage).
                if (ud->fwUpdateMode == false && ud->fwUf2BootID == FW_UF2BOOT_ID)
                {
                    reset_usb_boot(0, 0);
                    // Does not return.
                }

                // If firmware updated ID received, send response and enter firmware update mode.
                if (ud->fwUpdateMode == false && ud->fwUpdateID == FW_UPDATE_ID)
                {
                    ud->uartPos = 0;
                    ud->fwFirstFrame = true;
                    ud->fwUpdateMode = true;
                }
                else
                    // If the Flash header clear ID received, set the flag so header will be reset on next firmware update.
                    if (ud->fwHdrClearMode == false && ud->fwUpdateMode == false && ud->fwHdrClearID == FW_HDRCLEAR_ID)
                    {
                        ud->uartPos = 0;
                        ud->fwHdrClearMode = true;
                    }
                    else
                        // If the Config flash clear ID received, set the flag so configuration will be cleared on next firmware update.
                        if (ud->fwCfgClearMode == false && ud->fwUpdateMode == false && ud->fwCfgClearID == FW_CFGCLEAR_ID)
                        {
                            ud->uartPos = 0;
                            ud->fwCfgClearMode = true;
                        }
            }
#endif
        }

#if defined(BOOTLOADER)
        // If we have a firmware update in process, recognised by a 32bit id being sent, then store incoming data into our buffer. When the buffer is full,
        // the handler outside of the IRQ will perform the flash update.
        if (itf == ESP_CHANNEL)
        {
            // Read all characters from uart, only save char if we have space in our frame buffer, any additional chars must be wasted as they are unexpected.
            while (ud->fwUpdateMode && uart_is_readable(ui->inst))
            {
                uint8_t rcvChar = uart_getc(ui->inst);
                if (ud->uartPos < FW_FRAME_SIZE)
                {
                    ud->fromUartBuffer[ud->uartPos] = rcvChar;
                    ud->uartPos++;
                }
            }
        }
        ud->fwTimeout = 0;
#endif

        // Release mutex at exit.
        mutex_exit(&ud->uartMutex);
    }
}

#if defined(USE_UART0)
void __not_in_flash_func(irqUART0)(void)
{
    readUART(0);
}
#endif

void __not_in_flash_func(irqUART1)(void)
{
    // Default action is to process all incoming data as ESP32->USB. If a pattern is matched during receipt, which indicates the ESP32 is
    // attempting to update the rp2350, then all uart transactions are sent to the fw update handler.
    readUART(ESP_CHANNEL);

    // Indicate when a frame has been received.
#if defined(BOOTLOADER)
    t_UartData *ud = &UART_DATA[ESP_CHANNEL];
    if (ud->fwUpdateMode && ud->uartPos >= FW_FRAME_SIZE && ud->fwFrameRcvd == false)
    {
        ud->fwFrameRcvd = true;
    }
#endif
}

bool __not_in_flash_func(putUART)(uart_inst_t *const uart, uint8_t txChar)
{
    // Locals.
    int timeout = 500;

    while (!uart_is_writable(uart) && timeout-- > 0)
    {
        sleep_ms(1);
    }
    uart_putc_raw(uart, txChar);

    return (timeout == 0 ? false : true);
}

// Write from the UART to a USB virtual channel.
void __not_in_flash_func(writeUART)(uint8_t itf)
{
    // Check value.
    if (itf >= CFG_TUD_CDC)
        return;

    const t_UartId *ui = &UART_ID[itf];
    t_UartData *ud = &UART_DATA[itf];

    if (ui->inst != NULL && ud->usbPos && mutex_try_enter(&ud->usbMutex, NULL))
    {
        const t_UartId *ui = &UART_ID[itf];
        uint32_t count = 0;

        while (uart_is_writable(ui->inst) && count < ud->usbPos)
        {
            uart_putc_raw(ui->inst, ud->fromUsbBuffer[count]);
            count++;
        }

        if (count < ud->usbPos)
        {
            for (int idx = 0; idx < (ud->usbPos - count); idx++)
            {
                ud->fromUsbBuffer[idx] = ud->fromUsbBuffer[count + idx];
            }
            //memmove(ud->fromUsbBuffer, &ud->fromUsbBuffer[count], ud->usbPos - count);
        }
        ud->usbPos -= count;

        mutex_exit(&ud->usbMutex);
    }
}

// Method to update the flash RAM given a number of bytes. The number of srcBytes must be divisible by FLASH_SECTOR_SIZE
// otherwise not all bytes will be written.
void updateFlashBytes(uint32_t flashAddr, uint8_t *src, uint32_t srcBytes)
{
    // Locals.
    uint32_t sectors = srcBytes / FLASH_SECTOR_SIZE;

    if ((srcBytes % FLASH_SECTOR_SIZE) != 0)
    {
        debugf("Call to updateFlashBytes with number of bytes not modulo %d bytes, a flash sector.\r\n", FLASH_SECTOR_SIZE);
    }

    // Call method below to write a fixed number of sectors out to flash RAM.
    updateFlashSectors(flashAddr, src, sectors);
    return;
}

// Method to update a Flash RAM sector.
// Before calling this method, ensure core 1 (CPU core) is halted or busy only in RAM, no Flash access.
// flashAddr - address relative to FlashRAM capacity. 0 - lowest location, PICO_FLASH_SIZE_BYTES - upper location.
//
void updateFlashSectors(uint32_t flashAddr, uint8_t *src, uint32_t sectors)
{
    // Locals.
    uint8_t flashbuf[FW_SECTOR_SIZE];

    // Sanity checks.
    if (sectors < 1 || sectors > (PICO_FLASH_SIZE_BYTES / FLASH_PARTITION_SIZE) || src == NULL)
    {
        debugf("Call to updateFlashSectors with invalid parameters (%08x, %08x, %d)\r\n", flashAddr, (size_t) src, sectors);
        return;
    }

    // Disable interrupts in order to flash RAM.
    uint32_t ints = save_and_disable_interrupts();

    // Program the required number of sectors to Flash.
    for (int idx = 0; idx < sectors; idx++)
    {
        // Kick watchdog — large ROM files (512K = 128 sectors) can take ~10s.
        // watchdog_update is a simple register write, safe with interrupts disabled.
        watchdog_update();

        // Ensure we have the sector to be flashed in internal RAM.
        memcpy(flashbuf, (uint8_t *) (src + (idx * FLASH_PARTITION_SIZE)), FW_SECTOR_SIZE);

        // Clear the flash header. Erase is 1 Sector, ie. 4096 bytes.
        flash_range_erase(flashAddr + (idx * FLASH_PARTITION_SIZE), FW_SECTOR_SIZE);

        // Program a sector from data held at src.
        flash_range_program(flashAddr + (idx * FLASH_PARTITION_SIZE), (const uint8_t *)flashbuf, FW_SECTOR_SIZE);
    }

    // Restore the interrupts.
    restore_interrupts(ints);
    return;
}

// Method to update the Flash RAM boot header.
//
void updateFlashPartitionHeader(t_FlashPartitionHeader *header)
{
    // Static buffer — 4KB on the stack is dangerous in the bootloader context
    // and can overflow into adjacent stack frames, corrupting data silently.
    static uint8_t flashbuf[FW_SECTOR_SIZE];

    // Clear the flash header. Erase is 1 Sector, ie. 4096 bytes.
    flash_range_erase(FLASH_HEADER_OFFSET, FW_SECTOR_SIZE);

    // Set back the header with modified flag.
    memset(flashbuf, 0, FW_SECTOR_SIZE);
    memcpy(flashbuf, (uint8_t *) header, sizeof(t_FlashPartitionHeader));

    // Program the partition header contents into flash, normally in page (256 byte) blocks, but use a full sector which
    // is the size of the partition table header.
    flash_range_program(FLASH_HEADER_OFFSET, (const uint8_t *)flashbuf, FW_SECTOR_SIZE);
    return;
}

// Method to erase the configuration area for a given instance.
void clearFlashConfig(uint8_t updInstance)
{
    // Clear the configuration region for this app instance.
    uint32_t addr = FLASH_APP_START_CONFIG_POS + ((updInstance-1) * FLASH_APP_CONFIG_SIZE);
    for (int idx = 0; idx < sizeof(t_FlashAppConfigHeader) / FW_SECTOR_SIZE; idx++, addr += FW_SECTOR_SIZE)
    {
        flash_range_erase(addr, FW_SECTOR_SIZE);
    }

    return;
}

// Method to change the active boot partition.
// Before calling this method, ensure core 1 (CPU core) is halted or busy only in RAM, no Flash access.
// partition values 1 or 2.
#ifndef BOOTLOADER
int changeActivePartition(int partition)
{
    // Locals.
    t_FlashPartitionHeader flashPartitionHeader;

    // Check parameters.
    if (partition < 1 || partition > 2)
        return (1);

    // Get the flash header information.
    memcpy(&flashPartitionHeader, (const void *) (FLASH_START_PARTITION_TABLE_ADDR), sizeof(t_FlashPartitionHeader));

    // Update the active partition.
    flashPartitionHeader.activeApp = partition;

    // Disable interrupts in order to flash RAM.
    uint32_t ints = save_and_disable_interrupts();

    // Reflash the partition table.
    updateFlashPartitionHeader(&flashPartitionHeader);

    // Restore the interrupts.
    restore_interrupts(ints);

    // Done.
    return (0);
}
#endif

// Method to poll the USB/UART buffers/devices. If using bootloader, process any incoming firmware update requests and data.
//
#if !defined(BOOTLOADER)
// Device-framework housekeeping that must run on Core 0 with the ESP32 link available - currently
// the MSM5832 wall-clock synchronisation (see devices.c). Every application model (Z80 and 6502)
// compiles devices.c; the bootloader does not, hence the guard. Rate limited internally, so the idle
// cost is one time compare per poll.
extern void devicesTimeSync(void);
#endif

void __not_in_flash_func(pollUSBtoUART)(void)
{
    // Locals.
#if defined(BOOTLOADER)
    uint8_t chkSum = 0;
    uint8_t updInstance = 0;
    uint32_t flashAddr = 0x0;
    uint32_t flashMsgChkSum = 0;
    t_FlashPartitionHeader flashPartitionHeader;
    t_FlashPartitionInstance flashPartitionInstance;
    const t_UartId *ui = &UART_ID[ESP_CHANNEL];
    t_UartData *ud = &UART_DATA[ESP_CHANNEL];
#endif
    int itf = 0;

#if !defined(BOOTLOADER)
    // Give the device framework its Core 0 moment for ESP32-link work (MSM5832 clock sync).
    devicesTimeSync();
#endif

    // Fold in anything Core 1 stored since the last poll, before we take the mutex to flush.
    dbgCore1Drain();

    mutex_enter_blocking(&debugMutex);
    debugBufferSize -= debugWrite(debugBuffer, debugBufferSize);
    if (debugBufferSize < 0)
        debugBufferSize = 0;
#ifndef BOOTLOADER
    // Keep PSRAM length in sync so it survives watchdog resets.
    ((volatile t_PsramDebugBuf *) DEBUG_PSRAM_ADDR)->len = (uint32_t) debugBufferSize;
#endif
    mutex_exit(&debugMutex);

    // A DTR/RTS change that moved the ESP32 reset/boot pins (tud_cdc_line_state_cb) is logged here, outside the mutex.
    // The flag test stays in this RAM function; the flash-resident reporter is only called when there is an event, so
    // the common case costs no XIP fetch (flash shares the QMI with Core 1's PSRAM traffic).
    if (__builtin_expect(s_espLineState.pending, 0))
        reportEspLineState();

    // Process USB events.
    tud_task();
    for (itf = 0; itf < CFG_TUD_CDC; itf++)
    {
        // Process UART data which couldnt be processed during an interrupt.
        readUART(itf);

#ifdef INCLUDE_DBGSH
        // CDC 1 is used by the debug shell — skip USB bridging
        // but keep draining UART1 (above) so the hardware FIFO doesn't overflow.
        if (itf == 1)
        {
            // Discard buffered ESP32 console output since it is not bridged to USB.
            UART_DATA[itf].uartPos = 0;
            continue;
        }
#endif

        // CDC 2/3 are the virtual RS-232C serial card channels (MZ-8BIO3 / MZ-1E24). When such a card
        // is active it registers g_usbSerialPump to shuttle bytes between the USB CDC FIFO and the SIO
        // Tx/Rx rings; there is no physical UART to bridge (UART_ID[itf].inst == NULL).
        if (itf >= 2)
        {
            if (g_usbSerialPump != NULL)
                g_usbSerialPump(itf);
            continue;
        }

        if (tud_cdc_n_connected(itf))
        {
            usb_cdc_process(itf);
        }

        writeUART(itf);
    }

#if defined(BOOTLOADER)
    // Get the flash header information.
    memcpy(&flashPartitionHeader, (const void *) (FLASH_START_PARTITION_TABLE_ADDR), sizeof(t_FlashPartitionHeader));
    memset(&flashPartitionInstance, 0x00, sizeof(t_FlashPartitionInstance));

    // If we have a firmware update in progress, then data is received by the RX irq, stored in a buffer and when a page is received, we process it.
    //
    while (ud->fwUpdateMode)
    {
        tud_task();
        writeUART(ESP_CHANNEL);

        // If we have received a full frame, check and process.
        if (ud->fwFrameRcvd)
        {
#if defined(BOOTLOADER_DEBUG)
            //sleep_ms(50);
#else
            sleep_ms(1);
#endif

            // Checksum is only on the data packet.
            chkSum = 0;
            for (uint32_t idx = 0; idx < FW_FRAME_SIZE - 2; idx++)
            {
#if defined(BOOTLOADER_DEBUG)
//if((idx) % 40 == 0)
//{
//    for(uint32_t idx2=(idx >= 40 ? idx-40 : 0); idx2 < idx; idx2++)
//    {
//        debugf("%c", ud->fromUartBuffer[idx2] < 32 || ud->fromUartBuffer[idx2] > 126 ? ' ' : ud->fromUartBuffer[idx2]);
//    }
//    debugf("\r\n%04lx ", idx);
//}
//debugf("%02x ", ud->fromUartBuffer[idx]);
#endif

                chkSum += ud->fromUartBuffer[idx];
            }
#if defined(BOOTLOADER_DEBUG)
//debugf("\r\n");
#endif

            // First frame contains configuration information, process seperately.
            if (ud->fwFirstFrame)
            {
                // Extract the programming address from the frame.
                int bufIdx = 0;
                flashPartitionInstance.addr = (uint32_t) (ud->fromUartBuffer[bufIdx] << 24) | (uint32_t) (ud->fromUartBuffer[bufIdx + 1] << 16) |
                                              (uint32_t) (ud->fromUartBuffer[bufIdx + 2] << 8) | (uint32_t) (ud->fromUartBuffer[bufIdx + 3]);
                bufIdx += 4;
                flashPartitionInstance.size = (uint32_t) (ud->fromUartBuffer[bufIdx] << 24) | (uint32_t) (ud->fromUartBuffer[bufIdx + 1] << 16) |
                                              (uint32_t) (ud->fromUartBuffer[bufIdx + 2] << 8) | (uint32_t) (ud->fromUartBuffer[bufIdx + 3]);
                bufIdx += 4;
                updInstance = (uint8_t) ((uint32_t) (ud->fromUartBuffer[bufIdx] << 24) | (uint32_t) (ud->fromUartBuffer[bufIdx + 1] << 16) |
                                         (uint32_t) (ud->fromUartBuffer[bufIdx + 2] << 8) | (uint32_t) (ud->fromUartBuffer[bufIdx + 3]));
                bufIdx += 4;
                flashPartitionInstance.chksum = (uint32_t) (ud->fromUartBuffer[bufIdx] << 24) | (uint32_t) (ud->fromUartBuffer[bufIdx + 1] << 16) |
                                                (uint32_t) (ud->fromUartBuffer[bufIdx + 2] << 8) | (uint32_t) (ud->fromUartBuffer[bufIdx + 3]);
                bufIdx += 4;

                // If instance is given and valid, we ignore the address and use static values. If instance is 0 or not valid, then use the address and instance 1 (none standard, for testing).
                if (updInstance == FLASH_APP_INSTANCE1)
                {
                    flashPartitionInstance.addr = FLASH_APP_START_ADDR;
                }
                else if (updInstance == FLASH_APP_INSTANCE2)
                {
                    flashPartitionInstance.addr = FLASH_APP_START_ADDR + FLASH_APP_SIZE;
                }
                flashAddr = flashPartitionInstance.addr - HW_FLASHADDR_START;

                // Validate the provided instance, if it is not valid, default to instance 1.
                if (updInstance < FLASH_APP_INSTANCE1 || updInstance > (FLASH_APP_MAX_INSTANCES - 1))
                    updInstance = FLASH_APP_INSTANCE1;

                // Get version and licensing data.
                strcpy(flashPartitionInstance.license, (const char *)&ud->fromUartBuffer[bufIdx]);
                bufIdx += strlen(flashPartitionInstance.license) + 1;
                strcpy(flashPartitionInstance.author, (const char *)&ud->fromUartBuffer[bufIdx]);
                bufIdx += strlen(flashPartitionInstance.author) + 1;
                strcpy(flashPartitionInstance.description, (const char *)&ud->fromUartBuffer[bufIdx]);
                bufIdx += strlen(flashPartitionInstance.description) + 1;
                strcpy(flashPartitionInstance.version, (const char *)&ud->fromUartBuffer[bufIdx]);
                bufIdx += strlen(flashPartitionInstance.version) + 1;
                strcpy(flashPartitionInstance.versionDate, (const char *)&ud->fromUartBuffer[bufIdx]);
                bufIdx += strlen(flashPartitionInstance.versionDate) + 1;
                strcpy(flashPartitionInstance.copyright, (const char *)&ud->fromUartBuffer[bufIdx]);
                bufIdx += strlen(flashPartitionInstance.copyright) + 1;

                // If checksum matches, verify the programming address, then we can send an OK, otherwise ignore packet.
                if ((uint8_t) chkSum == ud->fromUartBuffer[FW_FRAME_SIZE - 2] &&
                    (flashPartitionInstance.addr >= HW_FLASHADDR_START && flashPartitionInstance.addr <= HW_FLASHADDR_END) &&
                    (flashPartitionInstance.addr % FW_PAGE_SIZE == 0) && (flashPartitionInstance.size < HW_FLASHADDR_SIZE) &&
                    (flashPartitionInstance.addr + flashPartitionInstance.size < HW_FLASHADDR_END))
                {
                    // Always log first frame details — critical for diagnosing partition issues.
                    debugf("AUTH OK: inst=%d addr=%0lx size=%0lx flashOfs=%0lx chksum=%0lx\r\n",
                           updInstance,
                           flashPartitionInstance.addr,
                           flashPartitionInstance.size,
                           flashAddr,
                           flashPartitionInstance.chksum);

                    // Ok to send response now, data confirmed.
                    ud->fwFirstFrame = false;
                    ud->uartPos = 0;
                    putUART(ui->inst, FW_RESP_ID_OK);
                }
                else
                {
                    ud->uartPos = 0;
                    ud->fwUpdateMode = false;
                    putUART(ui->inst, FW_RESP_FRAME_CHKERR);

#if defined(BOOTLOADER_DEBUG)
                    debugf("Checksum mismatch, packet:%02x, calculated:%02x\r\n", ud->fromUartBuffer[FW_FRAME_SIZE - 2], (uint8_t) chkSum);
                    for (uint32_t idx = 0; idx < FW_FRAME_SIZE - 2; idx++)
                    {
                        if ((idx) % 40 == 0)
                        {
                            for (uint32_t idx2 = (idx >= 40 ? idx - 40 : 0); idx2 < idx; idx2++)
                            {
                                debugf("%c", ud->fromUartBuffer[idx2] < 32 || ud->fromUartBuffer[idx2] > 126 ? ' ' : ud->fromUartBuffer[idx2]);
                            }
                            debugf("\r\n%04lx ", idx);
                        }
                        debugf("%02x ", ud->fromUartBuffer[idx]);
                    }
                    debugf("\r\n");
#endif
                }

                ud->fwTimeout = 0;
                sleep_ms(100);

#if defined(BOOTLOADER_DEBUG)
                debugf("Frame size:%0lx,%0lx,%d : %d,%d (%02x%02x%02x%02x)\r\n",
                       flashPartitionInstance.addr,
                       flashPartitionInstance.size,
                       flashPartitionInstance.addr % FW_PAGE_SIZE,
                       ud->uartPos,
                       FW_FRAME_SIZE,
                       ud->fromUartBuffer[0],
                       ud->fromUartBuffer[1],
                       ud->fromUartBuffer[2],
                       ud->fromUartBuffer[3]);
#endif
            }
            else
            {
                // Check the Check Sum, if it isnt the same as in the buffer, send back a checksum error response.
                if ((uint8_t) chkSum != ud->fromUartBuffer[FW_FRAME_SIZE - 2])
                {
                    // Checksum or address error? Send response.
                    putUART(ui->inst, (uint8_t) chkSum != ud->fromUartBuffer[FW_FRAME_SIZE - 2] ? FW_RESP_FRAME_CHKERR : FW_RESP_FRAME_ADDRERR);

#if defined(BOOTLOADER_DEBUG)
                    debugf("Bad Checksum (%02x, %02x:%02x, %0lx).\r\n",
                           (uint8_t) chkSum,
                           ud->fromUartBuffer[FW_FRAME_SIZE - 1],
                           ud->fromUartBuffer[FW_FRAME_SIZE - 2],
                           flashPartitionInstance.addr);
                    for (uint32_t idx = 0; idx < FW_FRAME_SIZE - 2; idx++)
                    {
                        if ((idx) % 40 == 0)
                        {
                            for (uint32_t idx2 = (idx >= 40 ? idx - 40 : 0); idx2 < idx; idx2++)
                            {
                                debugf("%c", ud->fromUartBuffer[idx2] < 32 || ud->fromUartBuffer[idx2] > 126 ? ' ' : ud->fromUartBuffer[idx2]);
                            }
                            debugf("\r\n%04lx ", idx);
                        }
                        debugf("%02x ", ud->fromUartBuffer[idx]);
                    }
                    debugf("\r\n");
#endif
                    ud->uartPos = 0;
                    ud->fwTimeout = 0;
                }
                else
                {
                    // Valid frame received, need to write it into memory. Send back a Frame OK response and prepare to flash into memory.
                    putUART(ui->inst, FW_RESP_FRAME_OK);

#if defined(BOOTLOADER_DEBUG)
//debugf("Received valid frame (%0lx, %0lx).\r\n", flashAddr, flashAddr % FW_SECTOR_SIZE);
#endif

                    // Logic on pages is kept in the master, if we have an address which is divisible by SECTOR then we erase.
                    uint32_t ints = save_and_disable_interrupts();
                    if ((flashAddr % FW_SECTOR_SIZE) == 0)
                    {
#if defined(BOOTLOADER_DEBUG)
//debugf("Flash erase (%0lx, %0lx).\r\n", flashAddr, flashAddr % FW_SECTOR_SIZE);
#endif
                        flash_range_erase(flashAddr, FW_SECTOR_SIZE);
                    }
                    flash_range_program(flashAddr, ud->fromUartBuffer, FW_PAGE_SIZE);
                    for (uint32_t idx = 0; idx < FW_PAGE_SIZE; idx++)
                    {
                        flashMsgChkSum += ud->fromUartBuffer[idx];
                    }
                    restore_interrupts(ints);

                    flashAddr += FW_PAGE_SIZE;
                    ud->uartPos = 0;
                    ud->fwTimeout = 0;

                    // If this is the last frame (EOM = 1), perform a reboot to run the latest code.
                    if (ud->fromUartBuffer[FW_FRAME_SIZE - 1] >= 1)
                    {
                        // First, get the checksum of the flash data.
                        uint32_t flashChkSum = 0;

                        uint8_t *flashMem = (uint8_t *) flashPartitionInstance.addr;
                        for (uint32_t idx = 0; idx < flashPartitionInstance.size; idx++)
                        {
                            flashChkSum += (*flashMem++);
                        }

                        // If the checksum of data written into flash doesnt match the checksum sent in the header packet then indicate error.
                        if (flashChkSum != flashPartitionInstance.chksum)
                        {
                            putUART(ui->inst, FW_RESP_FW_CHKERR);

#if defined(BOOTLOADER_DEBUG)
                            debugf("\r\nFirmware checksum (%0lx,%0lx) does not match checksum of data written into Flash (%0lx).\r\n",
                                   flashPartitionInstance.chksum,
                                   flashMsgChkSum,
                                   flashChkSum);
#endif
                        }
                        else
                        {
                            // Clear Flash Header? Reset all entries except the bootloader (config[0]),
                            // then rebuild with just the bootloader and the newly uploaded firmware.
                            if (ud->fwHdrClearMode)
                            {
                                debugf("Clearing flash header, preserving bootloader + setting defaults\r\n");
                                t_FlashPartitionInstance bootloaderCopy;
                                memcpy(&bootloaderCopy, &flashPartitionHeader.config[0], sizeof(t_FlashPartitionInstance));
                                memset(&flashPartitionHeader, 0, sizeof(t_FlashPartitionHeader));
                                memcpy(&flashPartitionHeader.config[0], &bootloaderCopy, sizeof(t_FlashPartitionInstance));

                                // Set Instance[2] (App2) defaults so the header isn't completely empty.
                                flashPartitionHeader.config[2].addr = FLASH_APP_START_ADDR + FLASH_APP_SIZE;
                                flashPartitionHeader.config[2].size = 0;
                                flashPartitionHeader.config[2].cfgAddr = FLASH_APP_START_CONFIG_ADDR + FLASH_APP_CONFIG_SIZE;
                                flashPartitionHeader.config[2].cfgSize = 0;
                                strcpy(flashPartitionHeader.config[2].license, "Undefined");
                                strcpy(flashPartitionHeader.config[2].author, "undefined");
                                strcpy(flashPartitionHeader.config[2].description, "Undefined");
                                strcpy(flashPartitionHeader.config[2].version, "Undefined");
                                strcpy(flashPartitionHeader.config[2].versionDate, "Undefined");
                                strcpy(flashPartitionHeader.config[2].copyright, "Undefined");
                            }

                            // Setup evaluated flashInstance, copy into the memory image of the partition table.
                            flashPartitionHeader.configured = FLASH_APP_CONFIGURED_FLAG;
                            flashPartitionHeader.bootMode = FLASH_APP_BOOT_MODE_APPLICATION;
                            flashPartitionHeader.activeApp = updInstance;
                            flashPartitionInstance.cfgAddr = FLASH_APP_START_CONFIG_ADDR + ((updInstance - 1) * FLASH_APP_CONFIG_SIZE);
                            flashPartitionInstance.cfgSize = FLASH_APP_CONFIG_SIZE;
                            memcpy(&flashPartitionHeader.config[updInstance], &flashPartitionInstance, sizeof(t_FlashPartitionInstance));

                            // Diagnostic — always print the partition update details.
                            debugf("FW_UPD: inst=%d addr=%0lx size=%0lx chksum=%0lx activeApp=%d\r\n",
                                   updInstance,
                                   flashPartitionHeader.config[updInstance].addr,
                                   flashPartitionHeader.config[updInstance].size,
                                   flashPartitionHeader.config[updInstance].chksum,
                                   flashPartitionHeader.activeApp);

                            // Update the flash header with latest config changes.
                            // Interrupts MUST be disabled during flash erase/program — the UART ISR
                            // runs from flash and would hard-fault if it fires during the operation.
                            {
                                uint32_t ints = save_and_disable_interrupts();
                                updateFlashPartitionHeader(&flashPartitionHeader);
                                restore_interrupts(ints);
                            }

                            // Clear configuration flash RAM for this instance?
                            if (ud->fwCfgClearMode)
                            {
                                debugf("Clearing config, partition:%d\r\n", updInstance);
                                uint32_t ints = save_and_disable_interrupts();
                                clearFlashConfig(updInstance);
                                restore_interrupts(ints);
                            }

                            // Send success.
                            putUART(ui->inst, FW_RESP_FW_OK);

                            // Diagnostic — confirm completion.
                            debugf("FW_UPD: FW_OK sent, rebooting...\r\n");

                            // Need to flush out serial debug data if present, so enter loop to service the USB and UART buffers.
                            for (int idx = 0; idx < 250; idx++)
                            {
                                tud_task();
                                writeUART(ESP_CHANNEL);
                                sleep_ms(10);
                            }

                            // Reboot into the freshly-flashed active partition.
                            // RP2350 (bootloader context): a bare AIRCR SYSRESETREQ does NOT reset
                            // here, and watchdog_reboot(...,0) takes the WATCHDOG_CTRL_TRIGGER path
                            // which merely reloads the leftover 30s watchdog load value — so the
                            // reset stalls ~30s until that watchdog finally fires. Use an explicit
                            // SHORT countdown instead: the same ENABLE mechanism as the 30s watchdog
                            // (which does reliably reboot), just 50ms. Disable interrupts so nothing
                            // re-kicks the countdown, then spin until it fires.
                            save_and_disable_interrupts();
                            watchdog_reboot(0, 0, 50);
                            while (1) { tight_loop_contents(); }
                        }
                    }
                    else
                    {
                        // Indicate flash block was successful.
                        putUART(ui->inst, FW_RESP_FLASH_OK);
                    }
                }
            }

            // Frame processed, wait for next one.
            ud->fwFrameRcvd = false;
        }
        else
        {
            // If we dont receive a frame within a set time period, send a checksum error.
            if (++ud->fwTimeout > FW_FRAME_TIMEOUT)
            {
                if (++ud->fwTimeoutCnt > FW_MAX_TIMEOUT_CNT)
                {
                    // See the FW_OK reboot above: in the bootloader, TRIGGER/AIRCR
                    // do not reset — use an explicit short watchdog countdown.
                    save_and_disable_interrupts();
                    watchdog_reboot(0, 0, 50);
                    while (1) { tight_loop_contents(); }
                }
                else
                {
                    ud->uartPos = 0;
                    ud->fwTimeout = 0;
                    //uart_putc_raw(ui->inst, FW_RESP_FRAME_CHKERR);
                    putUART(ui->inst, FW_RESP_FRAME_CHKERR);
                    debugf("Timeout on frame receive, send checksum error.\r\n");
                }
            }
            else
            {
                sleep_ms(1);
            }
        }
    }
#endif

#ifndef BOOTLOADER
#ifdef EMBEDDED_LOG
    logRoute(ESP_CHANNEL);
#endif
#endif
}

void bridgeUSBtoUART(void (*cb)(void))
{
    while (true)
    {
        // Call external thread, where none uart <-> usb processing takes place.
        if (cb != NULL)
            cb();

        // Poll the serial / usb devices, xfer between as necessary and listen out for firmware update request.
        pollUSBtoUART();
    }
}
