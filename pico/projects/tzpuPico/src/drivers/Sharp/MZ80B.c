/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80B.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-80B
//                  This file contains setup and drivers to mimic a Sharp MZ-80B machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  Based on the MZ2000 driver but adapted for the MZ-80B memory map and peripherals.
//
//                  Key differences from MZ-2000:
//                    - 2K IPL ROM at 0x0000-0x07FF (vs 32K on MZ-2000)
//                    - All peripherals are I/O-mapped (no memory-mapped I/O)
//                    - BST/NST memory mode switching via 8255 PPI Port C bits (same as MZ-2000)
//                    - Monochrome display — no colour registers (vs 3 colour banks on MZ-2000)
//                    - VRAM paging via Z80 PIO Port A:
//                        A7: H = VRAM at 0xD000-0xFFFF (char at D000-DFFF, graphics at E000-FFFF)
//                        A6: H = VRAM at 0x5000-0x7FFF (char at 5000-5FFF, graphics at 6000-7FFF)
//                      Both A6 and A7 can be active simultaneously.
//                      (On MZ-2000: A7=enable VRAM, A6=char/graphics select — different semantics)
//                    - 2 optional graphic VRAM pages (GRPH I / GRPH II, 8K each) vs 3 colour banks
//                    - Port 0xF4 selects graphic page input/output (not colour)
//                    - 8253 PIT clocked at 31.25 kHz (derived from 16 MHz crystal)
//                    - 8255 PPI Port A: LED control + display reverse (different from MZ-2000)
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ2000 driver.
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
#include "drivers/Sharp/MZ8BIO3.h"
#include "drivers/Sharp/MZ1E24.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ80B.h"

// Map to contain interface name against method to initialise it.
static t_InterfaceFuncMap interfaceFuncMap[] = {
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
    {"MZ-8BIO3", false, MZ8BIO3_Init, SIOCard_Reset, SIOCard_PollCB, SIOCard_TaskProcessor},
    {"MZ-1E24", false, MZ1E24_Init, SIOCard_Reset, SIOCard_PollCB, SIOCard_TaskProcessor},
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},  // Virtual cassette (controlled family).
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// MZ-80B driver state.
static bool     mz80bIsPhysical      = false;  // True when the MZ-80B driver is in PHYSICAL mode.
static bool     mz80bBootMode        = true;   // True = BST (IPL ROM at 0x0000-0x07FF), False = NST (all RAM).
static bool     mz80bSoftReset       = false;  // True when reset was triggered by PPI handler (NST/BST I/O write).
static uint8_t  mz80bPpiC           = 0;       // 8255 PPI Port C current value (tracks BST/NST bits).
static uint8_t  mz80bPioA           = 0;       // Z80 PIO Port A current value (tracks VRAM paging).
static bool     mz80bVramHighEnabled = false;   // PIO A bit 7: VRAM paged at 0xD000-0xFFFF.
static bool     mz80bVramLowEnabled  = false;   // PIO A bit 6: VRAM paged at 0x5000-0x7FFF.
static uint32_t mz80bRamBlocksHigh[24];         // Saved RAM membankPtr for blocks 104-127 (0xD000-0xFFFF).
static uint32_t mz80bRamBlocksLow[24];          // Saved RAM membankPtr for blocks 40-63 (0x5000-0x7FFF).

// -----------------------------------------------------------------------
// Comprehensive Intel 8253 PIT (Programmable Interval Timer) emulation.
// The MZ-80B uses an 8253 PIT at I/O ports 0xE4-0xE7.
// Counter 0 = 0xE4 (31.25 kHz input, generates 1 second pulse),
// Counter 1 = 0xE5 (1 second input from Counter 0, generates 12 hour pulse),
// Counter 2 = 0xE6 (AM/PM flag from Counter 1 output),
// Control   = 0xE7.
//
// All three counters are configured as Mode 2 (rate generator), 16-bit binary.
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
#define PIT_CLOCK_HZ      4000000  // ~4 MHz clock input on MZ-80B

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

