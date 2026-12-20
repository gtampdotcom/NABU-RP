/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            RFS.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - RFS Monitor,
//                  This file contains setup and driver logic to implement the ROM Filing System on the
//                  picoZ80. RFS had its origins on the MZ-80A Rom Disk board and later cards.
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
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/RFS.h"
#include "ESP.h"

#ifndef MROMSIZE
#define MROMSIZE 4096                                           // Monitor ROM size (4K for MZ-700/MZ-80A).
#endif

static uint8_t sdRcvResponse[6 + SD_SECSIZE];
t_RFSCtrl *rfsCtrl;  // RFS control structure.

// Resolve the wait-state / T-cycle-sync for one banked-RAM location from the per-ROM timing captured in RFS_Init from the
// interface "loadaddr" config. Keyed on the absolute banked-RAM address (bank*64K + offset) — i.e. exactly where the ROM
// bytes were loaded — so it stays correct as the MROM/UROM windows page across the 512K banks. Later config entries win
// over earlier overlapping ones, letting a user drop in a narrower region (e.g. just the 0x0000 monitor window) to make
// that slice slower/faster. Anything not covered by a config entry uses the built-in default: 1 wait state, T-cycle synced.
static void rfsResolveTiming(uint32_t ramAddr, uint8_t *ws, bool *tc)
{
    *ws = 1;
    *tc = true;
    for (int i = rfsCtrl->romTimingCount - 1; i >= 0; i--)
    {
        uint32_t start = (uint32_t) rfsCtrl->romTiming[i].bank * MEMORY_PAGE_SIZE + rfsCtrl->romTiming[i].addr;
        if (ramAddr >= start && ramAddr < start + rfsCtrl->romTiming[i].size)
        {
            *ws = rfsCtrl->romTiming[i].wait;
            *tc = rfsCtrl->romTiming[i].sync;
            return;
        }
    }
}

// -----------------------------------------------------------------------------------------------
// Interface: RFS Monitor
// Description: A multi bank low level monitor system, providing enhancements over the original
//              MONITOR 1Z-0013A, including SD, ROM, Assembler/Disassembler and other tools.
//
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support the RFS Monitor.
// Memory map of the MZ-700.
// 0000 - 0FFF  = Monitor ROM or RAM (MZ80A rom swap)
// 1000 - CFFF  = RAM
// D000 - D7FF  = VRAM
// D800 - DFFF  = Colour VRAM (MZ700)
// E000 - E003  = 8255
// E004 - E007  = 8254
// E008 - E00B  = LS367
// E014         = Normal CRT display
// E015         = Reverse CRT display
// E200 - E2FF  = VRAM roll up/roll down.
// E800 - EFFF  = User ROM socket set to Virtual ROM
// F000 - F7FF  = Higher ROM left as configured
// F800 - FFFF  = Higher ROM left as configured
uint8_t RFS_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // Interface logic only for virtual device. Physical device doesnt need configuration.
    if (config->isPhysical)
        return (0);

    // First instance, allocate memory.
    if (rfsCtrl == NULL)
    {
        rfsCtrl = (t_RFSCtrl *) calloc(1, sizeof(t_RFSCtrl));
        if (!rfsCtrl)
        {
            debugf("Failed to allocate memory for the RFS control structure\r\n");
            return (0);
        }
    }

    // The RFS Board occupies the MROM slot 0x0000:0x0FFF and the User ROM slot 0xE800:0xEFFF. The actual part of the ROM which appears in these windows
    // is controlled by the REG_BANK1 (MROM) and REG_BANK2 (UROM) registers with the upper UROM registers provided in REG_CTRL.
    // So on initial setup, map the MROM page to point to the Z80 ROM area 0x00000 which is the base of the first 512K Flash ROM (virtual).

    // Setup the initial state of the latch up-counter, used to enable access to the programmable registers.
    rfsCtrl->upCntr = ((rfsCtrl->regCtrl & 0x20) >> 2) | ((rfsCtrl->regCtrl & 0x10) >> 2) | ((rfsCtrl->regCtrl & 0x08) >> 2);

    // Install hardware one-shot timers on I/O ports 0x51, 0x52, 0x53 (all upper-byte variants).
    // Timer delays = body-only T-states at 2MHz (excluding CALL/RET overhead
    // which still executes at emulation speed).
    // DLY3: NEG(8)+NEG(8)+LD(7)+JP(10)+42×(DEC(4)+JP(10))+RET(10) = 631T = 315µs
    // DLY2: LD(7)+13×(DEC(4)+JP(10))+RET(10)                      = 199T = 100µs
    // DLY1: LD(7)+14×(DEC(4)+JP(10))+RET(10)                      = 213T = 107µs
    rfsCtrl->timer[0].delayUs = 315;   // DLY3: 631 T-states = 315.5µs at 2MHz.
    rfsCtrl->timer[0].running = false;
    rfsCtrl->timer[1].delayUs = 100;   // DLY2/L0760: 199 T-states = 99.5µs at 2MHz.
    rfsCtrl->timer[1].running = false;
    rfsCtrl->timer[2].delayUs = 107;   // DLY1/L0759: 213 T-states = 106.5µs at 2MHz.
    rfsCtrl->timer[2].running = false;
    for (int hi = 0; hi < 256; hi++)
    {
        cpu->_z80PSRAM->ioPtr[(hi << 8) | RFS_TIMER0_PORT] = (t_MemoryFunc) RFS_IO_Timer0;
        cpu->_z80PSRAM->ioPtr[(hi << 8) | RFS_TIMER1_PORT] = (t_MemoryFunc) RFS_IO_Timer1;
        cpu->_z80PSRAM->ioPtr[(hi << 8) | RFS_TIMER2_PORT] = (t_MemoryFunc) RFS_IO_Timer2;
    }

    // Set waitStates=2 for the Monitor ROM (0x0000:0x0FFF) so each memory access
    // syncs to T1 + waits 2 additional clocks = 3 T-states (correct for Z80 memory
    // read M-cycles).  Combined with the +1 M1 extra wait in fetchOpcode, this gives
    // 4T per M1 cycle — matching native 2MHz Z80 bus timing exactly.
    // This makes DLY3/DLY1/DLY2 delay loops deterministic for CMT tape timing.
