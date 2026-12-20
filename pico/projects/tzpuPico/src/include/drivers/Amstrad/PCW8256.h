/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            PCW8256.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Amstrad PCW-8256 / PCW-8512 Persona
//
//                  The PCW-8256 and PCW-8512 are the same machine as the PCW-9512 bar two things:
//                  the printer and the drives.  The gate array, the bootstrap-from-8041 mechanism,
//                  the 16KB banking on F0-F3, the roller RAM display and the uPD765 FDC are all
//                  identical, so the whole of that lives in the shared core in PCW9512.c and this
//                  driver supplies only what differs.  See PCW_VARIANT_* in PCW9512.h.
//
//                  Printer:  DOT MATRIX, not daisy wheel.  It answers on the same ports FC/FD but
//                            with a different status byte and a different command set - a 9512 stub
//                            will not do.  Modelled on JOYCE's JoyceMatrix.cxx.
//                  Drives:   3" CF2 (A: 180K single sided, B: optional 720K) rather than the 9512's
//                            3.5" 720K.  The uPD765 takes its geometry from the disk image, so no
//                            driver change is needed - but a 9512 image will not fit an 8256's drive
//                            on real hardware.
//                  Memory:   256KB (8256) or 512KB (8512).  The driver runs the machine's own DRAM
//                            through the real gate array, so the size is not the driver's business.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef PCW8256_H
#define PCW8256_H

#include "Z80CPU.h"
#include "drivers/Amstrad/PCW9512.h"      // Shared PCW core: t_PCW9512, PCW_VARIANT_*, PCW_InitCommon.

// ---------------------------------------------------------------------------
// Dot matrix controller status bits (port FDh read).
// Reference: JOYCE JoyceMatrix.hxx.  NOTE these do NOT match the 9512's daisy
// wheel bits at the same port - that is the whole reason this driver exists.
// ---------------------------------------------------------------------------
#define MATRIX_FAILED           0x01           // Printer or controller failed.
#define MATRIX_BUSY             0x02           // Busy.
#define MATRIX_PAPER            0x04           // Paper present.
#define MATRIX_FEEDER           0x08           // Sheet feeder present.
#define MATRIX_LCOL             0x10           // NOT at left column (active low - 0 when homed).
#define MATRIX_NOPRINTER        0x20           // No printer connected.
#define MATRIX_READY            0x40           // Printer controller ready.
#define MATRIX_BAIL             0x80           // Bail bar in.

// Standard response to a read of port FCh on a healthy controller (JOYCE).
#define MATRIX_FC_RESPONSE      0xF8

// Head-motion modes (ctrl->mtxMode).
#define MATRIX_MODE_IDLE        0              // Awaiting a command.
#define MATRIX_MODE_LINEFEED    1              // Mid line-feed sequence.
#define MATRIX_MODE_PRINTING    2              // Mid print line.

// Public prototypes.
uint8_t PCW8256_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // PCW8256_H
