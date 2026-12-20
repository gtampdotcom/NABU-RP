/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ2000.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-2000
//                  This file contains setup and drivers to mimic a Sharp MZ-2000 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  Based on the MZ80A driver but adapted for the MZ-2000 memory map and peripherals.
//
//                  Key differences from MZ-80A:
//                    - 32K IPL ROM at 0x0000-0x7FFF (vs 4K monitor ROM on MZ-80A)
//                    - All peripherals are I/O-mapped (no memory-mapped I/O)
//                    - BST/NST memory mode switching via 8255 PPI Port C bits (vs MEMSW latch)
//                    - VRAM paging controlled by Z80 PIO Port A (bit 7 enable, bit 6 char/graphics)
//                    - 3 graphics VRAM banks (Blue/Red/Green) selectable via port 0xF7
//                    - 8253 PIT at I/O ports 0xE4-0xE7 (vs memory-mapped on MZ-80A)
//                    - MB8866 FDC at I/O ports 0xD8-0xDE
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ80A driver.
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
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/QDDrive.h"
#include "drivers/Sharp/MZ8BFI.h"
#include "drivers/Sharp/MZ-1E14.h"
#include "drivers/Sharp/MZ-1E19.h"
#include "drivers/Sharp/MZ-1R12.h"
#include "drivers/Sharp/MZ-1R18.h"
#include "drivers/Sharp/MZ-1R23.h"
#include "drivers/Sharp/MZ-1R37.h"
#include "drivers/Sharp/PIO-3034.h"
#include "drivers/Sharp/Celestite.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ2000.h"

