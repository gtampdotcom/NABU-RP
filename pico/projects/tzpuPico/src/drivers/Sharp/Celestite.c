/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Celestite.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Celestite LAN / Memory Composite Board
//                  Phase 1: W5100 register file emulation + IDM access + board-level registers.
//                  No networking — socket commands (OPEN, CONNECT, etc.) update local state only.
//                  Z80 software can detect the board, configure IP/MAC/gateway, and read back values.
//
// Credits:         Board designed by Oh!Ishi (Oh!石)
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Phase 1: Register file + IDM + socket state machine (local).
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

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/Celestite.h"
#include "debug.h"

t_Celestite *celestiteCtrl;  // Control structure for the Celestite board.

// ---------------------------------------------------------------------------
// Helper: queue a network operation to Core 0 via the inter-core request queue.
// ---------------------------------------------------------------------------
static bool celestiteQueueNetOp(t_MsgType type, uint8_t sockNum, uint8_t operation, uint8_t protocol,
                                uint32_t ipAddr, uint16_t port, void *buffer, uint32_t size)
{
    if (celestiteCtrl == NULL || celestiteCtrl->requestQueue == NULL)
        return false;

    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = type;
    msg.context = celestiteCtrl;
    msg.requestId = sockNum;  // Use requestId to carry socket number.
    msg.netOp.sockNum = sockNum;
    msg.netOp.operation = operation;
    msg.netOp.protocol = protocol;
    msg.netOp.ipAddr = ipAddr;
    msg.netOp.port = port;
    msg.netOp.buffer = buffer;
    msg.netOp.size = size;

    bool ok = queue_try_add(celestiteCtrl->requestQueue, &msg);
    if (ok)
        celestiteCtrl->netActive = true;
    return ok;
}

// ---------------------------------------------------------------------------
// W5100 socket command handler (Phase 2: queues IPC to ESP32 for network ops).
// When the Z80 writes to Sn_CR, the command is processed and Sn_CR auto-clears.
// ---------------------------------------------------------------------------
static void celestiteProcessSocketCmd(uint8_t sockNum)
{
    if (celestiteCtrl == NULL || sockNum >= W5100_NUM_SOCKETS)
        return;

    uint16_t sockBase = W5100_SOCK_BASE + (sockNum * W5100_SOCK_SIZE);
    uint8_t cmd = celestiteCtrl->w5100Mem[sockBase + Sn_CR];
    uint8_t mode = celestiteCtrl->w5100Mem[sockBase + Sn_MR] & Sn_MR_PROTO_MASK;
    uint8_t *sr = &celestiteCtrl->w5100Mem[sockBase + Sn_SR];

    switch (cmd)
    {
    case Sn_CR_OPEN:
    {
        // OPEN is local — set initial status and queue ESP32 socket creation.
        uint8_t proto = mode;
        switch (mode)
        {
        case Sn_MR_TCP:
            *sr = SOCK_INIT;
            break;
        case Sn_MR_UDP:
            *sr = SOCK_UDP;
            celestiteCtrl->w5100Mem[sockBase + Sn_TX_FSR0] = 0x08;
            celestiteCtrl->w5100Mem[sockBase + Sn_TX_FSR0 + 1] = 0x00;
            break;
        case Sn_MR_IPRAW:
            *sr = SOCK_IPRAW;
            break;
        case Sn_MR_MACRAW:
            *sr = (sockNum == 0) ? SOCK_MACRAW : SOCK_CLOSED;
            break;
        default:
            *sr = SOCK_CLOSED;
            break;
        }
        // Reset RX state for the new socket (clear stale data from previous connection).
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0] = 0;
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0 + 1] = 0;
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RD0] = 0;
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RD0 + 1] = 0;
        celestiteCtrl->netRecvPending[sockNum] = false;
        // Discard any stale RECV result from previous connection on this socket.
        if (celestiteCtrl->netRecvReady && celestiteCtrl->netRecvSock == sockNum)
        {
            celestiteCtrl->netRecvReady = false;
        }
        // Queue ESP32 socket creation (fire-and-forget — local state already set).
        // Don't set netSockPending so that the next operation (CONNECT/LISTEN)
        // can properly track its response.
        celestiteQueueNetOp(MSG_NET_SOCKET, sockNum, Sn_CR_OPEN, proto, 0, 0, NULL, 0);
        break;
    }

    case Sn_CR_LISTEN:
        if (*sr == SOCK_INIT)
        {
            *sr = SOCK_LISTEN;
            uint16_t port = ((uint16_t)celestiteCtrl->w5100Mem[sockBase + Sn_PORT0] << 8) |
                            celestiteCtrl->w5100Mem[sockBase + Sn_PORT0 + 1];
            celestiteQueueNetOp(MSG_NET_SOCKET, sockNum, Sn_CR_LISTEN, mode, 0, port, NULL, 0);
            celestiteCtrl->netSockPending[sockNum] = true;
        }
        break;

    case Sn_CR_CONNECT:
        if (*sr == SOCK_INIT)
        {
            *sr = SOCK_SYNSENT;  // Intermediate state while connecting.
            // Extract destination IP and port from socket registers.
            uint32_t ip = (uint32_t)celestiteCtrl->w5100Mem[sockBase + Sn_DIPR0] |
                          ((uint32_t)celestiteCtrl->w5100Mem[sockBase + Sn_DIPR0 + 1] << 8) |
                          ((uint32_t)celestiteCtrl->w5100Mem[sockBase + Sn_DIPR0 + 2] << 16) |
                          ((uint32_t)celestiteCtrl->w5100Mem[sockBase + Sn_DIPR0 + 3] << 24);
            uint16_t port = ((uint16_t)celestiteCtrl->w5100Mem[sockBase + Sn_DPORT0] << 8) |
                            celestiteCtrl->w5100Mem[sockBase + Sn_DPORT0 + 1];
            celestiteQueueNetOp(MSG_NET_SOCKET, sockNum, Sn_CR_CONNECT, mode, ip, port, NULL, 0);
            celestiteCtrl->netSockPending[sockNum] = true;
        }
        break;

    case Sn_CR_DISCON:
        if (*sr == SOCK_ESTABLISHED || *sr == SOCK_CLOSE_WAIT)
        {
            celestiteQueueNetOp(MSG_NET_SOCKET, sockNum, Sn_CR_DISCON, 0, 0, 0, NULL, 0);
            *sr = SOCK_CLOSED;
            celestiteCtrl->w5100Mem[sockBase + Sn_IR] |= Sn_IR_DISCON;
            celestiteCtrl->netSockPending[sockNum] = true;
        }
        break;

    case Sn_CR_CLOSE:
        celestiteQueueNetOp(MSG_NET_SOCKET, sockNum, Sn_CR_CLOSE, 0, 0, 0, NULL, 0);
        *sr = SOCK_CLOSED;
        celestiteCtrl->netSockPending[sockNum] = false;
        celestiteCtrl->netRecvPending[sockNum] = false;
        // Discard any in-flight RECV result for this socket.
        // Without this, a stale RECV from a large TCP response (>2KB) survives
        // through CLOSE/OPEN and corrupts the next connection's RX buffer.
        if (celestiteCtrl->netRecvReady && celestiteCtrl->netRecvSock == sockNum)
        {
            celestiteCtrl->netRecvReady = false;
        }
        // Clear RSR so stale data doesn't affect the next OPEN on this socket.
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0] = 0;
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0 + 1] = 0;
        break;

    case Sn_CR_SEND:
    {
        // Extract data from the W5100 TX buffer ring and queue for sending.
        uint16_t txRd = ((uint16_t)celestiteCtrl->w5100Mem[sockBase + Sn_TX_RD0] << 8) |
                        celestiteCtrl->w5100Mem[sockBase + Sn_TX_RD0 + 1];
        uint16_t txWr = ((uint16_t)celestiteCtrl->w5100Mem[sockBase + Sn_TX_WR0] << 8) |
                        celestiteCtrl->w5100Mem[sockBase + Sn_TX_WR0 + 1];
        uint16_t sendLen = txWr - txRd;
        if (sendLen > 0 && sendLen <= IPCF_MAX_PAYLOAD)
        {
            // Default 2K per socket. Socket N TX base = 0x4000 + N*0x800.
            uint16_t txBase = W5100_TX_BASE + (sockNum * 0x0800);
            uint16_t txMask = 0x07FF;  // 2K mask.
            // Copy from ring buffer into a linear send buffer.
            // Use the Celestite receive buffer as scratch (it's not in use during send).
            for (uint16_t i = 0; i < sendLen; i++)
            {
                uint16_t addr = txBase + ((txRd + i) & txMask);
                celestiteCtrl->netRecvBuf[i] = celestiteCtrl->w5100Mem[addr];
            }
            celestiteQueueNetOp(MSG_NET_SEND, sockNum, 0, 0, 0, 0, celestiteCtrl->netRecvBuf, sendLen);
        }
        // Immediately report send success (data queued).
        celestiteCtrl->w5100Mem[sockBase + Sn_IR] |= Sn_IR_SEND_OK;
        celestiteCtrl->w5100Mem[sockBase + Sn_TX_RD0] = celestiteCtrl->w5100Mem[sockBase + Sn_TX_WR0];
        celestiteCtrl->w5100Mem[sockBase + Sn_TX_RD0 + 1] = celestiteCtrl->w5100Mem[sockBase + Sn_TX_WR0 + 1];
        break;
    }

    case Sn_CR_RECV:
        // Confirm read of received data — clear RX_RSR.
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0] = 0;
        celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0 + 1] = 0;
        break;

    default:
        break;
    }

    // Command register auto-clears after processing.
    celestiteCtrl->w5100Mem[sockBase + Sn_CR] = 0x00;
}

