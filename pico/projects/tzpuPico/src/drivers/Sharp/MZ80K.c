/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80K.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-80K
//                  Setup and drivers to mimic a Sharp MZ-80K/C/1200 machine internally to increase
//                  speed through use of internal RAM and to provide virtual expansion drivers.
//                  Based on the MZ-80A driver but without the hardware memory-swap (MEMSW) latch,
//                  with the SP-1002 monitor and the MZ-80FD / MZ-80FIO (Toshiba T3444M) floppy
//                  disk interface.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2026 v1.0 - Initial write based on the MZ-80A driver.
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

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "debug.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/RFS.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/MZ80FIO.h"
#include "drivers/Sharp/MZ80AFI.h"
#include "drivers/Sharp/MZ-1E14.h"
#include "drivers/Sharp/MZ-1E19.h"
#include "drivers/Sharp/MZ-1R12.h"
#include "drivers/Sharp/MZ-1R18.h"
#include "drivers/Sharp/MZ-1R37.h"
#include "drivers/Sharp/PIO-3034.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ80K.h"

// Map of interface name against the methods used to initialise/reset/poll/task-process it.
// The MZ-80K shares the MZ-80A expansion ecosystem: the MZ-80FIO (Toshiba T3444M) is the native
// floppy interface, but the MZ-80AFI (WD1773) and the other MZ-80A cards also work on the MZ-80K
// (the MZ-80AFI just needs MZ-80K-specific driver firmware/ROM).
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},  // Virtual cassette (simple family).
    {"RFS",      false, RFS_Init,      RFS_Reset,      RFS_PollCB,      RFS_TaskProcessor},
    {"MZ80FIO",  false, MZ80FIO_Init,  MZ80FIO_Reset,  MZ80FIO_PollCB,  MZ80FIO_TaskProcessor},
    {"MZ80AFI",  false, MZ80AFI_Init,  MZ80AFI_Reset,  MZ80AFI_PollCB,  MZ80AFI_TaskProcessor},
    {"MZ-1E14",  false, MZ1E14_Init,   MZ1E14_Reset,   MZ1E14_PollCB,   MZ1E14_TaskProcessor},
    {"MZ-1E19",  false, MZ1E19_Init,   MZ1E19_Reset,   MZ1E19_PollCB,   MZ1E19_TaskProcessor},
    {"MZ-1R12",  false, MZ1R12_Init,   MZ1R12_Reset,   MZ1R12_PollCB,   MZ1R12_TaskProcessor},
    {"MZ-1R18",  false, MZ1R18_Init,   MZ1R18_Reset,   MZ1R18_PollCB,   MZ1R18_TaskProcessor},
    {"MZ-1R37",  false, MZ1R37_Init,   MZ1R37_Reset,   MZ1R37_PollCB,   MZ1R37_TaskProcessor},
    {"PIO-3034", false, PIO3034_Init,  PIO3034_Reset,  PIO3034_PollCB,  PIO3034_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// MZ-80K / MZ-80FD memory-swap (MEMSW) ports. CP/M reads/writes these to relocate the SP-1002 monitor.
#define MZ80K_PORT_MEMSW   0xE00C   // 0x0000:0x0FFF -> 0xC000:0xCFFF swap (monitor ROM up to 0xC000).
#define MZ80K_PORT_MEMSWR  0xE010   // reverse the swap (monitor ROM back to 0x0000).

// MZ-80K driver state for MEMSW handling.
static bool    mz80kIsPhysical   = false;  // True when the MZ80K driver is in PHYSICAL mode.
static bool    mz80kMemSwitch    = false;  // True when the memory swap (0x0000<->0xC000) is active.
static bool    mz80kVBlankIgnore = false;  // True when "vblank":"IGNORE" - satisfy SP-1002 SYNC immediately.
static uint8_t mz80kVBlankPhase  = 0;      // Alternating bit-7 source for the spoofed blanking signal.

// MZ-80K / MZ-80FD Memory Swap handler.
// The MZ-80FD CP/M reads/writes 0xE00C to swap the SP-1002 monitor ROM at 0x0000:0x0FFF with the RAM
// at 0xC000:0xCFFF. This relocates the monitor's console/keyboard routines to 0xC000 (where the CP/M
// BIOS calls them, e.g. 0xC314 / 0xCFC9) and frees writable RAM at 0x0000 for the CP/M zero page.
// In PHYSICAL mode the hardware latch is also triggered via a physical bus cycle. Same mechanism as
// the MZ-80A driver (see [[mz80a]] MEMSW).
uint8_t __func_in_RAM(MZ80K_IO_MEMSW)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = data;

    if (mz80kMemSwitch)
        return (result);

    // Swap is performed entirely in the memory map; in PHYSICAL mode the custom Z80 access
    // functions (installed below) honour the swapped membankPtr offset, so the real bus is
    // addressed at the relocated address. No physical MEMSW latch exists on a stock MZ-80K.
    uint8_t offset = 0xC000 / MEMORY_BLOCK_SIZE;
    for (int idx = 0; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
    {
        uint32_t memptr     = cpu->_membankPtr[idx];
        uint8_t  waitStates = cpu->_memAttr[MZ80K_MEMBANK_0][idx].waitStates;
        bool     tCycSync   = cpu->_memAttr[MZ80K_MEMBANK_0][idx].tCycSync;

        cpu->_membankPtr[idx] = cpu->_membankPtr[idx + offset];
        cpu->_memAttr[MZ80K_MEMBANK_0][idx].waitStates = cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].waitStates;
        cpu->_memAttr[MZ80K_MEMBANK_0][idx].tCycSync   = cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].tCycSync;
        cpu->_membankPtr[idx + offset] = memptr;
        cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].waitStates = waitStates;
        cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].tCycSync   = tCycSync;
    }
    mz80kMemSwitch = true;

    return (result);
}