//    for (int idx = 0; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
//    {
//        cpu->_memAttr[0][idx].waitStates = 1;
//    }

    // Detect the SFD700-style RFS variant (MZ-800). The SFD700 uses port-based bank registers
    // (0x60/0x61/0x63) per its CPLD; every other (ROMDISK/picoZ80) build uses the coded-latch
    // memory registers at 0xEFF8:0xEFFF. They are mutually exclusive hardware. The MZ-800 commonly
    // runs under the MZ700 persona (MZ-700 compatibility mode), so the persona NAME is not a reliable
    // signal; instead key off the RFS interface's ROM filenames which carry the "MZ800" variant tag.
    rfsCtrl->isSFD700 = false;
    for (int r = 0; r < config->romCount; r++)
    {
        if (config->romConfig[r].romFile != NULL &&
            strstr(config->romConfig[r].romFile, "MZ800") != NULL)
        {
            rfsCtrl->isSFD700 = true;
            break;
        }
    }
    // Install Memory I/O handlers common to both register sets (SD-card SPI).
    MEMIO_SET(cpu, HWSPIDATA,  (t_MemoryFunc) RFS_IO_HWSPIDATA);
    MEMIO_SET(cpu, HWSPISTART, (t_MemoryFunc) RFS_IO_HWSPISTART);

    if (rfsCtrl->isSFD700)
    {
        // SFD700 (MZ-800): bank control via I/O ports. Register all 256 upper-byte variants as the
        // Z80 drives A15:A8 with the accumulator/reg during OUT (n),A.
        for (int hi = 0; hi < 256; hi++)
        {
            cpu->_z80PSRAM->ioPtr[(hi << 8) | SFD700_REG_EXXX] = (t_MemoryFunc) RFS_IO_SFD700EXXX;
            cpu->_z80PSRAM->ioPtr[(hi << 8) | SFD700_REG_FXXX] = (t_MemoryFunc) RFS_IO_SFD700FXXX;
            cpu->_z80PSRAM->ioPtr[(hi << 8) | SFD700_REG_0XXX] = (t_MemoryFunc) RFS_IO_SFD700ZXXX;
            cpu->_z80PSRAM->ioPtr[(hi << 8) | SFD700_MODE]     = (t_MemoryFunc) RFS_IO_SFD700MODE;
            cpu->_z80PSRAM->ioPtr[(hi << 8) | SFD700_REG_ROMSEL] = (t_MemoryFunc) RFS_IO_SFD700ROMSEL;
            cpu->_z80PSRAM->ioPtr[(hi << 8) | SFD700_REG_SPI]    = (t_MemoryFunc) RFS_IO_SFD700SPI;
            cpu->_z80PSRAM->ioPtr[(hi << 8) | SFD700_REG_MEMSW]  = (t_MemoryFunc) RFS_IO_SFD700MEMSW;
        }
        // NB: MEMSW/MEMSWR (MZ-80A 0000<->C000 ROM relocate) are deliberately NOT registered for the
        // MZ-800 - 0xE00C/0xE010 are touched by the host and the swap corrupts the 0x0000 mapping.
    }
    else
    {
        // ROMDISK / picoZ80: coded-latch bank-control registers in the 0xEFF8:0xEFFF window.
        MEMIO_SET(cpu, BNKCTRLRST, (t_MemoryFunc) RFS_IO_BNKCTRLRST);
        MEMIO_SET(cpu, BNKCTRLDIS, (t_MemoryFunc) RFS_IO_BNKCTRLDIS);
        MEMIO_SET(cpu, BNKSELMROM, (t_MemoryFunc) RFS_IO_BNKSELMROM);
        MEMIO_SET(cpu, BNKSELUSER, (t_MemoryFunc) RFS_IO_BNKSELUSER);
        MEMIO_SET(cpu, BNKCTRL,    (t_MemoryFunc) RFS_IO_BNKCTRL);
        // MEMSW/MEMSWR is an MZ-80A feature (0000<->C000 ROM relocate); only the coded-latch builds use it.
        MEMIO_SET(cpu, MEMSW,      (t_MemoryFunc) RFS_IO_MEMSW);
        MEMIO_SET(cpu, MEMSWR,     (t_MemoryFunc) RFS_IO_MEMSWR);
    }

    // Capture the per-ROM memory timing from the interface's ROM "loadaddr" entries (JSON "tcycwait"/"tcycsync"). Each
    // entry describes a [bank : addr .. addr+size) region; rfsResolveTiming() applies these at 512-byte block granularity
    // when the MROM/UROM windows are (re)mapped, so the config — including a user-added narrower override region — drives
    // the timing instead of hard-coded literals. The RFS monitor executes from MROM_BANK (32); its config entry (not the
    // persona's bank-0 monitor entry) governs CMT/tape timing (needs tcycsync=1, tcycwait=0 for correct DLY loops).
    rfsCtrl->romTimingCount = 0;
    for (int r = 0; r < config->romCount; r++)
    {
        for (int a = 0; a < config->romConfig[r].romAddrCount; a++)
        {
            if (rfsCtrl->romTimingCount >= RFS_MAX_ROM_TIMINGS)
            {
                debugf("Warning: RFS ROM timing table full (%d), ignoring further loadaddr entries\r\n", RFS_MAX_ROM_TIMINGS);
                break;
            }
            int n = rfsCtrl->romTimingCount++;
            rfsCtrl->romTiming[n].bank = config->romConfig[r].romAddr[a].bank;
            rfsCtrl->romTiming[n].addr = config->romConfig[r].romAddr[a].addr;
            rfsCtrl->romTiming[n].size = config->romConfig[r].romAddr[a].size;
            rfsCtrl->romTiming[n].wait = config->romConfig[r].romAddr[a].wait;
            rfsCtrl->romTiming[n].sync = (config->romConfig[r].romAddr[a].sync != 0);
        }
    }

    // Invoke the reset handler as it sets the initial state of the RFS board.
    RFS_Reset(cpu);

    result = 1;
    return (result);
}

// Reset handler for the virtual RFS ROMDISK board.
uint8_t RFS_Reset(t_Z80CPU *cpu)
{
    // Locals.

    // If MEMSW was active, reverse the swap to restore 0xC000-0xC7FF back to RAM
    // before clearing the flag. Without this, the 0xC000 region keeps the stale ROM
    // pointer from the swap and subsequent MEMSW operations produce a broken memory map.
    if (rfsCtrl->memSwitch)
    {
        uint8_t offset = 0xC000 / MEMORY_BLOCK_SIZE;
        for (int idx = 0; idx < (MROMSIZE / MEMORY_BLOCK_SIZE); idx++)
        {
            uint32_t memptr = cpu->_membankPtr[idx];
            uint8_t ws = cpu->_memAttr[MROM_BANK][idx].waitStates;
            bool tc = cpu->_memAttr[MROM_BANK][idx].tCycSync;

            cpu->_membankPtr[idx] = cpu->_membankPtr[idx + offset];
            cpu->_memAttr[MROM_BANK][idx].waitStates = cpu->_memAttr[MROM_BANK][idx + offset].waitStates;
            cpu->_memAttr[MROM_BANK][idx].tCycSync = cpu->_memAttr[MROM_BANK][idx + offset].tCycSync;
            cpu->_membankPtr[idx + offset] = memptr;
            cpu->_memAttr[MROM_BANK][idx + offset].waitStates = ws;
            cpu->_memAttr[MROM_BANK][idx + offset].tCycSync = tc;
        }
    }

    // Setup defaults.
    rfsCtrl->upCntr = 0;
    rfsCtrl->regBank1 = 0x00;
    rfsCtrl->regBank2 = 0x00;
    rfsCtrl->regCtrl = 0x00;
    rfsCtrl->mromAddr = MROM_1Z013A_40C_BANK_OFFSET;
    rfsCtrl->uromAddr = 0;
    rfsCtrl->memSwitch = 0;
    rfsCtrl->regExxx    = SFD700_DEF_EXXX_PAGE;          // SFD700 UROM window -> RFS bank 0 (page 0).
    rfsCtrl->regFxxx    = SFD700_DEF_FXXX_PAGE;          // SFD700 MROM window -> bank 0 IOCS page (page 1, 0xF400).
    rfsCtrl->regZxxx    = SFD700_DEF_0XXX_PAGE;          // SFD700 0000:0FFF window -> MROM page 0 (1Z-013B).
    rfsCtrl->regRomSel  = 0x00;                          // ROM section select -> MROM 0 / UROM I (default).
    rfsCtrl->modeJumper = 0x00;                          // 0 = MZ-700-compatible target machine.
    rfsCtrl->loadPending = false;
    rfsCtrl->sd.trainingCnt = 0;
    rfsCtrl->sd.initialised = 0;
    rfsCtrl->sd.warmedUp = 0;
    rfsCtrl->sd.warmupNextMs = 0;
    rfsCtrl->sd.lbaAddr = 0;
    rfsCtrl->sd.dataOutFlag = 0;
    rfsCtrl->sd.rcvCntr = 0;
    rfsCtrl->sd.writeFlag = 0;
    rfsCtrl->sd.respCntr = 0;
    rfsCtrl->sd.respLen = 0;
    rfsCtrl->sd.fhandle = NULL;

    // Setup the memory to reflect RFS occupying the Monitor ROM slot and the User ROM slot.
    for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        uint32_t memType = MEMBANK_TYPE_ROM;
        switch (idx)
        {
            // 0x0000:0x0FFF = Monitor ROM.
            case 0 ... 7:
            {
                //cpu->_membankPtr[idx] = (memType << 24) | (MROM_BANK << 16) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MROM_BANK << 16) | (idx * MEMORY_BLOCK_SIZE);
                uint8_t ws;
                bool    tc;
                rfsResolveTiming((uint32_t) MROM_BANK * MEMORY_PAGE_SIZE + (idx * MEMORY_BLOCK_SIZE), &ws, &tc);
                cpu->_memAttr[MROM_BANK][idx].waitStates = ws;
                cpu->_memAttr[MROM_BANK][idx].tCycSync = tc;
                break;
            }

            // 0x1000:0xCFFF = RAM
            case 8 ... 103:
                // Leave as defined in config, physical or virtual.
                break;

            // 0xD000:0xDFFF = VRAM
            case 104 ... 111:
                // This region needs to be left physical as it controls underlying hardware.
                break;

            // 0xE000:0xE7FF = Physical IO
            case 112 ... 115:
                // This region needs to be left physical as it controls underlying hardware.
                break;

            // 0xE800:0xEFFF = RFS
            case 116 ... 119:
            {
                cpu->_membankPtr[idx] = (memType << 24) | (USER_ROM_I_BANK << 16) | (UROM_RFS_BANK_OFFSET + ((idx - 116) * MEMORY_BLOCK_SIZE));
                uint8_t ws;
                bool    tc;
                rfsResolveTiming((uint32_t) USER_ROM_I_BANK * MEMORY_PAGE_SIZE + (UROM_RFS_BANK_OFFSET + ((idx - 116) * MEMORY_BLOCK_SIZE)), &ws, &tc);
                cpu->_memAttr[USER_ROM_I_BANK][idx].waitStates = ws;
                cpu->_memAttr[USER_ROM_I_BANK][idx].tCycSync = tc;
                break;
            }

            // 0xF000:0xFFFF = Empty (SFD700/MZ-800: overridden below to the IOCS via REG_FXXX).
            case 120 ... 127:
                break;
        }
    }

    // SFD700/MZ-800: override the UROM (0xE300:EFFF) and MROM/IOCS (0xF000:FFFF) windows from the
    // page registers, replacing the ROMDISK-style 0xE800:EFFF map set in the loop above.
    if (rfsCtrl->isSFD700)
    {
        RFS_mapSFD700Windows(cpu);
    }

    // DIAGNOSTIC: list the per-ROM timing regions captured from the JSON, then report the resolved monitor-ROM
    // (0x0000:0x0FFF) block timing the Z80 will execute under. RFS runs the monitor from MROM_BANK (bank 32), so its
    // config entry — not the persona's bank-0 monitor entry — governs this. For a correctly-timed CMT/tape load the
    // monitor needs tCycSync=1 and (per the DLY-loop timing) waitStates=0.
    debugf("RFS ROM timing regions (%d):\r\n", rfsCtrl->romTimingCount);
    for (int i = 0; i < rfsCtrl->romTimingCount; i++)
        debugf("  [%d] bank=%d addr=%lx size=%lx wait=%d sync=%d\r\n", i, rfsCtrl->romTiming[i].bank,
               (unsigned long) rfsCtrl->romTiming[i].addr, (unsigned long) rfsCtrl->romTiming[i].size,
               rfsCtrl->romTiming[i].wait, rfsCtrl->romTiming[i].sync);
    debugf("RFS monitor timing @ MROM_BANK(%d): block0 waitStates=%d tCycSync=%d\r\n",
           MROM_BANK, cpu->_memAttr[MROM_BANK][0].waitStates, cpu->_memAttr[MROM_BANK][0].tCycSync);

    return (0);
}