// I/O handler for the 8253 PIT (I/O ports 0xE4-0xE7 on MZ-80B).
uint8_t MZ80B_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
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
void MZ80B_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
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
void MZ80B_readROMData(void *ctx, void *cfg, char *buf, int len)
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
                cpu->_memAttr[MZ80B_MEMBANK_0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ80B_MEMBANK_0][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
        debugf("ROM_LOAD: file=%s bank=%d addr=%04x size=%d first=%02x\r\n",
               config->romFile, config->romAddr[loadIdx].bank,
               config->romAddr[loadIdx].addr, size, buf[srcAddr]);
    }

    return;
}

// Apply or remove the VRAM overlay on the two possible VRAM windows.
// MZ-80B has two independent VRAM address ranges controlled by PIO Port A:
//   A7=1: VRAM at 0xD000-0xFFFF (Character VRAM 0xD000-0xDFFF, Graphics VRAM 0xE000-0xFFFF)
//   A6=1: VRAM at 0x5000-0x7FFF (Character VRAM 0x5000-0x5FFF, Graphics VRAM 0x6000-0x7FFF)
// Both can be active simultaneously.
static void __func_in_RAM(mz80bApplyVramOverlay)(t_Z80CPU *cpu)
{
    // Restore underlying RAM mapping for 0xD000-0xFFFF (high window).
    for (int idx = 104; idx < 128; idx++)
        cpu->_membankPtr[idx] = mz80bRamBlocksHigh[idx - 104];

    // Restore underlying RAM mapping for 0x5000-0x7FFF (low window).
    for (int idx = 40; idx < 64; idx++)
        cpu->_membankPtr[idx] = mz80bRamBlocksLow[idx - 40];

    // Apply VRAM high overlay if enabled (PIO A bit 7): 0xD000-0xFFFF.
    if (mz80bVramHighEnabled)
    {
        // Character VRAM at 0xD000-0xDFFF (8 blocks: 104-111).
        for (int idx = 104; idx < 112; idx++)
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);

        // Graphics VRAM at 0xE000-0xFFFF (16 blocks: 112-127).
        for (int idx = 112; idx < 128; idx++)
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
    }

    // Apply VRAM low overlay if enabled (PIO A bit 6): 0x5000-0x7FFF.
    if (mz80bVramLowEnabled)
    {
        // Character VRAM at 0x5000-0x5FFF (8 blocks: 40-47).
        for (int idx = 40; idx < 48; idx++)
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);

        // Graphics VRAM at 0x6000-0x7FFF (16 blocks: 48-63).
        for (int idx = 48; idx < 64; idx++)
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL_VRAM << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
    }
}

// Remap PSRAM for boot mode (BST): IPL ROM at 0x0000-0x07FF, RAM at 0x0800-0xFFFF.
// The IPL ROM content in PSRAM bank 0 at 0x0000-0x07FF is preserved across mode switches.
static void __func_in_RAM(mz80bRemapBoot)(t_Z80CPU *cpu)
{
    debugf("MZ80B: Remap -> Boot mode (BST)\r\n");

    // 0x0000-0x07FF = ROM from PSRAM bank 0 (2K IPL ROM).
    for (int idx = 0; idx < 4; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].tCycSync = true;
    }
    // 0x0800-0x7FFF = Unmapped on real hardware, map as RAM in PSRAM for simplicity.
    for (int idx = 4; idx < 64; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].tCycSync = false;
    }
    // 0x8000-0xFFFF = RAM(I) from PSRAM bank 0.
    for (int idx = 64; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].tCycSync = false;
    }
    // Update saved RAM blocks for both VRAM windows and re-apply overlays.
    for (int idx = 40; idx < 64; idx++)
        mz80bRamBlocksLow[idx - 40] = cpu->_membankPtr[idx];
    for (int idx = 104; idx < 128; idx++)
        mz80bRamBlocksHigh[idx - 104] = cpu->_membankPtr[idx];
    mz80bApplyVramOverlay(cpu);
}

