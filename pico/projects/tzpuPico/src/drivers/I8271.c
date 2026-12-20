/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            I8271.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Intel 8271 Programmable Floppy Disk Controller - host-independent chip model.
//
//                  Register interface (the BBC's decode of A1/A0 + /DACK; see I8271.h):
//                    +0  write COMMAND  / read STATUS
//                    +1  write PARAMETER / read RESULT
//                    +2  write RESET (1 then 0)
//                    +4  DATA register (non-DMA transfers; the DMA handshake shares the DRQ flag)
//
//                  Status: BUSY(7) CMD FULL(6) PARAM FULL(5) RESULT FULL(4) INT(3) NON-DMA DRQ(2).
//                  Result: completion code in bits 4:1 (datasheet table), DELETED DATA in bit 5.
//                  Commands (opcode = command byte & $3F; bits 7:6 select drive 1/0):
//                    00/04 scan data (+deleted)            3 params  key bytes via DRQ, result met/not met
//                    0A/0B write data (128 single / var)   2/3       bytes via DRQ, per-sector commit
//                    0E/0F write deleted data               2/3       (flat images carry no deleted mark)
//                    12/13 read data (128 single / var)    2/3       bytes via DRQ
//                    16/17 read data & deleted              2/3
//                    1B    read ID                          3         4 ID bytes per sector via DRQ
//                    1E/1F verify data & deleted            2/3       no data, completion only
//                    23    format track                     5         4 ID bytes per sector via DRQ, fill $E5
//                    29    seek                             1
//                    2C    read drive status                0         result = drive status byte, no INT
//                    35    specify                          4         $0D initialise / $10,$18 bad tracks
//                    3A/3D write/read special register      2/1       all the datasheet registers
//                  Every data-carrying command performs the implied seek to its track parameter.
//
//                  Transfer protocol (what the host's interrupt routine sees), from the datasheet and
//                  cross-checked against the behaviour the Acorn DFS family was written to:
//                    - a data request = status $8C (BUSY|INT|DRQ), INT high; the host reads (or writes)
//                      the data register, which clears INT+DRQ; the next request follows at once in
//                      unthrottled mode (speed 0) - the host consumes far slower than 64us a byte anyway;
//                    - after the LAST byte has been consumed, completion = status $18 (RESULT FULL|INT),
//                      INT high, result = completion code; reading the result clears both;
//                    - errors complete the same way with the error code;
//                    - read drive status / specify / special-register commands complete without INT.
//                  Mechanical timing (speed 1): seeks take |delta tracks| x the Specify step rate plus
//                  the head-settle time, a data command then waits for its sector to come round on a
//                  300 rpm spindle (sector k starts at k/spt of the 200ms revolution), and the drive
//                  status INDEX bit pulses once per revolution. Byte pacing is left unthrottled: the
//                  host's tick granularity cannot resolve 64us, and no filing system depends on it.
//
//                  Media is abstract (t_I8271Media): the host maps sectors to RAM, possibly
//                  asynchronously (PENDING - the chip stays busy and retries from its tick), so a
//                  host can back the drive with whole images, a block cache over an SD card, or a
//                  real floppy. INT is a level the host routes as it likes (BBC: NMI edge).
//
//                  Rules: RAM-resident, no printing (runs inside the host's bus handlers); a trace
//                  ring records events for the host's reporting path.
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

#include <string.h>
#include "pico/stdlib.h"
#include "drivers/I8271.h"

#define REV_US 200000u                       // 300 rpm.

// ---------------------------------------------------------------------------------------------------
// Helpers.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(i8271_trace)(t_I8271 *c, uint8_t kind, uint8_t a, uint16_t b)
{
    if (!c->trace_on)
        return;
    uint16_t h = c->trHead;
    c->trace[h & 255] = ((uint32_t) kind << 24) | ((uint32_t) a << 16) | b;
    c->trHead = h + 1;
}

static inline uint64_t i8271_now(t_I8271 *c) { return (c->media->nowUs(c->media->ctx)); }

static inline void __not_in_flash_func(i8271_setInt)(t_I8271 *c)
{
    uint8_t level = (c->status & I8271_ST_INT) ? 1u : 0u;
    if (level != c->intLevel)
    {
        c->intLevel = level;
        if (level) c->ints++;
        c->media->setInt(c->media->ctx, level != 0);
        i8271_trace(c, I8271_TR_INT, level, c->status);
    }
}

