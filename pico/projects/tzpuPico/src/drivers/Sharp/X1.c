/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            X1.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp X1 / X1 Turbo machine driver.
//                  Machine (persona) driver for the Sharp X1 family. The picoZ80 runs the X1 in PHYSICAL
//                  mode: the real X1 hardware provides memory, video, keyboard, sub-CPU and all core I/O.
//                  This driver registers the machine and wires its virtual interface cards - the built-in
//                  FDC (X1FDC) and the built-in cassette deck (X1CMT). It installs no core-machine I/O
//                  handlers in physical mode; each interface card hooks only the ports it services.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write. Physical-passthrough machine + virtual FDC interface card.
//                  Aug 2026 v1.1 - Virtual cassette deck (X1CMT) wired in under the "CMT" interface name.
//
// Notes:           See Makefile to enable/disable conditional components.
//                  X1 I/O reference (Sharp_X1_IO_MAP.pdf + CSP emulator vm/x1): FDC MB8877 0xFF8-0xFFC;
//                  CRTC 0x1800/0x1801; sub-CPU 0x1900; 8255 0x1A00-0x1A03 (cassette read PB1/write PC0);
//                  PSG 0x1B00/0x1C00; ROM overlay ON 0x1D00 / OFF 0x1E00; bank 0x0B00; Z80 CTC/SIO/DMA
//                  0x1F80-0x1FA3. Full VIRTUAL emulation of these is a later phase; physical mode bridges them.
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

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/X1CMT.h"
#include "drivers/Sharp/X1FDC.h"
#include "drivers/Sharp/X1.h"
#include "debug.h"

// Interfaces this machine supports. Matched against the persona's if[].name. The built-in FDC (X1FDC) and
// the built-in cassette deck (CMT) are the two. The cassette keeps the generic "CMT" interface name shared
// with the MZ personas - so one web GUI / config schema covers every machine - but is serviced by X1CMT,
// not by the MZ engine in CMT.c: the X1 stores tapes as raw sampled .tap bitstreams and commands its
// transport through the MSM80C49 sub-CPU, neither of which the MZ MZF/waveform engine models.
// Row format: {name, active, Init, Reset, PollCB, TaskProcessor}.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"X1FDC", false, X1FDC_Init, X1FDC_Reset, X1FDC_PollCB, X1FDC_TaskProcessor},
    {"CMT",   false, X1CMT_Init, X1CMT_Reset, X1CMT_PollCB, X1CMT_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// Method to initialise the CPU state to support a Sharp X1. Called in two modes:
//   validation  (ifName != NULL, config == NULL) -> return 1 if ifName is one of our interfaces.
//   configure   (ifName == NULL, config != NULL) -> build the machine + interface cards.
uint8_t X1_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    // Locals.
    uint8_t result = 0;

    // Validation call: is this interface name one of ours?
    if (ifName != NULL && config == NULL)
    {
        for (size_t i = 0; i < interfaceFuncMapSize; i++)
        {
            const char *constant = interfaceFuncMap[i].interfaceFuncName;
            size_t constantLen = strlen(constant);
            if (strncasecmp(ifName, constant, constantLen) == 0 && strlen(ifName) == constantLen)
                result = 1;
        }
        return (result);
    }

    // Configuration call.
    if (ifName == NULL && config != NULL)
    {
        bool isPhysical = config->isPhysical;

        // Build the memory map. The X1 is driven in PHYSICAL mode, so every block passes through to the real
        // X1 mainboard - RAM/ROM overlay, VRAM (I/O-mapped) and I/O are all handled by the real hardware.
        // (A future VIRTUAL X1 would build ROM/RAM/VRAM banks here from the 32K IPL/BIOS ROM; not this phase.)
        for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
        {
            uint32_t memType = MEMBANK_TYPE_PHYSICAL;
            cpu->_membankPtr[idx] = (memType << 24) | (X1_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            cpu->_memAttr[X1_MEMBANK_0][idx].waitStates = 0;
            cpu->_memAttr[X1_MEMBANK_0][idx].tCycSync = false;
            cpu->_z80PSRAM->memPtr[idx] = 0x00000000;
        }

        // No memory-mapped I/O for the X1 (its cassette/data is via I/O ports, not memory).
        for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
            cpu->_z80PSRAM->memioPtr[idx] = (t_MemoryFunc) NULL;
        memset(cpu->memioMap, 0, MEMIO_BITMAP_SIZE);

        // No core-machine I/O handlers in physical mode - the interface cards install only the ports they
        // service (X1FDC hooks 0xFF8-0xFFF; X1CMT hooks the sub-CPU at 0x1900-0x19FF and the 8255 cassette
        // bits at 0x1A00-0x1AFF).
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) NULL;

        // Install lifecycle handlers.
        config->resetPtr = X1_Reset;
        config->pollPtr  = X1_PollCB;
        config->taskPtr  = X1_TaskProcessor;

#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "X1";
#endif

        // Configure each interface card: load its ROM regions, then run its Init and mark active on success.
        for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
        {
            for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
            {
                if (Z80CPU_ReadROM(appConfig,
                                   config->ifConfig[ifIdx].romConfig[romIdx].romFile,
                                   cpu,
                                   &config->ifConfig[ifIdx].romConfig[romIdx],
                                   NULL,      // No X1-specific ROM-slice callback (interface ROMs self-place).
                                   NULL,
                                   0,
                                   0) == 0)
                {
                    continue;
                }
            }

            for (size_t i = 0; i < interfaceFuncMapSize; i++)
            {
                const char *constant = interfaceFuncMap[i].interfaceFuncName;
                size_t constantLen = strlen(constant);
                if (strncasecmp(config->ifConfig[ifIdx].name, constant, constantLen) == 0 &&
                    strlen(config->ifConfig[ifIdx].name) == constantLen)
                {
                    if (interfaceFuncMap[i].initFuncPtr(cpu, (t_drvIFConfig *) &config->ifConfig[ifIdx]) != 0)
                        interfaceFuncMap[i].active = true;
                }
            }
        }

        (void)isPhysical;
        result = 1;
    }

    return (result);
}

// Reset handler - fan out to every active interface. The OR of returns gates the physical /RESET line
// (1 = allow the real X1 to be reset); the X1 machine itself allows reset.
uint8_t X1_Reset(t_Z80CPU *cpu)
{
    uint8_t result = 1;  // Allow hardware reset of the physical X1.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].resetFuncPtr(cpu);
    }
    return (result);
}

// Poll handler - fan out to active interfaces (they drain their async SD I/O here).
uint8_t __func_in_RAM(X1_PollCB)(t_Z80CPU *cpu)
{
    uint8_t result = 0;
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].pollFuncPtr(cpu);
    }
    return (result);
}

// Task processor - broadcast to active interfaces (disk change / eject, Virtual<->Real toggle, etc.).
uint8_t X1_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    uint8_t result = 0;
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].taskFuncPtr(cpu, task, param);
    }
    return (result);
}