// ---------------------------------------------------------------------------
// W5100 software reset — clear all registers and buffers to defaults.
// ---------------------------------------------------------------------------
static void celestiteW5100Reset(void)
{
    if (celestiteCtrl == NULL || celestiteCtrl->w5100Mem == NULL)
        return;

    // Clear entire W5100 memory space.
    memset(celestiteCtrl->w5100Mem, 0, W5100_MEM_SIZE);

    // Set defaults per W5100 datasheet.
    celestiteCtrl->w5100Mem[W5100_MR] = W5100_MR_IND | W5100_MR_AI;  // IDM mode + auto-increment.
    celestiteCtrl->w5100Mem[W5100_RTR0] = 0x07;             // Default retry time = 200ms (0x07D0 × 100µs).
    celestiteCtrl->w5100Mem[W5100_RTR0 + 1] = 0xD0;
    celestiteCtrl->w5100Mem[W5100_RCR] = 0x08;              // Default retry count = 8.
    celestiteCtrl->w5100Mem[W5100_RMSR] = 0x55;             // 2K per socket (RX).
    celestiteCtrl->w5100Mem[W5100_TMSR] = 0x55;             // 2K per socket (TX).

    // All sockets start CLOSED with full TX free space (2KB default per socket).
    for (int s = 0; s < W5100_NUM_SOCKETS; s++)
    {
        uint16_t base = W5100_SOCK_BASE + (s * W5100_SOCK_SIZE);
        celestiteCtrl->w5100Mem[base + Sn_SR] = SOCK_CLOSED;
        celestiteCtrl->w5100Mem[base + Sn_TTL] = 0x80;      // Default TTL = 128.
        celestiteCtrl->w5100Mem[base + Sn_TX_FSR0] = 0x08;  // 2048 bytes free.
        celestiteCtrl->w5100Mem[base + Sn_TX_FSR0 + 1] = 0x00;
    }

    celestiteCtrl->idmAddr = 0;

    debugf("Celestite: W5100 reset\r\n");
}

