/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80A.c
// Created:         Apr 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-80A
//                  This file contains setup and drivers to mimic a Sharp MZ-80A machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  Based on the MZ700 driver but adapted for the MZ-80A memory map and peripherals.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Apr 2026 v1.0 - Initial write based on MZ700 driver.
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
#include "drivers/Sharp/QDDrive.h"
#include "drivers/Sharp/MZ80AFI.h"
#include "drivers/Sharp/MZ-1E14.h"
#include "drivers/Sharp/MZ-1E19.h"
#include "drivers/Sharp/MZ-1R12.h"
#include "drivers/Sharp/MZ-1R18.h"
#include "drivers/Sharp/MZ-1R37.h"
#include "drivers/Sharp/PIO-3034.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ80A.h"

// Map to contain interface name against method to initialise it.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},  // Virtual cassette (simple family).
    {"RFS",     false, RFS_Init,     RFS_Reset,     RFS_PollCB,     RFS_TaskProcessor},
    {"MZ80AFI", false, MZ80AFI_Init, MZ80AFI_Reset, MZ80AFI_PollCB, MZ80AFI_TaskProcessor},
    {"MZ-1E14", false, MZ1E14_Init,  MZ1E14_Reset,  MZ1E14_PollCB,  MZ1E14_TaskProcessor},
    {"MZ-1E19", false, MZ1E19_Init,  MZ1E19_Reset,  MZ1E19_PollCB,  MZ1E19_TaskProcessor},
    {"MZ-1R12", false, MZ1R12_Init,  MZ1R12_Reset,  MZ1R12_PollCB,  MZ1R12_TaskProcessor},
    {"MZ-1R18", false, MZ1R18_Init,  MZ1R18_Reset,  MZ1R18_PollCB,  MZ1R18_TaskProcessor},
    {"MZ-1R37", false, MZ1R37_Init, MZ1R37_Reset, MZ1R37_PollCB, MZ1R37_TaskProcessor},
    {"PIO-3034", false, PIO3034_Init, PIO3034_Reset, PIO3034_PollCB, PIO3034_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// MZ-80A driver state for MEMSW handling.
static bool mz80aIsPhysical  = false;       // True when the MZ80A driver is in PHYSICAL mode.
static bool mz80aMemSwitch   = false;       // True when the memory swap (0x0000<->0xC000) is active.

// RFS control structure — needed to keep rfsCtrl->memSwitch in sync for RFS bank select offset.
extern t_RFSCtrl *rfsCtrl;

// -----------------------------------------------------------------------
// Comprehensive Intel 8253 PIT (Programmable Interval Timer) emulation.
// The MZ-80A uses an 8253 PIT at memory-mapped addresses 0xE004-0xE007
// clocked at ~895 kHz.
// Counter 0 = 0xE004, Counter 1 = 0xE005, Counter 2 = 0xE006,
// Control = 0xE007.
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
#define PIT_CLOCK_HZ      895000  // ~895 kHz clock input on MZ-80A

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

// I/O handler for the 8253 PIT (memory-mapped at 0xE004-0xE007 on MZ-80A).
uint8_t MZ80A_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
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
void MZ80A_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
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
void MZ80A_readROMData(void *ctx, void *cfg, char *buf, int len)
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
                cpu->_memAttr[MZ80A_MEMBANK_0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ80A_MEMBANK_0][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
  debugf("ROM_LOAD: file=%s bank=%d addr=%04x size=%d first=%02x\r\n",
         config->romFile, config->romAddr[loadIdx].bank,
         config->romAddr[loadIdx].addr, size, buf[srcAddr]);
    }

    return;
}

