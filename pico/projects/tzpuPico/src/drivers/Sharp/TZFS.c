/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            TZFS.c
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - TZFS Monitor,
//                  This file contains setup and driver logic to implement the Tranzputer Filing
//                  System on the picoZ80. TZFS had its origins on the tranzputer SW and later cards.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2025 v1.0 - Initial write.
//                  Aug 2026      - Added the TZMM_DSKLOAD/TZMM_DSKRUN memory modes so TZFS can floppy-boot an
//                                  MZ-80A/MZ-700/MZ-800 OS in the native block-0 DRAM, exactly as the machine's
//                                  own IPL does (driven by GETBOOTDSK in the TZFS ROM). TZFS v1.8.3.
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
#include <ctype.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "hardware/watchdog.h"
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "ESP.h"
#include "FSPI.h"  // g_fspiLastStatus for CP/M read/write diagnostics.
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/TZFS.h"
#include "drivers/Sharp/CMT.h"  // CMT_sync: keep the cassette 8255 overlay in step with the memory map.

t_TZFS *tzfsCtrl;  // TZFS control structure.

// Per-drive CP/M image paths taken from the interface JSON config (ifParam[N].file), captured in
// TZFS_Init. ADDSDDRIVE uses these when set so the SD layout is user-configurable; an empty entry
// falls back to the built-in CPM/SDC16M/RAW/CPMDSK<nn>.RAW template. (Declared here — before TZFS_Init —
// so it is in scope where the config is captured.)
static char tzCpmConfigPath[CPM_MAX_DRIVES][80];

// ---------------------------------------------------------------------------------------------------------------------
//  TZFS memory-mode (CPLD) emulation.
//
//  On the real tranZPUter SW the CPLD implements a set of "memory modes" — each mode maps regions of the Z80 64K
//  address space onto specific 64K tranZPUter RAM blocks (banks). The Z80 selects a mode by writing its value to the
//  control latch (I/O port 0x60). Here we replicate that behaviour by re-pointing the picoZ80 block map (_membankPtr[])
//  for each 512-byte block. Ported directly from the FusionX z80drv per-mode cases (z80vhw_tzpu.c), which are in turn a
//  transcription of the CPLD VHDL. tranZPUter RAM block N lives at picoZ80 PSRAM bank N (SRAM_BANKn_ADDR == N<<16).
// ---------------------------------------------------------------------------------------------------------------------

// Resolve the wait-state / T-cycle-sync for a single (bank : Z80 address) memory block from the per-ROM timing captured
// in TZFS_Init from the interface "loadaddr" config. The lookup is per-region (bank + [addr,addr+size)), so the two
// ROMs that share bank 0 — the monitor at 0x0000 and the TZFS ROM at 0xE800 — keep the independent timing their own
// JSON "tcycwait"/"tcycsync" specify. Anything not covered by a config entry (main DRAM, the CP/M blocks, etc.) uses
// the built-in tranZPUter default: 1 wait state, T-cycle synced.
static void tzResolveTiming(uint16_t bank, uint32_t z80addr, uint8_t *ws, bool *tc)
{
    *ws = 1;
    *tc = true;
    for (int i = 0; i < tzfsCtrl->romTimingCount; i++)
    {
        if (tzfsCtrl->romTiming[i].bank == bank && z80addr >= tzfsCtrl->romTiming[i].addr &&
            z80addr < tzfsCtrl->romTiming[i].addr + tzfsCtrl->romTiming[i].size)
        {
            *ws = tzfsCtrl->romTiming[i].wait;
            *tc = tzfsCtrl->romTiming[i].sync;
            return;
        }
    }
}

// Map the Z80 region [start,end) to memory 'type' backed by 'bank' (the byte offset within the bank equals the Z80
// address, so bank N region 0xF000 lands at RAM[N*0x10000 + 0xF000], matching the tranZPUter SRAM_BANKn_ADDR+addr model).
// The tranZPUter RAM/ROM regions take their per-512-byte-block wait-state / T-cycle-sync from the ROM "loadaddr" config
// (via tzResolveTiming). The persona's physical video / memory-mapped-I/O windows are mainboard-timed and always run
// with no wait states / no sync.
static void tzMap(t_Z80CPU *cpu, uint32_t start, uint32_t end, uint32_t memType, uint16_t bank)
{
    bool physical = (memType == MEMBANK_TYPE_PHYSICAL_VRAM || memType == MEMBANK_TYPE_PHYSICAL_HW);
    for (uint32_t a = start; a < end; a += MEMORY_BLOCK_SIZE)
    {
        int block = a / MEMORY_BLOCK_SIZE;

        // Apply the mode's mapping to every block, including the CMT's E000 window. The CMT overlay is re-synced to the
        // final map by CMT_sync() at the end of TZFS_setMemoryMode (freezing the overlay here broke hiDRAM paging).
        cpu->_membankPtr[block] = (memType << 24) | ((uint32_t) bank << 16) | (uint16_t) a;

        uint8_t ws = 0;
        bool tc = false;
        if (!physical)
            tzResolveTiming(bank, a, &ws, &tc);
        cpu->_memAttr[bank][block].waitStates = ws;
        cpu->_memAttr[bank][block].tCycSync = tc;
    }
}

// Convenience wrappers for the four region types used by the mode maps (virtual RAM, read-only ROM, and the persona's
// physical video / I/O windows which stay on bank 0 and are serviced by the MZ-700 virtual hardware / memioPtr).
#define TZ_RAM(c, s, e, bk) tzMap((c), (s), (e), MEMBANK_TYPE_RAM, (bk))
#define TZ_ROM(c, s, e, bk) tzMap((c), (s), (e), MEMBANK_TYPE_ROM, (bk))
#define TZ_VRAM(c, s, e) tzMap((c), (s), (e), MEMBANK_TYPE_PHYSICAL_VRAM, 0)
#define TZ_HW(c, s, e) tzMap((c), (s), (e), MEMBANK_TYPE_PHYSICAL_HW, 0)

// CP/M's CPM2 layout needs 0x0000-0x003F in block 4 (the interrupt/RST + warm-boot/BDOS vectors, which must stay put
// whether the CBIOS is paging in CPM or CPM2 mode) but 0x0040-0x01FF in block 5 (the start of the TPA, where a .COM's
// entry point at 0x0100 lives). That boundary is finer than the picoZ80's 512-byte block map, so the whole of block 0
// would otherwise land in a single bank — mis-banking 0x0100-0x01FF and corrupting every executed binary (text I/O only
// touches the base page + BDOS, which stayed consistent — hence the "text runs, binaries crash" symptom). We mark Z80
// block 0 as MEMBANK_TYPE_PTR and give each byte its own bank via the byte-granular memPtr[] table (the tranZPUter CPLD
// has 1-byte granularity, which this reproduces). The memPtr entries are static so populate them once.
static void TZFS_setCpmBasePage(t_Z80CPU *cpu)
{
    static bool inited = false;
    if (!inited)
    {
        for (uint16_t a = 0; a < MEMORY_BLOCK_SIZE; a++)  // block 0 = 0x0000-0x01FF.
        {
            uint8_t bank = (a < 0x0040) ? 4 : 5;          // vectors -> block 4, TPA start -> block 5.
            cpu->_z80PSRAM->memPtr[a] = ((uint32_t) MEMBANK_TYPE_RAM << 24) | ((uint32_t) bank << 16);
        }
        uint8_t ws4, ws5;
        bool    tc4, tc5;
        tzResolveTiming(4, 0x0000, &ws4, &tc4);  // block 0 (0x0000:0x003F) -> bank 4.
        tzResolveTiming(5, 0x0000, &ws5, &tc5);  // block 0 (0x0040:0x01FF) -> bank 5.
        cpu->_memAttr[4][0].waitStates = ws4;  cpu->_memAttr[4][0].tCycSync = tc4;
        cpu->_memAttr[5][0].waitStates = ws5;  cpu->_memAttr[5][0].tCycSync = tc5;
        inited = true;
    }
    cpu->_membankPtr[0] = (uint32_t) MEMBANK_TYPE_PTR << 24;  // block 0 resolves per-byte via memPtr[].
}