// ---------------------------------------------------------------------------
// Initialisation
// ---------------------------------------------------------------------------
uint8_t Celestite_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    uint8_t result = 0;

    if (config->isPhysical)
        return (0);

    if (celestiteCtrl != NULL)
        return (0);

    celestiteCtrl = (t_Celestite *) calloc(1, sizeof(t_Celestite));
    if (!celestiteCtrl)
    {
        debugf("Celestite: Failed to allocate control structure\r\n");
        return (0);
    }

    // Allocate W5100 register + buffer memory (32KB).
    celestiteCtrl->w5100Mem = (uint8_t *) calloc(1, W5100_MEM_SIZE);
    if (celestiteCtrl->w5100Mem == NULL)
    {
        debugf("Celestite: Failed to allocate W5100 memory (%d bytes)\r\n", W5100_MEM_SIZE);
        free(celestiteCtrl);
        celestiteCtrl = NULL;
        return (0);
    }

    // Initialise W5100 to power-on defaults.
    celestiteW5100Reset();

    // Initialise board-level state.
    celestiteCtrl->intVector = 0;
    celestiteCtrl->intControl = 0;
    celestiteCtrl->intStatus = 0;
    celestiteCtrl->memoReg = 0;
    celestiteCtrl->ufmAddr = 0;
    celestiteCtrl->ufmWriteProtect = true;  // Protected at reset.
    celestiteCtrl->ufmBusy = false;
    celestiteCtrl->unlockState = UNLOCK_IDLE;
    celestiteCtrl->mz1r12Doubled = false;
    celestiteCtrl->romWriteUnprotected = false;
    memset(celestiteCtrl->ufm, 0xFF, CELESTITE_UFM_SIZE);

    // Initialise optional features to defaults.
    celestiteCtrl->mz1r12Ram = NULL;
    celestiteCtrl->mz1r12Size = 0;
    celestiteCtrl->mz1r12Addr = 0;
    celestiteCtrl->mz1r12FileName = NULL;
    celestiteCtrl->mz1r12WritePending = false;
    celestiteCtrl->mz1r12NextReqId = 1;
    celestiteCtrl->mz1r37Ram = NULL;
    celestiteCtrl->mz1r37AddrLatch = 0;
    celestiteCtrl->mz1r37FileName = NULL;
    celestiteCtrl->mz1r37SectorWritePending = false;
    celestiteCtrl->mz1r37NextReqId = 1;
    celestiteCtrl->mz1r37HasDirty = false;
    celestiteCtrl->mz1r37FlushPos = 0;
    memset(celestiteCtrl->mz1r37DirtyMap, 0, sizeof(celestiteCtrl->mz1r37DirtyMap));
    celestiteCtrl->netSrvIP[0] = 0;
    celestiteCtrl->netSrvIP[1] = 0;
    celestiteCtrl->netSrvIP[2] = 0;
    celestiteCtrl->netSrvIP[3] = 0;
    celestiteCtrl->netSrvPort = 6800;
    celestiteCtrl->cfgIndex = 0;

    // Parse params by key type — order and count don't matter.
    // "file" params: first = MZ-1R12 backing, second = MZ-1R37 backing.
    // "ip" param: NET file server address as "a.b.c.d" or "a.b.c.d:port".
    int fileIdx = 0;
    for (int p = 0; p < config->ifParamCount; p++)
    {
        if (config->ifParam[p].ip && config->ifParam[p].ip[0] != '\0')
        {
            unsigned int ip0, ip1, ip2, ip3, port;
            int matched = sscanf(config->ifParam[p].ip, "%u.%u.%u.%u:%u", &ip0, &ip1, &ip2, &ip3, &port);
            if (matched >= 4)
            {
                celestiteCtrl->netSrvIP[0] = (uint8_t) ip0;
                celestiteCtrl->netSrvIP[1] = (uint8_t) ip1;
                celestiteCtrl->netSrvIP[2] = (uint8_t) ip2;
                celestiteCtrl->netSrvIP[3] = (uint8_t) ip3;
                if (matched >= 5)
                    celestiteCtrl->netSrvPort = (uint16_t) port;
            }
            debugf("Celestite: NET server=%u.%u.%u.%u:%u\r\n",
                   celestiteCtrl->netSrvIP[0], celestiteCtrl->netSrvIP[1],
                   celestiteCtrl->netSrvIP[2], celestiteCtrl->netSrvIP[3],
                   celestiteCtrl->netSrvPort);
        }
        else if (config->ifParam[p].file && config->ifParam[p].file[0] != '\0')
        {
            if (fileIdx == 0)
            {
                // First file param: MZ-1R12 CMOS RAM (32KB, doubler to 64KB via unlock D1h+12h).
                // Initialise to 0xFF (empty battery-backed SRAM state). calloc zeros
                // would cause the MZ-1500 IPL to think a valid extended ROM is present
                // at offset 0x8000 (it checks for non-zero at that address to skip).
                celestiteCtrl->mz1r12Ram = (uint8_t *) malloc(CELESTITE_R12_DBL);
                if (celestiteCtrl->mz1r12Ram)
                    memset(celestiteCtrl->mz1r12Ram, 0xFF, CELESTITE_R12_DBL);
                celestiteCtrl->mz1r12Size = CELESTITE_R12_SIZE;
                if (celestiteCtrl->mz1r12Ram)
                {
                    celestiteCtrl->mz1r12FileName = strdup(config->ifParam[p].file);
                    debugf("Celestite: MZ-1R12 32KB enabled, file=%s\r\n", celestiteCtrl->mz1r12FileName);

                    t_CoreMsg msg;
                    memset(&msg, 0, sizeof(msg));
                    msg.type = MSG_LOAD_RAMFILE;
                    msg.context = celestiteCtrl;
                    msg.requestId = 0xFC;
                    strncpy(msg.fileOp.filename, celestiteCtrl->mz1r12FileName, MAX_IC_FILENAME_LEN - 1);
                    msg.fileOp.buffer = celestiteCtrl->mz1r12Ram;
                    msg.fileOp.size = CELESTITE_R12_SIZE;
                    queue_try_add(&cpu->requestQueue, &msg);
                }
            }
            else if (fileIdx == 1)
            {
                // Second file param: MZ-1R37 EMM (640KB).
                celestiteCtrl->mz1r37Ram = (uint8_t *) calloc(1, CELESTITE_R37_SIZE);
                if (celestiteCtrl->mz1r37Ram)
                {
                    celestiteCtrl->mz1r37FileName = strdup(config->ifParam[p].file);
                    debugf("Celestite: MZ-1R37 640KB enabled, file=%s\r\n", celestiteCtrl->mz1r37FileName);

                    t_CoreMsg msg;
                    memset(&msg, 0, sizeof(msg));
                    msg.type = MSG_LOAD_RAMFILE;
                    msg.context = celestiteCtrl;
                    msg.requestId = 0xFD;
                    strncpy(msg.fileOp.filename, celestiteCtrl->mz1r37FileName, MAX_IC_FILENAME_LEN - 1);
                    msg.fileOp.buffer = celestiteCtrl->mz1r37Ram;
                    msg.fileOp.size = CELESTITE_R37_SIZE;
                    queue_try_add(&cpu->requestQueue, &msg);
                }
            }
            fileIdx++;
        }
    }

    // Network state (Phase 2).
    celestiteCtrl->requestQueue = &cpu->requestQueue;
    celestiteCtrl->responseQueue = &cpu->responseQueue;
    celestiteCtrl->netActive = false;
    celestiteCtrl->netResultReady = false;
    celestiteCtrl->netRecvReady = false;
    celestiteCtrl->netCfgReady = false;
    celestiteCtrl->netCfgPending = false;
    celestiteCtrl->netCfgDone = false;
    celestiteCtrl->pollCounter = 0;
    for (int s = 0; s < W5100_NUM_SOCKETS; s++)
    {
        celestiteCtrl->netSockPending[s] = false;
        celestiteCtrl->netRecvPending[s] = false;
    }

    // Queue a NET_CFG request to get ESP32's WiFi config (IP, gateway, subnet, MAC).
    // This will be processed by Core 0 and the response picked up in PollCB.
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = MSG_NET_CFG;
        msg.context = celestiteCtrl;
        msg.requestId = 0xFF;  // Sentinel for NET_CFG.
        msg.fileOp.buffer = celestiteCtrl->w5100Mem;  // Buffer for config data.
        msg.fileOp.size = 18;
        if (queue_try_add(&cpu->requestQueue, &msg))
        {
            celestiteCtrl->netCfgPending = true;
            celestiteCtrl->netActive = true;
        }
        debugf("Celestite: Queued NET_CFG request\r\n");
    }

    // Determine the network-block I/O base. Defaults to 0x60 (authentic Celestite); an optional ioMap
    // entry in the config relocates the 16-port host register block to any base (dstAddr) for a custom
    // board. The integrated MZ-1R12 / MZ-1R37 emulation stays on its own standard ports (F8-FA / AC-AD).
    celestiteCtrl->ioBase = CELESTITE_DEFAULT_BASE;
    for (int remapIdx = 0; remapIdx < config->ioMapCount; remapIdx++)
    {
        celestiteCtrl->ioBase = (uint8_t) config->ioMap[remapIdx].dstAddr;
    }

    // Install I/O handlers. The main W5100-style register block is relative to base (default 0x60-0x6F).
    uint8_t base = celestiteCtrl->ioBase;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;
        uint8_t off  = (uint8_t)(port - base);  // Offset within the 16-port block (only 0x00-0x0F match below).
        switch (off)
        {
        case 0x00:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_MR;
            break;
        case 0x01:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_AR0;
            break;
        case 0x02:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_AR1;
            break;
        case 0x03:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_DR;
            break;
        case 0x04:
        case 0x05:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_Int;
            break;
        case 0x06:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_Memo;
            break;
        case 0x07:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_Ping;
            break;
        case 0x08:
        case 0x09:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_UFM;
            break;
        case 0x0A:
        case 0x0B:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_Cfg;
            break;
        case 0x0F:
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_Unlock;
            break;
        }

        // Integrated MZ-1R12 CMOS RAM (ports F8h-FAh) and MZ-1R37 EMM (ports ACh-ADh) — these emulate
        // those specific cards, so they stay on their authentic fixed ports regardless of relocation.
        if ((port == 0xF8 || port == 0xF9 || port == 0xFA) && celestiteCtrl->mz1r12Ram)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_R12;
        if (port == 0xAC && celestiteCtrl->mz1r37Ram)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_R37Latch;
        if (port == 0xAD && celestiteCtrl->mz1r37Ram)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) Celestite_IO_R37Data;
    }

    debugf("Celestite: Initialised (W5100 IDM, UFM, unlock)\r\n");
    result = 1;
    return (result);
}

