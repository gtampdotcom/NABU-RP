/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            WD177x.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Western Digital WD1770 / WD1772 / WD1773 Floppy Disk Controller - host-independent
//                  chip model (see WD177x.h for the host contract).
//
//                  Behaviour, from the datasheet:
//                    - Loading the command register sets BUSY at once (hosts poll for it) and clears
//                      INTRQ; reading status or loading a command clears INTRQ; reading or writing the
//                      data register clears DRQ. A command written while BUSY is ignored unless it is a
//                      Force Interrupt.
//                    - Type I: Restore/Seek/Step(in/out); h=0 waits for spin-up (6 revolutions) when
//                      the motor was off, r1r0 selects the step rate (1770: 6/12/20/30ms, 1772:
//                      2/3/5/6ms), V verifies the destination track (an ID field whose track equals
//                      the track register must be read within 5 revolutions, else SEEK ERROR), u updates
//                      the track register on Step. Completion status: MOTOR, WP, SPIN-UP, SEEK ERROR,
//                      CRC, TRACK0 (live), INDEX (live), BUSY.
//                    - Type II: Read/Write Sector; E adds the 30ms (1772: 15ms) settling delay, m
//                      continues with the next sector until RECORD NOT FOUND or a Force Interrupt, a0
//                      writes a deleted data mark. The ID field must match the TRACK and SECTOR
//                      registers in the selected density, else RNF after 5 revolutions. One DRQ per
//                      byte; the next byte follows once the host has taken the current one (LOST DATA
//                      is not modelled: the host is always served).
//                    - Type III: Read Address (6 ID bytes, the track address is also copied into the
//                      sector register), Read Track (the raw track - gaps, address marks, CRCs - as
//                      the datasheet lays it out), Write Track (the host streams the raw track; the
//                      chip decodes the address marks and the CRC/sync escape bytes, and the media is
//                      formatted with the sector IDs seen; terminated by the index pulse).
//                    - Type IV: Force Interrupt; $D0 terminates silently, $D8 interrupts at once,
//                      $D4 interrupts at the next index pulse. With no command running $D0 puts the
//                      status register into Type I form.
//                    - Motor: switched on by any command, off 9 revolutions after the last one.
//                  Interrupting status changes (a data request, a completion) are ARMED and applied -
//                  status, DRQ and INTRQ together - when the host's byte timer fires one byte time later
//                  (FM 64us, MFM 32us), so a host whose interrupt handler itself accesses the chip never
//                  sees the next event nested inside the handler. In unthrottled mode (speed 0) the
//                  mechanical delays (spin-up, stepping, settling, rotation) collapse to zero and the
//                  index pulse flips on every status read, as the 8271 model does.
//
//                  Rules: RAM-resident, no printing (runs inside the host's bus handlers); a trace
//                  ring records events for the host's reporting path.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//                  Oct 2026 v1.1 - WD2797 variant (WD177X_2797, see WD177x.h): bit 7 = NOT READY, no
//                                  spin-up/motor timeout (the host's latch runs the motor), side from the
//                                  Type II/III U bit. Every 177x path is unchanged.
//                                  Fix (all variants): a data byte loaded after the index pulse ended a
//                                  Write Track, before its completion fired, re-armed the command - a
//                                  host slower than one byte per 32us (MFM) formatted the track again
//                                  and again.
//                                  WD2797: Write Track formats blank media (no formatted-track check).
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
#include "drivers/WD177x.h"

#define REV_US        200000u                // 300 rpm.
#define FM_BYTE_US    64u
#define MFM_BYTE_US   32u
#define FM_TRACK_LEN  3125u                  // raw bytes per revolution.
#define MFM_TRACK_LEN 6250u
// Time from the last data byte of one sector to the first byte of the next (multi-sector commands):
// data CRC + gap 3 + sync + ID field + CRC + gap 2 + sync + data mark, about 80 bytes in MFM and 40 in
// FM. Hosts rely on this: the Watford DDFS clears its transfer flag, waits ~250us and only then issues
// the Force Interrupt that ends a multi-sector read - a next-sector DRQ inside that window re-enters
// its NMI handler. Kept under unthrottled timing too, being a protocol property, not a speed.
#define INTER_SECTOR_US 2500u

// ---------------------------------------------------------------------------------------------------
// Helpers.
// ---------------------------------------------------------------------------------------------------
void __not_in_flash_func(wd177x_trace)(t_WD177x *c, uint8_t kind, uint8_t a, uint16_t b)
{
    if (!c->trace_on)
        return;
    uint16_t h = c->trHead;
    c->trace[h & 255] = ((uint32_t) kind << 24) | ((uint32_t) a << 16) | b;
    c->trHead = h + 1;
}

const char *wd177x_phaseName(uint8_t phase)
{
    static const char *names[] = {"idle", "spin-up", "seek", "settle", "locate", "read", "write", "read-addr",
                                  "read-track", "write-track", "done"};
    return (phase < 11 ? names[phase] : "?");
}

static inline uint64_t wd_now(t_WD177x *c) { return (c->media->nowUs(c->media->ctx)); }
static inline uint16_t wd_byteUs(t_WD177x *c) { return (c->mfm ? MFM_BYTE_US : FM_BYTE_US); }
static inline uint16_t wd_trackLen(t_WD177x *c) { return (c->mfm ? MFM_TRACK_LEN : FM_TRACK_LEN); }