// Map to contain interface name against method to initialise it.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},  // Virtual cassette (controlled family).
    {"MZ-8BFI",  false, MZ8BFI_Init, MZ8BFI_Reset, MZ8BFI_PollCB, MZ8BFI_TaskProcessor},
    {"E0054PA",  false, MZ8BFI_Init, MZ8BFI_Reset, MZ8BFI_PollCB, MZ8BFI_TaskProcessor},
    {"MZ-1E14",  false, MZ1E14_Init, MZ1E14_Reset, MZ1E14_PollCB, MZ1E14_TaskProcessor},
    {"MZ-1E19", false, MZ1E19_Init,  MZ1E19_Reset,  MZ1E19_PollCB,  MZ1E19_TaskProcessor},
    {"MZ-1R12", false, MZ1R12_Init,  MZ1R12_Reset,  MZ1R12_PollCB,  MZ1R12_TaskProcessor},
    {"MZ-1R18", false, MZ1R18_Init,  MZ1R18_Reset,  MZ1R18_PollCB,  MZ1R18_TaskProcessor},
    {"MZ-1R23", false, MZ1R23_Init, MZ1R23_Reset, MZ1R23_PollCB, MZ1R23_TaskProcessor},
    {"MZ-1R37", false, MZ1R37_Init, MZ1R37_Reset, MZ1R37_PollCB, MZ1R37_TaskProcessor},
    {"PIO-3034", false, PIO3034_Init, PIO3034_Reset, PIO3034_PollCB, PIO3034_TaskProcessor},
    {"Celestite", false, Celestite_Init, Celestite_Reset, Celestite_PollCB, Celestite_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// MZ-2000 driver state.
static bool     mz2000IsPhysical  = false;  // True when the MZ2000 driver is in PHYSICAL mode.
static bool     mz2000BootMode    = true;   // True = BST (IPL ROM at 0x0000-0x7FFF), False = NST (all RAM).
static bool     mz2000SoftReset   = false;  // True when reset was triggered by PPI handler (NST/BST I/O write).
static uint8_t  mz2000PpiC       = 0;       // 8255 PPI Port C current value (tracks BST/NST bits).
static uint8_t  mz2000PioA       = 0;       // Z80 PIO Port A current value (tracks VRAM paging).
static bool     mz2000VramEnabled = false;   // PIO A bit 7: VRAM paged into address space.
static bool     mz2000CharMode    = false;   // PIO A bit 6: H=Character VRAM, L=Graphics VRAM.
static uint32_t mz2000RamBlocks[32];         // Saved RAM membankPtr for blocks 96-127 (0xC000-0xFFFF).

// -----------------------------------------------------------------------
// Comprehensive Intel 8253 PIT (Programmable Interval Timer) emulation.
// The MZ-2000 uses an 8253 PIT at I/O ports 0xE4-0xE7 clocked at ~4 MHz.
// Counter 0 = 0xE4 (31.25 KHz divider),
// Counter 1 = 0xE5 (1 second pulse from Counter 0 output),
// Counter 2 = 0xE6 (12-hour counter from Counter 1 output),
// Control   = 0xE7.
//
// Supports all 6 counter modes:
//   Mode 0: Interrupt on Terminal Count
//   Mode 1: Hardware Retriggerable One-Shot
//   Mode 2: Rate Generator
//   Mode 3: Square Wave Generator
//   Mode 4: Software Triggered Strobe
//   Mode 5: Hardware Triggered Strobe
//
// Supports: BCD/binary counting, counter latch, LSB/MSB/LSB-then-MSB
// read/load modes, and proper output pin state tracking.
// -----------------------------------------------------------------------
#define PIT_NUM_COUNTERS  3
#define PIT_CLOCK_HZ      4000000  // ~4 MHz clock input on MZ-2000

typedef struct
{
    uint16_t        count;           // Current counter value (CE = Counting Element).
    uint16_t        reload;          // Reload value (CR = Count Register, written by CPU).
    uint16_t        latchVal;        // Latched counter value for reading.
    bool            latched;         // True if counter value has been latched (counter latch cmd).
    uint8_t         mode;            // Counter mode (0-5).
    uint8_t         rlMode;          // Read/Load mode: 1=LSB only, 2=MSB only, 3=LSB then MSB.
    bool            bcd;             // True = BCD counting, false = binary.
    bool            readLsbNext;     // For RL mode 3 reads: true = next read byte is LSB.
    bool            writeLsbNext;    // For RL mode 3 writes: true = next write byte is LSB.
    bool            gate;            // Gate input state (active high for modes 0,2,3,4; edge for 1,5).
    bool            output;          // Output pin state.
    bool            counting;        // Counter has been loaded and is actively counting.
    bool            nullCount;       // True while new count written but not yet loaded into CE.
    bool            reloadPending;   // For modes 2/3: reload pending on next terminal count.
    absolute_time_t lastUpdate;      // Last time counter was updated.
} t_PITCounter;

static t_PITCounter pitCounter[PIT_NUM_COUNTERS];
static bool pitInitialized = false;

// Decrement a 16-bit value by 1 in BCD mode (4-digit BCD: 0000-9999).
static uint16_t pitBcdDecrement(uint16_t val)
{
    uint16_t d0 = (val) & 0xF;
    uint16_t d1 = (val >> 4) & 0xF;
    uint16_t d2 = (val >> 8) & 0xF;
    uint16_t d3 = (val >> 12) & 0xF;
    uint16_t bin = d0 + d1 * 10 + d2 * 100 + d3 * 1000;
    if (bin == 0)
        bin = 10000;
    bin--;
    d0 = bin % 10;
    d1 = (bin / 10) % 10;
    d2 = (bin / 100) % 10;
    d3 = (bin / 1000) % 10;
    return (uint16_t)(d0 | (d1 << 4) | (d2 << 8) | (d3 << 12));
}

// Get the effective count value for terminal count detection.
static uint32_t pitEffectiveCount(t_PITCounter *ctr)
{
    if (ctr->reload == 0)
        return ctr->bcd ? 10000 : 0x10000;
    return ctr->reload;
}

// Update a PIT counter based on elapsed wall-clock time.
static void pitUpdateCounter(int ch)
{
    t_PITCounter *ctr = &pitCounter[ch];

    if (!ctr->counting)
        return;

    if (!ctr->gate && (ctr->mode == 0 || ctr->mode == 2 || ctr->mode == 3 || ctr->mode == 4))
        return;

    absolute_time_t now = get_absolute_time();
    int64_t elapsedUs = absolute_time_diff_us(ctr->lastUpdate, now);
    if (elapsedUs <= 0)
        return;

    uint32_t ticks = (uint32_t)((elapsedUs * (int64_t)PIT_CLOCK_HZ) / 1000000);
    if (ticks == 0)
        return;

    ctr->lastUpdate = now;

    if (ctr->bcd)
    {
        if (ticks > 20000)
            ticks = 20000;
        for (uint32_t t = 0; t < ticks; t++)
        {
            ctr->count = pitBcdDecrement(ctr->count);
            if (ctr->count == 0)
            {
                switch (ctr->mode)
                {
                case 0:
                    ctr->output = true;
                    break;
                case 1:
                    ctr->output = true;
                    ctr->counting = false;
                    return;
                case 2:
                    ctr->count = ctr->reload ? ctr->reload : 0x9999;
                    ctr->output = true;
                    break;
                case 3:
                    ctr->count = ctr->reload ? ctr->reload : 0x9999;
                    ctr->output = !ctr->output;
                    break;
                case 4:
                    ctr->output = false;
                    ctr->counting = false;
                    return;
                case 5:
                    ctr->output = false;
                    ctr->counting = false;
                    return;
                }
            }
        }
        return;
    }

    // Binary counting.
    uint32_t c = ctr->count;

    switch (ctr->mode)
    {
    case 0:
        if (ticks >= c)
        {
            ctr->output = true;
            uint32_t rem = ticks - c;
            ctr->count = (uint16_t)(0x10000 - (rem % 0x10000));
            if (ctr->count == 0x10000)
                ctr->count = 0;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
        }
        break;

    case 1:
        if (ticks >= c)
        {
            ctr->output = true;
            ctr->count = 0;
            ctr->counting = false;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
        }
        break;

    case 2:
        {
            uint32_t rl = pitEffectiveCount(ctr);
            if (ticks >= c)
            {
                uint32_t rem = ticks - c;
                ctr->count = (uint16_t)(rl - (rem % rl));
                if (ctr->count == 0)
                    ctr->count = (uint16_t)rl;
                ctr->output = true;
            }
            else
            {
                ctr->count = (uint16_t)(c - ticks);
                ctr->output = (ctr->count != 1);
            }
        }
        break;

    case 3:
        {
            uint32_t rl = pitEffectiveCount(ctr);
            uint32_t halfPeriod = rl / 2;
            if (halfPeriod == 0)
                halfPeriod = 1;

            uint32_t totalTicks;
            if (ticks >= c)
                totalTicks = ticks - c;
            else
            {
                ctr->count = (uint16_t)(c - ticks);
                break;
            }
            uint32_t toggles = 1 + (totalTicks / halfPeriod);
            if (toggles & 1)
                ctr->output = !ctr->output;
            uint32_t rem = totalTicks % halfPeriod;
            ctr->count = (uint16_t)(halfPeriod - rem);
            if (ctr->count == 0)
                ctr->count = (uint16_t)halfPeriod;
        }
        break;

    case 4:
        if (ticks >= c)
        {
            ctr->output = true;
            ctr->count = 0;
            ctr->counting = false;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
            ctr->output = true;
        }
        break;

    case 5:
        if (ticks >= c)
        {
            ctr->output = true;
            ctr->count = 0;
            ctr->counting = false;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
            ctr->output = true;
        }
        break;
    }
}

// I/O handler for the 8253 PIT (I/O ports 0xE4-0xE7 on MZ-2000).
uint8_t MZ2000_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0x03;

    if (!pitInitialized)
    {
        for (int i = 0; i < PIT_NUM_COUNTERS; i++)
        {
            memset(&pitCounter[i], 0, sizeof(t_PITCounter));
            pitCounter[i].gate = true;
            pitCounter[i].output = true;
            pitCounter[i].readLsbNext = true;
            pitCounter[i].writeLsbNext = true;
            pitCounter[i].rlMode = 3;
            pitCounter[i].lastUpdate = get_absolute_time();
        }
        pitInitialized = true;
    }

    // Control register (port 3, write only).
    if (port == 3)
    {
        if (!read)
        {
            uint8_t ch = (data >> 6) & 0x03;
            uint8_t rl = (data >> 4) & 0x03;

            if (ch == 3)
                return 0xFF;

            if (rl == 0)
            {
                if (!pitCounter[ch].latched)
                {
                    pitUpdateCounter(ch);
                    pitCounter[ch].latchVal = pitCounter[ch].count;
                    pitCounter[ch].latched = true;
                    pitCounter[ch].readLsbNext = true;
                }
            }
            else
            {
                pitCounter[ch].rlMode = rl;
                pitCounter[ch].mode = (data >> 1) & 0x07;
                pitCounter[ch].bcd = (data & 0x01) != 0;
                pitCounter[ch].readLsbNext = true;
                pitCounter[ch].writeLsbNext = true;
                pitCounter[ch].latched = false;
                pitCounter[ch].nullCount = true;
                pitCounter[ch].counting = false;

                switch (pitCounter[ch].mode)
                {
                case 0:
                    pitCounter[ch].output = false;
                    break;
                case 1:
                    pitCounter[ch].output = true;
                    break;
                case 2:
                case 3:
                    pitCounter[ch].output = true;
                    break;
                case 4:
                case 5:
                    pitCounter[ch].output = true;
                    break;
                }
            }
        }
        return 0xFF;
    }

    // Counter data ports (0-2).
    if (port >= PIT_NUM_COUNTERS)
        return 0xFF;

    t_PITCounter *ctr = &pitCounter[port];

    if (read)
    {
        uint16_t val;
        if (ctr->latched)
            val = ctr->latchVal;
        else
        {
            pitUpdateCounter(port);
            val = ctr->count;
        }

        uint8_t result;
        switch (ctr->rlMode)
        {
        case 1:
            result = (uint8_t)(val & 0xFF);
            ctr->latched = false;
            break;
        case 2:
            result = (uint8_t)((val >> 8) & 0xFF);
            ctr->latched = false;
            break;
        case 3:
            if (ctr->readLsbNext)
            {
                ctr->readLsbNext = false;
                result = (uint8_t)(val & 0xFF);
            }
            else
            {
                ctr->readLsbNext = true;
                result = (uint8_t)((val >> 8) & 0xFF);
                ctr->latched = false;
            }
            break;
        default:
            result = (uint8_t)(val & 0xFF);
            ctr->latched = false;
            break;
        }
        return result;
    }
    else
    {
        switch (ctr->rlMode)
        {
        case 1:
            ctr->reload = (ctr->reload & 0xFF00) | data;
            ctr->count = ctr->reload;
            ctr->counting = true;
            ctr->nullCount = false;
            ctr->lastUpdate = get_absolute_time();
            break;
        case 2:
            ctr->reload = (ctr->reload & 0x00FF) | ((uint16_t)data << 8);
            ctr->count = ctr->reload;
            ctr->counting = true;
            ctr->nullCount = false;
            ctr->lastUpdate = get_absolute_time();
            break;
        case 3:
            if (ctr->writeLsbNext)
            {
                ctr->reload = (ctr->reload & 0xFF00) | data;
                ctr->writeLsbNext = false;
            }
            else
            {
                ctr->reload = (ctr->reload & 0x00FF) | ((uint16_t)data << 8);
                ctr->count = ctr->reload;
                ctr->counting = true;
                ctr->nullCount = false;
                ctr->lastUpdate = get_absolute_time();
                ctr->writeLsbNext = true;
            }
            break;
        }
        return 0;
    }
}