// SFD700 (MZ-800) banking — map the two paged windows from the page registers into USER_ROM_I flash.
// Page register: D7 = RAM-enable (system RAM instead of flash), D6:0 = 4K flash page index.
//   EXXX window = Z80 0xE300:0xEFFF (UROM / RFS bank), FXXX window = Z80 0xF000:0xFFFF (MROM / IOCS).
// Flash offset within USER_ROM_I = page*0x1000 + (Z80 addr & 0xFFF), mirroring the CPLD address gen.
// Block granularity is 512B, so EXXX is mapped from 0xE200 (idx 113); 0xE200:0xE2FF is image padding
// and 0xE000:0xE1FF (idx 112) is left physical for the memory-mapped 8255/8253. The v7 ROM packaging
// must load the RFS image so page 2 = bank 0 UROM (0xE000:0xEFFF) and page 3 = bank 0 IOCS (0xF400).
void __func_in_RAM(RFS_mapSFD700Windows)(t_Z80CPU *cpu)
{
    // Safe to call from the MZ800 driver's per-rebuild hook: only the SFD700/MZ-800 RFS claims these windows.
    if (rfsCtrl == NULL || !rfsCtrl->isSFD700)
        return;

    // 0XXX window: Z80 0x0000:0x0FFF (idx 0..7) <- REG_0XXX page, into the MROM (lower monitor / 1Z-013B).
    // The SFD700 hardwires this window; the MZ-800 pages it via REG_0XXX (default page 0 = 1Z-013B).
    // Mapped as ROM (read-only) so the reset vector / monitor cannot be corrupted by stray writes. The
    // MZ-800 gate array pages DRAM in here on demand: when it does, the MZ800 driver has already set this
    // block to MEMBANK_TYPE_RAM, so we leave it alone (see the RAM-respect skip below).
    // When memSwitch is active (MZ-800 CP/M via REG_MEMSW / RFS_IO_SFD700MEMSW) the 0XXX/MROM window is
    // relocated up to 0xC000 so the CBIOS executes there while 0x0000 holds DRAM (page zero / TPA); otherwise
    // it sits at 0x0000. REG_0XXX (regZxxx) still selects which MROM page appears, wherever the window lands.
    uint32_t z0Base   = (uint32_t)(rfsCtrl->regZxxx & SFD700_PAGE_MASK) << 12;
    int      zWinBase = rfsCtrl->memSwitch ? (0xC000 / MEMORY_BLOCK_SIZE) : 0;
    for (int i = 0; i <= 7; i++)
    {
        int idx = zWinBase + i;
        // RAM-respect skip only applies to the 0x0000 window, where the gate array pages DRAM in on demand.
        // When memSwitch relocates the MROM to 0xC000 for CP/M we must always overlay it there - 0xC000 is
        // the CBIOS, and the driver's base map leaves it as DRAM which the overlay has to override.
        if (!rfsCtrl->memSwitch && (cpu->_membankPtr[idx] >> 24) == MEMBANK_TYPE_RAM)
            continue;                                       // Gate array paged DRAM here - leave it as RAM.
        uint32_t flashOff = z0Base + (i * MEMORY_BLOCK_SIZE);
        // REG_ROMSEL high nibble selects the 512K MROM section (reserved for the future MROM directory scan);
        // default 0 keeps the 1Z-013B monitor at bank 32.
        uint8_t  mromSect = ((rfsCtrl->regRomSel >> SFD700_ROMSEL_MROM_SHIFT) & SFD700_ROMSEL_UROM_MASK) * SFD700_ROM_SECTION_BANKS;
        uint8_t  bank     = (uint8_t)(flashOff / MEMORY_PAGE_SIZE) + MROM_BANK + mromSect;
        uint16_t bankAddr = (uint16_t)(flashOff & (MEMORY_PAGE_SIZE - 1));
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (bank << 16) | bankAddr;
        uint8_t ws;
        bool    tc;
        rfsResolveTiming((uint32_t) bank * MEMORY_PAGE_SIZE + bankAddr, &ws, &tc);
        cpu->_memAttr[bank][idx].waitStates = ws;
        cpu->_memAttr[bank][idx].tCycSync = tc;
    }

    // EXXX window: Z80 0xE200:0xEFFF (idx 113..119) <- REG_EXXX page.
    bool     exxxRam  = (rfsCtrl->regExxx & SFD700_PAGE_RAM) != 0;
    uint32_t exxxBase = (uint32_t)(rfsCtrl->regExxx & SFD700_PAGE_MASK) << 12;
    for (int idx = 113; idx <= 119; idx++)
    {
        if (exxxRam || (cpu->_membankPtr[idx] >> 24) == MEMBANK_TYPE_RAM)
            continue;                                       // RAM page, or gate array paged DRAM here: leave as RAM.
        uint32_t flashOff = exxxBase + ((idx - 112) * MEMORY_BLOCK_SIZE);
        uint8_t  bank     = (uint8_t)(flashOff / MEMORY_PAGE_SIZE) + USER_ROM_I_BANK;
        uint16_t bankAddr = (uint16_t)(flashOff & (MEMORY_PAGE_SIZE - 1));
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (bank << 16) | bankAddr;
        uint8_t ws;
        bool    tc;
        rfsResolveTiming((uint32_t) bank * MEMORY_PAGE_SIZE + bankAddr, &ws, &tc);
        cpu->_memAttr[bank][idx].waitStates = ws;
        cpu->_memAttr[bank][idx].tCycSync   = tc;
    }

    // FXXX window: Z80 0xF000:0xFFFF (idx 120..127) <- REG_FXXX page (the MZ-800 IOCS, entry 0xF400).
    bool     fxxxRam  = (rfsCtrl->regFxxx & SFD700_PAGE_RAM) != 0;
    uint32_t fxxxBase = (uint32_t)(rfsCtrl->regFxxx & SFD700_PAGE_MASK) << 12;
    for (int idx = 120; idx <= 127; idx++)
    {
        if (fxxxRam || (cpu->_membankPtr[idx] >> 24) == MEMBANK_TYPE_RAM)
            continue;                                       // RAM page, or gate array paged DRAM here: leave as RAM.
        uint32_t flashOff = fxxxBase + ((idx - 120) * MEMORY_BLOCK_SIZE);
        // REG_ROMSEL low nibble selects the 512K UROM section (I/II/III -> +0/+8/+16 banks) so DIRROM/LOADROM
        // can page UROM II/III into this window; default 0 keeps the IOCS/UROM I mapping.
        uint8_t  uromSect = (rfsCtrl->regRomSel & SFD700_ROMSEL_UROM_MASK) * SFD700_ROM_SECTION_BANKS;
        uint8_t  bank     = (uint8_t)(flashOff / MEMORY_PAGE_SIZE) + USER_ROM_I_BANK + uromSect;
        uint16_t bankAddr = (uint16_t)(flashOff & (MEMORY_PAGE_SIZE - 1));
        cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (bank << 16) | bankAddr;
        uint8_t ws;
        bool    tc;
        rfsResolveTiming((uint32_t) bank * MEMORY_PAGE_SIZE + bankAddr, &ws, &tc);
        cpu->_memAttr[bank][idx].waitStates = ws;
        cpu->_memAttr[bank][idx].tCycSync   = tc;
    }
}

