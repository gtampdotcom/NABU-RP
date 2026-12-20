/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            WD177x.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Western Digital WD1770 / WD1772 / WD1773 Floppy Disk Controller - host-independent
//                  chip model.
//
//                  Modelled from the WD1770/72/73 datasheet: the four registers (command/status, track,
//                  sector, data), the Type I (restore, seek, step, step-in, step-out with h/V/u/r1r0
//                  flags), Type II (read/write sector with m/h/E/P/a0 flags, multi-sector), Type III
//                  (read address, read track, write track = format) and Type IV (force interrupt)
//                  commands, the per-type status register semantics, DRQ/INTRQ outputs, motor control
//                  (spin-up, 9-revolution spin-down), the index pulse and the FM/MFM (DDEN) distinction.
//
//                  It is a DEVICE: the host glue supplies the media (track geometry, sector pointers,
//                  write-protect, formatting), the clock, the drive/side/density selections (which on
//                  every host come from an external latch - the chip has no drive select pins) and
//                  what to do with INTRQ and DRQ (the BBC ORs them onto /NMI). Register numbers are the
//                  chip's A1/A0, so any host maps its own decode onto them.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//                  Oct 2026 v1.1 - WD2797 variant (the DragonDOS controller): status bit 7 is NOT READY
//                                  (the host's READY pin) instead of MOTOR ON, no spin-up and no motor
//                                  timeout (the drive motor is the host latch's), the side comes from the
//                                  command's U bit (SSO) for Type II/III, Type I bit 5 (head loaded) is not
//                                  reported, and the bytes of a transfer follow the disc's byte clock
//                                  (one byte time after the previous DRQ, not after the host's access).
//                                  The 1770/1772/1773 behaviour is unchanged.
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
#ifndef WD177X_H
#define WD177X_H

#include <stdint.h>
#include <stdbool.h>

// Register numbers (A1 A0).
#define WD177X_REG_CMD_STATUS 0
#define WD177X_REG_TRACK      1
#define WD177X_REG_SECTOR     2
#define WD177X_REG_DATA       3

// Variants (step rates / settle time differ).
#define WD177X_1770 0
#define WD177X_1772 1
#define WD177X_1773 2
#define WD177X_2797 3              // WD2797 (1MHz-clocked, as on DragonDOS): see the History note.

// Status register bits (meaning depends on the last command type - see the datasheet).
#define WD177X_ST_BUSY      0x01
#define WD177X_ST_INDEX     0x02   // Type I: index pulse.
#define WD177X_ST_DRQ       0x02   // Type II/III: data request.
#define WD177X_ST_TRACK0    0x04   // Type I.
#define WD177X_ST_LOSTDATA  0x04   // Type II/III.
#define WD177X_ST_CRC       0x08
#define WD177X_ST_SEEKERR   0x10   // Type I.
#define WD177X_ST_RNF       0x10   // Type II/III: record not found.
#define WD177X_ST_SPINUP    0x20   // Type I: spin-up completed.
#define WD177X_ST_RECTYPE   0x20   // Type II read: deleted data mark; write: write fault.
#define WD177X_ST_WP        0x40
#define WD177X_ST_MOTOR     0x80
#define WD177X_ST_NOTREADY  0x80   // WD279x: bit 7 is NOT READY (the READY pin inverted).

// Media answers for sector lookups.
#define WD177X_MEDIA_READY     0   // *ptr valid.
#define WD177X_MEDIA_PENDING   1   // host is fetching - the chip waits (busy) and asks again from its tick.
#define WD177X_MEDIA_NOTFOUND  2   // no such sector on this track.
#define WD177X_MEDIA_ERROR     3   // read failure (reported as a data CRC error).

// What the host provides. Every callback runs in the host's bus-handler/tick context (Core 1):
// RAM-resident, no printing.
typedef struct
{
    void    *ctx;
    bool     (*ready)(void *ctx, uint8_t drive);                       // a disc is in the drive (index pulses present).
    bool     (*writeProtected)(void *ctx, uint8_t drive);
    // Geometry of the formatted track under the head: sectors per track, sector length code
    // (0=128 1=256 2=512 3=1024), first sector id, recording mode (1 = MFM double density, 0 = FM).
    // False = no formatted track there (unformatted / beyond the media / empty drive).
    bool     (*track)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t *spt, uint8_t *sizeCode,
                      uint8_t *firstSec, uint8_t *mfm);
    // Sector data pointer (sector length bytes).
    int      (*sector)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec, bool forWrite, uint8_t **ptr);
    void     (*dirty)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t sec);   // sector was written.
    // Write Track result: the track was formatted with 'count' sectors (ids[] = sector numbers in
    // the order written, all of 'sizeCode'), data fill byte 'fill', in FM or MFM. False = the media
    // cannot take that layout (reported as a write fault).
    bool     (*format)(void *ctx, uint8_t drive, uint8_t side, uint8_t track, uint8_t count, const uint8_t *ids,
                       uint8_t sizeCode, uint8_t fill, uint8_t mfm);
    void     (*setIntrq)(void *ctx, bool level);                       // INTRQ pin level.
    void     (*setDrq)(void *ctx, bool level);                         // DRQ pin level.
    uint64_t (*nowUs)(void *ctx);
    // Byte timer: the chip has a status change ready (data request / completion) and asks the host
    // to call wd177x_fire() 'us' microseconds later. Status, DRQ and INTRQ change together at the
    // fire, never from inside the host's interrupt handler. A host without a fine timer may call
    // wd177x_fire() immediately (safe for level-interrupt hosts).
    void     (*arm)(void *ctx, uint16_t us);
} t_WD177xMedia;

