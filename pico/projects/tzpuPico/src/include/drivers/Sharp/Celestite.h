/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Celestite.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Celestite LAN / Memory Composite Board
//                  Emulates the Celestite board (designed by Oh!Ishi) which provides:
//                    - Wiznet W5100 hardwired TCP/IP Ethernet controller (IDM access)
//                    - Interrupt controller
//                    - UFM (User Flash Memory) for MAC address / config persistence
//                    - Board unlock features (MZ-1R12 doubling, ROM write-protect, EMM)
//
//                  I/O ports (active at 0x60-0x6F):
//                    60h (W)   : W5100 MR (Mode Register)
//                    61h (W)   : W5100 IDM_AR0 (internal address high byte)
//                    62h (W)   : W5100 IDM_AR1 (internal address low byte)
//                    63h (R/W) : W5100 IDM_DR (data read/write, auto-increment)
//                    64h (R/W) : Interrupt vector
//                    65h (W)   : Interrupt control (bit 0: ENABLE)
//                    65h (R)   : Interrupt status (bit 7: input, bit 6: ack, bit 0: enable)
//                    66h (R/W) : Memo register
//                    68h (W)   : UFM address register
//                    68h (R)   : UFM status (bit 7: WP, bit 1: READY, bit 0: BUSY)
//                    69h (R/W) : UFM data register
//                    6Ah (W)   : Config index register (selects config byte)
//                    6Bh (R)   : Config data register (returns selected byte)
//                                  Index 0-3: NET file server IP[0..3]
//                                  Index 4:   NET file server port high byte
//                                  Index 5:   NET file server port low byte
//                    6Fh (W)   : Unlock (write D1h then keyword)
//
// Credits:         Board designed by Oh!Ishi (Oh!石)
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Phase 1: Register file + IDM access (no networking).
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

#ifndef CELESTITE_H
#define CELESTITE_H

// Need IPCF_MAX_PAYLOAD for receive buffer sizing.
#include "ipc_protocol.h"

// ---------------------------------------------------------------------------
// W5100 Internal Address Map
// ---------------------------------------------------------------------------

// Common registers (0x0000-0x002F).
#define W5100_MR            0x0000    // Mode Register (RST, WOL, PB, PPPoE, AI, IND).
#define W5100_GAR0          0x0001    // Gateway Address [0-3].
#define W5100_SUBR0         0x0005    // Subnet Mask [0-3].
#define W5100_SHAR0         0x0009    // Source Hardware (MAC) Address [0-5].
#define W5100_SIPR0         0x000F    // Source IP Address [0-3].
#define W5100_IR            0x0015    // Interrupt Register.
#define W5100_IMR           0x0016    // Interrupt Mask Register.
#define W5100_RTR0          0x0017    // Retry Time [0-1] (100us units).
#define W5100_RCR           0x0019    // Retry Count.
#define W5100_RMSR          0x001A    // RX Memory Size (per socket).
#define W5100_TMSR          0x001B    // TX Memory Size (per socket).

// MR bit definitions.
#define W5100_MR_RST        0x80      // Software reset.
#define W5100_MR_PB         0x10      // Ping block.
#define W5100_MR_AI         0x02      // Auto-increment IDM address.
#define W5100_MR_IND        0x01      // Indirect bus mode (always set for IDM).

// Socket register base addresses (4 sockets × 256 bytes each).
#define W5100_SOCK_BASE     0x0400
#define W5100_SOCK_SIZE     0x0100
#define W5100_NUM_SOCKETS   4

// Socket register offsets (relative to socket base).
#define Sn_MR               0x00      // Socket Mode.
#define Sn_CR               0x01      // Socket Command.
#define Sn_IR               0x02      // Socket Interrupt.
#define Sn_SR               0x03      // Socket Status.
#define Sn_PORT0            0x04      // Source Port [0-1].
#define Sn_DHAR0            0x06      // Dest Hardware Addr [0-5].
#define Sn_DIPR0            0x0C      // Dest IP [0-3].
#define Sn_DPORT0           0x10      // Dest Port [0-1].
#define Sn_MSS0             0x12      // Max Segment Size [0-1].
#define Sn_PROTO            0x14      // IP Protocol (IPRAW mode).
#define Sn_TOS              0x15      // Type of Service.
#define Sn_TTL              0x16      // Time to Live.
#define Sn_TX_FSR0          0x20      // TX Free Size [0-1].
#define Sn_TX_RD0           0x22      // TX Read Pointer [0-1].
#define Sn_TX_WR0           0x24      // TX Write Pointer [0-1].
#define Sn_RX_RSR0          0x26      // RX Received Size [0-1].
#define Sn_RX_RD0           0x28      // RX Read Pointer [0-1].

