/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            I8271.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Intel 8271 Programmable Floppy Disk Controller - host-independent chip model.
//
//                  The chip is modelled from the Intel 8271 datasheet: the command/parameter/result/
//                  reset/data register interface, the full command set (scan, read, write, read ID,
//                  verify, format, seek, read drive status, specify, read/write special registers),
//                  the status and result register semantics, the drive control input/output ports,
//                  and the INT output. Data transfers use the non-DMA (data-request) path - the DMA
//                  handshake is reported through the same DRQ flag for a host that wires one.
//
//                  It is a DEVICE: the host glue supplies the media (sector pointers, ready/protect,
//                  geometry), the clock, and what to do with INT (the BBC wires it to NMI). Register
//                  addressing follows the chip's A1/A0 plus the /DACK data-register access the way the
//                  BBC decodes them ($FE80 +0 command/status, +1 parameter/result, +2 reset, +4 data),
//                  so any host that decodes the same way can drop it in; others map their own decode
//                  onto these register numbers.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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
#ifndef I8271_H
#define I8271_H

#include <stdint.h>
#include <stdbool.h>

// Register numbers (the BBC's address decode: $FE80 + n).
#define I8271_REG_CMD_STATUS   0
#define I8271_REG_PARAM_RESULT 1
#define I8271_REG_RESET        2
#define I8271_REG_DATA         4

// Status register bits.
#define I8271_ST_BUSY    0x80
#define I8271_ST_CMDFULL 0x40
#define I8271_ST_PRMFULL 0x20
#define I8271_ST_RESFULL 0x10
#define I8271_ST_INT     0x08
#define I8271_ST_DRQ     0x04   // non-DMA data request.

// Result register completion codes (bits 4:1); bit 5 = deleted data found.
#define I8271_RES_OK            0x00
#define I8271_RES_SCAN_NOT_MET  0x02
#define I8271_RES_SCAN_MET_EQ   0x04
#define I8271_RES_SCAN_MET_NE   0x06
#define I8271_RES_CLOCK_ERR     0x08
#define I8271_RES_LATE_DMA      0x0A
#define I8271_RES_ID_CRC        0x0C
#define I8271_RES_DATA_CRC      0x0E
#define I8271_RES_NOT_READY     0x10
#define I8271_RES_WRITE_PROT    0x12
#define I8271_RES_TRACK0_NF     0x14
#define I8271_RES_WRITE_FAULT   0x16
#define I8271_RES_SECTOR_NF     0x18
#define I8271_RES_DELETED       0x20

// Media answers for sector lookups.
#define I8271_MEDIA_READY     0    // *ptr valid.
#define I8271_MEDIA_PENDING   1    // host is fetching - the chip waits (busy) and asks again from its tick.
#define I8271_MEDIA_NOTFOUND  2    // no such track/sector on this media.
#define I8271_MEDIA_ERROR     3    // read failure (reported as a data CRC error).

// What the host provides. Every callback runs in the host's bus-handler/tick context (Core 1):
// RAM-resident, no printing.
typedef struct
{
    void    *ctx;
    bool     (*ready)(void *ctx, uint8_t drive);                       // a disk is in the drive (RDY line).
    bool     (*writeProtected)(void *ctx, uint8_t drive);
    // Geometry of the media in 'drive': sides (1/2), sectors per track, sector length code
    // (0=128 1=256 2=512 3=1024), tracks. False when the drive is empty.
    bool     (*geometry)(void *ctx, uint8_t drive, uint8_t *sides, uint8_t *spt, uint8_t *sizeCode, uint8_t *tracks);
    // Sector data pointer (sectorLen bytes). forWrite: the host must make the sector writable in
    // place (read-modify-write for packed images).
    int      (*sector)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec, bool forWrite, uint8_t **ptr);
    void     (*dirty)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec);   // sector was written.
    void     (*setInt)(void *ctx, bool level);                         // INT pin level.
    uint64_t (*nowUs)(void *ctx);
    // Byte timer: the chip has a data request or completion ready and asks the host to call
    // i8271_fire() one byte-time later (64us at 125kbit/s FM). Status and INT change together at
    // the fire, never from inside the host's interrupt handler. A host without a fine timer may
    // call i8271_fire() immediately (safe for level/maskable interrupt hosts).
    void     (*arm)(void *ctx);
} t_I8271Media;

// Chip state - the host owns one per chip instance.
typedef struct
{
    const t_I8271Media *media;
    // Registers.
    uint8_t  status, result, data;
    uint8_t  cmd, params[5], nParams, pCount;
    // Special registers.
    uint8_t  scanSector, scanCountLo, scanCountHi;
    uint8_t  curTrack[2], badTrack[2][2];
    uint8_t  modeReg;
    uint8_t  dco, dci;                 // drive control output / input ports ($23 / $22).
    // Specify.
    uint8_t  stepRateMs, headSettleMs, indexCount, headLoadMs;
    // Drive selection / side (from the command byte and DCO).
    uint8_t  sel0, sel1, drive, side;
    uint8_t  sideBit;                  // DCO bit carrying side select on this host (BBC: bit 5).
    // Transfer engine.
    uint8_t  phase;                    // I8271_PH_*.
    uint8_t  track, sector, sectorsToGo, sizeCode, firstDrq;
    uint16_t sectorLen, byteInSector;
    uint8_t *sectorPtr;
    uint8_t  idByte[4];                // read ID / format ID assembly.
    uint8_t  scanEqual;
    uint8_t  pendingErr;
    uint8_t  armed, armedStatus;       // status waiting for the byte timer (i8271_fire).
    uint64_t busyUntilUs;              // timing engine: command may not complete before this.
    uint64_t lastRevUs;                // index model: start of the current revolution.
    uint8_t  speed;                    // 0 = unthrottled, 1 = datasheet/mechanical timing.
    uint8_t  intLevel;
    // Statistics + trace ring (read by the host's reporting path).
    uint32_t cmdCount, bytesIn, bytesOut, ints, errors;
    volatile uint16_t trHead, trTail;
    uint32_t trace[256];               // [31:24] kind [23:16] a [15:0] b.
    volatile uint8_t trace_on;
} t_I8271;

// Transfer phases.
enum { I8271_PH_IDLE = 0, I8271_PH_SEEK, I8271_PH_READ, I8271_PH_WRITE, I8271_PH_READID, I8271_PH_VERIFY,
       I8271_PH_FORMAT, I8271_PH_SCAN, I8271_PH_ERROR, I8271_PH_COMPLETE };
// Trace kinds.
enum { I8271_TR_CMD = 1, I8271_TR_PARAM, I8271_TR_RESULT, I8271_TR_STATUS, I8271_TR_DATA_RD, I8271_TR_DATA_WR,
       I8271_TR_INT, I8271_TR_PHASE, I8271_TR_ERR };

void    i8271_init(t_I8271 *c, const t_I8271Media *media, uint8_t sideBit, uint8_t speed);
void    i8271_reset(t_I8271 *c);
uint8_t i8271_read(t_I8271 *c, uint8_t reg);            // reg = I8271_REG_*.
void    i8271_write(t_I8271 *c, uint8_t reg, uint8_t v);
void    i8271_tick(t_I8271 *c);                           // timing + pending media (call often, sub-ms).
void    i8271_fire(t_I8271 *c);                           // the host's byte timer elapsed: apply status + INT.
void    i8271_trace(t_I8271 *c, uint8_t kind, uint8_t a, uint16_t b);
const char *i8271_phaseName(uint8_t phase);

#endif // I8271_H
