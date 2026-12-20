/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            rp2350.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     A USB to UART bridge
//                  This file contains static definitions for the RP2350 processor to be used in the
//                  project.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2025 v1.0 - Initial write.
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
#ifndef RP2350_H_
#define RP2350_H_

// Hardware config.
#define VREG_VSEL             VREG_VOLTAGE_1_20  // Define the voltage for the rp2350 core.

// PIN Usage definitions.
#define PIN_ESP_RST           40                 // GPIO pin used for resetting the ESP32.
#define PIN_ESP_MODE          39                 // GPIO pin used as MODE during normal run, or DTR to force bootloader mode during EP32 firmware load.
#define PIN_ESP_BOOT          PIN_ESP_MODE       // Pin used to force the ESP into BOOT mode.
#define PIN_PSRAM_CS1         47                 // Pin used to select the 8MB SPI RAM attached to the RP2350.
//#define PIN_UART0_TX        4                  // UART0 TX - currently unused.
//#define PIN_UART0_RX        37                 // UART0 RX - ESP32 Log Output Channel.
#define PIN_UART1_TX          42                 // Default TX pin towards ESP32
#define PIN_UART1_RX          41                 // Default TX pin from ESP32
//#define USE_UART0           1
//
// Hardware pins used for SPI rp2350 <-> ESP.
#define PIN_FSPI_MOSI         43
#define PIN_FSPI_MISO         44
#define PIN_FSPI_SCK          46
#define PIN_FSPI_CS           45
#define PIN_ESP_HS            37                 // GPIO pin used for handshaking with RP2350.
#define PIN_ESP_SPI_RST       PIN_ESP_MODE       // GPIO pin used as SPI channel reset. Shared with MODE pin.

// Hardware addresses.
#define HW_ROMADDR_START      0x00000000         // Start location of onboard ROM within the rp2350
#define HW_ROMADDR_END        0x00000fff         // End location of onboard ROM within the rp2350
#define HW_FLASHADDR_START    0x10000000         // Start location of QSPI FlashRAM within the rp2350
#define HW_FLASHADDR_END      0x10ffffff         // End location of QSPI FlashRAM within the rp2350
#define HW_FLASHADDR_SIZE     16 * (1024 * 1024) // Size of QSPI FlashRAM within the rp2350
#define HW_PSRAMADDR_START    0x11000000         // Start location of QSPI PSRAM within the rp2350
#define HW_PSRAMADDR_END      0x11ffffff         // End location of QSPI PSRAM within the rp2350
#define HW_SRAMADDR_START     0x20000000         // Start location of onboard Static RAM within the rp2350
#define HW_SRAMADDR_END       0x2007ffff         // End location of onboard Static RAM within the rp2350

// Firmware programming parameters.
#define FW_UPDATE_ID          0xFAE5D7B1         // Code which when received indicates a firmware update is required.
#define FW_CFGCLEAR_ID        0xB1D7E5FA         // Code which when received enables configuration clear during firmware update.
#define FW_HDRCLEAR_ID        0xC2E8F6AB         // Code which when received enables flash header reset during firmware update.
#define FW_UF2BOOT_ID         0xD3A6C9E2         // Code which when received triggers ROM UF2 USB boot mode.
#define FW_FRAME_SIZE         FW_PAGE_SIZE + 2   // Size of a firmware update plus 1 byte for checksum and 1 byte for EOF indicator.
#define FW_SECTOR_SIZE        4096               // Size of a flashram sector.
#define FW_PAGE_SIZE          256                // Size of a flashram update page.
#define FW_RESP_CANCEL        0xFF               // Firmware update response code to retry frame.
#define FW_RESP_FW_OK         0xF8               //                               firmware update successful.
#define FW_RESP_FW_CHKERR     0xF7               //                               firmware checksum doesnt match.
#define FW_RESP_FLASH_NOK     0xF6               //                               flash programming failed.
#define FW_RESP_FLASH_OK      0xF5               //                               flash programming acknowledge.
#define FW_RESP_FRAME_ADDRERR 0xF4               //                               target address bad.
#define FW_RESP_FRAME_CHKERR  0xF3               //                               frame checksum error.
#define FW_RESP_FRAME_OK      0xF2               //                               frame acknowledge.
#define FW_RESP_ID_OK         0xF1               //                               id ok.
#define FW_RESP_IDLE          0xF0               //                               idle.
#define FW_FRAME_TIMEOUT      5000               // Frame receive timeout in ~ms.
#define FW_MAX_TIMEOUT_CNT    5                  // Max timeouts before firmware update is aborted.
//#define FW_BOOTLOADER_START HW_FLASHADDR_START // Start of bootloader.
//#define FW_BOOTLOADER_SIZE  128 * 1024         // Size of the bootloader. 128K for future expansion.

#define DEF_BIT_RATE          115200 * 4         // Default baud rate of the ESP32, 1 stop, 8 data and 0 parity bits.
#define DEF_STOP_BITS         1
#define DEF_PARITY            0
#define DEF_DATA_BITS         8

#if !defined(MIN)
#define MIN(a, b)             ((a > b) ? b : a)
#endif

// Local Prototypes.

// Public Prototypes.

#endif
