/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ700.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ700
//                  This file contains setup and drivers to mimic a Sharp MZ700 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2025 v1.0 - Initial write.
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
#include "drivers/Sharp/TZFS.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/QDDrive.h"
#include "drivers/Sharp/MZ-1E05.h"
#include "drivers/Sharp/MZ-1E14.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ-1E19.h"
#include "drivers/Sharp/MZ-1R12.h"
#include "drivers/Sharp/MZ-1R18.h"
#include "drivers/Sharp/MZ-1R23.h"
#include "drivers/Sharp/MZ-1R37.h"
#include "drivers/Sharp/PIO-3034.h"
#include "drivers/Sharp/Celestite.h"
#include "drivers/Sharp/MZ8BIO3.h"
#include "drivers/Sharp/MZ1E24.h"
#include "drivers/Sharp/MZ700.h"

// Map to contain interface name against method to initialise it.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"RFS", false, RFS_Init, RFS_Reset, RFS_PollCB, RFS_TaskProcessor},
    {"TZFS", false, TZFS_Init, TZFS_Reset, TZFS_PollCB, TZFS_TaskProcessor},
    {"MZ-1E05", false, MZ1E05_Init, MZ1E05_Reset, MZ1E05_PollCB, MZ1E05_TaskProcessor},
    {"MZ-1E14", false, MZ1E14_Init, MZ1E14_Reset, MZ1E14_PollCB, MZ1E14_TaskProcessor},
    {"MZ-1E19", false, MZ1E19_Init, MZ1E19_Reset, MZ1E19_PollCB, MZ1E19_TaskProcessor},
    {"MZ-1R12", false, MZ1R12_Init, MZ1R12_Reset, MZ1R12_PollCB, MZ1R12_TaskProcessor},
    {"MZ-1R18", false, MZ1R18_Init, MZ1R18_Reset, MZ1R18_PollCB, MZ1R18_TaskProcessor},
    {"MZ-1R23", false, MZ1R23_Init, MZ1R23_Reset, MZ1R23_PollCB, MZ1R23_TaskProcessor},
    {"MZ-1R37", false, MZ1R37_Init, MZ1R37_Reset, MZ1R37_PollCB, MZ1R37_TaskProcessor},
    {"PIO-3034", false, PIO3034_Init, PIO3034_Reset, PIO3034_PollCB, PIO3034_TaskProcessor},
    {"Celestite", false, Celestite_Init, Celestite_Reset, Celestite_PollCB, Celestite_TaskProcessor},
    {"MZ-8BIO3", false, MZ8BIO3_Init, SIOCard_Reset, SIOCard_PollCB, SIOCard_TaskProcessor},
    {"MZ-1E24", false, MZ1E24_Init, SIOCard_Reset, SIOCard_PollCB, SIOCard_TaskProcessor},
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[MZ700_MEMBANK_0]);

static t_MZ700Ctrl MZ700Ctrl;

// -----------------------------------------------------------------------
// Comprehensive Intel 8253 PIT (Programmable Interval Timer) emulation.
// The MZ-700 uses an 8253 PIT at ports 0xB0-0xB3 clocked at ~895 kHz.
// Counter 0 = 0xB0, Counter 1 = 0xB1, Counter 2 = 0xB2, Control = 0xB3.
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
#define PIT_CLOCK_HZ      895000  // ~895 kHz clock input on MZ-700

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
    // Convert BCD to binary, decrement, convert back.
    uint16_t d0 = (val) & 0xF;
    uint16_t d1 = (val >> 4) & 0xF;
    uint16_t d2 = (val >> 8) & 0xF;
    uint16_t d3 = (val >> 12) & 0xF;
    uint16_t bin = d0 + d1 * 10 + d2 * 100 + d3 * 1000;
    if (bin == 0)
        bin = 10000;  // Wrap: 0 → 10000 (BCD 0000 → 9999 after decrement).
    bin--;
    d0 = bin % 10;
    d1 = (bin / 10) % 10;
    d2 = (bin / 100) % 10;
    d3 = (bin / 1000) % 10;
    return (uint16_t)(d0 | (d1 << 4) | (d2 << 8) | (d3 << 12));
}