// Apply a memory mode by rebuilding the block map. Only the modes reachable on a virtual MZ-700 picoZ80 are handled;
// FPGA/soft-CPU-only modes are ignored (mapping left unchanged). Mirrors the FusionX TZMM_* cases exactly.
void TZFS_setMemoryMode(t_Z80CPU *cpu, uint8_t mode)
{
    switch (mode)
    {
    case TZMM_ORIG:  // Monitor ROM 0000-0FFF, RAM 1000-CFFF, video/HW D000-E7FF, User ROM E800-EBFF, RAM EC00-FFFF.
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);    TZ_HW(cpu, 0xE000, 0xE800);
        TZ_ROM(cpu, 0xE800, 0xEC00, 0);  TZ_RAM(cpu, 0xEC00, 0x10000, 0);
        break;

    case TZMM_BOOT:  // As ORIG but E800-EBFF is tranZPUter RAM/ROM so TZFS can be entered from the monitor.
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);    TZ_HW(cpu, 0xE000, 0xE800);
        TZ_ROM(cpu, 0xE800, 0xEC00, 0);  TZ_RAM(cpu, 0xEC00, 0x10000, 0);
        break;

    case TZMM_TZFS:  // All tranZPUter RAM, monitor 0000-0FFF, RAM 1000-CFFF, E800 ROM, E801-FFFF RAM, block 0.
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);    TZ_HW(cpu, 0xE000, 0xE800);
        TZ_ROM(cpu, 0xE800, 0xE800 + MEMORY_BLOCK_SIZE, 0);
        TZ_RAM(cpu, 0xE800 + MEMORY_BLOCK_SIZE, 0x10000, 0);
        break;

    case TZMM_TZFS2:  // As TZFS but F000-FFFF is in block 1 (TZFS page bank 2).
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);    TZ_HW(cpu, 0xE000, 0xE800);
        TZ_ROM(cpu, 0xE800, 0xEC00, 0);  TZ_RAM(cpu, 0xEC00, 0xF000, 0);
        TZ_RAM(cpu, 0xF000, 0x10000, 1);
        break;

    case TZMM_TZFS3:  // As TZFS but F000-FFFF is in block 2 (TZFS page bank 3).
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);    TZ_HW(cpu, 0xE000, 0xE800);
        TZ_ROM(cpu, 0xE800, 0xE800 + MEMORY_BLOCK_SIZE, 0);
        TZ_RAM(cpu, 0xE800 + MEMORY_BLOCK_SIZE, 0xF000, 0);
        TZ_RAM(cpu, 0xF000, 0x10000, 2);
        break;

    case TZMM_TZFS4:  // As TZFS but F000-FFFF (and 1200-CFFF) is in block 3 (TZFS page bank 4).
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0x1200, 0);
        TZ_RAM(cpu, 0x1200, 0xD000, 3);  TZ_VRAM(cpu, 0xD000, 0xE000);
        TZ_HW(cpu, 0xE000, 0xE800);      TZ_ROM(cpu, 0xE800, 0xE800 + MEMORY_BLOCK_SIZE, 0);
        TZ_RAM(cpu, 0xE800 + MEMORY_BLOCK_SIZE, 0xF000, 0);
        TZ_RAM(cpu, 0xF000, 0x10000, 3);
        break;

    case TZMM_QDLOAD:  // As TZFS4 but 1200-CFFF stays in BLOCK 0: the QD engine (bank-4 F000 code, which
                       // must remain mapped while it streams) loading a program/directory into main memory -
                       // the data must land in block 0 where the TZFS-mode exec hand-off (QDBOOTCMD) finds
                       // it. TZFS4's block-3 low map is only for executing the DASM/ASM overlay.
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0x1200, 0);
        TZ_RAM(cpu, 0x1200, 0xD000, 0);  TZ_VRAM(cpu, 0xD000, 0xE000);
        TZ_HW(cpu, 0xE000, 0xE800);      TZ_ROM(cpu, 0xE800, 0xE800 + MEMORY_BLOCK_SIZE, 0);
        TZ_RAM(cpu, 0xE800 + MEMORY_BLOCK_SIZE, 0xF000, 0);
        TZ_RAM(cpu, 0xF000, 0x10000, 3);
        break;

    case TZMM_CPM:  // All tranZPUter RAM, 64K block 4 selected.
        TZ_RAM(cpu, 0x0000, 0x10000, 4);
        break;

    case TZMM_CPM2:  // F000-FFFF + 0000-003F in block 4; 0040-CFFF, E800-EFFF in block 5; D000-E7FF persona video/HW.
        TZ_RAM(cpu, 0x0000, 0x1000, 5);
        TZ_RAM(cpu, 0x1000, 0xD000, 5);  TZ_VRAM(cpu, 0xD000, 0xE000);
        TZ_HW(cpu, 0xE000, 0xE800);      TZ_ROM(cpu, 0xE800, 0xEC00, 5);
        TZ_RAM(cpu, 0xEC00, 0xF000, 5);  TZ_RAM(cpu, 0xF000, 0x10000, 4);
        TZFS_setCpmBasePage(cpu);        // byte-granular block 0: 0000-003F->blk4 (vectors), 0040-01FF->blk5 (TPA).
        break;

    case TZMM_COMPAT:  // Original layout but all RAM/ROM in block 0 (bootstrap other-machine programs).
        TZ_ROM(cpu, 0x0000, 0x1000, 0);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);    TZ_HW(cpu, 0xE000, 0xE800);
        TZ_ROM(cpu, 0xE800, 0x10000, 0);
        break;

    case TZMM_MZ700_0:  // 0000-0FFF block 6, 1000-CFFF block 0, D000-FFFF persona (mainboard video/HW).
        TZ_RAM(cpu, 0x0000, 0x1000, 6);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);    TZ_HW(cpu, 0xE000, 0xE800);
        TZ_ROM(cpu, 0xE800, 0x10000, 0);
        break;

    case TZMM_MZ700_1:  // 0000-CFFF block 0, D000-FFFF block 6.
        TZ_RAM(cpu, 0x0000, 0xD000, 0);  TZ_RAM(cpu, 0xD000, 0x10000, 6);
        break;

    case TZMM_MZ700_2:  // 0000-0FFF block 6, 1000-CFFF block 0, D000-FFFF block 6.
        TZ_RAM(cpu, 0x0000, 0x1000, 6);  TZ_RAM(cpu, 0x1000, 0xD000, 0);
        TZ_RAM(cpu, 0xD000, 0x10000, 6);
        break;

    case TZMM_DSKRUN:   // Floppy-boot RUN (option 1: run the OS in the NATIVE DRAM = block 0, like the MZ-800 IPL does, so the
                        // driver's own MZ-700/800 banking - which uses MZ800_MEMBANK_RAM=block 0 - works. The OS overwrites the
                        // SA1510 monitor (0000-0FFF) and TZFS/UROM (E800-FFFF) in block 0; both are restored on the next reset.
                        // This map is the native layout: all block-0 RAM except the real VRAM (D000) and memory-mapped I/O
                        // (E000-E7FF: 8255/8253/GDG) windows. GETBOOTDSK/DSKREAD (@0xF800+, block 0) survive the switch, so
                        // no trampoline is needed - the loader writes the OS body to 0000-CFFF then JP's to the exec address.
        TZ_RAM(cpu, 0x0000, 0xD000, 0);
        TZ_VRAM(cpu, 0xD000, 0xE000);
        TZ_HW(cpu, 0xE000, 0xE800);
        TZ_RAM(cpu, 0xE800, 0x10000, 0);
        break;

    default:
        // FPGA / soft-CPU only or unhandled mode — leave the current map unchanged.
        break;
    }

    // Keep the virtual CMT's cassette 8255 overlay in sync with the just-applied map: it re-overlays the E000 window
    // when this mode maps it as I/O (TZ_HW) and drops the overlay when the mode maps E000 as RAM (all-RAM modes).
    CMT_sync(cpu);
}

// Returns true while a TZFS MONITOR memory mode owns the emulated map (TZMM_TZFS..TZMM_TZFS4) - i.e. TZFS itself is
// the running monitor and its block map must be preserved. Host drivers that also drive the emulated map (e.g. the
// MZ-800 gate-array mapper) query this to SUPPRESS their own map rebuilds only while TZFS owns the map; once TZFS
// hands off to a program (TZMM_MZ800 / COMPAT / MZ700 / CPM ...) this returns false so the program's native
// memory-mode pokes take effect. Returns false when TZFS is not active (tzfsCtrl == NULL).
bool TZFS_monitorOwnsMap(void)
{
    return tzfsCtrl != NULL && tzfsCtrl->memoryMode >= TZMM_TZFS && tzfsCtrl->memoryMode <= TZMM_TZFS4;
}

// Returns the TZMM_* memory mode TZFS is currently in (TZMM_TZFS when TZFS is active but uninitialised). Host drivers
// use this to RESTORE TZFS's block map after a native program hands control back - e.g. the MZ-800 gate-array mapper
// re-applies this mode when the GDG switches from MZ-800 back to MZ-700 text mode, so TZFS's monitor/UROM windows
// return without needing the program to have issued an MMCFG (port 0x60) latch.
uint8_t TZFS_currentMemoryMode(void)
{
    return tzfsCtrl != NULL ? tzfsCtrl->memoryMode : TZMM_TZFS;
}

