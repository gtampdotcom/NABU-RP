/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ1500.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-1500
//                  This file contains setup and drivers to mimic a Sharp MZ-1500 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  Based on the MZ-700 driver — the MZ-1500 is a superset of the MZ-700 with an
//                  inbuilt QD drive instead of CMT. Same memory map and I/O layout.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ-700 driver.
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
#include "drivers/Sharp/MZ-1E05.h"
#include "drivers/Sharp/MZ-1E14.h"
#include "drivers/Sharp/MZ-1E19.h"
#include "drivers/Sharp/MZ-1R12.h"
#include "drivers/Sharp/MZ-1R18.h"
#include "drivers/Sharp/MZ-1R23.h"
#include "drivers/Sharp/MZ-1R37.h"
#include "drivers/Sharp/PIO-3034.h"
#include "drivers/Sharp/Celestite.h"
#include "drivers/Sharp/MZ8BIO3.h"
#include "drivers/Sharp/MZ1E24.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ1500.h"

// Map to contain interface name against method to initialise it.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},  // Virtual cassette (simple family).
    {"RFS", false, RFS_Init, RFS_Reset, RFS_PollCB, RFS_TaskProcessor},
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
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[MZ1500_MEMBANK_0]);

static t_MZ1500Ctrl MZ1500Ctrl;

// -----------------------------------------------------------------------
// Comprehensive Intel 8253 PIT (Programmable Interval Timer) emulation.
// The MZ-1500 uses an 8253 PIT at ports 0xB0-0xB3 clocked at ~895 kHz.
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
#define PIT_CLOCK_HZ      895000  // ~895 kHz clock input on MZ-1500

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
uint8_t MZ1500_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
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
void MZ1500_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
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

// Callbacks for driver-level ROM loading. Each ROM type has its own callback
// that knows where to place the data. The config.json "rom" array has 3 entries:
//   rom[0] = Monitor ROM I  (4K) → Bank 0 at 0x0000-0x0FFF
//   rom[1] = Extended ROM   (6K) → Bank 0 at 0xE800-0xFFFF (E000-E7FF is hardware I/O, not enabled by ROM select)
//   rom[2] = CG-ROM         (4K) → Bank 39 at 0xD000-0xDFFF
// No loadaddr needed — the romIndex determines the destination.

// ROM index constants for driver-level ROM array.
#define MZ1500_ROM_MONITOR   0    // 4K Monitor ROM at 0x0000-0x0FFF.
#define MZ1500_ROM_EXTENDED  1    // 6K Extended ROM at 0xE800-0xFFFF.
#define MZ1500_ROM_CGROM     2    // 4K CG-ROM at Bank 39 0xD000-0xDFFF.

static int mz1500_romLoadIndex = 0;

