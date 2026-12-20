/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Open.c
// Created:         Jul 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Open (generic/experimenter) persona.
//                  A vanilla Z80 personality with no machine-specific hardware. It exists so a user
//                  building their own Z80 board, or running an unknown machine, can attach the
//                  machine-agnostic virtual interface cards which appear purely as I/O ports or
//                  memory-mapped regions. In PHYSICAL mode all memory and I/O pass through to the real
//                  board on the bus and the interfaces overlay their fixed addresses. In VIRTUAL mode the
//                  persona presents a flat 64K of RAM (with an optional driver-level ROM loaded at 0x0000)
//                  so standalone test code can run.
//
//                  Only interfaces that need NO persona-specific support are offered here. Cards with
//                  machine-specific handling (RFS, the various machine FDC/QD boards, gate-array cards,
//                  etc.) are deliberately excluded.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jul 2026 v1.0 - Initial write.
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

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "debug.h"
#include "Z80CPU.h"
#include "Z80.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"

// Machine-agnostic interface cards offered by the Open persona. Each of these attaches purely via the
// CPU I/O / memory pointer tables and holds no reference to a specific machine's driver state, so they
// drop into the vanilla persona unchanged.
#include "drivers/Sharp/MZ-1R12.h"       // Battery-backed RAM card (memory-mapped).
#include "drivers/Sharp/MZ-1R18.h"       // RAM/ROM card (memory-mapped).
#include "drivers/Sharp/MZ-1R23.h"       // RAM card (memory-mapped).
#include "drivers/Sharp/MZ-1R37.h"       // ROM/RAM card (memory-mapped).
#include "drivers/Sharp/PIO-3034.h"      // Parallel I/O card.
#include "drivers/Sharp/MZ8BIO3.h"       // RS-232C (Z80 SIO) card + shared SIOCard_* handlers.
#include "drivers/Sharp/MZ1E24.h"        // RS-232C (Z80 SIO) card.
#include "drivers/Sharp/MZ-1E05.h"       // WD1773 floppy disk controller (virtual FDC, ports 0xD8-0xDE).
#include "drivers/Sharp/Celestite.h"     // ESP32-backed LAN board.
#include "drivers/Other/Open.h"