// Status bit 7: MOTOR ON on the 177x, NOT READY on the 279x.
static inline uint8_t wd_b7(t_WD177x *c)
{
    if (c->variant == WD177X_2797)
        return (c->notReady ? WD177X_ST_NOTREADY : 0);
    return wd_b7(c);
}

static const uint8_t s_stepMs1770[4] = {6, 12, 20, 30};
static const uint8_t s_stepMs1772[4] = {2, 3, 5, 6};

static inline uint32_t wd_stepUs(t_WD177x *c)
{
    return ((uint32_t) (c->variant == WD177X_1772 ? s_stepMs1772[c->fRate & 3] : s_stepMs1770[c->fRate & 3]) * 1000u);
}
static inline uint32_t wd_settleUs(t_WD177x *c) { return (c->variant == WD177X_1772 ? 15000u : 30000u); }

static void __not_in_flash_func(wd_setPhase)(t_WD177x *c, uint8_t ph)
{
    c->phase = ph;
    wd177x_trace(c, WD177X_TR_PHASE, ph, 0);
}

static void __not_in_flash_func(wd_setIntrq)(t_WD177x *c, uint8_t level)
{
    if (level != c->intrq)
    {
        c->intrq = level;
        if (level) c->intrqs++;
        wd177x_trace(c, WD177X_TR_INTRQ, level, c->status);
        c->media->setIntrq(c->media->ctx, level != 0);
    }
}

static void __not_in_flash_func(wd_setDrq)(t_WD177x *c, uint8_t level)
{
    if (level != c->drq)
    {
        c->drq = level;
        if (level) c->drqs++;
        wd177x_trace(c, WD177X_TR_DRQ, level, c->status);
        c->media->setDrq(c->media->ctx, level != 0);
    }
}

// Index model: the revolution clock (mechanical timing) or a flip per read (unthrottled).
static uint8_t __not_in_flash_func(wd_indexPulse)(t_WD177x *c)
{
    if (!c->motorOn)
        return (0);
    if (c->speed)
    {
        uint64_t now = wd_now(c);
        if (now - c->lastRevUs >= REV_US) c->lastRevUs = now - ((now - c->lastRevUs) % REV_US);
        return ((now - c->lastRevUs) < 4000u ? 1u : 0u);
    }
    static uint8_t flip = 0;
    return ((flip ^= 1));
}

// Type I status form, live bits recomputed.
static uint8_t __not_in_flash_func(wd_typeIStatus)(t_WD177x *c, uint8_t base)
{
    uint8_t st = (uint8_t) (base & (WD177X_ST_BUSY | WD177X_ST_CRC | WD177X_ST_SEEKERR | WD177X_ST_SPINUP));
    st |= wd_b7(c);
    if (c->media->writeProtected(c->media->ctx, c->drive)) st |= WD177X_ST_WP;
    if (c->headTrack[c->drive] == 0) st |= WD177X_ST_TRACK0;
    if (wd_indexPulse(c)) st |= WD177X_ST_INDEX;
    return (st);
}

// Arm an interrupting status change: it becomes visible - status, DRQ, INTRQ together - when the
// host's byte timer fires 'us' later. 'done' = the command completes at the fire (BUSY drops, phase idle).
static void __not_in_flash_func(wd_armT)(t_WD177x *c, uint8_t status, uint8_t drq, uint8_t intrq, uint8_t done, uint16_t us)
{
    c->armedStatus = status;
    c->armedDrq    = drq;
    c->armedIntrq  = intrq;
    c->armedDone   = done;
    c->armed       = 1;
    c->media->arm(c->media->ctx, us);
}

static inline void __not_in_flash_func(wd_arm)(t_WD177x *c, uint8_t status, uint8_t drq, uint8_t intrq, uint8_t done)
{
    uint16_t us = wd_byteUs(c);
    // WD279x: the disc's byte clock, not the host, paces the bytes - the next byte is due one byte time
    // after the PREVIOUS data request (a host that took part of it to answer gets the rest, at least
    // 1us), so a transfer or a Write Track takes its real time (6250 MFM bytes per revolution) however
    // the host's loop is timed. The 177x hosts keep "one byte time after the host's access".
    if (c->variant == WD177X_2797 && c->lastDrqUs)
    {
        uint64_t now = wd_now(c), due = c->lastDrqUs + us;
        us = (uint16_t) ((due > now + 1u) ? (due - now) : 1u);
    }
    wd_armT(c, status, drq, intrq, done, us);
}

void __not_in_flash_func(wd177x_fire)(t_WD177x *c)
{
    if (!c->armed)
        return;
    c->armed  = 0;
    c->status = c->armedStatus;
    if (c->armedDone)
    {
        c->status &= (uint8_t) ~WD177X_ST_BUSY;
        c->motorOffUs = wd_now(c) + 9u * REV_US;
        wd_setPhase(c, WD177X_PH_IDLE);
    }
    wd177x_trace(c, WD177X_TR_STATUS, c->status, 0);
    if (c->armedDrq)
        c->lastDrqUs = wd_now(c);
    wd_setDrq(c, c->armedDrq);
    if (c->armedIntrq)
        wd_setIntrq(c, 1);
}