// Remap PSRAM for normal mode (NST): RAM at 0x0000-0xFFFF.
// 0x0000-0x7FFF maps to PSRAM bank 0 at offset 0x8000 (the content loaded by the IPL).
// 0x8000-0xFFFF maps to PSRAM bank 1 (second RAM bank).
static void __func_in_RAM(mz80bRemapNormal)(t_Z80CPU *cpu)
{
    debugf("MZ80B: Remap -> Normal mode (NST)\r\n");

    // 0x0000-0x7FFF = RAM from PSRAM bank 0 at offset 0x8000 (swapped content).
    for (int idx = 0; idx < 64; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ80B_MEMBANK_0 << 16) | ((idx + 64) * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].tCycSync = false;
    }
    // 0x8000-0xFFFF = RAM from PSRAM bank 1.
    for (int idx = 64; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ80B_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].waitStates = 0;
        cpu->_memAttr[MZ80B_MEMBANK_0][idx].tCycSync = false;
    }
    // Update saved RAM blocks for both VRAM windows and re-apply overlays.
    for (int idx = 40; idx < 64; idx++)
        mz80bRamBlocksLow[idx - 40] = cpu->_membankPtr[idx];
    for (int idx = 104; idx < 128; idx++)
        mz80bRamBlocksHigh[idx - 104] = cpu->_membankPtr[idx];
    mz80bApplyVramOverlay(cpu);
}