// MZ-80K Memory Swap Reset handler — a read/write to 0xE010 reverses the swap.
uint8_t __func_in_RAM(MZ80K_IO_MEMSWR)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = data;

    if (!mz80kMemSwitch)
        return (result);

    uint8_t offset = 0xC000 / MEMORY_BLOCK_SIZE;
    for (int idx = 0; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
    {
        uint32_t memptr     = cpu->_membankPtr[idx];
        uint8_t  waitStates = cpu->_memAttr[MZ80K_MEMBANK_0][idx].waitStates;
        bool     tCycSync   = cpu->_memAttr[MZ80K_MEMBANK_0][idx].tCycSync;

        cpu->_membankPtr[idx] = cpu->_membankPtr[idx + offset];
        cpu->_memAttr[MZ80K_MEMBANK_0][idx].waitStates = cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].waitStates;
        cpu->_memAttr[MZ80K_MEMBANK_0][idx].tCycSync   = cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].tCycSync;
        cpu->_membankPtr[idx + offset] = memptr;
        cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].waitStates = waitStates;
        cpu->_memAttr[MZ80K_MEMBANK_0][idx + offset].tCycSync   = tCycSync;
    }
    mz80kMemSwitch = false;

    return (result);
}

// Method to write out a file data buffer into the internal emulation RAM as directed by the configuration array.
void MZ80K_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
{
    // Locals.
    t_Z80CPU      *cpu    = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;

    if (cpu == NULL || config == NULL)
    {
        return;
    }

    for (uint32_t fileIdx = 0; fileIdx < len; fileIdx++)
    {
        for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
        {
            int baseWindowAddr = (filepos - config->romAddr[loadIdx].position) + fileIdx;
            if (baseWindowAddr >= 0 && baseWindowAddr < config->romAddr[loadIdx].size)
            {
                uint32_t targetAddr =
                    (uint32_t) (config->romAddr[loadIdx].bank * MEMORY_PAGE_SIZE) + (uint32_t) config->romAddr[loadIdx].addr + (uint32_t) baseWindowAddr;
                cpu->_z80PSRAM->RAM[targetAddr] = buf[fileIdx];
            }
        }
    }
    return;
}

