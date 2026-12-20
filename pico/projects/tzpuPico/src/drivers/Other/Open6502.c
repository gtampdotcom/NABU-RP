/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Open6502.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     6502 CPU DRIVER - Open6502 (generic/experimenter) persona.
//
//                  The 6502 counterpart of the Z80's Open persona: a vanilla 6502 with no
//                  machine-specific hardware, for someone bringing up their own board or running a
//                  machine the firmware has no driver for. It is the persona of the Open6502 build
//                  target. The BBC (BBC-B) and the Apple I (AppleI) have drivers of their own, which
//                  share this file's ROM loader.
//
//                  What it does:
//                    - Loads any driver-level ROM images the persona names into their configured
//                      bank:address slices, and marks bank-0 ROM blocks read-only.
//                    - Leaves everything else exactly as the JSON "memory" array defined it, which
//                      for a bare persona means the whole address space passes through to the host.
//
//                  What it does NOT do, and why:
//                    The Z80's Open persona also offers nine machine-agnostic interface cards
//                    (MZ-1R12/18/23/37, PIO-3034, MZ-8BIO3, MZ-1E24, MZ-1E05, Celestite). Every one
//                    of those is written against t_Z80CPU and attaches through the Z80's I/O port
//                    table. There is no 6502 equivalent of any of them yet, and a 6502 has no I/O
//                    address space to attach them to, so this persona deliberately offers none
//                    rather than pretending. interfaceFuncMap below is the extension point: as 6502
//                    machine drivers arrive, their machine-agnostic cards get an entry there.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write, modelled on drivers/Other/Open.c.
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

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "debug.h"
#include "ESP.h"
#include "M6502CPU.h"
#include "drivers/Other/Open6502.h"

//---------------------------------------------------------------------------------------------------
// Interface cards this persona offers.
//
// The whole point of an Open persona is to let an experimenter's own board use OTHER MACHINES'
// interface cards - the cards that attach purely through the memory map and hold no reference to a
// particular machine's driver state. The Z80's Open persona offers nine of them.
//
// For the 6502 there are no other machines yet, so the list is empty. That is the correct state, not
// an omission: every card in the tree today is written against t_Z80CPU. As 6502 machine drivers are
// added, any card of theirs that is machine-agnostic gets an entry here and becomes available to
// every experimenter board.
//---------------------------------------------------------------------------------------------------
typedef struct
{
    const char   *name;                                              // Name used in the persona's JSON.
    bool          isPhysical;                                        // Card lives on the host bus rather than in PSRAM.
    t_VirtualFunc initFunc;                                          // Attach the card.
} t_Open6502Interface;