// MZ-80A Memory Swap handler.
// On the MZ-80A, a read or write to 0xE00C toggles a hardware latch that swaps the Monitor ROM
// at 0x0000:0x0FFF with RAM at 0xC000:0xCFFF. This puts RAM at 0x0000 so CP/M can use the full
// low memory area. In PHYSICAL mode we must also trigger the hardware latch via a physical bus cycle;
// in VIRTUAL mode only the internal memory map needs updating.
uint8_t __func_in_RAM(MZ80A_IO_MEMSW)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = data;

    // Already switched — nothing to do.
    if (mz80aMemSwitch)
        return (result);

    // In PHYSICAL mode, trigger the hardware swap latch via the physical bus.
    if (mz80aIsPhysical)
    {
        Z80CPU_readPhysicalMem(cpu, MEMSW);
    }

    // Swap the internal memory map: 0x0000:0x0FFF <-> 0xC000:0xCFFF.
    uint8_t offset = 0xC000 / MEMORY_BLOCK_SIZE;
    for (int idx = 0; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
    {
        uint32_t memptr = cpu->_membankPtr[idx];
        uint8_t waitStates = cpu->_memAttr[MROM_BANK][idx].waitStates;
        bool tCycSync = cpu->_memAttr[MROM_BANK][idx].tCycSync;

        if (idx == 0)
        {
            debugf("MZ80A_MEMSW: %08x -> %08x (phys=%d)\r\n",
                   cpu->_membankPtr[idx], cpu->_membankPtr[idx + offset], mz80aIsPhysical);
            sleep_ms(1);
        }
        cpu->_membankPtr[idx] = cpu->_membankPtr[idx + offset];
        cpu->_memAttr[MROM_BANK][idx].waitStates = cpu->_memAttr[MROM_BANK][idx + offset].waitStates;
        cpu->_memAttr[MROM_BANK][idx].tCycSync = cpu->_memAttr[MROM_BANK][idx + offset].tCycSync;
        cpu->_membankPtr[idx + offset] = memptr;
        cpu->_memAttr[MROM_BANK][idx + offset].waitStates = waitStates;
        cpu->_memAttr[MROM_BANK][idx + offset].tCycSync = tCycSync;
    }
    mz80aMemSwitch = true;
    if (rfsCtrl)
        rfsCtrl->memSwitch = true;

    return (result);
}

// MZ-80A Memory Swap Reset handler.
// A read or write to 0xE010 reverses the swap: ROM returns to 0x0000, RAM returns to 0xC000.
uint8_t __func_in_RAM(MZ80A_IO_MEMSWR)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = data;

    // Not switched — nothing to do.
    if (!mz80aMemSwitch)
        return (result);

    // In PHYSICAL mode, trigger the hardware reverse-swap latch via the physical bus.
    if (mz80aIsPhysical)
    {
        Z80CPU_readPhysicalMem(cpu, MEMSWR);
    }

    // Reverse the swap: 0x0000:0x0FFF <-> 0xC000:0xCFFF.
    uint8_t offset = 0xC000 / MEMORY_BLOCK_SIZE;
    for (int idx = 0; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
    {
        uint32_t memptr = cpu->_membankPtr[idx];
        uint8_t waitStates = cpu->_memAttr[MROM_BANK][idx].waitStates;
        bool tCycSync = cpu->_memAttr[MROM_BANK][idx].tCycSync;

        if (idx == 0)
        {
            debugf("MZ80A_MEMSWR: %08x -> %08x (phys=%d)\r\n",
                   cpu->_membankPtr[idx], cpu->_membankPtr[idx + offset], mz80aIsPhysical);
            sleep_ms(1);
        }
        cpu->_membankPtr[idx] = cpu->_membankPtr[idx + offset];
        cpu->_memAttr[MROM_BANK][idx].waitStates = cpu->_memAttr[MROM_BANK][idx + offset].waitStates;
        cpu->_memAttr[MROM_BANK][idx].tCycSync = cpu->_memAttr[MROM_BANK][idx + offset].tCycSync;
        cpu->_membankPtr[idx + offset] = memptr;
        cpu->_memAttr[MROM_BANK][idx + offset].waitStates = waitStates;
        cpu->_memAttr[MROM_BANK][idx + offset].tCycSync = tCycSync;
    }
    mz80aMemSwitch = false;
    if (rfsCtrl)
        rfsCtrl->memSwitch = false;

    return (result);
}

// Debug handler, any byte output to this port will be sent to the debugf channel.
uint8_t __func_in_RAM(MZ80A_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = (uint8_t) addr & 0xff;
    (void)port;

    if (read)
        return (0xFF);

    debug_putchar(data);

    return (0);
}