void MZ1500_readDriverROM(void *ctx, void *cfg, char *buf, int len)
{
    t_Z80CPU *cpu = (t_Z80CPU *) ctx;
    (void)cfg;

    if (cpu == NULL || buf == NULL || len <= 0)
        return;

    int romIdx = mz1500_romLoadIndex++;

    switch (romIdx)
    {
        case MZ1500_ROM_MONITOR:
        {
            // Monitor ROM I: 4K → Bank 0 at 0x0000.
            uint32_t copyLen = (len > 0x1000) ? 0x1000 : (uint32_t)len;
            uint32_t dstAddr = (MZ1500_MEMBANK_0 * MEMORY_PAGE_SIZE) + 0x0000;
            for (uint32_t i = 0; i < copyLen; i++)
                cpu->_z80PSRAM->RAM[dstAddr + i] = buf[i];
            debugf("MZ1500_ROM: Monitor ROM loaded (%d bytes → Bank 0 : 0x0000)\r\n", copyLen);
            break;
        }
        case MZ1500_ROM_EXTENDED:
        {
            // Extended ROM: 6K → Bank 0 at 0xE800.
            // E000-E7FF is hardware I/O (not ROM), so ROM maps E800-FFFF.
            // If file is >6K (8K = full E000-FFFF dump), skip first 2K (the E000-E7FF gap).
            uint32_t srcOfs = 0;
            uint32_t dataLen = (uint32_t)len;
            if (dataLen > 0x1800)
            {
                srcOfs = dataLen - 0x1800;   // Skip leading bytes (E000-E7FF region).
                dataLen = 0x1800;
            }
            uint32_t dstAddr = (MZ1500_MEMBANK_0 * MEMORY_PAGE_SIZE) + 0xE800;
            for (uint32_t i = 0; i < dataLen; i++)
                cpu->_z80PSRAM->RAM[dstAddr + i] = buf[srcOfs + i];
            debugf("MZ1500_ROM: Extended ROM loaded (%d bytes, srcOfs=%d → Bank 0 : 0xE800)\r\n", dataLen, srcOfs);
            break;
        }
        case MZ1500_ROM_CGROM:
        {
            // CG-ROM: 4K → Bank 39 at 0xD000.
            uint32_t copyLen = (len > 0x1000) ? 0x1000 : (uint32_t)len;
            uint32_t dstAddr = (MZ1500_MEMBANK_CGROM * MEMORY_PAGE_SIZE) + 0xD000;
            for (uint32_t i = 0; i < copyLen; i++)
                cpu->_z80PSRAM->RAM[dstAddr + i] = buf[i];
            debugf("MZ1500_ROM: CG-ROM loaded (%d bytes → PSRAM 0x%06X)\r\n", copyLen, dstAddr);
            // Dump at offset 0xA00 where Japanese/MZ-700 ROMs differ (lowercase chars).
            if (copyLen > 0xA08)
            {
                debugf("MZ1500_ROM: CG buf[A00]: %02X %02X %02X %02X %02X %02X %02X %02X\r\n",
                       (uint8_t)buf[0xA00], (uint8_t)buf[0xA01], (uint8_t)buf[0xA02], (uint8_t)buf[0xA03],
                       (uint8_t)buf[0xA04], (uint8_t)buf[0xA05], (uint8_t)buf[0xA06], (uint8_t)buf[0xA07]);
                debugf("MZ1500_ROM: PSRAM[DA00]: %02X %02X %02X %02X %02X %02X %02X %02X\r\n",
                       cpu->_z80PSRAM->RAM[dstAddr+0xA00], cpu->_z80PSRAM->RAM[dstAddr+0xA01],
                       cpu->_z80PSRAM->RAM[dstAddr+0xA02], cpu->_z80PSRAM->RAM[dstAddr+0xA03],
                       cpu->_z80PSRAM->RAM[dstAddr+0xA04], cpu->_z80PSRAM->RAM[dstAddr+0xA05],
                       cpu->_z80PSRAM->RAM[dstAddr+0xA06], cpu->_z80PSRAM->RAM[dstAddr+0xA07]);
            }
            break;
        }
        default:
            debugf("MZ1500_ROM: unexpected ROM index %d, ignoring\r\n", romIdx);
            break;
    }
}

// Method to write out a stored ROM into the internal emulation RAM as directed by the configuration array.
// Each config element specifies a position in the ROM and the target within the memory.
void MZ1500_readROMData(void *ctx, void *cfg, char *buf, int len)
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
                cpu->_memAttr[MZ1500_MEMBANK_0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ1500_MEMBANK_0][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
    }

    return;
}

// Method to manage memory banks when running with internal RAM rather than physical RAM.
//  MZ1500 memory mode switch.
//
//              MZ-1500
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
uint8_t __func_in_RAM(MZ1500_IO_SIO_NotPresent)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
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

