/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            psramArena.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     PSRAM arena - see psramArena.h. Included into the CPU unit (M6502CPU.c) like the
//                  drivers that use it, so it is present in every build without a source-list change.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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
#include "psramArena.h"
#ifndef BUILD_SIM
#include "pico/critical_section.h"
#endif

// The arena is touched from both cores (Core 0: tape loads, RAM disc mounts; Core 1: the record areas at
// motor-on, the hard disc cache at init): one critical section round every bookkeeping step. No debugf
// runs inside it (debugf's mutex would spin with interrupts off) - refusals are reported after release.
static critical_section_t s_arenaCs;
static uint8_t            s_arenaCsInit;
static inline void arenaLock(void)
{
    if (!s_arenaCsInit) { critical_section_init(&s_arenaCs); s_arenaCsInit = 1; }   // first use is single-threaded (persona init).
    critical_section_enter_blocking(&s_arenaCs);
}
static inline void arenaUnlock(void) { critical_section_exit(&s_arenaCs); }

static struct
{
    uint32_t    base, limit, next;
    uint32_t    gen;
    uint8_t     count;
    struct { const char *owner; uint32_t base, size; } ent[PSRAM_ARENA_ENTRIES];
} s_arena = { PSRAM_ARENA_BASE, PSRAM_ARENA_LIMIT, PSRAM_ARENA_BASE, 0, {{0, 0, 0}} };

static struct { uint32_t base, size; uint8_t used; } s_pool[PSRAM_ARENA_POOL];

void PsramArena_Reset(uint32_t base, uint32_t limit)
{
    s_arena.base  = (base + PSRAM_ARENA_ALIGN - 1u) & ~(PSRAM_ARENA_ALIGN - 1u);
    s_arena.limit = limit;
    s_arena.next  = s_arena.base;
    s_arena.count = 0;
    s_arena.gen++;
    memset(s_pool, 0, sizeof(s_pool));           // the pooled regions went with the arena.
}

uint32_t PsramArena_Generation(void) { return (s_arena.gen); }

static uint32_t arenaAllocLocked(uint32_t bytes, const char *owner)
{
    uint32_t size = (bytes + PSRAM_ARENA_ALIGN - 1u) & ~(PSRAM_ARENA_ALIGN - 1u);
    if (size == 0 || s_arena.next + size > s_arena.limit || s_arena.count >= PSRAM_ARENA_ENTRIES)
        return (PSRAM_ARENA_FAIL);
    uint32_t at = s_arena.next;
    s_arena.ent[s_arena.count].owner = owner;
    s_arena.ent[s_arena.count].base  = at;
    s_arena.ent[s_arena.count].size  = size;
    s_arena.count++;
    s_arena.next += size;
    return (at);
}

static void arenaRefused(uint32_t bytes, const char *owner, uint32_t freeBytes)
{
    debugf("PSRAM arena: %s asked for %lu KB, %lu KB free - REFUSED (disable another interface or shrink its cache)\n",
           owner ? owner : "?", (unsigned long) (bytes / 1024u), (unsigned long) (freeBytes / 1024u));
}

uint32_t PsramArena_Alloc(uint32_t bytes, const char *owner)
{
    arenaLock();
    uint32_t at = arenaAllocLocked(bytes, owner);
    uint32_t freeBytes = s_arena.limit - s_arena.next;
    arenaUnlock();
    if (at == PSRAM_ARENA_FAIL)
        arenaRefused(bytes, owner, freeBytes);
    return (at);
}

uint32_t PsramArena_Free(void)    { return (s_arena.limit - s_arena.next); }
uint32_t PsramArena_Largest(void) { return (s_arena.limit - s_arena.next); }

// Best fit: the smallest free pooled region that holds the request (a tape, a RAM disc), else a fresh
// allocation. A region's size is fixed at its first allocation; the entry's owner follows the user.
uint32_t PsramArena_PoolAlloc(uint32_t bytes, const char *owner)
{
    uint32_t size = (bytes + PSRAM_ARENA_ALIGN - 1u) & ~(PSRAM_ARENA_ALIGN - 1u);
    arenaLock();
    int best = -1;
    for (int i = 0; i < PSRAM_ARENA_POOL; i++)
        if (s_pool[i].base && !s_pool[i].used && s_pool[i].size >= size && (best < 0 || s_pool[i].size < s_pool[best].size))
            best = i;
    uint32_t at;
    if (best >= 0)
    {
        s_pool[best].used = 1;
        at = s_pool[best].base;
        for (uint8_t i = 0; i < s_arena.count; i++)
            if (s_arena.ent[i].base == at) { s_arena.ent[i].owner = owner; break; }
        arenaUnlock();
        return (at);
    }
    at = arenaAllocLocked(bytes, owner);
    uint32_t freeBytes = s_arena.limit - s_arena.next;
    if (at != PSRAM_ARENA_FAIL)
        for (int i = 0; i < PSRAM_ARENA_POOL; i++)
            if (!s_pool[i].base)
            {
                s_pool[i].base = at; s_pool[i].size = size; s_pool[i].used = 1;
                break;
            }
    arenaUnlock();
    if (at == PSRAM_ARENA_FAIL)
        arenaRefused(bytes, owner, freeBytes);
    return (at);
}

void PsramArena_PoolFree(uint32_t base)
{
    arenaLock();
    for (int i = 0; i < PSRAM_ARENA_POOL; i++)
        if (s_pool[i].base == base)
            s_pool[i].used = 0;
    arenaUnlock();
}

void PsramArena_Report(void)
{
    debugf("PSRAM arena: %lu KB in use from 0x%06lX, %lu KB free to 0x%06lX\n", (unsigned long) ((s_arena.next - s_arena.base) / 1024u),
           (unsigned long) s_arena.base, (unsigned long) ((s_arena.limit - s_arena.next) / 1024u), (unsigned long) s_arena.limit);
    for (uint8_t i = 0; i < s_arena.count; i++)
        debugf("  0x%06lX  %6lu KB  %s\n", (unsigned long) s_arena.ent[i].base, (unsigned long) (s_arena.ent[i].size / 1024u),
               s_arena.ent[i].owner ? s_arena.ent[i].owner : "?");
}