// Port 0x60: REG_EXXX page register (0xE300:0xEFFF UROM window).
// Bank 0 is an 8K bank: when EXXX selects the bank-0 region (page <= SFD700_BANK0_MAX_PAGE) the FXXX
// window is FORCED to the IOCS page so 0xE000:0xFFFF is one contiguous bank, and FXXX writes are
// ignored (see RFS_IO_SFD700FXXX). When EXXX > 1 the FXXX window is controlled independently.
uint8_t __func_in_RAM(RFS_IO_SFD700EXXX)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (rfsCtrl->regExxx);

    // FXXX is fully independent of EXXX. RFS keeps ROMBK1 = the IOCS page (1) and re-asserts FXXX on every
    // bank switch/return, so the IOCS stays put by default; DIRROM/LOADROM legitimately page the UROM into
    // the FXXX window (0xF000) while running in bank 0, so we must NOT lock/override FXXX here.
    if (rfsCtrl->regExxx != data)
    {
        rfsCtrl->regExxx = data;
        RFS_mapSFD700Windows(cpu);
    }
    return (0);
}

// Port 0x61: REG_FXXX page register (0xF000:0xFFFF IOCS / paged-UROM window). Fully independent of EXXX -
// RFS drives it explicitly (IOCS by default via ROMBK1=1; DIRROM/LOADROM page the UROM here to scan/load).
uint8_t __func_in_RAM(RFS_IO_SFD700FXXX)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (rfsCtrl->regFxxx);
    if (rfsCtrl->regFxxx != data)
    {
        rfsCtrl->regFxxx = data;
        RFS_mapSFD700Windows(cpu);
    }
    return (0);
}

// Port 0x62: REG_0XXX page register (0x0000:0x0FFF lower-MROM window). MZ-800 only.
uint8_t __func_in_RAM(RFS_IO_SFD700ZXXX)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (rfsCtrl->regZxxx);
    if (rfsCtrl->regZxxx != data)
    {
        rfsCtrl->regZxxx = data;
        RFS_mapSFD700Windows(cpu);
    }
    return (0);
}

// Port 0x66: MZ-800 CP/M memory switch. I/O-port equivalent of the MZ-80A memory-mapped MEMSW (0xE00C),
// which the SFD700 build cannot register because the MZ-800 host legitimately touches 0xE00C. D0=1 relocates
// the 0XXX/MROM window (the CBIOS pages, addressed via REG_0XXX) up to 0xC000 and pages the DRAM that was at
// 0xC000 down into 0x0000 - so CP/M gets a clean page zero / TPA at 0x0000 while the CBIOS executes at 0xC000.
// D0=0 reverts. Reuses the proven coded-latch swap (RFS_IO_MEMSW/MEMSWR) so both banking paths stay identical;
// once memSwitch is set, RFS_mapSFD700Windows applies the 0XXX overlay at 0xC000 (see the zWinBase logic).
uint8_t __func_in_RAM(RFS_IO_SFD700MEMSW)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (rfsCtrl->memSwitch ? 0x01 : 0x00);
    // plogf lands in the PSRAM ring (survives the watchdog reset); debugf is lost on reset.
    plogf("<MSW%02x", data);
    if (data & 0x01)
        RFS_IO_MEMSW(cpu, false, addr, data);              // Swap in: 0x0000<->0xC000, sets memSwitch=true.
    else
        RFS_IO_MEMSWR(cpu, false, addr, data);             // Revert: restore mapping, memSwitch=false.
    plogf("=%d 0=%06lx C=%06lx>", rfsCtrl->memSwitch,
           (unsigned long)(cpu->_membankPtr[0]            & 0x00FFFFFF),
           (unsigned long)(cpu->_membankPtr[0xC000 / MEMORY_BLOCK_SIZE] & 0x00FFFFFF));
    return (0);
}

// Port 0x63 (read): SFD700 configuration-jumper target machine.
uint8_t __func_in_RAM(RFS_IO_SFD700MODE)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return (rfsCtrl->modeJumper);
}

// Port 0x65: MZ-800 SD-card SPI (single-port, transfer-on-write). A write loads the byte into the SD shift
// register and immediately clocks a full 8-bit exchange (runs the SD emulation); a read returns the byte
// clocked in. Bypasses the coded-latch upCntr gate (that guards the memory-mapped HWSPI region only), and
// sidesteps the 0xEFFB/0xEFFC memory registers which live in the RFS-overwritten EXXX window on the MZ-800.
uint8_t __func_in_RAM(RFS_IO_SFD700SPI)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {
        // SPI receive: clock a full exchange with 0xFF on MOSI (idle high) and return the byte clocked in.
        // The MZ-700 HW SPI auto-reloads its data register with 0xFF after every transfer, so its driver
        // reads with a bare IN and never pre-loads 0xFF. Mirror that here: the previous OUT-then-IN form
        // sent whatever stale byte the Z80 left in A, which the SD emulation mistook for a command byte and
        // so never returned the response - the read then timed out (looked like a first-access failure).
        rfsCtrl->sd.regDataOut  = 0xFF;
        rfsCtrl->sd.dataOutFlag = 1;
        rfsSDCard(cpu);                                     // Clock 8 out (0xFF) / 8 in.
        return (rfsCtrl->sd.regDataIn);                     // Byte just clocked in.
    }
    rfsCtrl->sd.regDataOut  = data;                         // Byte to clock out (MOSI).
    rfsCtrl->sd.dataOutFlag = 1;
    rfsSDCard(cpu);                                         // Clock 8 out / 8 in through the SD emulation.
    return (0);
}

// Port 0x64 (write): picoZ80 ROM-section select. D7:4 = MROM 512K section (0XXX window), D3:0 = UROM 512K
// section (FXXX window). Extends the 7-bit REG_FXXX (512K) so DIRROM/LOADROM can page UROM I/II/III (banks
// 40/48/56) into 0xF000. Not present on the real SFD700 (which has a single 512K UROM).
uint8_t __func_in_RAM(RFS_IO_SFD700ROMSEL)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (rfsCtrl->regRomSel);
    if (rfsCtrl->regRomSel != data)
    {
        rfsCtrl->regRomSel = data;
        RFS_mapSFD700Windows(cpu);
    }
    return (0);
}