// Completion of the running command with the given status bits (type form already chosen).
static void __not_in_flash_func(wd_complete)(t_WD177x *c, uint8_t bits)
{
    uint8_t st;
    if (c->type == 1)
        st = wd_typeIStatus(c, bits);
    else
    {
        st = (uint8_t) (bits & (WD177X_ST_LOSTDATA | WD177X_ST_CRC | WD177X_ST_RNF | WD177X_ST_RECTYPE | WD177X_ST_WP));
        st |= wd_b7(c);
    }
    if (bits & WD177X_ST_RNF) c->rnf++;
    if (bits & (WD177X_ST_CRC | WD177X_ST_RNF | WD177X_ST_LOSTDATA))
    {
        c->errors++;
        wd177x_trace(c, WD177X_TR_ERR, bits, 0);
    }
    c->sectorPtr    = NULL;
    c->waitingMedia = 0;
    wd_arm(c, st, 0, 1, 1);
}

// Mechanical delay helper: push busyUntilUs by 'us' (mechanical timing only).
static inline void __not_in_flash_func(wd_delay)(t_WD177x *c, uint32_t us)
{
    uint64_t now = wd_now(c);
    if (c->busyUntilUs < now) c->busyUntilUs = now;
    if (c->speed) c->busyUntilUs += us;
}

// A delay that applies in BOTH timing modes: protocol time the hosts' drivers depend on.
static inline void __not_in_flash_func(wd_delayAlways)(t_WD177x *c, uint32_t us)
{
    uint64_t now = wd_now(c);
    if (c->busyUntilUs < now) c->busyUntilUs = now;
    c->busyUntilUs += us;
}

static inline bool __not_in_flash_func(wd_due)(t_WD177x *c) { return (wd_now(c) >= c->busyUntilUs); }

// Motor on for a command; h=0 with the motor off waits for the spin-up (6 revolutions).
static void __not_in_flash_func(wd_motorStart)(t_WD177x *c)
{
    if (c->variant == WD177X_2797)
        return;                                       // the 279x has no motor control: the host latch has it.
    if (!c->motorOn)
    {
        c->motorOn   = 1;
        c->lastRevUs = wd_now(c);
        if (!c->fH)
            wd_delay(c, 6u * REV_US);
    }
}

// CRC-16/CCITT (x^16 + x^12 + x^5 + 1), as the chip computes over address marks and fields.
static inline void __not_in_flash_func(wd_crcByte)(t_WD177x *c, uint8_t v)
{
    uint16_t crc = c->crc ^ ((uint16_t) v << 8);
    for (int i = 0; i < 8; i++)
        crc = (uint16_t) ((crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1));
    c->crc = crc;
}

// ---------------------------------------------------------------------------------------------------
// Media access.
// ---------------------------------------------------------------------------------------------------
// Geometry of the track under the head in the selected density. False = unformatted / wrong density.
static bool __not_in_flash_func(wd_trackHere)(t_WD177x *c)
{
    uint8_t spt, sz, first, mfm;
    if (!c->media->ready(c->media->ctx, c->drive))
        return (false);
    if (!c->media->track(c->media->ctx, c->drive, c->side, c->headTrack[c->drive], &spt, &sz, &first, &mfm))
        return (false);
    if ((mfm ? 1u : 0u) != (c->mfm ? 1u : 0u))
        return (false);                               // IDs are unreadable in the other density.
    c->spt = spt; c->sizeCode = (uint8_t) (sz & 3); c->firstSec = first; c->trkMfm = mfm;
    c->sectorLen = (uint16_t) (128u << c->sizeCode);
    return (true);
}

// The ID field for the TRACK/SECTOR registers exists on this track?
static inline bool __not_in_flash_func(wd_idMatch)(t_WD177x *c)
{
    return (c->track == c->headTrack[c->drive] && c->sector >= c->firstSec && c->sector < (uint8_t) (c->firstSec + c->spt));
}

static int __not_in_flash_func(wd_mapSector)(t_WD177x *c, bool forWrite)
{
    uint8_t *p = NULL;
    int r = c->media->sector(c->media->ctx, c->drive, c->side, c->headTrack[c->drive], c->sector, forWrite, &p);
    c->sectorPtr    = (r == WD177X_MEDIA_READY) ? p : NULL;
    c->waitingMedia = (r == WD177X_MEDIA_PENDING) ? 1u : 0u;
    return (r);
}

// ---------------------------------------------------------------------------------------------------
// Command engine.
// ---------------------------------------------------------------------------------------------------
// Type I body after spin-up: move the head, then settle/verify.
static void __not_in_flash_func(wd_typeIMove)(t_WD177x *c)
{
    uint8_t  cmdHi  = (uint8_t) (c->cmd >> 4);
    uint8_t  d      = c->drive;
    uint32_t steps  = 0;
    switch (cmdHi)
    {
        case 0x0:                                     // Restore: step out to TR00, track register = 0.
            steps = c->headTrack[d];
            c->headTrack[d] = 0;
            c->track  = 0;
            c->stepIn = 0;
            break;
        case 0x1:                                     // Seek: track register -> data register.
        {
            uint8_t target = c->data;
            steps = (target > c->track) ? (uint32_t) (target - c->track) : (uint32_t) (c->track - target);
            c->stepIn = (uint8_t) (target > c->track ? 1 : 0);
            // The head moves by the same delta as the track register (the chip has no absolute
            // position sense): if the register was stale the head lands off-track, as it would.
            int32_t head = (int32_t) c->headTrack[d] + (c->stepIn ? (int32_t) steps : -(int32_t) steps);
            if (head < 0) head = 0;
            if (head > 255) head = 255;
            c->headTrack[d] = (uint8_t) head;
            c->track = target;
            break;
        }
        case 0x2: case 0x3:                           // Step (last direction).
        case 0x4: case 0x5:                           // Step-in.
        case 0x6: case 0x7:                           // Step-out.
        {
            if (cmdHi >= 0x4) c->stepIn = (uint8_t) (cmdHi <= 0x5 ? 1 : 0);
            steps = 1;
            if (c->stepIn) { if (c->headTrack[d] < 255) c->headTrack[d]++; }
            else           { if (c->headTrack[d] > 0)   c->headTrack[d]--; }
            if (c->fU)
            {
                if (c->stepIn) c->track++;
                else if (c->track) c->track--;
            }
            break;
        }
        default: break;
    }
    if (steps)
        wd_delay(c, steps * wd_stepUs(c));
    if (c->variant != WD177X_2797)
        c->pendingStatus |= WD177X_ST_SPINUP;         // the spin-up sequence completed (279x: head loaded, not reported).
    if (c->fV)
    {
        wd_delay(c, wd_settleUs(c));
        wd_setPhase(c, WD177X_PH_SETTLE);
    }
    else
        wd_setPhase(c, WD177X_PH_DONE);
}