// Reset handler.
uint8_t Celestite_Reset(t_Z80CPU *cpu)
{
    (void)cpu;

    if (celestiteCtrl)
    {
        celestiteW5100Reset();
        celestiteCtrl->intVector = 0;
        celestiteCtrl->intControl = 0;
        celestiteCtrl->intStatus = 0;
        celestiteCtrl->memoReg = 0;
        celestiteCtrl->unlockState = UNLOCK_IDLE;
        celestiteCtrl->romWriteUnprotected = false;
        celestiteCtrl->ufmWriteProtect = true;
        // MZ-1R12: reset address pointer but preserve RAM contents (battery-backed).
        celestiteCtrl->mz1r12Addr = 0;
        // MZ-1R12 doubling reverts to 32KB on reset (per I/O map spec).
        if (celestiteCtrl->mz1r12Doubled && celestiteCtrl->mz1r12Ram)
        {
            celestiteCtrl->mz1r12Size = CELESTITE_R12_SIZE;
            celestiteCtrl->mz1r12Doubled = false;
        }
        // MZ-1R37: reset latch but preserve RAM contents.
        celestiteCtrl->mz1r37AddrLatch = 0;
    }

    return (0);
}

// Poll handler — Phase 2: process inter-core network responses and periodic recv polling.
// HOTPATH CRITICAL: when no network ops are active, this must exit in a single branch test.
uint8_t __func_in_RAM(Celestite_PollCB)(t_Z80CPU *cpu)
{
    (void)cpu;

    // Fast-path: skip everything if no network activity is pending.
    if (!celestiteCtrl || !celestiteCtrl->netActive)
        return (0);

    // Check for direct shared result from Core 0 (socket operations).
    // This bypasses the responseQueue which has context-matching issues with shared queues.
    if (celestiteCtrl->netResultReady)
    {
        __dmb();  // Ensure we read fields written before the flag.
        uint8_t sockNum = celestiteCtrl->netResultSock;
        uint8_t op = celestiteCtrl->netResultOp;
        uint8_t status = celestiteCtrl->netResultStatus;
        bool ok = celestiteCtrl->netResultSuccess;
        celestiteCtrl->netResultReady = false;

        if (sockNum < W5100_NUM_SOCKETS && celestiteCtrl->netSockPending[sockNum])
        {
            // Only process CONNECT/LISTEN results (op=4 or op=2).
            if (op == Sn_CR_CONNECT || op == Sn_CR_LISTEN)
            {
                celestiteCtrl->netSockPending[sockNum] = false;
                uint16_t sockBase = W5100_SOCK_BASE + (sockNum * W5100_SOCK_SIZE);
                if (ok && status != 0)
                {
                    celestiteCtrl->w5100Mem[sockBase + Sn_SR] = status;
                    if (status == SOCK_ESTABLISHED)
                    {
                        celestiteCtrl->w5100Mem[sockBase + Sn_IR] |= Sn_IR_CON;
                        celestiteCtrl->w5100Mem[sockBase + Sn_TX_FSR0] = 0x08;
                        celestiteCtrl->w5100Mem[sockBase + Sn_TX_FSR0 + 1] = 0x00;
                    }
                    debugf("Celestite: sock%d op=%d -> status=0x%02x\r\n", sockNum, op, status);
                }
                else
                {
                    celestiteCtrl->w5100Mem[sockBase + Sn_SR] = SOCK_CLOSED;
                    celestiteCtrl->w5100Mem[sockBase + Sn_IR] |= Sn_IR_TIMEOUT;
                }
            }
        }
    }

    // Ping results use the memoReg which is already written by PollCB's ping response handling.
    // NET_CFG and socket results are now handled inline in the IDM read handler.

    // Clear MZ-1R12 write-pending flag periodically (~6s at 3.5MHz) so the next
    // batch of writes can queue a new scheduled write. The coalesce timeout on
    // Core 0 (2s) will have completed by then.
    celestiteCtrl->pollCounter++;
    if ((celestiteCtrl->pollCounter & 0x1FFFFF) == 0)
    {
        celestiteCtrl->mz1r12WritePending = false;
    }

    // MZ-1R37 incremental dirty page flush: after writes quiesce (2s), flush
    // one 512-byte page per poll cycle via MSG_WRITE_SECTOR.
    if (celestiteCtrl->mz1r37HasDirty && celestiteCtrl->mz1r37Ram)
    {
        // Process any pending sector write response.
        if (celestiteCtrl->mz1r37SectorWritePending)
        {
            t_CoreMsg msg;
            while (queue_try_remove(celestiteCtrl->responseQueue, &msg))
            {
                if (msg.context != celestiteCtrl || msg.type != MSG_WRITE_COMPLETE ||
                    msg.requestId != celestiteCtrl->mz1r37WriteId)
                {
                    queue_try_add(celestiteCtrl->responseQueue, &msg);
                    break;
                }
                celestiteCtrl->mz1r37SectorWritePending = false;
            }
        }

        int64_t elapsed = absolute_time_diff_us(celestiteCtrl->mz1r37LastWrite, get_absolute_time());
        if (elapsed >= 2000000 && !celestiteCtrl->mz1r37SectorWritePending)
        {
            // Scan for next dirty page.
            int pageCount = CELESTITE_R37_SIZE / 512;
            bool found = false;
            for (int i = 0; i < pageCount; i++)
            {
                int page = (celestiteCtrl->mz1r37FlushPos + i) % pageCount;
                if (celestiteCtrl->mz1r37DirtyMap[page >> 3] & (1u << (page & 7)))
                {
                    uint32_t offset = page * 512;
                    t_CoreMsg msg;
                    memset(&msg, 0, sizeof(msg));
                    msg.type = MSG_WRITE_SECTOR;
                    msg.context = celestiteCtrl;
                    msg.requestId = celestiteCtrl->mz1r37NextReqId++;
                    strncpy(msg.sectorOp.filename, celestiteCtrl->mz1r37FileName, MAX_IC_FILENAME_LEN - 1);
                    msg.sectorOp.offset = offset;
                    msg.sectorOp.size = 512;
                    msg.sectorOp.buffer = celestiteCtrl->mz1r37Ram + offset;
                    if (queue_try_add(celestiteCtrl->requestQueue, &msg))
                    {
                        celestiteCtrl->mz1r37WriteId = msg.requestId;
                        celestiteCtrl->mz1r37SectorWritePending = true;
                        celestiteCtrl->mz1r37DirtyMap[page >> 3] &= ~(1u << (page & 7));
                        celestiteCtrl->mz1r37FlushPos = (page + 1) % pageCount;
                    }
                    found = true;
                    break;
                }
            }
            if (!found)
            {
                celestiteCtrl->mz1r37HasDirty = false;
                celestiteCtrl->mz1r37FlushPos = 0;
            }
        }
    }

    // Periodic recv polling: throttled, only when established sockets exist.
    if ((celestiteCtrl->pollCounter & 0xFFF) == 0)
    {
        for (int s = 0; s < W5100_NUM_SOCKETS; s++)
        {
            uint16_t sockBase = W5100_SOCK_BASE + (s * W5100_SOCK_SIZE);
            uint8_t sr = celestiteCtrl->w5100Mem[sockBase + Sn_SR];
            uint16_t rsr = ((uint16_t)celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0] << 8) |
                            celestiteCtrl->w5100Mem[sockBase + Sn_RX_RSR0 + 1];
            if ((sr == SOCK_ESTABLISHED || sr == SOCK_UDP) && rsr == 0 && !celestiteCtrl->netRecvPending[s])
            {
                celestiteQueueNetOp(MSG_NET_RECV, (uint8_t)s, 0, 0, 0, 0, celestiteCtrl->netRecvBuf, sizeof(celestiteCtrl->netRecvBuf));
                celestiteCtrl->netRecvPending[s] = true;
            }
        }
    }

    // Re-evaluate netActive: clear if nothing is pending.
    bool anyActive = celestiteCtrl->netCfgPending;
    for (int s = 0; s < W5100_NUM_SOCKETS && !anyActive; s++)
    {
        uint8_t sr = celestiteCtrl->w5100Mem[W5100_SOCK_BASE + (s * W5100_SOCK_SIZE) + Sn_SR];
        anyActive = celestiteCtrl->netSockPending[s] || celestiteCtrl->netRecvPending[s] ||
                    sr == SOCK_ESTABLISHED || sr == SOCK_UDP || sr == SOCK_LISTEN ||
                    sr == SOCK_SYNSENT;
    }
    celestiteCtrl->netActive = anyActive;

    return (0);
}

