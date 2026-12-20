/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            dbghooks.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     CPU-neutral debug-shell contract.
//                  Holds the pieces of the debug shell's interface that are identical for every
//                  emulated CPU: the driver-registered hook table used by the machine-specific
//                  trace and disk-imaging commands, and the sizes of the breakpoint, trace and
//                  corruption structures that each CPU struct embeds.
//
//                  Split out of Z80CPU.h when the debug shell was made CPU-neutral, so that
//                  M6502CPU.h can embed exactly the same debug state and dbgsh.c can work against
//                  one definition rather than a per-CPU copy.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write, extracted from Z80CPU.h.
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

#ifndef DBGHOOKS_H
#define DBGHOOKS_H

#include <stdbool.h>
#include <stdint.h>

// Sizes of the debug state every CPU struct embeds under INCLUDE_DBGSH. Kept here so the two CPU
// headers cannot drift apart — dbgsh.c indexes these arrays without knowing which CPU it is built
// for.
#define DBG_MAX_BP     8       // Maximum simultaneous breakpoints.
#define DBG_TRACE_SZ   512     // Trace ring buffer entries.
#define DBG_CORRUPT_SZ 32      // Corruption log entries.
#define DBG_BP_NONE    0xFFFFFFFFu  // dbgBpSkipAddr sentinel: no resume-skip armed (no 16-bit PC equals it).

// ---------------------------------------------------------------------------
// Debug shell hooks — driver/interface-registered function pointers that let
// machine-specific debug commands (fdctrace, mmutrace, etc.) work with any
// FDC, MMU, or media controller.  Drivers call the registration helpers in
// their Init functions; the debug shell dispatches through these hooks.
// ---------------------------------------------------------------------------
typedef struct
{
    const char *machineName;           // Display name: "MZ-2500", "PCW-8256", "MZ-80K", etc.

    // FDC trace hooks (WD1773, UPD765, T3444M, ...)
    const char *fdcName;               // FDC type name: "WD1773", "uPD765", "T3444M", NULL if none.
    void       (*fdcTraceDump)(void);  // Dump FDC I/O trace ring buffer.
    bool       *fdcTraceEnabled;       // Pointer to the driver's trace-enable flag.

    // Machine-specific trace hooks (MMU banking, gate array, ...)
    const char *machineTraceName;      // Short name for the command, e.g. "MMU/IO" or "GateArray".
    void       (*machineTraceDump)(void); // Dump machine-specific trace.

    // Recording density requested of a disk-imaging hook. AUTO leaves it to the driver (every machine
    // supported so far is MFM); the explicit values exist for controllers whose density is software
    // selectable, such as the Sharp X1's MB8877A (FM via port 0FFCH, MFM via 0FFDH).
#define DBGSH_DENSITY_AUTO  0
#define DBGSH_DENSITY_MFM   1
#define DBGSH_DENSITY_FM    2

    // Quick Disk / secondary media hooks
    const char *qdName;                // Media type name: "QD", NULL if none.
    void       (*qdTraceDump)(void);   // Dump QD trace ring buffer.
    bool       *qdTraceEnabled;        // Pointer to the driver's trace-enable flag.

    // Disk imaging hooks (physical floppy ↔ DSK/D88 file on SD card).
    // drive: physical drive 0-3. cylinders/heads/spt/secSize: 0 = driver default geometry (e.g.
    // MZ-2500 2DD = 80x2x16x256; pass spt/secSize for a 2HD disk). Write geometry comes from the file
    // unless the driver is told otherwise. density: DBGSH_DENSITY_* below — 0 lets the driver decide
    // (MFM for every current machine), which is what the drivers that cannot switch density ignore.
    bool       (*diskImagingStart)(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density);
    bool       (*diskWriteStart)(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density);
    // Read-only survey: report the sector IDs physically present across the disk. Writes nothing, so it is
    // safe on irreplaceable media, and it is the only way to tell "the drive cannot see formatting" apart
    // from "this particular track is blank".
    bool       (*diskProbeStart)(int drive);
} t_DbgShellHooks;
#endif  // DBGHOOKS_H
