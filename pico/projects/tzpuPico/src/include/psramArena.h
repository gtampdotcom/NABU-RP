/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            psramArena.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     PSRAM arena - first-fit allocation of the driver buffers in the 4 MB PSRAM pool.
//                  The persona's own slots (RAM image, sideways sockets, OS, shadow banks) occupy the
//                  bottom of the pool; everything above is handed out here in driver-init order, so a
//                  disabled driver leaves its room to the others (the cassette's 2.6 MB of tape
//                  buffers, say, to a hard disc cache or a RAM disc). Offsets are into _PSRAM->RAM[].
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write: replaces the fixed #define carve-up of BBCFDC,
//                                  BBCCMT and BBCMMC.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
// Public License for more details.
//
// You should have received a copy of the GNU General Public License along with this program. If not,
// see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#ifndef PSRAM_ARENA_H
#define PSRAM_ARENA_H

#include <stdint.h>

#define PSRAM_ARENA_FAIL     0xFFFFFFFFu       // PsramArena_Alloc: no room.
#define PSRAM_ARENA_BASE     0x070000u         // default first free byte: above the personas' slots (BBC: 0x6C000).
#define PSRAM_ARENA_LIMIT    0x400000u         // end of the 4 MB pool (RAM[]).
#define PSRAM_ARENA_ALIGN    0x1000u           // every allocation starts on a 4 KB boundary.
#define PSRAM_ARENA_POOL     12                // runtime regions (RAM discs, tapes, the record areas) kept for best-fit reuse.
#define PSRAM_ARENA_ENTRIES  24

void     PsramArena_Reset(uint32_t base, uint32_t limit);          // forget every allocation; next one starts at base.
uint32_t PsramArena_Generation(void);                                // 0 until the first Reset; +1 per Reset (regions from an older generation are gone).
uint32_t PsramArena_Alloc(uint32_t bytes, const char *owner);      // offset into RAM[], or PSRAM_ARENA_FAIL. owner: a string LITERAL (the pointer is kept, not a copy).
uint32_t PsramArena_Free(void);                                    // bytes still available.
uint32_t PsramArena_Largest(void);                                 // same (first-fit from the top: one run).
void     PsramArena_Report(void);
// Runtime regions (RAM discs mounted and swapped from the web GUI): the arena cannot free, so a freed
// region is kept and handed out again to the next request of the same size. Alloc falls back to the
// arena when nothing in the pool fits.
uint32_t PsramArena_PoolAlloc(uint32_t bytes, const char *owner);
void     PsramArena_PoolFree(uint32_t base);                                  // one debugf line per allocation + the free run.

#endif // PSRAM_ARENA_H