// Task processor.
uint8_t Celestite_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void)cpu;
    (void)param;

    switch (task)
    {
    default:
        break;
    }
    return (0);
}

// ---------------------------------------------------------------------------
// Port 67h — Celestite-specific: Ping trigger / RTT result.
// Write: triggers ICMP ping to W5100 GAR (gateway IP). Data byte ignored.
// Read: returns last ping RTT in ms (0xFF = timeout or not yet complete).
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_Ping)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;
    (void)data;

    if (celestiteCtrl == NULL)
        return 0xFF;

    if (read)
    {
        // Return last ping RTT (stored in memoReg by PollCB).
        return celestiteCtrl->memoReg;
    }

    // Write: trigger a ping to the gateway IP.
    uint32_t gwIp = (uint32_t)celestiteCtrl->w5100Mem[W5100_GAR0] |
                    ((uint32_t)celestiteCtrl->w5100Mem[W5100_GAR0 + 1] << 8) |
                    ((uint32_t)celestiteCtrl->w5100Mem[W5100_GAR0 + 2] << 16) |
                    ((uint32_t)celestiteCtrl->w5100Mem[W5100_GAR0 + 3] << 24);
    if (gwIp != 0)
    {
        celestiteCtrl->memoReg = 0xFF;  // Mark as pending.
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = MSG_NET_PING;
        msg.context = celestiteCtrl;
        msg.requestId = 0xFE;  // Ping sentinel.
        msg.netOp.ipAddr = gwIp;
        if (queue_try_add(celestiteCtrl->requestQueue, &msg))
            celestiteCtrl->netActive = true;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Port 60h — W5100 Mode Register (write only from Z80 side).
// Writing 0x80 triggers software reset. AI bit controls auto-increment.
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_MR)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;

    if (celestiteCtrl == NULL)
        return 0;

    if (data & W5100_MR_RST)
    {
        // Software reset — clears all registers, RST bit auto-clears.
        celestiteW5100Reset();
    }
    else
    {
        celestiteCtrl->w5100Mem[W5100_MR] = data | W5100_MR_IND;  // IND always set in IDM mode.
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Port 61h — IDM Address Register 0 (high byte, write only).
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_AR0)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;

    if (celestiteCtrl)
        celestiteCtrl->idmAddr = (celestiteCtrl->idmAddr & 0x00FF) | ((uint16_t)data << 8);

    return 0;
}

// ---------------------------------------------------------------------------
// Port 62h — IDM Address Register 1 (low byte, write only).
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_AR1)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;

    if (celestiteCtrl)
        celestiteCtrl->idmAddr = (celestiteCtrl->idmAddr & 0xFF00) | data;

    return 0;
}