uint8_t __func_in_RAM(MZ1500_IO_MemoryBankPorts)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t port = (uint8_t) addr & 0xff;

    // No action on Read. Return 0xFF to emulate floating bus (these are write-only ports).
    if (read)
        return (0xFF);

    // Forward the write to physical hardware so the address decoder switches
    // physical memory banks to match the virtual state.
    Z80CPU_writePhysicalIO(cpu, addr, data);

    if (port == 0xe0 && !MZ1500Ctrl.loDRAMen)
    {
        // Enable lower 4K block as DRAM
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ1500_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ1500Ctrl.loDRAMen = true;
    }

    // E1h: D000-EFFF -> DRAM. Does NOT close PCG bank on MZ-1500.
    // F000-FFFF excluded — handled by priority logic below (PCG > DRAM > ROM).
    // E000-E7FF (8255/8253 hardware I/O) must ALWAYS remain physical — skip blocks 112-115.
    if (!MZ1500Ctrl.inhibit && port == 0xe1 && !MZ1500Ctrl.hiDRAMen)
    {
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0xF000 / MEMORY_BLOCK_SIZE); idx++)
        {
            if (idx >= (0xE000 / MEMORY_BLOCK_SIZE) && idx < (0xE800 / MEMORY_BLOCK_SIZE))
                continue;
            MZ1500Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)] = cpu->_membankPtr[idx];
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ1500_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ1500Ctrl.hiDRAMen = true;
    }

    if ((MZ1500Ctrl.loDRAMen && port == 0xe2) || port == 0xe4)
    {
        // Enable lower 4K block as Monitor ROM.
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ1500Ctrl.loDRAMen = false;
    }

    // E3h/E4h: D000-EFFF -> VRAM/KEY/TIMER. Does NOT close PCG bank on MZ-1500.
    // F000-FFFF excluded — handled by priority logic below.
    if ((!MZ1500Ctrl.inhibit && MZ1500Ctrl.hiDRAMen && port == 0xe3) || (MZ1500Ctrl.hiDRAMen && port == 0xe4))
    {
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0xF000 / MEMORY_BLOCK_SIZE); idx++)
        {
            if (idx >= (0xE000 / MEMORY_BLOCK_SIZE) && idx < (0xE800 / MEMORY_BLOCK_SIZE))
                continue;
            cpu->_membankPtr[idx] = MZ1500Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
        }
        MZ1500Ctrl.hiDRAMen = false;
    }

    // E4h: MONITOR ROM + VRAM/KEY/TIMER. Also closes PCG bank on MZ-1500.
    if (port == 0xe4)
    {
        MZ1500Ctrl.inhibit = false;
        if (MZ1500Ctrl.mode == MZ1500_MODE_MZ1500 && MZ1500Ctrl.pcgBankOpen)
        {
            MZ1500Ctrl.pcgBankOpen = false;
        }
    }

    if (port == 0xe5)
    {
        if (MZ1500Ctrl.mode == MZ1500_MODE_MZ1500)
        {
            // MZ-1500: Open PCG bank at F000-FFFF.
            // Bits 0-1 select: 00=CGROM, 01=PCG blue, 10=PCG red, 11=PCG green.
            MZ1500Ctrl.pcgBankSelect = data & 0x03;
            MZ1500Ctrl.pcgBankOpen = true;
        }
        else
        {
            // MZ-700 mode: Inhibit upper 12K block, skip E000-E7FF (always physical).
            for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
            {
                if (idx >= (0xE000 / MEMORY_BLOCK_SIZE) && idx < (0xE800 / MEMORY_BLOCK_SIZE))
                    continue;
                MZ1500Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)] = cpu->_membankPtr[idx];
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_UNKNOWN << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            }
            MZ1500Ctrl.inhibit = true;
        }
    }

    if (port == 0xe6)
    {
        if (MZ1500Ctrl.mode == MZ1500_MODE_MZ1500)
        {
            MZ1500Ctrl.pcgBankOpen = false;
        }
        else
        {
            // MZ-700 mode: Restore upper 16K block from inhibit, skip E000-E7FF.
            if (MZ1500Ctrl.inhibit)
            {
                for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
                {
                    if (idx >= (0xE000 / MEMORY_BLOCK_SIZE) && idx < (0xE800 / MEMORY_BLOCK_SIZE))
                        continue;
                    cpu->_membankPtr[idx] = MZ1500Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
                }
                MZ1500Ctrl.inhibit = false;
            }
        }
    }

    // MZ-1500 mode: compute memory mapping for D000-FFFF from current flags.
    // Per manual p.62-63: $E5 affects the entire $D000~$FFFF range.
    // E000-E7FF (hardware I/O) is always physical and skipped.
    if (MZ1500Ctrl.mode == MZ1500_MODE_MZ1500)
    {
        if (MZ1500Ctrl.pcgBankOpen)
        {
            // $E5 active: D000-FFFF (minus E000-E7FF) changes based on bank select.
            if (MZ1500Ctrl.pcgBankSelect == MZ1500_PCG_BANK_CGROM)
            {
                // Bank=0 (CG-ROM): D000-DFFF → PSRAM Bank 39 at D000 (virtual CG-ROM,
                // allows user override via config.json rom[2]).
                for (int idx = (0xD000 / MEMORY_BLOCK_SIZE); idx < (0xE000 / MEMORY_BLOCK_SIZE); idx++)
                {
                    cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ1500_MEMBANK_CGROM << 16) | (idx * MEMORY_BLOCK_SIZE);
                }
            }
            else
            {
                // Bank=1-3 (PCG planes): D000-DFFF → PHYSICAL (writes must hit real PCG RAM
                // so the display hardware can read them for video output).
                for (int idx = (0xD000 / MEMORY_BLOCK_SIZE); idx < (0xE000 / MEMORY_BLOCK_SIZE); idx++)
                {
                    cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                }
            }
            // E800-FFFF → PHYSICAL when $E5 active (hardware routing).
            for (int idx = (0xE800 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            }
        }
        else if (MZ1500Ctrl.hiDRAMen)
        {
            // $E1 active: D000-FFFF (minus E000-E7FF) → DRAM (Bank 1).
            for (int idx = (0xD000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
            {
                if (idx >= (0xE000 / MEMORY_BLOCK_SIZE) && idx < (0xE800 / MEMORY_BLOCK_SIZE))
                    continue;
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ1500_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
            }
        }
        else
        {
            // Default ($E3/$E4): D000-DFFF=VRAM, E800-FFFF=ROM (MZ-MON-ROM II in PSRAM).
            for (int idx = (0xD000 / MEMORY_BLOCK_SIZE); idx < (0xE000 / MEMORY_BLOCK_SIZE); idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            }
            for (int idx = (0xE800 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            }
        }
    }

    return (0);
}

// -----------------------------------------------------------------------
// PSG SN76489AN stub handler (MZ-1500 only).
// Ports: F2h = left channel, F3h = right channel, E9h = both channels.
// Write-only. The PSG is a sound-only device — reads return 0xFF.
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ1500_IO_PSG)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return 0xFF;

    // Forward write to physical PSG hardware so sound chip actually responds.
    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// -----------------------------------------------------------------------
// PCG control stub handler (MZ-1500 only).
// Ports: F0h = Text/PCG priority, F1h = Palette.
// Write-only. Reads return 0xFF.
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ1500_IO_PCG)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = (uint8_t)addr & 0xff;

    if (read)
        return 0xFF;

    // Forward write to physical PCG hardware.
    Z80CPU_writePhysicalIO(cpu, addr, data);

    if (port == 0xF0)
    {
        // Bit 1: Priority (0=Text colour > PCG > Text bg, 1=PCG > Text)
        // Bit 0: PCG display (0=hide, 1=show)
        MZ1500Ctrl.pcgPriority = data;
    }
    else if (port == 0xF1)
    {
        // Upper nibble: palette number, lower nibble: colour code.
        MZ1500Ctrl.pcgPalette = data;
    }

    return 0;
}