#define WD177X_FMT_MAX_IDS 32

// Chip state - the host owns one per chip instance.
typedef struct
{
    const t_WD177xMedia *media;
    uint8_t  variant, speed;           // speed: 0 = unthrottled, 1 = datasheet/mechanical timing.
    // Registers.
    uint8_t  status, track, sector, data, cmd;
    // External selections (host latch).
    uint8_t  drive, side, mfm;
    // Mechanics.
    uint8_t  headTrack[4];             // physical head position per drive.
    uint8_t  stepIn;                   // last step direction (1 = towards higher tracks).
    uint8_t  motorOn;
    uint64_t motorOffUs;               // spin-down deadline (9 revolutions after the last command).
    uint64_t lastRevUs;                // index model: start of the current revolution.
    uint8_t  idRotate[4];              // Read Address: which ID passes next.
    // Command engine.
    uint8_t  type;                     // 1..4 (status register form).
    uint8_t  phase;                    // WD177X_PH_*.
    uint8_t  fM, fH, fE, fV, fU, fA0, fRate;
    uint8_t  spt, firstSec, sizeCode, trkMfm;   // geometry of the located track.
    uint8_t  sectorsDone;              // sectors completed by the running multi-sector command.
    uint16_t sectorLen, byteIdx;
    uint8_t *sectorPtr;
    uint8_t  idField[6];               // Read Address assembly.
    uint8_t  pendingStatus;            // status to present at completion (error bits accumulate here).
    uint64_t busyUntilUs;              // timing engine: command may not progress before this.
    uint64_t indexIntUs;               // Force Interrupt on index pulse deadline (0 = none).
    uint8_t  waitingMedia;             // sector() answered PENDING - retry from the tick.
    // Armed (byte-timer) status change.
    uint8_t  armed, armedStatus, armedDrq, armedIntrq, armedDone;
    // Lines.
    uint8_t  intrq, drq;
    // WD279x host pins (unused by the 177x variants): READY low = NOT READY in status bit 7.
    uint8_t  notReady;
    uint64_t lastDrqUs;                // WD279x byte clock: when the last data request rose (0 = none yet).
    // Write Track (format) parser.
    uint8_t  fmtState, fmtIdCount, fmtIdPos, fmtFill, fmtHaveFill;
    uint16_t fmtBytes, fmtDataLeft;
    uint8_t  fmtIds[WD177X_FMT_MAX_IDS];
    uint8_t  fmtIdBuf[4];
    uint64_t fmtStartUs;
    // Read Track generator.
    uint8_t  rtSec, rtField, rtStall;  // rtStall: a data field is due but its sector is still being fetched.
    uint16_t rtPos, rtTotal, rtPre;
    uint16_t crc;
    // Statistics + trace ring (read by the host's reporting path).
    uint32_t cmdCount, bytesIn, bytesOut, intrqs, drqs, errors;
    uint32_t cmdHist[16];              // commands by high nibble (0 restore .. F write track).
    uint32_t rnf, formats;
    volatile uint16_t trHead, trTail;
    uint32_t trace[256];               // [31:24] kind [23:16] a [15:0] b.
    volatile uint8_t trace_on;
} t_WD177x;

// Phases.
enum { WD177X_PH_IDLE = 0, WD177X_PH_SPINUP, WD177X_PH_SEEK, WD177X_PH_SETTLE, WD177X_PH_LOCATE, WD177X_PH_READ,
       WD177X_PH_WRITE, WD177X_PH_READADDR, WD177X_PH_READTRACK, WD177X_PH_WRITETRACK, WD177X_PH_DONE };
// Trace kinds.
enum { WD177X_TR_CMD = 1, WD177X_TR_STATUS, WD177X_TR_REG_WR, WD177X_TR_DATA_RD, WD177X_TR_DATA_WR, WD177X_TR_INTRQ,
       WD177X_TR_DRQ, WD177X_TR_PHASE, WD177X_TR_ERR, WD177X_TR_SEL };

void    wd177x_init(t_WD177x *c, const t_WD177xMedia *media, uint8_t variant, uint8_t speed);
void    wd177x_reset(t_WD177x *c);                         // /MR.
uint8_t wd177x_read(t_WD177x *c, uint8_t reg);             // reg = WD177X_REG_*.
void    wd177x_write(t_WD177x *c, uint8_t reg, uint8_t v);
void    wd177x_tick(t_WD177x *c);                          // timing + pending media (call often, sub-ms).
void    wd177x_fire(t_WD177x *c);                          // the host's byte timer elapsed: apply status + lines.
// The host latch: drive 0-3, side 0/1, density (1 = MFM / double density).
void    wd177x_setDrive(t_WD177x *c, uint8_t drive);
void    wd177x_setSide(t_WD177x *c, uint8_t side);
void    wd177x_setDensity(t_WD177x *c, uint8_t mfm);
// WD279x hosts: the READY pin (DragonDOS ties it high) and the drive motor (the host latch's motor bit;
// the index pulse needs a spinning disc). A 177x controls its motor itself and ignores both.
void    wd177x_setReady(t_WD177x *c, uint8_t ready);
void    wd177x_setMotor(t_WD177x *c, uint8_t on);
void    wd177x_trace(t_WD177x *c, uint8_t kind, uint8_t a, uint16_t b);
const char *wd177x_phaseName(uint8_t phase);

#endif // WD177X_H