// Reset handler.
// Reset pointers and control variables to initial state.
// Reset all interface cards if installed.
uint8_t MZ80A_Reset(t_Z80CPU *cpu)
{
    // Locals.
    uint8_t result = 1;  // Allow hardware reset.

    debugf("MZ80A_Reset\r\n");

    // Reset PIT emulation state so it re-initializes on next access.
    pitInitialized = false;

    // Clear Z80 RAM work areas that may hold stale data from the previous session.
    // RFS startup variables (0x1000-0x1037) and MZF header area (0x10F0-0x1167).
    for (uint16_t addr = 0x1000; addr < 0x1168; addr++)
    {
        uint8_t block = addr / MEMORY_BLOCK_SIZE;
        uint32_t membankptr = cpu->_membankPtr[block];
        uint8_t memType = membankptr >> 24;
        if (memType == MEMBANK_TYPE_RAM || memType == MEMBANK_TYPE_ROM)
        {
            uint32_t RAMaddr = membankptr & 0x7fffff;
            uint16_t blockaddr = addr & (MEMORY_BLOCK_SIZE - 1);
            cpu->_z80PSRAM->RAM[RAMaddr + blockaddr] = 0;
        }
    }

    // Reprogram 8253 channel 2 to prevent rapid interrupt flooding after reset.
    // Control word 0xB0 = channel 2, RW both bytes, mode 0 (interrupt on terminal count).
    // Counter 0xA8C0 = 43200 = standard 12-hour RTC count used by the monitor.
    Z80CPU_writePhysicalMem(cpu, 0xE007, 0xB0);  // 8253 control: ch2, mode 0, RW both
    Z80CPU_writePhysicalMem(cpu, 0xE006, 0xC0);  // Counter LSB (0xA8C0 & 0xFF)
    Z80CPU_writePhysicalMem(cpu, 0xE006, 0xA8);  // Counter MSB (0xA8C0 >> 8)
    // Mask PC2 as belt-and-suspenders — QMODE will re-enable it.
    Z80CPU_writePhysicalMem(cpu, 0xE003, 0x04);

    // Call interface reset handlers if board installed.
    // RFS_Reset will swap-back _membankPtr and clear rfsCtrl->memSwitch if MEMSW was active.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        //debugf("IF_RST[%d]: %s active=%d\r\n", i, interfaceFuncMap[i].interfaceFuncName, interfaceFuncMap[i].active);
        if (interfaceFuncMap[i].active)
        {
            result |= interfaceFuncMap[i].resetFuncPtr(cpu);
        }
    }

    // Reset MEMSW state. The hardware latch is cleared by the /RESET signal; the internal
    // _membankPtr swap-back was handled by RFS_Reset above (if RFS interface is active).
    mz80aMemSwitch = false;

    return (result);
}

// Poll Callback handler.
uint8_t __func_in_RAM(MZ80A_PollCB)(t_Z80CPU *cpu)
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
uint8_t MZ80A_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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