// Set the low 3 bits (host machine model) of the emulated CPLD info register (port 0x6F). SharpZ80 is a single
// multi-machine build with no compile-time TARGET_HOST, so TZFS_Init defaults the model to HWMODE_MZ700. The active
// host driver (e.g. MZ800.c) calls this once it knows the real machine, so TZFS's GETMODEL/READMODEL - and hence
// HWMODEL, which selects CMTSETDLY's tape-timing branch (MZ-800 -> CMTSETDLY0, model 5) and the header pulse count -
// report the correct model. Preserves the CPLD version / FPGA-video bits. No-op if TZFS is not active.
void TZFS_setHwModel(uint8_t model)
{
    if (tzfsCtrl != NULL)
        tzfsCtrl->regCpldInfo = (uint8_t) ((tzfsCtrl->regCpldInfo & ~0x07) | (model & 0x07));
}

// Method to initialise the CPU state to support the TZFS Monitor.

// -----------------------------------------------------------------------------------------------
// Interface: TZFS Monitor
// Description: A multi bank low level monitor system, providing enhancements over the original
//              MONITOR 1Z-0013A, including SD, ROM, Assembler/Disassembler and other tools.
//
// Memory Modes:     0 - Default, normal Sharp MZ80A operating mode, all memory and IO (except tranZPUter control IO block) are on the mainboard
//                   1 - As 0 except User ROM is mapped to tranZPUter RAM.
//                   2 - TZFS, Monitor ROM 0000-0FFF, Main DRAM 0x1000-0xD000, User/Floppy ROM E800-FFFF are in tranZPUter memory. Two small holes of 2 bytes at F3FE and F7FE exist
//                       for the Floppy disk controller, the fdc uses the rom as a wait detection by toggling the ROM lines according to WAIT, the Z80 at 2MHz hasnt enough ooomph to read WAIT and action it.
//                       NB: Main DRAM will not be refreshed so cannot be used to store data in this mode.
//                   3 - TZFS, Monitor ROM 0000-0FFF, Main RAM area 0x1000-0xD000, User ROM 0xE800-EFFF are in tranZPUter memory block 0, Floppy ROM F000-FFFF are in tranZPUter memory block 1.
//                       NB: Main DRAM will not be refreshed so cannot be used to store data in this mode.
//                   4 - TZFS, Monitor ROM 0000-0FFF, Main RAM area 0x1000-0xD000, User ROM 0xE800-EFFF are in tranZPUter memory block 0, Floppy ROM F000-FFFF are in tranZPUter memory block 2.
//                       NB: Main DRAM will not be refreshed so cannot be used to store data in this mode.
//                   5 - TZFS, Monitor ROM 0000-0FFF, Main RAM area 0x1000-0xD000, User ROM 0xE800-EFFF are in tranZPUter memory block 0, Floppy ROM F000-FFFF are in tranZPUter memory block 3.
//                       NB: Main DRAM will not be refreshed so cannot be used to store data in this mode.
//                   6 - CPM, all memory on the tranZPUter board, 64K block 4 selected.
//                       Special case for F3FE:F3FF & F7FE:F7FF (floppy disk paging vectors) which resides on the mainboard.
//                   7 - CPM, F000-FFFF are on the tranZPUter board in block 4, 0040-CFFF and E800-EFFF are in block 5 selected, mainboard for D000-DFFF (video), E000-E800 (Memory control) selected.
//                       Special case for 0000:00FF (interrupt vectors) which resides in block 4 and CPM vectors and two small holes of 2 bytes at F3FE and F7FE exist for the Floppy disk controller, the fdc
//                       uses the rom as a wait detection by toggling the ROM lines according to WAIT, the Z80 at 2MHz hasnt enough ooomph to read WAIT and action it.
//                   8 - Monitor ROM (0000:0FFF) on mainboard, Main RAM (1000:CFFF) in tranZPUter bank 0 and video, memory mapped I/O, User/Floppy ROM on mainboard.
//                       NB: Main DRAM will not be refreshed so cannot be used to store data in this mode.
//                   9 - Monitor ROM 0000-0FFF and Main DRAM 0x1000-0xD000, video and memory mapped I/O are on the host machine, User/Floppy ROM E800-FFFF are in tranZPUter memory.
//                  10 - MZ700 Mode - 0000:0FFF is on the tranZPUter board in block 6, 1000:CFFF is on the tranZPUter board in block 0, D000:FFFF is on the mainboard.
//                  11 - MZ700 Mode - 0000:0FFF is on the tranZPUter board in block 0, 1000:CFFF is on the tranZPUter board in block 0, D000:FFFF is on the tranZPUter in block 6.
//                  12 - MZ700 Mode - 0000:0FFF is on the tranZPUter board in block 6, 1000:CFFF is on the tranZPUter board in block 0, D000:FFFF is on the tranZPUter in block 6.
//                  13 - MZ700 Mode - 0000:0FFF is on the tranZPUter board in block 0, 1000:CFFF is on the tranZPUter board in block 0, D000:FFFF is inaccessible.
//                  14 - MZ700 Mode - 0000:0FFF is on the tranZPUter board in block 6, 1000:CFFF is on the tranZPUter board in block 0, D000:FFFF is inaccessible.
//                  15 - MZ800 Mode  - Running on MZ800 hardware, configuration set according to MZ700/MZ800 mode.
//                  16 - MZ2000 Mode - Running on MZ2000 hardware, configuration set according to the MZ2000 runtime configuration registers.
//                  21 - Access the FPGA memory by passing through the full 24bit Z80 address, typically from the K64F.
//                  22 - Access to the host mainboard 64K address space only.
//                  23 - Access all memory and IO on the tranZPUter board with the K64F addressing the full 512K-1MB RAM.
//                  24 - All memory and IO are on the tranZPUter board, 64K block 0 selected.
//                  25 - All memory and IO are on the tranZPUter board, 64K block 1 selected.
//                  26 - All memory and IO are on the tranZPUter board, 64K block 2 selected.
//                  27 - All memory and IO are on the tranZPUter board, 64K block 3 selected.
//                  28 - All memory and IO are on the tranZPUter board, 64K block 4 selected.
//                  29 - All memory and IO are on the tranZPUter board, 64K block 5 selected.
//                  30 - All memory and IO are on the tranZPUter board, 64K block 6 selected.
//                  31 - All memory and IO are on the tranZPUter board, 64K block 7 selected.
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support the TZFS Monitor.
uint8_t TZFS_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // Interface logic only for virtual device. Physical device doesnt need configuration.
    if (config->isPhysical)
        return (0);

    // Capture any per-drive CP/M SD-image paths from the interface config so ADDSDDRIVE can honour the
    // user's JSON paths (ifParam[N].file, e.g. "dsk/cpm/SDC16M/RAW/CPMDSK00.RAW") rather than assuming
    // the built-in layout. Drive N with no configured path falls back to the CPM/SDC16M/RAW template.
    for (int i = 0; i < CPM_MAX_DRIVES; i++)
        tzCpmConfigPath[i][0] = '\0';
    for (int i = 0; i < config->ifParamCount && i < CPM_MAX_DRIVES; i++)
    {
        if (config->ifParam[i].file)
            snprintf(tzCpmConfigPath[i], sizeof(tzCpmConfigPath[0]), "%s", config->ifParam[i].file);
    }

    // First instance, allocate memory.
    if (tzfsCtrl == NULL)
    {
        tzfsCtrl = (t_TZFS *) calloc(1, sizeof(t_TZFS));
        if (!tzfsCtrl)
        {
            debugf("Failed to allocate memory for the TZFS control structure\r\n");
            return (0);
        }
    }

    // Emulate the CPLD info register (port 0x6F). Its low 3 bits are the host machine model, which TZFS's
    // READMODEL (GETMODEL with no explicit model) reads to set HWMODEL - and HWMODEL drives CMTSETDLY's tape
    // timing branch (and other model-specific paths). Previously this was left at calloc's 0, so HWMODEL was
    // always 0 (which happens to still select the MZ-700 K-series tape branch, but is wrong for MZ-800/80B/2000).
#if (TARGET_HOST_MZ80A == 1)
    tzfsCtrl->regCpldInfo = (CPLD_VERSION << 4) | (CPLD_HAS_FPGA_VIDEO << 3) | HWMODE_MZ80A;
#elif (TARGET_HOST_MZ1500 == 1)
    tzfsCtrl->regCpldInfo = (CPLD_VERSION << 4) | (CPLD_HAS_FPGA_VIDEO << 3) | HWMODE_MZ1500;