// Get the effective count value for terminal count detection.
// A programmed count of 0 means 0x10000 (65536) in binary or 10000 in BCD.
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

    // Gate must be high for counting in modes 0, 2, 3, 4 (modes 1, 5 are edge-triggered,
    // but gate is assumed high, so they also count).
    if (!ctr->gate && (ctr->mode == 0 || ctr->mode == 2 || ctr->mode == 3 || ctr->mode == 4))
        return;

    absolute_time_t now = get_absolute_time();
    int64_t elapsedUs = absolute_time_diff_us(ctr->lastUpdate, now);
    if (elapsedUs <= 0)
        return;

    // Calculate clock ticks elapsed.
    uint32_t ticks = (uint32_t)((elapsedUs * (int64_t)PIT_CLOCK_HZ) / 1000000);
    if (ticks == 0)
        return;

    ctr->lastUpdate = now;

    if (ctr->bcd)
    {
        // BCD counting — decrement one tick at a time (slow but correct for BCD).
        // Limit to prevent excessive CPU usage if many ticks elapsed.
        if (ticks > 20000)
            ticks = 20000;
        for (uint32_t t = 0; t < ticks; t++)
        {
            ctr->count = pitBcdDecrement(ctr->count);
            if (ctr->count == 0)
            {
                switch (ctr->mode)
                {
                case 0:  // Interrupt on TC — output goes HIGH, counter keeps counting (wraps).
                    ctr->output = true;
                    break;
                case 1:  // One-shot — output goes HIGH at TC.
                    ctr->output = true;
                    ctr->counting = false;
                    return;
                case 2:  // Rate generator — reload, output pulse LOW for 1 tick then HIGH.
                    ctr->count = ctr->reload ? ctr->reload : 0x9999;
                    ctr->output = true;
                    break;
                case 3:  // Square wave — toggle output at half count.
                    ctr->count = ctr->reload ? ctr->reload : 0x9999;
                    ctr->output = !ctr->output;
                    break;
                case 4:  // SW strobe — output LOW for 1 tick at TC, then HIGH.
                    ctr->output = false;  // Pulse low.
                    ctr->counting = false;
                    return;
                case 5:  // HW strobe — same as mode 4 but hardware triggered.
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
    case 0:  // Interrupt on Terminal Count.
        // Counter counts down from loaded value. Output goes HIGH when count reaches 0.
        // Counter continues to count (wraps through 0xFFFF).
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

    case 1:  // Hardware Retriggerable One-Shot.
        // Output goes LOW on gate trigger, HIGH at terminal count.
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

    case 2:  // Rate Generator.
        // Counts down from N to 1. Output is HIGH for N-1, goes LOW for 1 tick, then reloads.
        {
            uint32_t rl = pitEffectiveCount(ctr);
            if (ticks >= c)
            {
                uint32_t rem = ticks - c;
                ctr->count = (uint16_t)(rl - (rem % rl));
                if (ctr->count == 0)
                    ctr->count = (uint16_t)rl;
                ctr->output = true;  // Output is HIGH except for 1 tick at TC.
            }
            else
            {
                ctr->count = (uint16_t)(c - ticks);
                ctr->output = (ctr->count != 1);  // Output LOW for 1 clock before reload.
            }
        }
        break;

    case 3:  // Square Wave Generator.
        // Output toggles at half the count value. Effective period = reload value.
        {
            uint32_t rl = pitEffectiveCount(ctr);
            uint32_t halfPeriod = rl / 2;
            if (halfPeriod == 0)
                halfPeriod = 1;

            // Calculate total phase position.
            uint32_t totalTicks;
            if (ticks >= c)
                totalTicks = ticks - c;
            else
            {
                ctr->count = (uint16_t)(c - ticks);
                break;
            }
            // Number of half-period toggles.
            uint32_t toggles = 1 + (totalTicks / halfPeriod);
            if (toggles & 1)
                ctr->output = !ctr->output;
            uint32_t rem = totalTicks % halfPeriod;
            ctr->count = (uint16_t)(halfPeriod - rem);
            if (ctr->count == 0)
                ctr->count = (uint16_t)halfPeriod;
        }
        break;

    case 4:  // Software Triggered Strobe.
        // Counts down from loaded value. Output goes LOW for 1 tick at TC, then HIGH.
        if (ticks >= c)
        {
            ctr->output = true;  // After the strobe pulse, output is HIGH.
            ctr->count = 0;
            ctr->counting = false;
        }
        else
        {
            ctr->count = (uint16_t)(c - ticks);
            ctr->output = true;
        }
        break;

    case 5:  // Hardware Triggered Strobe.
        // Same as mode 4 but requires gate rising edge to start.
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

// I/O handler for the 8253 PIT (ports 0xB0-0xB3).
uint8_t MZ700_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0x03;

    if (!pitInitialized)
    {
        for (int i = 0; i < PIT_NUM_COUNTERS; i++)
        {
            memset(&pitCounter[i], 0, sizeof(t_PITCounter));
            pitCounter[i].gate = true;
            pitCounter[i].output = true;  // Output starts HIGH for most modes.
            pitCounter[i].readLsbNext = true;
            pitCounter[i].writeLsbNext = true;
            pitCounter[i].rlMode = 3;  // Default LSB then MSB.
            pitCounter[i].lastUpdate = get_absolute_time();
        }
        pitInitialized = true;
    }

    // Control register (port 3, write only — reads return 0xFF).
    if (port == 3)
    {
        if (!read)
        {
            uint8_t ch = (data >> 6) & 0x03;
            uint8_t rl = (data >> 4) & 0x03;

            if (ch == 3)
            {
                // Read-back command (8254 only, not 8253). Ignore silently.
                return 0xFF;
            }

            if (rl == 0)
            {
                // Counter Latch Command — snapshot current counter value.
                // Only latch if not already latched (first latch wins until read).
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
                // Control Word — configure counter mode.
                pitCounter[ch].rlMode = rl;
                pitCounter[ch].mode = (data >> 1) & 0x07;
                pitCounter[ch].bcd = (data & 0x01) != 0;
                pitCounter[ch].readLsbNext = true;
                pitCounter[ch].writeLsbNext = true;
                pitCounter[ch].latched = false;
                pitCounter[ch].nullCount = true;
                pitCounter[ch].counting = false;

                // Set initial output state per mode.
                switch (pitCounter[ch].mode)
                {
                case 0:
                    pitCounter[ch].output = false;  // Mode 0: output starts LOW.
                    break;
                case 1:
                    pitCounter[ch].output = true;   // Mode 1: output starts HIGH.
                    break;
                case 2:
                case 3:
                    pitCounter[ch].output = true;   // Modes 2,3: output starts HIGH.
                    break;
                case 4:
                case 5:
                    pitCounter[ch].output = true;   // Modes 4,5: output starts HIGH.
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
        // Read counter value. If latched, return latched value; otherwise return live count.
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
        case 1:  // LSB only.
            result = (uint8_t)(val & 0xFF);
            ctr->latched = false;  // Reading completes the latch cycle.
            break;
        case 2:  // MSB only.
            result = (uint8_t)((val >> 8) & 0xFF);
            ctr->latched = false;
            break;
        case 3:  // LSB then MSB.
            if (ctr->readLsbNext)
            {
                ctr->readLsbNext = false;
                result = (uint8_t)(val & 0xFF);
            }
            else
            {
                ctr->readLsbNext = true;
                result = (uint8_t)((val >> 8) & 0xFF);
                ctr->latched = false;  // Both bytes read — release latch.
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
        // Write counter reload value.
        switch (ctr->rlMode)
        {
        case 1:  // LSB only.
            ctr->reload = (ctr->reload & 0xFF00) | data;
            ctr->count = ctr->reload;
            ctr->counting = true;
            ctr->nullCount = false;
            ctr->lastUpdate = get_absolute_time();
            break;
        case 2:  // MSB only.
            ctr->reload = (ctr->reload & 0x00FF) | ((uint16_t)data << 8);
            ctr->count = ctr->reload;
            ctr->counting = true;
            ctr->nullCount = false;
            ctr->lastUpdate = get_absolute_time();
            break;
        case 3:  // LSB then MSB.
            if (ctr->writeLsbNext)
            {
                ctr->reload = (ctr->reload & 0xFF00) | data;
                ctr->writeLsbNext = false;
                // In modes 0 and 4, counting stops after writing the first byte.
                // In modes 2 and 3, the old count continues until MSB is written.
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
// Each rom config element specifies a position in the file and the target within the memory.
void MZ700_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;

    // Check the passed data, exit if not correctly setup.
    if (cpu == NULL || config == NULL)
    {
        return;
    }

    // filepos - position in file where the current block is located.
    // position - place in the file data should be extracted to:-
    //     addr - 16bit address space to place data
    //     bank - one of ~64 banks of 64K in internal memory addr is located.
    //     size - size of the data chunk to extract from the file stream into [bank:addr]
    //

    // Loop through the buffer and if match to an address, copy in the data.
    for (uint32_t fileIdx = 0; fileIdx < len; fileIdx++)
    {
        // Go through the list of addresses and load the received data into the correct location as governed by the configuration.
        for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
        {
            // This block of data in the loadmap range?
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
// Each config element specifies a position in the ROM and the target within the memory.
void MZ700_readROMData(void *ctx, void *cfg, char *buf, int len)
{
    // Locals.
    t_Z80CPU *cpu = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;

    // Check the passed data, exit if not correctly setup.
    if (cpu == NULL || config == NULL)
    {
        return;
    }

    // position - place in the ROM where data should be extracted from:-
    //     addr - 16bit address space to place data
    //     bank - one of ~64 banks of 64K in internal memory addr is located.
    //     size - size of the data chunk to extract from the file stream into [bank:addr]

    // Go through the list of addresses and load the received data into the correct location as governed by the configuration.
    for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
    {
        uint32_t srcAddr = config->romAddr[loadIdx].position;
        uint32_t dstAddr = (uint32_t) (config->romAddr[loadIdx].bank * MEMORY_PAGE_SIZE) + (uint32_t) config->romAddr[loadIdx].addr;
        uint32_t size = (config->romAddr[loadIdx].size > len ? len : config->romAddr[loadIdx].size);
        size = (size > MEMORY_SIZE ? MEMORY_SIZE : size);

        // Skip any entries where starting position is larger than the ROM.
        if (config->romAddr[loadIdx].position > len)
            continue;

        // Copy the ROM out of FlashRAM and into Z80 banked RAM.
        for (uint32_t idx = 0; idx < size; idx++)
        {
            cpu->_z80PSRAM->RAM[dstAddr + idx] = buf[srcAddr + idx];
        }

        // If the ROM is in Bank 0, then consider this memory to be mapped into the physical machine address space. Setup pointers accordingly.
        if (config->romAddr[loadIdx].bank == 0)
        {
            // 78,79,7A,7B,7C,7D,7E,7F ; 80 ;
            for (int idx = config->romAddr[loadIdx].addr / MEMORY_BLOCK_SIZE;
                 idx < (config->romAddr[loadIdx].addr + config->romAddr[loadIdx].size) / MEMORY_BLOCK_SIZE;
                 idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ700_MEMBANK_0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ700_MEMBANK_0][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
    }

    return;
}

// Method to manage memory banks when running with internal RAM rather than physical RAM.
//  MZ700 memory mode switch.
//
//              MZ-700
//             |0000:0FFF|1000:CFFF|D000:FFFF
//             ------------------------------
//  OUT 0xE0 = |DRAM     |DRAM     |<last>
//  OUT 0xE1 = |<last>   |DRAM     |DRAM
//  OUT 0xE2 = |MONITOR  |DRAM     |<last>
//  OUT 0xE3 = |<last>   |DRAM     |Memory Mapped I/O
//  OUT 0xE4 = |MONITOR  |DRAM     |Memory Mapped I/O
//  OUT 0xE5 = |<last>   |DRAM     |Inhibit
//  OUT 0xE6 = |<last>   |DRAM     |<return to last>
//
// I/O handler for unconnected SIO ports (RS-232C at 0xB0-0xB3, etc.)
// Returns idle Z80-SIO status when read: TX Buffer Empty (bit 2), no Rx data (bit 0 = 0).
// This prevents BASIC from spinning on SIO status polls when the RS-232C board is not present.
uint8_t __func_in_RAM(MZ700_IO_SIO_NotPresent)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {
        uint8_t port = addr & 0x03;
        if (port == 1 || port == 3)
        {
            // Control/status port: TX Buffer Empty + All Send (bits 2,0 of WR0 readback).
            // Returning 0x2C = TX Buffer Empty (bit 2) + TX Underrun/EOM (bit 6) + CTS (bit 5)
            // This signals "ready to transmit, nothing received" — standard idle state.
            return 0x2C;
        }
        // Data port: no data available.
        return 0x00;
    }
    // Writes are silently ignored.
    return 0;
}

uint8_t __func_in_RAM(MZ700_IO_MemoryBankPorts)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t port = (uint8_t) addr & 0xff;

    // No action on Read. Return 0xFF to emulate floating bus (these are write-only ports).
    if (read)
        return (0xFF);

    if (port == 0xe0 && !MZ700Ctrl.loDRAMen)
    {
        // Enable lower 4K block as DRAM
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ700_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ700Ctrl.loDRAMen = true;
    }

    if (!MZ700Ctrl.inhibit && port == 0xe1 && !MZ700Ctrl.hiDRAMen)
    {
        // Revert the virtual CMT's E000 overlay to the underlying 8255 window first, so the save below captures the
        // real I/O mapping (not the RAM+memio overlay) - that restores correctly when hiDRAM is later disabled.
        CMT_unoverlay(cpu);
        // Enable upper 12K block as DRAM
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            MZ700Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)] = cpu->_membankPtr[idx];
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ700_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ700Ctrl.hiDRAMen = true;
        CMT_sync(cpu);  // E000-E1FF is now plain RAM -> drop the cassette overlay so BASIC's RAM access works.
    }

    if ((MZ700Ctrl.loDRAMen && port == 0xe2) || port == 0xe4)
    {
        // Enable lower 4K block as Monitor ROM
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ700_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ700Ctrl.loDRAMen = false;
    }

    if ((!MZ700Ctrl.inhibit && MZ700Ctrl.hiDRAMen && port == 0xe3) || (MZ700Ctrl.hiDRAMen && port == 0xe4))
    {
        // Enable upper 12K block as Memory mapped I/O
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = MZ700Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
        }
        MZ700Ctrl.hiDRAMen = false;
        CMT_sync(cpu);  // E000-E1FF is the 8255 window again -> re-establish the cassette overlay.
    }

    if (port == 0xe4)
    {
        MZ700Ctrl.inhibit = false;
    }

    if (port == 0xe5)
    {
        // Revert the CMT's E000 overlay first so the save captures the real 8255 window (see the hiDRAM case above).
        CMT_unoverlay(cpu);
        // Inhibit upper 12K block
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            MZ700Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)] = cpu->_membankPtr[idx];
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_UNKNOWN << 24) | (MZ700_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ700Ctrl.inhibit = true;
        CMT_sync(cpu);  // E000-E1FF inhibited (not the 8255) -> drop the overlay.
    }

    if (MZ700Ctrl.inhibit && port == 0xe6)
    {
        // Restore upper 16K block
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = MZ700Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
        }
        MZ700Ctrl.inhibit = false;
        CMT_sync(cpu);  // E000-E1FF is the 8255 window again -> re-establish the cassette overlay.
    }

    return (0);
}

// Debug handler, any byte output to this port will be sent to the debugf channel.
uint8_t __func_in_RAM(MZ700_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t port = (uint8_t) addr & 0xff;
    (void)port;

    // No action on Read.
    if (read)
        return (0xFF);

    debug_putchar(data);

    return (0);
}

// Reset handler.
// Reset pointers and control variables to initial state.
// Reset all interface cards if installed.
uint8_t MZ700_Reset(t_Z80CPU *cpu)
{
    // Locals.
    uint8_t result = 1;  // Allow hardware reset.

    debugf("MZ700_Reset: loDRAM=%d hiDRAM=%d inhibit=%d\r\n", MZ700Ctrl.loDRAMen, MZ700Ctrl.hiDRAMen, MZ700Ctrl.inhibit);

    if (MZ700Ctrl.loDRAMen == true)
    {
        // Enable lower 4K block as Monitor ROM
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ700_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
    }
    if (MZ700Ctrl.hiDRAMen == true)
    {
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = MZ700Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
        }
    }
    MZ700Ctrl.inhibit = false;
    MZ700Ctrl.loDRAMen = false;
    MZ700Ctrl.hiDRAMen = false;
    CMT_sync(cpu);  // Restore the cassette overlay for the reset (I/O) memory map (CMT_Reset re-syncs too).

    // Reset PIT emulation state so it re-initializes on next access.
    pitInitialized = false;

    // Clear Z80 RAM work areas that may hold stale data from the previous session.
    // The MZF header area (0x10F0-0x1167) and QD workspace (0x1130-0x1143) can contain
    // leftover values from BASIC or a previous QD boot. The QD boot code (QDBOOT in
    // rfs_bank4.asm) reads EXADR, DTADR, COMNT from this area and branches on their values.
    // If stale, these cause infinite loops or bad copies. Also clear the RFS startup variables
    // (0x1000-0x1037) to simulate a cold-start condition for the RFS initialization code.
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

    // The 8253 PIT has no hardware reset pin — after a Z80-only Physical Reset, it retains
    // whatever counter programming the previous session (e.g., BASIC) configured.
    // The monitor's QMODE enables PC2=1 (INTMSK) BEFORE reprogramming the 8253, so if
    // channel 2 has a small counter value left from BASIC, the Z80 gets flooded with
    // rapid interrupts (RST 38H → TIMIN loop) before ST0 can complete initialization.
    //
    // Fix: reprogram 8253 channel 2 directly via physical bus writes.
    // Control word 0xB0 = channel 2, RW both bytes, mode 0 (interrupt on terminal count).
    // Counter 0xA8C0 = 43200 = standard 12-hour RTC count used by the monitor.
    // This ensures channel 2 won't fire for a long time after QMODE enables interrupts.
    Z80CPU_writePhysicalMem(cpu, 0xE007, 0xB0);  // 8253 control: ch2, mode 0, RW both
    Z80CPU_writePhysicalMem(cpu, 0xE006, 0xC0);  // Counter LSB (0xA8C0 & 0xFF)
    Z80CPU_writePhysicalMem(cpu, 0xE006, 0xA8);  // Counter MSB (0xA8C0 >> 8)
    // Also mask PC2 as belt-and-suspenders — QMODE will re-enable it.
    Z80CPU_writePhysicalMem(cpu, 0xE003, 0x04);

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
// The handler is a method called to handle any logic which needs to occur in an interface outside of
// I/O access. The code should be absolute minimum in time as it will affect Z80 emulation timing accuracy,
// but needed as core 0 running the task could clash with core 1 and use of mutex will add similar delay.
// Any long running tasks should be assigned to core 0.
//uint8_t MZ700_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ700_PollCB)(t_Z80CPU *cpu)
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

// Task processing handler.
// This handler processes tasks, generally external, such as disk change.
uint8_t MZ700_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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

// Driver to configure the emulation as an MZ-700 device to enable execution of code from hardware or
// within internal memory only going hardware such as the video, ports etc.
// Parameters: cpu = primary structure containing Z80 CPU configuration and Z80 state.
//             appConfig = application specific configuration area within the FlashRAM.
//             config = Structure containing driver configuration information
//             ifName = When set and config = NULL, validate the interface name against known supported interfaces.
uint8_t MZ700_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    // Locals.
    uint8_t result = 0;
    char *fileBuffer = NULL;
    (void)fileBuffer;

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
            // Is this driver physical or virtual?
            // Virtual will occupy Bank 0 and Bank 1 of RAM, Bank 0 will be the standard MZ700 layout (ROM, RAM) and Bank 1 will be the paged in
            // RAM for 0x0000:0x0FFF, 0xD000:0xFFFF.
            bool isPhysical = config->isPhysical;

            // Memory map of the MZ-700.
            // 0000 - 0FFF  = Monitor ROM or RAM (MZ80A rom swap)
            // 1000 - CFFF  = RAM
            // D000 - D7FF  = VRAM
            // D800 - DFFF  = Colour VRAM (MZ700)
            // E000 - E003  = 8255
            // E004 - E007  = 8254
            // E008 - E00B  = LS367
            // E014         = Normat CRT display
            // E015         = Reverse CRT display
            // E200 - E2FF  = VRAM roll up/roll down.
            // E800 - EFFF  = User ROM socket or DD Eprom (MZ700)
            // F000 - F7FF  = Floppy Disk interface.
            // F800 - FFFF  = Floppy Disk interface.

            // Setup the memory and I/O as per a vanilla physical MZ-700.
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
                    //if(!isPhysical)
                    //{
                    //    memType = MEMBANK_TYPE_ROM;
                    //    waitStates = 1;
                    //    tCycSync = true;
                    //}
                    break;

                // 0x1000:0xCFFF = RAM
                case 8 ... 103:
                    if (!isPhysical)
                    {
                        memType = MEMBANK_TYPE_RAM;
                        waitStates = 1;
                        tCycSync = true;
                    }
                    break;

                // 0xD000:0xDFFF = VRAM
                // This region needs to be left physical as it controls underlying hardware.
                case 104 ... 111:
                    memType = MEMBANK_TYPE_PHYSICAL_VRAM;
                    break;

                // 0xE000:0xE7FF = Physical IO
                // This region needs to be left physical as it controls underlying hardware.
                case 112 ... 115:
                    memType = MEMBANK_TYPE_PHYSICAL_HW;
                    break;

                // 0xE800:0xEFFF = Empty
                case 116 ... 119:
                    if (!isPhysical)
                    {
                        memType = MEMBANK_TYPE_ROM;
                        waitStates = 1;
                        tCycSync = true;
                    }
                    break;

                // 0xF000:0xFFFF = Empty
                case 120 ... 127:
                    if (!isPhysical)
                    {
                        waitStates = 1;
                        tCycSync = true;
                        memType = MEMBANK_TYPE_ROM;
                    }
                    break;
                }
                cpu->_membankPtr[idx] = (memType << 24) | (MZ700_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ700_MEMBANK_0][idx].waitStates = waitStates;
                cpu->_memAttr[MZ700_MEMBANK_0][idx].tCycSync = tCycSync;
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
                if (!isPhysical)
                {
                    // RS-232C SIO ports (0xB0-0xB3) — return idle "not present" status in VIRTUAL mode.
                    // Prevents BASIC from hanging on SIO status polls when no RS-232C board is installed.
                    if ((idx & 0xff) >= 0xB0 && (idx & 0xff) <= 0xB3)
                    {
                        ioPtr = (t_MemoryFunc) MZ700_IO_SIO_NotPresent;
                    }
                    // Memory mapping ports must be assigned to an internal function so that each I/O operation on these ports calls
                    // the function to change internal memory layout. As these ports are not 16bit sensitive, mask out the MSB.
                    if ((idx & 0xff) >= 0xE0 && (idx & 0xff) <= 0xE6)
                    {
                        ioPtr = (t_MemoryFunc) MZ700_IO_MemoryBankPorts;
                    }
                }
                // Debug output handler.
                if ((idx & 0xff) == 0x50) ioPtr = (t_MemoryFunc) MZ700_IO_Debug;
                cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
            }

            // If not physical, we need to copy the ROMS from the mainboard into internal RAM.
            // These could be overridden by the drivers.
            if (!isPhysical)
            {
                // Copy monitor ROM to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ700_MEMBANK_0 << 16) | 0x0000, 0x0000, 0x1000);

                // Copy User ROM to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ700_MEMBANK_0 << 16) | 0xE800, 0xE800, 0x800);

                // Copy Floppy ROM to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ700_MEMBANK_0 << 16) | 0xF000, 0xF000, 0x1000);
            }

            // Initialise driver control state variables.
            MZ700Ctrl.regCtrl = 0;
            MZ700Ctrl.loDRAMen = false;
            MZ700Ctrl.hiDRAMen = false;
            MZ700Ctrl.inhibit = false;
            for (int idx = 0; idx < MZ700_UPPERMEM_BLOCKS; idx++)
            {
                MZ700Ctrl.upmembankPtr[idx] = 0x00000000;
            }

            // Install reset handler.
            config->resetPtr = MZ700_Reset;

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "MZ-700";
#endif

            // Install polling loop handler.
            config->pollPtr = MZ700_PollCB;

            // Install task processing handler.
            config->taskPtr = MZ700_TaskProcessor;

            // Go through each interface and perform necessary configuration.
            for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
            {
                // Is this interface physical or virtual?
                isPhysical = config->ifConfig[ifIdx].isPhysical;

                // Load up any ROM data as specified in the LoadAddr mapping for this interface/ROM.
                for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
                {
                    // Request read of the file from ROM and using callbacks we save the data into the required locations.
                    if (Z80CPU_ReadROM(appConfig,
                                       config->ifConfig[ifIdx].romConfig[romIdx].romFile,
                                       cpu,
                                       &config->ifConfig[ifIdx].romConfig[romIdx],
                                       MZ700_readROMData,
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

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
