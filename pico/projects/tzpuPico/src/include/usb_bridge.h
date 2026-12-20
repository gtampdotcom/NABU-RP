/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            usb_bridge.h
// Created:         Sep 2024
// Author(s):       Philip Smart
//                  Based on code from Álvaro Fernández Rojas
// Description:     A USB to UART bridge
//                  This file contains the logic to implement a USB to UART bridge within the RP2350
//                  for access to the UART channels. One channel, Serial2 is bridged specifically to
//                  communicate with a connected ESP32 MPU.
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
#ifndef USB_BRIDGE_H_
#define USB_BRIDGE_H_

#include <tusb.h>
#include "rp2350.h"                                   // Bring in constants for the rp2350 config.
#include "debug.h"                                    // Debug header closely linked to usb_bridge. Include here and in modules/classes requiring debug output.

#define UART_CHANNEL             0                    // UART channel currently unused for hardware connectivity.
#define ESP_CHANNEL              1                    // UART channel used to connect with the ESP32.
#define DEBUG_CHANNEL            0                    // UART channel of the USB driver soley used for DEBUG i/o when UART0 not configured.
#define VSER_CHANNEL_A           2                    // USB CDC channel for virtual RS-232C card channel A (MZ-8BIO3/MZ-1E24).
#define VSER_CHANNEL_B           3                    // USB CDC channel for virtual RS-232C card channel B.
#define VSER_CHANNEL_PRN         4                    // USB CDC channel carrying Centronics printer output.
#define USB_BUFFER_SIZE          4096                 // Size according to data flow. Minimum must accomodate a FW_FRAME_SIZE
#define UART_BUFFER_SIZE         4096                 // Size according to data flow. Minimum must accomodate a FW_FRAME_SIZE
#define RESP_BUFFER_SIZE         128                  // Embedded command response frame. Used for the ESP32 to send a response to a command.
#define MAX_UART_TX_WAIT_TIME    1000                 // Maximum time to wait for a UART TX buffer to become empty before error.
#define MAX_WRITE_USB_FLUSH_TIME 1000                 // Maximum time to wait for the UART RX data to be flushed to the USB.
#define LOG_BUFFER_SIZE          41920                // 5120       // Maximum buffer length for a single log item coming from ESP32
#define CMD_BUFFER_SIZE          128                  // Maximum buffer length for an embedded command sent by the ESP32.
#define FRAME_CMD_STX            0xfe                 // Embedded Command Frame STX
#define FRAME_LOG_STX            0xfd                 // Embedded Log Frame STX
#define FRAME_RESP_STX           0xfc                 // Embedded Response Frame STX
#define FRAME_ETX                0xff                 // End of Embedded Frame ETX

typedef struct
{
    uart_inst_t *const inst;
    uint irq;
    void *irq_fn;
    uint8_t tx_pin;
    uint8_t rx_pin;
} t_UartId;

typedef struct
{
    cdc_line_coding_t usbLineCoding;
    cdc_line_coding_t uartLineCoding;
    mutex_t           mutexLineCoding;
    uint8_t          *fromUartBuffer;    // Data arriving from the UART buffered before being processed or sent to USB
    uint32_t          uartPos;
    mutex_t           uartMutex;
    uint8_t          *fromUsbBuffer;     // Data arriving from the USB, buffered and processed.
    uint32_t          usbPos;
    mutex_t           usbMutex;
#if defined(BOOTLOADER)
    uint32_t          fwUpdateID;        // Assembling ID, when it matches the defined FW_UPDATE_ID value, enter firmware update mode.
    uint32_t          fwCfgClearID;      // Assembling ID, when it matches the defined CFG_CLEAR_ID value, enable config clear.
    uint32_t          fwHdrClearID;      // Assembling ID, when it matches the defined FW_HDRCLEAR_ID value, enable flash header reset.
    uint32_t          fwUf2BootID;       // Assembling ID, when it matches FW_UF2BOOT_ID, enter ROM UF2 USB boot mode.
    bool              fwUpdateMode;      // usb-bridge in firmware update mode, all uart data on channel 1 from ESP32.
    bool              fwCfgClearMode;    // Config clear selected, config will be erased during next firmware update.
    bool              fwHdrClearMode;    // Flash header reset selected, header will be rebuilt during next firmware update.
    bool              fwFrameRcvd;       // Firmware frame received flag.
    bool              fwFirstFrame;      // First frame indicator, first frame contains control data (ie. address, size etc).
    uint32_t          fwTimeout;         // Firmware data rx timeout.
    int               fwTimeoutCnt;      // Firmware number of times data rx times out.
#endif
} t_UartData;

#ifndef BOOTLOADER
typedef struct
{
    bool              embeddedResponse;
    uint8_t          *respFrameBuffer;
    uint32_t          respPos;
#ifdef EMBEDDED_LOG
    bool              embeddedLog;
    uint8_t          *logBuffer;
    uint32_t          logPos;
#endif
    bool              embeddedCmd;
    uint8_t          *cmdBuffer;
    uint32_t          cmdPos;
} t_UartFrame;
#endif

// Local Prototypes.
void irqUART0(void);
void irqUART1(void);
void initUART(uint8_t itf);
void readUSB(uint8_t);
void writeUSB(uint8_t);
void readUART(uint8_t);
int uartReadFrame(char *msg);
bool uartWriteFrame(const char *msg, int len);
bool uartWriteOOB(uint32_t oobCmd);
void writeUART(uint8_t);
#ifdef EMBEDDED_LOG
void logRoute(int channel);
#endif
void pollUSBtoUART(void);

// Optional hook: a virtual serial card (MZ-8BIO3/MZ-1E24) installs this to pump its SIO Tx/Rx rings
// against the USB CDC FIFOs for CDC channels >= 2. NULL when no such card is active.
extern void (*g_usbSerialPump)(int cdcItf);

// Public Prototypes.
void initDebug(void);
int initUSBBridge(void);
void initSerial(void);
int initUSB(void);
void bridgeUSBtoUART(void (*cb)(void));
void updateFlashBytes(uint32_t flashAddr, uint8_t *src, uint32_t srcBytes);
void updateFlashSectors(uint32_t flashAddr, uint8_t *src, uint32_t sectors);
void updateFlashPartitionHeader(t_FlashPartitionHeader *header);
void clearFlashConfig(uint8_t updInstance);
int changeActivePartition(int partition);

#endif