#elif (TARGET_HOST_MZ2000 == 1)
    tzfsCtrl->regCpldInfo = (CPLD_VERSION << 4) | (CPLD_HAS_FPGA_VIDEO << 3) | HWMODE_MZ2000;
#else  // TARGET_HOST_MZ700 (default)
    tzfsCtrl->regCpldInfo = (CPLD_VERSION << 4) | (CPLD_HAS_FPGA_VIDEO << 3) | HWMODE_MZ700;
#endif

    // Capture the per-ROM memory timing from the interface's ROM "loadaddr" entries (JSON "tcycwait"/"tcycsync"). Each
    // entry describes a [bank : addr .. addr+size) region; tzResolveTiming() later applies these at 512-byte block
    // granularity when the memory-mode maps are (re)built, so ROMs sharing a bank (monitor 0x0000 + TZFS 0xE800, both
    // bank 0) keep independent timing. Regions with no entry default to 1 wait state / T-cycle synced.
    tzfsCtrl->romTimingCount = 0;
    for (int r = 0; r < config->romCount; r++)
    {
        for (int a = 0; a < config->romConfig[r].romAddrCount; a++)
        {
            if (tzfsCtrl->romTimingCount >= TZFS_MAX_ROM_TIMINGS)
            {
                debugf("Warning: TZFS ROM timing table full (%d), ignoring further loadaddr entries\r\n", TZFS_MAX_ROM_TIMINGS);
                break;
            }
            int n = tzfsCtrl->romTimingCount++;
            tzfsCtrl->romTiming[n].bank = config->romConfig[r].romAddr[a].bank;
            tzfsCtrl->romTiming[n].addr = config->romConfig[r].romAddr[a].addr;
            tzfsCtrl->romTiming[n].size = config->romConfig[r].romAddr[a].size;
            tzfsCtrl->romTiming[n].wait = config->romConfig[r].romAddr[a].wait;
            tzfsCtrl->romTiming[n].sync = (config->romConfig[r].romAddr[a].sync != 0);
        }
    }

    // Install I/O handlers.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if ((idx & 0x00ff) == IO_TZ_CTRLLATCH)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CTRLLATCH;
        if ((idx & 0x00ff) == IO_TZ_SETXMHZ)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_SETXMHZ;
        if ((idx & 0x00ff) == IO_TZ_SET2MHZ)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_SET2MHZ;
        if ((idx & 0x00ff) == IO_TZ_CLKSELRD)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CLKSELRD;
        if ((idx & 0x00ff) == IO_TZ_SVCREQ)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_SVCREQ;
        if ((idx & 0x00ff) == IO_TZ_SYSREQ)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_SYSREQ;
        if ((idx & 0x00ff) == IO_TZ_CPLDCMD)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CPLDCMD;
        if ((idx & 0x00ff) == IO_TZ_CPLDSTATUS)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CPLDSTATUS;
        if ((idx & 0x00ff) == IO_TZ_CPUCFG)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CPUCFG;
        if ((idx & 0x00ff) == IO_TZ_CPUSTATUS)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CPUSTATUS;
        if ((idx & 0x00ff) == IO_TZ_CPUINFO)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CPUINFO;
        if ((idx & 0x00ff) == IO_TZ_CPLDCFG)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CPLDCFG;
        if ((idx & 0x00ff) == IO_TZ_CPLDINFO)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc) TZFS_IO_CPLDINFO;
    }

    // Enter TZFS mode. The TZFS ROM (0xE800:0xFFFF) + its page banks (1/2/3) and the monitor (0x0000) have already been
    // loaded into their PSRAM banks by the persona ROM loader (via the interface loadaddr config) before this Init runs;
    // here we simply point the Z80 block map at those banks. The Z80 boots the monitor at 0x0000 which enters TZFS at
    // 0xE800; from then on the Z80 selects modes by writing the control latch (port 0x60).
    tzfsCtrl->memoryMode = TZMM_TZFS;
    TZFS_setMemoryMode(cpu, tzfsCtrl->memoryMode);

    // DIAGNOSTIC: list the per-ROM timing regions captured from the JSON, then report the effective attributes now
    // applied to the two bank-0 ROMs that share a bank but must differ — the monitor at 0x0000 (needs tCycSync=1 /
    // waitStates=0 for correctly-timed CMT/tape loads; wait>0 skews the monitor's delay loops) and the TZFS ROM at
    // 0xE800 (block 116). Independent values here confirm the per-region (not per-bank) resolution is working.
    debugf("TZFS ROM timing regions (%d):\r\n", tzfsCtrl->romTimingCount);
    for (int i = 0; i < tzfsCtrl->romTimingCount; i++)
        debugf("  [%d] bank=%d addr=%04lx size=%lx wait=%d sync=%d\r\n", i, tzfsCtrl->romTiming[i].bank,
               (unsigned long) tzfsCtrl->romTiming[i].addr, (unsigned long) tzfsCtrl->romTiming[i].size,
               tzfsCtrl->romTiming[i].wait, tzfsCtrl->romTiming[i].sync);
    debugf("TZFS effective @ mode TZFS: monitor 0x0000 (bank0 blk0) waitStates=%d tCycSync=%d | UROM 0xE800 (bank0 blk116) waitStates=%d tCycSync=%d\r\n",
           cpu->_memAttr[0][0].waitStates, cpu->_memAttr[0][0].tCycSync,
           cpu->_memAttr[0][0xE800 / MEMORY_BLOCK_SIZE].waitStates, cpu->_memAttr[0][0xE800 / MEMORY_BLOCK_SIZE].tCycSync);

    result = 1;
    return (result);
}

// Reset handler for the TZFS board. On a Z80 reset the machine restarts from the monitor, so re-assert TZFS mode so the
// pre-loaded banks are visible again.
uint8_t TZFS_Reset(t_Z80CPU *cpu)
{
    if (tzfsCtrl != NULL)
    {
        tzfsCtrl->memoryMode = TZMM_TZFS;
        TZFS_setMemoryMode(cpu, tzfsCtrl->memoryMode);
    }
    return (1);  // Allow the hardware reset to proceed.
}