// Type I verify: an ID with the track register's number must pass within 5 revolutions.
static void __not_in_flash_func(wd_typeIVerify)(t_WD177x *c)
{
    uint8_t bits = (c->variant == WD177X_2797) ? 0 : WD177X_ST_SPINUP;
    if (!wd_trackHere(c) || c->headTrack[c->drive] != c->track)
    {
        wd_delay(c, 5u * REV_US);
        bits |= WD177X_ST_SEEKERR;
    }
    c->pendingStatus = bits;
    wd_setPhase(c, WD177X_PH_DONE);
}

static void __not_in_flash_func(wd_start)(t_WD177x *c, uint8_t cmd)
{
    c->cmd = cmd;
    c->cmdCount++;
    c->cmdHist[cmd >> 4]++;
    wd177x_trace(c, WD177X_TR_CMD, cmd, (uint16_t) ((c->track << 8) | c->sector));
    c->status       = WD177X_ST_BUSY;             // BUSY at once; everything else cleared.
    c->pendingStatus = 0;
    c->armed        = 0;
    c->sectorPtr    = NULL;
    c->waitingMedia = 0;
    c->byteIdx      = 0;
    c->sectorsDone  = 0;
    c->busyUntilUs  = wd_now(c);
    c->lastDrqUs    = 0;
    wd_setIntrq(c, 0);
    wd_setDrq(c, 0);
    c->fH    = (uint8_t) ((cmd & 0x08) ? 1 : 0);
    c->fV    = (uint8_t) ((cmd & 0x04) ? 1 : 0);
    c->fU    = (uint8_t) ((cmd & 0x10) ? 1 : 0);
    c->fRate = (uint8_t) (cmd & 0x03);
    c->fM    = (uint8_t) ((cmd & 0x10) ? 1 : 0);
    c->fE    = (uint8_t) ((cmd & 0x04) ? 1 : 0);
    c->fA0   = (uint8_t) (cmd & 0x01);
    if ((cmd & 0x80) == 0)
    {
        c->type = 1;
        wd_motorStart(c);
        wd_setPhase(c, WD177X_PH_SPINUP);            // the tick continues when due.
        return;
    }
    if ((cmd & 0xF0) == 0xD0)
        return;                                       // handled by the caller.
    c->type = ((cmd & 0xF0) == 0xC0 || (cmd & 0xF0) == 0xE0 || (cmd & 0xF0) == 0xF0) ? 3 : 2;
    if (c->variant == WD177X_2797)
        wd177x_setSide(c, (uint8_t) ((cmd >> 1) & 1));   // U: the SSO output selects the side.
    wd_motorStart(c);
    if (c->fE)
        wd_delay(c, wd_settleUs(c));
    wd_setPhase(c, WD177X_PH_SPINUP);
}