// Debug handler, any byte output to this port will be sent to the debugf channel.
uint8_t __func_in_RAM(MZ1500_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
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
uint8_t MZ1500_Reset(t_Z80CPU *cpu)
{
    // Locals.
    uint8_t result = 1;  // Allow hardware reset.

    debugf("MZ1500_Reset: mode=%s loDRAM=%d hiDRAM=%d inhibit=%d\r\n",
           MZ1500Ctrl.mode == MZ1500_MODE_MZ1500 ? "MZ-1500" : "MZ-700",
           MZ1500Ctrl.loDRAMen, MZ1500Ctrl.hiDRAMen, MZ1500Ctrl.inhibit);

    if (MZ1500Ctrl.loDRAMen == true)
    {
        // Enable lower 4K block as Monitor ROM
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
    }
    if (MZ1500Ctrl.hiDRAMen == true)
    {
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            // Skip E000-E7FF — 8255/8253 always stay physical.
            if (idx >= (0xE000 / MEMORY_BLOCK_SIZE) && idx < (0xE800 / MEMORY_BLOCK_SIZE))
                continue;
            cpu->_membankPtr[idx] = MZ1500Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
        }
    }
    MZ1500Ctrl.inhibit = false;
    MZ1500Ctrl.loDRAMen = false;
    MZ1500Ctrl.hiDRAMen = false;

    // Reset MZ-1500-specific PCG state.
    MZ1500Ctrl.pcgBankOpen = false;
    MZ1500Ctrl.pcgBankSelect = MZ1500_PCG_BANK_CGROM;
    MZ1500Ctrl.pcgPriority = 0;
    MZ1500Ctrl.pcgPalette = 0;

    // Restore D000-FFFF to default state (hardware RESET already resets physical latches).
    // D000-DFFF=VRAM, E000-E7FF stays PHYSICAL_HW, E800-FFFF=ROM (PSRAM).
    for (int idx = (0xD000 / MEMORY_BLOCK_SIZE); idx < (0xE000 / MEMORY_BLOCK_SIZE); idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
    }
    for (int idx = (0xE800 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
    }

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
//uint8_t MZ1500_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(MZ1500_PollCB)(t_Z80CPU *cpu)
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
uint8_t MZ1500_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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

// Driver to configure the emulation as an MZ-1500 device to enable execution of code from hardware or
// within internal memory only going hardware such as the video, ports etc.
// Parameters: cpu = primary structure containing Z80 CPU configuration and Z80 state.
//             appConfig = application specific configuration area within the FlashRAM.
//             config = Structure containing driver configuration information
//             ifName = When set and config = NULL, validate the interface name against known supported interfaces.
uint8_t MZ1500_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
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
            // Virtual will occupy Bank 0 and Bank 1 of RAM, Bank 0 will be the standard MZ1500 layout (ROM, RAM) and Bank 1 will be the paged in
            // RAM for 0x0000:0x0FFF, 0xD000:0xFFFF.
            bool isPhysical = config->isPhysical;

            // Memory map of the MZ-1500 (superset of MZ-700, identical layout).
            // The MZ-1500 has dip switches to select MZ-700 or MZ-1500 mode.
            // In MZ-1500 mode the inbuilt QD drive replaces the CMT.
            // 0000 - 0FFF  = Monitor ROM or RAM (bank switching)
            // 1000 - CFFF  = RAM
            // D000 - D7FF  = VRAM
            // D800 - DFFF  = Colour VRAM
            // E000 - E003  = 8255
            // E004 - E007  = 8254
            // E008 - E00B  = LS367
            // E014         = Normal CRT display
            // E015         = Reverse CRT display
            // E200 - E2FF  = VRAM roll up/roll down.
            // E800 - EFFF  = User ROM socket or DD Eprom
            // F000 - F7FF  = Floppy Disk interface / QD interface ROM.
            // F800 - FFFF  = Floppy Disk interface / QD interface ROM.

            // Setup the memory and I/O as per a vanilla physical MZ-1500.
            for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
            {
                uint32_t memType = MEMBANK_TYPE_PHYSICAL;
                uint32_t memPtr = 0x00000000;
                uint8_t waitStates = 0;
                bool tCycSync = false;
                switch (idx)
                {
                // 0x0000:0x0FFF = Monitor ROM.
                // Virtual mode: runs from PSRAM (mirrored from physical during init,
                // or overridden by user ROM via config.json).
                case 0 ... 7:
                    if (!isPhysical)
                    {
                        memType = MEMBANK_TYPE_ROM;
                        waitStates = 1;
                        tCycSync = true;
                    }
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

                // 0xE800:0xEFFF = MZ-MON-ROM II (part 1).
                case 116 ... 119:
                    if (!isPhysical)
                    {
                        memType = MEMBANK_TYPE_ROM;
                        waitStates = 1;
                        tCycSync = true;
                    }
                    break;

                // 0xF000:0xFFFF = MZ-MON-ROM II (part 2, F88C+ unused/0xFF).
                case 120 ... 127:
                    if (!isPhysical)
                    {
                        memType = MEMBANK_TYPE_ROM;
                        waitStates = 1;
                        tCycSync = true;
                    }
                    break;
                }
                cpu->_membankPtr[idx] = (memType << 24) | (MZ1500_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ1500_MEMBANK_0][idx].waitStates = waitStates;
                cpu->_memAttr[MZ1500_MEMBANK_0][idx].tCycSync = tCycSync;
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
                        ioPtr = (t_MemoryFunc) MZ1500_IO_SIO_NotPresent;
                    }
                    // Memory mapping ports must be assigned to an internal function so that each I/O operation on these ports calls
                    // the function to change internal memory layout. As these ports are not 16bit sensitive, mask out the MSB.
                    if ((idx & 0xff) >= 0xE0 && (idx & 0xff) <= 0xE6)
                    {
                        ioPtr = (t_MemoryFunc) MZ1500_IO_MemoryBankPorts;
                    }
                    // MZ-1500-specific I/O ports (active in both MZ-700 and MZ-1500 sub-modes,
                    // but the hardware ignores writes in MZ-700 mode; stubs are harmless).
                    // PSG SN76489AN: E9h (both), F2h (left), F3h (right).
                    if ((idx & 0xff) == 0xE9 || (idx & 0xff) == 0xF2 || (idx & 0xff) == 0xF3)
                    {
                        ioPtr = (t_MemoryFunc) MZ1500_IO_PSG;
                    }
                    // PCG display control: F0h (priority), F1h (palette).
                    if ((idx & 0xff) == 0xF0 || (idx & 0xff) == 0xF1)
                    {
                        ioPtr = (t_MemoryFunc) MZ1500_IO_PCG;
                    }
                }
                // Debug output handler.
                if ((idx & 0xff) == 0x50) ioPtr = (t_MemoryFunc) MZ1500_IO_Debug;
                cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
            }

            // If not physical, we need to copy the ROMS from the mainboard into internal RAM.
            // These could be overridden by the drivers.
            if (!isPhysical)
            {
                // Copy monitor ROM to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ1500_MEMBANK_0 << 16) | 0x0000, 0x0000, 0x1000);

                // Copy MZ-MON-ROM II to Bank 0 (E800-FFFF, contiguous IPL ROM).
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ1500_MEMBANK_0 << 16) | 0xE800, 0xE800, 0x800);
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ1500_MEMBANK_0 << 16) | 0xF000, 0xF000, 0x1000);

                // Mirror CG-ROM to Bank 39 at D000-DFFF (4K).
                // The CG-ROM is only accessible via $E5 bank=0, which maps it to D000-DFFF.
                // Select CG-ROM on the physical bus, copy it, then restore default state.
                // User-provided CG-ROM (rom[2] in config.json) overrides this mirror.
                Z80CPU_writePhysicalIO(cpu, 0xE5, 0x00);   // Select CG-ROM at D000-DFFF.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ1500_MEMBANK_CGROM << 16) | 0xD000, 0xD000, 0x1000);
                Z80CPU_writePhysicalIO(cpu, 0xE4, 0x00);   // Restore default memory map.

                // Note: The physical CGROM chip (Japanese) is read directly by the display
                // hardware for text-only programs. The virtual CG-ROM in Bank 39 is only
                // visible to the Z80 CPU via E5h bank=0. Programs that use PCG will read
                // the virtual CG-ROM and program PCG planes, which the display then uses.
                // Text-only programs (BASIC, monitor) show physical CGROM characters.
            }

            // Initialise driver control state variables.
            // Default to native MZ-1500 mode. On real hardware, dip switches select
            // MZ-700 mode (MZ1500_MODE_MZ700) or MZ-1500 mode (MZ1500_MODE_MZ1500).
            MZ1500Ctrl.mode = MZ1500_MODE_MZ1500;
            MZ1500Ctrl.regCtrl = 0;
            MZ1500Ctrl.loDRAMen = false;
            MZ1500Ctrl.hiDRAMen = false;
            MZ1500Ctrl.inhibit = false;
            MZ1500Ctrl.pcgBankOpen = false;
            MZ1500Ctrl.pcgBankSelect = MZ1500_PCG_BANK_CGROM;
            MZ1500Ctrl.pcgPriority = 0;
            MZ1500Ctrl.pcgPalette = 0;
            memset(MZ1500Ctrl.pcgSavedBankPtr, 0, sizeof(MZ1500Ctrl.pcgSavedBankPtr));
            for (int idx = 0; idx < MZ1500_UPPERMEM_BLOCKS; idx++)
            {
                MZ1500Ctrl.upmembankPtr[idx] = 0x00000000;
            }

            // Install reset handler.
            config->resetPtr = MZ1500_Reset;

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "MZ-1500";
#endif

            // Install polling loop handler.
            config->pollPtr = MZ1500_PollCB;

            // Install task processing handler.
            config->taskPtr = MZ1500_TaskProcessor;

            // Load driver-level ROM(s) if provided in config.json.
            // rom[0]=Monitor(4K), rom[1]=Extended(6K), rom[2]=CG-ROM(4K).
            // These override the physical ROM mirrors with user-supplied ROM data.
            mz1500_romLoadIndex = 0;
            debugf("MZ1500_Init: romCount=%d\r\n", config->romCount);
            for (int romIdx = 0; romIdx < config->romCount; romIdx++)
            {
                if (config->romConfig[romIdx].romFile != NULL)
                {
                    debugf("MZ1500_Init: loading ROM '%s'\r\n", config->romConfig[romIdx].romFile);
                    Z80CPU_ReadROM(appConfig,
                                   config->romConfig[romIdx].romFile,
                                   cpu,
                                   NULL,
                                   MZ1500_readDriverROM,
                                   NULL,
                                   0,
                                   0);
                }
            }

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
                                       MZ1500_readROMData,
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
