/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            FSPI.h
// Created:         Jan 2025
// Version:         v1.1
// Author(s):       Philip Smart
// Description:     Struct and function definitions to encapsulate the SPI interface using the RP SDK.
//                  v1.1: Binary IPC frame protocol replacing UART command/response round-trips.
//                        Pre-allocated DMA channels, burst sector support, CRC32.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         v1.00 Jan 2025 - Initial write.
//                  v1.10 Mar 2026 - Binary SPI IPC protocol, pre-alloc DMA, burst, CRC32.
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

#ifndef FSPI_H
#define FSPI_H

#include <stdio.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/binary_info.h"
#include "hardware/regs/spi.h"
#include "hardware/dma.h"
#include "ipc_protocol.h"

// Message block definitions
#define FSPI_DATABLOCK_SIZE        512
#define FSPI_FILENAME_LENGTH       28
#define FSPI_MAX_RESP_SIZE         16
#define FSPI_MAX_RESPONSES         16
#define FSPI_RESP_ACK              0xE0
#define FSPI_RESP_NAK              0xEE
#define FSPI_RESP_ABORT            0xEF
#define FSPI_RESULT_CODE_SUCCESS   0xF0
#define FSPI_RESULT_CODE_NEXTBLK   0xF1
#define FSPI_RESULT_CODE_LASTBLK   0xF2
#define FSPI_RESULT_CODE_CHKSUM    0xFC
#define FSPI_RESULT_CODE_BADFILE   0xFD
#define FSPI_RESULT_CODE_TIMEOUT   0xFE
#define FSPI_RESULT_CODE_ERROR     0xFF
#define ESP_HANDSHAKE_TIMEOUT      1000          // Timeout in milliseconds — reduced from 3s to 1s to prevent
                                                 // Core 1 from starving Core 0 on the SPI mutex (5 retries ×
                                                 // 1s = 5s max mutex hold, vs 15s at 3s). Normal ESP32 response
                                                 // is <50ms; 1s provides 20× margin.
#define ESP_CMD_RESP_TIMEOUT       1000          // Command response timeout
#define ESP_CMD_MAX_RETRIES        5             // Max command retries

// Out of Band commands (UART only — firmware update / sync reset).
#define FSPI_OOB_CMD_RESET_INPUT   0xAA5555AA    // Request UART buffer cleared and resynced.
#define FSPI_OOB_CMD_RESET_MCU     0xBB5555BB    // Request ESP32 reboot.

// Peripheral and SPI settings
#define FSPI_PERIPHERAL            spi1
// SPI link clock. 60MHz is the ESP32 SPI-slave maximum (the RP2350 master could go to ~75MHz);
// CP/M does heavy sector read/write, so the higher rate is worth keeping. The historical FIFO-
// overflow/CRC problems at 50MHz+ were driven by the RX DMA destination being in PSRAM — its
// writes stalled behind the Core-1 Z80 on the QMI so the 4-byte RX FIFO overran. The DMA buffers
// now live in SRAM (see t_FSPI in this file / FSPI_init), which drains the FIFO at full rate
// regardless of QMI traffic, making 60MHz stable at sys_clk 320MHz. If overflow/CRC faults ever
// return under extreme load, drop this to 25MHz before anything else.
#define FSPI_CLK_FREQ              60 * 1000 * 1000
#define FSPI_DATABITS_PER_XFER     8
#define FSPI_DATA_POLARITY         SPI_CPOL_1
#define FSPI_DATA_PHASE            SPI_CPHA_1
#define FSPI_DATA_FORMAT           SPI_MSB_FIRST

// Macros
#define NUMELEM(a)                 (sizeof(a) / sizeof(a[0]))
#define FSPI_VERSION               1.10

// Struct definition for t_FSPI.
// ipcCmdBuf / ipcRespBuf are used by the binary IPC protocol and must be
// 4-byte aligned for DMA.  IPCF_MAX_FRAME_SIZE = 8260 bytes.
typedef struct
{
    // Legacy path buffers (UART command / single-block SPI)
    uint8_t dataBuf[FSPI_DATABLOCK_SIZE];
    char respArray[FSPI_MAX_RESPONSES][FSPI_MAX_RESP_SIZE + 1];
    int respCount;

    // Binary IPC frame buffers — aligned for DMA.
    // ipcCmdBuf: TX buffer (command header / NOP / write data)
    // ipcRespBuf: RX buffer (response header + payload + CRC32)
    // These are POINTERS to statically-allocated SRAM buffers (assigned in FSPI_init), NOT inline
    // arrays. t_FSPI itself is calloc'd from the heap, which on this board is PSRAM — and a DMA
    // buffer in PSRAM is fatal: the SPI RX DMA must drain the 4-byte RX FIFO faster than it fills,
    // but a PSRAM-destination write competes with the Core-1 Z80 for the QMI/AHB. Under load the
    // DMA stalls, the FIFO overflows (CRC faults) and both cores can wedge on PSRAM long enough to
    // trip the 30s watchdog. SRAM is never on the QMI, so the DMA always drains at full rate.
    uint8_t *ipcCmdBuf;
    uint8_t *ipcRespBuf;
} t_FSPI;