// After spin-up/settle: locate the track (and sector) and begin the transfer.
static void __not_in_flash_func(wd_locate)(t_WD177x *c)
{
    uint8_t hi = (uint8_t) (c->cmd & 0xF0);
    // A WD279x Write Track needs a disc, not a formatted track (blank media, or a side / cylinder the image
    // does not have yet, which the media's format() may add). The 177x hosts keep the formatted-track check.
    bool blankOk = (c->variant == WD177X_2797 && hi == 0xF0 && c->media->ready(c->media->ctx, c->drive));
    if (!blankOk && !wd_trackHere(c))
    {
        wd_delay(c, 5u * REV_US);
        c->pendingStatus = WD177X_ST_RNF;
        wd_setPhase(c, WD177X_PH_DONE);
        return;
    }
    if (hi == 0xC0)                                   // Read Address: the next ID field passing.
    {
        uint8_t d   = c->drive;
        uint8_t idx = (uint8_t) (c->idRotate[d] % c->spt);
        c->idRotate[d]++;
        c->idField[0] = c->headTrack[d];
        c->idField[1] = c->side;
        c->idField[2] = (uint8_t) (c->firstSec + idx);
        c->idField[3] = c->sizeCode;
        c->crc = 0xFFFF;
        if (c->mfm) { wd_crcByte(c, 0xA1); wd_crcByte(c, 0xA1); wd_crcByte(c, 0xA1); }
        wd_crcByte(c, 0xFE);
        for (int i = 0; i < 4; i++) wd_crcByte(c, c->idField[i]);
        c->idField[4] = (uint8_t) (c->crc >> 8);
        c->idField[5] = (uint8_t) c->crc;
        c->sector = c->idField[0];                    // datasheet: track address -> sector register.
        c->byteIdx = 0;
        wd_setPhase(c, WD177X_PH_READADDR);
        c->data = c->idField[0];
        c->bytesOut++;
        wd_arm(c, WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c), 1, 0, 0);
        return;
    }
    if (hi == 0xE0)                                   // Read Track: raw track from the index.
    {
        c->rtSec = 0; c->rtField = 0; c->rtPos = 0; c->rtTotal = 0;
        c->rtPre = c->mfm ? 146u : 73u;               // index gap incl. the index address mark.
        wd_setPhase(c, WD177X_PH_READTRACK);
        c->waitingMedia = 1;                          // the tick fetches the first sector...
        c->rtStall      = 1;                          // ...then streams the first byte.
        return;
    }
    if (hi == 0xF0)                                   // Write Track: the host streams the raw track.
    {
        if (c->media->writeProtected(c->media->ctx, c->drive))
        {
            c->pendingStatus = WD177X_ST_WP;
            wd_setPhase(c, WD177X_PH_DONE);
            return;
        }
        c->fmtState = 0; c->fmtIdCount = 0; c->fmtIdPos = 0; c->fmtBytes = 0; c->fmtDataLeft = 0;
        c->fmtHaveFill = 0; c->fmtFill = 0xE5; c->fmtStartUs = wd_now(c);
        wd_setPhase(c, WD177X_PH_WRITETRACK);
        wd_arm(c, WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c), 1, 0, 0);
        return;
    }
    // Type II: the ID must match TRACK/SECTOR.
    if (!wd_idMatch(c))
    {
        wd_delay(c, 5u * REV_US);
        c->pendingStatus = WD177X_ST_RNF;
        wd_setPhase(c, WD177X_PH_DONE);
        return;
    }
    bool write = (hi == 0xA0 || hi == 0xB0);
    if (write && c->media->writeProtected(c->media->ctx, c->drive))
    {
        c->pendingStatus = WD177X_ST_WP;
        wd_setPhase(c, WD177X_PH_DONE);
        return;
    }
    if (c->speed)                                     // rotational wait for the sector to come round.
    {
        uint64_t t = c->busyUntilUs > wd_now(c) ? c->busyUntilUs : wd_now(c);
        uint64_t inRev  = (t - c->lastRevUs) % REV_US;
        uint64_t target = ((uint64_t) (c->sector - c->firstSec) * REV_US) / c->spt;
        c->busyUntilUs = t + ((target >= inRev) ? (target - inRev) : (REV_US - inRev + target));
    }
    wd_setPhase(c, write ? WD177X_PH_WRITE : WD177X_PH_READ);
    c->waitingMedia = 1;                              // the tick maps the sector when due and starts.
}

// Begin streaming the mapped sector (read: first byte; write: first DRQ). The first sector of a
// command follows at once (the host has waited for the seek/settle already); a continuation sector
// of a multi-sector command arrives after the inter-sector gap.
static void __not_in_flash_func(wd_startSector)(t_WD177x *c)
{
    c->byteIdx = 0;
    uint8_t base = (uint8_t) (WD177X_ST_BUSY | wd_b7(c));
    if (c->phase == WD177X_PH_READ)
    {
        c->data = c->sectorPtr ? c->sectorPtr[0] : 0xFF;
        c->byteIdx = 1;
        c->bytesOut++;
    }
    wd_armT(c, (uint8_t) (base | WD177X_ST_DRQ), 1, 0, 0, c->sectorsDone ? INTER_SECTOR_US : wd_byteUs(c));
}

// Next sector of a multi-sector command, or completion.
static void __not_in_flash_func(wd_sectorDone)(t_WD177x *c)
{
    if (!c->fM)
    {
        wd_complete(c, c->pendingStatus);
        return;
    }
    c->sector++;
    c->sectorsDone++;
    if (!wd_idMatch(c))
    {
        // Past the last sector: the real chip hunts for the ID for 5 revolutions before RECORD NOT
        // FOUND, and the DFSs end their multi-sector transfers with a Force Interrupt well inside that
        // (the Watford DDFS within ~250us of the last byte). Unthrottled: still a few ms, so that
        // Force Interrupt arrives first and no spurious RNF reaches the host.
        if (c->speed) wd_delay(c, 5u * REV_US); else wd_delayAlways(c, 2u * INTER_SECTOR_US);
        c->pendingStatus |= WD177X_ST_RNF;
        wd_setPhase(c, WD177X_PH_DONE);
        return;
    }
    c->waitingMedia = 1;                              // map the next sector from the tick.
    c->sectorPtr    = NULL;
}

