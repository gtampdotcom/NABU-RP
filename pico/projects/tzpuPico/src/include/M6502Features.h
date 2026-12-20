/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6502Features.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Compile-time gates for the hot-path features of the 6502 engine. Each gate defaults
//                  ON (1); building with -DM6502_FEAT_<name>=0 removes that feature's code from the
//                  per-instruction / per-byte paths entirely (not a runtime test). Used to measure what
//                  each feature costs in PHYSICAL mode - see docs/PHYSICAL_SPEED_PLAN.md. A persona
//                  that needs a feature must not be run on an image built with it off.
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
#ifndef M6502FEATURES_H
#define M6502FEATURES_H

// Virtual-device / VIRTUAL interrupt sources (g_m6502VirtIrq, g_m6502DevIrq) in the per-instruction
// IRQ test. Off: only the physical /IRQ line (virtual ACIA/ADLC/FDC/device IRQs never reach the CPU).
#ifndef M6502_FEAT_SOFTIRQ
#define M6502_FEAT_SOFTIRQ     1
#endif
// The two per-instruction device-timer countdowns (devDelay/devDelay2: FDC, Econet byte pacing).
#ifndef M6502_FEAT_DEVTIMER
#define M6502_FEAT_DEVTIMER    1
#endif
// The per-instruction CMOS (65C02/65C12) opcode gate. Off: NMOS only (no Master persona).
#ifndef M6502_FEAT_CMOS
#define M6502_FEAT_CMOS        1
#endif
// The VIRTUAL-mode RAM window tests on every read, write and fetch issue. Off: no VIRTUAL mode.
#ifndef M6502_FEAT_VIRTUAL
#define M6502_FEAT_VIRTUAL     1
#endif
// The on-chip ROM page image (virtual-ROM bytes served from SRAM). Off: virtual ROM reads PSRAM.
#ifndef M6502_FEAT_PAGEIMG
#define M6502_FEAT_PAGEIMG     1
#endif
// The I/O access hook + I/O write snoop tests on the bus paths (VIRTUAL video tracker, 1MHz stretch,
// real-time I/O placement). Off: PHYSICAL "timing locked" and VIRTUAL video tracking do not work.
#ifndef M6502_FEAT_IOHOOK
#define M6502_FEAT_IOHOOK      1
#endif
// The m6502IoKnown() test added to each shadow-serve site. Off: serve sites test only debt + shadow
// (safe for any persona that declares an I/O window - the BBC driver does).
#ifndef M6502_FEAT_SERVEGATE
#define M6502_FEAT_SERVEGATE   1
#endif
// Recent-write fill guard: a bus capture of an address written in the last few ops is never filed
// in the shadow. On the Master, reads straight after a write to the same HAZEL address captured the
// pre-write byte (Oct 14 2026, six stale bytes under MMFS2, none elsewhere in 217M verified reads);
// a byte filed that way is served wrong for ever. Off: fills are unconditional (the Model B's record).
#ifndef M6502_FEAT_WRGUARD
#define M6502_FEAT_WRGUARD     1
#endif

// The MOS 6510 on-chip I/O port ($0000/$0001) test in the out-of-line bus functions (readPhysicalMem,
// writePhysicalMem, readMem, writeMem) and the shadow fill/write: one compare of the address per call,
// nothing in the inlined data-access wrappers. Off: a 6510 persona runs without its port (P0-P5 stay
// inputs, $0000/$0001 are plain bus cycles).
#ifndef M6502_FEAT_PORT6510
#define M6502_FEAT_PORT6510    1
#endif

#endif // M6502FEATURES_H