// Method to write out a stored ROM into the internal emulation RAM as directed by the configuration array.
void MZ80K_readROMData(void *ctx, void *cfg, char *buf, int len)
{
    // Locals.
    t_Z80CPU      *cpu    = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;

    if (cpu == NULL || config == NULL)
    {
        return;
    }

    for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
    {
        uint32_t srcAddr = config->romAddr[loadIdx].position;
        uint32_t dstAddr = (uint32_t) (config->romAddr[loadIdx].bank * MEMORY_PAGE_SIZE) + (uint32_t) config->romAddr[loadIdx].addr;
        uint32_t size    = (config->romAddr[loadIdx].size > len ? len : config->romAddr[loadIdx].size);
        size             = (size > MEMORY_SIZE ? MEMORY_SIZE : size);

        if (config->romAddr[loadIdx].position > len)
            continue;

        for (uint32_t idx = 0; idx < size; idx++)
        {
            cpu->_z80PSRAM->RAM[dstAddr + idx] = buf[srcAddr + idx];
        }

        if (config->romAddr[loadIdx].bank == 0)
        {
            for (int idx = config->romAddr[loadIdx].addr / MEMORY_BLOCK_SIZE;
                 idx < (config->romAddr[loadIdx].addr + config->romAddr[loadIdx].size) / MEMORY_BLOCK_SIZE;
                 idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ80K_MEMBANK_0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ80K_MEMBANK_0][idx].tCycSync   = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
        debugf("ROM_LOAD: file=%s bank=%d addr=%04x size=%d first=%02x\r\n",
               config->romFile, config->romAddr[loadIdx].bank,
               config->romAddr[loadIdx].addr, size, buf[srcAddr]);
    }

    return;
}

// ---------------------------------------------------------------------------------------------------
// Custom Z80 memory access for PHYSICAL persona mode.
//
// The core fetch/read/write address PHYSICAL blocks on the real bus using the RAW Z80 address — they
// ignore the membankPtr offset (only RAM-type blocks honour it). The MZ-80K has no MEMSW hardware, so
// to emulate the swap in physical mode these wrappers redirect a SWAPPED physical block (one whose
// membankPtr offset no longer equals its natural address) to its relocated address on the bus, and
// delegate every other access to the core dispatcher. Same per-driver override mechanism the MZ-2500
// (cpu->_Z80.fetch) and Einstein (cpu->_Z80.write) use. Only installed in PHYSICAL mode; at 2 MHz the
// extra indirection is immaterial.
static inline bool mz80k_physRemap(t_Z80CPU *cpu, uint16_t address, uint16_t *physAddr)
{
    if (!mz80kMemSwitch)
        return false;
    uint8_t  block = (uint8_t) (address / MEMORY_BLOCK_SIZE);
    uint32_t mbp   = cpu->_membankPtr[block];
    if ((mbp >> 24) != MEMBANK_TYPE_PHYSICAL)
        return false;
    uint16_t base    = (uint16_t) (mbp & 0xFFFF);                 // remapped block base offset
    uint16_t natural = (uint16_t) (block * MEMORY_BLOCK_SIZE);    // natural (unswapped) base
    if (base == natural)
        return false;                                            // not a swapped block — normal physical
    *physAddr = base + (address & (MEMORY_BLOCK_SIZE - 1));
    return true;
}

uint8_t __not_in_flash_func(MZ80K_fetchOpcode)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint16_t  phys;
    if (mz80k_physRemap(cpu, address, &phys))
        return Z80CPU_fetchPhysicalMem(cpu, phys);
    return Z80CPU_fetchOpcode(context, address);
}

uint8_t __not_in_flash_func(MZ80K_fetchByte)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint16_t  phys;
    if (mz80k_physRemap(cpu, address, &phys))
        return Z80CPU_fetchPhysicalMem(cpu, phys);
    return Z80CPU_fetchByte(context, address);
}