static const t_Open6502Interface interfaceFuncMap[] = {
    // { "CARD", false, CARD_Init },   <- as 6502 machine drivers arrive
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(t_Open6502Interface);

//---------------------------------------------------------------------------------------------------
// Load one ROM image into the memory banks its configuration names.
//
// A ROM entry names a file plus a list of slices: take `size` bytes from `position` in the file and
// place them at `bank`:`addr`. That is the same shape the Z80 drivers use, so a persona author moving
// between the two does not have to learn a second layout.
//---------------------------------------------------------------------------------------------------
// Size of an image in the per-partition FlashRAM store (captured at config-apply time), -1 if absent.
static int Open6502_romSize(t_M6502CPU *cpu, const char *fileName)
{
    if (cpu->appConfig == NULL || fileName == NULL)
        return (-1);
    for (int idx = 0; idx < cpu->appConfig->s.romCount; idx++)
        if (strcmp(fileName, cpu->appConfig->s.ROMS[idx].filename) == 0)
            return ((int) cpu->appConfig->s.ROMS[idx].size);
    return (-1);
}

// Mark the bank-0 blocks an image covers as ROM: the emulation can no longer write over it.
static void Open6502_protect(t_M6502CPU *cpu, uint32_t addr, uint32_t len)
{
    uint32_t firstBlock = addr / MEMORY_BLOCK_SIZE;
    uint32_t lastBlock  = (addr + len - 1) / MEMORY_BLOCK_SIZE;

    for (uint32_t blk = firstBlock; blk <= lastBlock && blk < MEMORY_PAGE_BLOCKS; blk++)
        cpu->_SRAM.membankPtr[blk] = (MEMBANK_TYPE_ROM << 24) | (blk * MEMORY_BLOCK_SIZE);
}

static bool Open6502_loadROM(t_M6502CPU *cpu, t_drvROMConfig *rom)
{
    bool allOk = true;

    if (rom == NULL || rom->romFile == NULL)
    {
        return (true);                       // Nothing to load is not a failure.
    }

    // No load address given (the web GUI's plain file + enable row): the default 6502 layout - the
    // image sits at the TOP of the address space, ending at $FFFF where the vectors live. A 256-byte
    // Woz monitor lands at $FF00, an 8K BASIC + monitor image at $E000, a 16K OS at $C000.
    if (rom->romAddrCount <= 0 || rom->romAddr == NULL)
    {
        int size = Open6502_romSize(cpu, rom->romFile);
        if (size <= 0)
        {
            debugf("Open6502: could not read '%s' — the persona will run without it\n", rom->romFile);
            return (false);
        }
        if (size > (int) MEMORY_PAGE_SIZE)
            size = (int) MEMORY_PAGE_SIZE;   // An image over 64K is clipped to its first 64K.
        uint32_t addr = MEMORY_PAGE_SIZE - (uint32_t) size;
        int got = M6502CPU_flashRomRead(cpu, rom->romFile, &cpu->_PSRAM->RAM[addr], size);
        if (got != size)
        {
            debugf("Open6502: could not read '%s' — the persona will run without it\n", rom->romFile);
            return (false);
        }
        debugf("Open6502: '%s' -> bank 0:%04lX-FFFF, %d bytes (top of memory: no load address given)\n",
               rom->romFile, (unsigned long) addr, got);
        Open6502_protect(cpu, addr, (uint32_t) got);
        return (true);
    }

    for (int slice = 0; slice < rom->romAddrCount; slice++)
    {
        t_drvROMLoadAddr *la = &rom->romAddr[slice];

        // Size 0 = the whole file from 'position', up to the end of the slice's bank.
        uint32_t sliceSize = la->size;
        if (sliceSize == 0)
        {
            int whole = Open6502_romSize(cpu, rom->romFile);
            if (whole <= (int) la->position)
                continue;
            sliceSize = (uint32_t) whole - la->position;
            if (la->addr + sliceSize > MEMORY_PAGE_SIZE)
                sliceSize = MEMORY_PAGE_SIZE - la->addr;
        }

        // Where the slice lands in the PSRAM pool: bank * 64K + address.
        uint32_t poolOfs = ((uint32_t) la->bank * MEMORY_PAGE_SIZE) + la->addr;
        if ((poolOfs + sliceSize) > (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE))
        {
            debugf("Open6502: '%s' slice %d (bank %d addr %04lX size %lu) falls outside the RAM pool, skipped\n",
                   rom->romFile, slice, la->bank, la->addr, sliceSize);
            allOk = false;
            continue;
        }

        uint8_t *dest = &cpu->_PSRAM->RAM[poolOfs];
        // FLASH STORE, not ESP: at init the ESP link is not yet up (Core 0 waits on Core 1's
        // start signal before raising it), so an ESP read here deadlocks - the sideways no-boot,
        // 2026-09-23. parseJSONStore captured the whole image to FlashRAM at config-apply time;
        // the slice is copied out of it.
        int got = -1;
        {
            int whole = M6502CPU_flashRomRead(cpu, rom->romFile, dest, (int) sliceSize + (int) la->position);
            if (whole > (int) la->position)
            {
                got = ((whole - (int) la->position) < (int) sliceSize) ? (whole - (int) la->position) : (int) sliceSize;
                if (la->position)
                    memmove(dest, dest + la->position, (size_t) got);
            }
        }
        if (got <= 0)
        {
            debugf("Open6502: could not read '%s' (slice %d) — the persona will run without it\n", rom->romFile, slice);
            allOk = false;
            continue;
        }

        debugf("Open6502: '%s' +%lu -> bank %d:%04lX, %d bytes\n", rom->romFile, la->position, la->bank, la->addr, got);

        // Bank 0 is the live address space, so protect what was just loaded there: mark every block
        // the image covers as ROM, which stops the emulation writing over it. Other banks are
        // switched in by a driver when it wants them and keep whatever type the map gave them.
        if (la->bank == 0)
        {
            uint32_t firstBlock = la->addr / MEMORY_BLOCK_SIZE;
            uint32_t lastBlock = (la->addr + (uint32_t) got - 1) / MEMORY_BLOCK_SIZE;

            for (uint32_t blk = firstBlock; blk <= lastBlock && blk < MEMORY_PAGE_BLOCKS; blk++)
            {
                cpu->_SRAM.membankPtr[blk] = (MEMBANK_TYPE_ROM << 24) | (blk * MEMORY_BLOCK_SIZE);
            }
        }
    }

    return (allOk);
}

//---------------------------------------------------------------------------------------------------
// Persona entry point.
//
// Called once per configured driver by M6502CPU_InitDrivers, with the driver's ROM configuration.
// Returns NULL: the return value is unused by the caller and exists only to match t_VirtualFunc,
// which is shared with the memory-access callbacks.
//---------------------------------------------------------------------------------------------------
uint8_t *Open6502_Init(t_M6502CPU *cpu, t_drvROMConfig *config)
{
    debugf("Open6502: generic/experimenter 6502 persona\n");

    if (cpu == NULL)
    {
        return (NULL);
    }

    // The ROM list is the driver's own romConfig array; its length lives in the driver entry, so
    // find ourselves in the driver table to know how many there are.
    int romCount = 0;
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
    {
        if (cpu->_drivers.driver[d].romConfig == config)
        {
            romCount = cpu->_drivers.driver[d].romCount;
            break;
        }
    }

    debugf("Open6502: %zu interface card(s) available%s\n", interfaceFuncMapSize,
           interfaceFuncMapSize == 0 ? " (no 6502 machine drivers exist yet, so there are none to share)" : "");

    if (config == NULL || romCount == 0)
    {
        debugf("Open6502: no driver ROMs configured — the address space is as the memory map defined it\n");
        return (NULL);
    }

    for (int r = 0; r < romCount; r++)
    {
        Open6502_loadROM(cpu, &config[r]);
    }

    return (NULL);
}