// ---------------------------------------------------------------------------
// Public function prototypes
// ---------------------------------------------------------------------------

// Initialisation / teardown.
bool FSPI_init(void);
void FSPI_deinit(void);

// Reset the ESP32 into a normal boot (CHIP_PU pulsed low with BOOT held high); used by the all-FF storm
// detector in FSPI_sendBinaryCmd when the ESP32 has sat in reset / ROM download mode for 30 s.
void FSPI_resetESP32(void);
uint32_t FSPI_espResetCount(void);   // storm-triggered resets since boot

// Legacy UART command path (kept for INF and OOB use).
t_FSPI *FSPI_sendCommand(const char *cmd);
bool FSPI_sendOOB(uint32_t cmd);
bool FSPI_getResponse(void);
bool FSPI_decodeResponse(const char *respStr, int count);

// Legacy SPI data path (kept for INF data transfer and firmware update).
bool FSPI_sendData(uint8_t *data, size_t length);
int FSPI_receiveData(uint8_t *buffer, size_t length, size_t timeout);

// ---------------------------------------------------------------------------
// Binary IPC SPI command path
// ---------------------------------------------------------------------------
// Send a binary command frame to the ESP32 over SPI and receive the response.
//
// Parameters:
//   opcode        - IPCF_CMD_* command identifier
//   filename      - Null-terminated path/filename (or NULL/empty)
//   fileOffset    - Byte offset in file (sector read/write start position)
//   sectorCount   - Number of sectors requested (read) or to send (write burst)
//   diskNo        - Drive number for floppy/QD commands; 0 otherwise
//   seq           - Sequence number (caller increments for retry detection)
//   writeData     - Pointer to write payload (NULL for read commands)
//   writeLen      - Bytes in writeData (0 for read commands)
//   outPayloadLen - Filled with number of bytes returned in the payload region
//
// Returns: Pointer into ipcRespBuf immediately after the 64-byte response
//          header (i.e. start of payload data), or NULL on error / timeout / CRC fail.
//
extern volatile uint8_t g_fspiQuiet;   // 1 = suppress the error print for an expected failure (probes).
uint8_t *FSPI_sendBinaryCmd(uint8_t opcode,
                            const char *filename,
                            uint32_t fileOffset,
                            uint16_t sectorCount,
                            uint8_t diskNo,
                            uint8_t seq,
                            uint8_t *writeData,
                            uint32_t writeLen,
                            uint32_t *outPayloadLen);

// Last IPC response status from FSPI_sendBinaryCmd. After a NULL return, == IPCF_STATUS_NOTFOUND
// means a permanent failure (file/sector missing) that callers should NOT retry.
extern volatile uint8_t g_fspiLastStatus;

// Per-opcode transaction timing, in microseconds (dbgsh 'ipcstat'). Indexed by IPCF_CMD_* opcode; the
// last entry collects every opcode at or above it (network, file server). "svc" is the ESP32's service
// time: command sent to the ESP32 raising HS for the response, split by IPCF_FLAG_CACHED.
#define FSPI_STAT_OPS   0x11
typedef struct
{
    uint32_t calls, fails, svcN, cached;
    uint32_t totUs, maxUs, mtxUs, xferUs;
    uint32_t svcUs, maxSvcUs, svcCachedUs;
} t_FspiStat;
extern t_FspiStat g_fspiStat[FSPI_STAT_OPS];
void FSPI_statClear(void);

// CRC32 (standard IEEE 802.3, software implementation).
uint32_t FSPI_crc32(const uint8_t *data, size_t len);

// Utility
uint8_t FSPI_calculateChecksum(uint8_t *data, size_t length);
const char *FSPI_getClassName(void);
void FSPI_replaceExt(char *fileName, size_t fileNameLen, const char *newExt);
float FSPI_version(void);

// ---------------------------------------------------------------------------
// Private / internal SPI helpers (also used by legacy path)
// ---------------------------------------------------------------------------
void FSPI_spi_transfer_dma(uint8_t *txData, uint8_t *rxData, size_t length);
void FSPI_spi_send_data_dma(uint8_t *data, size_t length);
size_t FSPI_spi_receive_data_dma(uint8_t *data, size_t length);
size_t FSPI_spi_send_data(uint8_t *data, size_t length);
size_t FSPI_spi_receive_data(uint8_t *data, size_t length);

#endif  // FSPI_H