// 8255 PPI I/O handler (I/O ports 0xE0-0xE3).
// Intercepts writes to track BST/NST memory mode transitions. When NST or BST
// is detected, the PSRAM memory map is remapped IMMEDIATELY.
//
// MZ-80B 8255 Port A (output):
//   PA7: RVS LED
//   PA6: GRPH LED
//   PA5: SFT LOCK LED
//   PA4: Reverse B/W of entire display (L active)
//   PA3: Stop cassette
//   PA2: Play cassette
//   PA1: Prepare FF state
//   PA0: Activate reel motor
//
// MZ-80B 8255 Port B (input):
//   PB7: Break key detect during cassette play
//   PB6: Cassette data input
//   PB5: Tape set indicator (L = tape present)
//   PB4: Write protect pawl (L active)
//   PB3-PB1: Reserved
//   PB0: V-blank (fly-back between frames)
//
// MZ-80B 8255 Port C (output):
//   PC7: Cassette write data
//   PC6: Head amp READ/WRITE (H=READ, L=WRITE)
//   PC5: FF/REW latch
//   PC4: Eject (L active)
//   PC3: Start IPL (L active) — BST
//   PC2: Sound gate
//   PC1: Normal state (H active) — NST
//   PC0: Clear display (H active)
uint8_t __func_in_RAM(MZ80B_IO_PPI)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0x03;

    // Reads pass through to the physical PPI, then the CMT overlays its virtual cassette inputs (RDATA / tape-present /
    // write-protect on Port B / E1) in Virtual mode; every other port is returned unchanged.
    if (read)
        return CMT_ControlledIO(cpu, true, addr, Z80CPU_readPhysicalIO(cpu, addr));

    // In VIRTUAL mode, snoop Port C for the BST/NST memory-mode transitions and remap the emulated memory. In PHYSICAL
    // mode the real MZ-80B hardware performs the remap itself, so skip all of this and only intercept the cassette bits
    // below - this is what lets a virtual CMT attach to a physically-hosted MZ-80B.
    if (!mz80bIsPhysical)
    {
    // Track Port C state for BST/NST detection.
    if (port == 2)  // Port C direct write
    {
        uint8_t oldPpiC = mz80bPpiC;
        mz80bPpiC = data;

        // Detect NST rising edge (C1: 0->1) -> switch to normal mode.
        if ((data & 0x02) && !(oldPpiC & 0x02))
        {
            mz80bBootMode = false;
            mz80bRemapNormal(cpu);
            Z80CPU_writePhysicalIO(cpu, addr, data);
            mz80bSoftReset = true;
            cpu->forceReset = true;
            return 0;
        }
        // Detect BST falling edge (C3: 1->0) -> switch to boot mode.
        if (!(data & 0x08) && (oldPpiC & 0x08))
        {
            mz80bBootMode = true;
            mz80bRemapBoot(cpu);
            Z80CPU_writePhysicalIO(cpu, addr, data);
            mz80bSoftReset = true;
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
            uint8_t oldPpiC = mz80bPpiC;

            if (bitSet)
                mz80bPpiC |= (1 << bitNum);
            else
                mz80bPpiC &= ~(1 << bitNum);

            // Detect NST rising edge (C1: 0->1).
            if (bitNum == 1 && bitSet && !(oldPpiC & 0x02))
            {
                mz80bBootMode = false;
                mz80bRemapNormal(cpu);
                Z80CPU_writePhysicalIO(cpu, addr, data);
                mz80bSoftReset = true;
                cpu->forceReset = true;
                return 0;
            }
            // Detect BST falling edge (C3: 1->0).
            if (bitNum == 3 && !bitSet && (oldPpiC & 0x08))
            {
                mz80bBootMode = true;
                mz80bRemapBoot(cpu);
                Z80CPU_writePhysicalIO(cpu, addr, data);
                mz80bSoftReset = true;
                cpu->forceReset = true;
                return 0;
            }
        }
        else
        {
            // Mode set command: all Port C bits are cleared by hardware.
            mz80bPpiC = 0;
        }
    }
    }  // end !mz80bIsPhysical (in physical mode the real hardware handles BST/NST)

    // Delegate the cassette bits (Port A transport commands, Port C WDATA / head R-W / FF-REW / eject) to the CMT.
    // In PHYSICAL mode this is the ONLY interception done here; in VIRTUAL mode it runs for writes that did NOT trigger
    // an NST/BST remap above (those early-return), so the CMT never sees the PC1(NST)/PC3(BST) memory-mode bits.
    CMT_ControlledIO(cpu, false, addr, data);

    // When a virtual CMT is active, hold the REAL cassette transport idle so it can't drive (and possibly erase) a tape
    // physically in the deck. Suppress only the cassette bits; the non-cassette bits still reach the hardware:
    //   Port A  : keep LEDs PA4-7, force transport PA0-3 (motor/prep-FF/play/stop) to 0 (idle).
    //   Port C  : keep display/sound/NST/BST PC0-3, force cassette PC4-7 to their safe idle - PC4=1 (not ejecting,
    //             active-low), PC6=1 (head in READ so no erase), PC5=0 (no FF/REW), PC7=0 (WDATA low) -> nibble 0x50.
    //   Port C BSR (E3): a bit-set/reset aimed at a cassette bit (PC4-7) is dropped entirely; PC0-3 (incl NST/BST) pass.
    uint8_t phys = data;
    if (CMT_ControlledVirtualActive())
    {
        if (port == 0)
            phys = data & 0xF0;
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
// MZ-80B PIO Port A bit assignments:
//   A7: H = VRAM paged at 0xD000-0xFFFF (Character 0xD000-0xDFFF, Graphics 0xE000-0xFFFF)
//   A6: H = VRAM paged at 0x5000-0x7FFF (Character 0x5000-0x5FFF, Graphics 0x6000-0x7FFF)
//   A5: H = 80 character mode, L = 40 character mode
//   A4: L = All keyboard strobe lines active (any key detect)
//   A3-A0: Keyboard strobe line select
uint8_t __func_in_RAM(MZ80B_IO_PIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Reads pass through to physical PIO.
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    // Extract VRAM control bits.
    bool newVramHigh = (data & 0x80) != 0;  // A7: VRAM at 0xD000-0xFFFF
    bool newVramLow  = (data & 0x40) != 0;  // A6: VRAM at 0x5000-0x7FFF

    // Update memory map if VRAM paging state changed.
    if (newVramHigh != mz80bVramHighEnabled || newVramLow != mz80bVramLowEnabled)
    {
        mz80bVramHighEnabled = newVramHigh;
        mz80bVramLowEnabled  = newVramLow;
        mz80bApplyVramOverlay(cpu);
    }

    mz80bPioA = data;

    // Pass through to physical PIO for keyboard strobe and other effects.
    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// Debug handler, any byte output to this port will be sent to the debugf channel.
uint8_t __func_in_RAM(MZ80B_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = (uint8_t) addr & 0xff;
    (void)port;

    if (read)
        return (0xFF);

    debug_putchar(data);

    return (0);
}

// Reset handler.
// Always trusts mz80bBootMode for PSRAM remapping. The physical memory probe
// cannot be used because Z80CPU_reset() calls Z80CPU_ForceHostResetActive()
// which drives a 250ms hardware RESET that forces the MZ-80B back into BST
// (boot mode) regardless of the software-tracked mode — so the probe always
// detects BST.
//
// For software NST/BST (via PPI handler): mz80bBootMode was set by the handler.
// For physical resets (IPL button, external): mz80bBootMode defaults to BST
// since any physical reset on MZ-80B hardware returns to boot mode.
uint8_t MZ80B_Reset(t_Z80CPU *cpu)
{
    // In physical mode, return 0 to suppress picoZ80 driving /RESET — the MZ-80B's
    // reset circuit handles /RESET for NST/BST transitions and re-driving it would
    // interfere with the host's reset sequence.
    // In virtual mode, return 1 to allow normal hardware reset.
    uint8_t result = mz80bIsPhysical ? 0 : 1;

    // Reset PIT emulation state so it re-initializes on next access.
    pitInitialized = false;

    if (!mz80bIsPhysical)
    {
        if (mz80bSoftReset)
        {
            // Software-triggered reset (PPI handler detected NST/BST).
            // PPI handler already set mz80bBootMode and remapped PSRAM.
            mz80bSoftReset = false;
            debugf("MZ80B_Reset: software -> %s\r\n", mz80bBootMode ? "BST" : "NST");
        }
        else
        {
            // Physical reset (IPL button, power cycle, or RESET button).
            // On MZ-80B, IPL RESET always forces BST mode. RESET button only
            // generates Z80 reset in NST mode (does nothing in BST).
            //
            // Detect mode by reading the IPL ROM signature at physical 0x0000.
            // The MZ-80B IPL ROM is 2K. We check for non-RAM content.
            bool romDetected = false;
            uint8_t b0 = 0, b1 = 0;
            for (int retry = 0; retry < 10; retry++)
            {
                if (retry > 0)
                    sleep_ms(5);
                b0 = Z80CPU_readPhysicalMem(cpu, 0x0000);
                b1 = Z80CPU_readPhysicalMem(cpu, 0x0001);
                // MZ-80B IPL typically starts with a valid Z80 instruction.
                // Check for common IPL start patterns (JP, JR, DI, etc.)
                // and reject patterns that indicate RAM (00 00 or FF FF).
                if ((b0 != 0x00 || b1 != 0x00) && (b0 != 0xFF || b1 != 0xFF))
                {
                    romDetected = true;
                    break;
                }
            }
            if (romDetected)
            {
                mz80bBootMode = true;
                debugf("MZ80B_Reset: physical, ROM at 0000 (%02X %02X) -> BST\r\n", b0, b1);
            }
            else
            {
                mz80bBootMode = false;
                debugf("MZ80B_Reset: physical, RAM at 0000 (%02X %02X) -> NST\r\n", b0, b1);
            }
        }

        // Reset PPI/VRAM tracking state when entering boot mode — the physical
        // 8255 and PIO are reset by the hardware RESET, and the IPL will
        // reconfigure them from scratch.
        if (mz80bBootMode)
        {
            mz80bPpiC = 0;
            mz80bPioA = 0;
            mz80bVramHighEnabled = false;
            mz80bVramLowEnabled  = false;
        }

        // Apply PSRAM mapping for the current mode.
        if (mz80bBootMode)
            mz80bRemapBoot(cpu);
        else
            mz80bRemapNormal(cpu);
    }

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

// Poll Callback handler.
uint8_t __func_in_RAM(MZ80B_PollCB)(t_Z80CPU *cpu)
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
uint8_t MZ80B_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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

// Driver to configure the emulation as an MZ-80B device to enable execution of code from hardware or
// within internal memory only going to hardware for I/O and video RAM.
//
// MZ-80B Memory Map:
//   Boot mode (BST — power-on default):
//     0x0000-0x07FF : IPL ROM (2K)
//     0x0800-0x7FFF : Unmapped (no chip select on real hardware)
//     0x8000-0xFFFF : RAM(I) (32K)
//   Normal mode (NST — after IPL loads program):
//     0x0000-0x7FFF : RAM(I) (content swapped from 0x8000-0xFFFF)
//     0x8000-0xFFFF : RAM(II) (optional 32K expansion)
//   VRAM paging (PIO A7=1):
//     0xD000-0xDFFF : Character VRAM (2K, in 4K address window)
//     0xE000-0xFFFF : Graphics VRAM (8K, page selected by port 0xF4)
//   VRAM paging (PIO A6=1):
//     0x5000-0x5FFF : Character VRAM (2K, in 4K address window)
//     0x6000-0x7FFF : Graphics VRAM (8K, page selected by port 0xF4)
//
// Unlike the MZ-2000, the MZ-80B is monochrome with optional dual graphic VRAM pages
// (GRPH I / GRPH II, 8K each) instead of 3 colour banks. Port 0xF4 controls which
// graphic page the CPU accesses and which is displayed on the CRT.
//
// Parameters: cpu = primary structure containing Z80 CPU configuration and Z80 state.
//             appConfig = application specific configuration area within the FlashRAM.
//             config = Structure containing driver configuration information.
//             ifName = When set and config = NULL, validate the interface name against known supported interfaces.
uint8_t MZ80B_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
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
            mz80bIsPhysical = isPhysical;

            // Initial state: boot mode (BST), VRAM disabled.
            mz80bBootMode        = true;
            mz80bPpiC           = 0;
            mz80bPioA           = 0;
            mz80bVramHighEnabled = false;
            mz80bVramLowEnabled  = false;

            // Setup the memory map.
            // Boot mode: 0x0000-0x07FF = IPL ROM (2K), 0x0800-0xFFFF = RAM.
            // No memory-mapped I/O on MZ-80B — entire address space is ROM/RAM.
            for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
            {
                uint32_t memType = MEMBANK_TYPE_PHYSICAL;
                uint32_t memPtr = 0x00000000;
                uint8_t waitStates = 0;
                bool tCycSync = false;
                switch (idx)
                {
                    // 0x0000:0x07FF = IPL ROM (2K, 4 blocks).
                    case 0 ... 3:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_ROM;
                            tCycSync = true;
                        }
                        break;

                    // 0x0800:0x4FFF = RAM (unmapped on real HW in BST, map as RAM for PSRAM).
                    case 4 ... 39:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_RAM;
                            waitStates = 0;
                            tCycSync = false;
                        }
                        break;

                    // 0x5000:0x7FFF = VRAM low window / RAM.
                    // Only VRAM when PIO A6 is set; otherwise normal RAM.
                    // In PHYSICAL mode, leave as PHYSICAL — the hardware address
                    // decoder handles VRAM/RAM switching based on PIO signals.
                    // Marking as PHYSICAL_VRAM unconditionally adds bus cycle
                    // overhead to what is normally RAM, breaking FDC timing for
                    // software (e.g. CP/M) that loads code into these regions.
                    case 40 ... 63:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_RAM;
                            waitStates = 0;
                            tCycSync = false;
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

                    // 0xD000:0xFFFF = VRAM high window / RAM.
                    // Only VRAM when PIO A7 is set; otherwise normal RAM.
                    // Same reasoning as $5000-$7FFF above.
                    case 104 ... 127:
                        if (!isPhysical)
                        {
                            memType = MEMBANK_TYPE_RAM;
                            waitStates = 0;
                            tCycSync = false;
                        }
                        break;
                }
                cpu->_membankPtr[idx] = (memType << 24) | (MZ80B_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ80B_MEMBANK_0][idx].waitStates = waitStates;
                cpu->_memAttr[MZ80B_MEMBANK_0][idx].tCycSync = tCycSync;
                cpu->_z80PSRAM->memPtr[idx] = memPtr;
            }

            // Clear memory-mapped I/O function pointers (MZ-80B has no memory-mapped I/O).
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
                // hold the real deck idle. Without a CMT, PHYSICAL mode leaves E0-E3 unhooked so the ports go straight to
                // the hardware at native timing. The handler is physical-aware (skips the BST/NST remap when physical).
                if (((idx & 0xff) >= 0xE0 && (idx & 0xff) <= 0xE3) && (!isPhysical || cmtEnabled))
                    ioPtr = (t_MemoryFunc) MZ80B_IO_PPI;

                if (!isPhysical)
                {
                    // 8253 PIT (0xE4-0xE7): pass through to physical hardware.
                    // No handler installed — physical PIT provides accurate timing.

                    // Z80 PIO Port A (0xE8): track VRAM paging, pass through to physical.
                    if ((idx & 0xff) == 0xE8)
                        ioPtr = (t_MemoryFunc) MZ80B_IO_PIO;

                    // PIO Port A control (0xE9), Port B (0xEA), Port B control (0xEB):
                    // No handler — pass through to physical for keyboard and PIO config.

                    // Graphic VRAM page select (0xF4):
                    // No handler — pass through to physical for graphic page switching.
                    // (Controls which GRPH page CPU writes to and which is displayed.)
                }
                // Debug output handler (both PHYSICAL and VIRTUAL).
                if ((idx & 0xff) == 0x50) ioPtr = (t_MemoryFunc) MZ80B_IO_Debug;
                cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
            }


            // If not physical, copy the IPL ROM from the mainboard into internal PSRAM.
            if (!isPhysical)
            {
                // Copy IPL ROM (2K) to Bank 0.
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ80B_MEMBANK_0 << 16) | 0x0000, 0x0000, 0x0800);
            }

            // Save the initial RAM mapping for both VRAM window regions (used by VRAM overlay logic).
            for (int idx = 40; idx < 64; idx++)
                mz80bRamBlocksLow[idx - 40] = cpu->_membankPtr[idx];
            for (int idx = 104; idx < 128; idx++)
                mz80bRamBlocksHigh[idx - 104] = cpu->_membankPtr[idx];

            // Install reset handler.
            config->resetPtr = MZ80B_Reset;

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "MZ-80B";
#endif

            // Install polling loop handler.
            config->pollPtr = MZ80B_PollCB;

            // Install task processing handler.
            config->taskPtr = MZ80B_TaskProcessor;

            // Set machine type for shared interfaces (MZ8BFI uses this for FDC geometry).
            MZ8BFI_machineType = MZ_80B;

            // The MZ-80B cassette is I/O-commanded, not memory-mapped: request the controlled CMT family so CMT_Init
            // (called in the interface loop below) installs no memory hook and MZ80B_IO_PPI delegates E0-E3 to it.
            CMT_requestedFamily = CMT_FAMILY_CONTROLLED;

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
                                       MZ80B_readROMData,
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
            debugf("MZ80B_Init: Memory attributes (bank 0):\r\n");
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