// Method to write out a file data buffer into the internal emulation RAM as directed by the configuration array.
void MZ2000_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) ctx;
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
void MZ2000_readROMData(void *ctx, void *cfg, char *buf, int len)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;

    if (cpu == NULL || config == NULL)
    {
        return;
    }

    for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
    {
        uint32_t srcAddr = config->romAddr[loadIdx].position;
        uint32_t dstAddr = (uint32_t) (config->romAddr[loadIdx].bank * MEMORY_PAGE_SIZE) + (uint32_t) config->romAddr[loadIdx].addr;
        uint32_t size = (config->romAddr[loadIdx].size > len ? len : config->romAddr[loadIdx].size);
        size = (size > MEMORY_SIZE ? MEMORY_SIZE : size);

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
                cpu->_memAttr[MZ2000_MEMBANK_0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ2000_MEMBANK_0][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
        debugf("ROM_LOAD: file=%s bank=%d addr=%04x size=%d first=%02x\r\n",
               config->romFile, config->romAddr[loadIdx].bank,
               config->romAddr[loadIdx].addr, size, buf[srcAddr]);
    }

    return;
}

// Apply or remove the VRAM overlay on the 0xC000-0xFFFF memory region.
// Restores the underlying RAM mapping from mz2000RamBlocks[], then applies
// PHYSICAL_VRAM type to the appropriate blocks based on current VRAM state.
static void mz2000ApplyVramOverlay(t_Z80CPU *cpu)
{
    // Restore underlying RAM mapping for 0xC000-0xFFFF.
    for (int idx = 96; idx < 128; idx++)
        cpu->_membankPtr[idx] = mz2000RamBlocks[idx - 96];

    // Apply VRAM overlay if enabled (PIO A bit 7).
    if (mz2000VramEnabled)
    {
        if (mz2000CharMode)
        {
            // Character VRAM at 0xD000-0xD7FF only (2K).
            for (int idx = 104; idx < 108; idx++)
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ2000_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        else
        {
            // Graphics VRAM at 0xC000-0xFFFF (16K, bank selected via port 0xF7).
            for (int idx = 96; idx < 128; idx++)
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ2000_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
    }
}

// Remap PSRAM for boot mode (BST): IPL ROM at 0x0000-0x7FFF, RAM at 0x8000-0xFFFF.
// The IPL ROM content in PSRAM bank 0 at 0x0000-0x7FFF is preserved across mode switches.
static void __func_in_RAM(mz2000RemapBoot)(t_Z80CPU *cpu)
{
    debugf("MZ2000: Remap → Boot mode (BST)\r\n");

    // 0x0000-0x7FFF = ROM from PSRAM bank 0.
    for (int idx = 0; idx < 64; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ2000_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].tCycSync = true;
    }
    // 0x8000-0xFFFF = RAM from PSRAM bank 0.
    for (int idx = 64; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ2000_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].tCycSync = false;
    }
    // Update saved RAM blocks and re-apply VRAM overlay.
    for (int idx = 96; idx < 128; idx++)
        mz2000RamBlocks[idx - 96] = cpu->_membankPtr[idx];
    mz2000ApplyVramOverlay(cpu);
}

