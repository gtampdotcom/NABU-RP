/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Open6809.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     6809 CPU DRIVER - Open6809 (generic/experimenter) persona.
//
//                  The 6809 counterpart of Open6502: a vanilla MC6809 / HD6309 with no
//                  machine-specific hardware, for bring-up and for a host the firmware has no
//                  driver for. What it does:
//                    - Loads any driver-level ROM images the persona names into their configured
//                      bank:address slices (from the flash ROM store), and marks bank-0 ROM blocks
//                      read-only. With no load address an image ends at $FFFF, where the 6809's
//                      vectors live.
//                    - Leaves everything else exactly as the JSON "memory" array defined it, which
//                      for a bare persona means the whole address space passes through to the host.
//                  Interface cards: none yet; interfaceFuncMap is the extension point.
//
//                  #included in situ by M6809CPU.c (unity build, as the other personas).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write, modelled on drivers/Other/Open6502.c.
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

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "debug.h"
#include "M6809CPU.h"
#include "drivers/Other/Open6809.h"

typedef struct
{
    const char   *name;          // Name used in the persona's JSON.
    bool          isPhysical;    // Card lives on the host bus rather than in PSRAM.
    t_VirtualFunc initFunc;      // Attach the card.
} t_Open6809Interface;

static const t_Open6809Interface open6809IfMap[] = {
    { NULL, false, NULL },       // { "CARD", false, CARD_Init },   <- as 6809 machine drivers arrive
};
static const size_t open6809IfMapSize = 0;

// Size of an image in the per-partition FlashRAM store, -1 if absent.
static int Open6809_romSize(t_M6809CPU *cpu, const char *fileName)
{
    if (cpu->appConfig == NULL || fileName == NULL || cpu->appConfig->s.configured != FLASH_APP_CONFIGURED_FLAG)
        return (-1);
    for (int idx = 0; idx < cpu->appConfig->s.romCount; idx++)
        if (strcmp(fileName, cpu->appConfig->s.ROMS[idx].filename) == 0)
            return ((int) cpu->appConfig->s.ROMS[idx].size);
    return (-1);
}

// Mark the bank-0 blocks an image covers as ROM.
static void Open6809_protect(t_M6809CPU *cpu, uint32_t addr, uint32_t len)
{
    for (uint32_t blk = addr / MEMORY_BLOCK_SIZE; blk <= (addr + len - 1) / MEMORY_BLOCK_SIZE && blk < MEMORY_PAGE_BLOCKS; blk++)
        cpu->_SRAM.membankPtr[blk] = ((uint32_t) MEMBANK_TYPE_ROM << 24) | (blk * MEMORY_BLOCK_SIZE);
}

static bool Open6809_loadROM(t_M6809CPU *cpu, t_drvROMConfig *rom)
{
    bool allOk = true;

    if (rom == NULL || rom->romFile == NULL)
        return (true);

    // No load address: the image ends at $FFFF.
    if (rom->romAddrCount <= 0 || rom->romAddr == NULL)
    {
        int size = Open6809_romSize(cpu, rom->romFile);
        if (size <= 0)
        {
            debugf("Open6809: '%s' is not in the flash ROM store - the persona will run without it\n", rom->romFile);
            return (false);
        }
        if (size > (int) MEMORY_PAGE_SIZE)
            size = (int) MEMORY_PAGE_SIZE;
        uint32_t addr = MEMORY_PAGE_SIZE - (uint32_t) size;
        int got = M6809CPU_flashRomRead(cpu, rom->romFile, &cpu->_PSRAM->RAM[addr], size);
        if (got != size)
            return (false);
        debugf("Open6809: '%s' -> bank 0:%04lX-FFFF, %d bytes (top of memory: no load address given)\n", rom->romFile, (unsigned long) addr, got);
        Open6809_protect(cpu, addr, (uint32_t) got);
        return (true);
    }

    for (int slice = 0; slice < rom->romAddrCount; slice++)
    {
        t_drvROMLoadAddr *la = &rom->romAddr[slice];
        int whole = Open6809_romSize(cpu, rom->romFile);
        if (whole <= (int) la->position)
        {
            allOk = false;
            continue;
        }
        uint32_t sliceSize = la->size ? la->size : (uint32_t) whole - la->position;
        if (la->addr + sliceSize > MEMORY_PAGE_SIZE)
            sliceSize = MEMORY_PAGE_SIZE - la->addr;
        uint32_t poolOfs = ((uint32_t) la->bank * MEMORY_PAGE_SIZE) + la->addr;
        if ((poolOfs + sliceSize) > (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE))
        {
            debugf("Open6809: '%s' slice %d falls outside the RAM pool, skipped\n", rom->romFile, slice);
            allOk = false;
            continue;
        }
        int got = M6809CPU_flashRomReadOfs(cpu, rom->romFile, &cpu->_PSRAM->RAM[poolOfs], (int) sliceSize, la->position);
        if (got <= 0)
        {
            allOk = false;
            continue;
        }
        debugf("Open6809: '%s' +%lu -> bank %d:%04lX, %d bytes\n", rom->romFile, (unsigned long) la->position, la->bank, (unsigned long) la->addr, got);
        if (la->bank == 0)
            Open6809_protect(cpu, la->addr, (uint32_t) got);
    }
    return (allOk);
}

uint8_t *Open6809_Init(t_M6809CPU *cpu, t_drvROMConfig *config)
{
    (void) open6809IfMap;
    debugf("Open6809: generic/experimenter 6809 persona (%zu interface card(s) available)\n", open6809IfMapSize);
    if (cpu == NULL)
        return (NULL);

    int romCount = 0;
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
        if (cpu->_drivers.driver[d].romConfig == config)
        {
            romCount = cpu->_drivers.driver[d].romCount;
            break;
        }
    if (config == NULL || romCount == 0)
    {
        debugf("Open6809: no driver ROMs configured - the address space is as the memory map defined it\n");
        return (NULL);
    }
    for (int r = 0; r < romCount; r++)
        Open6809_loadROM(cpu, &config[r]);
    return (NULL);
}