// Poll handler for the RFS S-RAM Board.
//uint8_t RFS_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(RFS_PollCB)(t_Z80CPU *cpu)
{
    // Drain any pending RFS responses from the shared intercore queue.
    // Guard avoids calling flash-resident SDK queue functions when idle.
    if (rfsCtrl && rfsCtrl->loadPending)
    {
        RFS_ProcessQueueResponses(cpu);
    }

    // NB: an MZ-800 "SD warm-up" that did a blocking ESP_readSector here every ~40ms was removed. Because
    // RFS_PollCB runs on the Z80 poll loop (virtual AND physical), that blocking read periodically stalled
    // Z80 execution, starving the steady timer/vblank interrupt cadence that MZ-800 disk BASIC's boot-beep
    // sequencer needs (flag 0x40FA never counted down) - hanging 2Z-046/MDS at boot. It was never the
    // first-IC fix anyway (that is the SPIIN 0xFF change in RFS_IO_SFD700SPI); do NOT reintroduce it.

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t RFS_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Process according to requested task.
    switch (task)
    {
    case FLOPPY_DISK_CHANGE:
        break;

    case QUICK_DISK_CHANGE:
        break;

    case RAMFILE_CHANGE:
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

// Method to process interqueue responses.
int RFS_ProcessQueueResponses(t_Z80CPU *cpu)
{
    int processedCount = 0;

    // Parameter checking.
    if (cpu == NULL)
        return (-1);

    // Scan at most the queue's current depth: foreign messages are put back (preserving their relative order) and
    // the scan CONTINUES, so our own response is found wherever it sits. The old "put back one foreign and stop"
    // etiquette deadlocked when two drivers each had a message queued in adversarial order - every 250ms poll cycle
    // each driver popped the OTHER's message, put it back and stopped, restoring the exact same order for the next
    // cycle, so neither response was ever processed (silent RFS-persona tape hang, 2026-09-09). The depth bound
    // stops the loop re-inspecting its own put-backs.
    for (uint pending = queue_get_level(&cpu->responseQueue); pending > 0; pending--)
    {
        t_CoreMsg response;
        // See if a response is available, exit if none.
        if (!queue_try_remove(&cpu->responseQueue, &response))
        {
            break;
        }

        // If the response is not for us, push it back to the queue and keep scanning. NB: the match is against
        // rfsCtrl (the control struct's address, as sent in msg.context) - it was `&rfsCtrl`, the address of the
        // POINTER variable, which never matches: RFS never saw its own MSG_READ_COMPLETE, loadPending never
        // cleared, and its orphaned response circulated in the shared queue forever (2026-09-09).
        if (response.context != (void *) rfsCtrl)
        {
            queue_add_blocking(&cpu->responseQueue, &response);
            continue;
        }

        // Process known messages.
        switch (response.type)
        {
        case MSG_READ_COMPLETE:
            // First read is initialisation, so set the flags. Any error then no update will force error due to timeout.
            if (rfsCtrl->sd.initialised == 0 && response.response.success == true)
            {
                rfsCtrl->sd.initialised = 1;
                rfsCtrl->sd.trainingCnt = 0;
            }
            rfsCtrl->loadPending = false;
            break;

        case MSG_WRITE_COMPLETE:
            debugf("MSG Complete WRITE not implemented\r\n");
            break;

        default:
            debugf("MSG Unrecognised;%02x\r\n", response.type);
            break;
        }
        processedCount++;
    }
    return processedCount;
}

// Bank control reset, returns all registers to power up default.
uint8_t __func_in_RAM(RFS_IO_BNKCTRLRST)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = data;

    // Any access to the control region increments the enable counter till it reaches terminal count and enables writes to the registers. When the counter
    // gets to 15 the registers are enabled and the EPROM, in the control region, is disabled.
    if (rfsCtrl->upCntr < 15)
    {
        rfsCtrl->upCntr++;
        // if (rfsCtrl->upCntr == 15)
        //     debugf("BNKCTRLRST: latch trained to 15\r\n");
        return (data);
    }

    // debugf("BNKCTRLRST: access with upCntr=%d\r\n", rfsCtrl->upCntr);
    return (result);
}

// Disable bank control registers by resetting the coded latch.
uint8_t __func_in_RAM(RFS_IO_BNKCTRLDIS)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Any access to the control region increments the enable counter till it reaches terminal count and enables writes to the registers. When the counter
    // gets to 15 the registers are enabled and the EPROM, in the control region, is disabled.
    if (rfsCtrl->upCntr < 15)
    {
        rfsCtrl->upCntr++;
        return (data);
    }

    {
        // Disable bank control registers by resetting the coded latch.
        uint8_t oldCntr = rfsCtrl->upCntr;
        (void)oldCntr;
        rfsCtrl->upCntr = (rfsCtrl->regCtrl >> 2) & 0x0E;
        // debugf("BNKCTRLDIS: %s old=%d new=%d regCtrl=%02x\r\n", read ? "RD" : "WR", oldCntr, rfsCtrl->upCntr, rfsCtrl->regCtrl);
    }
    return (result);
}

// Hardware SPI Data register (read/write).
uint8_t __func_in_RAM(RFS_IO_HWSPIDATA)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = data;

    // Any access to the control region increments the enable counter till it reaches terminal count and enables writes to the registers. When the counter
    // gets to 15 the registers are enabled and the EPROM, in the control region, is disabled.
    if (rfsCtrl->upCntr < 15)
    {
        rfsCtrl->upCntr++;
        return (data);
    }

    if (read)
    {
        // Action data, ie. run the SD emulation.
        result = rfsCtrl->sd.regDataIn;
    }
    else
    {
        // Hardware SPI Data register (read/write).
        rfsCtrl->sd.regDataOut = data;
        rfsCtrl->sd.dataOutFlag = 1;
    }
    return (result);
}

// Start an SPI transfer.
uint8_t __func_in_RAM(RFS_IO_HWSPISTART)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = data;

    // Any access to the control region increments the enable counter till it reaches terminal count and enables writes to the registers. When the counter
    // gets to 15 the registers are enabled and the EPROM, in the control region, is disabled.
    if (rfsCtrl->upCntr < 15)
    {
        rfsCtrl->upCntr++;
        return (data);
    }

    if (read)
    {
        result = data;
    }
    else
    {
        // Action data, ie. run the SD emulation as a write to this address starts the SPI clock which clocks out 8bit and clocks in 8 bits.
        rfsSDCard(cpu);
    }
    return (result);
}

// Select RFS Bank1 (MROM)
uint8_t __func_in_RAM(RFS_IO_BNKSELMROM)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;
    uint8_t memSwitchOffset = 0;

    // Any access to the control region increments the enable counter till it reaches terminal count and enables writes to the registers. When the counter
    // gets to 15 the registers are enabled and the EPROM, in the control region, is disabled.
    if (rfsCtrl->upCntr < 15)
    {
        rfsCtrl->upCntr++;
        return (data);
    }

    if (read)
    {
        //debugf("MROM:%02x, RW(%d), %d\r\n", data, read, rfsCtrl->upCntr);
        //sleep_ms(1);
        result = data;
    }
    else
    {
        // Store the required bank.
        if (rfsCtrl->regBank1 != data)
        {
            rfsCtrl->regBank1 = data;

            // Update monitor ROM address as register contains upper address bits of the ROM.
            rfsCtrl->mromAddr = (uint32_t) (rfsCtrl->regBank1 << 12);

            // debugf("MROM: bank1=%02x mromAddr=%04lx msw=%d\r\n", rfsCtrl->regBank1, rfsCtrl->mromAddr, rfsCtrl->memSwitch);

            // Update memory map to reflect register change.
            if (rfsCtrl->memSwitch)
            {
                memSwitchOffset = 0xC000 / MEMORY_BLOCK_SIZE;
            }
            for (int idx = 0; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
            {
                // Monitor ROM is located at 0x0000 (+offset if MZ80A and memory switch invoked).
                uint8_t bank = (uint8_t) (rfsCtrl->mromAddr / MEMORY_PAGE_SIZE) + MROM_BANK;
                uint16_t bankAddr = (rfsCtrl->mromAddr & 0xF000) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_membankPtr[idx + memSwitchOffset] = (MEMBANK_TYPE_RAM << 24) | (bank << 16) | (bankAddr);
                uint8_t ws;
                bool    tc;
                rfsResolveTiming((uint32_t) bank * MEMORY_PAGE_SIZE + bankAddr, &ws, &tc);
                cpu->_memAttr[bank][idx + memSwitchOffset].waitStates = ws;
                cpu->_memAttr[bank][idx + memSwitchOffset].tCycSync = tc;
            }
        }
    }

    return (result);
}