uint8_t __not_in_flash_func(MZ80K_readByte)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint16_t  phys;
    uint8_t   val;

    // MEMSW/MEMSWR (0xE00C/0xE010) are read-triggered on the MZ-80A and emulated by whatever handler is
    // installed there - RFS_IO_MEMSW when RFS is active (which also sets rfsCtrl->memSwitch, required by
    // RFS_IO_BNKSELMROM to page the MROM into 0xC000), else the persona's. The CP/M CBIOS triggers the
    // swap with `LD A,(MEMSW)`, but PHYSICAL_HW reads bypass the memio dispatch, so fire the installed
    // handler here. Handlers are idempotent (no-op if already in the requested state).
    if (address == MZ80K_PORT_MEMSW || address == MZ80K_PORT_MEMSWR)
    {
        t_MemoryFunc memsw = cpu->_z80PSRAM->memioPtr[address];
        if (memsw != NULL)
            (void) (uintptr_t) memsw(cpu, true, address, 0);
    }

    if (mz80k_physRemap(cpu, address, &phys))
        val = Z80CPU_readPhysicalMem(cpu, phys);
    else
        val = Z80CPU_readByte(context, address);

    // Video-blanking ignore. The SP-1002 monitor's SYNC routine busy-waits on 8255 port C (0xE002)
    // bit 7 for the display-blanking edge before every VRAM access (per character in Video, every few
    // in Message/String). The picoZ80 does not drive a clean blanking signal (physical pass-through /
    // floating in virtual mode), so each wait stalls ~0.3s and the display crawls (~2-3s per listed
    // line). When enabled, and ONLY when the read comes from the monitor ROM (0x0000-0x0FFF, or
    // 0xC000-0xCFFF after the CP/M MEMSW swap) or the RFS / floppy ROM (0xE800-0xFFFF), alternate
    // bit 7 so SYNC's wait-for-1-then-0 completes at once. Application code (PC in RAM) keeps the real
    // port value untouched - each MZ-80K program handles blanking its own way.
    if (mz80kVBlankIgnore && address == 0xE002)
    {
        uint16_t pc = Z80_PC(cpu->_Z80);
        if (pc < 0x1000 || (mz80kMemSwitch && pc >= 0xC000 && pc < 0xD000) || pc >= 0xE800)
        {
            mz80kVBlankPhase ^= 0x80;
            val = (uint8_t) ((val & 0x7F) | mz80kVBlankPhase);
        }
    }
    return val;
}

void __not_in_flash_func(MZ80K_writeByte)(void *context, uint16_t address, uint8_t value)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint16_t  phys;

    // TEMP DEBUG: trace page-zero CP/M vector writes (0x0000 JP WBOOT, 0x0005 JP BDOS). Shows whether
    // CBIOS CPMINIT1 runs and which bank/offset (membankPtr) the write actually lands in, and the PC.
    if (address == 0x0000 || address == 0x0005)
        debugf("PZW: addr=%04X val=%02X blk=%d mbp=%08lx pc=%04X\r\n",
               address, value, address / MEMORY_BLOCK_SIZE,
               (unsigned long) cpu->_membankPtr[address / MEMORY_BLOCK_SIZE], Z80_PC(cpu->_Z80));

    if (mz80k_physRemap(cpu, address, &phys))
    {
        Z80CPU_writePhysicalMem(cpu, phys, value);
        return;
    }
    Z80CPU_writeByte(context, address, value);
}

// Debug handler — any byte output to this port is sent to the debugf channel.
uint8_t __func_in_RAM(MZ80K_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = (uint8_t) addr & 0xff;
    (void) port;

    if (read)
        return (0xFF);

    debug_putchar(data);

    return (0);
}

// Reset handler — reset control state and any installed interface cards.
uint8_t MZ80K_Reset(t_Z80CPU *cpu)
{
    // Locals.
    uint8_t result = 1;  // Allow hardware reset.

    debugf("MZ80K_Reset\r\n");

    // If the CP/M memory swap is active, swap the monitor ROM back to 0x0000 so the Z80 reset vector
    // (0x0000) is valid again.
    if (mz80kMemSwitch)
        MZ80K_IO_MEMSWR(cpu, false, MZ80K_PORT_MEMSWR, 0);
    mz80kMemSwitch = false;

    // Call interface reset handlers if a board is installed.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].resetFuncPtr(cpu);
        }
    }

    return (result);
}

// Poll callback handler.
uint8_t __func_in_RAM(MZ80K_PollCB)(t_Z80CPU *cpu)
{
    // Locals.
    uint8_t result = 0;

    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].pollFuncPtr(cpu);
        }
    }

    return (result);
}

// Task processing handler.
uint8_t MZ80K_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].taskFuncPtr(cpu, task, param);
        }
    }

    return (result);
}