// Poll handler for the TZFS S-RAM Board.
//uint8_t TZFS_PollCB(t_Z80CPU *cpu)
uint8_t __func_in_RAM(TZFS_PollCB)(t_Z80CPU *cpu)
{
    // Locals.

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t TZFS_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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

// NOTE: the asynchronous ESP32 request/response path (for SD-backed service commands) is added in Phase 2 together with
// the virtual K64F service processor. Phase 1 only implements the memory-mode banking + ROM preload needed to boot TZFS.

// Control Latch handler (I/O port 0x60). A write selects the CPLD memory mode — the core of TZFS's banking: it decides
// which tranZPUter RAM block backs each region of the Z80 address space. This is how TZFS pages its banks in and out.
uint8_t TZFS_IO_CTRLLATCH(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {
        return (tzfsCtrl->memoryMode);
    }

    // The written latch value carries the mode number in the low 5 bits; the upper bits are wait-state / enable flags
    // (e.g. TZMM_ENIOWAIT) which have no bearing on the picoZ80 virtual bank map. Extract the mode and rebuild the map.
    tzfsCtrl->memoryMode = data & 0x1F;
    TZFS_setMemoryMode(cpu, tzfsCtrl->memoryMode);
    return (0);
}

// Set CPU to X MHZ
uint8_t TZFS_IO_SETXMHZ(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (!read)
    {
        debugf("SETXMHZ:%02x\n", data);
    }
    return (result);
}

// Set CPU to 2 MHZ - Original board was developed on an MZ80A, so 2MHz is the actual system default speed.
uint8_t TZFS_IO_SET2MHZ(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (!read)
    {
        debugf("SET2MHZ:%02x\n", data);
    }
    return (result);
}

// Read which clock has been selected, XMHz or 2MHz
uint8_t TZFS_IO_CLKSELRD(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (read)
    {
        data = tzfsCtrl->clkSrc;
    }
    else
    {
        debugf("CLKSELRD:%02x\n", data);
    }
    return (result);
}

// =====================================================================================================================
//  Virtual K64F service processor (Phase 2).
//
//  This replicates the tranZPUter K64F I/O processor. The Z80 fills a shared t_svcControl block in its own memory,
//  sets result=REQUEST(0xFE), then does OUT (0x68) — which lands synchronously in TZFS_IO_SVCREQ (Core 1, during the
//  Z80's OUT instruction). We service it and write result=OK/error back. Because picoZ80's Z80 RAM is directly
//  addressable, we overlay t_svcControl straight onto &RAM[svcAddr] (no copy). SD access is via the ESP32 (blocking on
//  Core 1 — the Z80 is stalled waiting for the result, exactly as the K64F bus-masters on real hardware); watchdog_update()
//  is called through the loops so long transfers don't trip the watchdog. When TZFS is disabled this handler is never
//  installed, so there is zero cost in the hot path. NB: SD-bound work will move to the async Core-0 path in a later pass.
//
//  Implemented (Phase 2): READDIR/NEXTDIR, READFILE/NEXTREADFILE, LOADFILE, CLOSE. CP/M + write/save/erase are Phase 3.
// =====================================================================================================================

// Scratch buffers used only during a service request (Core 1, single-threaded — no re-entrancy).
#define TZFS_MZFDIR_REC   72                 // Bytes per MZFDIR record: 32 compacted + 1 isDir + 39 SD filename.
#define TZFS_MZFDIR_BLOCK 16                 // Entries per MZFDIR call — MUST match the ESP32 cmdMzfDir BLOCK.
static uint8_t tzRecBuf[TZFS_MZFDIR_BLOCK * TZFS_MZFDIR_REC];  // One block of preformatted records from the ESP32.
static char    tzPath[128];                  // Fully-qualified SD path being worked on (dir + '/' + filename).

// Compute the svcControl block address (a flat RAM[] index) for the current memory mode. The block lives in a different
// tranZPUter bank depending on mode: TZFS=block0 0xED80, CP/M=block4 0x4F560, MZ700-compat=block6 0x6FD80.
static uint32_t TZFS_getServiceAddr(void)
{
    switch (tzfsCtrl->memoryMode)
    {
    case TZMM_CPM:
    case TZMM_CPM2:
        return TZSVC_CMD_STRUCT_ADDR_CPM;    // 0x4F560
    case TZMM_MZ700_0:
    case TZMM_MZ700_2:
    case TZMM_MZ700_3:
    case TZMM_MZ700_4:
        return TZSVC_CMD_STRUCT_ADDR_MZ700;  // 0x6FD80
    default:
        return TZSVC_CMD_STRUCT_ADDR_TZFS;   // 0x0ED80 (also the MZ700_1 case, which is deliberately not remapped)
    }
}

// Extract a Sharp filename (offset MZF_FILENAME in a header) into a C string. Sharp names are not NUL-terminated — they
// end on 0x00, 0x0D (CR), or after MZF_FILENAME_LEN characters.
static void TZFS_sharpName(const uint8_t *raw, char *out)
{
    int i;
    for (i = 0; i < MZF_FILENAME_LEN; i++)
    {
        uint8_t c = raw[i];
        if (c == 0x00 || c == 0x0D)
            break;
        out[i] = (char) c;
    }
    out[i] = '\0';
}

// Case-insensitive wildcard match supporting '*' and '?'. The default TZFS wildcard "*" matches everything.
static bool TZFS_wild(const char *pat, const char *name)
{
    if (pat == NULL || pat[0] == '\0')
        return true;
    while (*pat)
    {
        if (*pat == '*')
        {
            pat++;
            if (*pat == '\0')
                return true;
            for (const char *n = name; *n; n++)
                if (TZFS_wild(pat, n))
                    return true;
            return TZFS_wild(pat, name + strlen(name));
        }
        else if (*pat == '?')
        {
            if (*name == '\0')
                return false;
            pat++;
            name++;
        }
        else
        {
            if (toupper((unsigned char) *pat) != toupper((unsigned char) *name))
                return false;
            pat++;
            name++;
        }
    }
    return *name == '\0';
}

// Resolve the working directory + wildcard, applying TZFS defaults when the Z80 left them blank.
static void TZFS_defaults(t_svcControl *svc, const char **dir, const char **wild)
{
    if (svc->directory[0] == '\0')
    {
        switch (svc->fileType)
        {
        case CAS: strcpy((char *) svc->directory, TZSVC_DEFAULT_CAS_DIR); break;
        case BAS: strcpy((char *) svc->directory, TZSVC_DEFAULT_BAS_DIR); break;
        default:  strcpy((char *) svc->directory, TZSVC_DEFAULT_MZF_DIR); break;
        }
    }
    if (svc->wildcard[0] == '\0')
        strcpy((char *) svc->wildcard, TZSVC_DEFAULT_WILDCARD);
    *dir = (const char *) svc->directory;
    *wild = (const char *) svc->wildcard;
}


// The on-disk extension for the current file type.
static const char *TZFS_extFor(uint8_t fileType)
{
    switch (fileType)
    {
    case CAS: return "CAS";
    case BAS: return "BAS";
    default:  return "MZF";
    }
}

// ---------------------------------------------------------------------------------------------------------------------
//  Directory cache. The Z80 fetches a directory in 16-entry blocks (READDIR then repeated NEXTDIR). Re-listing the SD
//  and re-reading every MZF header for each block was O(N^2) and produced multi-second pauses between blocks. Instead we
//  scan the directory ONCE into this cache — every subdirectory plus every file matching the active type — and then
//  serve blocks and resolve file/dir lookups from it. The cache is rebuilt only when the directory or file type changes.
//
//  The ESP32 lists each entry on one line: "  <DIR>  NAME" (directory) or "  <size> NAME" (file). We skip the leading
//  spaces + the size/<DIR> field to reach NAME.
// ---------------------------------------------------------------------------------------------------------------------
#define TZFS_CACHE_MAX 255
static uint8_t tzCacheEntry[TZFS_CACHE_MAX][TZSVC_CMPHDR_SIZE];  // 32-byte compacted entry shown to the Z80.
static char    tzCacheName[TZFS_CACHE_MAX][40];                  // SD filename, for opening the file / entering the dir.
static uint8_t tzCacheIsDir[TZFS_CACHE_MAX];                     // entry is a subdirectory.
static int     tzCacheCount = 0;
static char    tzCacheDir[128] = "";                            // directory the cache currently holds.
static uint8_t tzCacheType = 0xFF;                             // file type the cache currently holds.
static bool    tzCacheValid = false;
static char    tzCurrentDir[128] = "MZF";                      // working directory, for resolving relative/numeric CD.

// (Re)build the cache for 'dir' at the current file type. Returns the entry count, or -1 on directory error.
//
// The whole directory — including reading every MZF file's header to get its type/name — is done ON THE ESP32 by the
// IPCF_CMD_MZFDIR command, which returns it as preformatted 72-byte records in ONE SPI transfer. This replaces the old
// approach of one SPI read per file (slow, and enough SPI traffic to CRC-fault the link). Record layout:
//   [0..31] 32-byte compacted MZF entry (attr/type, Sharp name, size, load/exec addr); [32] isDir; [33..71] SD filename.
static int TZFS_buildCache(t_svcControl *svc, const char *dir)
{
    if (tzCacheValid && tzCacheType == svc->fileType && strcasecmp(tzCacheDir, dir) == 0)
        return tzCacheCount;  // already cached.

    tzCacheValid = false;
    tzCacheCount = 0;

    // Fetch the directory in 16-entry blocks — each MZFDIR call opens only ~16 files on the ESP32, so it responds well
    // inside the SPI handshake window (fetching a whole large directory in one call overran it and CRC-faulted). We loop
    // blocks until a short block signals the end, accumulating the full listing into the cache.
    for (int block = 0; tzCacheCount < TZFS_CACHE_MAX; block++)
    {
        // A block fetch can fail transiently (a cold SD cache pushing the ESP32's per-block work past the SPI
        // handshake window, or link CRC noise) - retry it before giving up, and report a persistent failure as an
        // ERROR rather than silently truncating: a truncated cache previously served as a complete-looking listing,
        // and the next NEXTDIR re-scan then surfaced the failure as the intermittent "SD Read error".
        int n = -1;
        for (int attempt = 0; attempt < 3 && n < 0; attempt++)
        {
            if (attempt > 0)
                sleep_ms(50);
            n = ESP_readMzfDir(dir, svc->fileType, block, tzRecBuf, sizeof(tzRecBuf));
            watchdog_update();
        }
        if (n < 0)
            return -1;

        for (int i = 0; i < n && tzCacheCount < TZFS_CACHE_MAX; i++)
        {
            const uint8_t *rec = &tzRecBuf[i * TZFS_MZFDIR_REC];
            memcpy(tzCacheEntry[tzCacheCount], rec, TZSVC_CMPHDR_SIZE);  // 32-byte compacted entry.
            tzCacheIsDir[tzCacheCount] = rec[TZSVC_CMPHDR_SIZE];         // isDir flag.
            strncpy(tzCacheName[tzCacheCount], (const char *) &rec[TZSVC_CMPHDR_SIZE + 1], sizeof(tzCacheName[0]) - 1);
            tzCacheName[tzCacheCount][sizeof(tzCacheName[0]) - 1] = '\0';
            tzCacheCount++;
        }
        if (n < TZFS_MZFDIR_BLOCK)
            break;  // short block = end of directory.
    }

    strncpy(tzCacheDir, dir, sizeof(tzCacheDir) - 1);
    tzCacheDir[sizeof(tzCacheDir) - 1] = '\0';
    tzCacheType = svc->fileType;
    tzCacheValid = true;
    return tzCacheCount;
}

// ---- READDIR / NEXTDIR ---- serve a 16-entry block straight from the cache (no re-scan).
static uint8_t TZFS_svcReadDir(t_svcControl *svc)
{
    const char *dir, *wild;
    TZFS_defaults(svc, &dir, &wild);
    strncpy(tzCurrentDir, dir, sizeof(tzCurrentDir) - 1);  // remember where we are for relative/numeric CD.
    tzCurrentDir[sizeof(tzCurrentDir) - 1] = '\0';
    if (TZFS_buildCache(svc, dir) < 0)
        return TZSVC_STATUS_FILE_ERROR;

    memset(svc->sector, 0, TZSVC_SECTOR_SIZE);  // zeroed trailing entries (attr 0) mark end-of-directory.
    int start = svc->dirSector * TZVC_MAX_CMPCT_DIRENT_BLOCK;
    for (int i = 0; i < TZVC_MAX_CMPCT_DIRENT_BLOCK && (start + i) < tzCacheCount; i++)
        memcpy(&svc->sector[i * TZSVC_CMPHDR_SIZE], tzCacheEntry[start + i], TZSVC_CMPHDR_SIZE);
    return TZSVC_STATUS_OK;
}

// Resolve a file to its SD path (into tzPath), from the cache. byName = Sharp filename (or NULL), byNo = directory index
// as shown in DIR (or -1). Directory entries are skipped (not loadable). Returns false if not found.
static bool TZFS_findFile(t_svcControl *svc, const char *byName, int byNo)
{
    const char *dir, *wild;
    TZFS_defaults(svc, &dir, &wild);
    if (TZFS_buildCache(svc, dir) < 0)
        return false;

    for (int i = 0; i < tzCacheCount; i++)
    {
        if (tzCacheIsDir[i])
            continue;
        bool hit = (byNo >= 0 && i == byNo);
        if (!hit && byName && byName[0])
        {
            char sharp[MZF_FILENAME_LEN + 1];
            TZFS_sharpName(&tzCacheEntry[i][MZF_FILENAME], sharp);
            hit = TZFS_wild(byName, sharp);
        }
        if (hit)
        {
            snprintf(tzPath, sizeof(tzPath), "%s/%s", dir, tzCacheName[i]);
            return true;
        }
    }
    return false;
}

// ---- READFILE / NEXTREADFILE ----
// Reads whole files (including the 128-byte MZF header) 512 bytes at a time. The resolved path persists across NEXT
// calls in tzOpenPath.
static char tzOpenPath[128];
static uint8_t TZFS_svcReadFile(t_svcControl *svc, uint8_t mode)
{
    const char *dir, *wild;
    TZFS_defaults(svc, &dir, &wild);

    if (mode == TZSVC_OPEN)
    {
        if (svc->fileType == CAS || svc->fileType == BAS)
            snprintf(tzOpenPath, sizeof(tzOpenPath), "%s/%s.%s", dir, svc->filename, TZFS_extFor(svc->fileType));
        else
        {
            if (!TZFS_findFile(svc, (const char *) svc->filename, (svc->fileNo == 0xFF) ? -1 : svc->fileNo))
                return TZSVC_STATUS_FILE_ERROR;
            strncpy(tzOpenPath, tzPath, sizeof(tzOpenPath) - 1);
        }
    }
    if (tzOpenPath[0] == '\0')
        return TZSVC_STATUS_FILE_ERROR;

    // ESP_readFile copies up to 512 bytes of this sector window into svc->sector, and RETURNS the whole file size — so
    // derive the bytes actually in this window for loadSize (the Z80's EOF signal). (NB this path re-reads the file per
    // sector; the common L command uses LOADFILE which reads in one pass, so this is only the less-used ?RDD stream.)
    uint8_t *sp = svc->sector;
    int pos = svc->fileSector * TZSVC_SECTOR_SIZE;
    int fsize = ESP_readFile(tzOpenPath, NULL, NULL, NULL, &sp, TZSVC_SECTOR_SIZE, false, pos);
    if (fsize < 0)
        return TZSVC_STATUS_FILE_ERROR;
    int remaining = fsize - pos;
    if (remaining < 0)
        remaining = 0;
    svc->loadSize = (uint16_t)(remaining < TZSVC_SECTOR_SIZE ? remaining : TZSVC_SECTOR_SIZE);  // < 512/0 => EOF.
    return TZSVC_STATUS_OK;
}

// 64K internal load buffer. CRITICAL: SD file data must NOT be streamed straight into Z80 PSRAM from Core 1 — a Core-1
// PSRAM burst during the SPI receive stalls the AHB and overflows the SPI RX FIFO, giving CRC faults that reset the
// ESP32 (exactly the `cmd=05 len=8192` failures seen on hardware). So we read into this internal buffer, then burst-copy
// to PSRAM AFTER the transfer completes. (The FDC avoids this by reading via the Core-0 queue; the same async route is
// the longer-term fix, but the internal-buffer bounce is sufficient for whole-file loads which fit in 64K.)
static uint8_t tzLoadBuf[0x10000];

// Path of the most recently LOADFILE'd MZF (the K64F's osControl.lastFile). CP/M's warm-boot LOADBDOS reloads the
// CCP+BDOS from here, so the CP/M boot loader (loaded via LOADFILE) is remembered for reload after each program exit.
static char tzLastFile[128];

// CP/M drive map. The picoZ80 has no direct SD — it reads/writes 512-byte sectors of each CP/M disk image through the
// ESP32 (ESP_readSector/ESP_writeSector), so we only need the image's path per attached drive, not an open file handle
// (unlike the K64F's t_cpmDrive which kept a FatFS handle). ADDSDDRIVE fills these; READ/WRITESDDRIVE use them.
static char tzCpmDrivePath[CPM_MAX_DRIVES][80];
static bool tzCpmDriveValid[CPM_MAX_DRIVES];

// ---- LOADFILE ----
// Loads an MZF file into Z80 memory: read the whole file into the internal buffer, parse the 128-byte header for load
// address + size, honour a Z80-supplied loadAddr override (!= 0xFFFF) and TZFS bank objects (attr >= 0xF8 -> low 3 bits
// select the 64K bank), then copy the body into Z80 PSRAM.
static uint8_t TZFS_svcLoadFile(t_Z80CPU *cpu, t_svcControl *svc)
{
    if (svc->fileType == MZF || svc->fileType == MZFHDR)
    {
        if (!TZFS_findFile(svc, (const char *) svc->filename, (svc->fileNo == 0xFF) ? -1 : svc->fileNo))
            return TZSVC_STATUS_FILE_ERROR;

        strncpy(tzLastFile, tzPath, sizeof(tzLastFile) - 1);  // remember for CP/M warm-boot LOADBDOS reload.
        tzLastFile[sizeof(tzLastFile) - 1] = '\0';

        uint8_t *dest = tzLoadBuf;
        int fsize = ESP_readFile(tzPath, NULL, NULL, NULL, &dest, (int) sizeof(tzLoadBuf), false, 0);
        if (fsize < MZF_HEADER_SIZE)
            return TZSVC_STATUS_FILE_ERROR;
        int have = (fsize < (int) sizeof(tzLoadBuf)) ? fsize : (int) sizeof(tzLoadBuf);  // bytes actually in tzLoadBuf.

        // Stash the 128-byte header for the Z80 (CMT area + service sector). PSRAM writes here are after the SPI read.
        memcpy(&cpu->_z80PSRAM->RAM[MZ_CMT_ADDR], tzLoadBuf, MZF_HEADER_SIZE);
        memcpy(svc->sector, tzLoadBuf, MZF_HEADER_SIZE);
        if (svc->fileType == MZFHDR)
            return TZSVC_STATUS_OK;  // header only.

        uint8_t  attr = tzLoadBuf[MZF_ATTRIBUTE];
        uint16_t hdrLoad = tzLoadBuf[MZF_LOADADDR] | (tzLoadBuf[MZF_LOADADDR + 1] << 8);
        uint16_t hdrSize = tzLoadBuf[MZF_FILESIZE] | (tzLoadBuf[MZF_FILESIZE + 1] << 8);

        uint32_t loadAddr = (svc->loadAddr == 0xFFFF) ? ((hdrLoad > 0x1000) ? hdrLoad : 0x1200) : svc->loadAddr;
        int bodyLen = have - MZF_HEADER_SIZE;  // bytes available after the header.
        if (attr >= 0xF8)
            loadAddr += (uint32_t)(attr & 0x07) << 16;  // bank object -> target 64K bank.
        else if (bodyLen > hdrSize)
            bodyLen = hdrSize;  // normal object -> trust the header's program size.
        if (bodyLen < 0)
            bodyLen = 0;

        // Burst-copy the body into Z80 PSRAM (SPI is done — no AHB contention).
        for (int i = 0; i < bodyLen && (loadAddr + (uint32_t) i) < MEMORY_SIZE; i++)
            cpu->_z80PSRAM->RAM[loadAddr + i] = tzLoadBuf[MZF_HEADER_SIZE + i];
        svc->loadSize = (uint16_t) bodyLen;
        return TZSVC_STATUS_OK;
    }
    else  // CAS / BAS: raw load at the Z80-supplied address/size.
    {
        const char *dir, *wild;
        TZFS_defaults(svc, &dir, &wild);
        snprintf(tzPath, sizeof(tzPath), "%s/%s.%s", dir, svc->filename, TZFS_extFor(svc->fileType));
        uint8_t *dest = tzLoadBuf;
        int fsize = ESP_readFile(tzPath, NULL, NULL, NULL, &dest, (int) sizeof(tzLoadBuf), false, 0);
        if (fsize <= 0)
            return TZSVC_STATUS_FILE_ERROR;
        int have = (fsize < (int) sizeof(tzLoadBuf)) ? fsize : (int) sizeof(tzLoadBuf);
        int n = (svc->loadSize > 0 && svc->loadSize < have) ? svc->loadSize : have;
        for (int i = 0; i < n && (svc->loadAddr + (uint32_t) i) < MEMORY_SIZE; i++)
            cpu->_z80PSRAM->RAM[svc->loadAddr + i] = tzLoadBuf[i];
        svc->loadSize = (uint16_t) n;
        return TZSVC_STATUS_OK;
    }
}

// ---- CHANGEDIR ----
// The Z80 places the raw CD argument in svc->directory. We resolve it to a full path from the SD root:
//   "/foo"      -> absolute (from root).
//   "a/b"       -> contains a separator, treated as a path from the root (as `CD MZF/MZ-700` already worked).
//   "0F" (hex)  -> the directory shown at that number in the current listing (CD-by-number, so the DIR index is useful).
//   "name"      -> relative to the current working directory (so `CD MZ-700` from MZF enters MZF/MZ-700).
// After validating it (the cache builds for it), we write the full resolved path back into svc->directory so the Z80's
// subsequent DIR/LOAD commands use it — the Z80 replaces its own copy with the raw arg, losing the parent otherwise.
static uint8_t TZFS_svcChangeDir(t_svcControl *svc)
{
    char arg[TZSVC_DIRNAME_SIZE + 1];
    strncpy(arg, (char *) svc->directory, TZSVC_DIRNAME_SIZE);
    arg[TZSVC_DIRNAME_SIZE] = '\0';

    char resolved[128];
    size_t alen = strlen(arg);
    if (arg[0] == '/')
    {
        snprintf(resolved, sizeof(resolved), "%s", arg + 1);
    }
    else if (alen > 0 && alen <= 2 && strspn(arg, "0123456789ABCDEFabcdef") == alen)
    {
        // CD by directory number (as shown in DIR, hex) — resolve against the current directory's cache.
        int no = (int) strtol(arg, NULL, 16);
        if (TZFS_buildCache(svc, tzCurrentDir) < 0 || no < 0 || no >= tzCacheCount || !tzCacheIsDir[no])
            return TZSVC_STATUS_FILE_ERROR;
        snprintf(resolved, sizeof(resolved), "%s/%s", tzCurrentDir, tzCacheName[no]);
    }
    else if (strchr(arg, '/') != NULL)
    {
        snprintf(resolved, sizeof(resolved), "%s", arg);
    }
    else
    {
        snprintf(resolved, sizeof(resolved), "%s/%s", tzCurrentDir, arg);
    }

    // Validate by (re)building the cache for the resolved directory.
    if (TZFS_buildCache(svc, resolved) < 0)
        return TZSVC_STATUS_FILE_ERROR;

    // Commit: remember it, and write the full path back so the Z80 carries it forward.
    strncpy(tzCurrentDir, resolved, sizeof(tzCurrentDir) - 1);
    tzCurrentDir[sizeof(tzCurrentDir) - 1] = '\0';
    memset(svc->directory, 0, TZSVC_DIRNAME_SIZE);
    strncpy((char *) svc->directory, resolved, TZSVC_DIRNAME_SIZE - 1);
    return TZSVC_STATUS_OK;
}

// ===========================================================================================================
// CP/M services (Phase 3). CP/M's CBIOS talks to the virtual I/O processor exactly as it did to the K64F: it attaches
// disk images to drive numbers (ADDSDDRIVE), then reads/writes 512-byte sectors by track/sector (READ/WRITESDDRIVE),
// and reloads its CCP+BDOS on warm boot (LOADBDOS). Ported from the K64F tranzputer.c svcAddCPMDrive/svcReadCPMDrive/
// svcWriteCPMDrive; the only change is SD access goes through the ESP32 (whole-image files) instead of FatFS handles.
// ===========================================================================================================

// ---- ADDSDDRIVE ---- attach a CP/M disk image (CPMDSK<nn>.RAW under CPM/SDC16M/RAW) to a drive number (svc->fileNo).
static uint8_t TZFS_svcAddCPMDrive(t_svcControl *svc)
{
    if (svc->fileNo >= CPM_MAX_DRIVES)
        return TZSVC_STATUS_FILE_ERROR;

    if (tzCpmConfigPath[svc->fileNo][0] != '\0')
    {
        // Use the path configured for this drive in the interface JSON (ifParam[N].file).
        snprintf(tzCpmDrivePath[svc->fileNo], sizeof(tzCpmDrivePath[0]), "%s", tzCpmConfigPath[svc->fileNo]);
    }
    else
    {
        // No configured path — fall back to the built-in CPM/SDC16M/RAW/CPMDSK<nn>.RAW layout.
        char img[24];
        snprintf(img, sizeof(img), CPM_DRIVE_TMPL, svc->fileNo);  // "CPMDSK%02u.RAW"
        snprintf(tzCpmDrivePath[svc->fileNo], sizeof(tzCpmDrivePath[0]), "%s/%s", CPM_SD_DRIVES_DIR, img);
    }
    tzCpmDriveValid[svc->fileNo] = true;
    debugf("CPM:ADDSDDRIVE %d -> %s\r\n", svc->fileNo, tzCpmDrivePath[svc->fileNo]);
    return TZSVC_STATUS_OK;
}

// Compute the byte offset of a CP/M track/sector within the disk image (same geometry as the K64F: 32 sectors/track).
static inline uint32_t TZFS_cpmOffset(t_svcControl *svc)
{
    return ((uint32_t) svc->trackNo * CPM_SECTORS_PER_TRACK + svc->sectorNo) * TZSVC_SECTOR_SIZE;
}

// ---- READSDDRIVE ---- read one 512-byte sector (track/sector) of the attached drive svc->fileNo into svc->sector.
static uint8_t TZFS_svcReadCPMDrive(t_svcControl *svc)
{
    if (svc->fileNo >= CPM_MAX_DRIVES || !tzCpmDriveValid[svc->fileNo])
    {
        debugf("CPM:READSDDRIVE bad drive %d\r\n", svc->fileNo);
        return TZSVC_STATUS_FILE_ERROR;
    }
    int n = ESP_readSector(tzCpmDrivePath[svc->fileNo], (int) TZFS_cpmOffset(svc), svc->sector, TZSVC_SECTOR_SIZE);
    return (n == TZSVC_SECTOR_SIZE) ? TZSVC_STATUS_OK : TZSVC_STATUS_FILE_ERROR;
}

// ---- WRITESDDRIVE ---- write svc->sector (512 bytes) to the attached drive svc->fileNo at track/sector.
static uint8_t TZFS_svcWriteCPMDrive(t_svcControl *svc)
{
    if (svc->fileNo >= CPM_MAX_DRIVES || !tzCpmDriveValid[svc->fileNo])
    {
        debugf("CPM:WRITESDDRIVE bad drive %d\r\n", svc->fileNo);
        return TZSVC_STATUS_FILE_ERROR;
    }
    bool ok = ESP_writeSector(tzCpmDrivePath[svc->fileNo], (int) TZFS_cpmOffset(svc), svc->sector, TZSVC_SECTOR_SIZE);
    return ok ? TZSVC_STATUS_OK : TZSVC_STATUS_FILE_ERROR;
}

// ---- LOADBDOS ---- reload the CP/M CCP+BDOS from the last-loaded file into CP/M's 64K bank (block 4). The body follows
// the 128-byte MZF header; svc->loadAddr is a Z80 address within block 4, so the flat target is loadAddr + 0x40000.
static uint8_t TZFS_svcLoadBDOS(t_Z80CPU *cpu, t_svcControl *svc)
{
    if (tzLastFile[0] == '\0')
        return TZSVC_STATUS_FILE_ERROR;

    uint8_t *dest = tzLoadBuf;
    int fsize = ESP_readFile(tzLastFile, NULL, NULL, NULL, &dest, (int) sizeof(tzLoadBuf), false, 0);
    if (fsize < MZF_HEADER_SIZE)
        return TZSVC_STATUS_FILE_ERROR;
    int have = (fsize < (int) sizeof(tzLoadBuf)) ? fsize : (int) sizeof(tzLoadBuf);

    int bodyLen = have - MZF_HEADER_SIZE;
    if (svc->loadSize > 0 && svc->loadSize < bodyLen)
        bodyLen = svc->loadSize;  // the Z80 tells us exactly how much of CCP+BDOS to reload.

    uint32_t dst = (uint32_t) svc->loadAddr + 0x40000;  // block 4 = CP/M's 64K bank.
    for (int i = 0; i < bodyLen && (dst + (uint32_t) i) < MEMORY_SIZE; i++)
        cpu->_z80PSRAM->RAM[dst + i] = tzLoadBuf[MZF_HEADER_SIZE + i];
    debugf("CPM:LOADBDOS %s -> %05lx len=%d\r\n", tzLastFile, (unsigned long) dst, bodyLen);
    return TZSVC_STATUS_OK;
}

// Top-level service dispatch — called from the OUT (0x68) handler on Core 1.
void TZFS_processServiceRequest(t_Z80CPU *cpu)
{
    uint32_t svcAddr = TZFS_getServiceAddr();
    t_svcControl *svc = (t_svcControl *) &cpu->_z80PSRAM->RAM[svcAddr];

    // The Z80 must have posted a request (result == REQUEST). If not, tell it the request was malformed.
    if (svc->result != TZSVC_STATUS_REQUEST)
    {
        svc->result = TZSVC_STATUS_BAD_REQ;
        return;
    }
    svc->result = TZSVC_STATUS_PROCESSING;  // Acknowledge — the Z80 waits to see this before waiting for the result.

    uint8_t status;
    switch (svc->cmd)
    {
    case TZSVC_CMD_READDIR:
    case TZSVC_CMD_NEXTDIR:
        status = TZFS_svcReadDir(svc);
        break;
    case TZSVC_CMD_READFILE:
        status = TZFS_svcReadFile(svc, TZSVC_OPEN);
        break;
    case TZSVC_CMD_NEXTREADFILE:
        status = TZFS_svcReadFile(svc, TZSVC_NEXT);
        break;
    case TZSVC_CMD_LOADFILE:
        status = TZFS_svcLoadFile(cpu, svc);
        break;
    case TZSVC_CMD_CHANGEDIR:
        status = TZFS_svcChangeDir(svc);
        break;
    case TZSVC_CMD_CLOSE:
        tzOpenPath[0] = '\0';
        status = TZSVC_STATUS_OK;
        break;

    // ---- CP/M (Phase 3) ----
    case TZSVC_CMD_LOADBDOS:
        status = TZFS_svcLoadBDOS(cpu, svc);
        break;
    case TZSVC_CMD_ADDSDDRIVE:
        status = TZFS_svcAddCPMDrive(svc);
        break;
    case TZSVC_CMD_READSDDRIVE:
        status = TZFS_svcReadCPMDrive(svc);
        break;
    case TZSVC_CMD_WRITESDDRIVE:
        status = TZFS_svcWriteCPMDrive(svc);
        break;

    // ---- CPU frequency ---- the picoZ80 runs the Z80 core at a fixed emulated speed, so these are accepted as no-ops
    // (returning OK, echoing the requested frequency) so TZFS's clock commands don't report an error.
    case TZSVC_CMD_CPU_BASEFREQ:
    case TZSVC_CMD_CPU_ALTFREQ:
        status = TZSVC_STATUS_OK;
        break;
    case TZSVC_CMD_CPU_CHGFREQ:
        status = TZSVC_STATUS_OK;  // svc->cpuFreq left as requested — no actual clock change in emulation.
        break;

    default:
        // Intentionally unsupported in VIRTUAL mode: the FPGA/soft-CPU switches (CPU_SETZ80/T80/ZPUEVO), the Sharp
        // FPGA emulation selects (EMU_SETMZ*), the host BIOS/IPL/TZFS re-loaders (LOAD*BIOS/IPL, LOADTZFS — the host
        // is a fixed MZ-700), the raw physical-SD LBA access (SD_DISKINIT/READSECTOR/WRITESECTOR — no direct SD path,
        // storage is file-based via the ESP32), and file WRITE/SAVE/ERASE (need Sharp-name assembly and an ESP delete
        // opcode — not yet ported). Report cleanly as unsupported rather than hanging the Z80.
        debugf("TZFS: unsupported svc cmd=%02x\n", svc->cmd);
        status = TZSVC_STATUS_BAD_CMD;
        break;
    }

    svc->result = status;  // Completes the transaction; the Z80's result poll now sees OK/error.
}

// Send a service request to the I/O processor (Z80 OUT (0x68)). Runs on Core 1 during the Z80's OUT instruction.
//
// The service handlers read/write the SD card over SPI. SPI CANNOT be driven from Core 1 (the Z80 core): its bursts
// stall the AHB long enough that the ESP32's reply lands after the handshake window, so the RP2350 clocks out idle
// (0xE5) and the transfer CRC-faults. Instead we hand the request to Core 0 via the intercore queue — exactly how the
// FDC load works — and let the Z80 poll svc->result in shared RAM. This mirrors the real hardware, where the K64F I/O
// processor services the request asynchronously while the Z80 spins on the result byte.
uint8_t TZFS_IO_SVCREQ(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (!read)
    {
        t_CoreMsg msg = {.type = MSG_TZFS_SVCREQ, .context = cpu, .requestId = 0};
        if (!queue_try_add(&cpu->requestQueue, &msg))
        {
            // Queue full — fail the request rather than let the Z80 hang forever polling for a result.
            uint32_t      svcAddr = TZFS_getServiceAddr();
            t_svcControl *svc     = (t_svcControl *) &cpu->_z80PSRAM->RAM[svcAddr];
            svc->result           = TZSVC_STATUS_BAD_REQ;
        }
    }
    return (0);
}

// Send a system request to the I/O processor.
uint8_t TZFS_IO_SYSREQ(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (!read)
    {
        debugf("SYSREQ:%02x\n", data);
    }
    return (result);
}

// Send a command to the CPLD.
uint8_t TZFS_IO_CPLDCMD(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (!read)
    {
        debugf("CPLDCMD:%02x\n", data);
    }
    return (result);
}

// Read the CPLD Status
uint8_t TZFS_IO_CPLDSTATUS(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (read)
    {
        data = tzfsCtrl->regCmdStatus;
    }
    else
    {
        debugf("CPLDSTATUS:%02x\n", data);
    }
    return (result);
}

// Set a CPU Configuration option.
uint8_t TZFS_IO_CPUCFG(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (!read)
    {
        debugf("CPUCFG:%02x\n", data);
    }
    return (result);
}

// Read the CPU status.
uint8_t TZFS_IO_CPUSTATUS(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (read)
    {
        data = tzfsCtrl->regCpuCfg;
    }
    else
    {
        debugf("CPUSTATUS:%02x\n", data);
    }
    return (result);
}

// Read the CPU info data.
uint8_t TZFS_IO_CPUINFO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (read)
    {
        data = tzfsCtrl->regCpuInfo;
    }
    else
    {
        debugf("CPUINFO:%02x\n", data);
    }
    return (result);
}

// Set a CPLD Configuration option.
uint8_t TZFS_IO_CPLDCFG(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (read)
    {
        data = tzfsCtrl->regCpldCfg;
    }
    else
    {
        debugf("CPLDCFG:%02x\n", data);
    }
    return (result);
}

// Read the CPLD Info data.
uint8_t TZFS_IO_CPLDINFO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Locals.
    uint8_t result = 0;

    if (read)
    {
        // The IO read path uses the handler's RETURN value as the byte the Z80 sees (Z80CPU.c readIO), so the
        // register value must be returned - not the local 'result' (which left CPLDINFO reading 0 -> HWMODEL 0).
        result = tzfsCtrl->regCpldInfo;
    }
    else
    {
        debugf("CPLDINFO:%02x\n", data);
    }
    return (result);
}