static inline void __not_in_flash_func(i8271_setStatus)(t_I8271 *c, uint8_t st)
{
    c->status = st;
    i8271_setInt(c);
}

static void __not_in_flash_func(i8271_setPhase)(t_I8271 *c, uint8_t ph)
{
    c->phase = ph;
    i8271_trace(c, I8271_TR_PHASE, ph, 0);
}

// Arm an interrupting status change (data request / completion): it becomes visible - status and
// INT together - when the host's byte timer fires. Until then the chip reads BUSY.
static void __not_in_flash_func(i8271_arm)(t_I8271 *c, uint8_t st)
{
    c->armedStatus = st;
    c->armed       = 1;
    c->status      = (uint8_t) ((c->status & I8271_ST_RESFULL) | I8271_ST_BUSY);   // busy meanwhile.
    c->media->arm(c->media->ctx);
}

void __not_in_flash_func(i8271_fire)(t_I8271 *c)
{
    if (!c->armed)
        return;
    c->armed = 0;
    i8271_setStatus(c, c->armedStatus);
}

// Command completion: result code, RESULT FULL + INT. The datasheet's completion interrupt.
static void __not_in_flash_func(i8271_complete)(t_I8271 *c, uint8_t result)
{
    c->result = result;
    i8271_setPhase(c, I8271_PH_IDLE);
    i8271_trace(c, I8271_TR_RESULT, result, 0);
    if (result & 0x1E) c->errors++;
    i8271_arm(c, I8271_ST_RESFULL | I8271_ST_INT);
}

// Error completion, honouring the timing engine (speed 1: the drive had to be consulted first).
static void __not_in_flash_func(i8271_fail)(t_I8271 *c, uint8_t result)
{
    i8271_trace(c, I8271_TR_ERR, result, 0);
    c->pendingErr = result;
    if (c->speed && i8271_now(c) < c->busyUntilUs)
    {
        i8271_setPhase(c, I8271_PH_ERROR);
        i8271_setStatus(c, I8271_ST_BUSY);
        return;
    }
    i8271_complete(c, result);
}

// Drive status byte (also the drive control input port $22):
//   bit 7 always 1   bit 6 RDY1   bit 5 FAULT   bit 4 INDEX   bit 3 WR PROT   bit 2 RDY0   bit 1 TRK0   bit 0 COUNT/OPI
static uint8_t __not_in_flash_func(i8271_driveStatus)(t_I8271 *c)
{
    uint8_t v = 0x80;
    uint8_t d = c->drive;
    if (c->sel0 && c->media->ready(c->media->ctx, 0)) v |= 0x04;
    if (c->sel1 && c->media->ready(c->media->ctx, 1)) v |= 0x40;
    if (c->curTrack[d] == 0) v |= 0x02;
    if (c->media->writeProtected(c->media->ctx, d)) v |= 0x08;
    // Index pulse: ~2ms once per revolution with mechanical timing; alternate reads otherwise.
    if (c->speed)
    {
        uint64_t now = i8271_now(c);
        if (now - c->lastRevUs >= REV_US) c->lastRevUs = now - ((now - c->lastRevUs) % REV_US);
        if (now - c->lastRevUs < 2000u) v |= 0x10;
    }
    else
    {
        static uint8_t flip = 0;
        if ((flip ^= 1)) v |= 0x10;
    }
    return (v);
}

static inline void __not_in_flash_func(i8271_selects)(t_I8271 *c, uint8_t cmdByte)
{
    c->sel0  = (uint8_t) ((cmdByte & 0x40) ? 1 : 0);
    c->sel1  = (uint8_t) ((cmdByte & 0x80) ? 1 : 0);
    c->dco   = (uint8_t) ((c->dco & 0x3F) | (cmdByte & 0xC0));
    c->drive = (uint8_t) (c->sel1 && !c->sel0 ? 1 : 0);
    c->side  = (uint8_t) ((c->dco >> c->sideBit) & 1u);
}