// Remap PSRAM for normal mode (NST): RAM at 0x0000-0xFFFF.
// 0x0000-0x7FFF maps to PSRAM bank 0 at offset 0x8000 (the content loaded by the IPL).
// 0x8000-0xFFFF maps to PSRAM bank 1 (fresh second RAM bank).
static void __func_in_RAM(mz2000RemapNormal)(t_Z80CPU *cpu)
{
    debugf("MZ2000: Remap → Normal mode (NST)\r\n");

    // 0x0000-0x7FFF = RAM from PSRAM bank 0 at offset 0x8000 (swapped content).
    for (int idx = 0; idx < 64; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ2000_MEMBANK_0 << 16) | ((idx + 64) * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].tCycSync = false;
    }
    // 0x8000-0xFFFF = RAM from PSRAM bank 1.
    for (int idx = 64; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ2000_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ2000_MEMBANK_0][idx].tCycSync = false;
    }
    // Update saved RAM blocks and re-apply VRAM overlay.
    for (int idx = 96; idx < 128; idx++)
        mz2000RamBlocks[idx - 96] = cpu->_membankPtr[idx];
    mz2000ApplyVramOverlay(cpu);
}

// 8255 PPI I/O handler (I/O ports 0xE0-0xE3).
// Intercepts writes to track BST/NST memory mode transitions. When NST or BST
// is detected, the PSRAM memory map is remapped IMMEDIATELY (cannot wait for the
// Reset handler because the hardware reset IRQ detection may be disabled in the
// emulation loop, and continued IPL execution after the OUT would re-initialise
// the PPI, preventing the mode switch from taking effect).
//
// Port C bit assignments:
//   C7: Tape write data
//   C6: L=Record, H=Play
//   C5: H=Block FF/REW/STOP
//   C4: L=Eject Tape
//   C3: L=BST (enter boot mode on falling edge, resets Z80)
//   C2: Sound output (toggle for frequency generation)
//   C1: H=NST (enter normal mode on rising edge, resets Z80)
//   C0: H=Blank screen via video gate
uint8_t __func_in_RAM(MZ2000_IO_PPI)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0x03;

    // Reads pass through to the physical PPI, then the CMT overlays its virtual cassette inputs (RDATA / tape-present /
    // write-protect on Port B / E1) in Virtual mode; every other port is returned unchanged.
    if (read)
        return CMT_ControlledIO(cpu, true, addr, Z80CPU_readPhysicalIO(cpu, addr));

    // In VIRTUAL mode, snoop Port C for the BST/NST memory-mode transitions and remap the emulated memory. In PHYSICAL
    // mode the real MZ-2000 hardware performs the remap itself, so skip all of this and only intercept the cassette bits
    // below - this is what lets a virtual CMT attach to a physically-hosted MZ-2000.
    if (!mz2000IsPhysical)
    {
    // Track Port C state for BST/NST detection.
    if (port == 2)  // Port C direct write
    {
        uint8_t oldPpiC = mz2000PpiC;
        mz2000PpiC = data;

        // Detect NST rising edge (C1: 0→1) → switch to normal mode.
        if ((data & 0x02) && !(oldPpiC & 0x02))
        {
            mz2000BootMode = false;
            mz2000RemapNormal(cpu);
            Z80CPU_writePhysicalIO(cpu, addr, data);
            mz2000SoftReset = true;
            cpu->forceReset = true;
            return 0;
        }
        // Detect BST falling edge (C3: 1→0) → switch to boot mode.
        if (!(data & 0x08) && (oldPpiC & 0x08))
        {
            mz2000BootMode = true;
            mz2000RemapBoot(cpu);
            Z80CPU_writePhysicalIO(cpu, addr, data);
            mz2000SoftReset = true;
            cpu->forceReset = true;
            return 0;
        }
    }
    else if (port == 3)  // Control register
    {
        if ((data & 0x80) == 0)
        {
            // Bit set/reset command: bits 3-1 = bit number, bit 0 = set/reset.
            uint8_t bitNum = (data >> 1) & 0x07;
            bool bitSet = (data & 0x01) != 0;
            uint8_t oldPpiC = mz2000PpiC;

            if (bitSet)
                mz2000PpiC |= (1 << bitNum);
            else
                mz2000PpiC &= ~(1 << bitNum);

            // Detect NST rising edge (C1: 0→1).
            if (bitNum == 1 && bitSet && !(oldPpiC & 0x02))
            {
                mz2000BootMode = false;
                mz2000RemapNormal(cpu);
                Z80CPU_writePhysicalIO(cpu, addr, data);
                mz2000SoftReset = true;
                cpu->forceReset = true;
                return 0;
            }
            // Detect BST falling edge (C3: 1→0).
            if (bitNum == 3 && !bitSet && (oldPpiC & 0x08))
            {
                mz2000BootMode = true;
                mz2000RemapBoot(cpu);
                Z80CPU_writePhysicalIO(cpu, addr, data);
                mz2000SoftReset = true;
                cpu->forceReset = true;
                return 0;
            }
        }
        else
        {
            // Mode set command: all Port C bits are cleared by hardware.
            mz2000PpiC = 0;
        }
    }
    }  // end !mz2000IsPhysical (in physical mode the real hardware handles BST/NST)

    // Delegate the cassette bits (Port A transport commands, Port C WDATA / head R-W / FF-REW / eject) to the CMT.
    // In PHYSICAL mode this is the ONLY interception done here; in VIRTUAL mode it runs for writes that did NOT trigger
    // an NST/BST remap above (those early-return), so the CMT never sees the PC1(NST)/PC3(BST) memory-mode bits.
    CMT_ControlledIO(cpu, false, addr, data);

    // When a virtual CMT is active, hold the REAL cassette transport idle so it can't drive (and possibly erase) a tape
    // physically in the deck. Suppress only the cassette bits; the non-cassette bits still reach the hardware (Port A
    // LEDs PA4-7; Port C display/sound/NST/BST PC0-3). See CMT_ControlledVirtualActive / the MZ-80B handler for detail.
    uint8_t phys = data;
    if (CMT_ControlledVirtualActive())
    {
        if (port == 0)
            phys = data | 0x0F;  // MZ-2000 Port A is ACTIVE-LOW: idle transport = PA0-3 HIGH; keep the upper bits.
        else if (port == 2)
            phys = (uint8_t) ((data & 0x0F) | 0x50);
        else if (port == 3 && (data & 0x80) == 0 && (((data >> 1) & 0x07) >= 4))
            return 0;  // suppress BSR write to a cassette Port C bit.
    }

    // Pass through to physical PPI for hardware effects.
    Z80CPU_writePhysicalIO(cpu, addr, phys);
    return 0;
}