// Socket Mode (Sn_MR) protocol field (bits 3-0).
#define Sn_MR_TCP           0x01
#define Sn_MR_UDP           0x02
#define Sn_MR_IPRAW         0x03
#define Sn_MR_MACRAW        0x04
#define Sn_MR_PROTO_MASK    0x0F

// Socket Command (Sn_CR) values.
#define Sn_CR_OPEN          0x01
#define Sn_CR_LISTEN        0x02
#define Sn_CR_CONNECT       0x04
#define Sn_CR_DISCON        0x08
#define Sn_CR_CLOSE         0x10
#define Sn_CR_SEND          0x20
#define Sn_CR_SEND_MAC      0x21
#define Sn_CR_SEND_KEEP     0x22
#define Sn_CR_RECV          0x40

// Socket Status (Sn_SR) values.
#define SOCK_CLOSED         0x00
#define SOCK_INIT           0x13
#define SOCK_LISTEN         0x14
#define SOCK_SYNSENT        0x15
#define SOCK_SYNRECV        0x16
#define SOCK_ESTABLISHED    0x17
#define SOCK_FIN_WAIT       0x18
#define SOCK_CLOSING        0x1A
#define SOCK_TIME_WAIT      0x1B
#define SOCK_CLOSE_WAIT     0x1C
#define SOCK_LAST_ACK       0x1D
#define SOCK_UDP            0x22
#define SOCK_IPRAW          0x32
#define SOCK_MACRAW         0x42

// Socket Interrupt (Sn_IR) bits.
#define Sn_IR_CON           0x01
#define Sn_IR_DISCON        0x02
#define Sn_IR_RECV          0x04
#define Sn_IR_TIMEOUT       0x08
#define Sn_IR_SEND_OK       0x10

// TX/RX buffer memory.
#define CELESTITE_DEFAULT_BASE 0x60   // Default I/O base of the 16-port host register block (0x60-0x6F).
#define W5100_TX_BASE       0x4000    // TX buffer start.
#define W5100_TX_SIZE       0x2000    // 8KB total TX.
#define W5100_RX_BASE       0x6000    // RX buffer start.
#define W5100_RX_SIZE       0x2000    // 8KB total RX.

// Total W5100 address space we emulate.
#define W5100_MEM_SIZE      0x8000    // 32KB covers all registers + buffers.

// ---------------------------------------------------------------------------
// Celestite board-level registers (outside W5100 address space)
// ---------------------------------------------------------------------------
#define CELESTITE_UFM_SIZE  256       // UFM storage size in bytes.
#define CELESTITE_R12_SIZE  32768     // MZ-1R12 base RAM size (32KB).
#define CELESTITE_R12_DBL   65536    // MZ-1R12 doubled RAM size (64KB).
#define CELESTITE_R37_SIZE  655360   // MZ-1R37 EMM size (640KB).
#define CELESTITE_R37_MASK  0xFFFFF  // 20-bit address mask.

// Unlock register state machine.
typedef enum
{
    UNLOCK_IDLE = 0,                  // Waiting for D1h prefix.
    UNLOCK_WAIT_KEYWORD               // D1h received, waiting for keyword byte.
} t_CelestiteUnlockState;