// Mechanical timing for a command that moves the head to 'track' and (optionally) waits for a
// sector: sets busyUntilUs. speed 0 = no delay.
static void __not_in_flash_func(i8271_mechanics)(t_I8271 *c, uint8_t track, bool toSector, uint8_t sector, uint8_t spt)
{
    uint64_t now = i8271_now(c);
    if (!c->speed)
    {
        c->busyUntilUs = now;
        return;
    }
    uint32_t delta = (track > c->curTrack[c->drive]) ? (uint32_t) (track - c->curTrack[c->drive])
                                                       : (uint32_t) (c->curTrack[c->drive] - track);
    uint64_t t = now;
    if (delta)
        t += (uint64_t) delta * (c->stepRateMs ? c->stepRateMs : 6u) * 1000u + (uint64_t) c->headSettleMs * 1000u;
    if (toSector && spt)
    {
        uint64_t rev    = REV_US;
        uint64_t inRev  = (t - c->lastRevUs) % rev;
        uint64_t target = ((uint64_t) sector * rev) / spt;
        t += (target >= inRev) ? (target - inRev) : (rev - inRev + target);
    }
    c->busyUntilUs = t;
}

// ---------------------------------------------------------------------------------------------------
// Transfer engine. Each data-carrying command resolves its sector pointer through the media; PENDING
// parks the phase and the tick retries. 'start' = first byte of a (new) sector.
// ---------------------------------------------------------------------------------------------------
static bool __not_in_flash_func(i8271_mapSector)(t_I8271 *c, bool forWrite)
{
    uint8_t *p = NULL;
    int r = c->media->sector(c->media->ctx, c->drive, c->side, c->track, c->sector, forWrite, &p);
    if (r == I8271_MEDIA_READY) { c->sectorPtr = p; return (true); }
    if (r == I8271_MEDIA_PENDING) { c->sectorPtr = NULL; return (false); }
    i8271_fail(c, r == I8271_MEDIA_NOTFOUND ? I8271_RES_SECTOR_NF : I8271_RES_DATA_CRC);
    return (false);
}

static inline bool __not_in_flash_func(i8271_sectorValid)(t_I8271 *c)
{
    uint8_t sides, spt, sz, tracks;
    if (!c->media->geometry(c->media->ctx, c->drive, &sides, &spt, &sz, &tracks))
        return (false);
    return (c->track < tracks && c->sector < spt && c->side < sides && c->sizeCode == sz);
}

// Present the next byte of a read-type transfer (data or ID field). Called when the previous byte
// has been consumed (status DRQ clear) and the sector is mapped.
static void __not_in_flash_func(i8271_readNext)(t_I8271 *c)
{
    if (c->phase == I8271_PH_READID)
    {
        uint8_t idx = (uint8_t) c->byteInSector;
        c->data = (idx == 0) ? c->track : (idx == 1) ? c->side : (idx == 2) ? c->sector : c->sizeCode;
    }
    else
        c->data = c->sectorPtr ? c->sectorPtr[c->byteInSector] : 0xFF;
    c->byteInSector++;
    c->bytesOut++;
    uint16_t len = (c->phase == I8271_PH_READID) ? 4u : c->sectorLen;
    bool lastOfCmd = (c->byteInSector >= len) && (c->sectorsToGo <= 1);
    i8271_arm(c, (uint8_t) (I8271_ST_BUSY | I8271_ST_INT | I8271_ST_DRQ | (lastOfCmd ? I8271_ST_RESFULL : 0)));
}

// The host consumed a read byte: advance, map the next sector, complete at the end.
static void __not_in_flash_func(i8271_readConsumed)(t_I8271 *c)
{
    uint16_t len = (c->phase == I8271_PH_READID) ? 4u : c->sectorLen;
    if (c->byteInSector < len)
    {
        i8271_readNext(c);
        return;
    }
    // Sector done.
    c->byteInSector = 0;
    if (--c->sectorsToGo == 0)
    {
        i8271_complete(c, I8271_RES_OK);
        return;
    }
    c->sector++;
    if (!i8271_sectorValid(c))
    {
        i8271_fail(c, I8271_RES_SECTOR_NF);
        return;
    }
    if (c->phase == I8271_PH_READID || i8271_mapSector(c, false))
        i8271_readNext(c);
    // else PENDING: status stays BUSY (DRQ clear); the tick finishes the mapping.
}