// Z80 PIO Port A I/O handler (I/O port 0xE8).
// Intercepts writes to track VRAM paging state (bits 7-6), then passes
// through to the physical PIO for keyboard strobe line selection (bits 3-0).
//
// Port A bit assignments:
//   A7: H=VRAM paged into address space (0xD000-0xD7FF or 0xC000-0xFFFF)
//   A6: H=Character VRAM at 0xD000-0xD7FF, L=Graphics VRAM at 0xC000-0xFFFF
//   A5: H=80 column mode, L=40 column mode
//   A4: L=All keyboard strobe lines active (any key detect)
//   A3-A0: Keyboard strobe line select
uint8_t __func_in_RAM(MZ2000_IO_PIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Reads pass through to physical PIO.
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    // Extract VRAM control bits.
    bool newVramEnabled = (data & 0x80) != 0;
    bool newCharMode    = (data & 0x40) != 0;

    // Update memory map if VRAM paging state changed.
    if (newVramEnabled != mz2000VramEnabled || newCharMode != mz2000CharMode)
    {
        mz2000VramEnabled = newVramEnabled;
        mz2000CharMode    = newCharMode;
        mz2000ApplyVramOverlay(cpu);
    }

    mz2000PioA = data;

    // Pass through to physical PIO for keyboard strobe and other effects.
    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// Debug handler, any byte output to this port will be sent to the debugf channel.
uint8_t __func_in_RAM(MZ2000_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = (uint8_t) addr & 0xff;
    (void)port;

    if (read)
        return (0xFF);

    debug_putchar(data);

    return (0);
}

// Reset handler.
// Always trusts mz2000BootMode for PSRAM remapping. The physical memory probe
// cannot be used because Z80CPU_reset() calls Z80CPU_ForceHostResetActive()
// which drives a 250ms hardware RESET that forces the MZ-2000 back into BST
// (boot mode) regardless of the software-tracked mode — so the probe always
// detects BST.
//
// For software NST/BST (via PPI handler): mz2000BootMode was set by the handler.
// For physical resets (IPL button, external): mz2000BootMode defaults to BST
// since any physical reset on MZ-2000 hardware returns to boot mode.
uint8_t MZ2000_Reset(t_Z80CPU *cpu)
{
    // Locals.
    // In physical mode, return 0 to suppress picoZ80 driving /RESET — the MZ-2000's
    // gate array handles /RESET for NST/BST transitions and re-driving it would
    // interfere with the host's reset sequence (clearing the NST latch).
    // In virtual mode, return 1 to allow normal hardware reset.
    uint8_t result = mz2000IsPhysical ? 0 : 1;

    // Reset PIT emulation state so it re-initializes on next access.
    pitInitialized = false;

    if (!mz2000IsPhysical)
    {
        if (mz2000SoftReset)
        {
            // Software-triggered reset (PPI handler detected NST/BST).
            // PPI handler already set mz2000BootMode and remapped PSRAM.
            mz2000SoftReset = false;
            debugf("MZ2000_Reset: software → %s\r\n", mz2000BootMode ? "BST" : "NST");
        }
        else
        {
            // Physical reset (IPL button, power cycle, or RESET button in NST mode).
            // BST output from PPI Port C bit 3 is connected to the 8255 RESET via
            // an inverter — so pressing IPL resets the 8255 and forces BST.
            // RESET button only generates a Z80 reset when in NST mode (not BST).
            //
            // Detect mode by reading the IPL ROM signature at physical 0x0000-0x0003.
            // IPL ROM starts with: JR START (18 04), LD A,03H (3E 03).
            // The BST/NST flip-flop and memory map may need time to settle after
            // the RESET pulse, so retry a few times with a short delay.
            //
            // NOTE: this 18 04 signature and the PC3-forces-BST pulse (main.c IPLR handler) are specific to a REAL
            // MZ-2000. An MZ-2500 in MZ-2000 mode has a DIFFERENT IPL ROM (reset vector 0x0000 = C3 xx xx / JP) and a
            // different boot sequence, so this probe never matches and the machine stays NST on an IPL reset - use
            // PHYSICAL mode on an MZ-2500. See the compatibility note in MZ2000.h.
            bool romDetected = false;
            uint8_t b0 = 0, b1 = 0;
            for (int retry = 0; retry < 10; retry++)
            {
                if (retry > 0)
                    sleep_ms(5);
                b0 = Z80CPU_readPhysicalMem(cpu, 0x0000);
                b1 = Z80CPU_readPhysicalMem(cpu, 0x0001);
                if (b0 == 0x18 && b1 == 0x04)
                {
                    romDetected = true;
                    break;
                }
            }
            if (romDetected)
            {
                mz2000BootMode = true;
                debugf("MZ2000_Reset: physical, ROM at 0000 (%02X %02X) → BST\r\n", b0, b1);
            }
            else
            {
                mz2000BootMode = false;
                debugf("MZ2000_Reset: physical, RAM at 0000 (%02X %02X) → NST\r\n", b0, b1);
            }
        }

        // Reset PPI/VRAM tracking state when entering boot mode — the physical
        // 8255 and PIO are reset by the hardware RESET, and the IPL will
        // reconfigure them from scratch.
        if (mz2000BootMode)
        {
            mz2000PpiC = 0;
            mz2000PioA = 0;
            mz2000VramEnabled = false;
            mz2000CharMode = false;
        }

        // Apply PSRAM mapping for the current mode.
        if (mz2000BootMode)
            mz2000RemapBoot(cpu);
        else
            mz2000RemapNormal(cpu);
    }

    // Call interface reset handlers if board installed.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        //debugf("IF_RST[%d]: %s active=%d\r\n", i, interfaceFuncMap[i].interfaceFuncName, interfaceFuncMap[i].active);
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].resetFuncPtr(cpu);
        }
    }

    return (result);
}