// ---------------------------------------------------------------------------
// Main control structure
// ---------------------------------------------------------------------------
typedef struct
{
    // W5100 emulated address space (registers + TX/RX buffers).
    uint8_t *w5100Mem;                // 32KB W5100 register/buffer memory.
    uint16_t idmAddr;                 // Current IDM address (set by AR0/AR1).

    // Celestite board-level registers.
    uint8_t intVector;                // Interrupt vector (port 64h).
    uint8_t intControl;               // Interrupt control (port 65h write).
    uint8_t intStatus;                // Interrupt status (port 65h read).
    uint8_t memoReg;                  // Memo register (port 66h).

    // UFM (User Flash Memory).
    uint8_t ufm[CELESTITE_UFM_SIZE];  // 256-byte UFM storage.
    uint8_t ufmAddr;                  // UFM address register.
    bool ufmWriteProtect;             // UFM write-protection state (true=protected).
    bool ufmBusy;                     // UFM busy flag.

    // Unlock register state machine.
    t_CelestiteUnlockState unlockState;

    // Board feature flags (set by unlock keywords).
    bool romWriteUnprotected;         // Expansion/FD ROM write-protect removed (keyword 05h).

    // Integrated MZ-1R12 CMOS Battery Backed RAM (32KB, doubler to 64KB).
    // Ports: F8h (W=set high addr, R=reset to 0), F9h (W=set low addr, R=read+autoinc), FAh (W=write+autoinc).
    // Enabled by params[0].file in JSON config. SD-card backed for persistence.
    uint8_t *mz1r12Ram;              // 64KB buffer (32KB used initially, 64KB when doubled).
    uint32_t mz1r12Size;             // Current active RAM size (32768 or 65536).
    uint16_t mz1r12Addr;             // 16-bit address pointer (auto-increments on read/write).
    bool mz1r12Doubled;              // True after unlock keyword 12h doubles from 32K to 64K.
    char *mz1r12FileName;            // SD card backing file name (NULL = no persistence).
    bool mz1r12WritePending;         // True while a scheduled write is in progress.
    uint32_t mz1r12NextReqId;        // Monotonic request ID for write coalescing.

    // Integrated MZ-1R37 640K EMM.
    // Ports: ACh (W=address latch via OUT(C),A), ADh (R/W=data via OUT(C),A / IN A,(C)).
    // No auto-increment. 20-bit address: latch[19:8] | B_register[7:0].
    // Enabled by params[1].file in JSON config. SD-card backed for persistence.
    uint8_t *mz1r37Ram;              // 640KB RAM buffer.
    uint32_t mz1r37AddrLatch;        // Latched address bits [19:8].
    char *mz1r37FileName;            // SD card backing file name (NULL = no persistence).
    bool mz1r37SectorWritePending;   // True while a single sector write is in flight.
    uint32_t mz1r37WriteId;          // Request ID for pending sector write.
    uint32_t mz1r37NextReqId;        // Monotonic request ID counter.
    uint8_t mz1r37DirtyMap[(CELESTITE_R37_SIZE / 512 + 7) / 8];  // 160-byte dirty bitmap (512B pages).
    bool mz1r37HasDirty;             // Quick flag: at least one dirty page exists.
    absolute_time_t mz1r37LastWrite; // Time of last Z80 write (for quiesce detection).
    int mz1r37FlushPos;              // Scan position for incremental flush.

    // NET file server configuration (read via ports 6Ah/6Bh).
    // Parsed from ifParam[2].file = "ip:port" (e.g., "192.168.1.210:6800").
    uint8_t netSrvIP[4];                  // File server IP address (default 0.0.0.0 = unconfigured).
    uint16_t netSrvPort;                  // File server TCP port (default 6800).
    uint8_t cfgIndex;                     // Config register index (port 6Ah write).

    // Network state (Phase 2).
    queue_t *requestQueue;            // Pointer to inter-core request queue.
    queue_t *responseQueue;           // Pointer to inter-core response queue.
    volatile bool netActive;          // Fast-path guard: true when ANY network op is pending.
    bool netCfgPending;               // True while NET_CFG request is in flight.
    bool netCfgDone;                  // True once ESP32 network config has been loaded.
    bool netSockPending[W5100_NUM_SOCKETS]; // True while a socket op is in flight per socket.
    bool netRecvPending[W5100_NUM_SOCKETS]; // True while a RECV poll is in flight per socket.
    uint8_t netRecvBuf[IPCF_MAX_PAYLOAD];   // Shared receive buffer for incoming data.
    uint32_t pollCounter;             // Throttle periodic recv polling.

    // Direct shared results from Core 0 (bypasses responseQueue for reliability).
    // Socket operation result:
    volatile bool netResultReady;     // Core 0 sets true when a socket op result is available.
    volatile uint8_t netResultSock;   // Socket number for the result.
    volatile uint8_t netResultStatus; // Socket status from ESP32.
    volatile bool netResultSuccess;   // Operation success flag.
    volatile uint8_t netResultOp;     // Operation that completed (Sn_CR_CONNECT etc).
    // Recv data result:
    volatile bool netRecvReady;       // Core 0 sets true when recv data is available.
    volatile uint8_t netRecvSock;     // Socket number for recv data.
    volatile uint32_t netRecvLen;     // Length of received data in netRecvBuf.
    // NET_CFG result:
    volatile bool netCfgReady;        // Core 0 sets true when NET_CFG result is available.
    volatile bool netCfgSuccess;      // True if config was retrieved successfully.
    uint8_t netCfgData[18];           // IP[4]+GW[4]+Subnet[4]+MAC[6] from ESP32.
    uint8_t ioBase;                   // I/O base of the 16-port network block (default 0x60; ioMap-relocatable).
} t_Celestite;

// Public prototypes.
uint8_t Celestite_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t Celestite_Reset(t_Z80CPU *cpu);
uint8_t Celestite_PollCB(t_Z80CPU *cpu);
uint8_t Celestite_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t Celestite_IO_MR(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_AR0(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_AR1(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_DR(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_Int(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_Memo(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_Ping(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_UFM(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_Unlock(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_R12(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_R37Latch(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_R37Data(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t Celestite_IO_Cfg(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // CELESTITE_H
