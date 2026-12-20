/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ.h
// Created:         Sep 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ Series Definitions
//                  This file contains common definitions for all machines in the Sharp MZ Series.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the z80 struct.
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

#ifndef MZ_H
#define MZ_H

#include "Z80CPU.h"

// Constants.
#define MZ700_MEMBANK_0       0         // Primary RAM bank (main DRAM 1000-CFFF, ROM/VRAM/IO overlays, TZFS UROM).
// Bank the MZ-700 native memory ports (0xE0 loDRAM, 0xE1 hiDRAM) page in for the DRAM hidden behind the monitor ROM
// (0000-0FFF) and the VRAM/IO (D000-FFFF). This MUST be a bank the persona's ROMs do NOT occupy: TZFS loads its
// floppy/page ROMs into banks 1/2/3 (used by TZMM_TZFS2/3/4), so with this at bank 1 BASIC's hiDRAM wrote straight
// through the same PSRAM as the bank-1 floppy ROM and destroyed it, hanging the next reset. Bank 7 is outside the TZFS
// ROM banks (0-3), the TZFS mode-map banks (0-6) and the CP/M RAM-disk banks (32+), so paging now truly pages TZFS out
// (pointer swap) instead of over it. (Pure MZ-700, without TZFS, is unaffected - it has no ROM in any of these banks.)
#define MZ700_MEMBANK_1       7         // RAM bank the MZ-700 pages in (kept clear of the persona ROM banks).
#define MZ700_UPPERMEM_BLOCKS 64        // Number of blocks in the upper paged 12K RAM.

/* Machine types */
#define MZ_700                0
#define MZ_80A                1
#define MZ_80B                2
#define MZ_800                3
#define MZ_1500               4
#define MZ_2000               5
#define MZ_2200               6
#define MZ_2500               7
#define MZ_80K                8
#define MZ_X1                 9         // Sharp X1 / X1 Turbo (5.25" 2D/2DD via built-in MB8877A FDC).

// Function pointer types for virtual driver feature processing.
// Shared across all Sharp MZ persona drivers (MZ700, MZ80A, etc.).
typedef uint8_t (*t_InitFunc)(t_Z80CPU *cpu, t_drvIFConfig *config);
typedef uint8_t (*t_ResetFunc)(t_Z80CPU *cpu);
typedef uint8_t (*t_PollFunc)(t_Z80CPU *cpu);
typedef uint8_t (*t_TaskFunc)(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

// Struct for interface name to function pointer mapping.
typedef struct
{
    const char *interfaceFuncName;  // Virtual function name from JSON
    bool active;                    // Interface active?
    t_InitFunc initFuncPtr;         // Corresponding Init function pointer
    t_ResetFunc resetFuncPtr;       // Corresponding Reset function pointer
    t_PollFunc pollFuncPtr;         // Corresponding Polling function pointer
    t_TaskFunc taskFuncPtr;         // Corresponding Task function pointer
    void (*memMapFuncPtr)(t_Z80CPU *cpu); // Optional: re-apply this interface's memory-map overrides after the
                                    // driver rebuilds its default map (so interfaces override on every re-apply,
                                    // not just at init). NULL if the interface claims no memory; zero-filled in
                                    // positional initialisers that omit it.
} t_InterfaceFuncMap;

#endif  // MZ_H