// Read Track byte generator: index gap, then per sector [sync][IDAM][id][crc][gap][sync][DAM][data][crc][gap],
// then filler to the end of the revolution. Returns the byte at the current position and advances.
static uint8_t __not_in_flash_func(wd_readTrackByte)(t_WD177x *c)
{
    // Field table per sector: {kind, length}. kind: 0 fill(gapByte) 1 zeros 2 sync 3 IDAM 4 ID 5 CRC 6 DAM 7 DATA.
    static const uint8_t mfmFields[][2] = {{1, 12}, {2, 3}, {3, 1}, {4, 4}, {5, 2}, {0, 22}, {1, 12}, {2, 3}, {6, 1}, {7, 0}, {5, 2}, {0, 24}};
    static const uint8_t fmFields[][2]  = {{1, 6}, {3, 1}, {4, 4}, {5, 2}, {0, 11}, {1, 6}, {6, 1}, {7, 0}, {5, 2}, {0, 27}};
    const uint8_t (*f)[2] = c->mfm ? mfmFields : fmFields;
    uint8_t nFields = c->mfm ? 12 : 10;
    uint8_t gap = c->mfm ? 0x4E : 0xFF;
    uint8_t v = gap;
    c->rtTotal++;
    if (c->rtPre)
    {
        c->rtPre--;
        return (gap);
    }
    if (c->rtSec >= c->spt)
        return (gap);                                 // gap 4b to the index.
    uint8_t kind = f[c->rtField][0];
    uint16_t len = f[c->rtField][1];
    if (kind == 7) len = c->sectorLen;
    switch (kind)
    {
        case 0: v = gap; break;
        case 1: v = 0x00; break;
        case 2: v = 0xA1; if (c->rtPos == 0) c->crc = 0xFFFF; wd_crcByte(c, v); break;
        case 3: v = 0xFE; if (!c->mfm) c->crc = 0xFFFF; wd_crcByte(c, v); break;
        case 4:
            v = (c->rtPos == 0) ? c->headTrack[c->drive] : (c->rtPos == 1) ? c->side :
                (c->rtPos == 2) ? (uint8_t) (c->firstSec + c->rtSec) : c->sizeCode;
            wd_crcByte(c, v);
            break;
        case 5: v = (c->rtPos == 0) ? (uint8_t) (c->crc >> 8) : (uint8_t) c->crc; break;
        case 6: v = 0xFB; if (!c->mfm) c->crc = 0xFFFF; wd_crcByte(c, v); break;
        case 7: v = c->sectorPtr ? c->sectorPtr[c->rtPos] : 0xE5; wd_crcByte(c, v); break;
        default: break;
    }
    c->rtPos++;
    if (c->rtPos >= len)
    {
        c->rtPos = 0;
        c->rtField++;
        if (c->rtField >= nFields)
        {
            c->rtField = 0;
            c->rtSec++;
            c->sectorPtr = NULL;                      // next sector mapped from the tick.
            if (c->rtSec < c->spt) c->waitingMedia = 1;
        }
    }
    return (v);
}

// Write Track decoder: one raw byte from the host.
static void __not_in_flash_func(wd_writeTrackByte)(t_WD177x *c, uint8_t v)
{
    c->fmtBytes++;
    if (c->fmtState == 1)                             // inside an ID field.
    {
        c->fmtIdBuf[c->fmtIdPos++] = v;
        if (c->fmtIdPos >= 4)
        {
            if (c->fmtIdCount < WD177X_FMT_MAX_IDS) c->fmtIds[c->fmtIdCount++] = c->fmtIdBuf[2];
            c->sizeCode  = (uint8_t) (c->fmtIdBuf[3] & 3);
            c->sectorLen = (uint16_t) (128u << c->sizeCode);
            c->fmtState  = 0;
        }
        return;
    }
    if (c->fmtState == 2)                             // inside a data field.
    {
        if (!c->fmtHaveFill) { c->fmtFill = v; c->fmtHaveFill = 1; }
        if (--c->fmtDataLeft == 0) c->fmtState = 0;
        return;
    }
    if (c->mfm)
    {
        if (v == 0xF5 || v == 0xF6) return;           // A1 / C2 sync (CRC preset).
    }
    if (v == 0xF7) { c->fmtBytes++; return; }         // two CRC bytes.
    if (v == 0xFE) { c->fmtState = 1; c->fmtIdPos = 0; return; }
    if (v == 0xFB || v == 0xF8)
    {
        c->fmtState = 2;
        c->fmtDataLeft = c->sectorLen ? c->sectorLen : 256u;
        return;
    }
    // FC index mark and gap bytes: nothing to do.
}

static void __not_in_flash_func(wd_finishFormat)(t_WD177x *c)
{
    bool ok = c->media->format(c->media->ctx, c->drive, c->side, c->headTrack[c->drive], c->fmtIdCount, c->fmtIds,
                               c->sizeCode, c->fmtFill, c->mfm);
    c->bytesIn += c->fmtBytes;
    c->formats++;
    wd_complete(c, ok ? 0 : WD177X_ST_RECTYPE);      // write fault when the media refuses.
}

