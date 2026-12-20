/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            IO.h
// Created:         Sep 2024
// Version:         v1.0
// Author(s):       Philip Smart
// Description:     This source file contains wrappers and extensions to standard ESP32 services and
//                  hardware, specifically stdin, stdout etc. It is a C file as most of the code is
//                  working low level and issues abound in the ESP32 IDF without adding object oriented
//                  mangling etc.
// Credits:
// Copyright:       (c) 2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Sep 2024 - Initial write based on logic from the pZ80 project.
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
#include <stdarg.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "hal/gpio_hal.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#include "sdkconfig.h"
#include "esp_vfs_fat.h"
#include "esp_vfs.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"

//////////////////////////////////////////////////////////////////////////
// Important:
//
// All configuration is performed via the 'idf.py menuconfig' command.
// The file 'sdkconfig' contains the configured parameter defines.
//////////////////////////////////////////////////////////////////////////

#ifndef IO_H_
#define IO_H_

#ifdef __cplusplus
extern "C"
{
#endif

// Constants.
#define MAX_LOG_BUFFER_SIZE       20480  // 10240 // 5120 // 386
#define MAX_LOG_LINE_SIZE         256
#define MAX_OOB_MSG_SIZE          128
#define IO_DEFAULT_LOG_FILE       "logger.txt"
#define UART0_MAX_BUFFER_SIZE     1024

// Frame delimiters
#define RSP_STX                   0xfc
#define RSP_ETX                   0xff
#define CMD_STX                   0xfe
#define CMD_ETX                   0xff
#define LOG_STX                   0xfd
#define LOG_ETX                   0xff

// Out of band commands.
#define IO_OOB_CMD_RESET_INPUT    0xAA5555AA
#define IO_OOB_CMD_RESET_MCU      0xBB5555BB

// Tag for ESP main application logging.
#define IOTAG                     "io"

// Queue for raw stdin input
#define INPUT_QUEUE_SIZE          128

// Buffer for received frames from RP2350
#define FRAME_BUFFER_SIZE         64

    // Enum to handle log output. We can either disable output to cut down on traffic with rp2350,
    // frame it so rp2350 can detect and apply it's own logic or leave as normal, ie. all log output to stdout.
    typedef enum
    {
        LOGGING_OFF = 0,
        LOGGING_FRAMED = 1,
        LOGGING_FRAMED_VIEW = 2,
        LOGGING_FILE = 3,
        LOGGING_NORMAL = 4
    } t_LogMode;

    // Structure to hold command frame processing data. Command frames are commands sent by the RP2350
    // over UART0 (stdin), but stdin is also shared with other recipients, so stdin is queued and command frames extracted
    // from the queued data, other sinks drain the queue of non-framed input.
    typedef struct
    {
        QueueHandle_t inputQueue;
        char frameBuffer[FRAME_BUFFER_SIZE];
        volatile int frameLength;
        volatile bool frameReceived;
        bool inFrame;
        bool reboot;
    } t_cmdFrame;

    // Structure to hold enhanced logger. This mechanism takes ESP32 stdout and log data, buffers it uptil a limit,
    // frames it then sends over UART0 (stdout). The RP2350 deciphers the frames and outputs to the USB logger as required.
    typedef struct
    {
        char *logBuffer;
        char *logLine;
        FILE *logFile;
        int logPos;
        t_LogMode logMode;
    } t_Logger;

    // Prototypes.
    ssize_t IO_rp2350CustomWrite(int fd, const void *data, size_t size);
    ssize_t IO_rp2350WriteString(const void *data, size_t size);
    int IO_rp2350WriteLog(const char *fmt, va_list args);
    void IO_stdinReaderTask(void *pvParameters);
    int IO_rp2350GetChar(bool framed);
    bool IO_rp2350GetCmdFrame(char *buffer, int max_len, int *out_len);
    void IO_rp2350SendResponseFrame(const char *response);
    void IO_rp2350SendCommand(const char *cmd);
    bool IO_setLogMode(t_LogMode newLogMode);
    char *IO_getIoBuf(void);
    bool IO_doReboot(void);
    bool IO_init(t_LogMode);

#ifdef __cplusplus
}
#endif

#endif  // IO_H_