// Select RFS Bank2 (User ROM)
uint8_t __func_in_RAM(RFS_IO_BNKSELUSER)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Any access to the control region increments the enable counter till it reaches terminal count and enables writes to the registers. When the counter
    // gets to 15 the registers are enabled and the EPROM, in the control region, is disabled.
    if (rfsCtrl->upCntr < 15)
    {
        rfsCtrl->upCntr++;
        if (rfsCtrl->upCntr == 15)
            // debugf("UROM_LATCH: trained to 15 rw=%d\r\n", read);
        return (data);
    }

    if (read)
    {
        result = data;
    }
    else
    {
        // debugf("UW:%02x>%02x PC=%04X\r\n", rfsCtrl->regBank2, data, Z80_PC(cpu->_Z80));
        // Store the User ROM upper address bits 18:11. The User ROM is addressed in 2K blocks.
        // 31 30 29 28 27 26 25 24 23 22 21 20 19 18 17 16 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0
        //                                  <- -> <- Reg Bank 2 Address-> <- ROM Address Space->
        //                                    |               |
        //                                    |               ---- RegBank2 7:0
        //                                    |
        //                                    ---- RegCtrl Bits 7:6
        if (rfsCtrl->regBank2 != data)
        {
            rfsCtrl->regBank2 = data;

            // Update user ROM address as register contain upper address bits of the ROM.
            rfsCtrl->uromAddr = (uint32_t) (((((rfsCtrl->regCtrl & 0xC0) << 2) | rfsCtrl->regBank2) << 11));

            // debugf("UROM: bank2=%02x uromAddr=%05lx\r\n", rfsCtrl->regBank2, rfsCtrl->uromAddr);

            // Update memory map to reflect register change.
            // UROM window is 2K (E800-EFFF), not 4K like MROM — only update 4 blocks, not 8.
            // Using MROMSIZE (4K) here overwrites F000-F7FF which is the Floppy ROM area.
            uint8_t offset = 0xE800 / MEMORY_BLOCK_SIZE;
            for (int idx = 0; idx < (0x800 / MEMORY_BLOCK_SIZE); idx++)
            {
                // Memory is both ROM and hardware, the registers share the same address space.
                // A bank is 64K in size, so bankAddr needs to point to the correct location.
                uint8_t bank = (uint8_t) (rfsCtrl->uromAddr / MEMORY_PAGE_SIZE) + USER_ROM_I_BANK;
                uint16_t bankAddr = (rfsCtrl->uromAddr & 0xF800) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_membankPtr[idx + offset] = (MEMBANK_TYPE_ROM << 24) | (bank << 16) | (bankAddr);
                uint8_t ws;
                bool    tc;
                rfsResolveTiming((uint32_t) bank * MEMORY_PAGE_SIZE + bankAddr, &ws, &tc);
                cpu->_memAttr[bank][idx + offset].waitStates = ws;
                cpu->_memAttr[bank][idx + offset].tCycSync = tc;
            }
        }
    }
    //debugf("BNKSELUSER: exit, %d, data:%02x\r\n", rfsCtrl->upCntr, data);
    //sleep_ms(1);
    return (result);
}

// Bank Control register (read/write).
uint8_t __func_in_RAM(RFS_IO_BNKCTRL)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    // Any access to the control region increments the enable counter till it reaches terminal count and enables writes to the registers. When the counter
    // gets to 15 the registers are enabled and the EPROM, in the control region, is disabled.
    if (rfsCtrl->upCntr < 15)
    {
        rfsCtrl->upCntr++;
        return (data);
    }

    if (read)
    {
        //debugf("CTRL:%02x, RW(%d), %d\r\n", data, read, rfsCtrl->upCntr);
        //sleep_ms(1);
        result = data;
    }
    else
    {
        // Store the Control Register data which contains 2 bits, 7:6 of the upper User ROM address.
        // 31 30 29 28 27 26 25 24 23 22 21 20 19 18 17 16 15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0
        //                                  <- -> <- Reg Bank 2 Address-> <- ROM Address Space->
        //                                    |               |
        //                                    |               ---- RegBank2 7:0
        //                                    |
        //                                    ---- RegCtrl Bits 7:6
        if (rfsCtrl->regCtrl != data)
        {
            rfsCtrl->regCtrl = data;

            // Update user ROM address as register contain upper address bits of the ROM.
            rfsCtrl->uromAddr = (uint32_t) (((((rfsCtrl->regCtrl & 0xC0) << 2) | rfsCtrl->regBank2) << 11));

            // Update memory map to reflect register change.
            // UROM window is 2K (E800-EFFF), not 4K like MROM.
            uint8_t offset = 0xE800 / MEMORY_BLOCK_SIZE;
            for (int idx = 0; idx < (0x800 / MEMORY_BLOCK_SIZE); idx++)
            {
                // Memory is both ROM and hardware, the registers share the same address space.
                uint8_t bank = (uint8_t) (rfsCtrl->uromAddr / MEMORY_PAGE_SIZE) + USER_ROM_I_BANK;
                uint16_t bankAddr = (rfsCtrl->uromAddr & 0xF800) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_membankPtr[idx + offset] = (MEMBANK_TYPE_ROM << 24) | (bank << 16) | (bankAddr);
                uint8_t ws;
                bool    tc;
                rfsResolveTiming((uint32_t) bank * MEMORY_PAGE_SIZE + bankAddr, &ws, &tc);
                cpu->_memAttr[bank][idx + offset].waitStates = ws;
                cpu->_memAttr[bank][idx + offset].tCycSync = tc;
            }
        }
    }
    //debugf("BNKCTRL: exit, %d\r\n", rfsCtrl->upCntr);
    //sleep_ms(1);
    return (result);
}

// Function to perform a memory swap aka MZ-80A, where RAM at C000 is swapped to 0000 and ROM is swapped to C000.
uint8_t __func_in_RAM(RFS_IO_MEMSW)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = data;

    // Exit if already switched.
    if (rfsCtrl->memSwitch == true)
        return (result);

    // Update memory map to reflect register change.
    uint8_t offset = 0xC000 / MEMORY_BLOCK_SIZE;
    for (int idx = 0; idx < (MROMSIZE / MEMORY_BLOCK_SIZE); idx++)
    {
        uint32_t memptr = cpu->_membankPtr[idx];
        uint8_t waitStates = cpu->_memAttr[MROM_BANK][idx].waitStates;
        bool tCycSunc = cpu->_memAttr[MROM_BANK][idx].tCycSync;

        cpu->_membankPtr[idx] = cpu->_membankPtr[idx + offset];
        cpu->_memAttr[MROM_BANK][idx].waitStates = cpu->_memAttr[MROM_BANK][idx + offset].waitStates;
        cpu->_memAttr[MROM_BANK][idx].tCycSync = cpu->_memAttr[MROM_BANK][idx + offset].tCycSync;
        cpu->_membankPtr[idx + offset] = memptr;
        cpu->_memAttr[MROM_BANK][idx + offset].waitStates = waitStates;
        cpu->_memAttr[MROM_BANK][idx + offset].tCycSync = tCycSunc;
    }
    rfsCtrl->memSwitch = true;

    return (result);
}