// Request the next byte of a write-type transfer (data, format ID field or scan key).
static inline void __not_in_flash_func(i8271_writeRequest)(t_I8271 *c)
{
    i8271_arm(c, I8271_ST_BUSY | I8271_ST_INT | I8271_ST_DRQ);
}

// The host wrote a data byte during a write-type transfer.
static void __not_in_flash_func(i8271_writeConsumed)(t_I8271 *c, uint8_t v)
{
    c->bytesIn++;
    if (c->phase == I8271_PH_FORMAT)
    {
        c->idByte[c->byteInSector++] = v;
        if (c->byteInSector < 4) { i8271_writeRequest(c); return; }
        // One ID field in: format that sector (the ID carries the sector NUMBER the host wants).
        c->byteInSector = 0;
        c->sector = c->idByte[2];
        if (!i8271_sectorValid(c)) { i8271_fail(c, I8271_RES_SECTOR_NF); return; }
        if (!i8271_mapSector(c, true)) { if (c->phase != I8271_PH_IDLE) c->firstDrq = 2; return; }   // PENDING: finish from tick.
        memset(c->sectorPtr, 0xE5, c->sectorLen);
        c->media->dirty(c->media->ctx, c->drive, c->side, c->track, c->sector);
        if (--c->sectorsToGo == 0) { i8271_complete(c, I8271_RES_OK); return; }
        i8271_writeRequest(c);
        return;
    }
    if (c->phase == I8271_PH_SCAN)
    {
        if (c->sectorPtr && c->sectorPtr[c->byteInSector] != v)
            c->scanEqual = 0;
        c->byteInSector++;
        if (c->byteInSector < c->sectorLen) { i8271_writeRequest(c); return; }
        if (c->scanEqual) { i8271_complete(c, I8271_RES_SCAN_MET_EQ); return; }
        c->byteInSector = 0; c->scanEqual = 1;
        if (--c->sectorsToGo == 0) { i8271_complete(c, I8271_RES_SCAN_NOT_MET); return; }
        c->sector++;
        if (!i8271_sectorValid(c)) { i8271_fail(c, I8271_RES_SECTOR_NF); return; }
        if (i8271_mapSector(c, false)) i8271_writeRequest(c);
        return;
    }
    // Plain write (incl. "deleted" - flat images carry no mark).
    if (c->sectorPtr)
        c->sectorPtr[c->byteInSector] = v;
    c->byteInSector++;
    if (c->byteInSector < c->sectorLen) { i8271_writeRequest(c); return; }
    c->media->dirty(c->media->ctx, c->drive, c->side, c->track, c->sector);
    c->byteInSector = 0;
    if (--c->sectorsToGo == 0) { i8271_complete(c, I8271_RES_OK); return; }
    c->sector++;
    if (!i8271_sectorValid(c)) { i8271_fail(c, I8271_RES_SECTOR_NF); return; }
    if (i8271_mapSector(c, true)) i8271_writeRequest(c);
    // else PENDING: the tick issues the request once mapped.
}