// ---------------------------------------------------------------------------
// Port 63h — IDM Data Register (read/write with auto-increment).
// Reads/writes the W5100 internal address space at the current IDM address.
// If AI bit is set in MR, the address auto-increments after each access.
// Writes to Sn_CR trigger socket command processing.
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_DR)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (celestiteCtrl == NULL || celestiteCtrl->w5100Mem == NULL)
        return 0xFF;

    uint16_t a = celestiteCtrl->idmAddr;
    uint8_t result = 0xFF;

    if (a < W5100_MEM_SIZE)
    {
        if (read)
        {
            // Before returning any W5100 register, check for pending results from Core 0.
            // This is the key mechanism: the Z80 polls registers in loops via IDM reads,
            // and we check for Core 0 results inline — no PollCB timing dependency.

            // Check for NET_CFG result (populate IP/GW/Subnet/MAC in W5100 registers).
            if (celestiteCtrl->netCfgReady)
            {
                __dmb();
                celestiteCtrl->netCfgReady = false;
                celestiteCtrl->netCfgPending = false;
                if (celestiteCtrl->netCfgSuccess)
                {
                    memcpy(&celestiteCtrl->w5100Mem[W5100_SIPR0], celestiteCtrl->netCfgData, 4);
                    memcpy(&celestiteCtrl->w5100Mem[W5100_GAR0], celestiteCtrl->netCfgData + 4, 4);
                    memcpy(&celestiteCtrl->w5100Mem[W5100_SUBR0], celestiteCtrl->netCfgData + 8, 4);
                    memcpy(&celestiteCtrl->w5100Mem[W5100_SHAR0], celestiteCtrl->netCfgData + 12, 6);
                    celestiteCtrl->netCfgDone = true;
                    debugf("Celestite: NET_CFG IP=%d.%d.%d.%d GW=%d.%d.%d.%d\r\n",
                           celestiteCtrl->w5100Mem[W5100_SIPR0], celestiteCtrl->w5100Mem[W5100_SIPR0 + 1],
                           celestiteCtrl->w5100Mem[W5100_SIPR0 + 2], celestiteCtrl->w5100Mem[W5100_SIPR0 + 3],
                           celestiteCtrl->w5100Mem[W5100_GAR0], celestiteCtrl->w5100Mem[W5100_GAR0 + 1],
                           celestiteCtrl->w5100Mem[W5100_GAR0 + 2], celestiteCtrl->w5100Mem[W5100_GAR0 + 3]);
                }
            }

            // Check for recv data ready (copy into RX buffer, update RX_RSR).
            if (celestiteCtrl->netRecvReady)
            {
                __dmb();
                uint8_t rsn = celestiteCtrl->netRecvSock;
                uint32_t rlen = celestiteCtrl->netRecvLen;
                uint8_t rsr = celestiteCtrl->w5100Mem[rsn < W5100_NUM_SOCKETS ?
                              W5100_SOCK_BASE + (rsn * W5100_SOCK_SIZE) + Sn_SR : 0];

                // Only process if socket is valid and still connected.
                // Discard RECV results for closed sockets (ghost data from old connection).
                if (rsn >= W5100_NUM_SOCKETS || rsr == SOCK_CLOSED)
                {
                    celestiteCtrl->netRecvReady = false;
                    if (rsn < W5100_NUM_SOCKETS)
                        celestiteCtrl->netRecvPending[rsn] = false;
                }
                // Only copy data when the RX buffer is empty (RSR == 0).
                // If RSR > 0, leave netRecvReady=true so data is copied on the
                // next DR read after the Z80 has consumed the current buffer.
                else if (rsn < W5100_NUM_SOCKETS)
                {
                    uint16_t sb = W5100_SOCK_BASE + (rsn * W5100_SOCK_SIZE);
                    uint16_t curRsr = ((uint16_t)celestiteCtrl->w5100Mem[sb + Sn_RX_RSR0] << 8) |
                                      celestiteCtrl->w5100Mem[sb + Sn_RX_RSR0 + 1];

                    if (curRsr == 0 || rlen == 0)
                    {
                        // Buffer empty or empty RECV result — safe to process.
                        celestiteCtrl->netRecvReady = false;
                        celestiteCtrl->netRecvPending[rsn] = false;

                        if (rlen > 0)
                        {
                            uint16_t rxBase = W5100_RX_BASE + (rsn * 0x0800);
                            uint16_t rxMask = 0x07FF;
                            uint16_t rxRd = ((uint16_t)celestiteCtrl->w5100Mem[sb + Sn_RX_RD0] << 8) |
                                            celestiteCtrl->w5100Mem[sb + Sn_RX_RD0 + 1];
                            uint16_t copyLen = (rlen > 0x0800) ? 0x0800 : (uint16_t)rlen;
                            for (uint16_t i = 0; i < copyLen; i++)
                            {
                                uint16_t rxAddr = rxBase + ((rxRd + i) & rxMask);
                                celestiteCtrl->w5100Mem[rxAddr] = celestiteCtrl->netRecvBuf[i];
                            }
                            celestiteCtrl->w5100Mem[sb + Sn_RX_RSR0] = (uint8_t)(copyLen >> 8);
                            celestiteCtrl->w5100Mem[sb + Sn_RX_RSR0 + 1] = (uint8_t)(copyLen & 0xFF);
                            celestiteCtrl->w5100Mem[sb + Sn_IR] |= Sn_IR_RECV;
                        }
                    }
                    // else: RSR > 0 and rlen > 0 — leave netRecvReady=true,
                    // data will be copied when RSR reaches 0 (after CMD_RECV).
                }
            }

            // Check for socket operation result (CONNECT/LISTEN).
            if (celestiteCtrl->netResultReady)
            {
                __dmb();
                uint8_t sn = celestiteCtrl->netResultSock;
                uint8_t op = celestiteCtrl->netResultOp;
                uint8_t st = celestiteCtrl->netResultStatus;
                bool ok = celestiteCtrl->netResultSuccess;
                celestiteCtrl->netResultReady = false;

                if (sn < W5100_NUM_SOCKETS && (op == Sn_CR_CONNECT || op == Sn_CR_LISTEN))
                {
                    uint16_t sb = W5100_SOCK_BASE + (sn * W5100_SOCK_SIZE);
                    if (ok && st != 0)
                    {
                        celestiteCtrl->w5100Mem[sb + Sn_SR] = st;
                        if (st == SOCK_ESTABLISHED)
                        {
                            celestiteCtrl->w5100Mem[sb + Sn_IR] |= Sn_IR_CON;
                            celestiteCtrl->w5100Mem[sb + Sn_TX_FSR0] = 0x08;
                            celestiteCtrl->w5100Mem[sb + Sn_TX_FSR0 + 1] = 0x00;
                        }
                    }
                    else
                    {
                        celestiteCtrl->w5100Mem[sb + Sn_SR] = SOCK_CLOSED;
                        celestiteCtrl->w5100Mem[sb + Sn_IR] |= Sn_IR_TIMEOUT;
                    }
                    celestiteCtrl->netSockPending[sn] = false;
                }
            }

            // Trigger recv poll when Z80 reads RX_RSR and socket is connected with no data.
            // This replaces the unreliable PollCB periodic mechanism.
            if (a >= W5100_SOCK_BASE && a < (W5100_SOCK_BASE + W5100_NUM_SOCKETS * W5100_SOCK_SIZE))
            {
                uint8_t sn2 = (uint8_t)((a - W5100_SOCK_BASE) / W5100_SOCK_SIZE);
                uint8_t off2 = (uint8_t)((a - W5100_SOCK_BASE) % W5100_SOCK_SIZE);
                if (off2 == Sn_RX_RSR0)  // Reading RX_RSR high byte.
                {
                    uint16_t sb2 = W5100_SOCK_BASE + (sn2 * W5100_SOCK_SIZE);
                    uint8_t sr2 = celestiteCtrl->w5100Mem[sb2 + Sn_SR];
                    uint16_t rsr2 = ((uint16_t)celestiteCtrl->w5100Mem[sb2 + Sn_RX_RSR0] << 8) |
                                    celestiteCtrl->w5100Mem[sb2 + Sn_RX_RSR0 + 1];
                    if ((sr2 == SOCK_ESTABLISHED || sr2 == SOCK_UDP) && rsr2 == 0 &&
                        !celestiteCtrl->netRecvPending[sn2])
                    {
                        celestiteQueueNetOp(MSG_NET_RECV, sn2, 0, 0, 0, 0,
                                            celestiteCtrl->netRecvBuf, sizeof(celestiteCtrl->netRecvBuf));
                        celestiteCtrl->netRecvPending[sn2] = true;
                    }
                }
            }

            result = celestiteCtrl->w5100Mem[a];
        }
        else
        {
            celestiteCtrl->w5100Mem[a] = data;

            // Check if this write targets a socket command register.
            if (a >= W5100_SOCK_BASE && a < (W5100_SOCK_BASE + W5100_NUM_SOCKETS * W5100_SOCK_SIZE))
            {
                uint8_t sockNum = (uint8_t)((a - W5100_SOCK_BASE) / W5100_SOCK_SIZE);
                uint8_t offset = (uint8_t)((a - W5100_SOCK_BASE) % W5100_SOCK_SIZE);
                if (offset == Sn_CR && data != 0)
                {
                    celestiteProcessSocketCmd(sockNum);
                }
                // Writing 1s to Sn_IR clears those interrupt bits.
                if (offset == Sn_IR)
                {
                    celestiteCtrl->w5100Mem[a] &= ~data;
                }
            }

            result = 0;
        }
    }

    // Auto-increment if AI bit is set in MR.
    if (celestiteCtrl->w5100Mem[W5100_MR] & W5100_MR_AI)
    {
        celestiteCtrl->idmAddr++;
    }

    return result;
}