// Map of interface name to its Init/Reset/Poll/Task handlers. The 7th (memory-map re-apply) field is
// omitted — the Open persona never rebuilds its memory map at runtime, so each interface's Init installs
// its overrides once and they persist.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"MZ-1R12",   false, MZ1R12_Init,    MZ1R12_Reset,    MZ1R12_PollCB,    MZ1R12_TaskProcessor},
    {"MZ-1R18",   false, MZ1R18_Init,    MZ1R18_Reset,    MZ1R18_PollCB,    MZ1R18_TaskProcessor},
    {"MZ-1R23",   false, MZ1R23_Init,    MZ1R23_Reset,    MZ1R23_PollCB,    MZ1R23_TaskProcessor},
    {"MZ-1R37",   false, MZ1R37_Init,    MZ1R37_Reset,    MZ1R37_PollCB,    MZ1R37_TaskProcessor},
    {"PIO-3034",  false, PIO3034_Init,   PIO3034_Reset,   PIO3034_PollCB,   PIO3034_TaskProcessor},
    {"MZ-8BIO3",  false, MZ8BIO3_Init,   SIOCard_Reset,   SIOCard_PollCB,   SIOCard_TaskProcessor},
    {"MZ-1E24",   false, MZ1E24_Init,    SIOCard_Reset,   SIOCard_PollCB,   SIOCard_TaskProcessor},
    {"MZ-1E05",   false, MZ1E05_Init,    MZ1E05_Reset,    MZ1E05_PollCB,    MZ1E05_TaskProcessor},
    {"Celestite", false, Celestite_Init, Celestite_Reset, Celestite_PollCB, Celestite_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[OPEN_MEMBANK_0]);

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// Callback invoked by Z80CPU_ReadROM to place file data into an interface's configured load addresses.
// Identical in behaviour to the per-machine drivers: for each loadaddr slice it copies [position..size]
// of the file into bank:addr, and for bank 0 it marks those blocks as ROM in the primary address space.
//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
void Open_readROMData(void *ctx, void *cfg, char *buf, int len)
{
    // Locals.
    t_Z80CPU       *cpu = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;

    // Check the passed data, exit if not correctly setup.
    if (cpu == NULL || config == NULL)
    {
        return;
    }

    // Go through the list of addresses and load the received data into the correct location as governed by the configuration.
    for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
    {
        uint32_t srcAddr = config->romAddr[loadIdx].position;
        uint32_t dstAddr = (uint32_t) (config->romAddr[loadIdx].bank * MEMORY_PAGE_SIZE) + (uint32_t) config->romAddr[loadIdx].addr;
        uint32_t size = (config->romAddr[loadIdx].size > (uint32_t) len ? (uint32_t) len : config->romAddr[loadIdx].size);
        size = (size > MEMORY_SIZE ? MEMORY_SIZE : size);

        // Skip any entries where starting position is larger than the ROM.
        if (config->romAddr[loadIdx].position > (uint32_t) len)
            continue;

        // Copy the ROM out of FlashRAM and into Z80 banked RAM.
        for (uint32_t idx = 0; idx < size; idx++)
        {
            cpu->_z80PSRAM->RAM[dstAddr + idx] = buf[srcAddr + idx];
        }

        // If the ROM is in Bank 0, consider this memory mapped into the primary machine address space and mark it as ROM.
        if (config->romAddr[loadIdx].bank == 0)
        {
            for (int idx = config->romAddr[loadIdx].addr / MEMORY_BLOCK_SIZE;
                 idx < (int) ((config->romAddr[loadIdx].addr + config->romAddr[loadIdx].size) / MEMORY_BLOCK_SIZE);
                 idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (OPEN_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[OPEN_MEMBANK_0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[OPEN_MEMBANK_0][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
    }

    return;
}

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// Reset all installed interface cards. The persona itself holds no hardware state to reset.
//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
uint8_t Open_Reset(t_Z80CPU *cpu)
{
    // Locals.
    uint8_t result = 1;  // Allow hardware reset.

    // Call interface reset handlers if board installed.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].resetFuncPtr(cpu);
        }
    }

    return (result);
}

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// Poll callback. Called from the Z80 emulation loop; must be minimal. Just fans out to any active
// interface's poll handler.
//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
uint8_t __func_in_RAM(Open_PollCB)(t_Z80CPU *cpu)
{
    // Locals.
    uint8_t result = 0;

    // Call interface specific handlers if board installed.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].pollFuncPtr(cpu);
        }
    }

    return (result);
}

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// Task processing handler. Dispatches external tasks (e.g. disk change) to any active interface.
//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
uint8_t Open_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Call interface specific handlers if board installed.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].taskFuncPtr(cpu, task, param);
        }
    }

    return (result);
}

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
// Configure the emulation as an Open (generic) Z80 board, or validate an interface name.
// Parameters: cpu       = primary structure containing Z80 CPU configuration and Z80 state.
//             appConfig = application specific configuration area within the FlashRAM.
//             config    = Structure containing driver configuration information (NULL when validating).
//             ifName    = When set and config = NULL, validate the interface name against known supported interfaces.
//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
uint8_t Open_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    // Locals.
    uint8_t result = 0;

    // Call to check validity of interface for this driver.
    if (ifName != NULL && config == NULL)
    {
        // Loop through looking for an interface name match and setup exit code accordingly.
        for (size_t i = 0; i < interfaceFuncMapSize; i++)
        {
            const char *constant = interfaceFuncMap[i].interfaceFuncName;
            size_t constantLen = strlen(constant);
            if (strncasecmp(ifName, constant, constantLen) == 0 && strlen(ifName) == constantLen)
            {
                result = 1;
            }
        }
    }
    else
        // Call to configure the driver.
        if (ifName == NULL && config != NULL)
        {
            // Is this driver physical (memory/IO pass through to the real board on the bus) or virtual
            // (memory/IO handled by internal PSRAM resources)?
            bool isPhysical = config->isPhysical;

            // Build the base memory map. The Open persona has no fixed layout: PHYSICAL leaves the whole
            // 64K on the bus so the user's real board provides ROM/RAM; VIRTUAL presents a flat 64K of RAM.
            for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
            {
                uint32_t memType = MEMBANK_TYPE_PHYSICAL;
                uint8_t  waitStates = 0;
                bool     tCycSync = false;
                if (!isPhysical)
                {
                    memType = MEMBANK_TYPE_RAM;
                    waitStates = 1;
                    tCycSync = true;
                }
                cpu->_membankPtr[idx] = (memType << 24) | (OPEN_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[OPEN_MEMBANK_0][idx].waitStates = waitStates;
                cpu->_memAttr[OPEN_MEMBANK_0][idx].tCycSync = tCycSync;
                cpu->_z80PSRAM->memPtr[idx] = 0x00000000;
            }

            // No memory-mapped I/O by default — interfaces install their own memioPtr entries in Init.
            for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
            {
                cpu->_z80PSRAM->memioPtr[idx] = (t_MemoryFunc) NULL;
            }
            memset(cpu->memioMap, 0, MEMIO_BITMAP_SIZE);

            // No I/O ports handled by the persona — every port is left to the interfaces (or, in physical
            // mode, to the real board on the bus). Interfaces install their own ioPtr entries in Init.
            for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
            {
                cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) NULL;
            }

            // In virtual mode, optionally load driver-level ROM(s) at 0x0000 (bank 0) so the user can boot
            // their own monitor/test code. Driver-level ROMs carry no loadaddr, so they are loaded
            // sequentially from 0x0000 and the covered blocks marked read-only.
            if (!isPhysical && config->romCount > 0 && config->romConfig != NULL)
            {
                uint32_t loadOffset = 0;
                for (int r = 0; r < config->romCount; r++)
                {
                    char *romFile = config->romConfig[r].romFile;
                    if (romFile == NULL || strlen(romFile) == 0 || loadOffset >= MEMORY_PAGE_SIZE)
                        continue;

                    uint32_t bytes = Z80CPU_ReadROM(appConfig,
                                                    romFile,
                                                    NULL,
                                                    NULL,
                                                    NULL,
                                                    &cpu->_z80PSRAM->RAM[(OPEN_MEMBANK_0 * MEMORY_PAGE_SIZE) + loadOffset],
                                                    MEMORY_PAGE_SIZE - loadOffset,
                                                    0);
                    if (bytes == 0)
                        continue;

                    // Mark the loaded region as ROM in bank 0.
                    for (uint32_t idx = loadOffset / MEMORY_BLOCK_SIZE;
                         idx < ((loadOffset + bytes + MEMORY_BLOCK_SIZE - 1) / MEMORY_BLOCK_SIZE) && idx < MEMORY_PAGE_BLOCKS;
                         idx++)
                    {
                        cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (OPEN_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                        cpu->_memAttr[OPEN_MEMBANK_0][idx].waitStates = 1;
                        cpu->_memAttr[OPEN_MEMBANK_0][idx].tCycSync = true;
                    }
                    loadOffset += bytes;
                }
            }

            // Install reset handler.
            config->resetPtr = Open_Reset;

            // Install polling loop handler.
            config->pollPtr = Open_PollCB;

            // Install task processing handler.
            config->taskPtr = Open_TaskProcessor;

        // Register debug shell hooks for this persona.
#ifdef INCLUDE_DBGSH
            cpu->dbgHooks.machineName = "Open";
#endif

            // Go through each interface and perform necessary configuration.
            for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
            {
                // Load up any ROM data as specified in the LoadAddr mapping for this interface/ROM.
                for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
                {
                    // Request read of the file from ROM and using callbacks we save the data into the required locations.
                    if (Z80CPU_ReadROM(appConfig,
                                       config->ifConfig[ifIdx].romConfig[romIdx].romFile,
                                       cpu,
                                       &config->ifConfig[ifIdx].romConfig[romIdx],
                                       Open_readROMData,
                                       NULL,
                                       0,
                                       0) == 0)
                    {
                        continue;
                    }
                }

                // Lookup the interface and execute initialisation routines.
                for (size_t i = 0; i < interfaceFuncMapSize; i++)
                {
                    const char *constant = interfaceFuncMap[i].interfaceFuncName;
                    size_t constantLen = strlen(constant);
                    if (strncasecmp(config->ifConfig[ifIdx].name, constant, constantLen) == 0 && strlen(config->ifConfig[ifIdx].name) == constantLen)
                    {
                        // Success in initialisation? Set as active.
                        if (interfaceFuncMap[i].initFuncPtr(cpu, (t_drvIFConfig *) &config->ifConfig[ifIdx]) != 0)
                        {
                            interfaceFuncMap[i].active = true;
                        }
                    }
                }
            }
        }

    return (result);
}