// Force Interrupt.
static void __not_in_flash_func(wd_forceInterrupt)(t_WD177x *c, uint8_t cmd)
{
    c->cmdCount++;
    c->cmdHist[0xD]++;
    wd177x_trace(c, WD177X_TR_CMD, cmd, 0);
    bool wasBusy = (c->status & WD177X_ST_BUSY) != 0;
    c->armed = 0;
    c->waitingMedia = 0;
    c->sectorPtr = NULL;
    if (wasBusy)
    {
        c->status &= (uint8_t) ~WD177X_ST_BUSY;      // terminate; status keeps the type form.
        c->motorOffUs = wd_now(c) + 9u * REV_US;
        wd_setPhase(c, WD177X_PH_IDLE);
    }
    else
    {
        c->type   = 1;                                // no command: Type I status form.
        c->status = wd_typeIStatus(c, 0);
    }
    wd_setDrq(c, 0);
    if (cmd & 0x08)
        wd_setIntrq(c, 1);                            // immediate interrupt.
    else if (cmd & 0x04)
        c->indexIntUs = wd_now(c) + (c->speed ? (REV_US - ((wd_now(c) - c->lastRevUs) % REV_US)) : 1000u);
    c->cmd = cmd;
}

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void wd177x_init(t_WD177x *c, const t_WD177xMedia *media, uint8_t variant, uint8_t speed)
{
    memset(c, 0, sizeof(*c));
    c->media   = media;
    c->variant = variant;
    c->speed   = speed;
    c->sector  = 1;
    c->stepIn  = 1;
    c->type    = 1;
    c->sectorLen = 256;
}

void wd177x_reset(t_WD177x *c)
{
    c->status = 0; c->track = 0; c->sector = 1; c->data = 0; c->cmd = 0x03;   // Restore is issued at reset.
    c->type = 1; c->phase = WD177X_PH_IDLE;
    c->armed = 0; c->waitingMedia = 0; c->sectorPtr = NULL;
    c->busyUntilUs = 0; c->indexIntUs = 0;
    c->stepIn = 1;
    wd_setIntrq(c, 0);
    wd_setDrq(c, 0);
    wd177x_trace(c, WD177X_TR_PHASE, WD177X_PH_IDLE, 0xFF);
}

void wd177x_setDrive(t_WD177x *c, uint8_t drive)
{
    drive &= 3;
    if (drive != c->drive) { c->drive = drive; wd177x_trace(c, WD177X_TR_SEL, 0, drive); }
}
void wd177x_setSide(t_WD177x *c, uint8_t side)
{
    side = (uint8_t) (side ? 1 : 0);
    if (side != c->side) { c->side = side; wd177x_trace(c, WD177X_TR_SEL, 1, side); }
}
void wd177x_setDensity(t_WD177x *c, uint8_t mfm)
{
    mfm = (uint8_t) (mfm ? 1 : 0);
    if (mfm != c->mfm) { c->mfm = mfm; wd177x_trace(c, WD177X_TR_SEL, 2, mfm); }
}

void wd177x_setReady(t_WD177x *c, uint8_t ready)
{
    c->notReady = (uint8_t) (ready ? 0 : 1);
}

void __not_in_flash_func(wd177x_setMotor)(t_WD177x *c, uint8_t on)
{
    if (c->variant != WD177X_2797)
        return;
    on = (uint8_t) (on ? 1 : 0);
    if (on && !c->motorOn)
        c->lastRevUs = wd_now(c);
    c->motorOn = on;
}

uint8_t __not_in_flash_func(wd177x_read)(t_WD177x *c, uint8_t reg)
{
    switch (reg & 3)
    {
        case WD177X_REG_CMD_STATUS:
        {
            uint8_t st = c->status;
            if (c->type == 1 && !(st & WD177X_ST_BUSY))
                st = wd_typeIStatus(c, st);           // live TR00 / INDEX / MOTOR / WP.
            else
            {
                st = (uint8_t) ((st & ~(WD177X_ST_MOTOR | WD177X_ST_DRQ)) | wd_b7(c) | (c->drq ? WD177X_ST_DRQ : 0));
                if (c->type == 1) st = (uint8_t) ((st & ~WD177X_ST_DRQ) | (wd_indexPulse(c) ? WD177X_ST_INDEX : 0));
            }
            wd_setIntrq(c, 0);                        // reading status clears INTRQ.
            wd177x_trace(c, WD177X_TR_STATUS, st, 1);
            return (st);
        }
        case WD177X_REG_TRACK:  return (c->track);
        case WD177X_REG_SECTOR: return (c->sector);
        default:
        {
            uint8_t v = c->data;
            if (c->drq)
            {
                wd_setDrq(c, 0);
                wd177x_trace(c, WD177X_TR_DATA_RD, v, c->byteIdx);
                if (c->phase == WD177X_PH_READ && c->sectorPtr)
                {
                    if (c->byteIdx < c->sectorLen)
                    {
                        c->data = c->sectorPtr[c->byteIdx++];
                        c->bytesOut++;
                        wd_arm(c, (uint8_t) (WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c)), 1, 0, 0);
                    }
                    else
                        wd_sectorDone(c);
                }
                else if (c->phase == WD177X_PH_READADDR)
                {
                    c->byteIdx++;
                    if (c->byteIdx < 6)
                    {
                        c->data = c->idField[c->byteIdx];
                        c->bytesOut++;
                        wd_arm(c, (uint8_t) (WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c)), 1, 0, 0);
                    }
                    else
                        wd_complete(c, c->pendingStatus);
                }
                else if (c->phase == WD177X_PH_READTRACK)
                {
                    if (c->rtTotal >= wd_trackLen(c))
                        wd_complete(c, c->pendingStatus);
                    else if (c->waitingMedia && c->rtSec < c->spt && c->rtField >= (c->mfm ? 9 : 7))
                        c->rtStall = 1;               // data field of a sector still being fetched: the tick resumes.
                    else
                    {
                        c->data = wd_readTrackByte(c);
                        c->bytesOut++;
                        wd_arm(c, (uint8_t) (WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c)), 1, 0, 0);
                    }
                }
            }
            return (v);
        }
    }
}