// ---------------------------------------------------------------------------
// Ports 64h/65h — Interrupt vector and control/status.
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_Int)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    uint8_t port = (uint8_t)addr & 0xFF;

    if (celestiteCtrl == NULL)
        return 0xFF;

    if (port == (uint8_t)(celestiteCtrl->ioBase + 0x04))
    {
        // Interrupt vector register (R/W).
        if (read)
            return celestiteCtrl->intVector;
        celestiteCtrl->intVector = data;
        return 0;
    }

    // Port 0x65.
    if (read)
    {
        // Interrupt status: bit 7=input, bit 6=ack, bit 0=enable state.
        return celestiteCtrl->intStatus;
    }

    // Interrupt control: bit 0 = ENABLE (0=prohibit, 1=allow).
    celestiteCtrl->intControl = data;
    // Mirror enable bit into status.
    celestiteCtrl->intStatus = (celestiteCtrl->intStatus & 0xFE) | (data & 0x01);
    return 0;
}

// ---------------------------------------------------------------------------
// Port 66h — Memo register (general-purpose latch, R/W).
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_Memo)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (celestiteCtrl == NULL)
        return 0xFF;

    if (read)
        return celestiteCtrl->memoReg;

    celestiteCtrl->memoReg = data;
    return 0;
}

// ---------------------------------------------------------------------------
// Ports 68h/69h — UFM (User Flash Memory).
// 68h write: set UFM address.
// 68h read: UFM status (bit 7=WP, bit 1=READY, bit 0=BUSY).
// 69h read: UFM data at current address.
// 69h write: UFM data at current address (if not write-protected).
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_UFM)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    uint8_t port = (uint8_t)addr & 0xFF;

    if (celestiteCtrl == NULL)
        return 0xFF;

    if (port == (uint8_t)(celestiteCtrl->ioBase + 0x08))
    {
        if (read)
        {
            // UFM status.
            uint8_t status = 0;
            if (!celestiteCtrl->ufmWriteProtect)
                status |= 0x80;   // WP=1: writable.
            status |= 0x02;       // READY=1: data valid.
            // BUSY=0: not busy.
            return status;
        }
        // Write: set UFM address.
        celestiteCtrl->ufmAddr = data;
        return 0;
    }

    // Port 0x69 — UFM data.
    if (read)
    {
        return celestiteCtrl->ufm[celestiteCtrl->ufmAddr];
    }

    // Write (only if not write-protected).
    if (!celestiteCtrl->ufmWriteProtect)
    {
        celestiteCtrl->ufm[celestiteCtrl->ufmAddr] = data;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Ports 6Ah/6Bh — Configuration registers (index/data pair).
// Write index to 6Ah, read value from 6Bh. Extensible for future config items.
//   Index 0-3: NET file server IP address bytes [0..3].
//   Index 4:   NET file server port high byte.
//   Index 5:   NET file server port low byte.
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_Cfg)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    uint8_t port = addr & 0xFF;

    if (celestiteCtrl == NULL)
        return 0xFF;

    if (port == (uint8_t)(celestiteCtrl->ioBase + 0x0A))
    {
        // Index register (write only).
        if (!read)
            celestiteCtrl->cfgIndex = data;
        return 0xFF;
    }

    // Port 0x6B — data register (read only).
    if (read)
    {
        switch (celestiteCtrl->cfgIndex)
        {
        case 0: return celestiteCtrl->netSrvIP[0];
        case 1: return celestiteCtrl->netSrvIP[1];
        case 2: return celestiteCtrl->netSrvIP[2];
        case 3: return celestiteCtrl->netSrvIP[3];
        case 4: return (uint8_t)(celestiteCtrl->netSrvPort >> 8);
        case 5: return (uint8_t)(celestiteCtrl->netSrvPort & 0xFF);
        default: return 0xFF;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Port 6Fh — Unlock register (write only, two-byte sequence: D1h then keyword).
// Keywords: 12h=double MZ-1R12, 37h=enable EMM, 05h=unprotect ROM,
//           57h=erase UFM, 0Fh=invert UFM write-protect.
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_Unlock)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return 0xFF;

    if (celestiteCtrl == NULL)
        return 0;

    switch (celestiteCtrl->unlockState)
    {
    case UNLOCK_IDLE:
        if (data == 0xD1)
            celestiteCtrl->unlockState = UNLOCK_WAIT_KEYWORD;
        break;

    case UNLOCK_WAIT_KEYWORD:
        celestiteCtrl->unlockState = UNLOCK_IDLE;
        switch (data)
        {
        case 0x12:  // Double MZ-1R12 to 64KB.
            if (!celestiteCtrl->mz1r12Doubled && celestiteCtrl->mz1r12Ram)
            {
                // Buffer was pre-allocated at 64KB — just change the active size.
                celestiteCtrl->mz1r12Size = CELESTITE_R12_DBL;
                celestiteCtrl->mz1r12Doubled = true;
                debugf("Celestite: Unlock 12h — MZ-1R12 doubled to 64KB\r\n");
            }
            break;
        case 0x37:  // Enable EMM for MZ-2500 (EMM already active on Celestite).
            debugf("Celestite: Unlock 37h — EMM already active\r\n");
            break;
        case 0x05:  // Remove ROM write-protect.
            celestiteCtrl->romWriteUnprotected = true;
            debugf("Celestite: Unlock 05h — ROM write-protect removed\r\n");
            break;
        case 0x57:  // Erase entire UFM.
            memset(celestiteCtrl->ufm, 0xFF, CELESTITE_UFM_SIZE);
            debugf("Celestite: Unlock 57h — UFM erased\r\n");
            break;
        case 0x0F:  // Invert UFM write-protect.
            celestiteCtrl->ufmWriteProtect = !celestiteCtrl->ufmWriteProtect;
            debugf("Celestite: Unlock 0Fh — UFM WP=%s\r\n",
                   celestiteCtrl->ufmWriteProtect ? "protected" : "writable");
            break;
        default:
            debugf("Celestite: Unlock unknown keyword 0x%02X\r\n", data);
            break;
        }
        break;
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Ports F8h/F9h/FAh — Integrated MZ-1R12 CMOS Battery Backed RAM (32/64KB).
// F8h (W): Set high byte of address. (R): Reset address to 0.
// F9h (W): Set low byte of address. (R): Read data at addr, auto-increment.
// FAh (W): Write data at addr, auto-increment.
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_R12)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    uint8_t port = (uint8_t)addr & 0xFF;

    if (celestiteCtrl == NULL || celestiteCtrl->mz1r12Ram == NULL)
        return 0xFF;

    switch (port)
    {
    case 0xF8:
        if (read)
        {
            celestiteCtrl->mz1r12Addr = 0;
        }
        else
        {
            celestiteCtrl->mz1r12Addr = (uint16_t)((celestiteCtrl->mz1r12Addr & 0x00FF) | ((uint16_t)data << 8));
        }
        return 0;

    case 0xF9:
        if (read)
        {
            uint8_t result = 0xFF;
            if (celestiteCtrl->mz1r12Addr < celestiteCtrl->mz1r12Size)
                result = celestiteCtrl->mz1r12Ram[celestiteCtrl->mz1r12Addr];
            celestiteCtrl->mz1r12Addr++;
            return result;
        }
        else
        {
            celestiteCtrl->mz1r12Addr = (uint16_t)((celestiteCtrl->mz1r12Addr & 0xFF00) | data);
        }
        return 0;

    case 0xFA:
        if (!read)
        {
            if (celestiteCtrl->mz1r12Addr < celestiteCtrl->mz1r12Size)
            {
                celestiteCtrl->mz1r12Ram[celestiteCtrl->mz1r12Addr] = data;

                // Schedule SD card write (coalesced). Only queue one message
                // per coalesce window — the 2s timeout ensures the final state
                // is written. Without this guard, every byte write floods the
                // inter-core queue and starves other operations.
                if (celestiteCtrl->mz1r12FileName && celestiteCtrl->requestQueue && !celestiteCtrl->mz1r12WritePending)
                {
                    t_CoreMsg msg;
                    memset(&msg, 0, sizeof(msg));
                    msg.type = MSG_WRITE_FILE_SCHEDULED;
                    msg.context = celestiteCtrl;
                    msg.requestId = celestiteCtrl->mz1r12NextReqId++;
                    strncpy(msg.fileOp.filename, celestiteCtrl->mz1r12FileName, MAX_IC_FILENAME_LEN - 1);
                    msg.fileOp.timeout = 2000;  // 2 second coalesce window.
                    msg.fileOp.buffer = celestiteCtrl->mz1r12Ram;
                    msg.fileOp.size = celestiteCtrl->mz1r12Size;
                    if (queue_try_add(celestiteCtrl->requestQueue, &msg))
                        celestiteCtrl->mz1r12WritePending = true;
                }
            }
            celestiteCtrl->mz1r12Addr++;
        }
        return 0;
    }

    return 0xFF;
}