// Driver to configure the emulation as an MZ-80A device to enable execution of code from hardware or
// within internal memory only going hardware such as the video, ports etc.
// Parameters: cpu = primary structure containing Z80 CPU configuration and Z80 state.
//             appConfig = application specific configuration area within the FlashRAM.
//             config = Structure containing driver configuration information
//             ifName = When set and config = NULL, validate the interface name against known supported interfaces.
uint8_t MZ80A_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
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

            // Memory map of the MZ-80A.
            // 0000 - 0FFF  = Monitor ROM (SA-1510) or RAM (via MEMSW at E00C/E010)
            // 1000 - BFFF  = RAM
            // C000 - CFFF  = RAM (swap target for MEMSW 0000:0FFF <-> C000:CFFF)
            // D000 - D7FF  = VRAM (2K, 40x25=1000 chars standard, 80x25=2000 with Kuma 80 mod)
            // D800 - DFFF  = Unused (open bus)
            // E000 - E003  = 8255 PPI
            // E004 - E007  = 8253 PIT
            // E008 - E00B  = LS367
            // E00C         = MEMSW (swap ROM 0000:0FFF to C000:CFFF, RAM to 0000:0FFF)
            // E010         = MEMSWR (reverse the swap)
            // E800 - EFFF  = User ROM socket / RFS
            // F000 - FFFF  = Floppy Disk ROM (MZ80AFI)

            for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
            {
                uint32_t memType = MEMBANK_TYPE_PHYSICAL;
                uint32_t memPtr = 0x00000000;
                uint8_t waitStates = 0;
                bool tCycSync = false;
                switch (idx)
                {
                    // 0x0000:0x0FFF = Monitor ROM.
                    case 0 ... 7:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_RAM;
                        //    waitStates = 1;
                            tCycSync = true;
		        }
                        break;

                    // 0x1000:0xCFFF = RAM (includes 0xC000:0xCFFF MEMSW swap target)
                    case 8 ... 103:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_RAM;
                            waitStates = 0;
                            tCycSync = false;
                        }
                        break;

                    // 0xD000:0xD7FF = VRAM (2K character RAM, A0-A9)
                    // Must remain physical as it controls underlying video hardware.
                    case 104 ... 107:
                        memType = MEMBANK_TYPE_PHYSICAL_VRAM;
                        break;

                    // 0xD800:0xDFFF = Unused (open bus on MZ-80A, no colour RAM)
                    case 108 ... 111:
                        break;

                    // 0xE000:0xE7FF = Physical IO (8255, 8253, LS367, MEMSW/MEMSWR)
                    // Must remain physical as it controls underlying hardware.
                    case 112 ... 115:
                        memType = MEMBANK_TYPE_PHYSICAL_HW;
                        break;

                    // 0xE800:0xEFFF = User ROM / RFS
                    case 116 ... 119:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_ROM;
                            waitStates = 0;
                            tCycSync = true;
                        }
                        break;

                    // 0xF000:0xFFFF = Floppy ROM (MZ80AFI)
                    case 120 ... 127:
                        if (!isPhysical)
                        {
                            waitStates = 0;
                            tCycSync = true;
                            memType = MEMBANK_TYPE_ROM;
                        }
                        break;
                }
                cpu->_membankPtr[idx] = (memType << 24) | (MZ80A_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ80A_MEMBANK_0][idx].waitStates = waitStates;
                cpu->_memAttr[MZ80A_MEMBANK_0][idx].tCycSync = tCycSync;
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
                if ((idx & 0xff) == 0x50) ioPtr = (t_MemoryFunc) MZ80A_IO_Debug;
                cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
            }

            // If not physical, we need to copy the ROMS from the mainboard into internal RAM.
            if (!isPhysical)
            {
                // Copy monitor ROM to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ80A_MEMBANK_0 << 16) | 0x0000, 0x0000, 0x1000);

                // Copy User ROM to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ80A_MEMBANK_0 << 16) | 0xE800, 0xE800, 0x800);

                // Copy Floppy ROM to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ80A_MEMBANK_0 << 16) | 0xF000, 0xF000, 0x1000);
            }

            // Install reset handler.
            config->resetPtr = MZ80A_Reset;

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "MZ-80A";
#endif

            // Install polling loop handler.
            config->pollPtr = MZ80A_PollCB;

            // Install task processing handler.
            config->taskPtr = MZ80A_TaskProcessor;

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
                                       MZ80A_readROMData,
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

            // When the driver is PHYSICAL, interface ROM loading (MZ80A_readROMData) may have
            // changed F000-FFFF from PHYSICAL to ROM type. Restore to PHYSICAL so the hardware
            // ROM is used — the physical FDC hardware handles DRQ/A10 directly on the bus.
            if (config->isPhysical)
            {
                for (int idx = 0xF000 / MEMORY_BLOCK_SIZE; idx < 0x10000 / MEMORY_BLOCK_SIZE; idx++)
                {
                    cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL << 24) | (MZ80A_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                }
            }
            else
            {
                // VIRTUAL driver + PHYSICAL MZ80AFI interface: the floppy ROM is in virtual RAM
                // but the FDC is physical hardware. Install a software A10 toggle handler that
                // reads DRQ from the physical WD1773 to bridge the gap.
                for (int ifIdx2 = 0; ifIdx2 < config->ifCount; ifIdx2++)
                {
                    if (strncasecmp(config->ifConfig[ifIdx2].name, "MZ80AFI", 7) == 0 &&
                        config->ifConfig[ifIdx2].isPhysical)
                    {
                        MEMIO_SET(cpu, 0xF3FE, (t_MemoryFunc) MZ80AFI_IO_A10Toggle);
                        MEMIO_SET(cpu, 0xF3FF, (t_MemoryFunc) MZ80AFI_IO_A10Toggle);
                        break;
                    }
                }
            }

            // When any interface uses physical hardware, RFS bank switching will change
            // blocks from PHYSICAL to RAM type. The Z80 then fetches from virtual RAM
            // without generating physical M1/RFSH cycles, causing host DRAM to decay.
            // Force refreshEnable so Z80CPU_refreshDRAM is called during virtual fetches.
            if (config->isPhysical)
            {
                cpu->refreshEnable = true;
            }

            // Install MZ-80A MEMSW/MEMSWR handlers, overriding any installed by RFS_Init.
            // The MZ-80A has hardware MEMSW support — in PHYSICAL mode the handler must also
            // trigger the hardware latch via a physical bus cycle. RFS_Init installs its own
            // MEMSW handlers for use on machines without hardware MEMSW (e.g. MZ-700).
            mz80aIsPhysical = config->isPhysical;
            mz80aMemSwitch = false;
            MEMIO_SET(cpu, MEMSW,  (t_MemoryFunc) MZ80A_IO_MEMSW);
            MEMIO_SET(cpu, MEMSWR, (t_MemoryFunc) MZ80A_IO_MEMSWR);

            // Debug: dump memory attributes for key blocks to verify tCycSync and waitStates.
            debugf("MZ80A_Init: Memory attributes (bank 0):\r\n");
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
