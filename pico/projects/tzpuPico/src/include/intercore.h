/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            intercore.h
// Created:         Sep 2025
// Author(s):       Philip Smart
// Description:     Header to contain and control inter core communications constants and records.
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

#ifndef INTERCORE_H
#define INTERCORE_H

// Constants.
//
#define MAX_IC_KEY_LEN           32
#define MAX_IC_FILENAME_LEN      112  // Length of a filename in IC requests (matches IPCF_FILENAME_LEN).
#define MAX_INTERCORE_QUEUE_SIZE 128  // Number of intercore queue requests.

// Message types for inter-core command queue.
typedef enum
{
    MSG_LOAD_FLOPPYDISK,       // Load entire floppy disk image
    MSG_LOAD_QUICKDISK,        // Load entire quick disk image
    MSG_LOAD_RAMFILE,          // Load entire ramfile backup image
    MSG_WRITE_SECTOR,          // Write sector to file
    MSG_READ_SECTOR,           // Read sector from file
    MSG_LOAD_FILE,             // Load generic file
    MSG_WRITE_FILE,            // Write generic file
    MSG_WRITE_FILE_SCHEDULED,  // Write generic file but with a timer, on timeout the file is written.
    MSG_WRITE_NVRAM,           // Write a buffer into FlashRAM (sectorOp: offset = flash position,
                               // size = whole sectors). Core 0 holds Core 1 for the operation.
    MSG_LOAD_CONFIG,           // Load config record (e.g., from INI or JSON)
    MSG_TZFS_SVCREQ,           // TZFS virtual-K64F service request — run the SD/SPI-backed handler on Core 0.
    MSG_LOAD_COMPLETE,         // Previous Load request completed.
    MSG_WRITE_COMPLETE,        // Previous Write request completed.
    MSG_WRITE_OP_SCHEDULED,    // Previous Scheduled Write request completed.
    MSG_READ_COMPLETE,         // Previous Read request completed.

    // Network operations (Celestite W5100 emulation)
    MSG_NET_SOCKET,            // Socket operation request (open/connect/listen/close)
    MSG_NET_SEND,              // Send data to socket
    MSG_NET_RECV,              // Receive data from socket (poll)
    MSG_NET_CFG,               // Get network config from ESP32
    MSG_NET_PING,              // ICMP ping request
    MSG_NET_COMPLETE,          // Network operation complete (response)

    MSG_CORE0_JOB,             // Run jobOp.fn(jobOp.ctx) on Core 0 (SD/SPI work a Core-1 driver must not do
                               // itself - e.g. the MMFS card's directory catalogue). Answered by MSG_JOB_COMPLETE.
    MSG_JOB_COMPLETE           // Previous Core-0 job completed.
} t_MsgType;

typedef struct
{
    t_MsgType type;
    void *context;             // Pointer to device struct (e.g., t_WD1773*)
    uint32_t requestId;
    union
    {
        struct
        {
            char filename[MAX_IC_FILENAME_LEN];
            void *buffer;
            uint32_t size;
            int diskNo;
            uint32_t timeout;  // Period of time in ms before action is taken.
        } fileOp;              // For LOAD_DISK, LOAD_FILE, WRITE_FILE
        struct
        {
            char filename[MAX_IC_FILENAME_LEN];
            uint32_t offset;
            uint32_t size;
            void *buffer;  // For sector ops, buffer to read into or write from
        } sectorOp;        // For WRITE_SECTOR, READ_SECTOR
        struct
        {
            char key[MAX_IC_KEY_LEN];
            void *buffer;
            uint32_t size;
        } configOp;  // For LOAD_CONFIG
        struct
        {
            bool success;
            uint32_t size;
        } response;  // For completions
        struct
        {
            void (*fn)(void *ctx);
            void *ctx;
        } jobOp;     // For MSG_CORE0_JOB
        struct
        {
            uint8_t sockNum;       // Socket number (0-3)
            uint8_t operation;     // Socket operation (W5100 Sn_CR value)
            uint8_t protocol;      // Protocol (1=TCP, 2=UDP)
            uint8_t status;        // Result status / new socket state
            uint32_t ipAddr;       // IP address (network byte order)
            uint16_t port;         // Port number (host byte order)
            void *buffer;          // Data buffer for send/recv
            uint32_t size;         // Data size
            uint32_t rtt;          // Ping RTT in ms
        } netOp;  // For MSG_NET_* operations
    };
} t_CoreMsg;

//---------------------------------------------------------------------------------------------------------
#define PSRAM_CACHE_ALIAS_BIT   0x04000000u

#ifdef BUILD_SIM
  #define PSRAM_UNCACHED(ptr)   ((uint8_t *)(uintptr_t)(ptr))
  #define PSRAM_CACHED(ptr)     ((uint8_t *)(uintptr_t)(ptr))
#else
  #define PSRAM_UNCACHED(ptr)   ((uint8_t *)((uintptr_t)(ptr) |  PSRAM_CACHE_ALIAS_BIT))
  #define PSRAM_CACHED(ptr)     ((uint8_t *)((uintptr_t)(ptr) & ~(uintptr_t)PSRAM_CACHE_ALIAS_BIT))
#endif

#endif  // INTERCORE_H