// ---------------------------------------------------------------------------
// Port ACh — Integrated MZ-1R37 EMM: Address latch (write only).
// Via OUT (C),A: B register = addr[19:16], A register = addr[15:8].
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_R37Latch)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;

    if (read)
        return 0xFF;

    if (celestiteCtrl)
    {
        uint8_t addrHi = (uint8_t)((addr >> 8) & 0x0F);
        celestiteCtrl->mz1r37AddrLatch = ((uint32_t)addrHi << 16) | ((uint32_t)data << 8);
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Port ADh — Integrated MZ-1R37 EMM: Data read/write (no auto-increment).
// Via OUT (C),A or IN A,(C): B register = addr[7:0].
// Full address = latch[19:8] | B_register[7:0].
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(Celestite_IO_R37Data)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;

    if (celestiteCtrl == NULL || celestiteCtrl->mz1r37Ram == NULL)
        return 0xFF;

    uint32_t fullAddr = (celestiteCtrl->mz1r37AddrLatch & 0xFFF00) | (uint32_t)((addr >> 8) & 0xFF);

    if (read)
    {
        return (fullAddr < CELESTITE_R37_SIZE) ? celestiteCtrl->mz1r37Ram[fullAddr] : 0xFF;
    }
    else
    {
        if (fullAddr < CELESTITE_R37_SIZE)
        {
            celestiteCtrl->mz1r37Ram[fullAddr] = data;

            // Mark the 512-byte page as dirty. Actual SD write happens
            // incrementally in PollCB after writes quiesce (2s timeout).
            if (celestiteCtrl->mz1r37FileName)
            {
                uint32_t page = fullAddr / 512;
                celestiteCtrl->mz1r37DirtyMap[page >> 3] |= (1u << (page & 7));
                celestiteCtrl->mz1r37HasDirty = true;
                celestiteCtrl->mz1r37LastWrite = get_absolute_time();
            }
        }
        return 0;
    }
}