// Poll Callback handler.
uint8_t __func_in_RAM(MZ2000_PollCB)(t_Z80CPU *cpu)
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
uint8_t MZ2000_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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

// Driver to configure the emulation as an MZ-2000 device to enable execution of code from hardware or
// within internal memory only going to hardware for I/O and video RAM.
//
// MZ-2000 Memory Map:
//   Boot mode (BST — power-on default):
//     0x0000-0x7FFF : IPL ROM (32K)
//     0x8000-0xFFFF : RAM (32K)
//   Normal mode (NST — after IPL loads program):
//     0x0000-0x7FFF : RAM (content swapped from 0x8000-0xFFFF)
//     0x8000-0xFFFF : RAM (second bank)
//   VRAM paging (PIO A7=1):
//     0xD000-0xD7FF : Character VRAM (PIO A6=1)
//     0xC000-0xFFFF : Graphics VRAM (PIO A6=0, bank via port 0xF7)
//
// Unlike the MZ-80A, the MZ-2000 has NO memory-mapped I/O — all peripherals are in the
// I/O port space. The entire 64K address space is ROM/RAM/VRAM.
//
// Parameters: cpu = primary structure containing Z80 CPU configuration and Z80 state.
//             appConfig = application specific configuration area within the FlashRAM.
//             config = Structure containing driver configuration information.
//             ifName = When set and config = NULL, validate the interface name against known supported interfaces.
uint8_t MZ2000_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    // Locals.
    uint8_t result = 0;
    char *fileBuffer = NULL;
    (void)fileBuffer;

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
    else
    {
        // Call to configure the driver.
        if (ifName == NULL && config != NULL)
        {
            bool isPhysical = config->isPhysical;
            mz2000IsPhysical = isPhysical;

            // Initial state: boot mode (BST), VRAM disabled.
            mz2000BootMode    = true;
            mz2000PpiC       = 0;
            mz2000PioA       = 0;
            mz2000VramEnabled = false;
            mz2000CharMode    = false;

            // Setup the memory map.
            // Boot mode: 0x0000-0x7FFF = IPL ROM, 0x8000-0xFFFF = RAM.
            // No memory-mapped I/O on MZ-2000 — entire address space is ROM/RAM.
            for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
            {
                uint32_t memType = MEMBANK_TYPE_PHYSICAL;
                uint32_t memPtr = 0x00000000;
                uint8_t waitStates = 0;
                bool tCycSync = false;
                switch (idx)
                {
                    // 0x0000:0x7FFF = IPL ROM (32K).
                    case 0 ... 63:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_ROM;
                            tCycSync = true;
                        }
                        break;

                    // 0x8000:0xCFFF = RAM.
                    case 64 ... 103:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_RAM;
                            waitStates = 0;
                            tCycSync = false;
                        }
                        break;

                    // 0xD000:0xD7FF = Character VRAM region.
                    // In PHYSICAL mode, mark as PHYSICAL_VRAM for display timing.
                    // In VIRTUAL mode, starts as RAM (VRAM paging is off at power-on).
                    // The PIO handler will apply PHYSICAL_VRAM overlay when enabled.
                    case 104 ... 107:
                        if (isPhysical)
                            memType = MEMBANK_TYPE_PHYSICAL_VRAM;
                        else
                        {
                            memType = MEMBANK_TYPE_RAM;
                            waitStates = 0;
                            tCycSync = false;
                        }
                        break;

                    // 0xD800:0xFFFF = RAM.
                    case 108 ... 127:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_RAM;
                            waitStates = 0;
                            tCycSync = false;
                        }
                        break;
                }
                cpu->_membankPtr[idx] = (memType << 24) | (MZ2000_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ2000_MEMBANK_0][idx].waitStates = waitStates;
                cpu->_memAttr[MZ2000_MEMBANK_0][idx].tCycSync = tCycSync;
                cpu->_z80PSRAM->memPtr[idx] = memPtr;
            }

            // Clear memory-mapped I/O function pointers (MZ-2000 has no memory-mapped I/O).
            for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
            {
                cpu->_z80PSRAM->memioPtr[idx] = (t_MemoryFunc) NULL;
            }
            memset(cpu->memioMap, 0, MEMIO_BITMAP_SIZE);

            // Is a CMT (virtual cassette) interface configured for this machine? It decides whether the E0-E3 8255 PPI
            // handler is installed in PHYSICAL mode (see below).
            bool cmtEnabled = false;
            for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
            {
                if (strcasecmp(config->ifConfig[ifIdx].name, "CMT") == 0)
                {
                    cmtEnabled = true;
                    break;
                }
            }

            // Setup I/O port handlers.
            for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
            {
                t_MemoryFunc ioPtr = (t_MemoryFunc) NULL;

                // 8255 PPI (0xE0-0xE3). In VIRTUAL mode the handler is always installed (it drives the emulated BST/NST
                // memory remap). In PHYSICAL mode the real hardware performs BST/NST and drives the real cassette, so the
                // handler is installed ONLY when a virtual CMT is present - to intercept/overlay the cassette bits and
                // hold the real deck idle. Without a CMT, PHYSICAL mode leaves E0-E3 unhooked (native timing). The
                // handler is physical-aware (skips the BST/NST remap when physical).
                if (((idx & 0xff) >= 0xE0 && (idx & 0xff) <= 0xE3) && (!isPhysical || cmtEnabled))
                    ioPtr = (t_MemoryFunc) MZ2000_IO_PPI;

                if (!isPhysical)
                {
                    // 8253 PIT (0xE4-0xE7): pass through to physical hardware.
                    // No handler installed — physical PIT provides accurate timing.

                    // Z80 PIO Port A (0xE8): track VRAM paging, pass through to physical.
                    if ((idx & 0xff) == 0xE8)
                        ioPtr = (t_MemoryFunc) MZ2000_IO_PIO;

                    // PIO Port A control (0xE9), Port B (0xEA), Port B control (0xEB):
                    // No handler — pass through to physical for keyboard and PIO config.

                    // Colour CRT ports (0xF4-0xF7):
                    // No handler — pass through to physical for graphics bank selection.
                }
                // Debug output handler (both PHYSICAL and VIRTUAL).
                if ((idx & 0xff) == 0x50) ioPtr = (t_MemoryFunc) MZ2000_IO_Debug;
                cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
            }


            // If not physical, copy the IPL ROM from the mainboard into internal PSRAM.
            if (!isPhysical)
            {
                // Copy IPL ROM (32K) to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ2000_MEMBANK_0 << 16) | 0x0000, 0x0000, 0x8000);
            }

            // Save the initial RAM mapping for 0xC000-0xFFFF (used by VRAM overlay logic).
            for (int idx = 96; idx < 128; idx++)
                mz2000RamBlocks[idx - 96] = cpu->_membankPtr[idx];

            // Install reset handler.
            config->resetPtr = MZ2000_Reset;

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "MZ-2000";
#endif

            // Install polling loop handler.
            config->pollPtr = MZ2000_PollCB;

            // Install task processing handler.
            config->taskPtr = MZ2000_TaskProcessor;

            // Set machine type for shared interfaces (MZ8BFI uses this for FDC geometry).
            MZ8BFI_machineType = MZ_2000;

            // The MZ-2000 cassette is I/O-commanded: request the controlled CMT family so CMT_Init installs no memory
            // hook. (Transport delegation from this driver's PPI handler to CMT_ControlledIO is still to be wired.)
            CMT_requestedFamily = CMT_FAMILY_CONTROLLED;
            CMT_requestedCtrlVariant = CMT_CV_MZ2000;  // active-low Port A + APSS (differs from the MZ-80B dialect).

            // Go through each interface and perform necessary configuration.
            for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
            {
                isPhysical = config->ifConfig[ifIdx].isPhysical;

                // Load up any ROM data as specified in the LoadAddr mapping for this interface/ROM.
                for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
                {
                    if (Z80CPU_ReadROM(appConfig,
                                       config->ifConfig[ifIdx].romConfig[romIdx].romFile,
                                       cpu,
                                       &config->ifConfig[ifIdx].romConfig[romIdx],
                                       MZ2000_readROMData,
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
                        if (interfaceFuncMap[i].initFuncPtr(cpu, (t_drvIFConfig *) &config->ifConfig[ifIdx]) != 0)
                        {
                            interfaceFuncMap[i].active = true;
                        }
                    }
                }
            }

            // Force refreshEnable so Z80CPU_refreshDRAM is called during virtual fetches.
            if (config->isPhysical)
            {
                cpu->refreshEnable = true;
            }

            // Debug: dump memory attributes for key blocks to verify tCycSync and waitStates.
            debugf("MZ2000_Init: Memory attributes (bank 0):\r\n");
            for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
            {
                uint32_t mbp = cpu->_membankPtr[idx];
                uint8_t ws = cpu->_memAttr[0][idx].waitStates;
                bool ts = cpu->_memAttr[0][idx].tCycSync;
                uint8_t type = mbp >> 24;
                if (type != MEMBANK_TYPE_PHYSICAL || ws != 0 || ts)
                {
                    debugf("  [%3d] %04X: type=%d ws=%d sync=%d mbp=%08X\r\n",
                           idx, idx * MEMORY_BLOCK_SIZE, type, ws, ts, mbp);
                }
            }
        }
    }

    return (result);
}

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