// Function to perform a memory swap reset aka MZ-80A, where RAM at 0000 is swapped to C000 and ROM is swapped to 0000.
uint8_t __func_in_RAM(RFS_IO_MEMSWR)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = data;

    // Exit if already reverted.
    if (rfsCtrl->memSwitch == false)
        return (result);

    // Update memory map to restore the change.
    uint8_t offset = 0xC000 / MEMORY_BLOCK_SIZE;
    for (int idx = 0; idx < (MROMSIZE / MEMORY_BLOCK_SIZE); idx++)
    {
        uint32_t memptr = cpu->_membankPtr[idx];
        uint8_t waitStates = cpu->_memAttr[MROM_BANK][idx].waitStates;
        bool tCycSunc = cpu->_memAttr[MROM_BANK][idx].tCycSync;

        cpu->_membankPtr[idx] = cpu->_membankPtr[idx + offset];
        cpu->_memAttr[MROM_BANK][idx].waitStates = cpu->_memAttr[MROM_BANK][idx + offset].waitStates;
        cpu->_memAttr[MROM_BANK][idx].tCycSync = cpu->_memAttr[MROM_BANK][idx + offset].tCycSync;
        cpu->_membankPtr[idx + offset] = memptr;
        cpu->_memAttr[MROM_BANK][idx + offset].waitStates = waitStates;
        cpu->_memAttr[MROM_BANK][idx + offset].tCycSync = tCycSunc;
    }
    rfsCtrl->memSwitch = false;

    return (result);
}

// Emulation of the RFS SD card. The emulation is made easier as the RFS uses automatic shift registers so we just handle byte data not assembly
// of bit data.
//
// All SD commands are added to the processor but logic (apart from a standard response) is only added for commands which RFS uses.
//
void __func_in_RAM(rfsSDCard)(t_Z80CPU *cpu)
{
    // Locals.
    //
    int noBytes;
    (void)noBytes;

    // Process any intercore responses.
    if (rfsCtrl->loadPending)
    {
        RFS_ProcessQueueResponses(cpu);
    }

    // The MZ-800/SFD700 drives the SD SPI through the port-0x65 register, which has no coded-latch
    // chip-select line, so the CS gating below (driven by the ROMDISK coded latch via regCtrl) is skipped.
    // The training/command flow is driven purely by sd.initialised, and the command framing below is by
    // protocol content (cmdBuf/rcvCntr), so no CS is needed.
    if (!rfsCtrl->isSFD700)
    {
        // If Chip select is active and we arent initialised, exit, need to initialise before processing data.
        if ((rfsCtrl->regCtrl & SDCS) == 0 && rfsCtrl->sd.initialised == 0)
        {
            debugf("SDCard Not Initialised\r\n");
            return;
        }

        // If the Chip select is inactive and we are initialised, exit, can only process data if selected.
        if ((rfsCtrl->regCtrl & SDCS) && rfsCtrl->sd.initialised == 1)
        {
            //debugf("SDCS is inactive:%02x\r\n", rfsCtrl->regCtrl);
            return;
        }
    }

    // SD Card initialised? If not, follow the SD protocol.
    //
    if (rfsCtrl->sd.initialised == 0)
    {
        memset(sdRcvResponse, 0, sizeof(sdRcvResponse));

        // Queue up a request to fetch the first sector. Response will update the initialised flag.
        if (rfsCtrl->sd.trainingCnt == 0)
        {
            t_CoreMsg msg = {.type = MSG_READ_SECTOR, .context = rfsCtrl, .requestId = 0};
            strncpy(msg.sectorOp.filename, SD_CARD_FILENAME, sizeof(msg.sectorOp.filename) - 1);
            msg.sectorOp.filename[sizeof(msg.sectorOp.filename) - 1] = '\0';
            msg.sectorOp.buffer = &sdRcvResponse[2];
            msg.sectorOp.offset = rfsCtrl->sd.lbaAddr * SD_SECSIZE;
            msg.sectorOp.size = SD_SECSIZE;
            queue_try_add(&cpu->requestQueue, &msg);
            rfsCtrl->loadPending = true;
        }

        // RFS initialisation sends 10 x 8bits, which is a little more than standard 74bits. After 7, we set the initialised to true
        // as the ESP32 may not be online, and when the response comes back the initialised flag will be updated correctly.
        if (++rfsCtrl->sd.trainingCnt >= 7)
        {
            rfsCtrl->sd.initialised = 1;
            rfsCtrl->sd.trainingCnt = 0;
        }
        //debugf("Train:%d, Init:%d\r\n", rfsCtrl->sd.trainingCnt, rfsCtrl->sd.initialised);
    }
    else
    {
        // If we are not receiving a command and response data is available, send it.
        if ((rfsCtrl->sd.rcvCntr == 0 && rfsCtrl->sd.regDataOut == 0xFF) || rfsCtrl->sd.respBuf || rfsCtrl->sd.dataOutFlag == 0)
        {
            // Response buffer contain a response?
            if (rfsCtrl->sd.respBuf)
            {
                rfsCtrl->sd.regDataIn = rfsCtrl->sd.respBuf[rfsCtrl->sd.respCntr++];
                //debugf("Sending Response:%02x(%d)\r\n", rfsCtrl->sd.regDataIn, rfsCtrl->sd.respCntr);
                if (rfsCtrl->sd.respCntr == rfsCtrl->sd.respLen)
                {
                    rfsCtrl->sd.respBuf = NULL;
                    rfsCtrl->sd.respCntr = 0;
                }
            }
            else
            {
                //debugf("Sending Response filler:0xFF\r\n");
                rfsCtrl->sd.regDataIn = 0xFF;
            }
        }
        else
        {
            // Clear out response buffer as latest data maybe an override, such as cancel.
            rfsCtrl->sd.respBuf = NULL;
            rfsCtrl->sd.respCntr = 0;

            // Clear out data write flag, this indicates when data is written into the SPI for transmission.
            rfsCtrl->sd.dataOutFlag = 0;

            // Store incoming data.
            rfsCtrl->sd.cmdBuf[rfsCtrl->sd.rcvCntr++] = rfsCtrl->sd.regDataOut;
            //debugf("Received:%02x(%d)\r\n", rfsCtrl->sd.regDataOut, rfsCtrl->sd.rcvCntr);

            // 0xFE, <sector> <crc>
            if (rfsCtrl->sd.rcvCntr == (SD_SECSIZE + 3) && rfsCtrl->sd.writeFlag == 1)
            {
                static uint8_t sdSendResponse[] = {0x05};

                //rfsCtrl->sd.cmdBuf[SD_SECSIZE+2] = 0x00;  // CRC but we dont set, not needed in this application.
                //rfsCtrl->sd.cmdBuf[SD_SECSIZE+3] = 0x00;
                //debugf("Writing %d bytes, CRC(%02x,%02x)\r\n", noBytes, rfsCtrl->sd.cmdBuf[SD_SECSIZE+2], rfsCtrl->sd.cmdBuf[SD_SECSIZE+3]);

                // Write the sector to the SD card image.
                //debugf("SD WR LBA:%08x\r\n", rfsCtrl->sd.lbaAddr);
                if (ESP_writeSector(SD_CARD_FILENAME, rfsCtrl->sd.lbaAddr * SD_SECSIZE, &rfsCtrl->sd.cmdBuf[1], SD_SECSIZE) == false)
                {
                    sdSendResponse[0] = 0x06;  // Write error.
                    //debugf("SD WR FAIL LBA:%08x\r\n", rfsCtrl->sd.lbaAddr);
                }

                // Send response.
                rfsCtrl->sd.respBuf = sdSendResponse;
                rfsCtrl->sd.respLen = sizeof(sdSendResponse);

                // Reset to idle.
                rfsCtrl->sd.rcvCntr = 0;
                rfsCtrl->sd.writeFlag = 0;
            }

            // If we are not writing (receiving data from the Z80) and we have assembled a full command, process.
            else if (rfsCtrl->sd.rcvCntr == 6 && rfsCtrl->sd.writeFlag == 0)
            {
                rfsCtrl->sd.rcvCntr = 0;

                //debugf("SD CMD:%02x LBA:%02x%02x%02x%02x\r\n", rfsCtrl->sd.cmdBuf[0],rfsCtrl->sd.cmdBuf[1],rfsCtrl->sd.cmdBuf[2],rfsCtrl->sd.cmdBuf[3],rfsCtrl->sd.cmdBuf[4]);
                switch (rfsCtrl->sd.cmdBuf[0])
                {
                case CMD0:  // GO_IDLE_STATE
                {
                    // Initialise to SPI Mode. RFS doesnt support other modes.
                    static const uint8_t sdSendResponse[] = {0x01};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("GO_IDLE_STATE\r\n");
                }
                break;

                case CMD1:  // SEND_OP_COND
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SEND_OP_COND\r\n");
                }
                break;

                case ACMD41:  // SEND_OP_COND (SDC)
                {
                    static const uint8_t sdSendResponse[] = {0x00};  // 0 = Ready, 1 = Idle
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SEND_OP_COND\r\n");
                }
                break;

                case CMD8:  // SEND_IF_COND
                {
                    static const uint8_t sdSendResponse[] = {0x01, 0x00, 0x00, 0x01, 0xAA};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SEND_IF_COND\r\n");
                }
                break;

                case CMD9:  // SEND_CSD
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SEND_CSD\r\n");
                }
                break;

                case CMD10:  // SEND_CID
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SEND_CID\r\n");
                }
                break;

                case CMD12:  // STOP_TRANSMISSION
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("STOP_TRANSMISSION\r\n");
                }
                break;

                case ACMD13:  // SD_STATUS (SDC)
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SD_STATUS\r\n");
                }
                break;

                case CMD16:  // SET_BLOCKLEN
                {
                    static const uint8_t sdSendResponse[] = {0x01};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SD: Set Block Size:%d\r\n", (rfsCtrl->sd.cmdBuf[2] << 8 | rfsCtrl->sd.cmdBuf[3]));
                }
                break;

                case CMD17:  // READ_SINGLE_BLOCK
                {
                    //debugf("READ_SINGLE_BLOCK\r\n");

                    // Assemble LBA address and seek to the right location in the SD card image.
                    rfsCtrl->sd.lbaAddr = rfsCtrl->sd.cmdBuf[1] << 24 | rfsCtrl->sd.cmdBuf[2] << 16 | rfsCtrl->sd.cmdBuf[3] << 8 | rfsCtrl->sd.cmdBuf[4];
                    // debugf("Read LBA %08x, addr:%08x\r\n", rfsCtrl->sd.lbaAddr, rfsCtrl->sd.lbaAddr * SD_SECSIZE);

                    // Assemble response buffer including SD card sector.
                    memset(sdRcvResponse, 0, sizeof(sdRcvResponse));
                    int readBytes = ESP_readSector(SD_CARD_FILENAME, rfsCtrl->sd.lbaAddr * SD_SECSIZE, &sdRcvResponse[2], SD_SECSIZE);
                    //debugf("SD RD LBA:%08x bytes:%d\r\n", rfsCtrl->sd.lbaAddr, readBytes);
                    if (readBytes == SD_SECSIZE)
                    {
                        sdRcvResponse[0] = 0x00;  // Response R1
                        sdRcvResponse[1] = 0xFE;  // Start of Data marker.
                        rfsCtrl->sd.respBuf = sdRcvResponse;
                        rfsCtrl->sd.respLen = SD_SECSIZE + 2 + 2;  // Sector Size + 2 bytes (R1 + Data Start) + 2 CRC
                    }
                }
                break;

                case CMD18:  // READ_MULTIPLE_BLOCK
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("READ_MULTIPLE_BLOCK\r\n");
                }
                break;

                case ACMD23:  // SET_WR_BLK_ERASE_COUNT (SDC)
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    //debugf("SET_WR_BLK_ERASE_COUNT\r\n");
                }
                break;

                case CMD24:  // WRITE_BLOCK
                {
                    static const uint8_t sdSendResponse[] = {0x00};
                    //debugf("WRITE_BLOCK\r\n");

                    // Assemble LBA address and seek to the right location in the SD card image.
                    rfsCtrl->sd.lbaAddr = rfsCtrl->sd.cmdBuf[1] << 24 | rfsCtrl->sd.cmdBuf[2] << 16 | rfsCtrl->sd.cmdBuf[3] << 8 | rfsCtrl->sd.cmdBuf[4];
                    //debugf("Writing LBA %d\n", lbaAddr);

                    // Assemble response which is Ready, data can now be sent for sector. Set write flag so we know data is being received as sector data.
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                    rfsCtrl->sd.writeFlag = 1;
                }
                break;

                case CMD25:  // WRITE_MULTIPLE_BLOCK
                {
                    //debugf("WRITE_MULTIPLE_BLOCK\r\n");
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                }
                break;

                case CMD32:  // ERASE_ER_BLK_START
                {
                    //debugf("ERASE_ER_BLK_START\r\n");
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                }
                break;

                case CMD33:  // ERASE_ER_BLK_END
                {
                    //debugf("ERASE_ER_BLK_END\r\n");
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                }
                break;

                case CMD38:  // ERASE
                {
                    //debugf("ERASE\r\n");
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                }
                break;

                case CMD55:  // APP_CMD
                {
                    //debugf("APP_CMD\r\n");
                    static const uint8_t sdSendResponse[] = {0x01};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                }
                break;

                case CMD58:  // READ_OCR
                {
                    //debugf("READ_OCR\r\n");
                    static const uint8_t sdSendResponse[] = {0x00, 0x00, 0x00, 0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                }
                break;

                default:
                {
                    //debugf("UNHANDLED REQUEST:%02x,%02x,%02x,%02x,%02x,%02x\r\n", rfsCtrl->sd.cmdBuf[0],rfsCtrl->sd.cmdBuf[1],rfsCtrl->sd.cmdBuf[2],rfsCtrl->sd.cmdBuf[3],rfsCtrl->sd.cmdBuf[4],rfsCtrl->sd.cmdBuf[5]);
                    static const uint8_t sdSendResponse[] = {0x00};
                    rfsCtrl->sd.respBuf = sdSendResponse;
                    rfsCtrl->sd.respLen = sizeof(sdSendResponse);
                }
                break;
                }
            }
            else
            {
                // Standard response when a byte is received but not enough assembled to process.
                rfsCtrl->sd.regDataIn = 0xFF;
            }
        }
    }

    return;
}