void __not_in_flash_func(wd177x_write)(t_WD177x *c, uint8_t reg, uint8_t v)
{
    switch (reg & 3)
    {
        case WD177X_REG_CMD_STATUS:
            if ((v & 0xF0) == 0xD0) { wd_forceInterrupt(c, v); return; }
            if (c->status & WD177X_ST_BUSY) { wd177x_trace(c, WD177X_TR_ERR, 0xBB, v); return; }   // ignored while busy.
            wd_start(c, v);
            return;
        case WD177X_REG_TRACK:
            if (!(c->status & WD177X_ST_BUSY)) c->track = v;
            wd177x_trace(c, WD177X_TR_REG_WR, 1, v);
            return;
        case WD177X_REG_SECTOR:
            if (!(c->status & WD177X_ST_BUSY)) c->sector = v;
            wd177x_trace(c, WD177X_TR_REG_WR, 2, v);
            return;
        default:
            c->data = v;
            if (!c->drq)
            {
                wd177x_trace(c, WD177X_TR_REG_WR, 3, v);  // plain data register load (seek target).
                return;
            }
            wd_setDrq(c, 0);
            wd177x_trace(c, WD177X_TR_DATA_WR, v, c->byteIdx);
            c->bytesIn++;
            if (c->phase == WD177X_PH_WRITE && c->sectorPtr)
            {
                c->sectorPtr[c->byteIdx++] = v;
                if (c->byteIdx < c->sectorLen)
                    wd_arm(c, (uint8_t) (WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c)), 1, 0, 0);
                else
                {
                    c->media->dirty(c->media->ctx, c->drive, c->side, c->headTrack[c->drive], c->sector);
                    if (c->fA0) c->pendingStatus |= WD177X_ST_RECTYPE;
                    wd_sectorDone(c);
                }
            }
            else if (c->phase == WD177X_PH_WRITETRACK && !(c->armed && c->armedDone))
            {
                // (Not once the index has ended the format: a byte the host loads between that and the
                // completion firing must not re-arm the chip - it would format the track again.)
                wd_writeTrackByte(c, v);
                if (c->fmtBytes >= wd_trackLen(c))
                    wd_finishFormat(c);
                else
                    wd_arm(c, (uint8_t) (WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c)), 1, 0, 0);
            }
            return;
    }
}

void __not_in_flash_func(wd177x_tick)(t_WD177x *c)
{
    uint64_t now = wd_now(c);
    if (c->indexIntUs && now >= c->indexIntUs)
    {
        c->indexIntUs = 0;
        wd_setIntrq(c, 1);
    }
    if (c->motorOn && c->phase == WD177X_PH_IDLE && now >= c->motorOffUs && c->variant != WD177X_2797)
        c->motorOn = 0;
    if (c->phase == WD177X_PH_IDLE || c->armed)
        return;
    if (c->phase == WD177X_PH_WRITETRACK)
    {
        // The index pulse ends the format whatever the host streamed (mechanical: one revolution;
        // unthrottled: a wall-clock revolution as the backstop for a host that writes too little).
        if (now - c->fmtStartUs >= REV_US)
            wd_finishFormat(c);
        return;
    }
    if (!wd_due(c))
        return;
    switch (c->phase)
    {
        case WD177X_PH_SPINUP:
            if (c->type == 1) wd_typeIMove(c);
            else { wd_setPhase(c, WD177X_PH_LOCATE); }
            break;
        case WD177X_PH_SEEK:
            wd_setPhase(c, c->fV ? WD177X_PH_SETTLE : WD177X_PH_DONE);
            break;
        case WD177X_PH_SETTLE:
            wd_typeIVerify(c);
            break;
        case WD177X_PH_LOCATE:
            wd_locate(c);
            break;
        case WD177X_PH_READ:
        case WD177X_PH_WRITE:
            if (c->waitingMedia)
            {
                int r = wd_mapSector(c, c->phase == WD177X_PH_WRITE);
                if (r == WD177X_MEDIA_READY)       wd_startSector(c);
                else if (r == WD177X_MEDIA_NOTFOUND) { c->pendingStatus |= WD177X_ST_RNF; wd_setPhase(c, WD177X_PH_DONE); }
                else if (r == WD177X_MEDIA_ERROR)    { c->pendingStatus |= WD177X_ST_CRC; wd_setPhase(c, WD177X_PH_DONE); }
            }
            break;
        case WD177X_PH_READTRACK:
            if (c->waitingMedia)
            {
                uint8_t saveSector = c->sector;
                c->sector = (uint8_t) (c->firstSec + c->rtSec);
                int r = wd_mapSector(c, false);
                c->sector = saveSector;
                if (r == WD177X_MEDIA_READY || r == WD177X_MEDIA_NOTFOUND || r == WD177X_MEDIA_ERROR)
                {
                    c->waitingMedia = 0;
                    if (r != WD177X_MEDIA_READY) c->sectorPtr = NULL;   // stream a fill data field.
                    if (c->rtStall)
                    {
                        c->rtStall = 0;
                        c->data = wd_readTrackByte(c);
                        c->bytesOut++;
                        wd_arm(c, (uint8_t) (WD177X_ST_BUSY | WD177X_ST_DRQ | wd_b7(c)), 1, 0, 0);
                    }
                }
            }
            break;
        case WD177X_PH_DONE:
            wd_complete(c, c->pendingStatus);
            break;
        default:
            break;
    }
}