// Driver to configure the emulation as a Sharp MZ-80K device, executing code from hardware or from
// internal memory whilst still using the host hardware for video, ports etc.
// Parameters: cpu       = primary structure containing Z80 CPU configuration and Z80 state.
//             appConfig = application specific configuration area within the FlashRAM.
//             config    = structure containing driver configuration information.
//             ifName    = when set and config = NULL, validate the interface name against known supported interfaces.
uint8_t MZ80K_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    // Locals.
    uint8_t result = 0;

    // Call to check validity of interface for this driver.
    if (ifName != NULL && config == NULL)
    {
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
    else if (ifName == NULL && config != NULL)
    {
        // Call to configure the driver.
        bool isPhysical = config->isPhysical;

        // Memory map of the MZ-80K.
        // 0000 - 0FFF  = Monitor ROM (SP-1002)
        // 1000 - CFFF  = RAM
        // D000 - D7FF  = VRAM (text, A0-A9) — physical (controls video hardware)
        // D800 - DFFF  = Unused (open bus)
        // E000 - E003  = 8255 PPI (keyboard / cassette / display control)
        // E004 - E007  = 8253 PIT (timer / sound)
        // E008 - E00B  = LS367 (status / control)
        // E800 - EFFF  = Unused / expansion (open bus)
        // F000 - F3FF  = Floppy Disk interface ROM (MZ-80FIO / FDIF.ROM)
        // F400 - FFFF  = Unused / expansion (open bus)
        for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
        {
            uint32_t memType    = MEMBANK_TYPE_PHYSICAL;
            uint32_t memPtr     = 0x00000000;
            uint8_t  waitStates = 0;
            bool     tCycSync   = false;
            switch (idx)
            {
                // 0x0000:0x0FFF = Monitor ROM (SP-1002).
                case 0 ... 7:
                    if (!isPhysical)
                    {
                        memType  = MEMBANK_TYPE_RAM;
                        tCycSync = true;
                    }
                    break;

                // 0x1000:0xCFFF = RAM.
                case 8 ... 103:
                    if (!isPhysical)
                    {
                        memType    = MEMBANK_TYPE_RAM;
                        waitStates = 0;
                        tCycSync   = false;
                    }
                    break;

                // 0xD000:0xD7FF = VRAM (text). Must remain physical to drive the video hardware.
                case 104 ... 107:
                    memType = MEMBANK_TYPE_PHYSICAL_VRAM;
                    break;

                // 0xD800:0xDFFF = Unused (open bus on the MZ-80K).
                case 108 ... 111:
                    break;

                // 0xE000:0xE7FF = Physical IO (8255, 8253, LS367). Must remain physical.
                case 112 ... 115:
                    memType = MEMBANK_TYPE_PHYSICAL_HW;
                    break;

                // 0xE800:0xEFFF = Unused / expansion (open bus).
                case 116 ... 119:
                    break;

                // 0xF000:0xF3FF = Floppy Disk interface ROM (MZ-80FIO). Block 120 = 0xF000, 121 = 0xF200.
                case 120 ... 121:
                    if (!isPhysical)
                    {
                        waitStates = 0;
                        tCycSync   = true;
                        memType    = MEMBANK_TYPE_ROM;
                    }
                    break;

                // 0xF400:0xFFFF = Unused / expansion (open bus).
                case 122 ... 127:
                    break;
            }
            cpu->_membankPtr[idx] = (memType << 24) | (MZ80K_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            cpu->_memAttr[MZ80K_MEMBANK_0][idx].waitStates = waitStates;
            cpu->_memAttr[MZ80K_MEMBANK_0][idx].tCycSync   = tCycSync;
            cpu->_z80PSRAM->memPtr[idx] = memPtr;
        }
        for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
        {
            cpu->_z80PSRAM->memioPtr[idx] = (t_MemoryFunc) NULL;
        }
        memset(cpu->memioMap, 0, MEMIO_BITMAP_SIZE);
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            t_MemoryFunc ioPtr = (t_MemoryFunc) NULL;
            // Debug output handler.
            if ((idx & 0xff) == 0x50) ioPtr = (t_MemoryFunc) MZ80K_IO_Debug;
            cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
        }

        // If not physical, copy the ROMs from the mainboard into internal RAM. Interface ROM loading
        // (below) can override the floppy ROM region with a FDIF.ROM supplied from the SD card.
        if (!isPhysical)
        {
            // Copy SP-1002 monitor ROM (0x0000:0x0FFF) to bank 0.
            Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ80K_MEMBANK_0 << 16) | 0x0000, 0x0000, 0x1000);

            // Copy floppy ROM (0xF000:0xF3FF) to bank 0 (overridden by FDIF.ROM file if configured).
            Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ80K_MEMBANK_0 << 16) | 0xF000, 0xF000, 0x0400);
        }

        // Install reset handler.
        config->resetPtr = MZ80K_Reset;

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "MZ-80K";
#endif

        // Install polling and task processing handlers.
        config->pollPtr = MZ80K_PollCB;
        config->taskPtr = MZ80K_TaskProcessor;

        // Track whether a VIRTUAL MZ-80FIO interface has placed the FDIF ROM in internal RAM at
        // 0xF000 — if so, that region must stay RAM even when the persona itself is PHYSICAL.
        bool fdcRomIsVirtual = false;

        // Only one floppy disk interface may be active — MZ80FIO and MZ80AFI both occupy the
        // 0xF000 ROM region and the FDC ports. If the native MZ-80FIO is configured it takes
        // priority and any MZ80AFI is ignored.
        bool haveMZ80FIO = false;
        for (int i = 0; i < config->ifCount; i++)
        {
            if (strncasecmp(config->ifConfig[i].name, "MZ80FIO", 7) == 0 && strlen(config->ifConfig[i].name) == 7)
            {
                haveMZ80FIO = true;
                break;
            }
        }

        // The RFS interface (always virtual) provides its own MEMSW/MEMSWR + MROM bank-select handlers
        // that keep rfsCtrl->memSwitch coherent with the MROM paging (RFS_IO_BNKSELMROM pages the
        // selected sub-bank to 0xC000 only while memSwitch is set). If RFS is present we must NOT let
        // the persona's MEMSW handlers override RFS's, and the MEMSW *read* (CP/M `LD A,(MEMSW)`) must
        // be routed to RFS_IO_MEMSW so memSwitch gets set before BNKSELMROM runs.
        bool haveRFS = false;
        for (int i = 0; i < config->ifCount; i++)
        {
            if (strncasecmp(config->ifConfig[i].name, "RFS", 3) == 0 && strlen(config->ifConfig[i].name) == 3)
            {
                haveRFS = true;
                break;
            }
        }

        // Configure each interface in turn.
        for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
        {
            bool ifIsPhysical = config->ifConfig[ifIdx].isPhysical;
            bool ifIsMZ80FIO  = (strncasecmp(config->ifConfig[ifIdx].name, "MZ80FIO", 7) == 0 &&
                                 strlen(config->ifConfig[ifIdx].name) == 7);
            bool ifIsMZ80AFI  = (strncasecmp(config->ifConfig[ifIdx].name, "MZ80AFI", 7) == 0 &&
                                 strlen(config->ifConfig[ifIdx].name) == 7);

            // Enforce a single floppy interface: skip MZ80AFI entirely when MZ80FIO is present.
            if (ifIsMZ80AFI && haveMZ80FIO)
            {
                debugf("MZ80K: MZ80FIO present — ignoring MZ80AFI (only one FDC allowed)\r\n");
                continue;
            }

            // Either floppy interface places its driver ROM in the 0xF000 region; if it is VIRTUAL
            // it must survive the physical-mode revert below.
            if ((ifIsMZ80FIO || ifIsMZ80AFI) && !ifIsPhysical)
                fdcRomIsVirtual = true;

            // Load any ROM data specified in the LoadAddr mapping for this interface/ROM.
            for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
            {
                t_drvROMConfig *rc = &config->ifConfig[ifIdx].romConfig[romIdx];

                // Built-in default: the MZ-80FIO floppy ROM (FDIF.ROM) lives at a fixed location,
                // 0xF000-0xF3FF (1KB). A user configuring via the GUI cannot be expected to know
                // this address, so if a ROM file was given but no (enabled) load address was set,
                // fall back to the hardware default automatically.
                if (ifIsMZ80FIO && !ifIsPhysical && rc->romFile != NULL && rc->romAddrCount == 0)
                {
                    static t_drvROMLoadAddr mz80fioRomDefault =
                        {.position = 0, .addr = 0xF000, .bank = 0, .size = 0x400, .wait = 0, .sync = 1};
                    rc->romAddr      = &mz80fioRomDefault;
                    rc->romAddrCount = 1;
                    debugf("MZ80K: no load address for MZ80FIO ROM '%s' — using default 0xF000/0x400\r\n", rc->romFile);
                }

                if (Z80CPU_ReadROM(appConfig,
                                   rc->romFile,
                                   cpu,
                                   rc,
                                   MZ80K_readROMData,
                                   NULL,
                                   0,
                                   0) == 0)
                {
                    continue;
                }
            }

            // Look up the interface and execute its initialisation routine.
            for (size_t i = 0; i < interfaceFuncMapSize; i++)
            {
                const char *constant = interfaceFuncMap[i].interfaceFuncName;
                size_t constantLen = strlen(constant);
                if (strncasecmp(config->ifConfig[ifIdx].name, constant, constantLen) == 0 && strlen(config->ifConfig[ifIdx].name) == constantLen)
                {
                    if (interfaceFuncMap[i].initFuncPtr(cpu, (t_drvIFConfig *) &config->ifConfig[ifIdx]) != 0)
                    {
                        interfaceFuncMap[i].active = true;
                    }
                }
            }
        }

        // Keep the floppy ROM region (0xF000-0xF3FF) physical only when the FDC itself is physical
        // (a real MZ-80FIO card drives the ROM and the F8-FB ports on the bus). With a VIRTUAL FDC
        // the emulated FDIF ROM has been loaded into internal RAM at 0xF000 and must NOT be reverted
        // to physical — even when the persona as a whole is PHYSICAL (physical RAM, virtual FDC).
        if (config->isPhysical && !fdcRomIsVirtual)
        {
            for (int idx = 0xF000 / MEMORY_BLOCK_SIZE; idx < 0xF400 / MEMORY_BLOCK_SIZE; idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL << 24) | (MZ80K_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            }
        }

        // When any interface uses physical hardware, force DRAM refresh during virtual fetches so the
        // host DRAM does not decay (matches the MZ-80A driver behaviour).
        if (config->isPhysical)
        {
            cpu->refreshEnable = true;
        }

        // Install MEMSW/MEMSWR handlers (0xE00C/0xE010). The MZ-80FD CP/M uses these to relocate the
        // SP-1002 monitor ROM to 0xC000 and call its console routines from the CP/M BIOS.
        mz80kIsPhysical   = config->isPhysical;
        mz80kVBlankIgnore = config->vblankIgnore;
        mz80kMemSwitch    = false;
        mz80kVBlankPhase  = 0;
        if (mz80kVBlankIgnore)
            debugf("MZ80K: video-blanking IGNORE enabled (SP-1002 SYNC short-circuit for monitor/RFS)\r\n");
        // Only install the persona's MEMSW/MEMSWR handlers for the standalone (non-RFS) MZ-80FD CP/M.
        // When RFS is active it owns 0xE00C/0xE010 (RFS_IO_MEMSW/MEMSWR) so the swap stays coordinated
        // with rfsCtrl->memSwitch and the MROM bank-select.
        if (!haveRFS)
        {
            MEMIO_SET(cpu, MZ80K_PORT_MEMSW,  (t_MemoryFunc) MZ80K_IO_MEMSW);
            MEMIO_SET(cpu, MZ80K_PORT_MEMSWR, (t_MemoryFunc) MZ80K_IO_MEMSWR);
        }

        // In PHYSICAL mode the MEMSW swap only relocates the membankPtr offsets — but the core
        // addresses PHYSICAL blocks on the bus by raw Z80 address. Install custom Z80 access
        // functions that honour the swapped offset so the monitor ROM truly appears at 0xC000 on
        // the real bus (the MZ-80K has no MEMSW hardware to do it). VIRTUAL mode needs no override:
        // there the swapped regions are RAM and the core already honours the offset.
        if (config->isPhysical)
        {
            cpu->_Z80.read         = MZ80K_readByte;
            cpu->_Z80.fetch        = MZ80K_fetchByte;
            cpu->_Z80.fetch_opcode = MZ80K_fetchOpcode;
            cpu->_Z80.write        = MZ80K_writeByte;
        }
        else if (mz80kVBlankIgnore || haveRFS)
        {
            // Virtual mode needs the data-read override for the blanking-bit spoof (vblank) and/or to
            // fire the MEMSW handler on a *read* of 0xE00C/0xE010 (RFS CP/M does `LD A,(MEMSW)`, and
            // PHYSICAL_HW reads bypass memio). No fetch/opcode remap is required in virtual mode.
            cpu->_Z80.read = MZ80K_readByte;
            // TEMP DEBUG: also override write so MZ80K_writeByte can trace page-zero vector writes.
            if (haveRFS)
                cpu->_Z80.write = MZ80K_writeByte;
        }

        result = 1;
    }

    return (result);
}