// ---------------------------------------------------------------------------
// RFS_IO_Timer0 / RFS_IO_Timer1 — One-shot microsecond timers.
//
// Write (OUT (C),A): Configure the delay.  addr[15:8] = B (high byte),
//        data = A (low byte).  Combined 16-bit value = delay in µs.
//
// Read (IN A,(port)):
//   - First read after expiry (or initial): starts the countdown, returns 0.
//   - While counting: returns 0.
//   - When expired: returns 1 and auto-resets (next read starts a new cycle).
//
// Used by sa1510.asm CMT routines:
//   Port 0x51 (timer[0]): DLY3 — 317µs bit-sampling delay.
//   Port 0x52 (timer[1]): L0760 — 101µs write timing delay.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(rfs_timer_handler)(int idx, bool read, uint16_t addr, uint8_t data)
{
    if(read)
    {
        if (!rfsCtrl->timer[idx].running)
        {
            rfsCtrl->timer[idx].targetTime = time_us_64() + rfsCtrl->timer[idx].delayUs;
            rfsCtrl->timer[idx].running = true;
            return 0;
        }
        if (time_us_64() >= rfsCtrl->timer[idx].targetTime)
        {
            rfsCtrl->timer[idx].running = false;
            return 1;
        }
        return 0;
    }
    else
    {
        rfsCtrl->timer[idx].delayUs = (addr & 0xFF00) | data;
        rfsCtrl->timer[idx].running = false;
        return 0;
    }
}

uint8_t __func_in_RAM(RFS_IO_Timer0)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return rfs_timer_handler(0, read, addr, data);
}

uint8_t __func_in_RAM(RFS_IO_Timer1)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return rfs_timer_handler(1, read, addr, data);
}

uint8_t __func_in_RAM(RFS_IO_Timer2)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return rfs_timer_handler(2, read, addr, data);
}