// Begin the transfer of a data command once the mechanics are satisfied (and the sector mapped).
static void __not_in_flash_func(i8271_startTransfer)(t_I8271 *c)
{
    switch (c->phase)
    {
        case I8271_PH_READ:
        case I8271_PH_READID:
            i8271_readNext(c);
            break;
        case I8271_PH_WRITE:
        case I8271_PH_FORMAT:
        case I8271_PH_SCAN:
            i8271_writeRequest(c);
            break;
        case I8271_PH_VERIFY:
        {
            // Every sector must exist; no data crosses the bus.
            uint8_t s = c->sector;
            for (uint8_t n = 0; n < c->sectorsToGo; n++, s++)
            {
                c->sector = s;
                if (!i8271_sectorValid(c)) { i8271_fail(c, I8271_RES_SECTOR_NF); return; }
            }
            i8271_complete(c, I8271_RES_OK);
            break;
        }
        case I8271_PH_SEEK:
            i8271_complete(c, I8271_RES_OK);
            break;
        case I8271_PH_ERROR:
            i8271_complete(c, c->pendingErr);
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------------------------------
// Command execution (all parameters are in).
// ---------------------------------------------------------------------------------------------------
static const uint8_t s_nParams[64] = {
    [0x00] = 3, [0x04] = 3, [0x0A] = 2, [0x0B] = 3, [0x0E] = 2, [0x0F] = 3, [0x12] = 2, [0x13] = 3,
    [0x16] = 2, [0x17] = 3, [0x1B] = 3, [0x1E] = 2, [0x1F] = 3, [0x23] = 5, [0x29] = 1, [0x2C] = 0,
    [0x35] = 4, [0x3A] = 2, [0x3D] = 1 };
static const uint8_t s_known[64] = {
    [0x00] = 1, [0x04] = 1, [0x0A] = 1, [0x0B] = 1, [0x0E] = 1, [0x0F] = 1, [0x12] = 1, [0x13] = 1,
    [0x16] = 1, [0x17] = 1, [0x1B] = 1, [0x1E] = 1, [0x1F] = 1, [0x23] = 1, [0x29] = 1, [0x2C] = 1,
    [0x35] = 1, [0x3A] = 1, [0x3D] = 1 };

// Common prologue of the data commands: ready check, implied seek, sector/length decode.
static bool __not_in_flash_func(i8271_dataPrologue)(t_I8271 *c, bool single128, bool write)
{
    if (!c->media->ready(c->media->ctx, c->drive)) { i8271_fail(c, I8271_RES_NOT_READY); return (false); }
    if (write && c->media->writeProtected(c->media->ctx, c->drive)) { i8271_fail(c, I8271_RES_WRITE_PROT); return (false); }
    uint8_t sides, spt, sz, tracks;
    c->media->geometry(c->media->ctx, c->drive, &sides, &spt, &sz, &tracks);
    c->track  = c->params[0];
    c->sector = c->params[1];
    if (single128) { c->sectorsToGo = 1; c->sizeCode = 0; }
    else           { c->sectorsToGo = (uint8_t) (c->params[2] & 0x1F); c->sizeCode = (uint8_t) ((c->params[2] >> 5) & 7); }
    c->sectorLen    = (uint16_t) (128u << c->sizeCode);
    c->byteInSector = 0;
    c->sectorPtr    = NULL;
    c->firstDrq     = 0;
    i8271_mechanics(c, c->track, true, c->sector, spt);
    c->curTrack[c->drive] = c->track;
    if (c->sectorsToGo == 0 || !i8271_sectorValid(c)) { i8271_fail(c, I8271_RES_SECTOR_NF); return (false); }
    i8271_setStatus(c, I8271_ST_BUSY);
    return (true);
}

static void __not_in_flash_func(i8271_execute)(t_I8271 *c)
{
    uint8_t op = (uint8_t) (c->cmd & 0x3F);
    c->cmdCount++;
    i8271_selects(c, c->cmd);
    switch (op)
    {
        case 0x00: case 0x04:                                     // scan data (+deleted).
            if (!i8271_dataPrologue(c, false, false)) return;
            c->scanEqual = 1;
            i8271_setPhase(c, I8271_PH_SCAN);
            break;
        case 0x0A: case 0x0E:                                     // write data / deleted, 128-byte single record.
            if (!i8271_dataPrologue(c, true, true)) return;
            i8271_setPhase(c, I8271_PH_WRITE);
            break;
        case 0x0B: case 0x0F:                                     // write data / deleted, variable multi-record.
            if (!i8271_dataPrologue(c, false, true)) return;
            i8271_setPhase(c, I8271_PH_WRITE);
            break;
        case 0x12: case 0x16:                                     // read data (+deleted), 128-byte single record.
            if (!i8271_dataPrologue(c, true, false)) return;
            i8271_setPhase(c, I8271_PH_READ);
            break;
        case 0x13: case 0x17:                                     // read data (+deleted), variable multi-record.
            if (!i8271_dataPrologue(c, false, false)) return;
            i8271_setPhase(c, I8271_PH_READ);
            break;
        case 0x1B:                                                // read ID: track, 0, count|len.
        {
            if (!c->media->ready(c->media->ctx, c->drive)) { i8271_fail(c, I8271_RES_NOT_READY); return; }
            uint8_t sides, spt, sz, tracks;
            c->media->geometry(c->media->ctx, c->drive, &sides, &spt, &sz, &tracks);
            c->track = c->params[0]; c->sector = 0;
            c->sectorsToGo = (uint8_t) (c->params[2] & 0x1F); c->sizeCode = sz; c->byteInSector = 0;
            c->sectorPtr = NULL;
            if (c->sectorsToGo == 0) c->sectorsToGo = spt;
            i8271_mechanics(c, c->track, true, 0, spt);
            c->curTrack[c->drive] = c->track;
            if (c->track >= tracks) { i8271_fail(c, I8271_RES_SECTOR_NF); return; }
            i8271_setStatus(c, I8271_ST_BUSY);
            i8271_setPhase(c, I8271_PH_READID);
            break;
        }
        case 0x1E:                                                // verify, 128-byte single record.
            if (!i8271_dataPrologue(c, true, false)) return;
            i8271_setPhase(c, I8271_PH_VERIFY);
            break;
        case 0x1F:                                                // verify, variable multi-record.
            if (!i8271_dataPrologue(c, false, false)) return;
            i8271_setPhase(c, I8271_PH_VERIFY);
            break;
        case 0x23:                                                // format: track, gap3, sectors|len, gap5, gap1.
        {
            if (!c->media->ready(c->media->ctx, c->drive)) { i8271_fail(c, I8271_RES_NOT_READY); return; }
            if (c->media->writeProtected(c->media->ctx, c->drive)) { i8271_fail(c, I8271_RES_WRITE_PROT); return; }
            uint8_t sides, spt, sz, tracks;
            c->media->geometry(c->media->ctx, c->drive, &sides, &spt, &sz, &tracks);
            c->track = c->params[0]; c->sector = 0;
            c->sectorsToGo = (uint8_t) (c->params[2] & 0x1F); c->sizeCode = (uint8_t) ((c->params[2] >> 5) & 7);
            c->sectorLen = (uint16_t) (128u << c->sizeCode); c->byteInSector = 0;
            c->sectorPtr = NULL; c->firstDrq = 0;
            i8271_mechanics(c, c->track, true, 0, spt);
            c->curTrack[c->drive] = c->track;
            if (c->track >= tracks || c->sectorsToGo == 0 || c->sectorsToGo > spt || c->sizeCode != sz)
                { i8271_fail(c, I8271_RES_SECTOR_NF); return; }
            i8271_setStatus(c, I8271_ST_BUSY);
            i8271_setPhase(c, I8271_PH_FORMAT);
            break;
        }
        case 0x29:                                                // seek.
        {
            if (!c->media->ready(c->media->ctx, c->drive)) { i8271_fail(c, I8271_RES_NOT_READY); return; }
            i8271_mechanics(c, c->params[0], false, 0, 0);
            c->curTrack[c->drive] = c->params[0];
            i8271_setStatus(c, I8271_ST_BUSY);
            i8271_setPhase(c, I8271_PH_SEEK);
            break;
        }
        case 0x2C:                                                // read drive status: result, no interrupt.
            c->result = i8271_driveStatus(c);
            i8271_setStatus(c, I8271_ST_RESFULL);
            i8271_trace(c, I8271_TR_RESULT, c->result, 0);
            break;
        case 0x35:                                                // specify.
            switch (c->params[0])
            {
                case 0x0D: c->stepRateMs = c->params[1]; c->headSettleMs = c->params[2];
                           c->indexCount = (uint8_t) (c->params[3] >> 4); c->headLoadMs = (uint8_t) (c->params[3] & 0x0F); break;
                case 0x10: c->badTrack[0][0] = c->params[1]; c->badTrack[0][1] = c->params[2]; c->curTrack[0] = c->params[3]; break;
                case 0x18: c->badTrack[1][0] = c->params[1]; c->badTrack[1][1] = c->params[2]; c->curTrack[1] = c->params[3]; break;
                default: break;
            }
            i8271_setStatus(c, 0);
            break;
        case 0x3A:                                                // write special register.
            switch (c->params[0])
            {
                case 0x06: c->scanSector  = c->params[1]; break;
                case 0x14: c->scanCountHi = c->params[1]; break;
                case 0x13: c->scanCountLo = c->params[1]; break;
                case 0x12: c->curTrack[0] = c->params[1]; break;
                case 0x1A: c->curTrack[1] = c->params[1]; break;
                case 0x17: c->modeReg     = c->params[1]; break;
                case 0x23: c->dco = c->params[1];
                           c->sel0 = (uint8_t) ((c->dco & 0x40) ? 1 : 0); c->sel1 = (uint8_t) ((c->dco & 0x80) ? 1 : 0);
                           c->drive = (uint8_t) (c->sel1 && !c->sel0 ? 1 : 0);
                           c->side = (uint8_t) ((c->dco >> c->sideBit) & 1u); break;
                case 0x22: c->dci = c->params[1]; break;
                case 0x10: c->badTrack[0][0] = c->params[1]; break;
                case 0x11: c->badTrack[0][1] = c->params[1]; break;
                case 0x18: c->badTrack[1][0] = c->params[1]; break;
                case 0x19: c->badTrack[1][1] = c->params[1]; break;
                default: break;
            }
            i8271_setStatus(c, 0);
            break;
        case 0x3D:                                                // read special register: result, no interrupt.
        {
            uint8_t v = 0;
            switch (c->params[0])
            {
                case 0x06: v = c->scanSector;  break;
                case 0x14: v = c->scanCountHi; break;
                case 0x13: v = c->scanCountLo; break;
                case 0x12: v = c->curTrack[0]; break;
                case 0x1A: v = c->curTrack[1]; break;
                case 0x17: v = c->modeReg;     break;
                case 0x23: v = c->dco;         break;
                case 0x22: v = i8271_driveStatus(c); break;
                case 0x10: v = c->badTrack[0][0]; break;
                case 0x11: v = c->badTrack[0][1]; break;
                case 0x18: v = c->badTrack[1][0]; break;
                case 0x19: v = c->badTrack[1][1]; break;
                default: break;
            }
            c->result = v;
            i8271_setStatus(c, I8271_ST_RESFULL);
            i8271_trace(c, I8271_TR_RESULT, v, 0);
            break;
        }
        default:                                                  // unknown opcode: ignored, chip idle.
            i8271_setStatus(c, 0);
            break;
    }
    // Data commands: start now when the mechanics allow and the sector maps; otherwise the tick does it.
    if (c->phase != I8271_PH_IDLE)
        i8271_tick(c);
}

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void i8271_init(t_I8271 *c, const t_I8271Media *media, uint8_t sideBit, uint8_t speed)
{
    memset(c, 0, sizeof(*c));
    c->media   = media;
    c->sideBit = sideBit;
    c->speed   = speed;
    c->stepRateMs = 6; c->headSettleMs = 16; c->headLoadMs = 8; c->indexCount = 0;
    c->lastRevUs = media->nowUs(media->ctx);
}

void __not_in_flash_func(i8271_reset)(t_I8271 *c)
{
    c->status = 0; c->result = 0; c->data = 0; c->armed = 0;
    c->cmd = 0; c->nParams = 0; c->pCount = 0;
    c->phase = I8271_PH_IDLE; c->sectorPtr = NULL; c->pendingErr = 0;
    c->sel0 = c->sel1 = 0; c->drive = 0; c->side = 0; c->dco &= 0x3F;
    i8271_setInt(c);
}

uint8_t __not_in_flash_func(i8271_read)(t_I8271 *c, uint8_t reg)
{
    switch (reg & 7)
    {
        case I8271_REG_CMD_STATUS:
            i8271_trace(c, I8271_TR_STATUS, c->status, 0);
            return (c->status);
        case I8271_REG_PARAM_RESULT:
        {
            uint8_t v = c->result;
            c->status &= (uint8_t) ~(I8271_ST_RESFULL | I8271_ST_INT);   // result read clears RESULT FULL + INT.
            i8271_setInt(c);
            c->result = 0;
            return (v);
        }
        case I8271_REG_DATA:
        {
            uint8_t v = c->data;
            bool    drq = (c->status & I8271_ST_DRQ) != 0;
            i8271_trace(c, I8271_TR_DATA_RD, v, c->byteInSector);
            c->status &= (uint8_t) ~(I8271_ST_INT | I8271_ST_DRQ);        // data read clears INT + DRQ.
            i8271_setInt(c);
            if (drq && (c->phase == I8271_PH_READ || c->phase == I8271_PH_READID))
                i8271_readConsumed(c);                                      // next byte, or completion.
            return (v);
        }
        default:
            return (0);
    }
}

void __not_in_flash_func(i8271_write)(t_I8271 *c, uint8_t reg, uint8_t v)
{
    switch (reg & 7)
    {
        case I8271_REG_CMD_STATUS:
            i8271_trace(c, I8271_TR_CMD, v, 0);
            c->armed = 0;                                                  // a new command abandons a pending request.
            c->cmd = v;
            c->nParams = s_nParams[v & 0x3F];
            c->pCount  = 0;
            c->status |= I8271_ST_BUSY | I8271_ST_CMDFULL;                 // observed: command accepted.
            i8271_setInt(c);
            if (!s_known[v & 0x3F]) { c->nParams = 0; }
            if (c->nParams == 0)
            {
                c->status &= (uint8_t) ~(I8271_ST_BUSY | I8271_ST_CMDFULL);
                i8271_execute(c);
            }
            return;
        case I8271_REG_PARAM_RESULT:
            i8271_trace(c, I8271_TR_PARAM, v, c->pCount);
            if (c->pCount < c->nParams)
            {
                c->params[c->pCount++] = v;
                if (c->pCount >= c->nParams)
                {
                    c->status &= (uint8_t) ~(I8271_ST_BUSY | I8271_ST_CMDFULL | I8271_ST_PRMFULL);
                    i8271_execute(c);
                }
            }
            return;
        case I8271_REG_RESET:
            if (v & 1)
                i8271_reset(c);
            return;
        case I8271_REG_DATA:
        {
            bool drq = (c->status & I8271_ST_DRQ) != 0;
            i8271_trace(c, I8271_TR_DATA_WR, v, c->byteInSector);
            c->data = v;
            c->status &= (uint8_t) ~(I8271_ST_INT | I8271_ST_DRQ);
            i8271_setInt(c);
            if (drq && (c->phase == I8271_PH_WRITE || c->phase == I8271_PH_FORMAT || c->phase == I8271_PH_SCAN))
                i8271_writeConsumed(c, v);
            return;
        }
        default:
            return;
    }
}

// Timing + pending media. Idempotent; call from the host's fast tick.
void __not_in_flash_func(i8271_tick)(t_I8271 *c)
{
    if (c->phase == I8271_PH_IDLE)
        return;
    if (c->armed || (c->status & (I8271_ST_DRQ | I8271_ST_RESFULL)))
        return;                                       // a byte or result is waiting (or timed) for the host.
    if (c->speed && i8271_now(c) < c->busyUntilUs)
        return;                                       // mechanics still in progress.
    switch (c->phase)
    {
        case I8271_PH_READ:
        case I8271_PH_WRITE:
        case I8271_PH_SCAN:
            // Map the current sector (first of the command, or the next after a sector boundary).
            if (c->sectorPtr == NULL)
            {
                if (!i8271_mapSector(c, c->phase == I8271_PH_WRITE))
                    return;                           // PENDING (or failed -> completed).
            }
            if (c->byteInSector == 0 && !(c->status & I8271_ST_DRQ))
            {
                if (c->phase == I8271_PH_READ) i8271_readNext(c);
                else                           i8271_writeRequest(c);
            }
            // Mid-sector with no DRQ pending cannot happen (the register handlers chain); nothing to do.
            return;
        case I8271_PH_FORMAT:
            if (c->firstDrq == 2)                     // an ID field is waiting for its sector mapping.
            {
                if (!i8271_mapSector(c, true)) return;
                c->firstDrq = 0;
                memset(c->sectorPtr, 0xE5, c->sectorLen);
                c->media->dirty(c->media->ctx, c->drive, c->side, c->track, c->sector);
                if (--c->sectorsToGo == 0) { i8271_complete(c, I8271_RES_OK); return; }
            }
            i8271_writeRequest(c);
            return;
        case I8271_PH_READID:
        case I8271_PH_VERIFY:
        case I8271_PH_SEEK:
        case I8271_PH_ERROR:
            if (c->phase == I8271_PH_READID && c->byteInSector == 0 && !(c->status & I8271_ST_DRQ))
                i8271_startTransfer(c);
            else if (c->phase != I8271_PH_READID)
                i8271_startTransfer(c);
            return;
        default:
            return;
    }
}

const char *i8271_phaseName(uint8_t phase)
{
    static const char *n[] = {"idle", "seek", "read", "write", "read-id", "verify", "format", "scan", "error", "complete"};
    return (phase < sizeof(n) / sizeof(n[0]) ? n[phase] : "?");
}
